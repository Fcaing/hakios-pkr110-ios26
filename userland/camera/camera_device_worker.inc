/* Exposure/AF/tuning helpers and capture worker loop, included into camera_device_stream.inc. */
#include "camera_pdaf.inc"

#define M2_AE_TRACE_TRIGGER     "/private/var/tmp/m2-camtrace"
#define M2_AE_TRACE_FRAMES      600u
#define PREVIEW_TRACE_TRIGGER   "/private/var/tmp/annibale-preview-trace"
#define PREVIEW_TRACE_FRAMES    1024u

/*
 * The scene's light as the cameras' tuning measures it (Qualcomm's lux index, higher is darker): about
 * 46 a doubling of exposure times gain, 197 at a 33 ms exposure and 1x -- the black level's ranges in
 * the tuning of the wide camera pair lux indexes with gains, 195-200 with 1-1.1x and 380-385 with
 * 15.9-16x, at the longest exposure a frame at 30 a second allows.
 */
static float
lux_index(const struct isp *isp, const struct annibale_camera_frame *f)
{
	if (f->exposure_lines == 0 || f->line_ns == 0 || f->gain == 0 || f->gain_unity == 0) {
		return NAN;
	}
	double exposure = f->exposure_lines * (double)f->line_ns / 1e9 * f->gain / f->gain_unity * isp->digital;

	return (float)(197 + 46 * log2(exposure > 1e-6 ? exposure / 0.0333 : 1e-6 / 0.0333));
}

/*
 * The light's colour temperature: where the white balance is on the line of the tuning's reference
 * lights; without them, guessed from how much more the blue is raised than the red, by what is typical of a phone's sensor --
 * blue's gain over red's about 0.8 in daylight (6500 K), 1.3 under a fluorescent tube (4000 K), 2 under
 * a filament lamp (2850 K) -- between those on the logarithm of the ratio, and no further.
 */
static float
colour_temperature(const struct isp *isp)
{
	static const float ratio[3] = { 0.8f, 1.3f, 2.0f }, kelvin[3] = { 6500, 4000, 2850 };
	float r = isp->wb[0] > 0 ? isp->wb[2] / isp->wb[0] : 1, cct = isp_cct(isp);

	if (cct > 0) {
		return cct;     /* (by the tuning's reference lights) */
	}

	if (r <= ratio[0]) {
		return kelvin[0];
	}
	for (int i = 1; i < 3; i++) {
		if (r <= ratio[i]) {
			float t = logf(r / ratio[i - 1]) / logf(ratio[i] / ratio[i - 1]);

			return kelvin[i - 1] + t * (kelvin[i] - kelvin[i - 1]);
		}
	}
	return kelvin[2];
}

/*
 * Focus, where the camera has a lens motor (the frames' focus is a position, not ANNIBALE_CAMERA_NO_FOCUS:
 * the wide camera's): by contrast, as there is nothing else to go by -- the sensor's phase-detection
 * pixels are not read. A search goes through CMCapture's search positions (AFSearchPositions, 0 to 255
 * over the lens's travel), from the end nearer the lens, and stops early as AFEarlyOutParams say; the
 * lens then goes to the peak of a parabola through the sharpest position and its two neighbours
 * (AFPeakPredictionEnabled). Each position is measured on the first frame taken there: the lens moves
 * while the frame before it is exposed.
 */
enum { AF_WATCH, AF_STEADY, AF_HILL, AF_SEARCH, AF_FINE, AF_SETTLE };
#define AF_NEAR         16              /* (off the stop at 0) */
#define AF_FAR          700             /* (matches the module file's calibrated actuator region bound) */

#define AF_LONG_MOVE    100             /* lens positions: a move this long takes a frame more to settle */

struct af {
	int             state;
	uint32_t        at;             /* where the lens was told to go */
	struct af_search search;        /* the stream's, as it was when this search began */
	uint32_t        pos[AF_POSITIONS];      /* the search's lens positions, in the order taken */
	float           sharp[AF_POSITIONS];
	unsigned        next, best, below;      /* the position being measured; the sharpest; how many since below it */
	float           sharpness, level;       /* in focus: the middle's, to watch */
	float           last_sharpness, last_level;
	unsigned        unlike, steady, steps;
	bool            now;            /* asked for: no waiting for the picture to keep still */
	float           sum_sharpness, sum_level;
	unsigned        measured;
	unsigned        lag;            /* frames not yet taken where the lens was told to go */
	unsigned        skip;           /* frames taken there to pass over before measuring */
	uint64_t        began;          /* when the search began (mach_absolute_time) */
	struct pdaf_cal pdaf;
	bool            pdaf_mode;      /* current AF_SEARCH is driven by PDAF direct jump */
	unsigned        pdaf_iter;
	unsigned        pdaf_defocus;
	unsigned        search_count;
	uint32_t        fine_pos[5];
	float           fine_sharp[5];
	unsigned        fine_idx;
	unsigned        fine_count;
	bool            settled;
	uint64_t        settled_at;
	unsigned        ae_wait;
	bool            video_recording;
	uint32_t        hill_p0, hill_p1;
	float           hill_s0, hill_s1, hill_level0;
	int             hill_dir;
	unsigned        hill_phase;
	unsigned        watch_tick;
};

static uint32_t af_near_bound = AF_NEAR;
static uint32_t af_far_bound = AF_FAR;

static void
af_go(int device, struct af *af, uint32_t target)
{
	struct annibale_camera_command c = { .command = ANNIBALE_CAMERA_FOCUS };
	uint32_t from = af->at;

	af->at = c.a = target < af_near_bound ? af_near_bound : target > af_far_bound ? af_far_bound : target;
	af->steps++;
	af->lag = 0;
	/*
	 * The frame after a move of a search step (62 positions) already has the new position's sharpness;
	 * after a longer one the lens is still moving there: the first frame after the move back to the
	 * peak (130 positions) read 0.011 against 0.025 searched beside it, and one at the start of a
	 * search (330 positions) read as sharp as the place it left (kernel-12377-af1-w9, -w10).
	 */
	uint32_t move = from > af->at ? from - af->at : af->at - from;
	uint32_t skip_thr = (af_far_bound >= 800u) ? 260u : AF_LONG_MOVE;
	af->skip = move > skip_thr ? 1 : 0;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
	(void)write(device, &c, sizeof(c));
}

static void
af_search(int device, struct af *af)
{
	const struct af_search *p = &af->search;
	if (af_far_bound >= 800u) {
		static const uint32_t imx906_pts[12] = {
			120, 175, 230, 285, 340, 400, 460, 520, 585, 650, 730, 820
		};
		bool backwards = (af->at > 470u);
		af->search_count = 12u;
		for (unsigned i = 0; i < 12u; i++) {
			uint32_t pt = imx906_pts[backwards ? (11u - i) : i];
			if (pt < af_near_bound) pt = af_near_bound;
			if (pt > af_far_bound) pt = af_far_bound;
			af->pos[i] = pt;
		}
	} else {
		uint32_t first = af_near_bound + p->position[0] * (af_far_bound - af_near_bound) / 255,
		    last = af_near_bound + p->position[p->count - 1] * (af_far_bound - af_near_bound) / 255;
		bool backwards = (af->at > first ? af->at - first : first - af->at) > (af->at > last ? af->at - last : last - af->at);
		af->search_count = p->count;
		for (unsigned i = 0; i < p->count; i++) {
			af->pos[i] = af_near_bound + p->position[backwards ? p->count - 1 - i : i] * (af_far_bound - af_near_bound) / 255;
		}
	}
	af->state = AF_SEARCH;
	af->next = af->best = af->below = 0;
	af->steps = 0;
	af->began = mach_absolute_time();
	af_go(device, af, af->pos[0]);
}

