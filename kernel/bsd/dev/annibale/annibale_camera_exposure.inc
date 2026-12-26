/*
 * Sensor exposure, analog gain, and frame metadata helpers for SM8750 native camera modes:
 *   - Front sensor (sensor=2, OV20B40 mode 4, 2592x1458@30):
 *     FLL=3333, vertOffset=4, line_ns=10000, gain_unity=256, gain_max=4088, black=64 (10-bit)
 *   - Rear wide sensor (sensor=1, OVX8000/OV50E40 mode 24, 2560x1920@30):
 *     FLL=6250, vertOffset=32, line_ns=5333, gain_unity=256, gain_max=4096, black=64 (10-bit)
 */
#ifndef ANNIBALE_CAMERA_EXPOSURE_INC
#define ANNIBALE_CAMERA_EXPOSURE_INC

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#define OV20B_M4_FLL_MIN        3333u
#define OV20B_M4_FLL_MAX        6666u
#define OV20B_M4_MARGIN         4u
#define OV20B_M4_LINE_NS        10000u
#define OV20B_M4_GAIN_UNITY     256u
#define OV20B_M4_GAIN_DEFAULT   1024u
#define OV20B_M4_GAIN_MAX       4088u
#define OV20B_M4_BLACK_10BIT    64u

#define IMX471_M1_FLL_MIN       4304u
#define IMX471_M1_FLL_MAX       8608u
#define IMX471_M1_MARGIN        18u
#define IMX471_M1_LINE_NS       8000u
#define IMX471_M1_GAIN_UNITY    256u
#define IMX471_M1_GAIN_DEFAULT  1024u
#define IMX471_M1_GAIN_MAX      4096u
#define IMX471_M1_BLACK_10BIT   64u

#define IMX906_M1_FLL_MIN       3764u   /* mode[21] 60.0 fps (exact 2-reg diff 0x340/0x341 from mode[1]) */
#define IMX906_M1_FLL_30FPS     7528u   /* mode[1] 30.0 fps default for Photo / 30fps video */
#define IMX906_M1_FLL_MAX       9410u   /* 24 fps floor so indoor preview stays smooth */
#define IMX906_M1_MARGIN        24u
#define IMX906_M1_LINE_NS       4319u
#define IMX906_M1_GAIN_UNITY    256u
#define IMX906_M1_GAIN_DEFAULT  1536u   /* 6x default for bright frame 1 after lens switch */
#define IMX906_M1_GAIN_MAX      8192u   /* 32x max matches 14-bit gain code 15872 */
#define IMX906_M1_BLACK_10BIT   64u
/* Matches hummerMain.bin actuatorDriver (AK7377, slave8=0x18 / 7-bit=0x0c, init=62, bound=930). */
#define IMX906_FOCUS_REST       62u
#define IMX906_FOCUS_DEFAULT    320u
#define IMX906_FOCUS_MAX        960u

#define IMX355_M0_FLL_MIN       2532u
#define IMX355_M0_FLL_MAX       5064u
#define IMX355_M0_MARGIN        18u
#define IMX355_M0_LINE_NS       5264u
#define IMX355_M0_GAIN_UNITY    256u
#define IMX355_M0_GAIN_DEFAULT  1024u
#define IMX355_M0_GAIN_MAX      4096u
#define IMX355_M0_BLACK_10BIT   64u

#define OV02B10_M0_FLL_MIN      1221u
#define OV02B10_M0_FLL_MAX      2442u
#define OV02B10_M0_MARGIN       8u
#define OV02B10_M0_LINE_NS      27080u
#define OV02B10_M0_GAIN_UNITY   256u
#define OV02B10_M0_GAIN_DEFAULT 512u
#define OV02B10_M0_GAIN_MAX     3968u
#define OV02B10_M0_BLACK_10BIT  64u

#define OVX8000_M24_FLL_MIN     6250u
#define OVX8000_M24_FLL_MAX     12500u
#define OVX8000_M24_MARGIN      32u
#define OVX8000_M24_LINE_NS     5333u
#define OVX8000_M24_GAIN_UNITY  256u
#define OVX8000_M24_GAIN_MAX    4096u
#define OVX8000_M24_BLACK_10BIT 64u
/* Matches actuatorDriver initialCode (0x0113 = 275) and calibrated upper bound (700). */
#define OVX8000_FOCUS_DEFAULT   275u
#define OVX8000_FOCUS_MAX       700u

