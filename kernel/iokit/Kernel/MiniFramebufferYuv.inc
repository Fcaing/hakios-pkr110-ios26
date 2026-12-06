/*
 * Biplanar 8-bit YUV ('420v'/'420f') overlay scanout and multi-layer premultiplied srcOver
 * compositing for MiniIOMobileFramebuffer. Included by MiniIOMobileFramebuffer.cpp and by the
 * host unit test (MINI_FB_YUV_HOST_TEST).
 */

#ifndef _MINI_FRAMEBUFFER_YUV_H
#define _MINI_FRAMEBUFFER_YUV_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "MiniFramebufferIsland.h"

#ifndef FOURCC
#define FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#endif

static inline int32_t
fbClampU8(int32_t v)
{
	return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static inline bool
fbIsBiplanarYuv8(uint32_t pixelFormat, uint32_t planeCount)
{
	return planeCount == 2 &&
	    (pixelFormat == FOURCC('4', '2', '0', 'v') || pixelFormat == FOURCC('4', '2', '0', 'f'));
}

/*
 * Convert one 8-bit YCbCr sample to opaque BGRA8888.
 * matrix uses Apple/CICP IOSurfaceYCbCrMatrix values: 1 = BT.709, 9/10 = BT.2020, 0/5/6 = BT.601.
 */
static inline uint32_t
fbYuvToBgra(uint8_t y8, uint8_t cb8, uint8_t cr8, bool fullRange, uint32_t matrix)
{
	int32_t cb = (int32_t) cb8 - 128;
	int32_t cr = (int32_t) cr8 - 128;
	int32_t r, g, b;

	if (fullRange) {
		int32_t y = (int32_t) y8;
		if (matrix == 1u) {
			r = fbClampU8(y + ((403 * cr + 128) >> 8));
			g = fbClampU8(y - ((48 * cb + 120 * cr + 128) >> 8));
			b = fbClampU8(y + ((475 * cb + 128) >> 8));
		} else if (matrix == 9u || matrix == 10u) {
			r = fbClampU8(y + ((378 * cr + 128) >> 8));
			g = fbClampU8(y - ((42 * cb + 146 * cr + 128) >> 8));
			b = fbClampU8(y + ((482 * cb + 128) >> 8));
		} else {
			r = fbClampU8(y + ((359 * cr + 128) >> 8));
			g = fbClampU8(y - ((88 * cb + 183 * cr + 128) >> 8));
			b = fbClampU8(y + ((454 * cb + 128) >> 8));
		}
	} else {
		int32_t yy = 298 * ((int32_t) y8 - 16);
		if (matrix == 1u) {
			r = fbClampU8((yy + 459 * cr + 128) >> 8);
			g = fbClampU8((yy - 55 * cb - 136 * cr + 128) >> 8);
			b = fbClampU8((yy + 541 * cb + 128) >> 8);
		} else if (matrix == 9u || matrix == 10u) {
			r = fbClampU8((yy + 430 * cr + 128) >> 8);
			g = fbClampU8((yy - 48 * cb - 166 * cr + 128) >> 8);
			b = fbClampU8((yy + 548 * cb + 128) >> 8);
		} else {
			r = fbClampU8((yy + 409 * cr + 128) >> 8);
			g = fbClampU8((yy - 100 * cb - 208 * cr + 128) >> 8);
			b = fbClampU8((yy + 516 * cb + 128) >> 8);
		}
	}
	return (uint32_t) b | ((uint32_t) g << 8) | ((uint32_t) r << 16) | 0xff000000u;
}

/* Premultiplied srcOver: out = clamp255(src + dst * (255 - srcA) / 255), BGRA8888 little-endian. */
static inline uint32_t
fbBlendPremulSrcOver(uint32_t dst, uint32_t src)
{
	uint32_t sa = src >> 24;
	if (src == 0u) {
		return dst;
	}
	if (sa == 255u) {
		return src;
	}
	uint32_t inv = 255u - sa;
	uint32_t sb = src & 0xffu, sg = (src >> 8) & 0xffu, sr = (src >> 16) & 0xffu;
	uint32_t db = dst & 0xffu, dg = (dst >> 8) & 0xffu, dr = (dst >> 16) & 0xffu, da = dst >> 24;
	uint32_t ob = sb + ((db * inv + 127u) / 255u);
	uint32_t og = sg + ((dg * inv + 127u) / 255u);
	uint32_t or_ = sr + ((dr * inv + 127u) / 255u);
	uint32_t oa = sa + ((da * inv + 127u) / 255u);
	if (ob > 255u) ob = 255u;
	if (og > 255u) og = 255u;
	if (or_ > 255u) or_ = 255u;
	if (oa > 255u) oa = 255u;
	return ob | (og << 8) | (or_ << 16) | (oa << 24);
}

struct fb_yuv420_plane_view {
	const uint8_t * yBase;
	const uint8_t * uvBase;
	uint32_t        yW, yH, yBPR;
	uint32_t        uvW, uvH, uvBPR;
	bool            fullRange;
	uint32_t        matrix;
};

/*
 * Draw a scaled biplanar 4:2:0 YUV rectangle [sx,sy,sw,sh] into BGRA8888 framebuffer
 * [px0,py0)..[px1,py1) with strict bounds clamping on both planes and destination panel.
 */
static bool
fbDrawYuv420Rect(uint8_t * dstBase, uint32_t dstW, uint32_t dstH, uint32_t dstRowBytes,
    const struct fb_yuv420_plane_view * v,
    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
    int32_t px0, int32_t py0, int32_t px1, int32_t py1)
{
	if (dstBase == NULL || v == NULL || v->yBase == NULL || v->uvBase == NULL ||
	    dstW == 0 || dstH == 0 || dstRowBytes < dstW * 4u ||
	    v->yW == 0 || v->yH == 0 || v->uvW == 0 || v->uvH == 0 ||
	    v->yBPR < v->yW || v->uvBPR < v->uvW * 2u) {
		return false;
	}
	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) v->yW;
		sh = (int32_t) v->yH;
	}
	if (sx < 0 || sy < 0 || (uint32_t) sx >= v->yW || (uint32_t) sy >= v->yH) {
		return false;
	}
	if ((uint64_t) (uint32_t) sx + (uint64_t) (uint32_t) sw > v->yW) {
		sw = (int32_t) (v->yW - (uint32_t) sx);
	}
	if ((uint64_t) (uint32_t) sy + (uint64_t) (uint32_t) sh > v->yH) {
		sh = (int32_t) (v->yH - (uint32_t) sy);
	}
	if (sw <= 0 || sh <= 0 || px1 <= px0 || py1 <= py0) {
		return false;
	}

	int32_t cx0 = px0 < 0 ? 0 : px0;
	int32_t cy0 = py0 < 0 ? 0 : py0;
	int32_t cx1 = (uint32_t) px1 > dstW ? (int32_t) dstW : px1;
	int32_t cy1 = (uint32_t) py1 > dstH ? (int32_t) dstH : py1;
	if (cx1 <= cx0 || cy1 <= cy0) {
		return false;
	}

	int64_t dw = (int64_t) px1 - px0;
	int64_t dh = (int64_t) py1 - py0;

	for (int32_t y = cy0; y < cy1; y++) {
		uint32_t syRow = (uint32_t) (sy + (int64_t) (y - py0) * sh / dh);
		if (syRow >= v->yH) {
			syRow = v->yH - 1u;
		}
		uint32_t uvRow = syRow >> 1;
		if (uvRow >= v->uvH) {
			uvRow = v->uvH - 1u;
		}
		const uint8_t * yPtr = v->yBase + (size_t) syRow * v->yBPR;
		const uint8_t * uvPtr = v->uvBase + (size_t) uvRow * v->uvBPR;
		uint32_t * to = (uint32_t *) (dstBase + (size_t) y * dstRowBytes);

		for (int32_t x = cx0; x < cx1; x++) {
			uint32_t sxCol = (uint32_t) (sx + (int64_t) (x - px0) * sw / dw);
			if (sxCol >= v->yW) {
				sxCol = v->yW - 1u;
			}
			uint32_t uvCol = sxCol >> 1;
			if (uvCol >= v->uvW) {
				uvCol = v->uvW - 1u;
			}
			uint8_t y8 = yPtr[sxCol];
			uint8_t cb8 = uvPtr[uvCol * 2u];
			uint8_t cr8 = uvPtr[uvCol * 2u + 1u];
			to[x] = fbYuvToBgra(y8, cb8, cr8, v->fullRange, v->matrix);
		}
	}
	return true;
}

