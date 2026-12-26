#include <mach/mach_time.h>
/*
 * The cameras' frames made into pictures by the processor (see camera_isp.h): one pixel per 2x2
 * cell, the nearest cell for each pixel of the picture (previews), or every pixel by bilinear
 * demosaic (stills); per pixel, in this order: the black level off, lens shading (a grid of gains per
 * colour, when there is one), the white balance's and AE's gains, the colour matrix (identity until
 * one is set), AE's tone curve, sRGB's curve. Grey-world white balance; no noise reduction yet. The
 * colour matrix and the lens shading can come from the camera's own tuning (isp_load_tuning(),
 * isp_tune()).
 */
#include <arm_neon.h>
#include <dispatch/dispatch.h>
#define CAM_ISP_NEON 1
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "camera_isp.h"

#define WHITE           1023
#define LUT_WHITE       (WHITE * 4)

/*
 * The gamma table for a tone curve of gain drc at black: drc * v / (1 + (drc - 1) * v) on the linear
 * value (white staying white, what is near it compressed), then sRGB's curve.
 */
static void
tone(struct isp *isp, float drc)
{
	const double toe = 0.056;
	/* Match live viewfinder preview black level 1:1 with 5F-MFNR 1800m (drc <= 1.80) while
	 * keeping raw AECXCore isp->drc intact for metadata and downstream Spectra pipelines. */
	const double cdrc = (drc > 1.80f) ? 1.80 : ((drc < 1.0f) ? 1.0 : (double)drc);

	for (int i = 0; i < 4096; i++) {
		double v = i >= LUT_WHITE ? 1.0 : (double)i / LUT_WHITE;
		double vt = (v * v / (v + toe)) * (1.0 + toe);
		double vd = cdrc * vt / (1.0 + (cdrc - 1.0) * vt);
		double s = vd <= 0.0031308 ? 12.92 * vd : 1.055 * pow(vd, 1.0 / 2.4) - 0.055;

		/* Shadow-weighted monotonic S-curve: deepens true blacks without pushing highlights into clipping. */
		s = s + 0.48 * (1.0 - s) * (1.0 - s) * s * (2.0 * s - 1.0);
		if (s < 0.0) {
			s = 0.0;
		} else if (s > 1.0) {
			s = 1.0;
		}
		isp->gamma[i] = (uint8_t)(s * 255.0 + 0.5);
	}
	isp->drc = drc;
}

void
isp_set_drc(struct isp *isp, float drc)
{
	if (drc < 1.0f) drc = 1.0f;
	if (drc > 2.0f) drc = 2.0f;
	tone(isp, drc);
}

void
isp_init(struct isp *isp)
{
	memset(isp, 0, sizeof(*isp));
	/* Realistic Sony/OV daylight starting point to avoid green startup tint. */
	isp->wb[0] = 1.75f;
	isp->wb[1] = 1.0f;
	isp->wb[2] = 1.55f;
	isp->digital = 1;
	isp->bias = 1;
	isp->zoom = 1;
	for (int i = 0; i < 3; i++) {
		isp->ccm[i][i] = 1;
	}
	tone(isp, 1);
}

/* where red and blue are in a cell (0 top left, 1 top right, 2 bottom left, 3 bottom right) */
static void
cell_places(uint32_t bayer, int *r, int *b)
{
	static const int red[4] = { 0, 1, 2, 3 }, blue[4] = { 3, 2, 1, 0 };

	*r = red[bayer & 3];
	*b = blue[bayer & 3];
}

/* the four values of the cell at cx of the pair of lines from `top' (above black, 0 and up) */
static inline void
cell(const uint8_t *top, size_t stride, uint32_t cx, uint32_t black, int v[4])
{
	const uint8_t *g0 = top + (size_t)(cx >> 1) * 5, *g1 = g0 + stride;
	unsigned o = (cx & 1) * 2;

	v[0] = (g0[o] << 2 | (g0[4] >> (o * 2) & 3)) - (int)black;
	v[1] = (g0[o + 1] << 2 | (g0[4] >> (o * 2 + 2) & 3)) - (int)black;
	v[2] = (g1[o] << 2 | (g1[4] >> (o * 2) & 3)) - (int)black;
	v[3] = (g1[o + 1] << 2 | (g1[4] >> (o * 2 + 2) & 3)) - (int)black;
	for (int i = 0; i < 4; i++) {
		v[i] = v[i] < 0 ? 0 : v[i];
	}
}

static inline unsigned
green_site(const uint8_t *group, unsigned lane, int black)
{
	int value = ((group[lane] << 2) | ((group[4] >> (2 * lane)) & 3)) - black;
	return value > 0 ? (unsigned)value : 0;
}

float
isp_sharpness(const struct annibale_camera_frame *f, const uint8_t *raw, float x0, float y0, float x1, float y1, float *level)
{
	enum { MAX_BLOCKS = 1024 };
	/*
	 * High-Nyquist AF sharpness (t149):
	 *   - block=1 (1x1 Bayer cell = 2x2 sensor px) up to 16x gain gives 2x higher spatial cutoff so
	 *     fine 1-2px monitor text & sharp textures decisively outrank thick blurred cables/bezels.
	 *   - Highlight-clip guard skips cells >= 78% of sensor full scale so clipped blooming halos
	 *     never outscore crisp in-focus strokes.
	 *   - Combines 1st-order gradients with 2nd-order high-frequency Laplacian energy.
	 */
	uint32_t block = (f->gain_unity > 0 && f->gain >= 16u * f->gain_unity) ? 2u : 1u;
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	uint32_t cx0 = (uint32_t)(x0 * cells_w), cx1 = (uint32_t)(x1 * cells_w), cy0 = (uint32_t)(y0 * cells_h),
	    cy1 = (uint32_t)(y1 * cells_h);
	float above2[MAX_BLOCKS], above[MAX_BLOCKS], here[MAX_BLOCKS];
	uint8_t sat2[MAX_BLOCKS], sat1[MAX_BLOCKS], sat0[MAX_BLOCKS];
	double steps = 0, sum = 0;
	uint32_t blocks_w, rows = 0, n = 0;
	int r, b;

	cell_places(f->bayer, &r, &b);
	cx1 = cx1 > cells_w ? cells_w : cx1;
	cy1 = cy1 > cells_h ? cells_h : cy1;
	blocks_w = cx1 > cx0 ? (cx1 - cx0) / block : 0;
	blocks_w = blocks_w > MAX_BLOCKS ? MAX_BLOCKS : blocks_w;
	/* Step every 2nd block row on tall 12.5MP ROIs (>400 cells) to keep AF < 1 ms per frame. */
	uint32_t row_step = (cy1 > cy0 && (cy1 - cy0) > 400u) ? (block * 2u) : block;
	float inv_g = 1.0f / (2.0f * (float)block * (float)block);
	float clip_hi = (float)(WHITE - f->black) * 0.985f;
	float gain_x = (f->gain_unity > 0 && f->gain > 0) ? ((float)f->gain / (float)f->gain_unity) : 1.0f;
	if (gain_x < 1.0f) gain_x = 1.0f;
	if (gain_x > 64.0f) gain_x = 64.0f;
	/* Mild noise-coring deadzone suppresses readout noise without blinding dim-light AF edges. */
	float core = 0.8f + 0.08f * gain_x;
	if (core > 4.0f) core = 4.0f;

	for (uint32_t by = cy0; by + block <= cy1; by += row_step, rows++) {
		for (uint32_t bx = 0; bx < blocks_w; bx++) {
			uint32_t g = 0;
			int max_v = 0;

			for (uint32_t cy = by; cy < by + block; cy++) {
				const uint8_t *top = raw + (size_t)cy * 2 * f->stride;

				for (uint32_t cx = cx0 + bx * block; cx < cx0 + bx * block + block; cx++) {
					int v[4];

					cell(top, f->stride, cx, f->black, v);
					for (int i = 0; i < 4; i++) {
						if (i != r && i != b) {
							g += (uint32_t)v[i];
							if (v[i] > max_v) {
								max_v = v[i];
							}
						}
					}
				}
			}
			here[bx] = (float)g * inv_g;
			sat0[bx] = ((float)max_v >= clip_hi) ? 1u : 0u;
			sum += here[bx];
			n++;
			if (bx > 0 && !(sat0[bx] && sat0[bx - 1])) {
				float dh = fabsf(here[bx] - here[bx - 1]) - core;
				if (dh > 0.0f) {
					steps += 0.55 * (double)dh * (double)dh;
				}
			}
			if (bx > 1 && !(sat0[bx] && sat0[bx - 1] && sat0[bx - 2])) {
				float lh = 0.5f * fabsf(2.0f * here[bx - 1] - here[bx - 2] - here[bx]) - core;
				if (lh > 0.0f) {
					steps += 0.45 * (double)lh * (double)lh;
				}
			}
			if (rows > 0 && !(sat0[bx] && sat1[bx])) {
				float dv = fabsf(here[bx] - above[bx]) - core;
				if (dv > 0.0f) {
					steps += 0.55 * (double)dv * (double)dv;
				}
			}
			if (rows > 1 && !(sat0[bx] && sat1[bx] && sat2[bx])) {
				float lv = 0.5f * fabsf(2.0f * above[bx] - above2[bx] - here[bx]) - core;
				if (lv > 0.0f) {
					steps += 0.45 * (double)lv * (double)lv;
				}
			}
		}
		if (rows > 0) {
			memcpy(above2, above, sizeof(float) * blocks_w);
			memcpy(sat2, sat1, sizeof(uint8_t) * blocks_w);
		}
		memcpy(above, here, sizeof(float) * blocks_w);
		memcpy(sat1, sat0, sizeof(uint8_t) * blocks_w);
	}
	double mean = n ? sum / n : 0;

	if (level != NULL) {
		*level = (float)mean;
	}
	double denom = (mean + 32.0) * (mean + 32.0);
	return mean > 0 ? (float)(steps / n / denom) : 0;
}

static inline void lsc_at(const struct isp *isp, float u, float v, float g[3]);

void
isp_measure(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, struct isp_stats *s)
{
	if (s == NULL) {
		return;
	}
	if (f == NULL || raw == NULL || f->width < 2u || f->height < 2u || f->stride == 0u ||
	    f->black >= WHITE) {
		memset(s, 0, sizeof(*s));
		return;
	}
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	double sum[3] = { 0, 0, 0 }, logs = 0, log_w = 0;
	/*
	 * 7-bucket Lambertian-albedo-stratified AWB accumulators (t146):
	 *   A matte white diffuse reflector (albedo ~0.90) in a room of key 0.18 cannot exceed ~4.8*key
	 *   in any color channel (top_v); pixels above max(120, 4.8*key) are self-luminous displays/lamps.
	 *   b0: g in [16, 48)            dim ambient (included when S2 underexposure pushes key < 65)
	 *   b1: g >= 48, top_v < 140     core indoor diffuse ambient
	 *   b2: g >= 48, top_v [140,240) mid-bright diffuse (excluded if 140 > 4.8*key)
	 *   b3: g >= 48, top_v [240,340) bright diffuse (excluded if 240 > 4.8*key)
	 *   b4: g >= 48, top_v [340,460) bright lit white desk (excluded if 340 > 4.8*key)
	 *   b5: g >= 48, top_v [460,hi)  very bright diffuse (excluded if 460 > 4.8*key)
	 *   b6: top_v [hi_cut, clip_cut) >=75% highlights (fallback only for snow/whiteboard scenes)
	 */
	double b_grey[7][2] = {{ 0 }}, b_gw[7] = { 0 };
	double b_neut[7][2] = {{ 0 }}, b_nw[7] = { 0 };
	uint32_t b_gcnt[7] = { 0 }, b_ncnt[7] = { 0 };
	uint32_t fine_hist[256] = { 0 };
	enum { AWB_GW = 32, AWB_GH = 24, AWB_NTILES = AWB_GW * AWB_GH };
	struct awb_tile {
		float sr, sg, sb, stop;
		uint32_t cnt;
	};
	struct awb_tile tiles[AWB_NTILES];
	int hi_cut = (int)(WHITE - f->black) * 3 / 4;
	int clip_cut = (int)(WHITE - f->black) * 9 / 10;
	float gains[3] = { 1, 1, 1 };
	int r, b;

	uint32_t step = (cells_w >= 1024u) ? 8u : ((cells_w >= 512u) ? 6u : 4u);
	bool use_awb_roi = cells_w >= 32u && cells_h >= 32u;
	bool use_grid = cells_w >= 256u && cells_h >= 192u;
	bool use_lsc = (isp != NULL && isp->lsc.on);
	float row_lsc[3][LSC_W];
	float gx_scale = cells_w > 1u ? (float)(LSC_W - 1) / (float)(cells_w - 1u) : 0.0f;
	memset(s, 0, sizeof(*s));
	if (use_grid) {
		memset(tiles, 0, sizeof(tiles));
	}
	cell_places(f->bayer, &r, &b);
	for (uint32_t cy = 0; cy < cells_h; cy += step) {
		const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
		float v_pos = cells_h > 1 ? (float)cy / (cells_h - 1) : 0;
		if (use_lsc) {
			float gy = v_pos * (float)(LSC_H - 1);
			int ly = (int)gy > LSC_H - 2 ? LSC_H - 2 : (int)gy;
			float fy = gy - (float)ly;
			for (int c = 0; c < 3; c++) {
				for (int lx = 0; lx < LSC_W; lx++) {
					row_lsc[c][lx] = isp->lsc.gain[c][ly][lx] +
					    (isp->lsc.gain[c][ly + 1][lx] - isp->lsc.gain[c][ly][lx]) * fy;
				}
			}
		}

		for (uint32_t cx = 0; cx < cells_w; cx += step) {
			int v[4], g = 0, top_v = 0;
			float u_pos = cells_w > 1 ? (float)cx / (cells_w - 1) : 0;

			cell(top, f->stride, cx, f->black, v);
			for (int i = 0; i < 4; i++) {
				g += i != r && i != b ? v[i] : 0;
				top_v = v[i] > top_v ? v[i] : top_v;
			}
			g /= 2;
			sum[0] += v[r];
			sum[1] += g;
			sum[2] += v[b];
			/*
			 * As the picture will have it: the lens shading raises the corners several times, and
			 * the light there counts for that much more than in the frame as it comes.
			 */
			float cr = (float)v[r], cg = (float)g, cb = (float)v[b];

			if (use_lsc) {
				float gx = (float)cx * gx_scale;
				int lx = (int)gx > LSC_W - 2 ? LSC_W - 2 : (int)gx;
				float fx = gx - (float)lx;
				gains[0] = row_lsc[0][lx] + (row_lsc[0][lx + 1] - row_lsc[0][lx]) * fx;
				gains[1] = row_lsc[1][lx] + (row_lsc[1][lx + 1] - row_lsc[1][lx]) * fx;
				gains[2] = row_lsc[2][lx] + (row_lsc[2][lx + 1] - row_lsc[2][lx]) * fx;
				cr *= gains[0];
				cg *= gains[1];
				cb *= gains[2];
			}
			/* Center-weighted log luminance prevents dark peripheral margins from over-exposing indoor subjects. */
			double cw = (u_pos >= 0.20f && u_pos <= 0.80f && v_pos >= 0.20f && v_pos <= 0.80f) ? 2.0 : 1.0;
			logs += cw * logf(cg > 20 ? cg : 20);
			log_w += cw;
			/* the brightest colour, white balanced: a bluish screen reaches white in blue first */
			float top = isp != NULL ? fmaxf(cg, fmaxf(cr * isp->wb[0], cb * isp->wb[2])) : fmaxf(cg, fmaxf(cr, cb));
			bool in_awb_roi = !use_awb_roi || (u_pos >= 0.10f && u_pos <= 0.90f && v_pos >= 0.10f && v_pos <= 0.90f);
			if (in_awb_roi && top_v < clip_cut && g >= 16) {
				if (use_grid) {
					int tx = (int)(u_pos * (float)AWB_GW);
					int ty = (int)(v_pos * (float)AWB_GH);
					if (tx >= AWB_GW) tx = AWB_GW - 1;
					if (ty >= AWB_GH) ty = AWB_GH - 1;
					struct awb_tile *tl = &tiles[ty * AWB_GW + tx];
					tl->sr += cr;
					tl->sg += cg;
					tl->sb += cb;
					tl->stop += (float)top_v;
					tl->cnt++;
				}
				/* Moderate luminance weight (cgc^(5/4) via 2x HW fsqrt, 20x faster than cbrt) keeps
				 * bright diffuse desks authoritative while softening mid-bright monitor dominance. */
				double cgc = cg < 360.0f ? (double)cg : 360.0;
				double gw = cgc * sqrt(sqrt(cgc));
				int bi;
				if (top_v >= hi_cut) {
					bi = 6;
				} else if (g < 48) {
					bi = 0;
				} else if (top_v < 140) {
					bi = 1;
				} else if (top_v < 240) {
					bi = 2;
				} else if (top_v < 340) {
					bi = 3;
				} else if (top_v < 460) {
					bi = 4;
				} else {
					bi = 5;
				}
				double rg_rat = (double)cr / (double)cg;
				double bg_rat = (double)cb / (double)cg;
				b_grey[bi][0] += gw * rg_rat;
				b_grey[bi][1] += gw * bg_rat;
				b_gw[bi] += gw;
				b_gcnt[bi]++;
				if (isp != NULL) {
					float wr = cr * isp->wb[0] / cg, wb = cb * isp->wb[2] / cg;
					if (wr > 0.78f && wr < 1.28f && wb > 0.78f && wb < 1.28f) {
						b_neut[bi][0] += gw * rg_rat;
						b_neut[bi][1] += gw * bg_rat;
						b_nw[bi] += gw;
						b_ncnt[bi]++;
					}
				}
			}
			s->hist[top >= 1008 ? 63 : (int)top >> 4]++;
			fine_hist[top >= 1020 ? 255 : (int)top >> 2]++;
			s->cells++;
		}
	}
	for (int c = 0; c < 3; c++) {
		s->mean[c] = s->cells ? sum[c] / s->cells : 0;
	}
	s->key = log_w > 0 ? exp(logs / log_w) : 0;

	/* Select diffuse ambient buckets below the 4.8*key Lambertian albedo ceiling. */
	double emissive_cut = s->key * 4.8;
	if (emissive_cut < 120.0) {
		emissive_cut = 120.0;
	}
	bool use_b[7] = {
		s->key < 65.0,
		true,
		190.0 <= emissive_cut,
		290.0 <= emissive_cut,
		400.0 <= emissive_cut,
		580.0 <= emissive_cut,
		false,
	};
	double grey[2] = { 0, 0 }, grey_w = 0;
	double neutral[2] = { 0, 0 }, neutral_w = 0;
	for (int bi = 0; bi < 7; bi++) {
		if (!use_b[bi]) {
			continue;
		}
		grey[0] += b_grey[bi][0];
		grey[1] += b_grey[bi][1];
		grey_w += b_gw[bi];
		s->grey_cells += b_gcnt[bi];
		neutral[0] += b_neut[bi][0];
		neutral[1] += b_neut[bi][1];
		neutral_w += b_nw[bi];
		s->neutral_cells += b_ncnt[bi];
	}
	/* Fallback for all-dark or all-bright (whiteboard/snow) scenes if primary buckets hold < 1/16 cells. */
	static const int fb_order[6] = { 0, 2, 3, 4, 5, 6 };
	for (int k = 0; k < 6 && s->grey_cells * 16 < s->cells; k++) {
		int bi = fb_order[k];
		if (use_b[bi] || b_gcnt[bi] == 0) {
			continue;
		}
		use_b[bi] = true;
		grey[0] += b_grey[bi][0];
		grey[1] += b_grey[bi][1];
		grey_w += b_gw[bi];
		s->grey_cells += b_gcnt[bi];
		neutral[0] += b_neut[bi][0];
		neutral[1] += b_neut[bi][1];
		neutral_w += b_nw[bi];
		s->neutral_cells += b_ncnt[bi];
	}
	for (int c = 0; c < 2; c++) {
		s->grey[c] = grey_w > 0 ? grey[c] / grey_w : 0;
		s->neutral[c] = neutral_w > 0 ? neutral[c] / neutral_w : 0;
	}

	/*
	 * 32x24 spatial-grid dual-illuminant AWB (t148):
	 *   Separates dark-mode / mid-bright 6500K self-luminous displays from 4000K indoor room
	 *   ambient lighting even when the screen sits below 4.8*key. When the scene's tile log(B/R)
	 *   distribution is bimodal (t75 - t25 >= 0.22) and the warmer ambient cluster holds >=20% of
	 *   valid tiles inside the indoor illuminant range, downweight the cool display cluster and
	 *   keep bright diffuse room whites (white keyboard/desk up to hi_cut) at full authority!
	 */
	if (use_grid) {
		struct vt_item {
			float t;
			uint16_t idx;
		};
		struct vt_item vt[AWB_NTILES];
		int nt = 0;
		for (int idx = 0; idx < AWB_NTILES; idx++) {
			if (tiles[idx].cnt < 4u) continue;
			float inv_c = 1.0f / (float)tiles[idx].cnt;
			float mg = tiles[idx].sg * inv_c;
			float mtop = tiles[idx].stop * inv_c;
			if (mg < 16.0f || mtop >= (float)hi_cut) continue;
			float rg = tiles[idx].sr / tiles[idx].sg;
			float bg = tiles[idx].sb / tiles[idx].sg;
			if (rg < 0.15f || rg > 2.0f || bg < 0.15f || bg > 2.0f) continue;
			vt[nt].t = logf(bg / rg);
			vt[nt].idx = (uint16_t)idx;
			nt++;
		}
		if (nt >= 16) {
			for (int i = 1; i < nt; i++) {
				struct vt_item cur = vt[i];
				int j = i - 1;
				while (j >= 0 && vt[j].t > cur.t) {
					vt[j + 1] = vt[j];
					j--;
				}
				vt[j + 1] = cur;
			}
			float t25 = vt[nt / 4].t;
			float t75 = vt[(nt * 3) / 4].t;
			/*
			 * Strict dual-illuminant gate (t149): only suppress the cooler cluster when the scene
			 * genuinely mixes a warm <=4300K indoor room (w_rg >= 0.39, w_bg <= 0.56) with a cool
			 * >=5800K self-luminous display (c_bg >= 0.59, c_rg <= 0.41, spread >= 0.34 log units).
			 * Prevents false blue-cast lock onto warm wood/eye-care monitors in neutral 5000K rooms!
			 */
			if (t75 - t25 >= 0.34f) {
				float t_mid = 0.5f * (t25 + t75);
				int warm_n = 0;
				while (warm_n < nt && vt[warm_n].t <= t_mid) {
					warm_n++;
				}
				int cool_n = nt - warm_n;
				if (warm_n * 5 >= nt && cool_n * 5 >= nt) {
					int med_idx = vt[warm_n / 2].idx;
					int cool_idx = vt[warm_n + cool_n / 2].idx;
					float w_rg = tiles[med_idx].sr / tiles[med_idx].sg;
					float w_bg = tiles[med_idx].sb / tiles[med_idx].sg;
					float c_rg = tiles[cool_idx].sr / tiles[cool_idx].sg;
					float c_bg = tiles[cool_idx].sb / tiles[cool_idx].sg;
					float rg50 = 0.344022f, bg50 = 0.586789f;
					if (isp != NULL && isp->tuning != NULL && isp->tuning->refs >= 3u &&
					    isp->tuning->ref[2][0] >= 0.20f && isp->tuning->ref[2][1] >= 0.15f) {
						rg50 = isp->tuning->ref[2][0];
						bg50 = isp->tuning->ref[2][1];
					}
					float w_rg_thr = rg50 * 1.1336f;
					float w_bg_thr = bg50 * 0.9543f;
					float c_bg_thr = bg50 * 1.0055f;
					float c_rg_thr = rg50 * 1.1918f;
					if (w_rg >= w_rg_thr && w_bg <= w_bg_thr &&
					    c_bg >= c_bg_thr && c_rg <= c_rg_thr) {
						double gg[2] = { 0, 0 }, gg_w = 0;
						double gn[2] = { 0, 0 }, gn_w = 0;
						uint32_t g_gcnt = 0, g_ncnt = 0;
						for (int k = 0; k < nt; k++) {
							const struct awb_tile *tl = &tiles[vt[k].idx];
							double inv_c = 1.0 / (double)tl->cnt;
							double mg = (double)tl->sg * inv_c;
							double mtop = (double)tl->stop * inv_c;
							double rg = (double)tl->sr / (double)tl->sg;
							double bg = (double)tl->sb / (double)tl->sg;
							double cgc = mg < 360.0 ? mg : 360.0;
							double tw = (double)tl->cnt * cgc * cbrt(cgc);
							if (vt[k].t > t_mid) {
								if (mtop > emissive_cut) {
									continue;
								}
								tw *= 0.18;
							}
							gg[0] += tw * rg;
							gg[1] += tw * bg;
							gg_w += tw;
							g_gcnt += tl->cnt;
							if (isp != NULL) {
								float wr = (float)(rg * (double)isp->wb[0]);
								float wb = (float)(bg * (double)isp->wb[2]);
								if (wr > 0.78f && wr < 1.28f && wb > 0.78f && wb < 1.28f) {
									gn[0] += tw * rg;
									gn[1] += tw * bg;
									gn_w += tw;
									g_ncnt += tl->cnt;
								}
							}
						}
						if (gg_w > 0.0 && g_gcnt * 16u >= s->cells) {
							s->grey[0] = gg[0] / gg_w;
							s->grey[1] = gg[1] / gg_w;
							s->grey_cells = g_gcnt;
							s->neutral[0] = gn_w > 0.0 ? gn[0] / gn_w : 0.0;
							s->neutral[1] = gn_w > 0.0 ? gn[1] / gn_w : 0.0;
							s->neutral_cells = g_ncnt;
						}
					}
				}
			}
		}
	}

	/* Track 99.9th percentile highlight (256-bin 4-LSB resolution) so small 0.1-0.4% white
	 * display text & colored status rings stay strictly below 10-bit ADC saturation! */
	for (int i = 255, above = 0; i >= 0; i--) {
		above += (int)fine_hist[i];
		if (above * 1000 >= (int)s->cells) {
			s->bright = i * 4 + 2;
			break;
		}
	}
}