static uint32_t cam_native_exposure_lines;
static uint32_t cam_native_gain;
static uint32_t cam_native_frame_lines;
static uint32_t cam_native_applied_exposure_lines;
static uint32_t cam_native_applied_gain;
static uint32_t cam_native_applied_frame_lines;
static uint32_t cam_native_focus = OVX8000_FOCUS_DEFAULT;      /* back lens position asked for */
static uint32_t cam_native_applied_focus = ANNIBALE_CAMERA_NO_FOCUS;   /* ... written; no lens yet */
/*
 * The exposure and lens position the frames show, newest first: lines, gain, frame lines, focus as
 * written before each of the last three frames. A frame's pixels follow the exposure written two
 * frames before it (measured on the back camera, docs/progress/2026-11-21-user-test-issues.md) and
 * the lens position written one frame before it: the lens moves as soon as it is written, and on
 * kernel-12377-idle4-w7 (camera_test focus) the frame after the write had the new position's
 * sharpness (within 5%) at all 96 positions, and the frame exposed during the write was in between
 * where the sharpness changes steeply. The metadata reports these, so auto
 * exposure and focus wait for a change to be in the frames before they measure again.
 */
static uint32_t cam_native_shown[3][4];

static bool
cam_native_is_ov20b_m4(const struct annibale_camera_profile *p)
{
	return p != NULL && p->sensor == 2u && p->mode == 4u &&
	       p->width == 2592u && p->height == 1458u;
}

static bool
cam_native_is_imx471_m1(const struct annibale_camera_profile *p)
{
	return p != NULL && p->width == 2304u && p->height == 1728u &&
	       ((p->sensor == 2u && p->mode == 4u) || (p->sensor == 1u && p->mode == 24u));
}

static bool
cam_native_is_imx906_main(const struct annibale_camera_profile *p)
{
	return p != NULL && p->sensor == 1u && p->width == 4096u && p->height == 3072u;
}

static bool
cam_native_is_imx355_uw(const struct annibale_camera_profile *p)
{
	return p != NULL && p->sensor == 3u && p->width == 3264u && p->height == 2448u;
}

static bool
cam_native_is_ov02b10_macro(const struct annibale_camera_profile *p)
{
	return p != NULL && p->sensor == 0u && p->width == 1600u && p->height == 1200u;
}

static bool
cam_native_is_back_hw(const struct annibale_camera_profile *p)
{
	return p != NULL && p->sensor == 1u && !cam_native_is_imx471_m1(p);
}

static bool
cam_native_is_ovx8000_m24(const struct annibale_camera_profile *p)
{
	return p != NULL && p->sensor == 1u && p->mode == 24u &&
	       p->width == 2560u && p->height == 1920u;
}

static void
cam_native_exposure_invalidate(void)
{
	cam_native_applied_exposure_lines = 0;
	cam_native_applied_gain = 0;
	cam_native_applied_frame_lines = 0;
}

/* After each frame's register writes; `restart` when the stream starts with them. */
static void
cam_native_exposure_shown(bool restart)
{
	const uint32_t now[4] = {
		cam_native_applied_exposure_lines, cam_native_applied_gain, cam_native_applied_frame_lines,
		cam_native_applied_focus,
	};

	for (uint32_t i = 2; i > 0; i--) {
		memcpy(cam_native_shown[i], restart ? now : cam_native_shown[i - 1], sizeof(now));
	}
	memcpy(cam_native_shown[0], now, sizeof(now));
}

static void
cam_native_exposure_reset(void)
{
	cam_native_exposure_lines = 0;
	cam_native_gain = 0;
	cam_native_frame_lines = 0;
	cam_native_focus = OVX8000_FOCUS_DEFAULT;
	cam_native_exposure_invalidate();
}

static void
cam_native_exposure_defaults(const struct annibale_camera_profile *p)
{
	if (cam_native_is_ov20b_m4(p)) {
		cam_native_frame_lines = OV20B_M4_FLL_MIN;
		cam_native_exposure_lines = OV20B_M4_FLL_MIN - OV20B_M4_MARGIN;
		cam_native_gain = OV20B_M4_GAIN_DEFAULT;
	} else if (cam_native_is_imx471_m1(p)) {
		cam_native_frame_lines = IMX471_M1_FLL_MIN;
		cam_native_exposure_lines = IMX471_M1_FLL_MIN - IMX471_M1_MARGIN;
		cam_native_gain = IMX471_M1_GAIN_DEFAULT;
	} else if (cam_native_is_imx906_main(p)) {
		cam_native_frame_lines = IMX906_M1_FLL_30FPS;
		cam_native_exposure_lines = IMX906_M1_FLL_30FPS - IMX906_M1_MARGIN;
		cam_native_gain = IMX906_M1_GAIN_DEFAULT;
		cam_native_focus = IMX906_FOCUS_DEFAULT;
	} else if (cam_native_is_imx355_uw(p)) {
		cam_native_frame_lines = IMX355_M0_FLL_MIN;
		cam_native_exposure_lines = IMX355_M0_FLL_MIN - IMX355_M0_MARGIN;
		cam_native_gain = IMX355_M0_GAIN_DEFAULT;
	} else if (cam_native_is_ov02b10_macro(p)) {
		cam_native_frame_lines = OV02B10_M0_FLL_MIN;
		cam_native_exposure_lines = OV02B10_M0_FLL_MIN - OV02B10_M0_MARGIN;
		cam_native_gain = OV02B10_M0_GAIN_DEFAULT;
	} else if (cam_native_is_ovx8000_m24(p)) {
		cam_native_frame_lines = OVX8000_M24_FLL_MIN;
		cam_native_exposure_lines = OVX8000_M24_FLL_MIN - OVX8000_M24_MARGIN;
		cam_native_gain = OVX8000_M24_GAIN_UNITY;
		cam_native_focus = OVX8000_FOCUS_DEFAULT;
	} else {
		cam_native_exposure_reset();
	}
}