/*
 * Composite a single-plane 32-bit BGRA8888 (or 'l10r') rectangle over an existing BGRA8888
 * framebuffer using premultiplied srcOver.
 */
static inline uint32_t
fbDecodePixel(uint32_t sp, bool isL10r)
{
	if (!isL10r) {
		return sp;
	}
	uint32_t b = ((sp & 0x3ffu) * 255u + 511u) / 1023u;
	uint32_t g = (((sp >> 10) & 0x3ffu) * 255u + 511u) / 1023u;
	uint32_t r = (((sp >> 20) & 0x3ffu) * 255u + 511u) / 1023u;
	uint32_t a = ((sp >> 30) & 0x3u) * 85u;
	return b | (g << 8) | (r << 16) | (a << 24);
}

static inline bool
fbNormalizeSrcRect(uint32_t srcW, uint32_t srcH,
    int32_t * sx, int32_t * sy, int32_t * sw, int32_t * sh)
{
	if (*sw <= 0 || *sh <= 0) {
		*sx = *sy = 0;
		*sw = (int32_t) srcW;
		*sh = (int32_t) srcH;
	}
	if (*sx < 0 || *sy < 0 || (uint32_t) *sx >= srcW || (uint32_t) *sy >= srcH) {
		return false;
	}
	if ((uint64_t) (uint32_t) *sx + (uint64_t) (uint32_t) *sw > srcW) {
		*sw = (int32_t) (srcW - (uint32_t) *sx);
	}
	if ((uint64_t) (uint32_t) *sy + (uint64_t) (uint32_t) *sh > srcH) {
		*sh = (int32_t) (srcH - (uint32_t) *sy);
	}
	return *sw > 0 && *sh > 0;
}

static bool
fbCompositeOverRect(uint8_t * dstBase, uint32_t dstW, uint32_t dstH, uint32_t dstRowBytes,
    const uint8_t * srcBase, uint32_t srcW, uint32_t srcH, uint32_t srcRowBytes, uint32_t pixelFormat,
    int32_t sx, int32_t sy, int32_t sw, int32_t sh,
    int32_t px0, int32_t py0, int32_t px1, int32_t py1)
{
	if (dstBase == NULL || srcBase == NULL || dstW == 0 || dstH == 0 ||
	    dstRowBytes < dstW * 4u || srcW == 0 || srcH == 0 || srcRowBytes < srcW * 4u) {
		return false;
	}
	if (!fbNormalizeSrcRect(srcW, srcH, &sx, &sy, &sw, &sh) || px1 <= px0 || py1 <= py0) {
		return false;
	}

	int32_t cx0 = px0 < 0 ? 0 : px0;
	int32_t cy0 = py0 < 0 ? 0 : py0;
	int32_t cx1 = (uint32_t) px1 > dstW ? (int32_t) dstW : px1;
	int32_t cy1 = (uint32_t) py1 > dstH ? (int32_t) dstH : py1;
	if (cx1 <= cx0 || cy1 <= cy0) {
		return false;
	}

	bool isL10r = pixelFormat == FOURCC('l', '1', '0', 'r');
	int64_t dw = (int64_t) px1 - px0;
	int64_t dh = (int64_t) py1 - py0;

	for (int32_t y = cy0; y < cy1; y++) {
		uint32_t syRow = (uint32_t) (sy + (int64_t) (y - py0) * sh / dh);
		if (syRow >= srcH) {
			syRow = srcH - 1u;
		}
		const uint32_t * from = (const uint32_t *) (srcBase + (size_t) syRow * srcRowBytes);
		uint32_t * to = (uint32_t *) (dstBase + (size_t) y * dstRowBytes);

		for (int32_t x = cx0; x < cx1; x++) {
			uint32_t sxCol = (uint32_t) (sx + (int64_t) (x - px0) * sw / dw);
			if (sxCol >= srcW) {
				sxCol = srcW - 1u;
			}
			uint32_t sp = from[sxCol];
			if (isL10r) {
				uint32_t b = ((sp & 0x3ffu) * 255u + 511u) / 1023u;
				uint32_t g = (((sp >> 10) & 0x3ffu) * 255u + 511u) / 1023u;
				uint32_t r = (((sp >> 20) & 0x3ffu) * 255u + 511u) / 1023u;
				uint32_t a = ((sp >> 30) & 0x3u) * 85u;
				sp = b | (g << 8) | (r << 16) | (a << 24);
			}
			if (sp == 0u) {
				continue;
			}
			uint32_t sa = sp >> 24;
			to[x] = (sa == 255u) ? sp : fbBlendPremulSrcOver(to[x], sp);
		}
	}
	return true;
}

/*
 * Composite a biplanar 4:2:0 YUV underlay under a single-plane 32-bit UI layer in one write-only
 * pass onto `dstBase` (no uncached framebuffer reads). Optionally applies the resting Dynamic Island
 * mask in registers before writing each pixel.
 */