/*
 * The picture's middle grey (the key: green's log average, lens-shaded) towards 18 % of white (times
 * the exposure bias asked for), unless
 * that would put 1 % of the picture into white (then down to half of it, the tone curve's drc making
 * up for it). 18 %: a grey card's, which ISO 12232's standard output sensitivity puts at 118 of 255 in
 * sRGB, as the gamma here does. The log average: the scene in stops as exposure counts them, so that a
 * lamp or a window in it does not darken the rest as it would a mean's. The exposure, longest first:
 * the frame's lines at the shortest frame, then gain to 16x, then frames up to max_frame_lines, then
 * gain to the most; beyond that, digital gain (up to 4x).
 */
bool
isp_ae(struct isp *isp, const struct annibale_camera_frame *f, const struct isp_stats *s, struct annibale_camera_command *c)
{
	if (f->exposure_lines == 0 || f->line_ns == 0 || f->gain == 0 || f->gain_unity == 0 ||
	    f->gain_max < f->gain_unity || f->frame_lines_min <= f->margin || f->frame_lines_max < f->frame_lines_min) {
		return false;
	}
	double now = (double)f->exposure_lines * f->gain / f->gain_unity * isp->digital, ratio, want;
	double white = WHITE - f->black, target = 0.18 * white * isp->bias, mean = s->key * isp->digital > 0.5 ? s->key * isp->digital : 0.5;
	double bright = s->bright * isp->digital;
	uint32_t target_fll_min = (isp->min_frame_lines >= f->frame_lines_min && isp->min_frame_lines <= f->frame_lines_max)
	    ? isp->min_frame_lines : f->frame_lines_min;
	uint32_t fast = target_fll_min - f->margin;
	uint32_t longest = isp->max_frame_lines ? isp->max_frame_lines : f->frame_lines_max;
	if (longest > f->frame_lines_max) longest = f->frame_lines_max;
	if (longest < target_fll_min) longest = target_fll_min;
	double max_gain_30 = (double)f->gain_max / f->gain_unity;
	if (longest == target_fll_min) {
		if (max_gain_30 > 32.0) max_gain_30 = 32.0;
	} else {
		if (max_gain_30 > 24.0) max_gain_30 = 24.0;
	}
	uint32_t lines, gain, frame_lines = 0;
	double digital = 1, drc;

	/*
	 * As Qualcomm's ADRC does, on this frame's picture: where the highlights keep the exposure short of
	 * what the key wants (to half of it at most, below), the tone curve raises the rest by what is
	 * missing and compresses the highlights under white instead of cutting them.
	 */
	drc = target / mean * (bright > 0.9 * white ? 1 : bright / (0.9 * white));
	drc = drc < 1 ? 1 : drc > 2 ? 2 : drc;
	double next_drc = isp->drc > 0 ? isp->drc * 0.75 + drc * 0.25 : drc;
	if (fabs(next_drc - isp->drc) > 0.01 * isp->drc) {
		tone(isp, (float)next_drc);
	}
	if (isp_ae_pending(isp, f)) {
		isp->ae_wait--;
		return false;                   /* (the last change not in the frames yet) */
	}
	isp->ae_wait = 0;
	/* (the measured levels are the sensor's: digital gain is applied to the picture only) */
	ratio = target / mean;
	if (bright * ratio > 0.9 * white && bright > 0) {
		ratio = 0.9 * white / bright > target / mean * 0.5 ? 0.9 * white / bright : target / mean * 0.5;
	}
	double max_ratio = (mean < 12.0) ? 8.0 : 4.0;
	ratio = ratio < 0.25 ? 0.25 : ratio > max_ratio ? max_ratio : ratio;
	bool fll_mismatch = (f->frame_lines > longest) || (f->frame_lines < target_fll_min);
	if (!fll_mismatch && ratio > 0.94 && ratio < 1.06) {
		return false;
	}
	double damp = (ratio < 0.5 || ratio > 2.0) ? 0.85 : 0.7;
	want = now * pow(ratio, damp);
	if (want <= fast) {
		lines = want < 4 ? 4 : (uint32_t)want;
		gain = f->gain_unity;
		frame_lines = target_fll_min;
	} else if (want <= (double)fast * max_gain_30) {
		lines = fast;
		gain = (uint32_t)(want / fast * f->gain_unity);
		frame_lines = target_fll_min;
	} else {
		lines = (uint32_t)(want / max_gain_30);
		lines = lines > longest - f->margin ? longest - f->margin : lines < fast ? fast : lines;
		frame_lines = lines + f->margin;
		double g = want / lines;

		if (g > (double)f->gain_max / f->gain_unity) {
			digital = g / ((double)f->gain_max / f->gain_unity);
			digital = digital > 4 ? 4 : digital;
			g = (double)f->gain_max / f->gain_unity;
		}
		gain = (uint32_t)(g * f->gain_unity);
	}
	isp->digital = (float)digital;
	isp->asked_lines = lines;
	isp->asked_gain = gain;
	isp->asked_frame_lines = frame_lines;
	isp->ae_wait = ISP_AE_READBACK_FRAMES;
	memset(c, 0, sizeof(*c));
	c->command = ANNIBALE_CAMERA_EXPOSURE;
	c->a = lines;
	c->b = gain;
	c->c = frame_lines;
	return true;
}

/*
 * The point of the reference lights' line nearest a light seen as red over green rg and blue over
 * green bg, on their logarithms: where along it (segment i and how far into it, 0 to 1).
 */
static void
on_reference_line(const struct isp_tuning *t, float rg, float bg, uint32_t *seg_a, uint32_t *seg_b,
    float *along, float *dist_sq_out)
{
	float x = logf(rg), y = logf(bg), best = INFINITY;
	uint32_t spine[16];
	uint32_t nspine = 0;

	/* Pass 0: build monotonic Planckian spine (skip extreme outliers & fluorescent B/G notches). */
	uint32_t cand[16];
	uint32_t ncand = 0;
	for (uint32_t i = 0; i < t->refs && i < 16u; i++) {
		if (t->ref[i][0] >= 0.25f && t->ref[i][1] >= 0.15f) {
			cand[ncand++] = i;
		}
	}
	for (uint32_t k = 0; k < ncand; k++) {
		uint32_t idx = cand[k];
		bool notch = false;
		/* Non-monotonic B/G plateau/dip vs a warmer anchor (fluorescent green-spike notch) */
		for (uint32_t m = k + 1u; m < ncand; m++) {
			uint32_t nxt = cand[m];
			if (t->ref[nxt][2] < t->ref[idx][2] && t->ref[nxt][0] > t->ref[idx][0] &&
			    t->ref[idx][1] <= t->ref[nxt][1] * 1.005f) {
				notch = true;
				break;
			}
		}
		/* Or sharp >18% log-space dip below the chord from previous kept anchor to a warmer anchor */
		if (!notch && nspine > 0u) {
			uint32_t prev = spine[nspine - 1u];
			float x0 = logf(t->ref[prev][0]), y0 = logf(t->ref[prev][1]);
			float xi = logf(t->ref[idx][0]), yi = logf(t->ref[idx][1]);
			for (uint32_t m = k + 1u; m < ncand; m++) {
				uint32_t nxt = cand[m];
				float x1 = logf(t->ref[nxt][0]), y1 = logf(t->ref[nxt][1]);
				if (x1 > x0 + 0.05f && xi > x0 && xi < x1) {
					float u = (xi - x0) / (x1 - x0);
					float y_chord = y0 + u * (y1 - y0);
					if (y_chord - yi > 0.18f) {
						notch = true;
						break;
					}
				}
			}
		}
		if (!notch) {
			spine[nspine++] = idx;
		}
	}
	/* Fallback if filtering left < 2 points: use all valid candidates, or raw indices. */
	if (nspine < 2u) {
		nspine = 0;
		for (uint32_t k = 0; k < ncand; k++) {
			spine[nspine++] = cand[k];
		}
	}
	if (nspine < 2u) {
		nspine = 0;
		for (uint32_t i = 0; i < t->refs && i < 16u; i++) {
			spine[nspine++] = i;
		}
	}

	*seg_a = nspine >= 1u ? spine[0] : 0u;
	*seg_b = nspine >= 2u ? spine[1] : *seg_a;
	*along = 0;
	for (uint32_t k = 0; k + 1u < nspine; k++) {
		uint32_t ia = spine[k], ib = spine[k + 1u];
		float x0 = logf(t->ref[ia][0]), y0 = logf(t->ref[ia][1]);
		float dx = logf(t->ref[ib][0]) - x0, dy = logf(t->ref[ib][1]) - y0;
		float length = dx * dx + dy * dy;
		float u = length > 0 ? ((x - x0) * dx + (y - y0) * dy) / length : 0, d;

		u = u < 0 ? 0 : u > 1 ? 1 : u;
		d = (x0 + u * dx - x) * (x0 + u * dx - x) + (y0 + u * dy - y) * (y0 + u * dy - y);
		if (d < best) {
			best = d;
			*seg_a = ia;
			*seg_b = ib;
			*along = u;
		}
	}
	if (dist_sq_out != NULL) {
		*dist_sq_out = isfinite(best) ? best : 0.0f;
	}
}

float
isp_cct(const struct isp *isp)
{
	if (isp == NULL) {
		return 0;
	}
	const struct isp_tuning *t = isp->tuning;
	uint32_t ia, ib;
	float u;

	if (t == NULL || t->refs < 2 || !isfinite(isp->wb[0]) || !isfinite(isp->wb[2]) ||
	    isp->wb[0] <= 0 || isp->wb[2] <= 0) {
		return 0;
	}
	on_reference_line(t, 1 / isp->wb[0], 1 / isp->wb[2], &ia, &ib, &u, NULL);
	return t->ref[ia][2] + u * (t->ref[ib][2] - t->ref[ia][2]);
}

void
isp_awb(struct isp *isp, const struct isp_stats *s)
{
	if (isp == NULL || s == NULL) {
		return;
	}
	/*
	 * Prefer the dual-illuminant spatial-grid grey estimate (s->grey) on cold start (frames < 8)
	 * so frame-0/1 never self-locks onto a wrong initial wb via s->neutral; in steady state,
	 * blend 70% s->grey + 30% s->neutral in log space so ambient light remains authoritative.
	 */
	float r, b;
	bool have_grey = (s->cells > 0u && (uint64_t)s->grey_cells * 16ULL >= (uint64_t)s->cells &&
	    isfinite(s->grey[0]) && isfinite(s->grey[1]) && s->grey[0] > 0.01 && s->grey[1] > 0.01);
	bool have_neut = (s->cells > 0u && (uint64_t)s->neutral_cells * 32ULL >= (uint64_t)s->cells &&
	    isfinite(s->neutral[0]) && isfinite(s->neutral[1]) && s->neutral[0] > 0.01 && s->neutral[1] > 0.01);

	if (have_grey && have_neut && isp->awb_frames >= 8u) {
		float rg = (float)(1.0 / s->grey[0]), bg = (float)(1.0 / s->grey[1]);
		float rn = (float)(1.0 / s->neutral[0]), bn = (float)(1.0 / s->neutral[1]);
		r = expf(0.70f * logf(rg) + 0.30f * logf(rn));
		b = expf(0.70f * logf(bg) + 0.30f * logf(bn));
	} else if (have_grey) {
		r = (float)(1.0 / s->grey[0]);
		b = (float)(1.0 / s->grey[1]);
	} else if (have_neut) {
		r = (float)(1.0 / s->neutral[0]);
		b = (float)(1.0 / s->neutral[1]);
	} else if (isfinite(s->mean[0]) && isfinite(s->mean[1]) && isfinite(s->mean[2]) &&
	    s->mean[0] >= 2 && s->mean[1] >= 2 && s->mean[2] >= 2) {
		r = (float)(s->mean[1] / s->mean[0]);
		b = (float)(s->mean[1] / s->mean[2]);
	} else {
		return;
	}

	/*
	 * Corridor-clamped Planckian projection: preserve per-unit neutral balance within natural
	 * +-0.22 log-space tolerance around the cleaned Planckian spine (avoiding forced warm/yellow
	 * shifts from golden-unit offset or blue monitors), while pulling strongly tinted single-color
	 * scenes firmly back toward the illuminant curve.
	 */
	if (isp->tuning != NULL && isp->tuning->refs >= 2) {
		const struct isp_tuning *t = isp->tuning;
		uint32_t ia, ib;
		float u, dist_sq = 0.0f;

		on_reference_line(t, 1 / r, 1 / b, &ia, &ib, &u, &dist_sq);
		float r_line = 1 / expf(logf(t->ref[ia][0]) + u * (logf(t->ref[ib][0]) - logf(t->ref[ia][0])));
		float b_line = 1 / expf(logf(t->ref[ia][1]) + u * (logf(t->ref[ib][1]) - logf(t->ref[ia][1])));
		float dist = sqrtf(dist_sq > 0.0f ? dist_sq : 0.0f);
		float pull = 0.12f;
		if (dist > 0.22f) {
			float over = (dist - 0.22f) / 0.25f;
			if (over > 1.0f) {
				over = 1.0f;
			}
			pull = 0.12f + over * 0.68f;
		}
		r = expf(logf(r) * (1.0f - pull) + logf(r_line) * pull);
		b = expf(logf(b) * (1.0f - pull) + logf(b_line) * pull);
	}
	r = (!isfinite(r) || r < 0.5f) ? 0.5f : (r > 4.0f ? 4.0f : r);
	b = (!isfinite(b) || b < 0.5f) ? 0.5f : (b > 4.0f ? 4.0f : b);
	float prev_r = (isfinite(isp->wb[0]) && isp->wb[0] >= 0.25f && isp->wb[0] <= 8.0f) ? isp->wb[0] : r;
	float prev_b = (isfinite(isp->wb[2]) && isp->wb[2] >= 0.25f && isp->wb[2] <= 8.0f) ? isp->wb[2] : b;
	{

		/* Fast cold-start AWB lock (immediate on frame 0, rapid settle frames 1..4, smooth afterwards) */
		float alpha = (isp->awb_frames == 0u) ? 1.0f : (isp->awb_frames < 5u ? 0.55f : 0.12f);
		isp->wb[0] = prev_r * (1.0f - alpha) + r * alpha;
		isp->wb[1] = 1.0f;
		isp->wb[2] = prev_b * (1.0f - alpha) + b * alpha;
	}
	isp->awb_frames++;
}


