/*
 * Rear wide OVX8000 Mode 24 PDAF calibration parser and phase disparity estimator.
 * Included by camera_device_worker.inc.
 *
 * EEPROM layout (GT24P128F, Big-Endian / CamX endianness=0, from com.qti.sensormodule.annibale_aac_ovx8000_wide_i.bin):
 *   0x0001       : vendorId (0x10 = AAC)
 *   0x002d       : AF macro DAC (u16)
 *   0x0031       : AF infinity DAC (u16)
 *   0x0eed..0ef2 : PD header (version u16, width u16 = 17, height u16 = 13)
 *   0x0ef3..10ac : Horizontal GainMap Left  (17x13 u16 = 442 B)
 *   0x10ad..1266 : Horizontal GainMap Right (17x13 u16 = 442 B)
 *   0x126d..12cc : Horizontal DCC (8x6 int16 Q4 = 96 B)
 *   0x1399..1552 : Vertical GainMap Top    (17x13 u16 = 442 B)
 *   0x1553..170c : Vertical GainMap Bottom (17x13 u16 = 442 B)
 *   0x1713..1772 : Vertical DCC (8x6 int16 Q4 = 96 B)
 *
 * VC=1 stream (PDConfigData[6]): 2560x480 MIPI RAW10 (stride 3200 B, 1,536,000 B/frame),
 * bufferType=4 (row-interleaved L,R pairs: 1280 pairs/row x 480 rows), black level 64,
 * mapped to full 8192x6144 sensor space at xOff=1536, yOff=1152, fullW=5120, fullH=3840.
 */

#include <arm_neon.h>

#define PDAF_PD_WIDTH             4096u
#define PDAF_PD_HEIGHT            768u
#define PDAF_PD_STRIDE            5120u
#define PDAF_MAX_BYTES            (PDAF_PD_STRIDE * PDAF_PD_HEIGHT)  /* 3,932,160 B (IMX906 2PD) */
#define PDAF_BLACK_LEVEL          64
#define PDAF_SEARCH_RANGE         16
#define PDAF_GAIN_W               17u
#define PDAF_GAIN_H               13u
#define PDAF_GAIN_COUNT           (PDAF_GAIN_W * PDAF_GAIN_H)
#define PDAF_DCC_W                8u
#define PDAF_DCC_H                6u
#define PDAF_DCC_COUNT            (PDAF_DCC_W * PDAF_DCC_H)
#define PDAF_EEPROM_MIN_BYTES     0x1773u
#define PDAF_EEPROM_IMX906_MIN    0x0d20u
#define PDAF_EEPROM_READ_BYTES    0x1840u

#define PDAF_CONF_MIN             120u
#define PDAF_IMX906_CONF_MIN      55u
#define PDAF_CONVERGE_DAC         12.0f
#define PDAF_DEFOCUS_TRIGGER_DAC  40.0f
#define PDAF_MAX_ITERS            3u
#define PDAF_IMX906_CONVERGE_DAC  18.0f
#define PDAF_IMX906_TRIGGER_DAC   55.0f
#define PDAF_IMX906_MAX_ITERS     3u
#define PDAF_MODE24_SCALE_X       2.0f   /* PDConfigData[6] scaleX=2.0 (2 sensor px per L/R pair) */
#define PDAF_IMX906_SCALE_X       1.0f
#define PDAF_AF_NEAR              16u
#define PDAF_AF_FAR               700u
#define PDAF_IMX906_AF_NEAR       100u
#define PDAF_IMX906_AF_FAR        860u

struct pdaf_cal {
	bool     valid;
	bool     is_imx906;
	uint16_t dac_macro;
	uint16_t dac_inf;
	uint16_t gain_l[PDAF_GAIN_COUNT];
	uint16_t gain_r[PDAF_GAIN_COUNT];
	uint16_t gain_t[PDAF_GAIN_COUNT];
	uint16_t gain_b[PDAF_GAIN_COUNT];
	float    dcc_h[PDAF_DCC_COUNT]; /* DAC per pixel disparity (Q4 -> float) */
	float    dcc_v[PDAF_DCC_COUNT];
};

struct pdaf_result {
	float    disparity;  /* subpixel L/R shift in PD pair units */
	float    dcc;        /* sampled horizontal DCC (DAC/px) */
	float    delta_dac;  /* disparity * dcc */
	uint32_t target_dac; /* clamped target lens DAC */
	uint32_t confidence; /* 0..1000 */
};