static bool
fbCompositeYuvUnderUi(uint8_t * dstBase, uint32_t dstW, uint32_t dstH, uint32_t dstRowBytes,
    const struct fb_yuv420_plane_view * v,
    int32_t ysx, int32_t ysy, int32_t ysw, int32_t ysh,
    int32_t ypx0, int32_t ypy0, int32_t ypx1, int32_t ypy1,
    const uint8_t * uiBase, uint32_t uiW, uint32_t uiH, uint32_t uiRowBytes, uint32_t uiFormat,
    int32_t usx, int32_t usy, int32_t usw, int32_t ush,
    int32_t upx0, int32_t upy0, int32_t upx1, int32_t upy1,
    const struct fb_island_mask * island)
{
	if (dstBase == NULL || v == NULL || v->yBase == NULL || v->uvBase == NULL || uiBase == NULL ||
	    dstW == 0 || dstH == 0 || dstRowBytes < dstW * 4u ||
	    v->yW == 0 || v->yH == 0 || v->uvW == 0 || v->uvH == 0 ||
	    v->yBPR < v->yW || v->uvBPR < v->uvW * 2u ||
	    uiW == 0 || uiH == 0 || uiRowBytes < uiW * 4u) {
		return false;
	}
	if (ysw <= 0 || ysh <= 0) { ysx = ysy = 0; ysw = (int32_t) v->yW; ysh = (int32_t) v->yH; }
	if (usw <= 0 || ush <= 0) { usx = usy = 0; usw = (int32_t) uiW; ush = (int32_t) uiH; }
	if (ysx < 0 || ysy < 0 || (uint32_t) ysx >= v->yW || (uint32_t) ysy >= v->yH ||
	    usx < 0 || usy < 0 || (uint32_t) usx >= uiW || (uint32_t) usy >= uiH) {
		return false;
	}
	if ((uint64_t) (uint32_t) ysx + (uint64_t) (uint32_t) ysw > v->yW) {
		ysw = (int32_t) (v->yW - (uint32_t) ysx);
	}
	if ((uint64_t) (uint32_t) ysy + (uint64_t) (uint32_t) ysh > v->yH) {
		ysh = (int32_t) (v->yH - (uint32_t) ysy);
	}
	if ((uint64_t) (uint32_t) usx + (uint64_t) (uint32_t) usw > uiW) {
		usw = (int32_t) (uiW - (uint32_t) usx);
	}
	if ((uint64_t) (uint32_t) usy + (uint64_t) (uint32_t) ush > uiH) {
		ush = (int32_t) (uiH - (uint32_t) usy);
	}
	if (ysw <= 0 || ysh <= 0 || ypx1 <= ypx0 || ypy1 <= ypy0 ||
	    usw <= 0 || ush <= 0 || upx1 <= upx0 || upy1 <= upy0) {
		return false;
	}

	int32_t ycx0 = ypx0 < 0 ? 0 : (uint32_t) ypx0 > dstW ? (int32_t) dstW : ypx0;
	int32_t ycy0 = ypy0 < 0 ? 0 : (uint32_t) ypy0 > dstH ? (int32_t) dstH : ypy0;
	int32_t ycx1 = (uint32_t) ypx1 > dstW ? (int32_t) dstW : (ypx1 < 0 ? 0 : ypx1);
	int32_t ycy1 = (uint32_t) ypy1 > dstH ? (int32_t) dstH : (ypy1 < 0 ? 0 : ypy1);
	int32_t ucx0 = upx0 < 0 ? 0 : (uint32_t) upx0 > dstW ? (int32_t) dstW : upx0;
	int32_t ucy0 = upy0 < 0 ? 0 : (uint32_t) upy0 > dstH ? (int32_t) dstH : upy0;
	int32_t ucx1 = (uint32_t) upx1 > dstW ? (int32_t) dstW : (upx1 < 0 ? 0 : upx1);
	int32_t ucy1 = (uint32_t) upy1 > dstH ? (int32_t) dstH : (upy1 < 0 ? 0 : upy1);

	int64_t ydw = (int64_t) ypx1 - ypx0;
	int64_t ydh = (int64_t) ypy1 - ypy0;
	int64_t udw = (int64_t) upx1 - upx0;
	int64_t udh = (int64_t) upy1 - upy0;
	bool isL10r = uiFormat == FOURCC('l', '1', '0', 'r');

	int64_t yNumInit = ycx0 < ycx1 ? (int64_t) (ycx0 - ypx0) * ysw : 0;
	uint32_t yColInit = ycx0 < ycx1 ? (uint32_t) (ysx + yNumInit / ydw) : 0;
	int64_t yRemInit = ycx0 < ycx1 ? (yNumInit % ydw) : 0;

	int64_t uNumInit = ucx0 < ucx1 ? (int64_t) (ucx0 - upx0) * usw : 0;
	uint32_t uColInit = ucx0 < ucx1 ? (uint32_t) (usx + uNumInit / udw) : 0;
	int64_t uRemInit = ucx0 < ucx1 ? (uNumInit % udw) : 0;

	bool hasIsland = island != NULL && island->h > 0 && island->cover != NULL;

	for (int32_t y = 0; y < (int32_t) dstH; y++) {
		bool inYuvRow = y >= ycy0 && y < ycy1;
		bool inUiRow = y >= ucy0 && y < ucy1;
		const uint8_t * yPtr = NULL;
		const uint8_t * uvPtr = NULL;
		const uint32_t * uiPtr = NULL;
		if (inYuvRow) {
			uint32_t syRow = (uint32_t) (ysy + (int64_t) (y - ypy0) * ysh / ydh);
			if (syRow >= v->yH) { syRow = v->yH - 1u; }
			uint32_t uvRow = syRow >> 1;
			if (uvRow >= v->uvH) { uvRow = v->uvH - 1u; }
			yPtr = v->yBase + (size_t) syRow * v->yBPR;
			uvPtr = v->uvBase + (size_t) uvRow * v->uvBPR;
		}
		if (inUiRow) {
			uint32_t uiRow = (uint32_t) (usy + (int64_t) (y - upy0) * ush / udh);
			if (uiRow >= uiH) { uiRow = uiH - 1u; }
			uiPtr = (const uint32_t *) (uiBase + (size_t) uiRow * uiRowBytes);
		}
		const uint8_t * islandCover = NULL;
		int32_t islX0 = 0, islX1 = 0;
		if (hasIsland && (uint32_t) (y - island->y0) < (uint32_t) island->h) {
			islX0 = island->x0 < 0 ? 0 : island->x0;
			islX1 = (uint32_t) (island->x0 + island->w) > dstW ? (int32_t) dstW : (island->x0 + island->w);
			if (islX1 > islX0) {
				islandCover = island->cover + (size_t) (y - island->y0) * (size_t) island->w;
			}
		}

		uint32_t * to = (uint32_t *) (dstBase + (size_t) y * dstRowBytes);
		uint32_t yCol = yColInit;
		int64_t yRem = yRemInit;
		uint32_t uCol = uColInit;
		int64_t uRem = uRemInit;

		for (int32_t x = 0; x < (int32_t) dstW; x++) {
			uint32_t sp = 0u;
			if (inUiRow && x >= ucx0 && x < ucx1) {
				uint32_t uc = uCol < uiW ? uCol : (uiW - 1u);
				sp = uiPtr[uc];
				if (isL10r) {
					uint32_t b = ((sp & 0x3ffu) * 255u + 511u) / 1023u;
					uint32_t g = (((sp >> 10) & 0x3ffu) * 255u + 511u) / 1023u;
					uint32_t r = (((sp >> 20) & 0x3ffu) * 255u + 511u) / 1023u;
					uint32_t a = ((sp >> 30) & 0x3u) * 85u;
					sp = b | (g << 8) | (r << 16) | (a << 24);
				}
				uRem += usw;
				while (uRem >= udw) { uRem -= udw; uCol++; }
			}

			bool inYuvX = inYuvRow && x >= ycx0 && x < ycx1;
			uint32_t yCurCol = yCol;
			if (inYuvX) {
				yRem += ysw;
				while (yRem >= ydw) { yRem -= ydw; yCol++; }
			}

			uint32_t out;
			uint32_t sa = sp >> 24;
			if (sa == 255u) {
				out = sp;
			} else if (inYuvX) {
				uint32_t yc = yCurCol < v->yW ? yCurCol : (v->yW - 1u);
				uint32_t uvc = yc >> 1;
				if (uvc >= v->uvW) { uvc = v->uvW - 1u; }
				uint32_t yuv = fbYuvToBgra(yPtr[yc], uvPtr[uvc * 2u], uvPtr[uvc * 2u + 1u],
				    v->fullRange, v->matrix);
				out = (sp == 0u) ? yuv : fbBlendPremulSrcOver(yuv, sp);
			} else {
				out = sp | 0xff000000u;
			}

			if (islandCover != NULL && x >= islX0 && x < islX1) {
				uint8_t cov = islandCover[x - island->x0];
				if (cov == 255u) {
					out = 0xff000000u;
				} else if (cov != 0u) {
					out = fb_island_dim(out, 255u - cov, false);
				}
			}
			to[x] = out;
		}
	}
	return true;
}