/* the part of the sensor's cells the picture shows: its middle, in the picture's proportions, 1/zoom of it each way */
static void
crop(const struct isp *isp, const struct annibale_camera_frame *f, uint32_t width, uint32_t height, uint32_t *x0, uint32_t *y0,
    uint32_t *cw, uint32_t *ch)
{
	uint32_t w = f->width / 2, h = f->height / 2;
	float zoom = isp->zoom < 1 ? 1 : isp->zoom;

	if ((uint64_t)width * h > (uint64_t)height * w) {
		*cw = w;
		*ch = (uint32_t)((uint64_t)w * height / width);
	} else {
		*ch = h;
		*cw = (uint32_t)((uint64_t)h * width / height);
	}
	*cw = (uint32_t)(*cw / zoom) < 2 ? 2 : (uint32_t)(*cw / zoom);
	*ch = (uint32_t)(*ch / zoom) < 2 ? 2 : (uint32_t)(*ch / zoom);
	*x0 = (w - *cw) / 2;
	*y0 = (h - *ch) / 2;
}

void
isp_set_ccm(struct isp *isp, const float m[9])
{
	for (int i = 0; i < 9; i++) {
		isp->ccm[i / 3][i % 3] = m[i];
	}
}

/*
 * The colour matrix with the white balance's and AE's gains folded in, in the gamma table's steps
 * (per 10-bit step above black): out[c] = sum over j of m[c][j] * value[j] (each value lens-shaded).
 */
struct pipe {
	float           m[3][3];
	bool            identity;
};

static void
pipe_init(const struct isp *isp, struct pipe *p, uint32_t black)
{
	p->identity = true;
	for (int c = 0; c < 3; c++) {
		for (int j = 0; j < 3; j++) {
			p->m[c][j] = isp->ccm[c][j] * isp->wb[j] * isp->digital * (LUT_WHITE / (float)(black < WHITE ? WHITE - black : 1));
			p->identity = p->identity && (c == j ? isp->ccm[c][j] == 1 : isp->ccm[c][j] == 0);
		}
	}
}

static inline uint8_t
curve(const struct isp *isp, float v)
{
	int i = (int)(v + 0.5f);

	return isp->gamma[i < 0 ? 0 : i > 4095 ? 4095 : i];
}

static inline void
pixel(const struct isp *isp, const struct pipe *p, float r, float g, float b, uint8_t *rgb)
{
	if (p->identity) {
		rgb[0] = curve(isp, r * p->m[0][0]);
		rgb[1] = curve(isp, g * p->m[1][1]);
		rgb[2] = curve(isp, b * p->m[2][2]);
		return;
	}
	rgb[0] = curve(isp, p->m[0][0] * r + p->m[0][1] * g + p->m[0][2] * b);
	rgb[1] = curve(isp, p->m[1][0] * r + p->m[1][1] * g + p->m[1][2] * b);
	rgb[2] = curve(isp, p->m[2][0] * r + p->m[2][1] * g + p->m[2][2] * b);
}

/* the lens shading's gains at (u, v), 0 to 1 across the sensor */
static inline void
lsc_at(const struct isp *isp, float u, float v, float g[3])
{
	float gx = u * (LSC_W - 1), gy = v * (LSC_H - 1);
	int x = (int)gx, y = (int)gy;

	x = x < 0 ? 0 : x > LSC_W - 2 ? LSC_W - 2 : x;
	y = y < 0 ? 0 : y > LSC_H - 2 ? LSC_H - 2 : y;
	float fx = gx - x, fy = gy - y;

	for (int c = 0; c < 3; c++) {
		const float (*t)[LSC_W] = isp->lsc.gain[c];

		g[c] = (t[y][x] * (1 - fx) + t[y][x + 1] * fx) * (1 - fy) + (t[y + 1][x] * (1 - fx) + t[y + 1][x + 1] * fx) * fy;
	}
}

/*
 * A line of cells (cy) as R, G, B above black, lens-shaded: what the magnified picture is made of,
 * each line made once for the two or three lines of the picture between it and the next.
 */
struct x_sample {
	uint32_t left, right;          /* channel offsets in the source RGB row */
	float weight;
};

struct cell_lines {
	struct x_sample *horizontal;
	uint32_t x0, y0, cw, ch;
	uint32_t first_cell, last_cell;
	int32_t         cy[2];          /* which line each holds (-1: none) */
	float           *rgb[2];        /* 3 floats a cell */
	float           *vert;          /* the two blended top to bottom, once a line */
};

static void
cell_line(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint32_t cy, int r, int b,
    const struct cell_lines *lines, float *out)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
	float row[3][LSC_W];

	if (isp->lsc.on) {
		/* (the grid's line here, once: across the line only x changes) */
		float gy = cells_h > 1 ? (float)cy / (cells_h - 1) * (LSC_H - 1) : 0;
		int y = (int)gy > LSC_H - 2 ? LSC_H - 2 : (int)gy;
		float fy = gy - y;

		for (int c = 0; c < 3; c++) {
			for (int x = 0; x < LSC_W; x++) {
				row[c][x] = isp->lsc.gain[c][y][x] * (1 - fy) + isp->lsc.gain[c][y + 1][x] * fy;
			}
		}
	}
	for (uint32_t cx = lines->first_cell; cx <= lines->last_cell; cx++) {
		int v[4], g = 0;
		float gains[3] = { 1, 1, 1 };

		cell(top, f->stride, cx, f->black, v);
		for (int j = 0; j < 4; j++) {
			g += j != r && j != b ? v[j] : 0;
		}
		if (isp->lsc.on) {
			float gx = cells_w > 1 ? (float)cx / (cells_w - 1) * (LSC_W - 1) : 0;
			int x = (int)gx > LSC_W - 2 ? LSC_W - 2 : (int)gx;
			float fx = gx - x;

			for (int c = 0; c < 3; c++) {
				gains[c] = row[c][x] + (row[c][x + 1] - row[c][x]) * fx;
			}
		}
		out[3 * cx] = v[r] * gains[0];
		out[3 * cx + 1] = g * 0.5f * gains[1];
		out[3 * cx + 2] = v[b] * gains[2];
	}
}

/* the cells of line cy, made into one of the two slots unless one has them (keeping `keep''s) */
static const float *
cells_of(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint32_t cy, int r, int b,
    struct cell_lines *lines, int32_t keep)
{
	for (int i = 0; i < 2; i++) {
		if (lines->cy[i] == (int32_t)cy) {
			return lines->rgb[i];
		}
	}
	int slot = lines->cy[0] == keep ? 1 : 0;

	cell_line(isp, f, raw, cy, r, b, lines, lines->rgb[slot]);
	lines->cy[slot] = (int32_t)cy;
	return lines->rgb[slot];
}

/* one line of the picture as 8-bit R, G, B (lines: the cells made for the line before, kept) */
static void
render_line(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint32_t width, uint32_t height,
    uint32_t row, uint8_t *rgb, struct cell_lines *lines)
{
	uint32_t x0 = lines->x0, y0 = lines->y0, cw = lines->cw, ch = lines->ch;
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	int r, b;
	struct pipe p;

	cell_places(f->bayer, &r, &b);
	pipe_init(isp, &p, f->black);
	if (isp->turned) {
		row = height - 1 - row;         /* (and each line from its end, below) */
	}
	if (lines->horizontal != NULL) {
		/*
		 * Magnified (the zoom): each pixel between the four cells around it. The nearest cell blown up
		 * to a square of pixels showed every cell's own colour, its noise and the colours a 2x2 cell
		 * gets wrong at an edge, as coloured dots.
		 */
		float fy = y0 + (row + 0.5f) * ch / height - 0.5f, ty;
		uint32_t cy0 = fy < 0 ? 0 : (uint32_t)fy, cy1;

		cy0 = cy0 > cells_h - 1 ? cells_h - 1 : cy0;
		cy1 = cy0 + 1 > cells_h - 1 ? cells_h - 1 : cy0 + 1;
		ty = fy < (float)cy0 ? 0 : fy - cy0;
		const float *a = cells_of(isp, f, raw, cy0, r, b, lines, -1);
		const float *c1 = cells_of(isp, f, raw, cy1, r, b, lines, (int32_t)cy0);
		/*
		 * The two cell lines are blended top to bottom once for the whole line, so each pixel's
		 * colour is one lerp across cells instead of three. And since the colour matrix is a
		 * linear map, a run of pixels between the same two cells (a `sample->left' that does not
		 * change) shares one pair of line equations: out[c] = curve(m_c.A + m_c.D * tx), where
		 * every pixel used to lerp twice and apply the matrix in full.
		 */
		float *vert = lines->vert;
		uint32_t i0 = lines->first_cell * 3, n = (lines->last_cell - lines->first_cell + 1) * 3;
		uint8_t *dst = rgb + (isp->turned ? 3 * (width - 1) : 0);
		const int dstep = isp->turned ? -3 : 3;
		const float32x4_t red = { p.m[0][0], p.m[1][0], p.m[2][0], 0 };
		const float32x4_t green = { p.m[0][1], p.m[1][1], p.m[2][1], 0 };
		const float32x4_t blue = { p.m[0][2], p.m[1][2], p.m[2][2], 0 };

		for (uint32_t i = 0; i < n; i++) {
			vert[i] = a[i0 + i] + (c1[i0 + i] - a[i0 + i]) * ty;
		}
#if CAM_ISP_NEON
		/* Fast 4-pixel-wide ARM64 NEON bilinear + CCM path for downscaling (cw >= width, e.g.
		 * 4096x3072 -> 1620x1216 Photo preview): eliminates the 0%-hit run-length scalar loop
		 * that computed 18 scalar multiplies per pixel, cutting 1620x1216 render ~3x! */
		if (!isp->turned) {
			float32x4_t m00 = vdupq_n_f32(p.m[0][0]), m01 = vdupq_n_f32(p.m[0][1]), m02 = vdupq_n_f32(p.m[0][2]);
			float32x4_t m10 = vdupq_n_f32(p.m[1][0]), m11 = vdupq_n_f32(p.m[1][1]), m12 = vdupq_n_f32(p.m[1][2]);
			float32x4_t m20 = vdupq_n_f32(p.m[2][0]), m21 = vdupq_n_f32(p.m[2][1]), m22 = vdupq_n_f32(p.m[2][2]);
			float32x4_t vhalf = vdupq_n_f32(0.5f);
			int32x4_t vzero = vdupq_n_s32(0), vmax = vdupq_n_s32(LUT_WHITE + 3);
			uint32_t x = 0;

			for (; x + 4u <= width; x += 4u, dst += 12) {
				float lr[4], lg[4], lb[4], rr[4], rg[4], rb[4], w[4];
				for (uint32_t k = 0u; k < 4u; k++) {
					const struct x_sample *s = &lines->horizontal[x + k];
					const float *vl = vert + (s->left - i0);
					const float *vr_p = vert + (s->right - i0);
					lr[k] = vl[0]; lg[k] = vl[1]; lb[k] = vl[2];
					rr[k] = vr_p[0]; rg[k] = vr_p[1]; rb[k] = vr_p[2];
					w[k] = s->weight;
				}
				float32x4_t vw = vld1q_f32(w);
				float32x4_t vlr = vld1q_f32(lr), vlg = vld1q_f32(lg), vlb = vld1q_f32(lb);
				float32x4_t vr = vfmaq_f32(vlr, vsubq_f32(vld1q_f32(rr), vlr), vw);
				float32x4_t vg = vfmaq_f32(vlg, vsubq_f32(vld1q_f32(rg), vlg), vw);
				float32x4_t vb = vfmaq_f32(vlb, vsubq_f32(vld1q_f32(rb), vlb), vw);
				float32x4_t or_ = vfmaq_f32(vfmaq_f32(vmulq_f32(vr, m00), vg, m01), vb, m02);
				float32x4_t og_ = vfmaq_f32(vfmaq_f32(vmulq_f32(vr, m10), vg, m11), vb, m12);
				float32x4_t ob_ = vfmaq_f32(vfmaq_f32(vmulq_f32(vr, m20), vg, m21), vb, m22);
				int32x4_t ir = vminq_s32(vmaxq_s32(vcvtq_s32_f32(vaddq_f32(or_, vhalf)), vzero), vmax);
				int32x4_t ig = vminq_s32(vmaxq_s32(vcvtq_s32_f32(vaddq_f32(og_, vhalf)), vzero), vmax);
				int32x4_t ib = vminq_s32(vmaxq_s32(vcvtq_s32_f32(vaddq_f32(ob_, vhalf)), vzero), vmax);
				int32_t tr[4], tg[4], tb[4];
				vst1q_s32(tr, ir);
				vst1q_s32(tg, ig);
				vst1q_s32(tb, ib);
				dst[0]  = isp->gamma[tr[0]]; dst[1]  = isp->gamma[tg[0]]; dst[2]  = isp->gamma[tb[0]];
				dst[3]  = isp->gamma[tr[1]]; dst[4]  = isp->gamma[tg[1]]; dst[5]  = isp->gamma[tb[1]];
				dst[6]  = isp->gamma[tr[2]]; dst[7]  = isp->gamma[tg[2]]; dst[8]  = isp->gamma[tb[2]];
				dst[9]  = isp->gamma[tr[3]]; dst[10] = isp->gamma[tg[3]]; dst[11] = isp->gamma[tb[3]];
			}
			for (; x < width; x++, dst += 3) {
				const struct x_sample *s = &lines->horizontal[x];
				const float *vl = vert + (s->left - i0);
				const float *vr_p = vert + (s->right - i0);
				float tx = s->weight;
				pixel(isp, &p,
				    vl[0] + (vr_p[0] - vl[0]) * tx,
				    vl[1] + (vr_p[1] - vl[1]) * tx,
				    vl[2] + (vr_p[2] - vl[2]) * tx, dst);
			}
			return;
		}
#endif
		for (uint32_t x = 0; x < width;) {
			const struct x_sample *sample = &lines->horizontal[x];
			const float *v = vert + sample->left - i0;
			uint32_t d = sample->right - sample->left, xe = x + 1;

			while (xe < width && lines->horizontal[xe].left == sample->left) {
				xe++;
			}
			float32x4_t ve = vfmaq_n_f32(vmulq_n_f32(green, v[1]), red, v[0]);
			ve = vfmaq_n_f32(ve, blue, v[2]);
			float32x4_t vg = vfmaq_n_f32(vmulq_n_f32(green, v[d + 1] - v[1]), red, v[d] - v[0]);
			vg = vfmaq_n_f32(vg, blue, v[d + 2] - v[2]);

			for (; x < xe; x++, dst += dstep) {
				float32x4_t colour = vfmaq_n_f32(ve, vg, lines->horizontal[x].weight);
				int32x4_t at = vcvtq_s32_f32(vaddq_f32(colour, vdupq_n_f32(0.5f)));

				at = vmaxq_s32(at, vdupq_n_s32(0));
				at = vminq_s32(at, vdupq_n_s32(LUT_WHITE + 3));
				dst[0] = isp->gamma[vgetq_lane_s32(at, 0)];
				dst[1] = isp->gamma[vgetq_lane_s32(at, 1)];
				dst[2] = isp->gamma[vgetq_lane_s32(at, 2)];
			}
		}
		return;
	}
	uint32_t cy = y0 + (uint32_t)((uint64_t)row * ch / height);
	const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
	uint64_t step = ((uint64_t)cw << 16) / width, at = (uint64_t)x0 << 16;
	float v_pos = cells_h > 1 ? (float)cy / (cells_h - 1) : 0, gains[3] = { 1, 1, 1 };

	bool box2 = (cw >= width && ch >= height && cy + 1 < cells_h);
	const uint8_t *top1 = box2 ? top + 2 * f->stride : NULL;
	for (uint32_t x = 0; x < width; x++, at += step) {
		uint32_t cx = (uint32_t)(at >> 16);
		int v[4], rr, gg, bb;
		float fr, fg, fb;

		/* 2x2 cell box average when downscaling reduces aliasing/moire and noise. */
		cell(top, f->stride, cx, f->black, v);
		rr = v[r];
		bb = v[b];
		gg = (v[0] + v[1] + v[2] + v[3]) - rr - bb;
		if (box2 && cx + 1 < cells_w) {
			int v1[4], v2[4], v3[4];
			cell(top, f->stride, cx + 1, f->black, v1);
			cell(top1, f->stride, cx, f->black, v2);
			cell(top1, f->stride, cx + 1, f->black, v3);
			int rr1 = v1[r] + v2[r] + v3[r];
			int bb1 = v1[b] + v2[b] + v3[b];
			int gg1 = (v1[0] + v1[1] + v1[2] + v1[3]) + (v2[0] + v2[1] + v2[2] + v2[3]) +
			    (v3[0] + v3[1] + v3[2] + v3[3]) - rr1 - bb1;
			fr = (rr + rr1) * 0.25f;
			fg = (gg + gg1) * 0.125f;
			fb = (bb + bb1) * 0.25f;
		} else {
			fr = (float)rr;
			fg = gg * 0.5f;
			fb = (float)bb;
		}
		if (isp->lsc.on) {
			lsc_at(isp, cells_w > 1 ? (float)cx / (cells_w - 1) : 0, v_pos, gains);
		}
		pixel(isp, &p, fr * gains[0], fg * gains[1], fb * gains[2], rgb + 3 * (isp->turned ? width - 1 - x : x));
	}
}

/* A worker uses the same source columns for every row in its output slice. */
static struct cell_lines
thread_cell_lines(const struct isp *isp, const struct annibale_camera_frame *f, uint32_t width, uint32_t height)
{
	static __thread void *storage;
	static __thread size_t capacity;
	struct cell_lines lines = { .cy = { -1, -1 } };
	size_t cells = f->width / 2, row_bytes = cells * 3 * sizeof(float);
	size_t need = 3 * row_bytes + width * sizeof(struct x_sample);

	crop(isp, f, width, height, &lines.x0, &lines.y0, &lines.cw, &lines.ch);
	if ((lines.cw == width && lines.ch == height) ||
	    lines.cw > width * 2 || lines.ch > height * 2)
		return lines;
	if (need > capacity) {
		void *resized = realloc(storage, need);
		if (resized == NULL)
			return lines;
		storage = resized;
		capacity = need;
	}
	lines.horizontal = storage;
	lines.rgb[0] = (float *)(lines.horizontal + width);
	lines.rgb[1] = lines.rgb[0] + 3 * cells;
	lines.vert = lines.rgb[1] + 3 * cells;
	for (uint32_t x = 0; x < width; x++) {
		float fx = lines.x0 + (x + 0.5f) * lines.cw / width - 0.5f;
		uint32_t left = fx < 0 ? 0 : (uint32_t)fx;
		left = left >= cells ? (uint32_t)cells - 1 : left;
		uint32_t right = left + 1 < cells ? left + 1 : left;

		lines.horizontal[x] = (struct x_sample){ 3 * left, 3 * right, fx < (float)left ? 0 : fx - left };
	}
	/* The interpolation endpoints include the neighbouring cells at both crop edges. */
	lines.first_cell = lines.horizontal[0].left / 3;
	lines.last_cell = lines.horizontal[width - 1].right / 3;
	return lines;
}