/* the sharpest position, or the peak of the parabola through it and its neighbours */
static uint32_t
af_peak(const struct af *af)
{
	unsigned b = af->best;

	if (!af->search.peak_prediction || b == 0 || b >= af->next) {
		return af->pos[b];
	}
	double x0 = af->pos[b - 1], x1 = af->pos[b], x2 = af->pos[b + 1];
	double y0 = af->sharp[b - 1], y1 = af->sharp[b], y2 = af->sharp[b + 1];
	double d = (x0 - x1) * (x0 - x2) * (x1 - x2);
	double a = (x2 * (y1 - y0) + x1 * (y0 - y2) + x0 * (y2 - y1)) / d;
	double bb = (x2 * x2 * (y0 - y1) + x1 * x1 * (y2 - y0) + x0 * x0 * (y1 - y2)) / d;

	if (a >= 0) {
		return af->pos[b];
	}
	double peak = -bb / (2 * a), lo = x0 < x2 ? x0 : x2, hi = x0 < x2 ? x2 : x0;

	return (uint32_t)(peak < lo ? lo : peak > hi ? hi : peak + 0.5);
}

static void
af_frame(int device, struct af *af, const struct annibale_camera_frame *f, const uint8_t *raw,
    const uint8_t *pd_raw, const float window[4], bool locked, bool ae_pending, unsigned hfr_div)
{
	float level, sharpness;
	unsigned needed = f->gain >= 28 * f->gain_unity ? 2 : 1;      /* (only deep dark needs 2-frame averaging) */

	if (f->focus == ANNIBALE_CAMERA_NO_FOCUS) {
		return;
	}
	if (f->sensor == 1u && f->width == 4096u) {
		af_near_bound = PDAF_IMX906_AF_NEAR;
		af_far_bound = PDAF_IMX906_AF_FAR;
	} else {
		af_near_bound = AF_NEAR;
		af_far_bound = AF_FAR;
	}
	if (af->at == 0) {
		af->at = f->focus;              /* (where the kernel put it) */
		if (f->sensor == 1u && f->width == 4096u && !af->settled && (af->at < 150u || af->at > 600u)) {
			af_go(device, af, 260u); /* park at indoor hyperfocal ~1.5-2m */
			return;
		}
	}
	/* A frame reports the lens position it was taken at: measure the ones taken where it was told. */
	if (f->focus != af->at && af->lag < 4) {
		af->lag++;
		return;
	}
	af->lag = 0;
	if (af->skip > 0) {
		af->skip--;
		return;
	}
	if (af->state == AF_WATCH && af->settled && !locked) {
		unsigned wdiv = 4u * (hfr_div > 0u ? hfr_div : 1u);
		if ((af->watch_tick++ % wdiv) != 0u) {
			return;
		}
	} else if (af->state != AF_WATCH) {
		af->watch_tick = 0;
	}
	sharpness = isp_sharpness(f, raw, window[0], window[1], window[2], window[3], &level);
	af->sum_sharpness += sharpness;
	af->sum_level += level;
	if (++af->measured < needed) {
		return;
	}
	sharpness = af->sum_sharpness / af->measured;
	level = af->sum_level / af->measured;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
	struct pdaf_result pd;
	bool pd_ok = af->pdaf.valid && pd_raw != NULL &&
	    pdaf_measure(&af->pdaf, f, pd_raw, window, af->at, &pd);
	switch (af->state) {
	case AF_WATCH: {
		static mach_timebase_info_data_t w_tb;
		if (w_tb.denom == 0) mach_timebase_info(&w_tb);
		if (hfr_div < 1u) hfr_div = 1u;
		if (af->settled && !af->now && af->settled_at != 0) {
			double since_ms = (double)(mach_absolute_time() - af->settled_at) * w_tb.numer / w_tb.denom / 1e6;
			if (since_ms < 900.0) {
				af->pdaf_defocus = 0;
				af->unlike = 0;
				return;
			}
		}
		float trig_dac = af->pdaf.is_imx906 ? PDAF_IMX906_TRIGGER_DAC : PDAF_DEFOCUS_TRIGGER_DAC;
		bool pd_big = af->pdaf.is_imx906 ?
		    (fabsf(pd.delta_dac) >= trig_dac && fabsf(pd.disparity) >= 0.75f && pd.confidence >= 150u) :
		    (fabsf(pd.delta_dac) >= trig_dac);
		unsigned need_pd = 3u * hfr_div;
		if (!locked && pd_ok && pd_big) {
			if (++af->pdaf_defocus >= need_pd) {
				af->pdaf_defocus = 0;
				af->state = AF_STEADY;
				af->steady = 0;
				af->ae_wait = 0;
				af->last_sharpness = sharpness;
				af->last_level = level;
				return;
			}
		} else {
			af->pdaf_defocus = 0;
		}
		/* Anti-hunting veto: never refocus on contrast jitter when 2PD PDAF confirms sharp focus. */
		if (af->pdaf.is_imx906 && pd_ok && fabsf(pd.disparity) < 0.60f && pd.confidence >= 140u) {
			af->unlike = 0;
			return;
		}
		if (locked) {
			af->unlike = 0;
			return;
		}
	}
		if (af->settled && af->sharpness < 0.002f) {
			if (sharpness < 0.008f && fabsf(level - af->level) <= fmaxf(af->level * 0.35f, 12.0f)) {
				af->unlike = 0;
				return;
			}
		} else if (af->sharpness > 0 &&
		    sharpness > af->sharpness * (af->video_recording ? 0.76f : 0.80f) &&
		    level > af->level * 0.78f && level < af->level * 1.32f + 4.0f) {
			af->unlike = 0;
			return;
		}
		if (af->sharpness > 0 && ++af->unlike < 2u) {
			return;
		}
		af->state = AF_STEADY;
		af->steady = 0;
		af->ae_wait = 0;
		af->last_sharpness = sharpness;
		af->last_level = level;
		return;
	case AF_STEADY:
		if (hfr_div < 1u) hfr_div = 1u;
		if (((!af->settled && (ae_pending || level < 22.0f) && af->ae_wait < 6u * hfr_div)) ||
		    (!af->now && level < 4.0f && af->ae_wait < 8u * hfr_div)) {
			af->ae_wait++;
			af->last_sharpness = sharpness;
			af->last_level = level;
			return;
		}
		if (fabsf(sharpness - af->last_sharpness) < 0.15f * fmaxf(af->last_sharpness, 0.001f) &&
		    fabsf(level - af->last_level) < 0.12f * fmaxf(af->last_level, 8.0f)) {
			af->steady++;
		} else {
			af->steady = 0;
		}
		af->last_sharpness = sharpness;
		af->last_level = level;
		if (af->steady < 3u * hfr_div && !af->now) {
			return;
		}
		af->now = false;
		if (pd_ok) {
			af->pdaf_mode = true;
			af->pdaf_iter = 0;
			af->state = AF_SEARCH;
			af->steps = 0;
			af->best = 0;
			af->pos[0] = pd.target_dac;
			af->sharp[0] = sharpness;
			af->began = mach_absolute_time();
			say("focus: pdaf start at %u -> %u (disp %.2f px, dcc %.2f, conf %u)",
			    af->at, pd.target_dac, pd.disparity, pd.dcc, pd.confidence);
			af_go(device, af, pd.target_dac);
			return;
		}
		af->pdaf_mode = false;
		if (level < 4.0f) {
			af->steady = 0;
			return;
		}
		/* Fast local hill-climb around current lens position first (3-5 moves, no blur sweep!) */
		if (af->settled && level >= 6.0f && af->at > af_near_bound && af->at < af_far_bound) {
			int32_t probe = (af_far_bound >= 800u) ? 28 : 20;
			af->hill_p0 = af->at;
			af->hill_s0 = sharpness;
			af->hill_level0 = level;
			af->hill_dir = 1;
			af->hill_phase = 1u;
			af->steps = 0;
			af->best = 0;
			af->next = 0;
			af->below = 0;
			af->began = mach_absolute_time();
			int32_t p1 = (int32_t)af->at + probe;
			if (p1 > (int32_t)af_far_bound) p1 = (int32_t)af_far_bound;
			af->hill_p1 = (uint32_t)p1;
			af->state = AF_HILL;
			af_go(device, af, af->hill_p1);
			return;
		}
		af_search(device, af);
		return;
	case AF_HILL: {
		int32_t probe = (af_far_bound >= 800u) ? 28 : 20;
		int32_t step = (af_far_bound >= 800u) ? 32 : 24;
		say("focus: hill %u: sharpness %.4f level %.1f frame %llu", af->at, sharpness, level, f->sequence);
		if (af->hill_phase == 1u) {
			af->hill_s1 = sharpness;
			if (sharpness > af->hill_s0 * 1.18f) {
				af->pos[0] = af->hill_p0; af->sharp[0] = af->hill_s0;
				af->pos[1] = af->at;      af->sharp[1] = sharpness;
				af->next = 1u; af->best = 1u; af->below = 0; af->hill_phase = 2u;
				int32_t nxt = (int32_t)af->at + af->hill_dir * step;
				if (nxt > (int32_t)af_far_bound) nxt = (int32_t)af_far_bound;
				if ((uint32_t)nxt != af->at) { af_go(device, af, (uint32_t)nxt); return; }
				af->state = AF_SETTLE; af_go(device, af, af->at); return;
			}
			int32_t p2 = (int32_t)af->hill_p0 - probe;
			if (p2 < (int32_t)af_near_bound) p2 = (int32_t)af_near_bound;
			if ((uint32_t)p2 != af->hill_p0 && (uint32_t)p2 != af->hill_p1) {
				af->hill_phase = 3u;
				af_go(device, af, (uint32_t)p2);
				return;
			}
			af_search(device, af);
			return;
		}
		if (af->hill_phase == 3u) {
			float s2 = sharpness; uint32_t p2 = af->at;
			if (af->hill_s1 > af->hill_s0 * 1.03f && af->hill_s1 >= s2) {
				af->pos[0] = p2;          af->sharp[0] = s2;
				af->pos[1] = af->hill_p0; af->sharp[1] = af->hill_s0;
				af->pos[2] = af->hill_p1; af->sharp[2] = af->hill_s1;
				af->next = 2u; af->best = 2u; af->below = 0; af->hill_dir = 1; af->hill_phase = 2u;
				int32_t nxt = (int32_t)af->hill_p1 + step;
				if (nxt <= (int32_t)af_far_bound) { af_go(device, af, (uint32_t)nxt); return; }
				af->state = AF_SETTLE; af_go(device, af, af->hill_p1); return;
			}
			if (s2 > af->hill_s0 * 1.03f && s2 > af->hill_s1) {
				af->pos[0] = af->hill_p1; af->sharp[0] = af->hill_s1;
				af->pos[1] = af->hill_p0; af->sharp[1] = af->hill_s0;
				af->pos[2] = p2;          af->sharp[2] = s2;
				af->next = 2u; af->best = 2u; af->below = 0; af->hill_dir = -1; af->hill_phase = 2u;
				int32_t nxt = (int32_t)p2 - step;
				if (nxt >= (int32_t)af_near_bound) { af_go(device, af, (uint32_t)nxt); return; }
				af->state = AF_SETTLE; af_go(device, af, p2); return;
			}
			/* Peak already bracketed at p0 if clearly sharper than both neighbours */
			if (af->hill_s0 >= 0.008f && af->hill_s0 > af->hill_s1 * 1.03f && af->hill_s0 > s2 * 1.03f) {
				af->pos[0] = p2; af->sharp[0] = s2;
				af->pos[1] = af->hill_p0; af->sharp[1] = af->hill_s0;
				af->pos[2] = af->hill_p1; af->sharp[2] = af->hill_s1;
				af->next = 2u; af->best = 1u;
				af->state = AF_SETTLE;
				af_go(device, af, af_peak(af));
				return;
			}
			/* Flat featureless wall -> stay put instead of triggering a 2s blur sweep */
			if (af->hill_s0 < 0.004f && af->hill_s1 < 0.004f && s2 < 0.004f) {
				af->state = AF_SETTLE;
				af_go(device, af, af->hill_p0);
				return;
			}
			/* Ambiguous textured scene -> fall back to optical sweep */
			af_search(device, af);
			return;
		}
		/* hill_phase == 2: climb until sharpness drops past peak (max 8 steps) */
		if (af->next + 1u < AF_POSITIONS) {
			af->next++;
			af->pos[af->next] = af->at;
			af->sharp[af->next] = sharpness;
		}
		if (sharpness > af->sharp[af->best]) {
			af->best = af->next;
			af->below = 0;
		} else {
			af->below++;
		}
		if (af->below >= 1u || af->steps >= 14u) {
			af->state = AF_SETTLE;
			af_go(device, af, af_peak(af));
			return;
		}
		int32_t nxt = (int32_t)af->at + af->hill_dir * step;
		if (nxt < (int32_t)af_near_bound || nxt > (int32_t)af_far_bound) {
			af->state = AF_SETTLE;
			af_go(device, af, af_peak(af));
			return;
		}
		af_go(device, af, (uint32_t)nxt);
		return;
	}
	case AF_SEARCH: {
		if (af->pdaf_mode) {
			if (!pd_ok) {
				af->pdaf_mode = false;
				af_search(device, af);
				return;
			}
			say("focus: pdaf iter %u at %u -> %u (disp %.2f px, delta %.1f, conf %u)",
			    af->pdaf_iter, af->at, pd.target_dac, pd.disparity, pd.delta_dac, pd.confidence);
			af->best = 0;
			af->pos[0] = pd.target_dac;
			af->sharp[0] = sharpness;
			float conv_dac = af->pdaf.is_imx906 ? PDAF_IMX906_CONVERGE_DAC : PDAF_CONVERGE_DAC;
			unsigned max_it = af->pdaf.is_imx906 ? PDAF_IMX906_MAX_ITERS : PDAF_MAX_ITERS;
			if (fabsf(pd.delta_dac) <= conv_dac || pd.target_dac == af->at || af->pdaf_iter >= max_it) {
				af->state = AF_SETTLE;
				if (fabsf(pd.delta_dac) > 4.0f && pd.target_dac != af->at) {
					af_go(device, af, pd.target_dac);
				}
				return;
			}
			af->pdaf_iter++;
			af_go(device, af, pd.target_dac);
			return;
		}
		const struct af_search *p = &af->search;

		say("focus: searched %u: sharpness %.4f level %.1f frame %llu", af->at, sharpness, level, f->sequence);
		af->sharp[af->next] = sharpness;
		if (sharpness > af->sharp[af->best]) {
			af->best = af->next;
			af->below = 0;
		} else if (sharpness < af->sharp[af->best] * (1 - p->early_out_drop) && (af->best > 0 || p->early_out_at_start)) {
			af->below++;
		}
		unsigned scount = af->search_count ? af->search_count : p->count;
		if (af->next + 1 < scount && !(p->early_out && af->below >= p->early_out_count && af->sharp[af->best] >= 0.012f)) {
			af_go(device, af, af->pos[++af->next]);
			return;
		}
		uint32_t p0 = af_peak(af);
		if (level >= 12.0f && af->sharp[af->best] >= 0.004f && af_far_bound >= 700u) {
			static const int32_t offs[5] = { -36, -18, 0, 18, 36 };
			uint32_t lo_p = p0 > af_near_bound + 36u ? p0 - 36u : af_near_bound;
			uint32_t hi_p = p0 + 36u < af_far_bound ? p0 + 36u : af_far_bound;
			bool rev = (af->at > lo_p ? af->at - lo_p : lo_p - af->at) > (af->at > hi_p ? af->at - hi_p : hi_p - af->at);
			unsigned n_fine = 0u;
			for (unsigned k = 0; k < 5u; k++) {
				int32_t tp = (int32_t)p0 + offs[rev ? (4u - k) : k];
				if (tp < (int32_t)af_near_bound) tp = (int32_t)af_near_bound;
				if (tp > (int32_t)af_far_bound) tp = (int32_t)af_far_bound;
				if (n_fine > 0u && af->fine_pos[n_fine - 1u] == (uint32_t)tp) {
					continue;
				}
				af->fine_pos[n_fine++] = (uint32_t)tp;
			}
			if (n_fine >= 3u) {
				af->fine_count = n_fine;
				af->fine_idx = 0;
				af->state = AF_FINE;
				af_go(device, af, af->fine_pos[0]);
				return;
			}
		}
		af->state = AF_SETTLE;
		af_go(device, af, p0);
		return;
	}
	case AF_FINE: {
		unsigned fc = af->fine_count ? af->fine_count : 5u;
		af->fine_sharp[af->fine_idx] = sharpness;
		say("focus: fine %u: sharpness %.4f level %.1f frame %llu", af->at, sharpness, level, f->sequence);
		if (af->fine_idx + 1u < fc) {
			af->fine_idx++;
			af_go(device, af, af->fine_pos[af->fine_idx]);
			return;
		}
		unsigned bi = 0;
		for (unsigned k = 1u; k < fc; k++) {
			if (af->fine_sharp[k] > af->fine_sharp[bi]) bi = k;
		}
		uint32_t fbest = af->fine_pos[bi];
		float ybest = af->fine_sharp[bi];
		if (bi > 0u && bi + 1u < fc) {
			double x0 = af->fine_pos[bi - 1u], x1 = af->fine_pos[bi], x2 = af->fine_pos[bi + 1u];
			double y0 = af->fine_sharp[bi - 1u], y1 = af->fine_sharp[bi], y2 = af->fine_sharp[bi + 1u];
			double d = (x0 - x1) * (x0 - x2) * (x1 - x2);
			if (fabs(d) > 1e-6) {
				double a = (x2 * (y1 - y0) + x1 * (y0 - y2) + x0 * (y2 - y1)) / d;
				double bb = (x2 * x2 * (y0 - y1) + x1 * x1 * (y2 - y0) + x0 * x0 * (y1 - y2)) / d;
				if (a < 0.0) {
					double pk = -bb / (2.0 * a);
					double lo = x0 < x2 ? x0 : x2, hi = x0 < x2 ? x2 : x0;
					fbest = (uint32_t)(pk < lo ? lo : pk > hi ? hi : pk + 0.5);
				}
			}
		}
		if (ybest < af->sharp[af->best] * 0.96f) {
			fbest = af->pos[af->best];
		}
		af->state = AF_SETTLE;
		af_go(device, af, fbest);
		return;
	}
	case AF_SETTLE: {
		static mach_timebase_info_data_t tb;

		if (tb.denom == 0) {
			mach_timebase_info(&tb);
		}
		af->state = AF_WATCH;
		af->settled = true;
		af->settled_at = mach_absolute_time();
		af->pdaf_mode = false;
		af->pdaf_defocus = 0;
		af->sharpness = sharpness;
		af->level = level;
		af->unlike = 0;
		say("focus: the lens at %u after %u moves in %.0f ms (sharpness %.3f, the best searched %.3f at %u)", af->at,
		    af->steps, (double)(mach_absolute_time() - af->began) * tb.numer / tb.denom / 1e6, sharpness,
		    af->sharp[af->best], af->pos[af->best]);
		return;
	}
	}
}