/*
 * Composite a 32-bit bottom surface (`bgBase`, e.g. detached video CAMetalLayer on layer 0)
 * under a 32-bit UI overlay (`uiBase`, e.g. WindowServer UI + danmaku on layer 1) in a single
 * write-only pass onto `dstBase` with Dynamic Island masking in registers.
 */
static bool
fbCompositeBgraUnderUi(uint8_t * dstBase, uint32_t dstW, uint32_t dstH, uint32_t dstRowBytes,
    const uint8_t * bgBase, uint32_t bgW, uint32_t bgH, uint32_t bgRowBytes, uint32_t bgFormat,
    int32_t bsx, int32_t bsy, int32_t bsw, int32_t bsh,
    int32_t bpx0, int32_t bpy0, int32_t bpx1, int32_t bpy1,
    const uint8_t * uiBase, uint32_t uiW, uint32_t uiH, uint32_t uiRowBytes, uint32_t uiFormat,
    int32_t usx, int32_t usy, int32_t usw, int32_t ush,
    int32_t upx0, int32_t upy0, int32_t upx1, int32_t upy1,
    const struct fb_island_mask * island)
{
	if (dstBase == NULL || bgBase == NULL || uiBase == NULL ||
	    dstW == 0 || dstH == 0 || dstRowBytes < dstW * 4u ||
	    bgW == 0 || bgH == 0 || bgRowBytes < bgW * 4u ||
	    uiW == 0 || uiH == 0 || uiRowBytes < uiW * 4u) {
		return false;
	}
	if (!fbNormalizeSrcRect(bgW, bgH, &bsx, &bsy, &bsw, &bsh) ||
	    !fbNormalizeSrcRect(uiW, uiH, &usx, &usy, &usw, &ush) ||
	    bpx1 <= bpx0 || bpy1 <= bpy0 || upx1 <= upx0 || upy1 <= upy0) {
		return false;
	}

	int32_t bcx0 = bpx0 < 0 ? 0 : (uint32_t) bpx0 > dstW ? (int32_t) dstW : bpx0;
	int32_t bcy0 = bpy0 < 0 ? 0 : (uint32_t) bpy0 > dstH ? (int32_t) dstH : bpy0;
	int32_t bcx1 = (uint32_t) bpx1 > dstW ? (int32_t) dstW : (bpx1 < 0 ? 0 : bpx1);
	int32_t bcy1 = (uint32_t) bpy1 > dstH ? (int32_t) dstH : (bpy1 < 0 ? 0 : bpy1);
	int32_t ucx0 = upx0 < 0 ? 0 : (uint32_t) upx0 > dstW ? (int32_t) dstW : upx0;
	int32_t ucy0 = upy0 < 0 ? 0 : (uint32_t) upy0 > dstH ? (int32_t) dstH : upy0;
	int32_t ucx1 = (uint32_t) upx1 > dstW ? (int32_t) dstW : (upx1 < 0 ? 0 : upx1);
	int32_t ucy1 = (uint32_t) upy1 > dstH ? (int32_t) dstH : (upy1 < 0 ? 0 : upy1);

	int64_t bdw = (int64_t) bpx1 - bpx0;
	int64_t bdh = (int64_t) bpy1 - bpy0;
	int64_t udw = (int64_t) upx1 - upx0;
	int64_t udh = (int64_t) upy1 - upy0;
	bool bgIsL10r = bgFormat == FOURCC('l', '1', '0', 'r');
	bool uiIsL10r = uiFormat == FOURCC('l', '1', '0', 'r');

	int64_t bNumInit = bcx0 < bcx1 ? (int64_t) (bcx0 - bpx0) * bsw : 0;
	uint32_t bColInit = bcx0 < bcx1 ? (uint32_t) (bsx + bNumInit / bdw) : 0;
	int64_t bRemInit = bcx0 < bcx1 ? (bNumInit % bdw) : 0;

	int64_t uNumInit = ucx0 < ucx1 ? (int64_t) (ucx0 - upx0) * usw : 0;
	uint32_t uColInit = ucx0 < ucx1 ? (uint32_t) (usx + uNumInit / udw) : 0;
	int64_t uRemInit = ucx0 < ucx1 ? (uNumInit % udw) : 0;

	bool hasIsland = island != NULL && island->h > 0 && island->cover != NULL;

	for (int32_t y = 0; y < (int32_t) dstH; y++) {
		bool inBgRow = y >= bcy0 && y < bcy1;
		bool inUiRow = y >= ucy0 && y < ucy1;
		const uint32_t * bgPtr = NULL;
		const uint32_t * uiPtr = NULL;
		if (inBgRow) {
			uint32_t bgRow = (uint32_t) (bsy + (int64_t) (y - bpy0) * bsh / bdh);
			if (bgRow >= bgH) { bgRow = bgH - 1u; }
			bgPtr = (const uint32_t *) (bgBase + (size_t) bgRow * bgRowBytes);
		}
		if (inUiRow) {
			uint32_t uiRow = (uint32_t) (usy + (int64_t) (y - upy0) * ush / udh);
			if (uiRow >= uiH) { uiRow = uiH - 1u; }
			uiPtr = (const uint32_t *) (uiBase + (size_t) uiRow * uiRowBytes);
		}
		const uint8_t * islandCover = NULL;
		int32_t islX0 = 0, islX1 = 0;
		if (hasIsland && (uint32_t) (y - island->y0) < (uint32_t) island->h) {
			islX0 = island->x0 < 0 ? 0 : island->x0;
			islX1 = (uint32_t) (island->x0 + island->w) > dstW ? (int32_t) dstW : (island->x0 + island->w);
			if (islX1 > islX0) {
				islandCover = island->cover + (size_t) (y - island->y0) * (size_t) island->w;
			}
		}

		uint32_t * to = (uint32_t *) (dstBase + (size_t) y * dstRowBytes);
		uint32_t bCol = bColInit;
		int64_t bRem = bRemInit;
		uint32_t uCol = uColInit;
		int64_t uRem = uRemInit;

		for (int32_t x = 0; x < (int32_t) dstW; x++) {
			uint32_t uiSp = 0u;
			if (inUiRow && x >= ucx0 && x < ucx1) {
				uint32_t uc = uCol < uiW ? uCol : (uiW - 1u);
				uiSp = fbDecodePixel(uiPtr[uc], uiIsL10r);
				uRem += usw;
				while (uRem >= udw) { uRem -= udw; uCol++; }
			}

			bool inBgX = inBgRow && x >= bcx0 && x < bcx1;
			uint32_t bgCurCol = bCol;
			if (inBgX) {
				bRem += bsw;
				while (bRem >= bdw) { bRem -= bdw; bCol++; }
			}

			uint32_t out;
			uint32_t uiA = uiSp >> 24;
			if (uiA == 255u) {
				out = uiSp;
			} else if (inBgX) {
				uint32_t bc = bgCurCol < bgW ? bgCurCol : (bgW - 1u);
				uint32_t bgSp = fbDecodePixel(bgPtr[bc], bgIsL10r) | 0xff000000u;
				out = (uiSp == 0u) ? bgSp : fbBlendPremulSrcOver(bgSp, uiSp);
			} else {
				out = uiSp | 0xff000000u;
			}

			if (islandCover != NULL && x >= islX0 && x < islX1) {
				uint8_t cov = islandCover[x - island->x0];
				if (cov == 255u) {
					out = 0xff000000u;
				} else if (cov != 0u) {
					out = fb_island_dim(out, 255u - cov, false);
				}
			}
			to[x] = out;
		}
	}
	return true;
}