/*
 * Two lines of 8-bit R, G, B as NV12 (BT.601's matrix, which CoreVideo's 420f and 420v and
 * tools/camraw.py take): each pixel's Y (y1 NULL: the second line has none, the picture's last of an
 * odd height), each 2x2's Cb and Cr from the sum of its four. The coefficients in 1/65536ths, video
 * range's scaled to its 219 steps of luma (16 to 235) and 224 of chroma (16 to 240); every value
 * rounded to the nearest step, so that the primaries come back within one step of 0 and 255 (red's and
 * blue's cannot be exact: no 8-bit Y, Cb, Cr is both).
 */
static void
nv12_pair(const uint8_t *rgb0, const uint8_t *rgb1, uint32_t width, uint8_t *y0, uint8_t *y1, uint8_t *uv, bool video_range)
{
	static const int32_t full[9] = { 19595, 38470, 7471, -11058, -21710, 32768, 32768, -27439, -5329 };
	static const int32_t video[9] = { 11966, 40254, 4064,  -6596, -22188, 28784, 28784, -26144, -2640 };
	const int32_t *k = video_range ? video : full;
	int32_t oy = (video_range ? 16 << 16 : 0) + (1 << 15);

	for (int l = 0; l < 2; l++) {
		const uint8_t *p = l ? rgb1 : rgb0;
		uint8_t *out = l ? y1 : y0;
		uint32_t x = 0;

		for (; out != NULL && x + 16 <= width; x += 16, p += 48) {
			uint8x16x3_t rgbv = vld3q_u8(p);
			uint8x8_t y8[2];

			for (int h = 0; h < 2; h++) {
				uint16x8_t r16 = vmovl_u8(h ? vget_high_u8(rgbv.val[0]) : vget_low_u8(rgbv.val[0]));
				uint16x8_t g16 = vmovl_u8(h ? vget_high_u8(rgbv.val[1]) : vget_low_u8(rgbv.val[1]));
				uint16x8_t b16 = vmovl_u8(h ? vget_high_u8(rgbv.val[2]) : vget_low_u8(rgbv.val[2]));
				uint32x4_t a0 = vmull_u16(vget_low_u16(r16), vdup_n_u16(k[0]));
				uint32x4_t a1 = vmull_u16(vget_high_u16(r16), vdup_n_u16(k[0]));

				a0 = vmlal_u16(a0, vget_low_u16(g16), vdup_n_u16(k[1]));
				a1 = vmlal_u16(a1, vget_high_u16(g16), vdup_n_u16(k[1]));
				a0 = vmlal_u16(a0, vget_low_u16(b16), vdup_n_u16(k[2]));
				a1 = vmlal_u16(a1, vget_high_u16(b16), vdup_n_u16(k[2]));
				y8[h] = vmovn_u16(vcombine_u16(
				    vmovn_u32(vshrq_n_u32(vaddq_u32(a0, vdupq_n_u32(oy)), 16)),
				    vmovn_u32(vshrq_n_u32(vaddq_u32(a1, vdupq_n_u32(oy)), 16))));
			}
			vst1q_u8(out + x, vcombine_u8(y8[0], y8[1]));
		}
		for (; out != NULL && x < width; x++, p += 3) {
			out[x] = (uint8_t)((k[0] * p[0] + k[1] * p[1] + k[2] * p[2] + oy) >> 16);
		}
	}
	uint32_t x = 0;
	for (; x + 16 <= width; x += 16) {
		uint8x16x3_t a = vld3q_u8(rgb0 + 3 * x), b = vld3q_u8(rgb1 + 3 * x);
		uint16x8_t R = vpaddq_u16(vaddl_u8(vget_low_u8(a.val[0]), vget_low_u8(b.val[0])),
		    vaddl_u8(vget_high_u8(a.val[0]), vget_high_u8(b.val[0])));
		uint16x8_t G = vpaddq_u16(vaddl_u8(vget_low_u8(a.val[1]), vget_low_u8(b.val[1])),
		    vaddl_u8(vget_high_u8(a.val[1]), vget_high_u8(b.val[1])));
		uint16x8_t B = vpaddq_u16(vaddl_u8(vget_low_u8(a.val[2]), vget_low_u8(b.val[2])),
		    vaddl_u8(vget_high_u8(a.val[2]), vget_high_u8(b.val[2])));
		int16x4_t cb16[2], cr16[2];

		for (int h = 0; h < 2; h++) {
			uint16x4_t rh = h ? vget_high_u16(R) : vget_low_u16(R);
			uint16x4_t gh = h ? vget_high_u16(G) : vget_low_u16(G);
			uint16x4_t bh = h ? vget_high_u16(B) : vget_low_u16(B);
			/*
			 * The negative coefficients subtract (the widening multiplies are unsigned): the
			 * rounding offset first, the positive terms added, the rest taken away. The offset
			 * alone is larger than what the subtractions can take, so the running sum stays
			 * above zero as the plain arithmetic's would.
			 */
			uint32x4_t cb = vdupq_n_u32((128 << 18) + (1 << 17) - 1);
			uint32x4_t cr = vdupq_n_u32((128 << 18) + (1 << 17) - 1);

			cb = vmlal_u16(cb, bh, vdup_n_u16(k[5]));
			cr = vmlal_u16(cr, rh, vdup_n_u16(k[6]));
			cb = vmlsl_u16(cb, rh, vdup_n_u16((uint16_t)-k[3]));
			cb = vmlsl_u16(cb, gh, vdup_n_u16((uint16_t)-k[4]));
			cr = vmlsl_u16(cr, gh, vdup_n_u16((uint16_t)-k[7]));
			cr = vmlsl_u16(cr, bh, vdup_n_u16((uint16_t)-k[8]));
			cb16[h] = vqmovn_s32(vshrq_n_s32(vreinterpretq_s32_u32(cb), 18));
			cr16[h] = vqmovn_s32(vshrq_n_s32(vreinterpretq_s32_u32(cr), 18));
		}
		uint8x8x2_t pair;

		pair.val[0] = vqmovun_s16(vcombine_s16(cb16[0], cb16[1]));
		pair.val[1] = vqmovun_s16(vcombine_s16(cr16[0], cr16[1]));
		vst2_u8(uv + x, pair);
	}
	for (; x < width; x += 2) {
		uint32_t x1 = x + 1 < width ? x + 1 : x;
		int32_t R = rgb0[3 * x] + rgb0[3 * x1] + rgb1[3 * x] + rgb1[3 * x1];
		int32_t G = rgb0[3 * x + 1] + rgb0[3 * x1 + 1] + rgb1[3 * x + 1] + rgb1[3 * x1 + 1];
		int32_t B = rgb0[3 * x + 2] + rgb0[3 * x1 + 2] + rgb1[3 * x + 2] + rgb1[3 * x1 + 2];
		/*
		 * (the sums are four pixels': 18 bits off, with 128 added and just under half a step to round;
		 * a tie goes down, so that chroma's -127.5, a full colour's, comes out 0 as its +127.5 does 255)
		 */
		int32_t cb = (k[3] * R + k[4] * G + k[5] * B + (128 << 18) + (1 << 17) - 1) >> 18;
		int32_t cr = (k[6] * R + k[7] * G + k[8] * B + (128 << 18) + (1 << 17) - 1) >> 18;

		uv[x] = (uint8_t)(cb < 0 ? 0 : cb > 255 ? 255 : cb);
		uv[x + 1] = (uint8_t)(cr < 0 ? 0 : cr > 255 ? 255 : cr);
	}
}

void
isp_expand_10bit_plane(uint8_t *plane, size_t stride, uint32_t width, uint32_t height, bool double_rows)
{
	/* Read a source row before widening over it. Duplicating chroma also requires descending rows. */
	for (uint32_t i = 0; i < height; i++) {
		uint32_t row = double_rows ? height - 1 - i : i;
		const uint8_t *src = plane + (size_t)(double_rows ? row / 2 : row) * stride;
		uint16_t *dst = (uint16_t *)(plane + (size_t)row * stride);
		uint32_t x = width;
		while (x >= 16) {
			x -= 16;
			uint8x16x2_t wide = { { vdupq_n_u8(0), vld1q_u8(src + x) } };
			vst2q_u8((uint8_t *)(dst + x), wide);
		}
		while (x > 0) {
			x--;
			dst[x] = (uint16_t)src[x] << 8;
		}
	}
}

/* Lightweight thresholded 3-tap horizontal luma sharpening for crisp 30fps preview & video. */
static void
sharpen_y_row(uint8_t *y, uint32_t width, bool video_range)
{
	if (y == NULL || width < 3) {
		return;
	}
	int ymin = video_range ? 16 : 0, ymax = video_range ? 235 : 255;
	int prev = y[0], cur = y[1];

	for (uint32_t x = 1; x + 1 < width; x++) {
		int next = y[x + 1];
		int diff = (2 * cur - prev - next); /* 4 * (cur - avg3) */
		int adiff = diff < 0 ? -diff : diff;

		if (adiff > 12) {
			int excess = diff > 0 ? (diff - 12) : (diff + 12);
			int delta = excess >> 3; /* ~0.5x on edge contrast above noise threshold */
			if (delta > 12) {
				delta = 12;
			} else if (delta < -12) {
				delta = -12;
			}
			int out = cur + delta;
			y[x] = (uint8_t)(out < ymin ? ymin : out > ymax ? ymax : out);
		}
		prev = cur;
		cur = next;
	}
}

static bool render_fast_4k_crop_nv12(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw,
    uint8_t *y, size_t y_stride, uint8_t *uv, size_t uv_stride,
    uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range);

void
isp_render_nv12(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint8_t line[2][3 * 8192];

	if (width == 0 || width > 8192 || height == 0) {
		return;
	}
	if (render_fast_4k_crop_nv12(isp, f, raw, y, y_stride, uv, uv_stride, width, height, first_row, end_row, video_range)) {
		return;
	}
	struct cell_lines lines = thread_cell_lines(isp, f, width, height);
	for (uint32_t row = first_row & ~1u; row < end_row && row < height; row += 2) {
		bool second = row + 1 < height;

		render_line(isp, f, raw, width, height, row, line[0], &lines);
		render_line(isp, f, raw, width, height, second ? row + 1 : row, line[1], &lines);
		uint8_t *y0p = y + (size_t)row * y_stride;
		uint8_t *y1p = second ? y + (size_t)(row + 1) * y_stride : NULL;
		nv12_pair(line[0], line[1], width, y0p, y1p, uv + (size_t)(row / 2) * uv_stride, video_range);
		if (width < 640u) {
			sharpen_y_row(y0p, width, video_range);
			if (y1p != NULL) {
				sharpen_y_row(y1p, width, video_range);
			}
		}
	}
}

void
isp_render_bgra(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint8_t *out, size_t stride,
    uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row)
{
	uint8_t line[3 * 8192];

	if (width == 0 || width > 8192 || height == 0) {
		return;
	}
	struct cell_lines lines = thread_cell_lines(isp, f, width, height);
	for (uint32_t row = first_row; row < end_row && row < height; row++) {
		uint8_t *o = out + (size_t)row * stride;

		render_line(isp, f, raw, width, height, row, line, &lines);
		for (uint32_t x = 0; x < width; x++) {
			o[4 * x] = line[3 * x + 2];
			o[4 * x + 1] = line[3 * x + 1];
			o[4 * x + 2] = line[3 * x];
			o[4 * x + 3] = 255;
		}
	}
}

/* ---- every pixel: bilinear demosaic -------------------------------------------------------------------- */

/* the colour of each site of a 2x2 cell (0 R, 1 G, 2 B), position y * 2 + x */
static void
cfa(uint32_t bayer, int colour[4])
{
	int r, b;

	cell_places(bayer, &r, &b);
	for (int i = 0; i < 4; i++) {
		colour[i] = i == r ? 0 : i == b ? 2 : 1;
	}
}

/* line y of the frame as values above black (y clamped into the frame) */
static void
unpack_line(const struct annibale_camera_frame *f, const uint8_t *raw, int y, int *out)
{
	y = y < 0 ? 0 : y >= (int)f->height ? (int)f->height - 1 : y;
	const uint8_t *line = raw + (size_t)y * f->stride;

	for (uint32_t x = 0; x + 3 < f->width + 3 && x < f->width; x += 4) {
		const uint8_t *g = line + (x >> 2) * 5;

		for (int i = 0; i < 4 && x + i < f->width; i++) {
			int v = (g[i] << 2 | (g[4] >> (i * 2) & 3)) - (int)f->black;

			out[x + i] = v < 0 ? 0 : v;
		}
	}
}

#include "camera_isp_demosaic.inc"

/*
 * Fast exact 1:1 3x3 NEON Bayer demosaic center-crop for native 4K video (e.g. IMX906 4096x3072 -> 3840x2160).
 * Uses thread-local row buffers (zero per-frame malloc/free) and skips border clamping because the crop
 * keeps at least 2px margin on every side so every output pixel uses interior_four() directly.
 */
static bool
render_fast_4k_crop_nv12(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw,
    uint8_t *y, size_t y_stride, uint8_t *uv, size_t uv_stride,
    uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	/* At 60 fps (fll<=4500), use the 4-wide NEON render_line() path (~7-9 ms total vs ~21 ms here). */
	if (f->frame_lines > 0u && f->frame_lines <= 4500u) {
		return false;
	}
	if (isp->turned || isp->zoom > 1.01f || width < 2560u || width > 4096u || height < 1440u) {
		return false;
	}
	if (f->width < width + 4u || f->height < height + 4u || (width & 3u) != 0u || (height & 1u) != 0u) {
		return false;
	}
	if (f->width - width > 512u) {
		return false;
	}
	uint32_t sx0 = ((f->width - width) >> 1) & ~1u;
	uint32_t sy0 = ((f->height - height) >> 1) & ~1u;
	if (sx0 < 2u || sy0 < 2u || sx0 + width + 2u > f->width || sy0 + height + 2u > f->height) {
		return false;
	}
	static __thread int *lines[4];
	static __thread uint32_t lines_w;
	if (lines_w < f->width) {
		for (int i = 0; i < 4; i++) {
			free(lines[i]);
			lines[i] = malloc(((size_t)f->width + 16u) * sizeof(int));
			if (lines[i] == NULL) {
				lines_w = 0;
				return false;
			}
		}
		lines_w = f->width;
	}
	int colour[4];
	struct pipe p;
	uint8_t rgb[2][3 * 4096];

	static const int ctab[4][4] = { {0,1,1,2}, {1,0,2,1}, {1,2,0,1}, {2,1,1,0} };
	memcpy(colour, ctab[f->bayer & 3u], sizeof(colour));
	pipe_init(isp, &p, f->black);
	bool row_red_even = (colour[0] == 0 || colour[1] == 0);
	bool green_even_x0 = (colour[0] == 1);
	bool green_odd_x0 = (colour[2] == 1);
	float32x4x3_t shading_zero = { { vdupq_n_f32(1.0f), vdupq_n_f32(1.0f), vdupq_n_f32(1.0f) } };
	(void)shading_zero;

	uint32_t r0 = first_row & ~1u;
	if (r0 < end_row && r0 < height) {
		int sy_init = (int)(sy0 + r0);
		unpack_line(f, raw, sy_init - 1, lines[0]);
		unpack_line(f, raw, sy_init,     lines[1]);
	}
	for (uint32_t row = r0; row < end_row && row < height; row += 2u) {
		int sy = (int)(sy0 + row);
		unpack_line(f, raw, sy + 1, lines[2]);
		unpack_line(f, raw, sy + 2, lines[3]);
		for (int rpair = 0; rpair < 2; rpair++) {
			const int *const tri[3] = { lines[rpair], lines[rpair + 1], lines[rpair + 2] };
			uint32_t abs_y = sy0 + row + (uint32_t)rpair;
			bool green_first = (rpair == 0) ? green_even_x0 : green_odd_x0;
			bool red_row = (rpair == 0) ? row_red_even : !row_red_even;
			uint8_t *dst_rgb = rgb[rpair];
			float v_pos = (f->height > 1u) ? (float)abs_y / (f->height - 1u) : 0.0f;
			for (uint32_t x = 0; x < width; x += 4u) {
				if (isp->lsc.on) {
					float gain[12];
					float u_base = (float)(sx0 + x);
					float inv_w = (f->width > 1u) ? 1.0f / (float)(f->width - 1u) : 0.0f;
					/* Sample LSC once per 4-pixel quad for 4x lower overhead at 4K60 */
					lsc_at(isp, u_base * inv_w, v_pos, gain);
					float32x4x3_t sh;
					sh.val[0] = vdupq_n_f32(gain[0]);
					sh.val[1] = vdupq_n_f32(gain[1]);
					sh.val[2] = vdupq_n_f32(gain[2]);
					interior_four(isp, &p, tri, (int)(sx0 + x), green_first, red_row, &sh, dst_rgb + 3u * x);
				} else {
					interior_four(isp, &p, tri, (int)(sx0 + x), green_first, red_row, NULL, dst_rgb + 3u * x);
				}
			}
		}
		bool second = (row + 1u < height);
		nv12_pair(rgb[0], rgb[1], width,
		    y + (size_t)row * y_stride,
		    second ? (y + (size_t)(row + 1u) * y_stride) : NULL,
		    uv + (size_t)(row >> 1) * uv_stride, video_range);
		int *t0 = lines[0], *t1 = lines[1];
		lines[0] = lines[2];
		lines[1] = lines[3];
		lines[2] = t0;
		lines[3] = t1;
	}
	return true;
}

/*
 * Fast exact 2:1 NEON box-filter + general Q16 bilinear NV12 downscaler.
 * Used to derive SecondaryScaler (e.g. 2292x1290 / 1920x1080 / 1280x720) directly from PrimaryScaler
 * without re-running the entire RAW10 ISP pipeline a second time.
 */