static bool
cam_native_exposure_set(const struct annibale_camera_profile *p,
    uint32_t lines, uint32_t gain, uint32_t frame_lines)
{
	if (lines == 0 || gain == 0) {
		return false;
	}
	if (cam_native_is_ov20b_m4(p)) {
		uint32_t fll = frame_lines >= OV20B_M4_FLL_MIN ?
		    MIN(frame_lines, OV20B_M4_FLL_MAX) : OV20B_M4_FLL_MIN;
		uint32_t max_lines = fll - OV20B_M4_MARGIN;
		cam_native_frame_lines = fll;
		cam_native_exposure_lines = MIN(MAX(lines, 4u), max_lines);
		cam_native_gain = MIN(MAX(gain, OV20B_M4_GAIN_UNITY), OV20B_M4_GAIN_MAX);
		return true;
	}
	if (cam_native_is_imx471_m1(p)) {
		uint32_t fll = frame_lines >= IMX471_M1_FLL_MIN ?
		    MIN(frame_lines, IMX471_M1_FLL_MAX) : IMX471_M1_FLL_MIN;
		uint32_t max_lines = fll - IMX471_M1_MARGIN;
		cam_native_frame_lines = fll;
		cam_native_exposure_lines = MIN(MAX(lines, 4u), max_lines);
		cam_native_gain = MIN(MAX(gain, IMX471_M1_GAIN_UNITY), IMX471_M1_GAIN_MAX);
		return true;
	}
	if (cam_native_is_imx906_main(p)) {
		uint32_t fll = frame_lines >= IMX906_M1_FLL_MIN ?
		    MIN(frame_lines, IMX906_M1_FLL_MAX) : IMX906_M1_FLL_30FPS;
		cam_native_frame_lines = fll;
		cam_native_exposure_lines = MIN(MAX(lines, 4u), fll - IMX906_M1_MARGIN);
		cam_native_gain = MIN(MAX(gain, IMX906_M1_GAIN_UNITY), IMX906_M1_GAIN_MAX);
		return true;
	}
	if (cam_native_is_imx355_uw(p)) {
		uint32_t fll = frame_lines >= IMX355_M0_FLL_MIN ?
		    MIN(frame_lines, IMX355_M0_FLL_MAX) : IMX355_M0_FLL_MIN;
		cam_native_frame_lines = fll;
		cam_native_exposure_lines = MIN(MAX(lines, 4u), fll - IMX355_M0_MARGIN);
		cam_native_gain = MIN(MAX(gain, IMX355_M0_GAIN_UNITY), IMX355_M0_GAIN_MAX);
		return true;
	}
	if (cam_native_is_ov02b10_macro(p)) {
		uint32_t fll = frame_lines >= OV02B10_M0_FLL_MIN ?
		    MIN(frame_lines, OV02B10_M0_FLL_MAX) : OV02B10_M0_FLL_MIN;
		cam_native_frame_lines = fll;
		cam_native_exposure_lines = MIN(MAX(lines, 4u), fll - OV02B10_M0_MARGIN);
		cam_native_gain = MIN(MAX(gain, OV02B10_M0_GAIN_UNITY), OV02B10_M0_GAIN_MAX);
		return true;
	}
	if (cam_native_is_ovx8000_m24(p)) {
		uint32_t fll = frame_lines >= OVX8000_M24_FLL_MIN ?
		    MIN(frame_lines, OVX8000_M24_FLL_MAX) : OVX8000_M24_FLL_MIN;
		uint32_t max_lines = fll - OVX8000_M24_MARGIN;
		cam_native_frame_lines = fll;
		cam_native_exposure_lines = MIN(MAX(lines, 8u), max_lines);
		cam_native_gain = MIN(MAX(gain, OVX8000_M24_GAIN_UNITY), OVX8000_M24_GAIN_MAX);
		return true;
	}
	return false;
}