#ifndef MINI_FB_YUV_HOST_TEST

static inline uint32_t
fbSurfaceYCbCrMatrix(const MiniIOSurface * s)
{
	if (s == NULL || s->kbase == NULL) {
		return 0;
	}
	if (s->sharedABI == MINISURF_ABI26) {
		return ((const uint8_t *) s->shared())[0x6e];
	}
	uint32_t v = 0;
	memcpy(&v, (const uint8_t *) s->shared() + 0x24, sizeof(v));
	return v;
}

static bool
fbValidateYuv420Surface(const MiniIOSurface * s, struct fb_yuv420_plane_view * out)
{
	if (s == NULL || s->kpixels == NULL || !fbIsBiplanarYuv8(s->info.pixelFormat, s->info.planeCount)) {
		return false;
	}
	const struct minisurf_plane * p0 = &s->planes[0];
	const struct minisurf_plane * p1 = &s->planes[1];
	uint32_t yW = p0->width ? p0->width : s->info.width;
	uint32_t yH = p0->height ? p0->height : s->info.height;
	uint32_t yBPR = p0->bytesPerRow ? p0->bytesPerRow : s->info.bytesPerRow;
	uint32_t yBPE = p0->bytesPerElement ? p0->bytesPerElement : 1u;
	uint32_t uvW = p1->width;
	uint32_t uvH = p1->height;
	uint32_t uvBPR = p1->bytesPerRow;
	uint32_t uvBPE = p1->bytesPerElement ? p1->bytesPerElement : 2u;

	if (yW == 0 || yH == 0 || uvW == 0 || uvH == 0 || yBPE != 1u || uvBPE != 2u ||
	    yBPR < yW || uvBPR < uvW * 2u) {
		return false;
	}
	uint64_t yEnd = (uint64_t) p0->offset + (uint64_t) (yH - 1u) * yBPR + yW;
	uint64_t uvEnd = (uint64_t) p1->offset + (uint64_t) (uvH - 1u) * uvBPR + (uint64_t) uvW * 2u;
	if (yEnd > s->info.allocSize || uvEnd > s->info.allocSize) {
		return false;
	}
	out->yBase = s->kpixels + p0->offset;
	out->uvBase = s->kpixels + p1->offset;
	out->yW = yW;
	out->yH = yH;
	out->yBPR = yBPR;
	out->uvW = uvW;
	out->uvH = uvH;
	out->uvBPR = uvBPR;
	out->fullRange = s->info.pixelFormat == FOURCC('4', '2', '0', 'f');
	out->matrix = fbSurfaceYCbCrMatrix(s);
	return true;
}