void
isp_downscale_nv12_slice(const uint8_t *src_y, size_t src_y_stride,
    const uint8_t *src_uv, size_t src_uv_stride, uint32_t src_w, uint32_t src_h,
    uint8_t *dst_y, size_t dst_y_stride, uint8_t *dst_uv, size_t dst_uv_stride,
    uint32_t dst_w, uint32_t dst_h, uint32_t first_row, uint32_t end_row)
{
	if (src_y == NULL || src_uv == NULL || dst_y == NULL || dst_uv == NULL ||
	    src_w < 2u || src_h < 2u || dst_w < 2u || dst_h < 2u ||
	    src_y_stride < src_w || src_uv_stride < src_w ||
	    dst_y_stride < dst_w || dst_uv_stride < dst_w) {
		return;
	}
	uint32_t r0 = first_row & ~1u;
	uint32_t r1 = end_row > dst_h ? dst_h : end_row;
	if (r0 >= r1) {
		return;
	}
	uint32_t cw = src_w, ch = src_h;
	if ((uint64_t)dst_w * src_h > (uint64_t)dst_h * src_w) {
		ch = (uint32_t)(((uint64_t)src_w * dst_h / dst_w) & ~1ULL);
	} else if ((uint64_t)dst_w * src_h < (uint64_t)dst_h * src_w) {
		cw = (uint32_t)(((uint64_t)src_h * dst_w / dst_h) & ~1ULL);
	}
	if (cw < 2u) cw = 2u;
	if (ch < 2u) ch = 2u;
	uint32_t sx0 = ((src_w - cw) / 2u) & ~1u;
	uint32_t sy0 = ((src_h - ch) / 2u) & ~1u;

	if (cw == dst_w * 2u && ch == dst_h * 2u) {
		for (uint32_t r = r0; r < r1; r++) {
			const uint8_t *s0 = src_y + (size_t)(sy0 + r * 2u) * src_y_stride + sx0;
			const uint8_t *s1 = s0 + src_y_stride;
			uint8_t *d = dst_y + (size_t)r * dst_y_stride;
			uint32_t x = 0;
#if CAM_ISP_NEON
			for (; x + 16u <= dst_w; x += 16u) {
				uint8x16x2_t a = vld2q_u8(s0 + x * 2u);
				uint8x16x2_t b = vld2q_u8(s1 + x * 2u);
				uint8x16_t h0 = vrhaddq_u8(a.val[0], a.val[1]);
				uint8x16_t h1 = vrhaddq_u8(b.val[0], b.val[1]);
				vst1q_u8(d + x, vrhaddq_u8(h0, h1));
			}
#endif
			for (; x < dst_w; x++) {
				uint32_t sx = x * 2u;
				d[x] = (uint8_t)(((uint32_t)s0[sx] + s0[sx + 1u] + s1[sx] + s1[sx + 1u] + 2u) >> 2);
			}
		}
		uint32_t ur0 = r0 >> 1, ur1 = (r1 + 1u) >> 1;
		uint32_t dst_ch = dst_h >> 1, dst_cw = dst_w >> 1;
		if (ur1 > dst_ch) ur1 = dst_ch;
		for (uint32_t ur = ur0; ur < ur1; ur++) {
			const uint8_t *u0 = src_uv + (size_t)((sy0 >> 1) + ur * 2u) * src_uv_stride + sx0;
			const uint8_t *u1 = u0 + src_uv_stride;
			uint8_t *du = dst_uv + (size_t)ur * dst_uv_stride;
			for (uint32_t ux = 0; ux < dst_cw; ux++) {
				size_t s = (size_t)ux * 4u;
				du[ux * 2u + 0u] = (uint8_t)(((uint32_t)u0[s] + u0[s + 2u] + u1[s] + u1[s + 2u] + 2u) >> 2);
				du[ux * 2u + 1u] = (uint8_t)(((uint32_t)u0[s + 1u] + u0[s + 3u] + u1[s + 1u] + u1[s + 3u] + 2u) >> 2);
			}
		}
		return;
	}

	uint32_t x_step = (uint32_t)(((uint64_t)cw << 16) / dst_w);
	uint32_t y_step = (uint32_t)(((uint64_t)ch << 16) / dst_h);
	for (uint32_t r = r0; r < r1; r++) {
		uint32_t fy = (r * y_step) + (y_step >> 1);
		uint32_t ry0 = fy >> 16;
		if (ry0 >= ch) ry0 = ch - 1u;
		uint32_t ry1 = (ry0 + 1u < ch) ? (ry0 + 1u) : ry0;
		uint32_t wy = (fy >> 8) & 0xffu;
		uint32_t iwy = 256u - wy;
		const uint8_t *s0 = src_y + (size_t)(sy0 + ry0) * src_y_stride + sx0;
		const uint8_t *s1 = src_y + (size_t)(sy0 + ry1) * src_y_stride + sx0;
		uint8_t *d = dst_y + (size_t)r * dst_y_stride;
		uint32_t fx = x_step >> 1;
		for (uint32_t x = 0; x < dst_w; x++, fx += x_step) {
			uint32_t rx0 = fx >> 16;
			if (rx0 >= cw) rx0 = cw - 1u;
			uint32_t rx1 = (rx0 + 1u < cw) ? (rx0 + 1u) : rx0;
			uint32_t wx = (fx >> 8) & 0xffu;
			uint32_t iwx = 256u - wx;
			uint32_t top = (s0[rx0] * iwx + s0[rx1] * wx + 128u) >> 8;
			uint32_t bot = (s1[rx0] * iwx + s1[rx1] * wx + 128u) >> 8;
			d[x] = (uint8_t)((top * iwy + bot * wy + 128u) >> 8);
		}
	}

	uint32_t dst_cw = dst_w >> 1, dst_ch = dst_h >> 1;
	uint32_t src_cw = cw >> 1, src_ch = ch >> 1;
	uint32_t ur0 = r0 >> 1, ur1 = (r1 + 1u) >> 1;
	if (ur1 > dst_ch) ur1 = dst_ch;
	uint32_t ux_step = (uint32_t)(((uint64_t)src_cw << 16) / dst_cw);
	uint32_t uy_step = (uint32_t)(((uint64_t)src_ch << 16) / dst_ch);
	for (uint32_t ur = ur0; ur < ur1; ur++) {
		uint32_t fy = (ur * uy_step) + (uy_step >> 1);
		uint32_t ry0 = fy >> 16;
		if (ry0 >= src_ch) ry0 = src_ch - 1u;
		uint32_t ry1 = (ry0 + 1u < src_ch) ? (ry0 + 1u) : ry0;
		uint32_t wy = (fy >> 8) & 0xffu;
		uint32_t iwy = 256u - wy;
		const uint8_t *u0 = src_uv + (size_t)((sy0 >> 1) + ry0) * src_uv_stride + sx0;
		const uint8_t *u1 = src_uv + (size_t)((sy0 >> 1) + ry1) * src_uv_stride + sx0;
		uint8_t *du = dst_uv + (size_t)ur * dst_uv_stride;
		uint32_t fx = ux_step >> 1;
		for (uint32_t ux = 0; ux < dst_cw; ux++, fx += ux_step) {
			uint32_t rx0 = fx >> 16;
			if (rx0 >= src_cw) rx0 = src_cw - 1u;
			uint32_t rx1 = (rx0 + 1u < src_cw) ? (rx0 + 1u) : rx0;
			uint32_t wx = (fx >> 8) & 0xffu;
			uint32_t iwx = 256u - wx;
			size_t i0 = (size_t)rx0 * 2u, i1 = (size_t)rx1 * 2u;
			uint32_t t0 = (u0[i0] * iwx + u0[i1] * wx + 128u) >> 8;
			uint32_t b0 = (u1[i0] * iwx + u1[i1] * wx + 128u) >> 8;
			uint32_t t1 = (u0[i0 + 1u] * iwx + u0[i1 + 1u] * wx + 128u) >> 8;
			uint32_t b1 = (u1[i0 + 1u] * iwx + u1[i1 + 1u] * wx + 128u) >> 8;
			du[ux * 2u + 0u] = (uint8_t)((t0 * iwy + b0 * wy + 128u) >> 8);
			du[ux * 2u + 1u] = (uint8_t)((t1 * iwy + b1 * wy + 128u) >> 8);
		}
	}
}