/* Back camera only: the front one is fixed focus (its module has no actuator). */
static bool
cam_native_focus_set(const struct annibale_camera_profile *p, uint32_t position)
{
	if (cam_native_is_imx906_main(p)) {
		cam_native_focus = MIN(position, IMX906_FOCUS_MAX);
		return true;
	}
	if (!cam_native_is_ovx8000_m24(p)) {
		return false;
	}
	cam_native_focus = MIN(position, OVX8000_FOCUS_MAX);
	return true;
}

static void
cam_native_frame_exposure(const struct annibale_camera_profile *p,
    struct annibale_camera_frame *f)
{
	uint32_t lines = cam_native_shown[2][0], gain = cam_native_shown[2][1], frame_lines = cam_native_shown[2][2];

	if (f == NULL || lines == 0 || gain == 0) {
		return;
	}
	if (cam_native_is_ov20b_m4(p)) {
		f->black = OV20B_M4_BLACK_10BIT;
		f->exposure_lines = lines;
		f->line_ns = OV20B_M4_LINE_NS;
		f->gain = gain;
		f->gain_unity = OV20B_M4_GAIN_UNITY;
		f->gain_max = OV20B_M4_GAIN_MAX;
		f->frame_lines = frame_lines;
		f->frame_lines_min = OV20B_M4_FLL_MIN;
		f->frame_lines_max = OV20B_M4_FLL_MAX;
		f->margin = OV20B_M4_MARGIN;
	} else if (cam_native_is_imx471_m1(p)) {
		f->black = IMX471_M1_BLACK_10BIT;
		f->exposure_lines = lines;
		f->line_ns = IMX471_M1_LINE_NS;
		f->gain = gain;
		f->gain_unity = IMX471_M1_GAIN_UNITY;
		f->gain_max = IMX471_M1_GAIN_MAX;
		f->frame_lines = frame_lines;
		f->frame_lines_min = IMX471_M1_FLL_MIN;
		f->frame_lines_max = IMX471_M1_FLL_MAX;
		f->margin = IMX471_M1_MARGIN;
	} else if (cam_native_is_imx906_main(p)) {
		f->black = IMX906_M1_BLACK_10BIT;
		f->exposure_lines = lines;
		f->line_ns = IMX906_M1_LINE_NS;
		f->gain = gain;
		f->gain_unity = IMX906_M1_GAIN_UNITY;
		f->gain_max = IMX906_M1_GAIN_MAX;
		f->frame_lines = frame_lines;
		f->frame_lines_min = IMX906_M1_FLL_MIN;
		f->frame_lines_max = IMX906_M1_FLL_MAX;
		f->margin = IMX906_M1_MARGIN;
		f->focus = cam_native_shown[1][3];
	} else if (cam_native_is_imx355_uw(p)) {
		f->black = IMX355_M0_BLACK_10BIT;
		f->exposure_lines = lines;
		f->line_ns = IMX355_M0_LINE_NS;
		f->gain = gain;
		f->gain_unity = IMX355_M0_GAIN_UNITY;
		f->gain_max = IMX355_M0_GAIN_MAX;
		f->frame_lines = frame_lines;
		f->frame_lines_min = IMX355_M0_FLL_MIN;
		f->frame_lines_max = IMX355_M0_FLL_MAX;
		f->margin = IMX355_M0_MARGIN;
	} else if (cam_native_is_ov02b10_macro(p)) {
		f->black = OV02B10_M0_BLACK_10BIT;
		f->exposure_lines = lines;
		f->line_ns = OV02B10_M0_LINE_NS;
		f->gain = gain;
		f->gain_unity = OV02B10_M0_GAIN_UNITY;
		f->gain_max = OV02B10_M0_GAIN_MAX;
		f->frame_lines = frame_lines;
		f->frame_lines_min = OV02B10_M0_FLL_MIN;
		f->frame_lines_max = OV02B10_M0_FLL_MAX;
		f->margin = OV02B10_M0_MARGIN;
	} else if (cam_native_is_ovx8000_m24(p)) {
		f->black = OVX8000_M24_BLACK_10BIT;
		f->exposure_lines = lines;
		f->line_ns = OVX8000_M24_LINE_NS;
		f->gain = gain;
		f->gain_unity = OVX8000_M24_GAIN_UNITY;
		f->gain_max = OVX8000_M24_GAIN_MAX;
		f->frame_lines = frame_lines;
		f->frame_lines_min = OVX8000_M24_FLL_MIN;
		f->frame_lines_max = OVX8000_M24_FLL_MAX;
		f->margin = OVX8000_M24_MARGIN;
		f->focus = cam_native_shown[1][3];
	}
}

#endif /* ANNIBALE_CAMERA_EXPOSURE_INC */