void
IOMobileFramebuffer::drawYuvLayer(MiniIOSurface * s, const int32_t * src, const int32_t * dst, bool clearBg)
{
	struct fb_yuv420_plane_view view;
	if (!fbValidateYuv420Surface(s, &view)) {
		return;
	}
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	if (sw <= 0 || sh <= 0) {
		sx = sy = 0;
		sw = (int32_t) view.yW;
		sh = (int32_t) view.yH;
	}
	if (dw <= 0 || dh <= 0) {
		dx = dy = 0;
		dw = (int32_t) fWidth;
		dh = (int32_t) fHeight;
	}
	int32_t px0 = (int32_t) ((int64_t) dx * fPanelWidth / fWidth);
	int32_t py0 = (int32_t) ((int64_t) dy * fPanelHeight / fHeight);
	int32_t px1 = (int32_t) ((int64_t) (dx + dw) * fPanelWidth / fWidth);
	int32_t py1 = (int32_t) ((int64_t) (dy + dh) * fPanelHeight / fHeight);

	flip_dpu_scale_fallback();
	fRowHashRows = 0;
	if (clearBg && (px0 > 0 || py0 > 0 || px1 < (int32_t) fPanelWidth || py1 < (int32_t) fPanelHeight)) {
		for (uint32_t y = 0; y < fPanelHeight; y++) {
			bzero(fBase + (size_t) y * fRowBytes, (size_t) fPanelWidth * 4u);
		}
		fIslandFresh = true;
	}
	if (fbDrawYuv420Rect(fBase, fPanelWidth, fPanelHeight, fRowBytes, &view, sx, sy, sw, sh, px0, py0, px1, py1)) {
		fIslandFresh = fIslandFresh || (clearBg && islandCovers(px0, py0, px1, py1));
		flip_whole();
		fAllChangedSeq = ++fRowSeq;
		fBufferSeq[flip.ready ? (flip.shown ^ 1) : 0] = fRowSeq;
		fLastBy0 = 0; fLastBy1 = (int32_t) fPanelHeight; fLastBufSeqAfter = fRowSeq; fLastAllDirty = true;
	}
}

void
IOMobileFramebuffer::compositeLayerOver(MiniIOSurface * s, const int32_t * src, const int32_t * dst)
{
	if (s == NULL || s->kpixels == NULL || s->info.bytesPerElement != 4 || s->info.planeCount != 0) {
		return;
	}
	uint64_t srcEnd = (uint64_t) s->info.offset + (uint64_t) (s->info.height > 0 ? s->info.height - 1u : 0u) *
	    s->info.bytesPerRow + (uint64_t) s->info.width * 4u;
	if (s->info.width == 0 || s->info.height == 0 || srcEnd > s->info.allocSize) {
		return;
	}
	int32_t sx = src[0], sy = src[1], sw = src[2], sh = src[3];
	int32_t dx = dst[0], dy = dst[1], dw = dst[2], dh = dst[3];
	if (sw <= 0 || sh <= 0) { sx = sy = 0; sw = (int32_t) s->info.width; sh = (int32_t) s->info.height; }
	if (dw <= 0 || dh <= 0) { dx = dy = 0; dw = (int32_t) fWidth; dh = (int32_t) fHeight; }
	int32_t px0 = (int32_t) ((int64_t) dx * fPanelWidth / fWidth);
	int32_t py0 = (int32_t) ((int64_t) dy * fPanelHeight / fHeight);
	int32_t px1 = (int32_t) ((int64_t) (dx + dw) * fPanelWidth / fWidth);
	int32_t py1 = (int32_t) ((int64_t) (dy + dh) * fPanelHeight / fHeight);

	flip_dpu_scale_fallback();
	fRowHashRows = 0;
	if (fbCompositeOverRect(fBase, fPanelWidth, fPanelHeight, fRowBytes,
	    s->pixels(), s->info.width, s->info.height, s->info.bytesPerRow, s->info.pixelFormat,
	    sx, sy, sw, sh, px0, py0, px1, py1)) {
		flip_whole();
		fAllChangedSeq = ++fRowSeq;
		fBufferSeq[flip.ready ? (flip.shown ^ 1) : 0] = fRowSeq;
		fLastBy0 = 0; fLastBy1 = (int32_t) fPanelHeight; fLastBufSeqAfter = fRowSeq; fLastAllDirty = true;
	}
}

bool
IOMobileFramebuffer::drawYuvWithUiOverlay(MiniIOSurface * yuvS, const int32_t * yuvSrc, const int32_t * yuvDst,
    MiniIOSurface * uiS, const int32_t * uiSrc, const int32_t * uiDst)
{
	struct fb_yuv420_plane_view view;
	if (!fbValidateYuv420Surface(yuvS, &view) || uiS == NULL || uiS->kpixels == NULL ||
	    uiS->info.bytesPerElement != 4 || uiS->info.planeCount != 0) {
		return false;
	}
	uint64_t uiEnd = (uint64_t) uiS->info.offset +
	    (uint64_t) (uiS->info.height > 0 ? uiS->info.height - 1u : 0u) * uiS->info.bytesPerRow +
	    (uint64_t) uiS->info.width * 4u;
	if (uiS->info.width == 0 || uiS->info.height == 0 || uiEnd > uiS->info.allocSize) {
		return false;
	}
	int32_t ysx = yuvSrc[0], ysy = yuvSrc[1], ysw = yuvSrc[2], ysh = yuvSrc[3];
	int32_t ydx = yuvDst[0], ydy = yuvDst[1], ydw = yuvDst[2], ydh = yuvDst[3];
	if (ysw <= 0 || ysh <= 0) { ysx = ysy = 0; ysw = (int32_t) view.yW; ysh = (int32_t) view.yH; }
	if (ydw <= 0 || ydh <= 0) { ydx = ydy = 0; ydw = (int32_t) fWidth; ydh = (int32_t) fHeight; }

	int32_t usx = uiSrc[0], usy = uiSrc[1], usw = uiSrc[2], ush = uiSrc[3];
	int32_t udx = uiDst[0], udy = uiDst[1], udw = uiDst[2], udh = uiDst[3];
	if (usw <= 0 || ush <= 0) { usx = usy = 0; usw = (int32_t) uiS->info.width; ush = (int32_t) uiS->info.height; }
	if (udw <= 0 || udh <= 0) { udx = udy = 0; udw = (int32_t) fWidth; udh = (int32_t) fHeight; }

	int32_t ypx0 = (int32_t) ((int64_t) ydx * fPanelWidth / fWidth);
	int32_t ypy0 = (int32_t) ((int64_t) ydy * fPanelHeight / fHeight);
	int32_t ypx1 = (int32_t) ((int64_t) (ydx + ydw) * fPanelWidth / fWidth);
	int32_t ypy1 = (int32_t) ((int64_t) (ydy + ydh) * fPanelHeight / fHeight);

	int32_t upx0 = (int32_t) ((int64_t) udx * fPanelWidth / fWidth);
	int32_t upy0 = (int32_t) ((int64_t) udy * fPanelHeight / fHeight);
	int32_t upx1 = (int32_t) ((int64_t) (udx + udw) * fPanelWidth / fWidth);
	int32_t upy1 = (int32_t) ((int64_t) (udy + udh) * fPanelHeight / fHeight);

	flip_dpu_scale_fallback();
	fRowHashRows = 0;
	if (!fbCompositeYuvUnderUi(fBase, fPanelWidth, fPanelHeight, fRowBytes,
	    &view, ysx, ysy, ysw, ysh, ypx0, ypy0, ypx1, ypy1,
	    uiS->pixels(), uiS->info.width, uiS->info.height, uiS->info.bytesPerRow, uiS->info.pixelFormat,
	    usx, usy, usw, ush, upx0, upy0, upx1, upy1, &fIsland)) {
		return false;
	}
	flip_whole();
	fAllChangedSeq = ++fRowSeq;
	fBufferSeq[flip.ready ? (flip.shown ^ 1) : 0] = fRowSeq;
	fLastBy0 = 0; fLastBy1 = (int32_t) fPanelHeight; fLastBufSeqAfter = fRowSeq; fLastAllDirty = true;
	return true;
}