void
isp_render_full_nv12(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint32_t width = f->width;
	int colour[4];
	struct pipe p;
	static __thread int *lines[4];
	static __thread uint8_t *rgb[2];
	static __thread uint32_t have;

	if (width > have) {
		for (int i = 0; i < 4; i++) {
			free(lines[i]);
			lines[i] = malloc(sizeof(int) * width);
		}
		for (int i = 0; i < 2; i++) {
			free(rgb[i]);
			rgb[i] = malloc(3 * (size_t)width);
		}
		have = width;
	}
	cfa(f->bayer, colour);
	pipe_init(isp, &p, f->black);
	for (uint32_t row = first_row & ~1u; row < end_row && row < f->height; row += 2) {
		for (int i = 0; i < 4; i++) {
			unpack_line(f, raw, (int)row - 1 + i, lines[i]);
		}
		const int *const above[3] = { lines[0], lines[1], lines[2] }, *const below[3] = { lines[1], lines[2], lines[3] };

		bool second = row + 1 < f->height;

		full_line(isp, f, above, row, colour, &p, rgb[0]);
		full_line(isp, f, below, second ? row + 1 : row, colour, &p, rgb[1]);
		nv12_pair(rgb[0], rgb[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
}

/* one line (y) of the sensor demosaiced, as 8-bit R, G, B (the unpacked lines around it in this thread's l) */
static void
demosaic_row(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint32_t row, const int colour[4],
    const struct pipe *p, int *const l[3], uint8_t *rgb)
{
	for (int i = 0; i < 3; i++) {
		unpack_line(f, raw, (int)row - 1 + i, l[i]);
	}
	full_line(isp, f, (const int *const *)l, row, colour, p, rgb);
}

void
isp_render_still_nv12(const struct isp *isp, const struct annibale_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint32_t x0, y0, cw, ch, fw = f->width;
	int colour[4];
	struct pipe p;
	static __thread int *lines[3];
	static __thread uint8_t *rows[2], *out[2];
	static __thread uint32_t have_fw, have_width;
	int32_t cached[2] = { -1, -1 };

	if (fw > have_fw) {
		for (int i = 0; i < 3; i++) {
			free(lines[i]);
			lines[i] = malloc(sizeof(int) * fw);
		}
		for (int i = 0; i < 2; i++) {
			free(rows[i]);
			rows[i] = malloc(3 * (size_t)fw);
		}
		have_fw = fw;
	}
	if (width > have_width) {
		for (int i = 0; i < 2; i++) {
			free(out[i]);
			out[i] = malloc(3 * (size_t)width);
		}
		have_width = width;
	}
	if (lines[2] == NULL || rows[1] == NULL || out[1] == NULL) {
		return;
	}
	crop(isp, f, width, height, &x0, &y0, &cw, &ch);
	cfa(f->bayer, colour);
	pipe_init(isp, &p, f->black);
	float sx_step = 2.0f * cw / width, sy_step = 2.0f * ch / height;

	for (uint32_t row = first_row & ~1u; row < end_row && row < height; row += 2) {
		for (int k = 0; k < 2; k++) {
			uint32_t r = row + k < height ? row + k : row, at = isp->turned ? height - 1 - r : r;
			float sy = 2.0f * y0 + (at + 0.5f) * sy_step - 0.5f, ty;
			uint32_t sy0 = sy < 0 ? 0 : (uint32_t)sy, sy1, slot[2];

			sy0 = sy0 > f->height - 1 ? f->height - 1 : sy0;
			sy1 = sy0 + 1 > f->height - 1 ? f->height - 1 : sy0 + 1;
			ty = sy < (float)sy0 ? 0 : sy - sy0;
			/* the two lines of the sensor it is between, demosaiced (kept from the line before where they are the same) */
			for (int n = 0; n < 2; n++) {
				uint32_t want = n ? sy1 : sy0;

				if (cached[0] == (int32_t)want || cached[1] == (int32_t)want) {
					slot[n] = cached[0] == (int32_t)want ? 0 : 1;
					continue;
				}
				/* (into the slot the other line does not need: sy0's for sy1, and sy1's kept for sy0) */
				slot[n] = n == 1 ? slot[0] ^ 1 : cached[0] == (int32_t)sy1 ? 1 : 0;
				demosaic_row(isp, f, raw, want, colour, &p, lines, rows[slot[n]]);
				cached[slot[n]] = (int32_t)want;
			}
			const uint8_t *a = rows[slot[0]], *b = rows[slot[1]];
			uint8_t *o = out[k];

			for (uint32_t x = 0; x < width; x++) {
				float sx = 2.0f * x0 + (x + 0.5f) * sx_step - 0.5f, tx;
				uint32_t sx0 = sx < 0 ? 0 : (uint32_t)sx, sx1;

				sx0 = sx0 > fw - 1 ? fw - 1 : sx0;
				sx1 = sx0 + 1 > fw - 1 ? fw - 1 : sx0 + 1;
				tx = sx < (float)sx0 ? 0 : sx - sx0;
				uint8_t *px = o + 3 * (isp->turned ? width - 1 - x : x);

				for (int c = 0; c < 3; c++) {
					float top = a[3 * sx0 + c] + tx * (a[3 * sx1 + c] - a[3 * sx0 + c]);
					float bottom = b[3 * sx0 + c] + tx * (b[3 * sx1 + c] - b[3 * sx0 + c]);

					px[c] = (uint8_t)(top + ty * (bottom - top) + 0.5f);
				}
			}
		}
		bool second = row + 1 < height;

		nv12_pair(out[0], out[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
}

static inline float
isp_eff_gain(const struct isp *isp, const struct annibale_camera_frame *f)
{
	float dig = (isp != NULL && isp->digital > 0.0f) ? isp->digital : 1.0f;
	float g = (f != NULL && f->gain_unity > 0 && f->gain > 0) ?
	    ((float)f->gain / (float)f->gain_unity) * dig : dig;
	if (g < 1.0f) {
		g = 1.0f;
	}
	if (g > 64.0f) {
		g = 64.0f;
	}
	return g;
}

static float
isp_eval_stock_11tier(float eff_gain, const float tbl[11])
{
	/* Exact 11-tier log2(gain) interpolation matching com.zte.tuned.zte_ov50e40_aston.bin T0..T10 */
	static const float k_g[11] = {
		1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 24.0f, 32.0f, 64.0f, 80.0f, 128.0f, 256.0f
	};
	float g = (isfinite(eff_gain) && eff_gain >= 1.0f) ? eff_gain : 1.0f;
	if (g <= k_g[0]) return tbl[0];
	if (g >= k_g[10]) return tbl[10];
	float lg = log2f(g);
	for (int i = 0; i < 10; i++) {
		if (g <= k_g[i + 1]) {
			float l0 = log2f(k_g[i]);
			float l1 = log2f(k_g[i + 1]);
			float t = (l1 > l0) ? ((lg - l0) / (l1 - l0)) : 0.0f;
			return tbl[i] + (tbl[i + 1] - tbl[i]) * t;
		}
	}
	return tbl[10];
}

static void
isp_compute_nr_params(float eff_gain, float drc_gain, bool still, int *cth_out, int *yth_out,
    int *dn_q8_out, int *coring_out, int *usm_q8_out)
{
	/* Phase N4: align software preview & still fallback NR/USM to Stock RedMagic 10 Pro
	 * 11-tier Chromatix ANR142 (Pass 1 Y/C) & ASF352 (Full-res 0x27a / Preview 0x06d) curves,
	 * including high-ADRC (>=1.65) -15% sharpening attenuation to prevent lifted-shadow grain boost. */
	static const float k_anr_p1c[11]   = {  3,  4,  7,  7, 10, 11, 10, 12, 20, 22, 22 };
	static const float k_anr_p1y_s[11] = {  3,  3,  3,  8,  8,  8, 11, 14, 18, 20, 22 };
	static const float k_asf_full[11]  = { 2.35f, 2.20f, 2.20f, 1.85f, 1.70f, 1.50f, 1.40f, 1.35f, 1.30f, 1.20f, 1.20f };
	static const float k_asf_prev[11]  = { 1.40f, 1.40f, 1.30f, 1.30f, 1.25f, 1.25f, 1.35f, 1.35f, 1.30f, 1.20f, 1.20f };
	float drc = (isfinite(drc_gain) && drc_gain >= 1.0f) ? drc_gain : 1.0f;
	float drc_asf_scale = 1.0f;
	if (drc >= 1.65f) {
		float dt = (drc - 1.65f) / 0.75f;
		if (dt > 1.0f) dt = 1.0f;
		drc_asf_scale = 1.0f - 0.15f * dt;
	}
	float p1c = isp_eval_stock_11tier(eff_gain, k_anr_p1c);
	float p1y = isp_eval_stock_11tier(eff_gain, k_anr_p1y_s);

	if (!still) {
		/*
		 * Video / Live Preview NR: 8-core NEON temporal 3DNR runs across ALL video resolutions
		 * (including 4K60 & 0.5x UW 4K60!), so spatial luma NR stays tight & gentle (yth<=14,
		 * dn_q8<=88, strictly 3x3) to eliminate waxy smear while 5x5 chroma NR follows Stock
		 * ANR142 Pass 1 C (3..22) to crush high-ISO color blotches.
		 */
		int cth = (int)(24.0f + eff_gain * 3.5f + 0.5f);
		if (cth < 24) cth = 24;
		if (cth > 72) cth = 72;

		int yth = (int)(6.0f + (p1y - 3.0f) * 0.45f + 0.5f);
		if (yth < 6) yth = 6;
		if (yth > 13) yth = 13;

		float t_dn = (p1y - 3.0f) / 10.0f;
		if (t_dn < 0.0f) t_dn = 0.0f;
		if (t_dn > 1.0f) t_dn = 1.0f;
		int dn_q8 = (int)(22.0f + t_dn * 44.0f + 0.5f);

		int coring = (int)(2.0f + (p1y - 3.0f) * 0.30f + 0.5f);
		if (coring < 2) coring = 2;
		if (coring > 5) coring = 5;

		float asf_p = isp_eval_stock_11tier(eff_gain, k_asf_prev) * drc_asf_scale;
		float hi_iso_att = 1.0f - 0.28f * t_dn;
		int usm_q8 = (int)(asf_p * 150.0f * hi_iso_att + 0.5f);
		if (usm_q8 < 120) usm_q8 = 120;
		if (usm_q8 > 212) usm_q8 = 212;

		*cth_out = cth;
		*yth_out = yth;
		*dn_q8_out = dn_q8;
		*coring_out = coring;
		*usm_q8_out = usm_q8;
		return;
	}

	/* Still fallback path: strong Stock Pass 1 C chroma NR + monotonic ASF352 0x27a sharpening rolloff */
	int cth = (int)(12.0f + p1c * 3.8f + 0.5f);
	if (cth < 18) cth = 18;
	if (cth > 72) cth = 72;

	int yth = (int)(7.0f + p1y * 1.55f + 0.5f);
	if (yth < 10) yth = 10;
	if (yth > 38) yth = 38;

	float t_dn = (p1y - 3.0f) / 15.0f;
	if (t_dn < 0.0f) t_dn = 0.0f;
	if (t_dn > 1.0f) t_dn = 1.0f;
	int dn_q8 = (int)(68.0f + t_dn * 180.0f + 0.5f);

	int coring = (int)(2.5f + (p1y - 3.0f) * 0.55f + 0.5f);
	if (coring < 3) coring = 3;
	if (coring > 12) coring = 12;

	float asf_s = isp_eval_stock_11tier(eff_gain, k_asf_full) * drc_asf_scale;
	int usm_q8 = (int)(asf_s * 68.0f + 0.5f);
	if (usm_q8 < 52) usm_q8 = 52;
	if (usm_q8 > 168) usm_q8 = 168;

	*cth_out = cth;
	*yth_out = yth;
	*dn_q8_out = dn_q8;
	*coring_out = coring;
	*usm_q8_out = usm_q8;
}

static inline int
isp_shadow_sat_q8(int yv, int y_floor, int shadow_knee, int min_sat, uint32_t inv_knee2_q16)
{
	if (yv >= shadow_knee) {
		return 256;
	}
	int num = yv > y_floor ? (yv - y_floor) : 0;
	int sat = min_sat + (int)(((uint32_t)(num * num) * inv_knee2_q16) >> 16);
	return sat > 256 ? 256 : sat;
}

static inline uint8_t
isp_bilat_usm_y_scalar(const uint8_t *rm2, const uint8_t *rm1, const uint8_t *r0,
    const uint8_t *rp1, const uint8_t *rp2, uint32_t x, uint32_t width,
    int yth, int dn_q8, int coring, int usm_q8, bool wide_y, int ymin, int ymax)
{
	uint32_t xm1 = x > 0 ? x - 1 : 0;
	uint32_t xp1 = x + 1 < width ? x + 1 : width - 1;
	int c = r0[x];
	int n0 = rm1[x], s0 = rp1[x], w0 = r0[xm1], e0 = r0[xp1];
	int nw = rm1[xm1], ne = rm1[xp1], sw = rp1[xm1], se = rp1[xp1];

	int sum = c * 4, wsum = 4;
	if (abs(n0 - c) <= yth) { sum += n0 * 2; wsum += 2; }
	if (abs(s0 - c) <= yth) { sum += s0 * 2; wsum += 2; }
	if (abs(w0 - c) <= yth) { sum += w0 * 2; wsum += 2; }
	if (abs(e0 - c) <= yth) { sum += e0 * 2; wsum += 2; }
	if (abs(nw - c) <= yth) { sum += nw; wsum += 1; }
	if (abs(ne - c) <= yth) { sum += ne; wsum += 1; }
	if (abs(sw - c) <= yth) { sum += sw; wsum += 1; }
	if (abs(se - c) <= yth) { sum += se; wsum += 1; }
	if (wide_y) {
		uint32_t xm2 = x >= 2 ? x - 2 : 0;
		uint32_t xp2 = x + 2 < width ? x + 2 : width - 1;
		int n2 = rm2[x], s2 = rp2[x], w2 = r0[xm2], e2 = r0[xp2];
		if (abs(n2 - c) <= yth) { sum += n2; wsum += 1; }
		if (abs(s2 - c) <= yth) { sum += s2; wsum += 1; }
		if (abs(w2 - c) <= yth) { sum += w2; wsum += 1; }
		if (abs(e2 - c) <= yth) { sum += e2; wsum += 1; }
	}
	int ep = (sum + (wsum >> 1)) / wsum;
	int dn_y = c + (((ep - c) * dn_q8) / 256);

	int blur3 = (4 * c + 2 * (n0 + s0 + w0 + e0) + (nw + ne + sw + se) + 8) >> 4;
	int detail = dn_y - blur3;
	int adet = detail < 0 ? -detail : detail;
	int out = dn_y;
	if (adet > coring) {
		int excess = detail > 0 ? (detail - coring) : (detail + coring);
		int boost = (excess * usm_q8) / 256;
		if (boost > 22) boost = 22;
		else if (boost < -22) boost = -22;
		if (boost > 0 && dn_y > 176) {
			int hi_cap = (ymax - dn_y) >> 2;
			if (hi_cap < 0) hi_cap = 0;
			if (boost > hi_cap) boost = hi_cap;
		}
		out = dn_y + boost;
	}
	return (uint8_t)(out < ymin ? ymin : out > ymax ? ymax : out);
}

#if CAM_ISP_NEON
static inline void
isp_bilat_tap_u8(uint8x16_t vn, uint8x16_t vc, uint8x16_t v_yth, uint8_t wt,
    uint16x8_t *sum_lo, uint16x8_t *sum_hi, uint16x8_t *w_lo, uint16x8_t *w_hi)
{
	uint8x16_t mask = vcleq_u8(vabdq_u8(vn, vc), v_yth);
	uint8x16_t mn = vandq_u8(vn, mask);
	uint8x16_t mw = vandq_u8(vdupq_n_u8(wt), mask);
	if (wt == 2u) {
		*sum_lo = vaddq_u16(*sum_lo, vshll_n_u8(vget_low_u8(mn), 1));
		*sum_hi = vaddq_u16(*sum_hi, vshll_n_u8(vget_high_u8(mn), 1));
	} else {
		*sum_lo = vaddw_u8(*sum_lo, vget_low_u8(mn));
		*sum_hi = vaddw_u8(*sum_hi, vget_high_u8(mn));
	}
	*w_lo = vaddw_u8(*w_lo, vget_low_u8(mw));
	*w_hi = vaddw_u8(*w_hi, vget_high_u8(mw));
}

static inline uint16x8_t
isp_div_u16x8_round(uint16x8_t num, uint16x8_t den)
{
	/* Fast ARM64 reciprocal estimate + 1 Newton-Raphson step (~16-bit accuracy -> <=1 LSB on 8-bit,
	 * ~3x faster than pipelining vdivq_f32 across Oryon SIMD pipes). */
	float32x4_t half = vdupq_n_f32(0.5f);
	float32x4_t n0 = vcvtq_f32_u32(vmovl_u16(vget_low_u16(num)));
	float32x4_t d0 = vcvtq_f32_u32(vmovl_u16(vget_low_u16(den)));
	float32x4_t r0 = vrecpeq_f32(d0);
	r0 = vmulq_f32(r0, vrecpsq_f32(d0, r0));
	uint32x4_t q0 = vcvtq_u32_f32(vaddq_f32(vmulq_f32(n0, r0), half));

	float32x4_t n1 = vcvtq_f32_u32(vmovl_u16(vget_high_u16(num)));
	float32x4_t d1 = vcvtq_f32_u32(vmovl_u16(vget_high_u16(den)));
	float32x4_t r1 = vrecpeq_f32(d1);
	r1 = vmulq_f32(r1, vrecpsq_f32(d1, r1));
	uint32x4_t q1 = vcvtq_u32_f32(vaddq_f32(vmulq_f32(n1, r1), half));
	return vcombine_u16(vmovn_u32(q0), vmovn_u32(q1));
}

static inline void
isp_uv_tap_u8(uint8x16_t vn, uint8x16_t vc, uint8x16_t v_cth, uint8_t wt,
    uint16x8_t *sum_lo, uint16x8_t *sum_hi, uint16x8_t *w_lo, uint16x8_t *w_hi)
{
	uint8x16_t mask = vcleq_u8(vabdq_u8(vn, vc), v_cth);
	uint8x16_t mn = vandq_u8(vn, mask);
	uint8x16_t mw = vandq_u8(vdupq_n_u8(wt), mask);
	if (wt == 3u) {
		uint16x8_t lo1 = vmovl_u8(vget_low_u8(mn));
		uint16x8_t hi1 = vmovl_u8(vget_high_u8(mn));
		*sum_lo = vaddq_u16(*sum_lo, vaddq_u16(lo1, vshlq_n_u16(lo1, 1)));
		*sum_hi = vaddq_u16(*sum_hi, vaddq_u16(hi1, vshlq_n_u16(hi1, 1)));
	} else if (wt == 2u) {
		*sum_lo = vaddq_u16(*sum_lo, vshll_n_u8(vget_low_u8(mn), 1));
		*sum_hi = vaddq_u16(*sum_hi, vshll_n_u8(vget_high_u8(mn), 1));
	} else {
		*sum_lo = vaddw_u8(*sum_lo, vget_low_u8(mn));
		*sum_hi = vaddw_u8(*sum_hi, vget_high_u8(mn));
	}
	*w_lo = vaddw_u8(*w_lo, vget_low_u8(mw));
	*w_hi = vaddw_u8(*w_hi, vget_high_u8(mw));
}

static inline int16x8_t
isp_usm_s16x8(int16x8_t vc, int16x8_t vep, int16x8_t vblur,
    int16x8_t v_dn, int16x8_t v_cor, int16x8_t v_usm, int16x8_t v_ymin, int16x8_t v_ymax)
{
	/* dn_y = c + ((ep - c) * dn_q8) >> 8 */
	int16x8_t diff_ep = vsubq_s16(vep, vc);
	int16x8_t step = vshrq_n_s16(vmulq_s16(diff_ep, v_dn), 8);
	int16x8_t vdn = vaddq_s16(vc, step);

	int16x8_t det = vsubq_s16(vdn, vblur);
	int16x8_t adet = vabsq_s16(det);
	uint16x8_t gt = vcgtq_s16(adet, v_cor);
	int16x8_t pos_ex = vsubq_s16(det, v_cor);
	int16x8_t neg_ex = vaddq_s16(det, v_cor);
	int16x8_t ex = vbslq_s16(vcgtq_s16(det, vdupq_n_s16(0)), pos_ex, neg_ex);
	int16x8_t boost = vshrq_n_s16(vmulq_s16(ex, v_usm), 8);
	boost = vmaxq_s16(vminq_s16(boost, vdupq_n_s16(22)), vdupq_n_s16(-22));
	boost = vandq_s16(boost, vreinterpretq_s16_u16(gt));
	/* Highlight-attenuated positive USM: prevents white monitor text strokes from blooming/clipping. */
	uint16x8_t hi_pos = vandq_u16(vcgtq_s16(vdn, vdupq_n_s16(176)), vcgtq_s16(boost, vdupq_n_s16(0)));
	int16x8_t hi_cap = vshrq_n_s16(vmaxq_s16(vsubq_s16(v_ymax, vdn), vdupq_n_s16(0)), 2);
	boost = vbslq_s16(hi_pos, vminq_s16(boost, hi_cap), boost);

	int16x8_t vout = vaddq_s16(vdn, boost);
	return vmaxq_s16(vminq_s16(vout, v_ymax), v_ymin);
}
#endif

static void
isp_enhance_y_row(const uint8_t *rm2, const uint8_t *rm1, const uint8_t *r0,
    const uint8_t *rp1, const uint8_t *rp2, uint8_t *dst, uint32_t width,
    int yth, int dn_q8, int coring, int usm_q8, bool wide_y, int ymin, int ymax)
{
	uint32_t x = 0;
	for (; x < 2u && x < width; x++) {
		dst[x] = isp_bilat_usm_y_scalar(rm2, rm1, r0, rp1, rp2, x, width,
		    yth, dn_q8, coring, usm_q8, wide_y, ymin, ymax);
	}
#if CAM_ISP_NEON
	if (width >= 20u) {
		uint8x16_t v_yth = vdupq_n_u8((uint8_t)yth);
		int16x8_t v_dn = vdupq_n_s16((int16_t)dn_q8);
		int16x8_t v_cor = vdupq_n_s16((int16_t)coring);
		int16x8_t v_usm = vdupq_n_s16((int16_t)usm_q8);
		int16x8_t v_ymin = vdupq_n_s16((int16_t)ymin);
		int16x8_t v_ymax = vdupq_n_s16((int16_t)ymax);
		for (; x + 16u <= width - 2u; x += 16u) {
			uint8x16_t vc  = vld1q_u8(r0  + x);
			uint8x16_t vn0 = vld1q_u8(rm1 + x);
			uint8x16_t vs0 = vld1q_u8(rp1 + x);
			uint8x16_t vw0 = vld1q_u8(r0  + x - 1u);
			uint8x16_t ve0 = vld1q_u8(r0  + x + 1u);
			uint8x16_t vnw = vld1q_u8(rm1 + x - 1u);
			uint8x16_t vne = vld1q_u8(rm1 + x + 1u);
			uint8x16_t vsw = vld1q_u8(rp1 + x - 1u);
			uint8x16_t vse = vld1q_u8(rp1 + x + 1u);

			uint16x8_t sum_lo = vshll_n_u8(vget_low_u8(vc), 2);
			uint16x8_t sum_hi = vshll_n_u8(vget_high_u8(vc), 2);
			uint16x8_t w_lo = vdupq_n_u16(4u);
			uint16x8_t w_hi = vdupq_n_u16(4u);

			isp_bilat_tap_u8(vn0, vc, v_yth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(vs0, vc, v_yth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(vw0, vc, v_yth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(ve0, vc, v_yth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(vnw, vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(vne, vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(vsw, vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_bilat_tap_u8(vse, vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			if (wide_y) {
				isp_bilat_tap_u8(vld1q_u8(rm2 + x),      vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
				isp_bilat_tap_u8(vld1q_u8(rp2 + x),      vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
				isp_bilat_tap_u8(vld1q_u8(r0  + x - 2u), vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
				isp_bilat_tap_u8(vld1q_u8(r0  + x + 2u), vc, v_yth, 1u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			}
			uint16x8_t ep_lo = isp_div_u16x8_round(sum_lo, w_lo);
			uint16x8_t ep_hi = isp_div_u16x8_round(sum_hi, w_hi);

			/* 3x3 Gaussian blur = (4*c + 2*(n+s+w+e) + (nw+ne+sw+se) + 8) >> 4 */
			uint16x8_t card_lo = vaddl_u8(vget_low_u8(vn0), vget_low_u8(vs0));
			card_lo = vaddw_u8(card_lo, vget_low_u8(vw0));
			card_lo = vaddw_u8(card_lo, vget_low_u8(ve0));
			uint16x8_t diag_lo = vaddl_u8(vget_low_u8(vnw), vget_low_u8(vne));
			diag_lo = vaddw_u8(diag_lo, vget_low_u8(vsw));
			diag_lo = vaddw_u8(diag_lo, vget_low_u8(vse));
			uint16x8_t blur_lo = vshrq_n_u16(
			    vaddq_u16(vaddq_u16(vshll_n_u8(vget_low_u8(vc), 2), vshlq_n_u16(card_lo, 1)),
			    vaddq_u16(diag_lo, vdupq_n_u16(8u))), 4);

			uint16x8_t card_hi = vaddl_u8(vget_high_u8(vn0), vget_high_u8(vs0));
			card_hi = vaddw_u8(card_hi, vget_high_u8(vw0));
			card_hi = vaddw_u8(card_hi, vget_high_u8(ve0));
			uint16x8_t diag_hi = vaddl_u8(vget_high_u8(vnw), vget_high_u8(vne));
			diag_hi = vaddw_u8(diag_hi, vget_high_u8(vsw));
			diag_hi = vaddw_u8(diag_hi, vget_high_u8(vse));
			uint16x8_t blur_hi = vshrq_n_u16(
			    vaddq_u16(vaddq_u16(vshll_n_u8(vget_high_u8(vc), 2), vshlq_n_u16(card_hi, 1)),
			    vaddq_u16(diag_hi, vdupq_n_u16(8u))), 4);

			int16x8_t o_lo = isp_usm_s16x8(
			    vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(vc))),
			    vreinterpretq_s16_u16(ep_lo),
			    vreinterpretq_s16_u16(blur_lo),
			    v_dn, v_cor, v_usm, v_ymin, v_ymax);
			int16x8_t o_hi = isp_usm_s16x8(
			    vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(vc))),
			    vreinterpretq_s16_u16(ep_hi),
			    vreinterpretq_s16_u16(blur_hi),
			    v_dn, v_cor, v_usm, v_ymin, v_ymax);
			vst1q_u8(dst + x, vcombine_u8(vqmovun_s16(o_lo), vqmovun_s16(o_hi)));
		}
	}
#endif
	for (; x < width; x++) {
		dst[x] = isp_bilat_usm_y_scalar(rm2, rm1, r0, rp1, rp2, x, width,
		    yth, dn_q8, coring, usm_q8, wide_y, ymin, ymax);
	}
}

static inline void
isp_enhance_uv_pair_scalar(const uint8_t *um2, const uint8_t *um1, const uint8_t *u0,
    const uint8_t *up1, const uint8_t *up2, const uint8_t *y_row, uint8_t *dst,
    uint32_t ux, uint32_t cw, int cth, bool wide_uv, bool do_shadow,
    int y_floor, int shadow_knee, int min_sat, uint32_t inv_knee2_q16, int cmin, int cmax)
{
	/* Reciprocal table round(32768 / w) for w = 0..32: eliminates hardware integer divides */
	static const uint16_t recip_q15[33] = {
		0, 32768, 16384, 10923, 8192, 6554, 5461, 4681, 4096,
		3641, 3277, 2979, 2731, 2521, 2341, 2185, 2048,
		1928, 1820, 1725, 1638, 1560, 1489, 1425, 1365,
		1311, 1260, 1214, 1170, 1130, 1092, 1057, 1024,
	};
	uint32_t xm1 = ux > 0 ? ux - 1 : 0;
	uint32_t xp1 = ux + 1 < cw ? ux + 1 : cw - 1;
	uint32_t xm2 = ux >= 2 ? ux - 2 : 0;
	uint32_t xp2 = ux + 2 < cw ? ux + 2 : cw - 1;
	int sat_q8 = 256;
	if (do_shadow) {
		int yv = ((int)y_row[ux * 2u] + (int)y_row[ux * 2u + 1u]) >> 1;
		sat_q8 = isp_shadow_sat_q8(yv, y_floor, shadow_knee, min_sat, inv_knee2_q16);
	}

	for (int chn = 0; chn < 2; chn++) {
		size_t i = (size_t)ux * 2u + (size_t)chn;
		size_t im1 = (size_t)xm1 * 2u + (size_t)chn;
		size_t ip1 = (size_t)xp1 * 2u + (size_t)chn;
		int c = u0[i];
		int sum = c * 4, wsum = 4;
		int n0 = um1[i], s0 = up1[i], w0 = u0[im1], e0 = u0[ip1];
		int nw = um1[im1], ne = um1[ip1], sw = up1[im1], se = up1[ip1];
		if (abs(n0 - c) <= cth) { sum += n0 * 3; wsum += 3; }
		if (abs(s0 - c) <= cth) { sum += s0 * 3; wsum += 3; }
		if (abs(w0 - c) <= cth) { sum += w0 * 3; wsum += 3; }
		if (abs(e0 - c) <= cth) { sum += e0 * 3; wsum += 3; }
		if (abs(nw - c) <= cth) { sum += nw * 2; wsum += 2; }
		if (abs(ne - c) <= cth) { sum += ne * 2; wsum += 2; }
		if (abs(sw - c) <= cth) { sum += sw * 2; wsum += 2; }
		if (abs(se - c) <= cth) { sum += se * 2; wsum += 2; }
		if (wide_uv) {
			size_t im2 = (size_t)xm2 * 2u + (size_t)chn;
			size_t ip2 = (size_t)xp2 * 2u + (size_t)chn;
			int n2 = um2[i], s2 = up2[i], w2 = u0[im2], e2 = u0[ip2];
			if (abs(n2 - c) <= cth) { sum += n2 * 2; wsum += 2; }
			if (abs(s2 - c) <= cth) { sum += s2 * 2; wsum += 2; }
			if (abs(w2 - c) <= cth) { sum += w2 * 2; wsum += 2; }
			if (abs(e2 - c) <= cth) { sum += e2 * 2; wsum += 2; }
		}
		int val = (int)(((uint32_t)sum * (uint32_t)recip_q15[wsum] + 16384u) >> 15);
		if (sat_q8 < 256) {
			int dc = val - 128;
			val = dc >= 0 ? (128 + ((dc * sat_q8) >> 8)) : (128 - (((-dc) * sat_q8) >> 8));
		}
		if (val < cmin) val = cmin;
		else if (val > cmax) val = cmax;
		dst[i] = (uint8_t)val;
	}
}

static void
isp_enhance_uv_row(const uint8_t *um2, const uint8_t *um1, const uint8_t *u0,
    const uint8_t *up1, const uint8_t *up2, const uint8_t *y_row, uint8_t *dst,
    uint32_t cw, int cth, bool wide_uv, float eff_gain, bool video_range)
{
	int cmin = video_range ? 16 : 0;
	int cmax = video_range ? 240 : 255;
	/* Unconditional quadratic shadow chroma neutralization anchors dark blacks to pure neutral (Cb=Cr=128). */
	bool do_shadow = (y_row != NULL);
	int y_floor = video_range ? 22 : 6;
	int knee_span = (int)(28.0f + eff_gain * 1.8f);
	if (knee_span < 30) knee_span = 30;
	if (knee_span > 58) knee_span = 58;
	int shadow_knee = y_floor + knee_span;
	int min_sat = 0;
	uint32_t inv_knee2_q16 = (uint32_t)(((256 - min_sat) * 65536 + (knee_span * knee_span) / 2) /
	    (knee_span * knee_span));

	uint32_t ux = 0;
	for (; ux < 2u && ux < cw; ux++) {
		isp_enhance_uv_pair_scalar(um2, um1, u0, up1, up2, y_row, dst, ux, cw,
		    cth, wide_uv, do_shadow, y_floor, shadow_knee, min_sat, inv_knee2_q16, cmin, cmax);
	}
#if CAM_ISP_NEON
	/* Interleaved NV12 [Cb0,Cr0,...,Cb7,Cr7] branchless 16-byte SIMD filter:
	 * processes 8 Cb + 8 Cr simultaneously with zero vld2/vst2 deinterleave overhead! */
	if (cw >= 12u) {
		uint8x16_t v_cth = vdupq_n_u8((uint8_t)cth);
		uint16x8_t v_cmin = vdupq_n_u16((uint16_t)cmin);
		uint16x8_t v_cmax = vdupq_n_u16((uint16_t)cmax);
		uint8x8_t v_yfloor = vdup_n_u8((uint8_t)y_floor);
		uint8x8_t v_sknee8 = vdup_n_u8((uint8_t)shadow_knee);
		uint16x8_t v_sknee16 = vdupq_n_u16((uint16_t)shadow_knee);
		uint16x8_t v_minsat = vdupq_n_u16((uint16_t)min_sat);
		uint32x4_t v_invk2 = vdupq_n_u32(inv_knee2_q16);
		uint16x8_t v_256 = vdupq_n_u16(256u);
		int16x8_t v_128s = vdupq_n_s16(128);
		int16x8_t v_zero = vdupq_n_s16(0);

		for (; ux + 8u <= cw - 2u; ux += 8u) {
			size_t off = (size_t)ux * 2u;
			uint8x16_t vc = vld1q_u8(u0 + off);
			uint16x8_t sum_lo = vshll_n_u8(vget_low_u8(vc), 2);
			uint16x8_t sum_hi = vshll_n_u8(vget_high_u8(vc), 2);
			uint16x8_t w_lo = vdupq_n_u16(4u);
			uint16x8_t w_hi = vdupq_n_u16(4u);

			isp_uv_tap_u8(vld1q_u8(um1 + off),      vc, v_cth, 3u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_uv_tap_u8(vld1q_u8(up1 + off),      vc, v_cth, 3u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_uv_tap_u8(vld1q_u8(u0  + off - 2u), vc, v_cth, 3u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_uv_tap_u8(vld1q_u8(u0  + off + 2u), vc, v_cth, 3u, &sum_lo, &sum_hi, &w_lo, &w_hi);

			isp_uv_tap_u8(vld1q_u8(um1 + off - 2u), vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_uv_tap_u8(vld1q_u8(um1 + off + 2u), vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_uv_tap_u8(vld1q_u8(up1 + off - 2u), vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			isp_uv_tap_u8(vld1q_u8(up1 + off + 2u), vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);

			if (wide_uv) {
				isp_uv_tap_u8(vld1q_u8(um2 + off),      vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
				isp_uv_tap_u8(vld1q_u8(up2 + off),      vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
				isp_uv_tap_u8(vld1q_u8(u0  + off - 4u), vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
				isp_uv_tap_u8(vld1q_u8(u0  + off + 4u), vc, v_cth, 2u, &sum_lo, &sum_hi, &w_lo, &w_hi);
			}

			uint16x8_t val_lo = isp_div_u16x8_round(sum_lo, w_lo);
			uint16x8_t val_hi = isp_div_u16x8_round(sum_hi, w_hi);

			if (do_shadow) {
				uint8x8x2_t yp = vld2_u8(y_row + off);
				uint8x8_t yv = vhadd_u8(yp.val[0], yp.val[1]);
				if (vminv_u8(yv) < (uint8_t)shadow_knee) {
					uint16x8_t num16 = vmovl_u8(vqsub_u8(vmin_u8(yv, v_sknee8), v_yfloor));
					uint16x8_t sq16 = vmulq_u16(num16, num16);
					uint32x4_t p0 = vshrq_n_u32(vmulq_u32(vmovl_u16(vget_low_u16(sq16)), v_invk2), 16);
					uint32x4_t p1 = vshrq_n_u32(vmulq_u32(vmovl_u16(vget_high_u16(sq16)), v_invk2), 16);
					uint16x8_t sat8 = vminq_u16(v_256,
					    vaddq_u16(v_minsat, vcombine_u16(vmovn_u32(p0), vmovn_u32(p1))));
					sat8 = vbslq_u16(vcgeq_u16(vmovl_u8(yv), v_sknee16), v_256, sat8);
					uint16x8_t sat_lo = vzip1q_u16(sat8, sat8);
					uint16x8_t sat_hi = vzip2q_u16(sat8, sat8);

					int16x8_t dc_lo = vsubq_s16(vreinterpretq_s16_u16(val_lo), v_128s);
					uint16x8_t abs_lo = vreinterpretq_u16_s16(vabsq_s16(dc_lo));
					int16x8_t sc_lo = vreinterpretq_s16_u16(vshrq_n_u16(vmulq_u16(abs_lo, sat_lo), 8));
					val_lo = vreinterpretq_u16_s16(vaddq_s16(v_128s,
					    vbslq_s16(vcltq_s16(dc_lo, v_zero), vnegq_s16(sc_lo), sc_lo)));

					int16x8_t dc_hi = vsubq_s16(vreinterpretq_s16_u16(val_hi), v_128s);
					uint16x8_t abs_hi = vreinterpretq_u16_s16(vabsq_s16(dc_hi));
					int16x8_t sc_hi = vreinterpretq_s16_u16(vshrq_n_u16(vmulq_u16(abs_hi, sat_hi), 8));
					val_hi = vreinterpretq_u16_s16(vaddq_s16(v_128s,
					    vbslq_s16(vcltq_s16(dc_hi, v_zero), vnegq_s16(sc_hi), sc_hi)));
				}
			}

			val_lo = vminq_u16(vmaxq_u16(val_lo, v_cmin), v_cmax);
			val_hi = vminq_u16(vmaxq_u16(val_hi, v_cmin), v_cmax);
			vst1q_u8(dst + off, vcombine_u8(vmovn_u16(val_lo), vmovn_u16(val_hi)));
		}
	}
#endif
	for (; ux < cw; ux++) {
		isp_enhance_uv_pair_scalar(um2, um1, u0, up1, up2, y_row, dst, ux, cw,
		    cth, wide_uv, do_shadow, y_floor, shadow_knee, min_sat, inv_knee2_q16, cmin, cmax);
	}
}

void
isp_enhance_still_nv12(const struct isp *isp, const struct annibale_camera_frame *f, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, bool video_range)
{
	if (y == NULL || uv == NULL || width < 4u || height < 4u ||
	    width > 16384u || height > 16384u ||
	    (width & 1u) != 0u || (height & 1u) != 0u ||
	    y_stride < (size_t)width || uv_stride < (size_t)width) {
		return;
	}
	float eff_gain = isp_eff_gain(isp, f);
	float drc_g = (isp != NULL && isfinite(isp->drc) && isp->drc >= 1.0f) ? isp->drc : 1.0f;
	int cth, yth, dn_q8, coring, usm_q8;
	isp_compute_nr_params(eff_gain, drc_g, true, &cth, &yth, &dn_q8, &coring, &usm_q8);
	bool wide_uv = eff_gain >= 2.0f;
	bool wide_y = eff_gain >= 2.5f;

	/* 1) Wide 5x5 edge-preserving chroma denoise + shadow chroma suppression (reads raw Y before Y pass) */
	uint32_t cw = width / 2, ch = height / 2;
	size_t uv_row_bytes = (size_t)cw * 2;
	if (cw >= 3 && ch >= 3) {
		uint8_t *ubuf = malloc(uv_row_bytes * 5);
		if (ubuf != NULL) {
			uint8_t *ring[5];
			for (int k = 0; k < 5; k++) {
				ring[k] = ubuf + (size_t)k * uv_row_bytes;
			}
			memcpy(ring[0], uv, uv_row_bytes);
			memcpy(ring[1], uv, uv_row_bytes);
			memcpy(ring[2], uv, uv_row_bytes);
			memcpy(ring[3], uv + uv_stride, uv_row_bytes);
			memcpy(ring[4], uv + (size_t)(ch > 2 ? 2 : 1) * uv_stride, uv_row_bytes);
			for (uint32_t r = 0; r < ch; r++) {
				const uint8_t *y_row = y + (size_t)(r * 2u) * y_stride;
				isp_enhance_uv_row(ring[0], ring[1], ring[2], ring[3], ring[4],
				    y_row, uv + (size_t)r * uv_stride, cw, cth, wide_uv, eff_gain, video_range);
				uint8_t *recycled = ring[0];
				ring[0] = ring[1];
				ring[1] = ring[2];
				ring[2] = ring[3];
				ring[3] = ring[4];
				ring[4] = recycled;
				uint32_t next_r = r + 3u < ch ? r + 3u : ch - 1u;
				memcpy(ring[4], uv + (size_t)next_r * uv_stride, uv_row_bytes);
			}
			free(ubuf);
		}
	}

	/* 2) Edge-preserving bilateral luma denoise + halo-clamped USM on Y plane */
	int ymin = video_range ? 16 : 0, ymax = video_range ? 235 : 255;
	uint8_t *ybuf = malloc((size_t)width * 5);
	if (ybuf == NULL) {
		return;
	}
	uint8_t *yr[5];
	for (int k = 0; k < 5; k++) {
		yr[k] = ybuf + (size_t)k * width;
	}
	memcpy(yr[0], y, width);
	memcpy(yr[1], y, width);
	memcpy(yr[2], y, width);
	memcpy(yr[3], y + y_stride, width);
	memcpy(yr[4], y + (size_t)(height > 2 ? 2 : 1) * y_stride, width);
	for (uint32_t r = 0; r < height; r++) {
		isp_enhance_y_row(yr[0], yr[1], yr[2], yr[3], yr[4], y + (size_t)r * y_stride,
		    width, yth, dn_q8, coring, usm_q8, wide_y, ymin, ymax);
		uint8_t *recycled = yr[0];
		yr[0] = yr[1];
		yr[1] = yr[2];
		yr[2] = yr[3];
		yr[3] = yr[4];
		yr[4] = recycled;
		uint32_t next_r = r + 3u < height ? r + 3u : height - 1u;
		memcpy(yr[4], y + (size_t)next_r * y_stride, width);
	}
	free(ybuf);
}


struct preview_enh_ctx {
	uint8_t *y, *uv;
	const uint8_t *snap_y, *snap_uv;
	size_t y_stride, uv_stride;
	uint32_t width, height, cw, ch;
	int cth, yth, dn_q8, coring, usm_q8, ymin, ymax;
	bool wide_uv, do_y_2d, video_range;
	float eff_gain;
};

static void
preview_enh_slice(void *arg, size_t idx)
{
	const struct preview_enh_ctx *c = (const struct preview_enh_ctx *)arg;
	const uint32_t slices = 8u;
	uint32_t ur0 = (uint32_t)(((uint64_t)idx * c->ch) / slices);
	uint32_t ur1 = (uint32_t)(((uint64_t)(idx + 1u) * c->ch) / slices);
	uint32_t uv_w = c->cw * 2u;

	for (uint32_t ur = ur0; ur < ur1; ur++) {
		uint32_t um2 = ur >= 2u ? ur - 2u : 0u;
		uint32_t um1 = ur >= 1u ? ur - 1u : 0u;
		uint32_t up1 = ur + 1u < c->ch ? ur + 1u : c->ch - 1u;
		uint32_t up2 = ur + 2u < c->ch ? ur + 2u : c->ch - 1u;
		const uint8_t *y_row = c->snap_y != NULL ?
		    (c->snap_y + (size_t)(ur * 2u) * c->width) :
		    (c->y + (size_t)(ur * 2u) * c->y_stride);
		isp_enhance_uv_row(
		    c->snap_uv + (size_t)um2 * uv_w,
		    c->snap_uv + (size_t)um1 * uv_w,
		    c->snap_uv + (size_t)ur * uv_w,
		    c->snap_uv + (size_t)up1 * uv_w,
		    c->snap_uv + (size_t)up2 * uv_w,
		    y_row, c->uv + (size_t)ur * c->uv_stride,
		    c->cw, c->cth, c->wide_uv, c->eff_gain, c->video_range);
	}
	if (c->do_y_2d && c->snap_y != NULL) {
		uint32_t r0 = ur0 * 2u;
		uint32_t r1 = ur1 * 2u;
		if (r1 > c->height) r1 = c->height;
		for (uint32_t r = r0; r < r1; r++) {
			uint32_t rm2 = r >= 2u ? r - 2u : 0u;
			uint32_t rm1 = r >= 1u ? r - 1u : 0u;
			uint32_t rp1 = r + 1u < c->height ? r + 1u : c->height - 1u;
			uint32_t rp2 = r + 2u < c->height ? r + 2u : c->height - 1u;
			isp_enhance_y_row(
			    c->snap_y + (size_t)rm2 * c->width,
			    c->snap_y + (size_t)rm1 * c->width,
			    c->snap_y + (size_t)r * c->width,
			    c->snap_y + (size_t)rp1 * c->width,
			    c->snap_y + (size_t)rp2 * c->width,
			    c->y + (size_t)r * c->y_stride,
			    c->width, c->yth, c->dn_q8, c->coring, c->usm_q8, false, c->ymin, c->ymax);
		}
	}
}

struct tnr_slot {
	bool     valid;
	uint32_t sensor;
	uint32_t w, h;
	bool     video_range;
	float    zoom;
	float    last_gain;
	uint32_t last_lines;
	uint64_t last_seq;
	uint64_t last_ns;
	uint64_t lru_tick;
	uint8_t *prev_y;
	uint8_t *prev_uv;
	size_t   cap_y;
	size_t   cap_uv;
};

struct tnr_ctx {
	uint8_t  *y;
	uint8_t  *uv;
	uint8_t  *prev_y;
	uint8_t  *prev_uv;
	size_t    y_stride;
	size_t    uv_stride;
	uint32_t  width;
	uint32_t  height;
	int       thr_y;
	int       thr_uv;
	uint16_t  slope_y;
	uint16_t  slope_uv;
};

static void
tnr_slice(void *arg, size_t idx)
{
	const struct tnr_ctx *c = (const struct tnr_ctx *)arg;
	uint32_t pairs = c->height / 2u;
	uint32_t p0 = (uint32_t)(((uint64_t)pairs * (uint64_t)idx) / 8u);
	uint32_t p1 = (uint32_t)(((uint64_t)pairs * (uint64_t)(idx + 1u)) / 8u);
	uint32_t r0 = p0 * 2u;
	uint32_t r1 = p1 * 2u;
	uint32_t w = c->width;
	uint32_t thr_y = (uint32_t)c->thr_y;
	uint32_t thr_uv = (uint32_t)c->thr_uv;
	uint32_t slope_y = (uint32_t)c->slope_y;
	uint32_t slope_uv = (uint32_t)c->slope_uv;

#if CAM_ISP_NEON
	uint8x16_t v_thr_y = vdupq_n_u8((uint8_t)thr_y);
	uint8x16_t v_thr_uv = vdupq_n_u8((uint8_t)thr_uv);
	uint16x8_t v_slope_y = vdupq_n_u16(c->slope_y);
	uint16x8_t v_slope_uv = vdupq_n_u16(c->slope_uv);
	uint16x8_t v_256 = vdupq_n_u16(256u);
	uint16x8_t v_128 = vdupq_n_u16(128u);
#endif

	for (uint32_t r = r0; r < r1; r++) {
		uint8_t *cy = c->y + (size_t)r * c->y_stride;
		uint8_t *py = c->prev_y + (size_t)r * w;
		uint32_t x = 0u;
#if CAM_ISP_NEON
		for (; x + 16u <= w; x += 16u) {
			uint8x16_t vc = vld1q_u8(cy + x);
			uint8x16_t vp = vld1q_u8(py + x);
			uint8x16_t d = vabdq_u8(vc, vp);
			uint8x16_t rem = vqsubq_u8(v_thr_y, d);
			uint16x8_t w_lo = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_low_u8(rem)), v_slope_y), 8);
			uint16x8_t w_hi = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_high_u8(rem)), v_slope_y), 8);
			uint16x8_t c_lo = vmovl_u8(vget_low_u8(vc));
			uint16x8_t c_hi = vmovl_u8(vget_high_u8(vc));
			uint16x8_t p_lo = vmovl_u8(vget_low_u8(vp));
			uint16x8_t p_hi = vmovl_u8(vget_high_u8(vp));
			uint16x8_t out_lo = vshrq_n_u16(vaddq_u16(vmlaq_u16(vmulq_u16(c_lo, vsubq_u16(v_256, w_lo)), p_lo, w_lo), v_128), 8);
			uint16x8_t out_hi = vshrq_n_u16(vaddq_u16(vmlaq_u16(vmulq_u16(c_hi, vsubq_u16(v_256, w_hi)), p_hi, w_hi), v_128), 8);
			uint8x16_t out = vcombine_u8(vmovn_u16(out_lo), vmovn_u16(out_hi));
			vst1q_u8(cy + x, out);
			vst1q_u8(py + x, out);
		}
#endif
		for (; x < w; x++) {
			uint32_t cv = cy[x], pv = py[x];
			uint32_t d = cv > pv ? cv - pv : pv - cv;
			uint32_t rem = d < thr_y ? (thr_y - d) : 0u;
			uint32_t wt = (rem * slope_y) >> 8;
			uint8_t out = (uint8_t)((cv * (256u - wt) + pv * wt + 128u) >> 8);
			cy[x] = out;
			py[x] = out;
		}
	}

	for (uint32_t p = p0; p < p1; p++) {
		uint8_t *cuv = c->uv + (size_t)p * c->uv_stride;
		uint8_t *puv = c->prev_uv + (size_t)p * w;
		uint32_t x = 0u;
#if CAM_ISP_NEON
		for (; x + 16u <= w; x += 16u) {
			uint8x16_t vc = vld1q_u8(cuv + x);
			uint8x16_t vp = vld1q_u8(puv + x);
			uint8x16_t d = vabdq_u8(vc, vp);
			d = vmaxq_u8(d, vrev16q_u8(d)); /* shared weight per (U,V) pair */
			uint8x16_t rem = vqsubq_u8(v_thr_uv, d);
			uint16x8_t w_lo = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_low_u8(rem)), v_slope_uv), 8);
			uint16x8_t w_hi = vshrq_n_u16(vmulq_u16(vmovl_u8(vget_high_u8(rem)), v_slope_uv), 8);
			uint16x8_t c_lo = vmovl_u8(vget_low_u8(vc));
			uint16x8_t c_hi = vmovl_u8(vget_high_u8(vc));
			uint16x8_t p_lo = vmovl_u8(vget_low_u8(vp));
			uint16x8_t p_hi = vmovl_u8(vget_high_u8(vp));
			uint16x8_t out_lo = vshrq_n_u16(vaddq_u16(vmlaq_u16(vmulq_u16(c_lo, vsubq_u16(v_256, w_lo)), p_lo, w_lo), v_128), 8);
			uint16x8_t out_hi = vshrq_n_u16(vaddq_u16(vmlaq_u16(vmulq_u16(c_hi, vsubq_u16(v_256, w_hi)), p_hi, w_hi), v_128), 8);
			uint8x16_t out = vcombine_u8(vmovn_u16(out_lo), vmovn_u16(out_hi));
			vst1q_u8(cuv + x, out);
			vst1q_u8(puv + x, out);
		}
#endif
		for (; x + 1u < w; x += 2u) {
			uint32_t cu = cuv[x], pu = puv[x], cv = cuv[x + 1u], pv = puv[x + 1u];
			uint32_t du = cu > pu ? cu - pu : pu - cu;
			uint32_t dv = cv > pv ? cv - pv : pv - cv;
			uint32_t d = du > dv ? du : dv;
			uint32_t rem = d < thr_uv ? (thr_uv - d) : 0u;
			uint32_t wt = (rem * slope_uv) >> 8;
			uint8_t ou = (uint8_t)((cu * (256u - wt) + pu * wt + 128u) >> 8);
			uint8_t ov = (uint8_t)((cv * (256u - wt) + pv * wt + 128u) >> 8);
			cuv[x] = ou;
			puv[x] = ou;
			cuv[x + 1u] = ov;
			puv[x + 1u] = ov;
		}
	}
}

void
isp_temporal_3dnr_nv12(const struct isp *isp, const struct annibale_camera_frame *f,
    uint8_t *y, size_t y_stride, uint8_t *uv, size_t uv_stride,
    uint32_t width, uint32_t height, bool video_range, bool hfr_60)
{
	if (y == NULL || uv == NULL || f == NULL || hfr_60 || width >= 2560u ||
	    width < 16u || height < 16u || (width & 1u) != 0u || (height & 1u) != 0u ||
	    y_stride < (size_t)width || uv_stride < (size_t)width) {
		return;
	}
	static pthread_mutex_t s_tnr_lock = PTHREAD_MUTEX_INITIALIZER;
	static struct tnr_slot s_tnr[2];
	static uint64_t s_tick;
	static mach_timebase_info_data_t s_tb;
	if (s_tb.denom == 0u) {
		mach_timebase_info(&s_tb);
	}
	uint64_t now_ns = (uint64_t)((__uint128_t)mach_absolute_time() * s_tb.numer / s_tb.denom);
	float eff_gain = isp_eff_gain(isp, f);
	float zoom = (isp != NULL && isfinite(isp->zoom) && isp->zoom >= 1.0f) ? isp->zoom : 1.0f;
	size_t need_y = (size_t)width * (size_t)height;
	size_t need_uv = (size_t)width * (size_t)(height / 2u);

	pthread_mutex_lock(&s_tnr_lock);
	s_tick++;
	int pick = -1;
	for (int i = 0; i < 2; i++) {
		if (s_tnr[i].valid && s_tnr[i].sensor == f->sensor &&
		    s_tnr[i].w == width && s_tnr[i].h == height &&
		    s_tnr[i].video_range == video_range) {
			pick = i;
			break;
		}
	}
	if (pick < 0) {
		pick = (!s_tnr[0].valid || (s_tnr[1].valid && s_tnr[0].lru_tick <= s_tnr[1].lru_tick)) ? 0 : 1;
		s_tnr[pick].valid = false;
	}
	struct tnr_slot *slot = &s_tnr[pick];
	slot->lru_tick = s_tick;
	if (slot->cap_y < need_y) {
		uint8_t *ny = realloc(slot->prev_y, need_y);
		if (ny == NULL) {
			pthread_mutex_unlock(&s_tnr_lock);
			return;
		}
		slot->prev_y = ny;
		slot->cap_y = need_y;
		slot->valid = false;
	}
	if (slot->cap_uv < need_uv) {
		uint8_t *nu = realloc(slot->prev_uv, need_uv);
		if (nu == NULL) {
			pthread_mutex_unlock(&s_tnr_lock);
			return;
		}
		slot->prev_uv = nu;
		slot->cap_uv = need_uv;
		slot->valid = false;
	}
	bool reset = !slot->valid ||
	    fabsf(zoom - slot->zoom) > 0.01f ||
	    now_ns < slot->last_ns || (now_ns - slot->last_ns) > 180000000ULL ||
	    f->sequence <= slot->last_seq || f->sequence > slot->last_seq + 6u ||
	    (slot->last_gain > 0.0f && (eff_gain > slot->last_gain * 1.25f || eff_gain < slot->last_gain * 0.80f)) ||
	    (slot->last_lines > 0u && (f->exposure_lines > slot->last_lines * 5u / 4u ||
	     f->exposure_lines < slot->last_lines * 4u / 5u));
	if (reset) {
		for (uint32_t r = 0; r < height; r++) {
			memcpy(slot->prev_y + (size_t)r * width, y + (size_t)r * y_stride, width);
		}
		for (uint32_t r = 0; r < height / 2u; r++) {
			memcpy(slot->prev_uv + (size_t)r * width, uv + (size_t)r * uv_stride, width);
		}
		slot->valid = true;
		slot->sensor = f->sensor;
		slot->w = width;
		slot->h = height;
		slot->video_range = video_range;
	} else {
		float sg = sqrtf(eff_gain);
		int thr_y = (int)(10.0f + 4.5f * sg + 0.5f);
		if (thr_y < 12) thr_y = 12;
		if (thr_y > 26) thr_y = 26;
		int wmax_y = (int)(124.0f + 22.0f * sg + 0.5f);
		if (wmax_y < 140) wmax_y = 140;
		if (wmax_y > 196) wmax_y = 196;
		uint16_t slope_y = (uint16_t)((wmax_y * 256) / thr_y);

		int thr_uv = (int)(10.0f + 3.5f * sg + 0.5f);
		if (thr_uv < 12) thr_uv = 12;
		if (thr_uv > 22) thr_uv = 22;
		int wmax_uv = (int)(152.0f + 18.0f * sg + 0.5f);
		if (wmax_uv < 168) wmax_uv = 168;
		if (wmax_uv > 212) wmax_uv = 212;
		uint16_t slope_uv = (uint16_t)((wmax_uv * 256) / thr_uv);

		struct tnr_ctx tctx = {
			.y = y, .uv = uv,
			.prev_y = slot->prev_y, .prev_uv = slot->prev_uv,
			.y_stride = y_stride, .uv_stride = uv_stride,
			.width = width, .height = height,
			.thr_y = thr_y, .thr_uv = thr_uv,
			.slope_y = slope_y, .slope_uv = slope_uv,
		};
		dispatch_apply_f(8u, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), &tctx, tnr_slice);
	}
	slot->zoom = zoom;
	slot->last_gain = eff_gain;
	slot->last_lines = f->exposure_lines;
	slot->last_seq = f->sequence;
	slot->last_ns = now_ns;
	pthread_mutex_unlock(&s_tnr_lock);
}

void
isp_enhance_preview_nv12(const struct isp *isp, const struct annibale_camera_frame *f, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, bool video_range, bool hfr_60)
{
	if (y == NULL || uv == NULL || width < 4u || height < 4u ||
	    width > 8192u || height > 8192u ||
	    (width & 1u) != 0u || (height & 1u) != 0u ||
	    y_stride < (size_t)width || uv_stride < (size_t)width) {
		return;
	}
	/* 4K60 fast bypass: native 1:1 3x3 demosaic + shadow toe avoids 500 MB/s malloc/memcpy churn. */
	if (hfr_60 || width >= 2560u) {
		return;
	}
	uint32_t cw = width / 2u, ch = height / 2u;
	if (cw < 3u || ch < 3u) {
		return;
	}
	float eff_gain = isp_eff_gain(isp, f);
	float drc_g = (isp != NULL && isfinite(isp->drc) && isp->drc >= 1.0f) ? isp->drc : 1.0f;
	int cth, yth, dn_q8, coring, usm_q8;
	isp_compute_nr_params(eff_gain, drc_g, false, &cth, &yth, &dn_q8, &coring, &usm_q8);
	bool do_y_2d = (width <= 2200u);
	bool wide_uv = (eff_gain >= 2.0f);
	size_t uv_row_bytes = (size_t)cw * 2u;
	size_t uv_total = uv_row_bytes * (size_t)ch;
	size_t y_total = do_y_2d ? ((size_t)width * (size_t)height) : 0u;
	static pthread_mutex_t s_enh_lock = PTHREAD_MUTEX_INITIALIZER;
	static uint8_t *s_snap_uv, *s_snap_y;
	static size_t s_cap_uv, s_cap_y;
	pthread_mutex_lock(&s_enh_lock);
	if (s_cap_uv < uv_total) {
		uint8_t *nu = realloc(s_snap_uv, uv_total);
		if (nu == NULL) {
			pthread_mutex_unlock(&s_enh_lock);
			return;
		}
		s_snap_uv = nu;
		s_cap_uv = uv_total;
	}
	if (do_y_2d && s_cap_y < y_total) {
		uint8_t *ny = realloc(s_snap_y, y_total);
		if (ny != NULL) {
			s_snap_y = ny;
			s_cap_y = y_total;
		} else {
			do_y_2d = false;
		}
	}
	uint8_t *snap_uv = s_snap_uv;
	uint8_t *snap_y = do_y_2d ? s_snap_y : NULL;
	for (uint32_t r = 0; r < ch; r++) {
		memcpy(snap_uv + (size_t)r * uv_row_bytes, uv + (size_t)r * uv_stride, uv_row_bytes);
	}
	if (do_y_2d) {
		for (uint32_t r = 0; r < height; r++) {
			memcpy(snap_y + (size_t)r * width, y + (size_t)r * y_stride, width);
		}
	}
	struct preview_enh_ctx ctx = {
		.y = y, .uv = uv, .snap_y = snap_y, .snap_uv = snap_uv,
		.y_stride = y_stride, .uv_stride = uv_stride,
		.width = width, .height = height, .cw = cw, .ch = ch,
		.cth = cth, .yth = yth, .dn_q8 = dn_q8, .coring = coring, .usm_q8 = usm_q8,
		.ymin = video_range ? 16 : 0, .ymax = video_range ? 235 : 255,
		.wide_uv = wide_uv, .do_y_2d = do_y_2d, .video_range = video_range,
		.eff_gain = eff_gain,
	};
	dispatch_apply_f(8u, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), &ctx, preview_enh_slice);
	pthread_mutex_unlock(&s_enh_lock);
}

#include "camera_isp_tuning.inc"


/* ---- 5-frame ZSL temporal RAW10 MFNR (Bayer-phase-preserving alignment + motion-adaptive merge) ---- */
static inline void
mfnr_unpack4(const uint8_t *g, uint16_t out[4])
{
	uint8_t lsb = g[4];
	out[0] = (uint16_t)(((uint16_t)g[0] << 2) | (lsb & 3u));
	out[1] = (uint16_t)(((uint16_t)g[1] << 2) | ((lsb >> 2) & 3u));
	out[2] = (uint16_t)(((uint16_t)g[2] << 2) | ((lsb >> 4) & 3u));
	out[3] = (uint16_t)(((uint16_t)g[3] << 2) | ((lsb >> 6) & 3u));
}

static inline void
mfnr_pack4(const uint16_t in[4], uint8_t *g)
{
	g[0] = (uint8_t)(in[0] >> 2);
	g[1] = (uint8_t)(in[1] >> 2);
	g[2] = (uint8_t)(in[2] >> 2);
	g[3] = (uint8_t)(in[3] >> 2);
	g[4] = (uint8_t)((in[0] & 3u) | ((in[1] & 3u) << 2) | ((in[2] & 3u) << 4) | ((in[3] & 3u) << 6));
}

static double
mfnr_patch_sad(const uint8_t *ref, const uint8_t *nb, uint32_t w, uint32_t h, uint32_t stride,
    uint32_t x0, uint32_t y0, uint32_t pw, uint32_t ph, int dx, int dy)
{
	double sum = 0.0;
	uint32_t cnt = 0;
	for (uint32_t y = y0; y < y0 + ph; y += 4u) {
		int ny = (int)y + dy;
		if (ny < 0 || (uint32_t)ny >= h) continue;
		const uint8_t *rr = ref + (size_t)y * stride;
		const uint8_t *nr = nb + (size_t)ny * stride;
		for (uint32_t x = x0; x < x0 + pw; x += 8u) {
			int nx = (int)x + dx;
			if (nx < 0 || (uint32_t)nx >= w) continue;
			int rv = ((int)rr[(x / 4u) * 5u + (x & 3u)] << 2);
			int nv = ((int)nr[((uint32_t)nx / 4u) * 5u + ((uint32_t)nx & 3u)] << 2);
			sum += abs(rv - nv);
			cnt++;
		}
	}
	return cnt > 0 ? sum / (double)cnt : 1e9;
}

#define MFNR_MAX_NB 4u

struct mfnr_ctx {
	const uint8_t *ref;
	const uint8_t *nb[MFNR_MAX_NB];
	int            dx[MFNR_MAX_NB];
	int            dy[MFNR_MAX_NB];
	unsigned       n_nb;
	uint32_t       w, h, stride;
	int            tau;
	uint8_t       *out;
};

static void
mfnr_merge_slice(void *arg, size_t idx)
{
	const struct mfnr_ctx *c = arg;
	uint32_t bands = 8u;
	uint32_t rows_per = ((c->h + bands - 1u) / bands) & ~1u;
	if (rows_per < 2u) rows_per = 2u;
	uint32_t y0 = (uint32_t)idx * rows_per;
	uint32_t y1 = (idx + 1u == bands) ? c->h : (y0 + rows_per);
	if (y0 >= c->h) return;
	if (y1 > c->h) y1 = c->h;

	uint32_t groups = c->w / 4u;
	int tau = c->tau;
	for (uint32_t y = y0; y < y1; y++) {
		const uint8_t *rr = c->ref + (size_t)y * c->stride;
		uint8_t *orow = c->out + (size_t)y * c->stride;
		const uint8_t *nrow[MFNR_MAX_NB];
		int nx_off_g[MFNR_MAX_NB];
		bool row_ok[MFNR_MAX_NB];
		for (unsigned k = 0; k < c->n_nb; k++) {
			int ny = (int)y + c->dy[k];
			if (ny >= 0 && (uint32_t)ny < c->h && (c->dx[k] & 3) == 0) {
				nrow[k] = c->nb[k] + (size_t)ny * c->stride;
				nx_off_g[k] = c->dx[k] / 4;
				row_ok[k] = true;
			} else if (ny >= 0 && (uint32_t)ny < c->h) {
				nrow[k] = c->nb[k] + (size_t)ny * c->stride;
				nx_off_g[k] = 0;
				row_ok[k] = false;
			} else {
				nrow[k] = NULL;
				nx_off_g[k] = 0;
				row_ok[k] = false;
			}
		}
		for (uint32_t g = 0; g < groups; g++) {
			uint16_t rv[4], ov[4];
			mfnr_unpack4(rr + (size_t)g * 5u, rv);
			int acc[4], wsum[4];
			for (int p = 0; p < 4; p++) {
				acc[p] = (int)rv[p] * tau;
				wsum[p] = tau;
			}
			for (unsigned k = 0; k < c->n_nb; k++) {
				if (nrow[k] == NULL) continue;
				uint16_t nv[4];
				if (row_ok[k]) {
					int ng = (int)g + nx_off_g[k];
					if (ng < 0 || (uint32_t)ng >= groups) continue;
					mfnr_unpack4(nrow[k] + (size_t)ng * 5u, nv);
				} else {
					/* dx is even (multiple of 2) but not multiple of 4 */
					int base_x = (int)(g * 4u) + c->dx[k];
					if (base_x < 0 || (uint32_t)(base_x + 3) >= c->w) continue;
					for (int p = 0; p < 4; p++) {
						uint32_t px = (uint32_t)(base_x + p);
						const uint8_t *ngp = nrow[k] + (size_t)(px / 4u) * 5u;
						uint32_t sh = (px & 3u) * 2u;
						nv[p] = (uint16_t)(((uint16_t)ngp[px & 3u] << 2) | ((ngp[4] >> sh) & 3u));
					}
				}
				for (int p = 0; p < 4; p++) {
					int d = abs((int)nv[p] - (int)rv[p]);
					if (d < tau) {
						int w = tau - d;
						acc[p] += (int)nv[p] * w;
						wsum[p] += w;
					}
				}
			}
			for (int p = 0; p < 4; p++) {
				int v = (acc[p] + (wsum[p] >> 1)) / wsum[p];
				if (v < 0) v = 0;
				if (v > 1023) v = 1023;
				ov[p] = (uint16_t)v;
			}
			mfnr_pack4(ov, orow + (size_t)g * 5u);
		}
		size_t used = (size_t)groups * 5u;
		if (used < c->stride) {
			memcpy(orow + used, rr + used, c->stride - used);
		}
	}
}

unsigned
isp_mfnr_merge_raw10(const struct annibale_camera_frame *ref_f, const uint8_t *ref_raw,
    const uint8_t *const *neighbors, unsigned n_neighbors, uint8_t *out_raw, double *ms_out)
{
	static mach_timebase_info_data_t tb;
	if (tb.denom == 0) mach_timebase_info(&tb);
	uint64_t t0 = mach_absolute_time();
	if (ms_out != NULL) *ms_out = 0.0;
	if (ref_f == NULL || ref_raw == NULL || out_raw == NULL ||
	    ref_f->width < 64u || ref_f->height < 64u || ref_f->stride < (ref_f->width * 5u) / 4u) {
		return 0u;
	}
	if (neighbors == NULL || n_neighbors == 0u) {
		return 1u;
	}
	if (n_neighbors > MFNR_MAX_NB) n_neighbors = MFNR_MAX_NB;

	float eff_gain = isp_eff_gain(NULL, ref_f);
	int tau = (int)(18.0f + 11.0f * sqrtf(eff_gain));
	if (tau < 22) tau = 22;
	if (tau > 96) tau = 96;
	double reject_thr = 3.5 * (double)tau;

	uint32_t pw = ref_f->width < 320u ? ref_f->width / 2u : 256u;
	uint32_t ph = ref_f->height < 320u ? ref_f->height / 2u : 256u;
	uint32_t x0 = ((ref_f->width - pw) / 2u) & ~3u;
	uint32_t y0 = ((ref_f->height - ph) / 2u) & ~1u;

	struct mfnr_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));
	ctx.ref = ref_raw;
	ctx.w = ref_f->width;
	ctx.h = ref_f->height;
	ctx.stride = ref_f->stride;
	ctx.tau = tau;
	ctx.out = out_raw;

	for (unsigned k = 0; k < n_neighbors; k++) {
		if (neighbors[k] == NULL) continue;
		int best_dx = 0, best_dy = 0;
		double best_sad = mfnr_patch_sad(ref_raw, neighbors[k], ctx.w, ctx.h, ctx.stride, x0, y0, pw, ph, 0, 0);
		/* Coarse step-4 search [-16..+16] (Bayer-phase preserving) */
		for (int dy = -16; dy <= 16; dy += 4) {
			for (int dx = -16; dx <= 16; dx += 4) {
				if (dx == 0 && dy == 0) continue;
				double s = mfnr_patch_sad(ref_raw, neighbors[k], ctx.w, ctx.h, ctx.stride, x0, y0, pw, ph, dx, dy);
				if (s < best_sad) { best_sad = s; best_dx = dx; best_dy = dy; }
			}
		}
		/* Fine step-2 refinement around coarse best */
		int cx = best_dx, cy = best_dy;
		for (int dy = cy - 2; dy <= cy + 2; dy += 2) {
			for (int dx = cx - 2; dx <= cx + 2; dx += 2) {
				if (dx < -16 || dx > 16 || dy < -16 || dy > 16 || (dx == cx && dy == cy)) continue;
				double s = mfnr_patch_sad(ref_raw, neighbors[k], ctx.w, ctx.h, ctx.stride, x0, y0, pw, ph, dx, dy);
				if (s < best_sad) { best_sad = s; best_dx = dx; best_dy = dy; }
			}
		}
		if (best_sad <= reject_thr) {
			unsigned i = ctx.n_nb++;
			ctx.nb[i] = neighbors[k];
			ctx.dx[i] = best_dx;
			ctx.dy[i] = best_dy;
		}
	}
	if (ctx.n_nb == 0u) {
		if (ms_out != NULL) *ms_out = (double)(mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6;
		return 1u;
	}
	dispatch_apply_f(8u, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), &ctx, mfnr_merge_slice);
	if (ms_out != NULL) *ms_out = (double)(mach_absolute_time() - t0) * tb.numer / tb.denom / 1e6;
	return 1u + ctx.n_nb;
}