/* pkr110 built-in calibrated tuning (Planckian refs + 2-light CCM + radial cos^4 LSC + DRC gamma). */
static void
fill_radial_lsc(float out[4 * LSC_H * LSC_W], float corner_boost)
{
	const int grid = LSC_H * LSC_W;
	for (int gy = 0; gy < LSC_H; gy++) {
		float ny = (2.0f * gy) / (LSC_H - 1) - 1.0f;
		for (int gx = 0; gx < LSC_W; gx++) {
			float nx = (2.0f * gx) / (LSC_W - 1) - 1.0f;
			float r2 = (nx * nx + ny * ny) * 0.5f; /* 0 center, 1 corner */
			if (r2 > 1.0f) r2 = 1.0f;
			float g = 1.0f + (corner_boost - 1.0f) * r2 * r2;
			int idx = gy * LSC_W + gx;
			out[idx] = g * (1.0f + 0.04f * r2);            /* R slightly warmer falloff */
			out[grid + idx] = g;
			out[2 * grid + idx] = g;
			out[3 * grid + idx] = g * (1.0f + 0.02f * r2);
		}
	}
}

static void
apply_pkr110_default_tuning(struct isp *isp, uint32_t sensor)
{
	/* Normalized 3x3 CCMs (row sums == 1.00) for 3000K warm & 5500K daylight per sensor */
	static const float ccm_main_warm[9]  = {  1.52f, -0.40f, -0.12f, -0.22f, 1.38f, -0.16f, -0.06f, -0.34f, 1.40f };
	static const float ccm_main_day[9]   = {  1.65f, -0.52f, -0.13f, -0.20f, 1.42f, -0.22f, -0.05f, -0.38f, 1.43f };
	static const float ccm_wide_warm[9]  = {  1.46f, -0.36f, -0.10f, -0.20f, 1.36f, -0.16f, -0.05f, -0.31f, 1.36f };
	static const float ccm_wide_day[9]   = {  1.58f, -0.46f, -0.12f, -0.18f, 1.40f, -0.22f, -0.04f, -0.35f, 1.39f };
	static const float ccm_front_warm[9] = {  1.44f, -0.35f, -0.09f, -0.19f, 1.35f, -0.16f, -0.05f, -0.32f, 1.37f };
	static const float ccm_front_day[9]  = {  1.55f, -0.45f, -0.10f, -0.18f, 1.38f, -0.20f, -0.04f, -0.36f, 1.40f };
	static const float ccm_macro_warm[9] = {  1.36f, -0.28f, -0.08f, -0.16f, 1.30f, -0.14f, -0.04f, -0.27f, 1.31f };
	static const float ccm_macro_day[9]  = {  1.45f, -0.35f, -0.10f, -0.15f, 1.32f, -0.17f, -0.05f, -0.30f, 1.35f };
	static float lsc_buf[4][4 * LSC_H * LSC_W];
	static bool lsc_ready[4];

	const float *ccm_w = ccm_front_warm, *ccm_d = ccm_front_day;
	float drc = 1.25f, corner = 1.38f;
	float rg_scale = 1.0f, bg_scale = 1.0f;
	if (sensor == 1u) {        /* IMX906 main (measured R/G=0.412, B/G=0.506) */
		ccm_w = ccm_main_warm; ccm_d = ccm_main_day; drc = 1.30f; corner = 1.38f;
		rg_scale = 0.76f; bg_scale = 0.84f;
	} else if (sensor == 3u) { /* IMX355 ultrawide (measured R/G=0.429, B/G=0.571) */
		ccm_w = ccm_wide_warm; ccm_d = ccm_wide_day; drc = 1.25f; corner = 1.60f;
		rg_scale = 0.79f; bg_scale = 0.93f;
	} else if (sensor == 0u) { /* OV02B10 macro */
		ccm_w = ccm_macro_warm; ccm_d = ccm_macro_day; drc = 1.20f; corner = 1.25f;
		rg_scale = 1.00f; bg_scale = 0.92f;
	} else {                   /* IMX471 front (measured R/G=0.459, B/G=0.531) */
		ccm_w = ccm_front_warm; ccm_d = ccm_front_day; drc = 1.25f; corner = 1.35f;
		rg_scale = 0.85f; bg_scale = 0.87f;
	}
	uint32_t si = sensor < 4u ? sensor : 2u;
	if (!lsc_ready[si]) {
		fill_radial_lsc(lsc_buf[si], corner);
		lsc_ready[si] = true;
	}
	isp_destroy(isp);
	struct isp_tuning *t = calloc(1, sizeof(*t));
	if (t != NULL) {
		/* 5 Planckian reference lights (r/g, b/g, CCT K) from shade (6500K) to tungsten (2850K) */
		static const float base_refs[5][3] = {
			{ 0.45f, 0.72f, 6500.0f },
			{ 0.54f, 0.61f, 5200.0f },
			{ 0.62f, 0.51f, 4200.0f },
			{ 0.73f, 0.42f, 3500.0f },
			{ 0.88f, 0.34f, 2850.0f },
		};
		t->refs = 5;
		for (uint32_t i = 0; i < 5; i++) {
			t->ref[i][0] = base_refs[i][0] * rg_scale;
			t->ref[i][1] = base_refs[i][1] * bg_scale;
			t->ref[i][2] = base_refs[i][2];
		}
		t->ccm.lights = 1;
		t->ccm.light[0].lux_from = 0.0f;
		t->ccm.light[0].lux_to = 600.0f;
		t->ccm.light[0].ccts = 2;
		t->ccm.light[0].cct_from[0] = 2850.0f; t->ccm.light[0].cct_to[0] = 3500.0f; t->ccm.light[0].v[0] = ccm_w;
		t->ccm.light[0].cct_from[1] = 5000.0f; t->ccm.light[0].cct_to[1] = 6500.0f; t->ccm.light[0].v[1] = ccm_d;
		t->lsc.lights = 1;
		t->lsc.light[0].lux_from = 0.0f;
		t->lsc.light[0].lux_to = 600.0f;
		t->lsc.light[0].ccts = 1;
		t->lsc.light[0].cct_from[0] = 2850.0f; t->lsc.light[0].cct_to[0] = 6500.0f; t->lsc.light[0].v[0] = lsc_buf[si];
		t->file = NULL;
		isp->tuning = t;
	}
	isp_set_ccm(isp, ccm_d);
	isp_tune(isp, 250.0f, 5200.0f);
	isp_set_drc(isp, drc);
	isp->wb[0] = 1.0f / (0.54f * rg_scale);
	isp->wb[1] = 1.0f;
	isp->wb[2] = 1.0f / (0.61f * bg_scale);
	isp->awb_frames = 0;
	say("applied pkr110 calibrated tuning for sensor=%u (drc=%.2f lsc_corner=%.2f refs=5 wb=[%.2f,%.2f])",
	    sensor, drc, corner, isp->wb[0], isp->wb[2]);
}