static bool
fbValidateRgbaSurface(const MiniIOSurface * s)
{
	if (s == NULL || s->kpixels == NULL || s->info.bytesPerElement != 4 || s->info.planeCount != 0 ||
	    s->info.width == 0 || s->info.height == 0) {
		return false;
	}
	uint64_t end = (uint64_t) s->info.offset +
	    (uint64_t) (s->info.height - 1u) * s->info.bytesPerRow +
	    (uint64_t) s->info.width * 4u;
	return end <= s->info.allocSize;
}

bool
IOMobileFramebuffer::drawBgraWithUiOverlay(MiniIOSurface * bgS, const int32_t * bgSrc, const int32_t * bgDst,
    MiniIOSurface * uiS, const int32_t * uiSrc, const int32_t * uiDst)
{
	if (!fbValidateRgbaSurface(bgS) || !fbValidateRgbaSurface(uiS)) {
		return false;
	}
	int32_t bsx = bgSrc[0], bsy = bgSrc[1], bsw = bgSrc[2], bsh = bgSrc[3];
	int32_t bdx = bgDst[0], bdy = bgDst[1], bdw = bgDst[2], bdh = bgDst[3];
	if (bsw <= 0 || bsh <= 0) { bsx = bsy = 0; bsw = (int32_t) bgS->info.width; bsh = (int32_t) bgS->info.height; }
	if (bdw <= 0 || bdh <= 0) { bdx = bdy = 0; bdw = (int32_t) fWidth; bdh = (int32_t) fHeight; }

	int32_t usx = uiSrc[0], usy = uiSrc[1], usw = uiSrc[2], ush = uiSrc[3];
	int32_t udx = uiDst[0], udy = uiDst[1], udw = uiDst[2], udh = uiDst[3];
	if (usw <= 0 || ush <= 0) { usx = usy = 0; usw = (int32_t) uiS->info.width; ush = (int32_t) uiS->info.height; }
	if (udw <= 0 || udh <= 0) { udx = udy = 0; udw = (int32_t) fWidth; udh = (int32_t) fHeight; }

	int32_t bpx0 = (int32_t) ((int64_t) bdx * fPanelWidth / fWidth);
	int32_t bpy0 = (int32_t) ((int64_t) bdy * fPanelHeight / fHeight);
	int32_t bpx1 = (int32_t) ((int64_t) (bdx + bdw) * fPanelWidth / fWidth);
	int32_t bpy1 = (int32_t) ((int64_t) (bdy + bdh) * fPanelHeight / fHeight);

	int32_t upx0 = (int32_t) ((int64_t) udx * fPanelWidth / fWidth);
	int32_t upy0 = (int32_t) ((int64_t) udy * fPanelHeight / fHeight);
	int32_t upx1 = (int32_t) ((int64_t) (udx + udw) * fPanelWidth / fWidth);
	int32_t upy1 = (int32_t) ((int64_t) (udy + udh) * fPanelHeight / fHeight);

	flip_dpu_scale_fallback();
	fRowHashRows = 0;
	if (!fbCompositeBgraUnderUi(fBase, fPanelWidth, fPanelHeight, fRowBytes,
	    bgS->pixels(), bgS->info.width, bgS->info.height, bgS->info.bytesPerRow, bgS->info.pixelFormat,
	    bsx, bsy, bsw, bsh, bpx0, bpy0, bpx1, bpy1,
	    uiS->pixels(), uiS->info.width, uiS->info.height, uiS->info.bytesPerRow, uiS->info.pixelFormat,
	    usx, usy, usw, ush, upx0, upy0, upx1, upy1, &fIsland)) {
		return false;
	}
	flip_whole();
	fAllChangedSeq = ++fRowSeq;
	fBufferSeq[flip.ready ? (flip.shown ^ 1) : 0] = fRowSeq;
	fLastBy0 = 0; fLastBy1 = (int32_t) fPanelHeight; fLastBufSeqAfter = fRowSeq; fLastAllDirty = true;
	return true;
}