static uint16_t
pdaf_u16_be(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint16_t
pdaf_u16_le(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static bool
pdaf_gain_plausible(const uint8_t *buf, size_t off, bool le, double *smooth_out)
{
	uint32_t ok = 0;
	double diff_sum = 0.0;
	uint16_t prev = 0;
	for (uint32_t i = 0; i < PDAF_GAIN_COUNT; i++) {
		uint16_t v = le ? pdaf_u16_le(buf + off + i * 2u) : pdaf_u16_be(buf + off + i * 2u);
		if (v >= 64u && v <= 4096u) {
			ok++;
		}
		if (i > 0) {
			diff_sum += fabs((double)v - (double)prev);
		}
		prev = v;
	}
	if (smooth_out != NULL) {
		*smooth_out = diff_sum / (double)(PDAF_GAIN_COUNT - 1u);
	}
	return ok >= PDAF_GAIN_COUNT - 4u;
}

static bool
pdaf_dcc_plausible_q(const uint8_t *buf, size_t off, bool le, int qshift,
    double lo_mean, double hi_mean, double *mean_out)
{
	double div = (double)(1u << qshift);
	double sum_abs = 0.0;
	uint32_t sane = 0;
	for (uint32_t i = 0; i < PDAF_DCC_COUNT; i++) {
		int16_t d = (int16_t)(le ? pdaf_u16_le(buf + off + i * 2u) : pdaf_u16_be(buf + off + i * 2u));
		double f = (double)d / div;
		sum_abs += fabs(f);
		if (fabs(f) >= 5.0 && fabs(f) <= 220.0) {
			sane++;
		}
	}
	double mean = sum_abs / (double)PDAF_DCC_COUNT;
	if (mean_out != NULL) {
		*mean_out = mean;
	}
	return sane >= PDAF_DCC_COUNT - 4u && mean >= lo_mean && mean <= hi_mean;
}

static bool
pdaf_parse_eeprom_imx906(struct pdaf_cal *cal, const uint8_t *buf, size_t len)
{
	memset(cal, 0, sizeof(*cal));
	cal->is_imx906 = true;
	cal->dac_inf = 125u;
	cal->dac_macro = 935u;
	bool used_unity = false, used_def_dcc = false;
	bool gain_le = true;

	if (buf != NULL && len >= PDAF_EEPROM_IMX906_MIN) {
		uint16_t a0 = pdaf_u16_be(buf + 0x0020u), a1 = pdaf_u16_be(buf + 0x0022u);
		uint16_t l0 = pdaf_u16_le(buf + 0x0020u), l1 = pdaf_u16_le(buf + 0x0022u);
		if (l0 >= 50u && l0 <= 1023u && l1 >= 50u && l1 <= 1023u && l0 != l1) {
			cal->dac_inf = l0 < l1 ? l0 : l1;
			cal->dac_macro = l0 < l1 ? l1 : l0;
		} else if (a0 >= 50u && a0 <= 1023u && a1 >= 50u && a1 <= 1023u && a0 != a1) {
			cal->dac_inf = a0 < a1 ? a0 : a1;
			cal->dac_macro = a0 < a1 ? a1 : a0;
		}
		double s_le = 1e9, s_be = 1e9;
		bool ok_le = pdaf_gain_plausible(buf, 0x0940u, true, &s_le) &&
		    pdaf_gain_plausible(buf, 0x0afau, true, NULL);
		bool ok_be = pdaf_gain_plausible(buf, 0x0940u, false, &s_be) &&
		    pdaf_gain_plausible(buf, 0x0afau, false, NULL);
		if (ok_le || ok_be) {
			gain_le = ok_le && (!ok_be || s_le <= s_be);
			for (uint32_t i = 0; i < PDAF_GAIN_COUNT; i++) {
				cal->gain_l[i] = gain_le ? pdaf_u16_le(buf + 0x0940u + i * 2u) : pdaf_u16_be(buf + 0x0940u + i * 2u);
				cal->gain_r[i] = gain_le ? pdaf_u16_le(buf + 0x0afau + i * 2u) : pdaf_u16_be(buf + 0x0afau + i * 2u);
			}
		} else {
			used_unity = true;
			for (uint32_t i = 0; i < PDAF_GAIN_COUNT; i++) {
				cal->gain_l[i] = 1024u;
				cal->gain_r[i] = 1024u;
			}
		}
		int dcc_q = 0;
		bool dcc_le = gain_le;
		double m_tmp = 0.0;
		static const struct { int q; double lo, hi; float damp; } k_q[] = {
			{ 4, 15.0, 150.0, 1.00f },
			{ 5, 15.0, 160.0, 0.72f },
			{ 6, 15.0, 160.0, 0.90f },
		};
		float dcc_damp = 1.0f;
		for (size_t qi = 0; qi < sizeof(k_q) / sizeof(k_q[0]); qi++) {
			bool d_pref = pdaf_dcc_plausible_q(buf, 0x0cc0u, gain_le, k_q[qi].q, k_q[qi].lo, k_q[qi].hi, &m_tmp);
			bool d_alt = !d_pref && pdaf_dcc_plausible_q(buf, 0x0cc0u, !gain_le, k_q[qi].q, k_q[qi].lo, k_q[qi].hi, &m_tmp);
			if (d_pref || d_alt) {
				dcc_q = k_q[qi].q;
				dcc_le = d_pref ? gain_le : !gain_le;
				dcc_damp = k_q[qi].damp;
				break;
			}
		}
		if (dcc_q != 0) {
			float div = (float)(1u << dcc_q);
			for (uint32_t i = 0; i < PDAF_DCC_COUNT; i++) {
				int16_t dh = (int16_t)(dcc_le ? pdaf_u16_le(buf + 0x0cc0u + i * 2u) : pdaf_u16_be(buf + 0x0cc0u + i * 2u));
				cal->dcc_h[i] = ((float)dh / div) * dcc_damp;
			}
		} else {
			used_def_dcc = true;
			for (uint32_t i = 0; i < PDAF_DCC_COUNT; i++) {
				cal->dcc_h[i] = 78.0f;
			}
		}
		say("pdaf: imx906 eeprom hdr af=%#x/%#x/%#x/%#x gl0=%#x gr0=%#x dcc0=%#x "
		    "pre_dcc=%#x/%#x/%#x/%#x/%#x/%#x gain_le=%u dcc_le=%u dcc_q=%d unity=%u def_dcc=%u",
		    pdaf_u16_be(buf + 0x0020u), pdaf_u16_be(buf + 0x0022u),
		    pdaf_u16_be(buf + 0x0024u), pdaf_u16_be(buf + 0x0026u),
		    pdaf_u16_be(buf + 0x0940u), pdaf_u16_be(buf + 0x0afau),
		    pdaf_u16_be(buf + 0x0cc0u),
		    pdaf_u16_le(buf + 0x0cb4u), pdaf_u16_le(buf + 0x0cb6u),
		    pdaf_u16_le(buf + 0x0cb8u), pdaf_u16_le(buf + 0x0cbau),
		    pdaf_u16_le(buf + 0x0cbcu), pdaf_u16_le(buf + 0x0cbeu),
		    gain_le ? 1u : 0u, dcc_le ? 1u : 0u, dcc_q,
		    used_unity ? 1u : 0u, used_def_dcc ? 1u : 0u);
		cal->valid = true;
		return true;
	}
	/* Fallback: still allow live 2PD diagnostic measurement with unity gain + default DCC */
	for (uint32_t i = 0; i < PDAF_GAIN_COUNT; i++) {
		cal->gain_l[i] = 1024u;
		cal->gain_r[i] = 1024u;
	}
	for (uint32_t i = 0; i < PDAF_DCC_COUNT; i++) {
		cal->dcc_h[i] = 78.0f;
	}
	cal->valid = true;
	say("pdaf: imx906 eeprom unavailable (%zu B), using unity gain + default DCC 78.0", len);
	return true;
}

static bool
pdaf_parse_eeprom(struct pdaf_cal *cal, const uint8_t *buf, size_t len)
{
	memset(cal, 0, sizeof(*cal));
	if (buf == NULL || len < PDAF_EEPROM_MIN_BYTES) {
		return false;
	}
	if (buf[0x0001u] != 0x10u) {
		return false;
	}
	uint16_t gw = pdaf_u16_be(buf + 0x0eefu);
	uint16_t gh = pdaf_u16_be(buf + 0x0ef1u);
	if (gw != PDAF_GAIN_W || gh != PDAF_GAIN_H) {
		return false;
	}
	uint16_t macro = pdaf_u16_be(buf + 0x002du);
	uint16_t inf = pdaf_u16_be(buf + 0x0031u);
	if (macro > 1023u || inf > 1023u || macro == inf) {
		return false;
	}
	cal->dac_macro = macro;
	cal->dac_inf = inf;

	uint64_t sum_l = 0, sum_r = 0;
	for (uint32_t i = 0; i < PDAF_GAIN_COUNT; i++) {
		cal->gain_l[i] = pdaf_u16_be(buf + 0x0ef3u + i * 2u);
		cal->gain_r[i] = pdaf_u16_be(buf + 0x10adu + i * 2u);
		cal->gain_t[i] = pdaf_u16_be(buf + 0x1399u + i * 2u);
		cal->gain_b[i] = pdaf_u16_be(buf + 0x1553u + i * 2u);
		sum_l += cal->gain_l[i];
		sum_r += cal->gain_r[i];
	}
	if (sum_l == 0 || sum_r == 0) {
		return false;
	}
	double dcc_abs_sum = 0.0;
	for (uint32_t i = 0; i < PDAF_DCC_COUNT; i++) {
		int16_t dh = (int16_t)pdaf_u16_be(buf + 0x126du + i * 2u);
		int16_t dv = (int16_t)pdaf_u16_be(buf + 0x1713u + i * 2u);
		cal->dcc_h[i] = (float)dh / 16.0f;
		cal->dcc_v[i] = (float)dv / 16.0f;
		dcc_abs_sum += fabs((double)cal->dcc_h[i]);
	}
	if (dcc_abs_sum < 1.0) {
		return false;
	}
	cal->valid = true;
	return true;
}

static void
pdaf_load_eeprom(int device, struct pdaf_cal *cal, bool is_imx906)
{
	uint8_t raw[PDAF_EEPROM_READ_BYTES];
	size_t got = camera_native_read_eeprom(device, raw, sizeof(raw));
	if (is_imx906) {
		pdaf_parse_eeprom_imx906(cal, got > 0 ? raw : NULL, got);
		uint32_t g_mid = (PDAF_GAIN_H / 2u) * PDAF_GAIN_W + (PDAF_GAIN_W / 2u);
		say("pdaf: imx906 cal ready (%zu B, inf=%u macro=%u, gain_mid=%u/%u, dcc_center=%.2f)",
		    got, cal->dac_inf, cal->dac_macro, cal->gain_l[g_mid], cal->gain_r[g_mid],
		    cal->dcc_h[3u * PDAF_DCC_W + 4u]);
		return;
	}
	if (got == 0) {
		memset(cal, 0, sizeof(*cal));
		return;
	}
	if (pdaf_parse_eeprom(cal, raw, got)) {
		uint32_t g_mid = (PDAF_GAIN_H / 2u) * PDAF_GAIN_W + (PDAF_GAIN_W / 2u);
		say("pdaf: eeprom loaded (%zu B, inf=%u macro=%u, gain_mid=%u/%u, dcc_center=%.2f)",
		    got, cal->dac_inf, cal->dac_macro, cal->gain_l[g_mid], cal->gain_r[g_mid],
		    cal->dcc_h[3u * PDAF_DCC_W + 4u]);
	} else {
		say("pdaf: eeprom invalid (%zu B, vendor=%#02x)", got, raw[0x0001u]);
	}
}

static float
pdaf_bilerp_u16(const uint16_t *grid, uint32_t gw, uint32_t gh, float u, float v)
{
	float fx = u * (float)(gw - 1u);
	float fy = v * (float)(gh - 1u);
	if (fx < 0.0f) fx = 0.0f;
	if (fy < 0.0f) fy = 0.0f;
	if (fx > (float)(gw - 1u)) fx = (float)(gw - 1u);
	if (fy > (float)(gh - 1u)) fy = (float)(gh - 1u);
	uint32_t x0 = (uint32_t)fx, y0 = (uint32_t)fy;
	uint32_t x1 = x0 + 1u < gw ? x0 + 1u : x0;
	uint32_t y1 = y0 + 1u < gh ? y0 + 1u : y0;
	float tx = fx - (float)x0, ty = fy - (float)y0;
	float a = (float)grid[y0 * gw + x0] * (1.0f - tx) + (float)grid[y0 * gw + x1] * tx;
	float b = (float)grid[y1 * gw + x0] * (1.0f - tx) + (float)grid[y1 * gw + x1] * tx;
	return a * (1.0f - ty) + b * ty;
}

static float
pdaf_bilerp_f32(const float *grid, uint32_t gw, uint32_t gh, float u, float v)
{
	float fx = u * (float)(gw - 1u);
	float fy = v * (float)(gh - 1u);
	if (fx < 0.0f) fx = 0.0f;
	if (fy < 0.0f) fy = 0.0f;
	if (fx > (float)(gw - 1u)) fx = (float)(gw - 1u);
	if (fy > (float)(gh - 1u)) fy = (float)(gh - 1u);
	uint32_t x0 = (uint32_t)fx, y0 = (uint32_t)fy;
	uint32_t x1 = x0 + 1u < gw ? x0 + 1u : x0;
	uint32_t y1 = y0 + 1u < gh ? y0 + 1u : y0;
	float tx = fx - (float)x0, ty = fy - (float)y0;
	float a = grid[y0 * gw + x0] * (1.0f - tx) + grid[y0 * gw + x1] * tx;
	float b = grid[y1 * gw + x0] * (1.0f - tx) + grid[y1 * gw + x1] * tx;
	return a * (1.0f - ty) + b * ty;
}

/* Map normalized Mode 24 ROI coordinate to full 8192x6144 sensor normalized coordinate. */
static float
pdaf_mode24_u(float norm_x)
{
	return (1536.0f + norm_x * 5120.0f) / 8192.0f;
}

static float
pdaf_mode24_v(float norm_y)
{
	return (1152.0f + norm_y * 3840.0f) / 6144.0f;
}

/*
 * Unpack one row of MIPI RAW10 L/R pairs [x_start..x_end) (in pair indices, 2 pixels/pair),
 * subtract black level 64, and apply GainMap shading equalization.
 */
static void
pdaf_unpack_row(const uint8_t *row, uint32_t pairs_w, uint32_t x0, uint32_t x1,
    float gain_l_scale, float gain_r_scale, float *left_out, float *right_out)
{
	uint32_t q0 = x0 & ~1u;
	uint32_t q1 = (x1 + 1u) & ~1u;
	if (q1 > pairs_w) {
		q1 = pairs_w;
	}
	for (uint32_t p = q0; p < q1; p += 2u) {
		/* 2 L/R pairs = 4 pixels = 5 bytes in MIPI RAW10 */
		const uint8_t *g = row + (p / 2u) * 5u;
		uint8_t lsb = g[4];
		int v0 = ((int)g[0] << 2) | (lsb & 3);
		int v1 = ((int)g[1] << 2) | ((lsb >> 2) & 3);
		int v2 = ((int)g[2] << 2) | ((lsb >> 4) & 3);
		int v3 = ((int)g[3] << 2) | ((lsb >> 6) & 3);
		if (p >= x0 && p < x1) {
			left_out[p - x0] = (float)(v0 > PDAF_BLACK_LEVEL ? v0 - PDAF_BLACK_LEVEL : 0) * gain_l_scale;
			right_out[p - x0] = (float)(v1 > PDAF_BLACK_LEVEL ? v1 - PDAF_BLACK_LEVEL : 0) * gain_r_scale;
		}
		if (p + 1u >= x0 && p + 1u < x1) {
			left_out[p + 1u - x0] = (float)(v2 > PDAF_BLACK_LEVEL ? v2 - PDAF_BLACK_LEVEL : 0) * gain_l_scale;
			right_out[p + 1u - x0] = (float)(v3 > PDAF_BLACK_LEVEL ? v3 - PDAF_BLACK_LEVEL : 0) * gain_r_scale;
		}
	}
}

static inline void
pdaf_accumulate_shifts(const float *left, const float *right, uint32_t width, double *sad)
{
	/* Each lane accumulates one disparity in the original sample order. */
	unsigned shift = 0;
	for (; shift + 4 <= 2 * PDAF_SEARCH_RANGE + 1; shift += 4) {
		float64x2_t low = vdupq_n_f64(0), high = vdupq_n_f64(0);
		for (uint32_t i = 0; i < width; i++) {
			float32x4_t left_sample = vdupq_n_f32(left[i]);
			float32x4_t diff = vabdq_f32(left_sample, vld1q_f32(right + i + shift));
			low = vaddq_f64(low, vcvt_f64_f32(vget_low_f32(diff)));
			high = vaddq_f64(high, vcvt_f64_f32(vget_high_f32(diff)));
		}
		vst1q_f64(sad + shift, vaddq_f64(vld1q_f64(sad + shift), low));
		vst1q_f64(sad + shift + 2, vaddq_f64(vld1q_f64(sad + shift + 2), high));
	}
	for (; shift < 2 * PDAF_SEARCH_RANGE + 1; shift++) {
		double acc = 0;
		for (uint32_t i = 0; i < width; i++) {
			acc += fabsf(left[i] - right[i + shift]);
		}
		sad[shift] += acc;
	}
}

static bool
pdaf_measure(const struct pdaf_cal *cal, const struct annibale_camera_frame *f, const uint8_t *pd_raw,
    const float window[4], uint32_t current_dac, struct pdaf_result *out)
{
	memset(out, 0, sizeof(*out));
	if (cal == NULL || !cal->valid || f == NULL || pd_raw == NULL ||
	    (f->pd_flags & ANNIBALE_CAM_PD_VALID) == 0 ||
	    f->pd_width < 64u || f->pd_height < 16u ||
	    f->pd_stride < (f->pd_width * 5u) / 4u ||
	    f->pd_bytes < f->pd_stride * f->pd_height) {
		return false;
	}
	uint32_t pairs_w = f->pd_width / 2u;
	uint32_t pd_h = f->pd_height;
	if (pairs_w <= 2u * PDAF_SEARCH_RANGE + 8u) {
		return false;
	}
	float wx0 = window[0] < 0.0f ? 0.0f : window[0] > 0.9f ? 0.9f : window[0];
	float wy0 = window[1] < 0.0f ? 0.0f : window[1] > 0.9f ? 0.9f : window[1];
	float wx1 = window[2] > 1.0f ? 1.0f : window[2] < wx0 + 0.1f ? wx0 + 0.1f : window[2];
	float wy1 = window[3] > 1.0f ? 1.0f : window[3] < wy0 + 0.1f ? wy0 + 0.1f : window[3];
	if (wx1 > 1.0f) wx1 = 1.0f;
	if (wy1 > 1.0f) wy1 = 1.0f;

	uint32_t x0 = (uint32_t)(wx0 * (float)pairs_w);
	uint32_t x1 = (uint32_t)(wx1 * (float)pairs_w);
	uint32_t y0 = (uint32_t)(wy0 * (float)pd_h);
	uint32_t y1 = (uint32_t)(wy1 * (float)pd_h);
	if (x0 < (uint32_t)PDAF_SEARCH_RANGE) x0 = (uint32_t)PDAF_SEARCH_RANGE;
	if (x1 > pairs_w - (uint32_t)PDAF_SEARCH_RANGE) x1 = pairs_w - (uint32_t)PDAF_SEARCH_RANGE;
	if (x1 <= x0 + 16u || y1 <= y0 + 4u) {
		return false;
	}

	uint32_t read_x0 = x0 - (uint32_t)PDAF_SEARCH_RANGE;
	uint32_t read_x1 = x1 + (uint32_t)PDAF_SEARCH_RANGE;
	uint32_t span = read_x1 - read_x0;
	if (span > 2048u) {
		return false;
	}
	float left_row[2048];
	float right_row[2048];
	double sad[2 * PDAF_SEARCH_RANGE + 1];
	memset(sad, 0, sizeof(sad));

	float cx = 0.5f * (wx0 + wx1), cy = 0.5f * (wy0 + wy1);
	float u_center = cal->is_imx906 ? cx : pdaf_mode24_u(cx);
	float v_center = cal->is_imx906 ? cy : pdaf_mode24_v(cy);
	float gl = pdaf_bilerp_u16(cal->gain_l, PDAF_GAIN_W, PDAF_GAIN_H, u_center, v_center);
	float gr = pdaf_bilerp_u16(cal->gain_r, PDAF_GAIN_W, PDAF_GAIN_H, u_center, v_center);
	float g_mean = 0.5f * (gl + gr);
	float gain_l_scale = (g_mean > 1.0f && gl > 1.0f && gr > 1.0f) ? (gl / g_mean) : 1.0f;
	float gain_r_scale = (g_mean > 1.0f && gl > 1.0f && gr > 1.0f) ? (gr / g_mean) : 1.0f;

	double signal_sum = 0.0;
	uint64_t samples = 0;
	uint32_t width = x1 - x0;
	for (uint32_t y = y0; y < y1; y += 2u) {
		pdaf_unpack_row(pd_raw + (size_t)y * f->pd_stride, pairs_w, read_x0, read_x1,
		    gain_l_scale, gain_r_scale, left_row, right_row);
		for (uint32_t i = 0; i < width; i++) {
			float lv = left_row[i + (uint32_t)PDAF_SEARCH_RANGE];
			signal_sum += lv;
		}
		samples += width;
		pdaf_accumulate_shifts(left_row + PDAF_SEARCH_RANGE, right_row, width, sad);
	}
	if (samples == 0 || signal_sum / (double)samples < 8.0) {
		return false;
	}

	int best_idx = 0;
	double min_sad = sad[0], sum_sad = 0.0;
	const int n_shifts = 2 * PDAF_SEARCH_RANGE + 1;
	for (int k = 0; k < n_shifts; k++) {
		sum_sad += sad[k];
		if (sad[k] < min_sad) {
			min_sad = sad[k];
			best_idx = k;
		}
	}
	double mean_sad = sum_sad / (double)n_shifts;
	if (mean_sad <= 1e-6) {
		return false;
	}
	double ratio = (mean_sad - min_sad) / mean_sad;
	if (ratio < 0.0) ratio = 0.0;
	uint32_t conf = (uint32_t)(ratio * 1000.0 + 0.5);
	if (conf > 1000u) conf = 1000u;

	float sub = 0.0f;
	if (best_idx > 0 && best_idx < n_shifts - 1) {
		double s_prev = sad[best_idx - 1], s_mid = sad[best_idx], s_next = sad[best_idx + 1];
		double denom = s_prev - 2.0 * s_mid + s_next;
		if (denom > 1e-6) {
			sub = (float)(0.5 * (s_prev - s_next) / denom);
			if (sub < -0.5f) sub = -0.5f;
			if (sub > 0.5f) sub = 0.5f;
		}
	}
	float disparity = (float)(best_idx - PDAF_SEARCH_RANGE) + sub;
	float dcc = pdaf_bilerp_f32(cal->dcc_h, PDAF_DCC_W, PDAF_DCC_H, u_center, v_center);
	/*
	 * Sign and scale verified on b5r68 silicon: at DAC 275 (true focus ~464), sad(L[x]-R[x+d])
	 * yields disp=-2.31 PD pairs with dcc=40.39 and PDConfigData[6] scaleX=2.0 -> +186.6 DAC (462).
	 */
	float scale_x = cal->is_imx906 ? PDAF_IMX906_SCALE_X : PDAF_MODE24_SCALE_X;
	uint32_t near_b = cal->is_imx906 ? PDAF_IMX906_AF_NEAR : PDAF_AF_NEAR;
	uint32_t far_b = cal->is_imx906 ? PDAF_IMX906_AF_FAR : PDAF_AF_FAR;
	if (cal->is_imx906 && fabsf(disparity) >= 14.5f && conf < 140u) {
		return false;
	}
	float delta = -disparity * dcc * scale_x;
	float target_f = (float)current_dac + delta;
	uint32_t target = target_f < (float)near_b ? near_b :
	    target_f > (float)far_b ? far_b : (uint32_t)(target_f + 0.5f);

	static unsigned pd_log_n = 0;
	if (cal->is_imx906 && pd_log_n < 5u) {
		pd_log_n++;
		say("pdaf: meas#%u at=%u disp=%.2f dcc=%.2f delta=%.1f target=%u conf=%u gain=%.2f/%.2f",
		    pd_log_n, current_dac, disparity, dcc, delta, target, conf, gain_l_scale, gain_r_scale);
	}

	out->disparity = disparity;
	out->dcc = dcc;
	out->delta_dac = delta;
	out->target_dac = target;
	out->confidence = conf;
	return conf >= (cal->is_imx906 ? PDAF_IMX906_CONF_MIN : PDAF_CONF_MIN);
}