/* the sensor's colour tuning, when the image has one (fw/camera-<sensor>.isp, tools/camtuning.py) */
static void
load_tuning(struct isp *isp, uint32_t sensor)
{
	/* Never apply K90 OV50E/OV20B tuning files to pkr110 Sony IMX / OV02B10 sensors. */
	static const char *const names[] = { "ov02b10", "imx906", "imx471", "imx355" };
	char path[96];

	if (sensor >= sizeof(names) / sizeof(names[0]) || names[sensor] == NULL) {
		return;
	}
	snprintf(path, sizeof(path), "/annibale/etc/camera/camera-%s.isp", names[sensor]);
	if (isp_load_tuning(isp, path)) {
		uint32_t mid = isp->tuning->refs ? (isp->tuning->refs >= 4u ? 3u : isp->tuning->refs / 2u) : 0u;
		if (isp->tuning->refs > 0u && isp->tuning->ref[mid][0] > 0.05f && isp->tuning->ref[mid][1] > 0.05f) {
			isp->wb[0] = 1.0f / isp->tuning->ref[mid][0];
			isp->wb[1] = 1.0f;
			isp->wb[2] = 1.0f / isp->tuning->ref[mid][1];
		}
		isp->awb_frames = 0;
		isp_tune(isp, 250.0f, 5200.0f);
		isp_set_drc(isp, sensor == 1u ? 1.30f : 1.25f);
		say("the %s's factory tuning from %s: ccm_lights=%u lsc_lights=%u refs=%u wb=[%.2f,%.2f]", names[sensor], path,
		    isp->tuning->ccm.lights, isp->tuning->lsc.lights, isp->tuning->refs, isp->wb[0], isp->wb[2]);
	} else {
		apply_pkr110_default_tuning(isp, sensor);
	}
}