/* Single-layer 32-bit swaps take drawLayer(); multi-layer swaps keep lower indices under higher ones (YUV always under UI). */
void
IOMobileFramebuffer::showLayers(const uint8_t * swap, uint32_t set, uint32_t cleared,
    bool report, uint32_t * layersOut, MiniIOSurface ** recordedOut, bool * clearedBlackOut)
{
	uint32_t layers = 0;
	bool hasUnderlay = false;
	static bool loggedPlanar = false;
	int activeIdx[SWAP_LAYERS];
	unsigned activeCount = 0;

	fIslandFresh = false;

	for (unsigned layer = 0; layer < SWAP_LAYERS; layer++) {
		uint32_t sid = fActiveLayer[layer].sid;
		MiniIOSurface * s = fActiveLayer[layer].surface;
		if (sid != 0 && s != NULL) {
			layers |= 1u << layer;
			activeIdx[activeCount++] = (int) layer;
		}
		for (unsigned i = 0; layer == 0 && sid != 0 && i < 8; i++) {
			if (fStatSurfaces[i] == 0 || fStatSurfaces[i] == sid) { fStatSurfaces[i] = sid; break; }
		}
	}
	*layersOut = layers;

	if (layers == 0) {
		if (((set | cleared) & 0xfu) && fGraphics) {
			flip_dpu_scale_fallback();
			for (uint32_t y = 0; y < fPanelHeight; y++) {
				bzero(fBase + (size_t) y * fRowBytes, (size_t) fPanelWidth * 4u);
			}
			flip_whole();
			fAllChangedSeq = ++fRowSeq;
			fBufferSeq[flip.ready ? (flip.shown ^ 1) : 0] = fRowSeq;
			*clearedBlackOut = true;
			fLastBy0 = 0; fLastBy1 = (int32_t) fPanelHeight; fLastBufSeqAfter = fRowSeq; fLastAllDirty = true;
		}
		return;
	}

	/* Fast paths for 2-layer swaps: single write-only pass with Dynamic Island masking. */
	if (activeCount == 2) {
		int l0 = activeIdx[0];
		int l1 = activeIdx[1];
		MiniIOSurface * s0 = fActiveLayer[l0].surface;
		MiniIOSurface * s1 = fActiveLayer[l1].surface;
		bool yuv0 = fbIsBiplanarYuv8(s0->info.pixelFormat, s0->info.planeCount);
		bool yuv1 = fbIsBiplanarYuv8(s1->info.pixelFormat, s1->info.planeCount);
		bool rgb0 = s0->info.bytesPerElement == 4 && s0->info.planeCount == 0;
		bool rgb1 = s1->info.bytesPerElement == 4 && s1->info.planeCount == 0;
		if ((yuv0 && rgb1) || (yuv1 && rgb0)) {
			int yuvL = yuv1 ? l1 : l0;
			int uiL = yuv1 ? l0 : l1;
			MiniIOSurface * yuvS = fActiveLayer[yuvL].surface;
			MiniIOSurface * uiS = fActiveLayer[uiL].surface;
			if (!fGraphics) {
				fGraphics = true;
				PE_initialize_console(NULL, kPEGraphicsMode);
			}
			if (!loggedPlanar || layers != fLayersShown) {
				loggedPlanar = true;
				const int32_t * ysrc = fActiveLayer[yuvL].src;
				const int32_t * ydst = fActiveLayer[yuvL].dst;
				IOLog("MiniIOMobileFramebuffer: planar layer %d surface %u '%c%c%c%c' %ux%u "
				    "src=%d,%d+%dx%d dst=%d,%d+%dx%d yBPR=%u uvBPR=%u ycbcr=%u layers=0x%x\n",
				    yuvL, fActiveLayer[yuvL].sid, (int) (yuvS->info.pixelFormat >> 24 & 0xff),
				    (int) (yuvS->info.pixelFormat >> 16 & 0xff), (int) (yuvS->info.pixelFormat >> 8 & 0xff),
				    (int) (yuvS->info.pixelFormat & 0xff), yuvS->info.width, yuvS->info.height,
				    ysrc[0], ysrc[1], ysrc[2], ysrc[3], ydst[0], ydst[1], ydst[2], ydst[3],
				    yuvS->planes[0].bytesPerRow, yuvS->planes[1].bytesPerRow, fbSurfaceYCbCrMatrix(yuvS), layers);
			}
			if (drawYuvWithUiOverlay(yuvS, fActiveLayer[yuvL].src, fActiveLayer[yuvL].dst,
			    uiS, fActiveLayer[uiL].src, fActiveLayer[uiL].dst)) {
				*recordedOut = uiS;
				return;
			}
		} else if (rgb0 && rgb1) {
			if (!fGraphics) {
				fGraphics = true;
				PE_initialize_console(NULL, kPEGraphicsMode);
			}
			if (drawBgraWithUiOverlay(s0, fActiveLayer[l0].src, fActiveLayer[l0].dst,
			    s1, fActiveLayer[l1].src, fActiveLayer[l1].dst)) {
				*recordedOut = s1;
				return;
			}
		}
	}

	/*
	 * General multi-layer fallback: draw any biplanar YUV underlays first (0 -> 3), then
	 * draw 32-bit layers back-to-front (0 -> 3) so higher layers (e.g. UI + danmaku on
	 * layer 1) composite over lower detached Metal layers (e.g. video on layer 0).
	 */
	for (int pass = 0; pass < 2; pass++) {
		for (int layer = 0; layer < SWAP_LAYERS; layer++) {
			uint32_t sid = fActiveLayer[layer].sid;
			MiniIOSurface * s = fActiveLayer[layer].surface;
			if (sid == 0 || s == NULL) {
				continue;
			}
			bool isYuv = fbIsBiplanarYuv8(s->info.pixelFormat, s->info.planeCount);
			if ((pass == 0 && !isYuv) || (pass == 1 && isYuv)) {
				continue;
			}
			const int32_t * src = fActiveLayer[layer].src;
			const int32_t * dst = fActiveLayer[layer].dst;
			if (report) {
				IOLog("MiniIOMobileFramebuffer: swap %u layer %d: surface %u (%ux%u '%c%c%c%c') "
				    "from %d,%d %dx%d to %d,%d %dx%d, layers set 0x%x\n", swapWord(swap, SWAP_ID), layer, sid,
				    s->info.width, s->info.height,
				    (int) (s->info.pixelFormat >> 24 & 0xff), (int) (s->info.pixelFormat >> 16 & 0xff),
				    (int) (s->info.pixelFormat >> 8 & 0xff), (int) (s->info.pixelFormat & 0xff),
				    src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3], set);
			}
			if (isYuv) {
				if (!fGraphics) {
					fGraphics = true;
					PE_initialize_console(NULL, kPEGraphicsMode);
				}
				if (!loggedPlanar || layers != fLayersShown) {
					loggedPlanar = true;
					IOLog("MiniIOMobileFramebuffer: planar layer %d surface %u '%c%c%c%c' %ux%u "
					    "src=%d,%d+%dx%d dst=%d,%d+%dx%d yBPR=%u uvBPR=%u ycbcr=%u layers=0x%x\n",
					    layer, sid, (int) (s->info.pixelFormat >> 24 & 0xff),
					    (int) (s->info.pixelFormat >> 16 & 0xff), (int) (s->info.pixelFormat >> 8 & 0xff),
					    (int) (s->info.pixelFormat & 0xff), s->info.width, s->info.height,
					    src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3],
					    s->planes[0].bytesPerRow, s->planes[1].bytesPerRow, fbSurfaceYCbCrMatrix(s), layers);
				}
				drawYuvLayer(s, src, dst, !hasUnderlay);
				hasUnderlay = true;
			} else if (s->info.bytesPerElement == 4 && s->info.planeCount == 0) {
				if (!fGraphics) {
					fGraphics = true;
					PE_initialize_console(NULL, kPEGraphicsMode);
				}
				if (hasUnderlay) {
					compositeLayerOver(s, src, dst);
				} else {
					drawLayer(s, src, dst);
				}
				hasUnderlay = true;
				*recordedOut = s;
			}
		}
	}
	if (fIslandFresh) {
		islandPanel();
	}
}

#endif /* !MINI_FB_YUV_HOST_TEST */
#endif /* _MINI_FRAMEBUFFER_YUV_H */