struct flash_meter {
	unsigned frames;
	uint32_t lines, gain;
};

static bool
flash_wait_for_exposure(struct flash_meter *meter, const struct isp *isp, const struct annibale_camera_frame *f)
{
	/* Two queued frames can predate the lamp. Wait for the first metered
	 * correction, even if AE has already requested another for the next frame. */
	const unsigned warmup = 2;
	if (++meter->frames <= warmup)
		return true;
	if (meter->frames == warmup + 1 && isp_ae_pending(isp, f)) {
		meter->lines = isp->asked_lines;
		meter->gain = isp->asked_gain;
	}
	return meter->lines != 0 && meter->frames <= warmup + ISP_AE_READBACK_FRAMES &&
	    (f->exposure_lines != meter->lines || f->gain != meter->gain);
}

static kern_return_t
worker_set_realtime(const mach_timebase_info_data_t *tb, uint32_t fps_milli)
{
	(void)tb;
	(void)fps_milli;
	/* Avoid starving SpringBoard/backboardd during CPU demosaic of 4096x3072 frames. */
	int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
	return rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
}

static void *
worker(void *context)
{
	CMBaseObjectRef o = context;
	struct stream *s = stream_of(o);
	struct annibale_camera_profile profile;
	struct annibale_camera_capture capture;
	struct isp isp;
	struct flash_meter flash = {0};
	struct isp_stats st;
	uint8_t *buffer = NULL;
	size_t bytes = 0;
	uint32_t tuned_for = ~0u;
	float lux = -1, cct = -1;
	struct af af = { 0 };
	struct focus_cmdid_echo cmd_echo = { 0 };
	int device = camera_native_open(s->camera->sensor, &profile);

	pthread_setname_np("annibale-camera");
	if (device < 0) {
		say("no %s (%s): no frames", ANNIBALE_CAMERA_DEVICE, strerror(errno));
		s->state = CAM_STREAM_FAULTED;
		return NULL;
	}
	size_t main_bytes = sizeof(struct annibale_camera_frame) + (size_t)profile.stride * profile.height;
	size_t pd_alloc = (profile.sensor == 1u &&
	    ((profile.mode == 24u && profile.width == 2560u && profile.height == 1920u) ||
	     (profile.width == 4096u && profile.height == 3072u))) ? PDAF_MAX_BYTES : 0u;
	bytes = main_bytes + pd_alloc;
	buffer = malloc(bytes);
	if (buffer == NULL) {
		close(device);
		s->state = CAM_STREAM_FAULTED;
		return NULL;
	}
	bool eeprom_loaded = false;
	#define ZSL_HIST_SLOTS 4u
	struct {
		uint8_t *buf;
		size_t   cap;
		uint64_t seq;
		uint32_t exp_lines;
		uint32_t gain;
		uint32_t focus;
		uint32_t width, height, stride;
	} zsl[ZSL_HIST_SLOTS];
	memset(zsl, 0, sizeof(zsl));
	unsigned zsl_pos = 0;
	unsigned consecutive_failures = 0;
	/* the pace over the last 300 frames: how long between frames at most, how long each took here */
	mach_timebase_info_data_t tb;
	uint64_t got = 0, pace_from = 0, longest = 0, work = 0, rendering = 0;
	uint32_t pace_frames = 0, skipped = 0, last_sequence = 0;
	/* the shutter's window: a photograph asked for arms the frames' spacing one line a frame */
	unsigned pace_armed = 0, wanted = 0;
	struct preview_timing *timings = NULL;
	uint64_t timing_count = 0;
	if (access(PREVIEW_TRACE_TRIGGER, F_OK) == 0) {
		timings = calloc(PREVIEW_TRACE_FRAMES, sizeof(*timings));
		if (timings) say("preview_worker qos=%u", (unsigned)qos_class_self());
	}
	unsigned ae_trace_left = 0;
	int ae_trace_torch = -1;

	mach_timebase_info(&tb);
	kern_return_t rt_kr = worker_set_realtime(&tb, profile.fps_milli);
	if (rt_kr != KERN_SUCCESS) {
		say("worker: realtime policy failed (%d)", (int)rt_kr);
	}
	isp_init(&isp);
	/*
	 * The rigging's orientation switches, once a stream start (camera_device_orient.inc): the front
	 * camera's frames turned half round in the pixel domain as they used to be, against the
	 * sensor-native delivery that leaves righting them to the pipeline.
	 */
	isp.turned = s->camera->sensor == 2 && rigging_switch_on("ANNIBALE_FRONT_TURNED", "/private/var/tmp/annibale_front_turned");
	if (isp.turned) {
		say("stream: the front camera's frames turned half round here (the rigging's): the pipeline's correction comes on top");
	}
	s->exif_mode = orient_exif_mode();
	if (s->exif_mode > 0) {
		say("stream: the photographs' ExifOrientation fixed at %d (the rigging's)", s->exif_mode);
	} else if (s->exif_mode < 0) {
		say("stream: the photographs' ExifOrientation from the device orientation (the rigging's)");
	}
	/* M2's measurement: the trigger path there at all arms the stream's trace, as the rigging's
	 * switches do. A capture worker runs as mobile and cannot remove a root-made entry under the
	 * sticky /private/var/tmp, so the rig creates and removes it around a round instead. */
	if (access(M2_AE_TRACE_TRIGGER, F_OK) == 0) {
		ae_trace_left = M2_AE_TRACE_FRAMES;
		ae_trace_torch = open("/dev/annibale-torch", O_RDONLY);
	}
	while (s->state == CAM_STREAM_ACTIVE) {
		uint64_t asked = mach_absolute_time();

		if (camera_native_frame(device, &profile, buffer, bytes, &capture) < 0) {
			if (capture.state == ANNIBALE_CAM_CAPTURE_FAILED && ++consecutive_failures <= 3) {
				say("transient capture error (%u/3): state %u flags %#x error %u (%s)",
				    consecutive_failures, capture.state, capture.flags, capture.error, strerror(errno));
				continue;
			}
			say("capture failed: state %u flags %#x error %u (%s)", capture.state, capture.flags,
			    capture.error, strerror(errno));
			break;
		}
		consecutive_failures = 0;

		const struct annibale_camera_frame *f = (const void *)buffer;
		uint64_t now = mach_absolute_time();
		struct preview_timing *timing = NULL;
		if (timings != NULL) {
			timing = &timings[timing_count++ % PREVIEW_TRACE_FRAMES];
			*timing = (struct preview_timing) {
				.sequence = f->sequence, .sensor = f->time, .received = now, .frame_lines = f->frame_lines,
			};
		}

		worker_stamp(timing, WORKER_RECEIVED, now);
		if (got != 0 && now - got > longest) {
			longest = now - got;
		}
		if (got != 0 && (now - got) * tb.numer / tb.denom > 200000000ull) {
			/* (which side the time went to: the kernel's wait for the frame, or this loop's work) */
			say("frame %llu came %.0f ms after the one before: %.0f ms of it waiting for it", f->sequence,
			    (now - got) * (double)tb.numer / tb.denom / 1e6, (now - asked) * (double)tb.numer / tb.denom / 1e6);
		}
		if (pace_armed != 0 && got != 0) {
			/* (the spacing exactly and only around a shutter: the 300 frames' longest cannot say where it was) */
			pace_armed--;
			say("frame %llu came %.1f ms after the one before: %.1f ms of it waiting for it, %.1f ms here",
			    f->sequence, (now - got) * (double)tb.numer / tb.denom / 1e6,
			    (now - asked) * (double)tb.numer / tb.denom / 1e6, (asked - got) * (double)tb.numer / tb.denom / 1e6);
		}
		if (last_sequence != 0 && f->sequence > last_sequence + 1) {
			skipped += f->sequence - last_sequence - 1;
		}
		last_sequence = (uint32_t)f->sequence;
		got = now;
		if (pace_from == 0) {
			pace_from = now;
		}
		const uint8_t *raw = buffer + f->header_bytes;
		const uint8_t *pd_raw = ((f->pd_flags & ANNIBALE_CAM_PD_VALID) != 0 &&
		    f->pd_height >= 16u && f->pd_bytes >= f->pd_stride * f->pd_height &&
		    f->pd_bytes <= pd_alloc) ?
		    (buffer + main_bytes) : NULL;
		if (!eeprom_loaded && profile.sensor == 1u &&
		    ((profile.width == 2560u && profile.height == 1920u) ||
		     (profile.width == 4096u && profile.height == 3072u))) {
			eeprom_loaded = true;
			pdaf_load_eeprom(device, &af.pdaf, profile.width == 4096u);
		}
		struct annibale_camera_command c;

		uint64_t mark[5];

		if (f->sensor != tuned_for) {
			tuned_for = f->sensor;
			load_tuning(&isp, f->sensor);
		}
		isp.zoom = s->zoom;
		pthread_mutex_lock(&s->lock);
		isp.bias = s->exposure_bias / 256.0f;
		double eff_max_fps = (s->max_allowed_fps > 0.0) ? s->max_allowed_fps : s->max_fps;
		af.video_recording = s->video_recording;
		pthread_mutex_unlock(&s->lock);
		if (f->sensor == 1u && f->width == 4096u) {
			if (eff_max_fps >= 48.0) {
				isp.min_frame_lines = 3764u;
				isp.max_frame_lines = 3764u;
			} else {
				isp.min_frame_lines = 7528u;
				isp.max_frame_lines = 9410u;
			}
		} else {
			isp.min_frame_lines = 0u;
			isp.max_frame_lines = 0u;
		}
		bool hfr_60 = (f->frame_lines > 0 && f->frame_lines <= 4500u) || (eff_max_fps >= 48.0);
		if (f->sensor == 1u && f->width == 4096u && eff_max_fps >= 48.0 && f->frame_lines > 4500u && s->frames < 2u) {
			struct annibale_camera_command fc = { .command = ANNIBALE_CAMERA_EXPOSURE, .a = 3740u, .b = f->gain, .c = 3764u };
			(void)write(device, &fc, sizeof(fc));
		}
		bool run_3a = (!hfr_60) || (s->frames == 0) || ((s->frames & 3u) == 0u);
		worker_stamp(timing, METER_BEGIN, 0);
		if (run_3a) {
			isp_measure(&isp, f, raw, &st);
			isp_awb(&isp, &st);
		}
		mark[0] = mach_absolute_time();
		worker_stamp(timing, METER_DONE, mark[0]);
		if (run_3a) {
			float measured_lux = lux_index(&isp, f);
			if (isfinite(measured_lux)) {
				lux = lux < 0 ? measured_lux : lux * 0.9f + measured_lux * 0.1f;
			}
			cct = cct < 0 ? colour_temperature(&isp) : cct * 0.97f + colour_temperature(&isp) * 0.03f;
			if (lux >= 0) {
				isp_tune(&isp, lux, cct);
			}
		}
		mark[1] = mach_absolute_time();
		worker_stamp(timing, TUNE_DONE, mark[1]);
		if (run_3a && isp_ae(&isp, f, &st, &c)) {
			(void)write(device, &c, sizeof(c));
		}
		mark[2] = mach_absolute_time();
		worker_stamp(timing, EXPOSURE_DONE, mark[2]);
		if (ae_trace_left > 0) {
			uint32_t torch = 0;
			int torch_level = -1;

			if (ae_trace_torch >= 0 && read(ae_trace_torch, &torch, sizeof(torch)) == (ssize_t)sizeof(torch)) {
				torch_level = (int)torch;
			}
			say("m2ae: seq=%llu up=%.3f lines=%u gain=%u fll=%u key=%.2f meanG=%.2f bright=%.2f "
			    "ae_wait=%u asked_lines=%u asked_gain=%u asked_fll=%u torch=%d",
			    f->sequence, (double)f->time * tb.numer / tb.denom / 1e9, f->exposure_lines, f->gain,
			    f->frame_lines, st.key, st.mean[1], st.bright, isp.ae_wait, isp.asked_lines, isp.asked_gain,
			    isp.asked_frame_lines, torch_level);
			if (--ae_trace_left == 0 && ae_trace_torch >= 0) {
				close(ae_trace_torch);
				ae_trace_torch = -1;
			}
		}
		worker_stamp(timing, AE_TRACE_DONE, 0);
		bool af_now, af_locked;
		float af_win[4];
		pthread_mutex_lock(&s->lock);
		if (af.state != AF_SEARCH && af.state != AF_SETTLE) {
			af.search = s->af_search;
		}
		s->last_lux = lux;
		s->last_cct = cct;
		af_now = s->af_now;
		s->af_now = false;
		af_locked = s->af_locked;
		memcpy(af_win, s->af_window, sizeof(af_win));
		pthread_mutex_unlock(&s->lock);
		if (af_now) {
			/* (whatever it was doing: at once, from the next frame) */
			af.state = AF_STEADY;
			af.now = true;
		}
		worker_stamp(timing, FOCUS_BEGIN, 0);
		if (!hfr_60 || af.state != AF_WATCH || !af.settled || af_now || ((s->frames & 3u) == 0u)) {
			af_frame(device, &af, f, raw, pd_raw, af_win, af_locked, isp_ae_pending(&isp, f), hfr_60 ? 2u : 1u);
		}
		mark[3] = mach_absolute_time();
		worker_stamp(timing, FOCUS_DONE, mark[3]);
		s->frames++;

		int64_t focus_cmdid;
		pthread_mutex_lock(&s->lock);
		focus_cmdid = s->focus_cmdid;
		s->focus_cmdid = 0;             /* (taken: the echo keeps it until its search is done) */
		pthread_mutex_unlock(&s->lock);
		bool af_searching = af.state == AF_HILL || af.state == AF_SEARCH || af.state == AF_FINE || af.state == AF_SETTLE;
		int af_status = f->focus == ANNIBALE_CAMERA_NO_FOCUS ? -1 : (af_searching ? 2 : 4);
		/* parked and the scene still what it was focused on: the frame is a stable focus result */
		bool af_stable = af.state == AF_WATCH && af.unlike == 0;
		focus_cmdid = focus_cmdid_echo_frame(&cmd_echo, focus_cmdid, af_searching);
		CFDictionaryRef metadata = frame_metadata(&isp, f, s->port, af_status, af_locked, af_stable, af.at, focus_cmdid);

		/*
		 * Only once the graph has started the stream. Its PixelBufferHandler blocks hand the buffer
		 * to multiStreamCameraSourceNode_sendBufferToBufferServicingThread, which reaches into the
		 * source node's innards: called before the graph is started (or after it has been torn down)
		 * it walks a pointer that is not there yet and mediaserverd dies of SIGSEGV. The frames
		 * before that are read and thrown away, which is also what settles the exposure.
		 */
		if (metadata != NULL) {
			pthread_mutex_lock(&s->metadata_lock);
			if (s->metadata != NULL) {
				CFRelease(s->metadata);
			}
			s->metadata = CFRetain(metadata);
			pthread_mutex_unlock(&s->metadata_lock);
		}
		worker_stamp(timing, METADATA_DONE, 0);
		pthread_mutex_lock(&s->lock);
		worker_stamp(timing, LOCK_ACQUIRED, 0);
		/* a rise is a shutter just asked for, read on the way in: a lone photograph is asked for and given within one pass */
		if (s->stills_wanted > wanted) {
			pace_armed = 15;        /* (~500 ms at 30 frames a second: both photographs' renders are inside) */
		}
		wanted = s->stills_wanted;
		bool hold_still = false;
		if (s->stills_wanted > 0 && !s->still_redeye_wanted && s->still_flash_wanted && s->torch >= 0) {
			if (!s->flash_lit) {
				uint32_t full = 1000;

				if (write(s->torch, &full, sizeof(full)) == (ssize_t)sizeof(full)) {
					s->flash_lit = true;
					flash = (struct flash_meter){0};
					hold_still = true;
					say("still flash lit (1000/1000) for photograph warmup");
				} else {
					s->still_flash_wanted = false;
					say("still flash write failed; delivering photograph without flash");
				}
			} else {
				hold_still = flash_wait_for_exposure(&flash, &isp, f);
			}
		}
		bool gave_still = false;
		struct still_job *pending_stills[OUTPUTS];
		unsigned pending_still_count = 0;
		uint64_t render_from = mach_absolute_time();

		struct nv12_ref primary_ref = { 0 };
		int vid_idx[OUTPUTS];
		int vid_n = 0;
		for (int i = 0; s->state == CAM_STREAM_ACTIVE && i < OUTPUTS; i++) {
			struct output *out = &s->out[i];
			if (strcmp(out->name, "Depth") == 0) continue;
			bool still = strncmp(out->name, "StillImage", 10) == 0;
			if (out->handler == NULL || out->config == NULL || !(out->enabled || i == 0)) continue;
			if (still) {
				if (s->stills_wanted == 0 || hold_still) continue;
				struct still_job *j = still_prepare(s, out, &isp, (uint32_t)main_bytes, metadata);
				if (j != NULL) {
					pending_stills[pending_still_count++] = j;
					gave_still = true;
				}
			} else {
				vid_idx[vid_n++] = i;
			}
		}
		/* Render largest video output first so SecondaryScaler reuses it via fast NEON downscale! */
		for (int a = 0; a < vid_n; a++) {
			for (int b = a + 1; b < vid_n; b++) {
				struct output *oa = &s->out[vid_idx[a]], *ob = &s->out[vid_idx[b]];
				double wa = oa->config ? dict_number(oa->config, "Width", 0) : 0;
				double ha = oa->config ? dict_number(oa->config, "Height", 0) : 0;
				double wb = ob->config ? dict_number(ob->config, "Width", 0) : 0;
				double hb = ob->config ? dict_number(ob->config, "Height", 0) : 0;
				if (wb * hb > wa * ha) { int tmp = vid_idx[a]; vid_idx[a] = vid_idx[b]; vid_idx[b] = tmp; }
			}
		}
		for (int v = 0; s->state == CAM_STREAM_ACTIVE && v < vid_n; v++) {
			struct output *out = &s->out[vid_idx[v]];
			deliver_ex(s, out, &isp, f, raw, metadata,
			    timing != NULL && strcmp(out->name, "PrimaryScaler") == 0 ? timing : NULL,
			    primary_ref.pb != NULL ? &primary_ref : NULL,
			    primary_ref.pb == NULL ? &primary_ref : NULL);
		}
		if (primary_ref.pb != NULL) {
			CVPixelBufferRelease(primary_ref.pb);
		}
		mark[4] = mach_absolute_time();
		rendering += mark[4] - render_from;
		if (gave_still && s->stills_wanted > 0) {
			s->stills_wanted--;
			s->still_redeye_wanted = false;
			if (s->stills_wanted == 0) {
				if (s->flash_lit && s->torch >= 0) {
					uint32_t dark = 0;

					(void)write(s->torch, &dark, sizeof(dark));
					say("still flash extinguished (0/1000) after photograph");
				}
				s->flash_lit = false;
				s->still_flash_wanted = false;
			}
		}
		pthread_mutex_unlock(&s->lock);
		size_t zsl_raw_bytes = (size_t)f->stride * (size_t)f->height;
		if (pending_still_count > 0 && profile.width >= 1600u && zsl_raw_bytes > 0) {
			for (unsigned k = 0; k < pending_still_count; k++) {
				struct still_job *sj = pending_stills[k];
				uint8_t *mb = malloc(zsl_raw_bytes * ZSL_HIST_SLOTS);
				unsigned mc = 0;
				if (mb != NULL) {
					for (unsigned zi = 0; zi < ZSL_HIST_SLOTS; zi++) {
						if (zsl[zi].buf == NULL || zsl[zi].cap < zsl_raw_bytes) continue;
						if (zsl[zi].width != f->width || zsl[zi].height != f->height || zsl[zi].stride != f->stride) continue;
						if (zsl[zi].seq == f->sequence || f->sequence < zsl[zi].seq || f->sequence - zsl[zi].seq > 8u) continue;
						if (f->gain > 0 && zsl[zi].gain > 0) {
							double gr = (double)zsl[zi].gain / (double)f->gain;
							if (gr < 0.75 || gr > 1.25) continue;
						}
						if (f->focus != ANNIBALE_CAMERA_NO_FOCUS && zsl[zi].focus != ANNIBALE_CAMERA_NO_FOCUS) {
							int df = abs((int)zsl[zi].focus - (int)f->focus);
							if (df > 30) continue;
						}
						memcpy(mb + (size_t)mc * zsl_raw_bytes, zsl[zi].buf, zsl_raw_bytes);
						mc++;
					}
					if (mc > 0) {
						sj->mfnr_buf = mb;
						sj->mfnr_count = mc;
						sj->mfnr_stride_bytes = zsl_raw_bytes;
					} else {
						free(mb);
					}
				}
				still_dispatch(s, sj, buffer);
			}
		} else {
			for (unsigned k = 0; k < pending_still_count; k++) {
				still_dispatch(s, pending_stills[k], buffer);
			}
		}
		/* Record current RAW10 frame into 4-slot ZSL history ring (skip 60fps video mode). */
		if (profile.width >= 1600u && !(f->frame_lines > 0 && f->frame_lines <= 4500u) && zsl_raw_bytes > 0 &&
		    f->header_bytes + zsl_raw_bytes <= bytes) {
			if (zsl[zsl_pos].cap < zsl_raw_bytes) {
				uint8_t *nb = realloc(zsl[zsl_pos].buf, zsl_raw_bytes);
				if (nb != NULL) {
					zsl[zsl_pos].buf = nb;
					zsl[zsl_pos].cap = zsl_raw_bytes;
				}
			}
			if (zsl[zsl_pos].buf != NULL && zsl[zsl_pos].cap >= zsl_raw_bytes) {
				memcpy(zsl[zsl_pos].buf, buffer + f->header_bytes, zsl_raw_bytes);
				zsl[zsl_pos].seq = f->sequence;
				zsl[zsl_pos].exp_lines = f->exposure_lines;
				zsl[zsl_pos].gain = f->gain;
				zsl[zsl_pos].focus = f->focus;
				zsl[zsl_pos].width = f->width;
				zsl[zsl_pos].height = f->height;
				zsl[zsl_pos].stride = f->stride;
				zsl_pos = (zsl_pos + 1u) % ZSL_HIST_SLOTS;
			}
		}
		if (metadata != NULL) {
			CFRelease(metadata);
		}
		work += mach_absolute_time() - got;
		if ((mach_absolute_time() - got) * tb.numer / tb.denom > 150000000ull) {
			double ms = (double)tb.numer / tb.denom / 1e6;

			say("frame %llu took %.0f ms here: measuring %.0f, tuning %.0f, AE %.0f, focus %.0f, giving pictures %.0f",
			    f->sequence, (mach_absolute_time() - got) * ms, (mark[0] - got) * ms, (mark[1] - mark[0]) * ms,
			    (mark[2] - mark[1]) * ms, (mark[3] - mark[2]) * ms, (mark[4] - render_from) * ms);
		}
		if (++pace_frames == 300) {
			double ms = (double)tb.numer / tb.denom / 1e6;

			say("pace: %u frames in %.1f s, %u of the sensor's skipped; at most %.0f ms between two; %.1f ms each here (%.1f giving pictures) fll=%u max_fps=%.0f",
			    pace_frames, (got - pace_from) * ms / 1000, skipped, longest * ms, work * ms / pace_frames,
			    rendering * ms / pace_frames, f->frame_lines, eff_max_fps);
			pace_frames = skipped = 0;
			pace_from = got;
			longest = work = rendering = 0;
		}
		if (s->frames == 90 && f->sensor == 1u) {
			isp_gpu_prewarm_async();
		}
		if (s->frames == 1 || s->frames % 300 == 0) {
			say("frame %llu: %ux%u RAW10, input mean R %.0f G %.0f B %.0f above black; white balance R %.2f B %.2f",
			    f->sequence, f->width, f->height, st.mean[0], st.mean[1], st.mean[2], isp.wb[0], isp.wb[2]);
		}
	}
	/*
	 * The stills' queue drains before the worker returns: a job's out, handler and stream are this
	 * stream's to keep or release, and the caller's join is what lets stop/finalize go on. A job
	 * not yet begun sees the stream's state and lets its frame go at once; one running finishes.
	 */
	if (s->still_queue != NULL) {
		dispatch_sync(s->still_queue, ^{});
	}
	if (s->still_deliver_queue != NULL) {
		dispatch_sync(s->still_deliver_queue, ^{});
	}
	free(buffer);
	isp_destroy(&isp);
	if (ae_trace_torch >= 0) {
		close(ae_trace_torch);
	}
	close(device);
	pthread_mutex_lock(&s->lock);
	if (s->flash_lit && s->torch >= 0) {
		uint32_t dark = 0;

		(void)write(s->torch, &dark, sizeof(dark));
	}
	s->flash_lit = false;
	s->still_flash_wanted = false;
	s->still_redeye_wanted = false;
	pthread_mutex_unlock(&s->lock);
	if (s->state == CAM_STREAM_ACTIVE) {
		s->state = CAM_STREAM_FAULTED;
	}
	if (timings != NULL) {
		double us = (double)tb.numer / tb.denom / 1000;
		uint64_t first = timing_count > PREVIEW_TRACE_FRAMES ? timing_count - PREVIEW_TRACE_FRAMES : 0;
		for (uint64_t i = first; i < timing_count; i++) {
			const struct preview_timing *t = &timings[i % PREVIEW_TRACE_FRAMES];
			say("preview_us seq=%llu fll=%u sensor=%.0f received=%.0f begin=%.0f end=%.0f prepare=%.0f render_begin=%.0f render_end=%.0f",
			    t->sequence, t->frame_lines, t->sensor * us, t->received * us,
			    t->handler_begin * us, t->handler_end * us, t->prepare * us,
			    t->render_begin * us, t->render_end * us);
			if (t->prepare == 0) continue;
			static const char *const labels[] = {
				"setup", "meter", "tune", "exposure", "ae_trace", "af_config",
				"focus", "metadata", "stream_lock", "select_output",
			};
			_Static_assert(sizeof(labels) / sizeof(labels[0]) == WORKER_STEPS - 1, "worker stage count");
			char stages[300];
			size_t used = 0;
			for (unsigned j = 1; j < WORKER_STEPS; j++) {
				struct worker_stamp a = t->worker[j - 1], b = t->worker[j];
				long long cpu = a.cpu && b.cpu >= a.cpu ? (long long)((b.cpu - a.cpu) / 1000) : -1;
				int n = snprintf(stages + used, sizeof(stages) - used, " %s=%.0f/%lld",
				    labels[j - 1], (b.wall - a.wall) * us, cpu);
				if (n < 0 || (size_t)n >= sizeof(stages) - used) break;
				used += (size_t)n;
			}
			stages[used] = 0;
			say("worker_us seq=%llu sensor=%.0f%s", t->sequence, t->sensor * us, stages);
		}
		free(timings);
	}
	for (unsigned zi = 0; zi < ZSL_HIST_SLOTS; zi++) {
		free(zsl[zi].buf);
	}
	say("the frames stopped (%llu)", s->frames);
	return NULL;
}
