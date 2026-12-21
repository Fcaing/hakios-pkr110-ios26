/*
 * The clock of the processor cores on the REDMI K90 (annibale, SM8750). The CPUCP firmware sets the
 * cores' clocks and voltages; the operating system asks it for a performance level through SCMI's
 * performance protocol (0x13), one message at a time in a channel of shared memory, with a mailbox
 * doorbell after each. Domain 0 is the six cores of cluster 0, domain 1 the two of cluster 1 (stock
 * device tree: CPU0-5 clocks = <&scmi_perf 0>, CPU6-7 <&scmi_perf 1>); on the phone both name their
 * levels by index (attribute bit 25), and the boot loader leaves domain 1 at its slowest, 1017.6 MHz.
 *
 * Boot-arg cpufreq=2 only reports: the protocol, every domain with its levels and the level it is
 * at, how fast a chain of adds runs, and every 30 s the temperatures. cpufreq=1 runs a governor for
 * each domain with a core of ours, every TICK_MS:
 *   - the busiest of its cores decides: the slowest level that would have left it 80% busy, at once
 *     when that is faster, and only after DOWN_MS of wanting less when it is slower;
 *   - a touch keeps it at BOOST_MHZ or faster for BOOST_MS;
 *   - never faster than cpufreq_mhz=N (default CEILING_MHZ) or the sustained frequency the firmware
 *     gives (its sustained level index names another level: 4320 MHz for 4089.6);
 *   - a thermal limit caps the level, moved a step at a time the way Linux's step_wise thermal
 *     governor moves a cooling device: one level down each tick that any sensor of the cluster reads
 *     HOT_TENTHS or more, one level up every RISE_TICKS ticks under RELEASE_TENTHS, held in between;
 *     at CUT_TENTHS, or without a valid reading, the limit is the slowest level at once. A sensor whose valid bit is clear
 *     stands by its last reading for TSENS_STALE_MS before it leaves the maximum, because that bit
 *     follows the sensor's own measurement cycle and not its health. These are far under the stock
 *     trips (95 C for cpu-1-*): the phone is not to get near those.
 * cpufreq=3 keeps the domain at the ceiling instead (still under the same temperature rule), to
 * compare with.
 *
 * Channel layout: Linux drivers/firmware/arm_scmi/shmem.c; doorbell: drivers/mailbox/qcom-cpucp-mbox.c
 * (TX_MBOX_CMD(chan) + 4; any value); addresses: the stock device tree (mmio-sram@0x17b4e000,
 * qcom,cpucp@0x17830000, channel 0 for "tx"). Temperature sensors: drivers/thermal/qcom/tsens-v2.c.
 */
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <machine/machine_routines.h>
#include <os/atomic_private.h>
#include <pexpert/pexpert.h>
#include <sys/annibale_input.h>
#include <sys/annibale_rpmh.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/work_interval.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void loader_log_putc(char c);
extern void loader_log_line(const char *line);
extern void annibale_tl(const char *format, ...) __printflike(1, 2);
extern bool disable_serial_output;
extern bool disable_kprintf_output;
extern bool ml_cpu_idle_time(int cpu_id, uint64_t *idle);

#define SCMI_SHMEM_PHYS         0x17b4e000UL
#define SCMI_SHMEM_SIZE         0x200U
#define SCMI_DOORBELL_PHYS      0x17830000UL
#define SCMI_DOORBELL_SIZE      0x300UL
#define SCMI_DOORBELL           (0x100 + 4)     /* channel 0 */
#define SHMEM_STATUS            0x04            /* bit 0: free (the platform is done with it), bit 1: error */
#define SHMEM_FLAGS             0x10            /* bit 0: an interrupt when done; we poll */
#define SHMEM_LENGTH            0x14            /* bytes of header and payload */
#define SHMEM_HEADER            0x18
#define SHMEM_PAYLOAD           0x1c
#define SHMEM_WORDS             ((SCMI_SHMEM_SIZE - SHMEM_PAYLOAD) / 4)
#define SCMI_PERF               0x13
#define PERF_VERSION            0x0
#define PERF_ATTRIBUTES         0x1
#define PERF_DOMAIN_ATTRIBUTES  0x3
#define PERF_DESCRIBE_LEVELS    0x4
#define PERF_LEVEL_SET          0x7
#define PERF_LEVEL_GET          0x8
#define PERF_LEVEL_SET_ALLOWED  (1u << 30)
#define PERF_LEVEL_INDEXING     (1u << 25)      /* (4.0) levels are asked for and told by index */
#define SCMI_BUSY               (-100)          /* the channel never came free */
#define SCMI_TIMEOUT            (-101)          /* no answer */
#define SCMI_CHANNEL_ERROR      (-102)
#define SCMI_WRONG_ANSWER       (-103)          /* the answer is to another message */
#define PERF_DOMAINS            2
#define MAX_LEVELS              32
#define MAX_CORES               8

#define TICK_MS                 20
#define DOWN_MS                 300
#define BOOST_MS                800
#define BOOST_MHZ_D0            2227            /* ~2227 MHz Gold touch boost for Stage 3.6 cold launch */
#define BOOST_MHZ_D1            2745            /* ~2745 MHz Prime touch boost for Stage 3.6 cold launch */
#define CEILING_MHZ_D0          3320            /* ~3321 MHz Gold ceiling (full SM8750 OPP bin) */
#define CEILING_MHZ_D1          3514            /* ~3513 MHz Prime ceiling (avoids 4.09 GHz 103C spikes) */
#define BUSY_TARGET             800             /* thousandths */
#define REPORT_MS               30000

#define TSENS_STATUS(sensor)    (0xa0 + 4 * (sensor))   /* last reading: [11:0] signed tenths of a degree */
#define TSENS_VALID             (1u << 21)
#define TSENS_STALE_MS          200     /* a reading older than this no longer stands in for a missing one */
#define TSENS_SENSORS           15      /* sensors are numbered from 1 and the widest group ends at 14 */
#define HOT_TENTHS              950
#define RELEASE_TENTHS          870
#define CUT_TENTHS              1020
#define HOT_FLOOR_MHZ           1500
#define RISE_TICKS              5       /* 100 ms per step back up */
#define STEP_TENTHS             50      /* a tick-to-tick move of the group maximum this large is counted */
#define SWING_TENTHS            100     /* a sensor whose own spread over a window reaches this is counted */
#define NO_READING              (-10000)
static const struct {
	const char *name;
	vm_offset_t phys;
	uint32_t first, last;   /* sensors (stock thermal-zones: cpu-0-*, cpuss-0-*; cpu-1-*, cpuss-1-*; gpuss-*) */
} tsens_groups[] = {
	{ "cluster 0", 0x0c228000, 1, 14 },
	{ "cluster 1", 0x0c229000, 1, 6 },
	{ "GPU", 0x0c22a000, 1, 8 },
};
#define TSENS_GROUPS            (sizeof(tsens_groups) / sizeof(tsens_groups[0]))
#define TSENS_GPU               2

static volatile uint32_t *scmi_shmem, *scmi_doorbell;
static uint32_t scmi_token, mode;
static uint32_t ddr_active_ib = 0x2000u, ddr_mid_ib = 0x1000u, ddr_idle_ib = 0x600u, ddr_dark_ib = 0x400u, ddr_cur_ib = 0u, ddr_idle_ticks = 0u;
static uint32_t dark_idle_ticks = 0u;
static vm_offset_t tsens_base[TSENS_GROUPS];
static uint64_t touch_at;                       /* mach_absolute_time() of the last touch; 0: none yet */
static uint64_t wi_boost_until, wi_overrun_until, wi_last_wake;
static uint32_t ui_quantum_expiries;
static uint64_t wi_min_boost_abs, wi_max_boost_abs, wi_overrun_abs, wi_wake_gap_abs, wi_run_gap_abs;
/*
 * The last two frames of each interactive kind of work interval (render server, client, HID
 * delivery, compositor). Only frames that follow one another within wi_run_gap_abs raise the
 * clock: with nothing moving, the home screen is still drawn 10 times a second (kernel-12377-
 * scanlink-i1), and a boost from each of those frames kept both clusters at 2.4 GHz.
 */
static uint64_t wi_frame_at[4][2];
static bool governing;

/* Phase 0 hard thermal safety guard (boot-arg / sysctl tunable, integer tenths of degC) */
SYSCTL_DECL(_kern_annibale);

static bool cpufreq_panel_off;

static int hard_j_trip_tenths = 1060;
static int hard_j_rel_tenths  = 930;
static int hard_b_trip_tenths = 480;
static int hard_b_rel_tenths  = 450;
static int hard_cap_d0_mhz    = 2227;
static int hard_cap_d1_mhz    = 2246;
static int hard_clamped       = 0;
static int hard_trips         = 0;
static int batt_therm_en      = 1;
static int batt_therm_lvl     = 0;

SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_j_tenths, CTLFLAG_RW | CTLFLAG_LOCKED,
    &hard_j_trip_tenths, 0, "hard thermal clamp junction trip threshold (0.1 C)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_j_rel_tenths, CTLFLAG_RW | CTLFLAG_LOCKED,
    &hard_j_rel_tenths, 0, "hard thermal clamp junction release threshold (0.1 C)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_b_tenths, CTLFLAG_RW | CTLFLAG_LOCKED,
    &hard_b_trip_tenths, 0, "hard thermal clamp battery trip threshold (0.1 C)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_b_rel_tenths, CTLFLAG_RW | CTLFLAG_LOCKED,
    &hard_b_rel_tenths, 0, "hard thermal clamp battery release threshold (0.1 C)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_cap_d0_mhz, CTLFLAG_RW | CTLFLAG_LOCKED,
    &hard_cap_d0_mhz, 0, "hard thermal clamp ceiling for domain 0 (MHz)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_cap_d1_mhz, CTLFLAG_RW | CTLFLAG_LOCKED,
    &hard_cap_d1_mhz, 0, "hard thermal clamp ceiling for domain 1 (MHz)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_clamped, CTLFLAG_RD | CTLFLAG_LOCKED,
    &hard_clamped, 0, "1 while Phase 0 hard thermal clamp is active");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_hard_trips, CTLFLAG_RD | CTLFLAG_LOCKED,
    &hard_trips, 0, "count of hard thermal clamp activations");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_batt_therm_en, CTLFLAG_RW | CTLFLAG_LOCKED,
    &batt_therm_en, 0, "battery/chassis closed-loop thermal tiering enable");
SYSCTL_INT(_kern_annibale, OID_AUTO, cpufreq_batt_therm_lvl, CTLFLAG_RD | CTLFLAG_LOCKED,
    &batt_therm_lvl, 0, "active battery/chassis thermal tier (0..3)");

extern void annibale_cpu_sched_set_panel_dark(bool dark);
extern int annibale_prime_bias_get(void);
extern void annibale_prime_bias_set(int mode);
extern uint64_t annibale_prime_upmig_get(void);

static int
annibale_prime_bias_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	int val = annibale_prime_bias_get();
	int err = sysctl_io_number(req, val, sizeof(val), &val, NULL);
	if (err == 0 && req->newptr != NULL) {
		annibale_prime_bias_set(val);
	}
	return err;
}

static int
annibale_prime_upmig_sysctl(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2,
    struct sysctl_req *req)
{
	uint64_t val = annibale_prime_upmig_get();
	return sysctl_io_number(req, val, sizeof(val), &val, NULL);
}

SYSCTL_PROC(_kern_annibale, OID_AUTO, prime_bias, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, annibale_prime_bias_sysctl, "I", "Prime cluster bias mode (0=off, 1=balanced, 2=gaming)");
SYSCTL_PROC(_kern_annibale, OID_AUTO, prime_upmig, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, annibale_prime_upmig_sysctl, "Q", "Count of Perf->Prime AST_QUANTUM up-migrations");

extern void annibale_backlight_set_thermal_cap(uint32_t pct);

uint32_t
annibale_cpufreq_batt_therm_level(void);

uint32_t
annibale_cpufreq_batt_therm_level(void)
{
	return (uint32_t)os_atomic_load(&batt_therm_lvl, relaxed);
}

static int
batt_therm_update(int batt_t, bool batt_valid)
{
	if (!os_atomic_load(&batt_therm_en, relaxed) || !batt_valid) {
		os_atomic_store(&batt_therm_lvl, 0, relaxed);
		return 0;
	}
	int prev = os_atomic_load(&batt_therm_lvl, relaxed);
	int lvl = prev;

	if (lvl < 3 && batt_t >= 500) {
		lvl = 3;
	} else if (lvl < 2 && batt_t >= 475) {
		lvl = 2;
	} else if (lvl < 1 && batt_t >= 450) {
		lvl = 1;
	} else if (lvl == 3 && batt_t <= 480) {
		lvl = 2;
	} else if (lvl == 2 && batt_t <= 455) {
		lvl = 1;
	} else if (lvl == 1 && batt_t <= 430) {
		lvl = 0;
	}
	if (lvl != prev) {
		int ba = batt_t < 0 ? -batt_t : batt_t;

		os_atomic_store(&batt_therm_lvl, lvl, relaxed);
		printf("cpufreq: batt thermal level %d -> %d (batt=%s%d.%d C)\n",
		    prev, lvl, batt_t < 0 ? "-" : "", ba / 10, ba % 10);
	}
	return lvl;
}

/* domain N is cluster N, whose sensors are tsens_groups[N]; levels slowest first */
static struct {
	bool ours, known, refused, hot;
	uint32_t count, key[MAX_LEVELS], khz[MAX_LEVELS];       /* key: what LEVEL_SET takes (index or value) */
	uint32_t boot, ceiling, boost, hot_floor, now, limit;   /* indices into key[] and khz[]; limit: the thermal one */
	uint32_t cool_ticks;                                    /* ticks under RELEASE_TENTHS since the limit last moved */
	uint64_t low_since;                                     /* since when a slower level would do; 0: not */
	uint64_t at[MAX_LEVELS], asking;                        /* time at each level and in LEVEL_SET, since the last report */
	uint32_t changes, hot_entries;                          /* (hot_entries: times it reached HOT_TENTHS) */
	uint32_t hot_by_temp, hot_by_no_reading;                /* ... of those, a reading at or over it, and no reading at all */
	int32_t hottest, coolest;
	/*
	 * What the sensor group looked like, tick by tick, since the last report: how many ticks there
	 * were, how many of them read at or over HOT_TENTHS, where the level spent that time, and how
	 * often the set of sensors with a valid reading of their own changed. A set that changes every
	 * tick is a valid bit dropping out, not a cluster that cooled ten degrees and heated back.
	 */
	uint32_t ticks, hot_ticks, mask_changes, valid_mask;
	uint64_t hot_at[MAX_LEVELS];
	/*
	 * Per sensor, over the window: the spread of what it contributed, and which of them produced
	 * the maximum on a tick that read at or over HOT_TENTHS. A maximum that swings by more than
	 * ten degrees is one sensor moving that far, or the maximum moving between sensors.
	 */
	int32_t smin[TSENS_SENSORS], smax[TSENS_SENSORS];
	uint32_t hot_sensors;
	/*
	 * How fast the group maximum moved between ticks: the largest single move and how many reached
	 * STEP_TENTHS. A twenty degree swing made of half degree moves is a die heating and cooling; the
	 * same swing inside one tick is a reading. prev is the last maximum and outlives a report, so a
	 * move across a window boundary is charged to the window it lands in.
	 */
	int32_t prev, step_max;
	uint32_t steps;
} perf_domain[PERF_DOMAINS];

static uint32_t reports;                /* which 30 s report this is, so a window can be placed in a run */

static void
tell(const char *format, ...) __printflike(1, 2);

/* to the loader's log as well: this runs early, and the kernel's own log of a run keeps only its end */
static void
tell(const char *format, ...)
{
	char line[256];
	va_list list;

	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	if (disable_serial_output || disable_kprintf_output) {
		loader_log_line(line);
	} else {
		printf("%s", line);
	}
}

/* Adds that each wait for the one before: about the core's clock in MHz. */
static uint32_t
chain_mhz(void)
{
	uint64_t x = 0, start, nanos;
	boolean_t enabled = ml_set_interrupts_enabled(FALSE);

	start = mach_absolute_time();
	for (uint32_t i = 0; i < 10000; i++) {
		__asm__ volatile (".rept 1000\n\tadd %0, %0, #1\n\t.endr" : "+r"(x));
	}
	absolutetime_to_nanoseconds(mach_absolute_time() - start, &nanos);
	ml_set_interrupts_enabled(enabled);
	return nanos ? (uint32_t)(10000000ULL * 1000 / nanos) : 0;
}

static bool
scmi_wait_free(uint32_t ms)
{
	uint64_t deadline;

	nanoseconds_to_absolutetime((uint64_t)ms * NSEC_PER_MSEC, &deadline);
	deadline += mach_absolute_time();
	while ((scmi_shmem[SHMEM_STATUS / 4] & 3) == 0) {
		if (mach_absolute_time() > deadline) {
			return false;
		}
		delay_for_interval(10, NSEC_PER_USEC);
	}
	return true;
}

/* One command: `in_words` out; on return *words (at most what it was) back in `out`. The SCMI status
 * (0: success), or one of SCMI_BUSY and the others above. */
static int32_t
scmi_call(uint32_t message, const uint32_t *in, uint32_t in_words, uint32_t *out, uint32_t *words)
{
	uint32_t header = message | SCMI_PERF << 10 | (scmi_token++ & 0x3ff) << 18, got;

	if (!scmi_wait_free(10)) {
		return SCMI_BUSY;
	}
	scmi_shmem[SHMEM_STATUS / 4] = 0;
	scmi_shmem[SHMEM_FLAGS / 4] = 0;
	scmi_shmem[SHMEM_LENGTH / 4] = 4 + 4 * in_words;
	scmi_shmem[SHMEM_HEADER / 4] = header;
	for (uint32_t i = 0; i < in_words; i++) {
		scmi_shmem[SHMEM_PAYLOAD / 4 + i] = in[i];
	}
	__builtin_arm_dsb(0xf);
	*scmi_doorbell = 1;
	if (!scmi_wait_free(50)) {
		return SCMI_TIMEOUT;
	}
	if (scmi_shmem[SHMEM_STATUS / 4] & 2) {
		return SCMI_CHANNEL_ERROR;
	}
	if (scmi_shmem[SHMEM_HEADER / 4] != header) {
		return SCMI_WRONG_ANSWER;
	}
	got = scmi_shmem[SHMEM_LENGTH / 4];
	got = got >= 8 ? (got - 8) / 4 : 0;
	got = MIN(got, MIN(*words, SHMEM_WORDS - 1));
	for (uint32_t i = 0; i < got; i++) {
		out[i] = scmi_shmem[SHMEM_PAYLOAD / 4 + 1 + i];
	}
	*words = got;
	return (int32_t)scmi_shmem[SHMEM_PAYLOAD / 4];
}

/*
 * The hottest reading of a group, in tenths of a degree; false if the group has none to give.
 * per[], when not NULL, gets what every sensor of the group contributed on this call: its own
 * reading, the last reading of its own that is still young enough to stand in, or NO_READING.
 * own[], when not NULL, gets a bit per sensor whose valid bit was set on this call, which is what
 * says whether the group's readings are steady; per[] cannot, since a cached reading looks the same.
 */
static bool tsens_hottest(unsigned group, int32_t *tenths, int32_t *per, uint32_t *own);

static void
cpufreq_ddr_vote(uint32_t ib)
{
	if (ib == 0u || ib == ddr_cur_ib) {
		return;
	}
	bool mc = annibale_rpmh_bcm_request(ANNIBALE_RPMH_CLIENT_CPUFREQ, "MC0", ib, ib, false);
	bool sh = annibale_rpmh_bcm_request(ANNIBALE_RPMH_CLIENT_CPUFREQ, "SH0", ib, ib, false);
	if (mc || sh) {
		if (ddr_cur_ib == 0u) {
			tell("cpufreq: DDR bandwidth MC0=%s SH0=%s (vote %#x, idle %#x)\n",
			    mc ? "voted" : "no", sh ? "voted" : "no", ib, ddr_idle_ib);
		}
		ddr_cur_ib = ib;
	}
}

/* For adreno8_speed_tick(): the last touch, which boosts the GPU as it boosts the processors. */
uint64_t
annibale_cpufreq_touched(void)
{
	return os_atomic_load(&touch_at, relaxed);
}

/* For adreno8_speed_tick(): the GPU group, mapped only with cpufreq=N. */
bool
annibale_gpu_temperature(int32_t *tenths)
{
	return tsens_base[TSENS_GPU] != 0 && tsens_hottest(TSENS_GPU, tenths, NULL, NULL);
}

/*
 * The last reading of every sensor, so that a sensor whose valid bit happens to be clear on this
 * call still takes part in the maximum. That bit follows the sensor's measurement cycle and not its
 * health: dropping the two core sensors out of cluster 1 for one tick reads as a cluster that cooled
 * by more than ten degrees and heated straight back, which releases the thermal cap every few
 * hundred milliseconds. A reading is packed into one aligned 64-bit word -- milliseconds since boot
 * in the upper 48, signed tenths of a degree in the lower 16 -- because the governor thread and, for
 * the GPU group, whichever thread submits GPU work call this, and a value from one call with a
 * timestamp from another would make a stale reading look fresh.
 */
static uint64_t tsens_seen[TSENS_GROUPS][TSENS_SENSORS];

static bool
tsens_hottest(unsigned group, int32_t *tenths, int32_t *per, uint32_t *own)
{
	uint64_t ns, now_ms;
	bool any = false;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	now_ms = (ns / NSEC_PER_MSEC) & 0xffffffffffffULL;
	if (per != NULL) {
		for (uint32_t s = 0; s < TSENS_SENSORS; s++) {
			per[s] = NO_READING;
		}
	}
	if (own != NULL) {
		*own = 0;
	}
	for (uint32_t s = tsens_groups[group].first; s <= tsens_groups[group].last; s++) {
		uint32_t status = *(volatile uint32_t *)(tsens_base[group] + TSENS_STATUS(s));
		uint64_t seen = os_atomic_load(&tsens_seen[group][s], relaxed);
		int32_t t = (int32_t)(status << 20) >> 20;

		if (status & TSENS_VALID) {
			if (own != NULL) {
				*own |= 1u << s;
			}
			os_atomic_store(&tsens_seen[group][s], now_ms << 16 | (uint16_t)(int16_t)t, relaxed);
		} else if (seen == 0 || now_ms - (seen >> 16) > TSENS_STALE_MS) {
			continue;           /* nothing of its own for a while: this sensor is out */
		} else {
			t = (int16_t)(uint16_t)seen;
		}
		if (per != NULL) {
			per[s] = t;
		}
		if (!any || t > *tenths) {
			*tenths = t;
			any = true;
		}
	}
	return any;
}

static int
temperatures(char *line, size_t size)
{
	int at = 0;

	line[0] = 0;
	for (unsigned g = 0; g < TSENS_GROUPS && at < (int)size; g++) {
		int32_t t;

		at += tsens_hottest(g, &t, NULL, NULL) ? snprintf(line + at, size - at, "%s%s %d.%d C", g ? ", " : "", tsens_groups[g].name, t / 10,
		    (t < 0 ? -t : t) % 10) : snprintf(line + at, size - at, "%s%s no reading", g ? ", " : "", tsens_groups[g].name);
	}
	return at;
}

/* Its attributes and levels (kept, slowest first, with the ceiling and the boost floor among them) to the log. */
static void
perf_describe(uint32_t d, uint32_t version)
{
	uint32_t out[SHMEM_WORDS], words, attributes, ceiling, level = 0, cap = (d == 0) ? CEILING_MHZ_D0 : CEILING_MHZ_D1;
	uint32_t entry = version >= 0x40000 ? 5 : 3;    /* words a level takes (4.0 adds a frequency and an index) */
	char name[17] = { 0 }, list[200];
	__typeof__(perf_domain[0]) *pd = &perf_domain[d];
	bool indexing;
	int32_t status;
	int at = 0;

	words = 8;
	status = scmi_call(PERF_DOMAIN_ATTRIBUTES, &d, 1, out, &words);
	if (status != 0 || words < 4) {
		tell("cpufreq: SCMI domain %u: no attributes (status %d)\n", d, status);
		return;
	}
	attributes = out[0];
	ceiling = out[2];
	PE_parse_boot_argn("cpufreq_mhz", &cap, sizeof(cap));
	if (cap != 0 && (ceiling == 0 || cap * 1000 < ceiling)) {
		ceiling = cap * 1000;
	}
	indexing = entry == 5 && (attributes & PERF_LEVEL_INDEXING);
	if (words >= 8) {
		memcpy(name, &out[4], 16);
	}
	tell("cpufreq: SCMI domain %u \"%s\": attributes %#x, rate limit %u us, sustained %u kHz at level %u\n", d, name,
	    attributes, out[1], out[2], out[3]);
	pd->count = 0;
	for (uint32_t index = 0; pd->count < MAX_LEVELS;) {
		uint32_t in[2] = { d, index }, returned, remaining;

		words = SHMEM_WORDS - 1;
		status = scmi_call(PERF_DESCRIBE_LEVELS, in, 2, out, &words);
		if (status != 0 || words < 1) {
			break;
		}
		returned = out[0] & 0xfff;
		remaining = out[0] >> 16;
		if (returned == 0 || 1 + returned * entry > words) {
			break;
		}
		for (uint32_t i = 0; i < returned && pd->count < MAX_LEVELS; i++) {
			const uint32_t *e = &out[1 + i * entry];
			uint32_t key = indexing ? e[4] : e[0], khz = entry == 5 && e[3] != 0 ? e[3] : e[0], j = pd->count++;

			for (; j > 0 && pd->khz[j - 1] > khz; j--) {
				pd->khz[j] = pd->khz[j - 1];
				pd->key[j] = pd->key[j - 1];
			}
			pd->khz[j] = khz;
			pd->key[j] = key;
		}
		index += returned;
		if (remaining == 0) {
			break;
		}
	}
	list[0] = 0;
	for (uint32_t i = 0; i < pd->count; i++) {
		if (at < (int)sizeof(list) - 16) {
			at += snprintf(list + at, sizeof(list) - at, " %u/%u", pd->khz[i] / 1000, pd->key[i]);
		}
	}
	words = 1;
	status = scmi_call(PERF_LEVEL_GET, &d, 1, &level, &words);
	pd->boot = pd->ceiling = pd->boost = pd->hot_floor = 0;
	for (uint32_t i = 0; i < pd->count; i++) {
		pd->boot = pd->key[i] == level ? i : pd->boot;
		pd->ceiling = ceiling == 0 || pd->khz[i] <= ceiling ? i : pd->ceiling;
	}
	uint32_t boost_mhz = (d == 0) ? BOOST_MHZ_D0 : BOOST_MHZ_D1;
	for (uint32_t i = 0; i <= pd->ceiling && i < pd->count; i++) {
		pd->boost = pd->khz[i] <= boost_mhz * 1000 ? i : pd->boost;
	}
	pd->hot_floor = pd->ceiling;
	for (uint32_t i = 0; i <= pd->ceiling && i < pd->count; i++) {
		if (pd->khz[i] >= HOT_FLOOR_MHZ * 1000) {
			pd->hot_floor = i;
			break;
		}
	}
	pd->now = pd->boot;
	pd->limit = pd->ceiling;
	tell("cpufreq: SCMI domain %u: %u levels (MHz/%s):%s\n", d, pd->count, indexing ? "index" : "value", list);
	if (pd->count == 0 || status != 0 || words < 1) {
		tell("cpufreq: SCMI domain %u: level unknown (status %d)\n", d, status);
		return;
	}
	tell("cpufreq: SCMI domain %u: at %u MHz; at most %u MHz, at least %u MHz for %u ms after a touch\n", d,
	    pd->khz[pd->boot] / 1000, pd->khz[pd->ceiling] / 1000, pd->khz[pd->boost] / 1000, BOOST_MS);
	pd->known = (attributes & PERF_LEVEL_SET_ALLOWED) != 0;
}

/*
 * The domain to level i (of its own, slowest first); its time at the old one counted up to `now`.
 * `boosts` carries the governor tick's boost states (bit 0 touch, bit 1 work interval, bit 2
 * overrun), which go onto the log line of every change: the 30 s histogram says where the level
 * sat on average, and whether a production stall came with a frequency dive needs the level and
 * the boosts at the moment of the change (b5r22's 10 Hz settle section: the boost mechanism
 * lapses across a wide enough frame gap, and only a per-change line can show it).
 */
static void
perf_go(uint32_t d, uint32_t i, uint64_t now, uint64_t *then, uint32_t boosts)
{
	__typeof__(perf_domain[0]) *pd = &perf_domain[d];
	uint32_t in[2] = { d, pd->key[i] }, words = 0;
	uint64_t began = mach_absolute_time(), ns;
	int32_t status;

	pd->at[pd->now] += now - *then;
	*then = now;
	if (i == pd->now) {
		return;
	}
	status = scmi_call(PERF_LEVEL_SET, in, 2, NULL, &words);
	pd->asking += mach_absolute_time() - began;
	if (status != 0) {
		pd->refused = true;     /* (not asked again every tick) */
		tell("cpufreq: SCMI domain %u: level %u MHz refused (status %d); left as it is\n", d, pd->khz[i] / 1000, status);
		return;
	}
	pd->now = i;
	pd->changes++;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	annibale_tl("tl: cf %u %u %u at %llu t%u w%u o%u\n", d, i, pd->khz[i] / 1000, ns / 1000,
	    boosts & 1, (boosts >> 1) & 1, (boosts >> 2) & 1);
}

static uint32_t
perf_level_cap_for_mhz(uint32_t d, int cap_mhz)
{
	__typeof__(perf_domain[0]) *pd = &perf_domain[d];
	uint32_t cap_khz = cap_mhz > 0 ? (uint32_t)cap_mhz * 1000u : 0u;
	uint32_t best = 0;

	for (uint32_t i = 0; i <= pd->ceiling && i < pd->count; i++) {
		if (pd->khz[i] <= cap_khz) {
			best = i;
		}
	}
	return best;
}

static uint32_t
batt_therm_cap_idx(uint32_t d, int btlvl)
{
	if (btlvl >= 3) {
		return perf_level_cap_for_mhz(d, d == 0u ? 1556 : 1690);
	}
	if (btlvl == 2) {
		return perf_level_cap_for_mhz(d, d == 0u ? 2228 : 2650);
	}
	if (btlvl == 1) {
		return perf_level_cap_for_mhz(d, d == 0u ? 2746 : 3284);
	}
	return perf_domain[d].ceiling;
}

/* The level the governor wants for domain d, given its busiest core's thousandths busy. */
static uint32_t
perf_want(uint32_t d, uint32_t busy, uint32_t busy_sum, uint64_t now, uint64_t boost_abs, bool valid, int32_t t,
    bool wi_boost, bool overrun_boost)
{
	__typeof__(perf_domain[0]) *pd = &perf_domain[d];
	uint32_t want = 0;
	uint32_t extra = busy_sum > busy ? (busy_sum - busy) / 6u : 0u;
	uint32_t eff_busy = MIN(1000u, busy + extra);
	uint32_t cur_khz = pd->khz[pd->now];
	uint64_t want_khz = (uint64_t)cur_khz * (uint64_t)eff_busy * 125ull / 100000ull;
	if (eff_busy >= 880u) {
		uint64_t doubled = 2ull * (uint64_t)cur_khz;
		if (doubled > want_khz) {
			want_khz = doubled;
		}
	}
	if (d == 0u) {
		if (eff_busy >= 880u && want_khz < 1785600ull) {
			want_khz = 1785600ull;
		} else if (eff_busy >= 650u && cur_khz < 1152000u && want_khz < 1152000ull) {
			want_khz = 1152000ull;
		}
		if (busy_sum >= 2400u && want_khz < 1152000ull) {
			want_khz = 1152000ull;
		}
	} else {
		if ((eff_busy >= 800u || busy_sum >= 1400u) && want_khz < 2246400ull) {
			want_khz = 2246400ull;
		} else if ((eff_busy >= 500u || busy_sum >= 900u) && want_khz < 1689600ull) {
			want_khz = 1689600ull;
		}
	}
	uint32_t khz = want_khz > 0xffffffffull ? 0xffffffffu : (uint32_t)want_khz;
	uint64_t touched = os_atomic_load(&touch_at, relaxed);
	const int32_t dom_hot = (d == 0u) ? 880 : 900;
	const int32_t dom_steep = (d == 0u) ? 960 : 960;
	const int32_t dom_rel = (d == 0u) ? 820 : 840;
	const int32_t dom_cut = (d == 0u) ? 1000 : 1040;
	bool was_hot = pd->hot;

	pd->hot = !valid || t >= dom_hot;
	pd->hot_entries += pd->hot && !was_hot;
	pd->hot_by_temp += pd->hot && !was_hot && valid;
	pd->hot_by_no_reading += pd->hot && !was_hot && !valid;
	/*
	 * Wave 52 per-domain thermal isolation: d0 (Perf) and d1 (Prime) manage independent step
	 * thresholds so localized Prime spikes do not starve cool Perf cores.
	 */
	if (!valid || t >= 1060) {
		pd->limit = pd->hot_floor;
		pd->cool_ticks = 0;
	} else if (t >= dom_cut) {
		pd->limit = pd->limit > pd->hot_floor + 3u ? pd->limit - 3u : pd->hot_floor;
		pd->cool_ticks = 0;
	} else if (d == 1u && t >= dom_steep) {
		pd->limit = pd->limit > pd->hot_floor + 1u ? pd->limit - 2u : pd->hot_floor;
		pd->cool_ticks = 0;
	} else if (t >= dom_hot) {
		if (pd->limit > pd->hot_floor) {
			pd->limit--;
		}
		pd->cool_ticks = 0;
	} else if (t < dom_rel && pd->limit < pd->ceiling && ++pd->cool_ticks >= RISE_TICKS) {
		pd->limit++;
		pd->cool_ticks = 0;
	}
	if (mode == 3) {
		return pd->limit;
	}
	while (want < pd->ceiling && pd->khz[want] < khz) {
		want++;
	}
	bool panel_off = __atomic_load_n(&cpufreq_panel_off, __ATOMIC_ACQUIRE);
	if (!panel_off && ((touched != 0 && now - touched < boost_abs) || wi_boost) && want < pd->boost) {
		want = pd->boost;
	}
	if (!panel_off && overrun_boost && want < pd->ceiling) {
		want = pd->ceiling;
	}
	return MIN(want, pd->limit);
}

/*
 * Append to line[at] and say where the line ends now. snprintf returns the length the text wanted,
 * not the length that fitted, so an append to a full line has to be clamped here rather than handed
 * to the next one as a size.
 */
static int
catf(char *line, int at, size_t size, const char *format, ...) __printflike(4, 5);

static int
catf(char *line, int at, size_t size, const char *format, ...)
{
	va_list ap;
	int wanted;

	if (at < 0) {
		return 0;
	}
	if ((size_t)at >= size - 1) {
		return at;
	}
	va_start(ap, format);
	wanted = vsnprintf(line + at, size - at, format, ap);
	va_end(ap);
	return wanted < 0 ? at : MIN(at + wanted, (int)size - 1);
}

/*
 * Each report line is assembled here and printed on its own. 256 bytes bounds the longest one: the
 * 30 s gear histogram measured 216 characters on the device, and vsnprintf cuts a longer line
 * without saying so. The console printer's own line buffer is the same size and drops what does not
 * fit, newline included, unless it drains when full, which the iOS 26 tree does (xnu26 piece 48a).
 */
#define REPORT_LINE             256

static void
report(uint64_t span)
{
	char line[REPORT_LINE];
	int at = 0;

	reports++;
	for (uint32_t d = 0; d < PERF_DOMAINS; d++) {
		__typeof__(perf_domain[0]) *pd = &perf_domain[d];
		uint64_t ns, hot_ns = 0;
		uint32_t seen = 0, swung = 0;

		if (!pd->ours || !pd->known || span == 0) {
			continue;
		}
		at = snprintf(line, sizeof(line), "cpufreq: domain %u in %llu s:", d, span / NSEC_PER_SEC);
		for (uint32_t i = 0; i < pd->count && at < (int)sizeof(line) - 24; i++) {
			absolutetime_to_nanoseconds(pd->at[i], &ns);
			if (ns * 100 / span != 0) {
				at = catf(line, at, sizeof(line), " %u MHz %llu%%", pd->khz[i] / 1000, ns * 100 / span);
			}
			pd->at[i] = 0;
		}
		absolutetime_to_nanoseconds(pd->asking, &ns);
		at = catf(line, at, sizeof(line), "; %u changes, %llu us each; %u times at the limit; ", pd->changes,
		    pd->changes ? ns / 1000 / pd->changes : 0, pd->hot_entries);
		if (pd->hottest == NO_READING) {
			at = catf(line, at, sizeof(line), "no reading");
		} else {
			at = catf(line, at, sizeof(line), "hottest %d.%d C", pd->hottest / 10, (pd->hottest < 0 ? -pd->hottest : pd->hottest) % 10);
		}
		printf("%s\n", line);

		/* What the window's readings were made of: the spread, why the cap was entered, how
		 * steady the set of sensors with a reading of their own was, how fast the maximum moved
		 * from one tick to the next, and how many sensors moved that far themselves. */
		at = snprintf(line, sizeof(line), "cpufreq: domain %u window %u: ", d, reports);
		if (pd->coolest == NO_READING) {
			at = catf(line, at, sizeof(line), "no reading");
		} else {
			at = catf(line, at, sizeof(line), "coolest %d.%d C", pd->coolest / 10,
			    (pd->coolest < 0 ? -pd->coolest : pd->coolest) % 10);
		}
		at = catf(line, at, sizeof(line), "; %u by temperature, %u without a reading; %u ticks, sensor sets changed %u",
		    pd->hot_by_temp, pd->hot_by_no_reading, pd->ticks, pd->mask_changes);
		for (uint32_t s = tsens_groups[d].first; s <= tsens_groups[d].last; s++) {
			seen += pd->smin[s] != NO_READING;
			swung += pd->smin[s] != NO_READING && pd->smax[s] - pd->smin[s] >= SWING_TENTHS;
		}
		at = catf(line, at, sizeof(line), "; largest step %d.%d C, %u ticks stepped %d.%d C or more, "
		    "%u of %u sensors spread %d.%d C or more", pd->step_max / 10, pd->step_max % 10, pd->steps,
		    STEP_TENTHS / 10, STEP_TENTHS % 10, swung, seen, SWING_TENTHS / 10, SWING_TENTHS % 10);
		printf("%s\n", line);

		/*
		 * The ticks that read at or over HOT_TENTHS, and the levels those ticks were spent at. This
		 * is what says whether the cap held: a window's peak reading says nothing about the 30 s of
		 * shares next to it.
		 */
		for (uint32_t i = 0; i < pd->count; i++) {
			absolutetime_to_nanoseconds(pd->hot_at[i], &ns);
			hot_ns += ns;
		}
		at = snprintf(line, sizeof(line), "cpufreq: domain %u hot ticks %u of %u, %llu ms of %llu ms:", d, pd->hot_ticks,
		    pd->ticks, hot_ns / NSEC_PER_MSEC, span / NSEC_PER_MSEC);
		if (hot_ns == 0) {
			catf(line, at, sizeof(line), " none");
		} else {
			for (uint32_t i = 0; i < pd->count && at < (int)sizeof(line) - 24; i++) {
				absolutetime_to_nanoseconds(pd->hot_at[i], &ns);
				if (ns * 100 / hot_ns != 0) {
					at = catf(line, at, sizeof(line), " %u MHz %llu%%", pd->khz[i] / 1000, ns * 100 / hot_ns);
				}
				pd->hot_at[i] = 0;
			}
		}
		printf("%s\n", line);

		/*
		 * Which sensors produced that maximum, and how far each of them moved over the window. A
		 * group maximum that swings by more than ten degrees is either one sensor moving that far
		 * in a fraction of a second or the maximum alternating between sensors, and this is what
		 * tells the two apart.
		 */
		if (pd->hot_sensors != 0) {
			at = snprintf(line, sizeof(line), "cpufreq: domain %u sensors at the maximum on a hot tick:", d);
			for (uint32_t s = tsens_groups[d].first; s <= tsens_groups[d].last && at < (int)sizeof(line) - 24; s++) {
				if ((pd->hot_sensors & (1u << s)) == 0) {
					continue;
				}
				at = catf(line, at, sizeof(line), " %u %d.%d-%d.%d C", s, pd->smin[s] / 10,
				    (pd->smin[s] < 0 ? -pd->smin[s] : pd->smin[s]) % 10, pd->smax[s] / 10,
				    (pd->smax[s] < 0 ? -pd->smax[s] : pd->smax[s]) % 10);
			}
			printf("%s\n", line);
		}

		pd->changes = 0;
		pd->hot_entries = 0;
		pd->hot_by_temp = 0;
		pd->hot_by_no_reading = 0;
		pd->asking = 0;
		pd->hottest = NO_READING;
		pd->coolest = NO_READING;
		pd->ticks = 0;
		pd->hot_ticks = 0;
		pd->mask_changes = 0;
		pd->hot_sensors = 0;
		pd->step_max = 0;
		pd->steps = 0;
		for (uint32_t s = 0; s < TSENS_SENSORS; s++) {
			pd->smin[s] = pd->smax[s] = NO_READING;
		}
	}
	int bt = annibale_battery_temperature_tenths();
	int bt_abs = bt < 0 ? -bt : bt;
	at = snprintf(line, sizeof(line), "cpufreq: ");
	temperatures(line + at, sizeof(line) - at);
	printf("%s, ddr=%#x, hard_clamp=%d trips=%d btlvl=%d batt=%s%d.%d C\n",
	    line, ddr_cur_ib, os_atomic_load(&hard_clamped, relaxed),
	    os_atomic_load(&hard_trips, relaxed), os_atomic_load(&batt_therm_lvl, relaxed),
	    bt < 0 ? "-" : "", bt_abs / 10, bt_abs % 10);
}

static void
governor_thread(void *arg __unused, wait_result_t wr __unused)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint64_t idle_before[MAX_CORES] = { 0 }, then = mach_absolute_time(), level_since[PERF_DOMAINS], boost_abs, down_abs;
	uint64_t report_ns = 0;
	uint32_t last_bl_cap = 100;

	nanoseconds_to_absolutetime(BOOST_MS * NSEC_PER_MSEC, &boost_abs);
	nanoseconds_to_absolutetime(DOWN_MS * NSEC_PER_MSEC, &down_abs);
	for (uint32_t d = 0; d < PERF_DOMAINS; d++) {
		level_since[d] = then;
		perf_domain[d].hottest = NO_READING;
		perf_domain[d].coolest = NO_READING;
		perf_domain[d].prev = NO_READING;
		for (uint32_t s = 0; s < TSENS_SENSORS; s++) {
			perf_domain[d].smin[s] = perf_domain[d].smax[s] = NO_READING;
		}
	}
	for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CORES; i++) {
		ml_cpu_idle_time((int)i, &idle_before[i]);
	}
	for (;;) {
		uint32_t busy[PERF_DOMAINS] = { 0 };
		uint32_t busy_sum[PERF_DOMAINS] = { 0 };
		uint64_t now, span, ns;

		uint32_t sleep_ms = TICK_MS;
		if (__atomic_load_n(&cpufreq_panel_off, __ATOMIC_ACQUIRE) && dark_idle_ticks >= 10u) {
			sleep_ms = 200u;
		}
		assert_wait_timeout((event_t)&touch_at, THREAD_UNINT, sleep_ms, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);
		extern void AnnibaleGPUIdleSpeed(void);
		annibale_freeze_check(annibale_touch_last());
		AnnibaleGPUIdleSpeed();
		now = mach_absolute_time();
		span = now - then;
		if (span == 0) {
			continue;
		}
		for (unsigned int i = 0; i < topology->num_cpus && i < MAX_CORES; i++) {
			uint32_t d = (topology->cpus[i].phys_id >> 16) & 0xff;
			uint64_t idle = 0, idle_span;

			if (d >= PERF_DOMAINS || !ml_cpu_idle_time((int)i, &idle)) {
				continue;
			}
			idle_span = MIN(idle - idle_before[i], span);
			idle_before[i] = idle;
			uint32_t cb = (uint32_t)((span - idle_span) * 1000 / span);
			busy[d] = MAX(busy[d], cb);
			busy_sum[d] += cb;
		}
		bool panel_off = __atomic_load_n(&cpufreq_panel_off, __ATOMIC_ACQUIRE);
		if (panel_off && busy[0] < 500u && busy[1] < 250u) {
			if (dark_idle_ticks < 1000u) {
				dark_idle_ticks++;
			}
		} else {
			dark_idle_ticks = 0u;
		}
		uint32_t ui_q = os_atomic_xchg(&ui_quantum_expiries, 0, relaxed);
		bool wi_boost = !panel_off && now < os_atomic_load(&wi_boost_until, relaxed);
		bool overrun_boost = !panel_off && (now < os_atomic_load(&wi_overrun_until, relaxed) || ui_q >= 2);
		uint64_t touched = os_atomic_load(&touch_at, relaxed);
		uint32_t boosts = (!panel_off && touched != 0 && now - touched < boost_abs ? 1 : 0) |
		    (wi_boost ? 2 : 0) | (overrun_boost ? 4 : 0);
		int32_t dom_t[PERF_DOMAINS] = { 0 };
		int32_t dom_per[PERF_DOMAINS][TSENS_SENSORS];
		uint32_t dom_mask[PERF_DOMAINS] = { 0 };
		bool dom_valid[PERF_DOMAINS] = { false };
		int32_t max_j_tenths = NO_READING;
		bool any_j_valid = false;

		for (uint32_t g = 0; g < TSENS_GROUPS; g++) {
			int32_t gt = 0;
			bool gv = (g < PERF_DOMAINS) ?
			    tsens_hottest(g, &gt, dom_per[g], &dom_mask[g]) :
			    tsens_hottest(g, &gt, NULL, NULL);
			if (g < PERF_DOMAINS) {
				dom_valid[g] = gv;
				dom_t[g] = gt;
			}
			if (gv && (!any_j_valid || gt > max_j_tenths)) {
				max_j_tenths = gt;
				any_j_valid = true;
			}
		}
		int batt_t = annibale_battery_temperature_tenths();
		bool batt_valid = (batt_t > -400 && batt_t < 1000);
		int btlvl = batt_therm_update(batt_t, batt_valid);
		int j_trip = os_atomic_load(&hard_j_trip_tenths, relaxed);
		int j_rel  = os_atomic_load(&hard_j_rel_tenths, relaxed);
		int b_trip = os_atomic_load(&hard_b_trip_tenths, relaxed);
		int b_rel  = os_atomic_load(&hard_b_rel_tenths, relaxed);
		static uint32_t hard_j_hot_ticks = 0;
		if (any_j_valid && max_j_tenths > j_trip) {
			hard_j_hot_ticks++;
		} else {
			hard_j_hot_ticks = 0;
		}
		int clamped_now = os_atomic_load(&hard_clamped, relaxed);
		bool batt_trip_now = batt_valid && batt_t > b_trip;
		bool trip_now = (hard_j_hot_ticks >= 5u) || batt_trip_now;
		bool can_release = (!any_j_valid || max_j_tenths < j_rel) && (!batt_valid || batt_t < b_rel);

		if (!clamped_now && trip_now) {
			os_atomic_store(&hard_clamped, 1, relaxed);
			os_atomic_inc(&hard_trips, relaxed);
			clamped_now = 1;
			int ba = batt_t < 0 ? -batt_t : batt_t;
			printf("cpufreq: HARD CLAMP ON (j=%d.%d C batt=%s%d.%d C) -> d0<=%d d1<=%d MHz\n",
			    any_j_valid ? max_j_tenths / 10 : -99,
			    any_j_valid ? (max_j_tenths < 0 ? -max_j_tenths : max_j_tenths) % 10 : 0,
			    batt_valid && batt_t < 0 ? "-" : "",
			    batt_valid ? ba / 10 : -99,
			    batt_valid ? ba % 10 : 0,
			    os_atomic_load(&hard_cap_d0_mhz, relaxed),
			    os_atomic_load(&hard_cap_d1_mhz, relaxed));
		} else if (clamped_now && can_release) {
			os_atomic_store(&hard_clamped, 0, relaxed);
			clamped_now = 0;
			int ba = batt_t < 0 ? -batt_t : batt_t;
			printf("cpufreq: HARD CLAMP OFF (j=%d.%d C batt=%s%d.%d C)\n",
			    any_j_valid ? max_j_tenths / 10 : -99,
			    any_j_valid ? (max_j_tenths < 0 ? -max_j_tenths : max_j_tenths) % 10 : 0,
			    batt_valid && batt_t < 0 ? "-" : "",
			    batt_valid ? ba / 10 : -99,
			    batt_valid ? ba % 10 : 0);
		}

		uint32_t want_bl_cap = 100u;
		if (clamped_now != 0 || btlvl >= 3) {
			want_bl_cap = 60u;
		} else if (btlvl == 2) {
			want_bl_cap = 75u;
		} else if (btlvl == 1) {
			want_bl_cap = 90u;
		}
		if (want_bl_cap != last_bl_cap) {
			last_bl_cap = want_bl_cap;
			annibale_backlight_set_thermal_cap(want_bl_cap);
			printf("cpufreq: thermal backlight cap -> %u%%\n", want_bl_cap);
		}

		for (uint32_t d = 0; d < PERF_DOMAINS; d++) {
			__typeof__(perf_domain[0]) *pd = &perf_domain[d];
			int32_t t = dom_t[d];
			uint32_t mask = dom_mask[d];
			bool valid = dom_valid[d], hot_tick;
			uint32_t want, cap_idx, eff_limit;

			if (!pd->ours || !pd->known) {
				continue;
			}
			hot_tick = valid && t >= (d == 0u ? 880 : 900);
			for (uint32_t s = tsens_groups[d].first; s <= tsens_groups[d].last; s++) {
				int32_t ps = dom_per[d][s];
				if (ps == NO_READING) {
					continue;
				}
				pd->smin[s] = pd->smin[s] == NO_READING ? ps : MIN(pd->smin[s], ps);
				pd->smax[s] = pd->smax[s] == NO_READING ? ps : MAX(pd->smax[s], ps);
				if (hot_tick && ps == t) {
					pd->hot_sensors |= 1u << s;
				}
			}
			pd->mask_changes += pd->ticks != 0 && mask != pd->valid_mask;
			pd->valid_mask = mask;
			pd->ticks++;
			pd->hot_ticks += hot_tick;
			/* the interval perf_go() below is about to close, charged to the level in force then */
			pd->hot_at[pd->now] += hot_tick ? now - level_since[d] : 0;
			if (valid) {
				int32_t step;

				pd->hottest = MAX(pd->hottest, t);
				pd->coolest = pd->coolest == NO_READING ? t : MIN(pd->coolest, t);
				step = pd->prev == NO_READING ? 0 : t - pd->prev;
				step = step < 0 ? -step : step;
				pd->step_max = MAX(pd->step_max, step);
				pd->steps += step >= STEP_TENTHS;
				pd->prev = t;
			}
			if (!governing || pd->refused) {
				pd->at[pd->now] += now - level_since[d];
				level_since[d] = now;
				continue;
			}
			want = perf_want(d, busy[d], busy_sum[d], now, boost_abs, valid, t, wi_boost, overrun_boost);
			cap_idx = clamped_now ? perf_level_cap_for_mhz(d,
			    d == 0 ? os_atomic_load(&hard_cap_d0_mhz, relaxed) : os_atomic_load(&hard_cap_d1_mhz, relaxed)) :
			    pd->ceiling;
			uint32_t bt_cap_idx = batt_therm_cap_idx(d, btlvl);
			eff_limit = MIN(pd->limit, MIN(cap_idx, bt_cap_idx));
			if (panel_off) {
				uint32_t dark_cap = perf_level_cap_for_mhz(d, d == 0 ? 960 : 1018);
				eff_limit = MIN(eff_limit, dark_cap);
			}
			if (want > eff_limit) {
				want = eff_limit;
			}
			if (want > pd->now || eff_limit < pd->now) {
				pd->low_since = 0;
				perf_go(d, want, now, &level_since[d], boosts);
			} else if (want < pd->now) {
				pd->low_since = pd->low_since ? pd->low_since : now;
				perf_go(d, now - pd->low_since >= down_abs ? want : pd->now, now, &level_since[d], boosts);
				pd->low_since = pd->now == want ? 0 : pd->low_since;
			} else {
				pd->low_since = 0;
				perf_go(d, want, now, &level_since[d], boosts);
			}
		}
		if (governing) {
			if (panel_off) {
				if (busy[0] >= 650u || busy[1] >= 400u) {
					ddr_idle_ticks = 0;
					cpufreq_ddr_vote(ddr_mid_ib);
				} else if (++ddr_idle_ticks >= 5u) {
					cpufreq_ddr_vote(ddr_dark_ib);
				}
			} else if (boosts != 0u || busy[0] >= 650u || busy[1] >= 550u) {
				ddr_idle_ticks = 0;
				cpufreq_ddr_vote(ddr_active_ib);
			} else if (busy[0] >= 250u || busy[1] >= 250u) {
				ddr_idle_ticks = 0;
				cpufreq_ddr_vote(ddr_mid_ib);
			} else if (++ddr_idle_ticks >= 25u) {
				cpufreq_ddr_vote(ddr_idle_ib);
			}
		}
		absolutetime_to_nanoseconds(span, &ns);
		report_ns += ns;
		then = now;
		if (report_ns >= REPORT_MS * NSEC_PER_MSEC) {
			report(report_ns);
			report_ns = 0;
		}
	}
}

static void
atomic_max_u64(uint64_t *slot, uint64_t val)
{
	uint64_t cur = os_atomic_load(slot, relaxed);

	while (cur < val && !os_atomic_cmpxchg(slot, cur, val, relaxed)) {
		cur = os_atomic_load(slot, relaxed);
	}
}

static void
perfctl_maybe_wake(uint64_t now, bool need_ceiling)
{
	bool under = false;
	uint64_t last;

	if (!governing || __atomic_load_n(&cpufreq_panel_off, __ATOMIC_ACQUIRE)) {
		return;
	}
	int btlvl = os_atomic_load(&batt_therm_lvl, relaxed);
	for (uint32_t d = 0; d < PERF_DOMAINS; d++) {
		uint32_t target = need_ceiling ? perf_domain[d].ceiling : perf_domain[d].boost;
		uint32_t cap_idx = os_atomic_load(&hard_clamped, relaxed) ?
		    perf_level_cap_for_mhz(d, d == 0 ? os_atomic_load(&hard_cap_d0_mhz, relaxed) :
		    os_atomic_load(&hard_cap_d1_mhz, relaxed)) : perf_domain[d].ceiling;
		uint32_t bt_cap_idx = batt_therm_cap_idx(d, btlvl);
		uint32_t eff_lim = MIN(perf_domain[d].limit, MIN(cap_idx, bt_cap_idx));

		if (perf_domain[d].ours && perf_domain[d].known &&
		    perf_domain[d].now < MIN(target, eff_lim)) {
			under = true;
			break;
		}
	}
	if (!under) {
		return;
	}
	last = os_atomic_load(&wi_last_wake, relaxed);
	if (last != 0 && now >= last && now - last < wi_wake_gap_abs) {
		return;
	}
	if (os_atomic_cmpxchg(&wi_last_wake, last, now, relaxed)) {
		thread_wakeup((event_t)&touch_at);
	}
}

/* The index of an interactive kind of work interval in wi_frame_at; -1 for the others. */
static int
perfctl_wi_interactive(uint32_t wi_type)
{
	return wi_type == WORK_INTERVAL_TYPE_CA_RENDER_SERVER ? 0 :
	       wi_type == WORK_INTERVAL_TYPE_CA_CLIENT ? 1 :
	       wi_type == WORK_INTERVAL_TYPE_HID_DELIVERY ? 2 :
	       wi_type == WORK_INTERVAL_TYPE_FRAME_COMPOSITOR ? 3 : -1;
}

/* Are the last two frames of kind k one of a run? */
static bool
perfctl_wi_running(int k)
{
	uint64_t last = os_atomic_load(&wi_frame_at[k][1], relaxed), before = os_atomic_load(&wi_frame_at[k][0], relaxed);

	return before != 0 && last - before <= wi_run_gap_abs;
}

/*
 * A frame of kind k (op 6 when it begins, or op 2 when one is notified as finished): is it one of a
 * run? Marks closer than wi_wake_gap_abs are taken for the same frame, which a process may report
 * both ways.
 */
static bool
perfctl_wi_frame(int k, uint64_t now)
{
	uint64_t last = os_atomic_load(&wi_frame_at[k][1], relaxed);

	if (last != 0 && now - last < wi_wake_gap_abs) {
		return perfctl_wi_running(k);
	}
	os_atomic_store(&wi_frame_at[k][0], last, relaxed);
	os_atomic_store(&wi_frame_at[k][1], now, relaxed);
	return last != 0 && now - last <= wi_run_gap_abs;
}

static void
perfctl_record_interval(uint32_t op, uint32_t wi_type, uint64_t start, uint64_t finish, uint64_t deadline)
{
	uint64_t now;
	bool running;
	int k;

	if (!governing) {
		return;
	}
	now = mach_absolute_time();
	k = perfctl_wi_interactive(wi_type);
	running = k >= 0 && (op == 6u || op == 2u ? perfctl_wi_frame(k, now) : perfctl_wi_running(k));
	if ((op == 6u || op == 7u) && k >= 0) {
		uint64_t min_until = now + wi_min_boost_abs;
		uint64_t max_until = now + wi_max_boost_abs;
		uint64_t until = deadline > min_until ? deadline : min_until;

		if (!running) {
			return;
		}
		if (until > max_until) {
			until = max_until;
		}
		atomic_max_u64(&wi_boost_until, until);
		perfctl_maybe_wake(now, false);
		return;
	}
	if ((op == 8u || op == 2u) && (running || wi_type == WORK_INTERVAL_TYPE_COREAUDIO)) {
		uint64_t elapsed = finish > start ? finish - start : 0;
		uint64_t budget = deadline > start ? deadline - start : 0;

		if ((deadline != 0 && finish > deadline) || (budget > 0 && elapsed * 4 >= budget * 3)) {
			atomic_max_u64(&wi_overrun_until, now + wi_overrun_abs);
			perfctl_maybe_wake(now, true);
		}
	}
}

void
annibale_perfctl_work_interval(uint32_t op, uint32_t wi_type, uint64_t start, uint64_t finish, uint64_t deadline)
{
	perfctl_record_interval(op, wi_type, start, finish, deadline);
}

static void
perfctl_wi_notify(__unused perfcontrol_state_t state, perfcontrol_work_interval_t wi)
{
	if (wi != NULL) {
		perfctl_record_interval(2u, wi->create_flags & WORK_INTERVAL_TYPE_MASK,
		    wi->start, wi->finish, wi->deadline);
	}
}

/* Interrupts may be disabled and scheduler locks held here; atomic counters only. */
static void
perfctl_state_update(perfcontrol_event event, __unused uint32_t cpu_id, __unused uint64_t timestamp,
    __unused uint32_t flags, struct perfcontrol_thread_data *thr_data, __unused uint64_t *timeout_ticks)
{
	if (event == QUANTUM_EXPIRY && thr_data != NULL &&
	    thr_data->perfctl_class >= PERFCONTROL_CLASS_USER_INITIATED) {
		os_atomic_inc(&ui_quantum_expiries, relaxed);
	}
}

bool
annibale_perfctl_gpu_interactive_active(uint64_t now)
{
	return governing &&
	       (now < os_atomic_load(&wi_boost_until, relaxed) ||
	        now < os_atomic_load(&wi_overrun_until, relaxed));
}

/* SCHED_PERFCONTROL_CALLBACKS_VERSION_7 leaves VERSION_10 timer hook at safe default. */
static struct sched_perfcontrol_callbacks annibale_perfctl_cbs = {
	.version = SCHED_PERFCONTROL_CALLBACKS_VERSION_7,
	.work_interval_notify = perfctl_wi_notify,
	.state_update = perfctl_state_update,
};

/* A touch (annibale_input.c's touch_post()): the governor raises the level now rather than at its next tick. */
void
annibale_cpufreq_display_power(bool on)
{
	extern void AnnibaleGPUDisplayPower(bool on);

	__atomic_store_n(&cpufreq_panel_off, !on, __ATOMIC_RELEASE);
	annibale_cpu_sched_set_panel_dark(!on);
	AnnibaleGPUDisplayPower(on);
	if (governing) {
		thread_wakeup((event_t)&touch_at);
	}
}

void
annibale_cpufreq_touch(void)
{
	uint64_t now = mach_absolute_time(), last = os_atomic_xchg(&touch_at, now, relaxed), boost_abs;

	nanoseconds_to_absolutetime(BOOST_MS * NSEC_PER_MSEC, &boost_abs);
	if (governing && (last == 0 || now - last >= boost_abs)) {
		thread_wakeup((event_t)&touch_at);      /* (a touch in a boost already given needs nothing more) */
	}
}

void
annibale_cpufreq_init(void)
{
	const ml_topology_info_t *topology = ml_get_topology_info();
	uint32_t out[4], words, version, domains;
	char line[160];
	thread_t thread;
	int32_t status;

	if (!PE_parse_boot_argn("cpufreq", &mode, sizeof(mode)) || mode < 1 || mode > 3) {
		return;
	}
	for (unsigned g = 0; g < TSENS_GROUPS; g++) {
		tsens_base[g] = ml_io_map(tsens_groups[g].phys, 0x200);
	}
	for (unsigned int i = 0; i < topology->num_cpus; i++) {
		uint32_t cluster = (topology->cpus[i].phys_id >> 16) & 0xff;

		if (cluster < PERF_DOMAINS) {
			perf_domain[cluster].ours = true;
		}
	}
	scmi_shmem = (volatile uint32_t *)ml_io_map(SCMI_SHMEM_PHYS, SCMI_SHMEM_SIZE);
	scmi_doorbell = (volatile uint32_t *)(ml_io_map(SCMI_DOORBELL_PHYS, SCMI_DOORBELL_SIZE) + SCMI_DOORBELL);
	temperatures(line, sizeof(line));
	tell("cpufreq: %s; SCMI channel status %#x; a chain of adds at %u MHz on core %#llx\n", line, scmi_shmem[SHMEM_STATUS / 4],
	    chain_mhz(), __builtin_arm_rsr64("MPIDR_EL1") & 0xffffff);
	words = 1;
	status = scmi_call(PERF_VERSION, NULL, 0, out, &words);
	if (status != 0 || words < 1) {
		tell("cpufreq: SCMI performance protocol: no answer (status %d)\n", status);
		return;
	}
	version = out[0];
	words = 4;
	status = scmi_call(PERF_ATTRIBUTES, NULL, 0, out, &words);
	domains = status == 0 && words >= 1 ? out[0] & 0xffff : 0;
	tell("cpufreq: SCMI performance protocol %u.%u, %u domains (status %d)\n", version >> 16, version & 0xffff, domains, status);
	for (uint32_t d = 0; d < domains && d < PERF_DOMAINS; d++) {
		perf_describe(d, version);
	}
	nanoseconds_to_absolutetime(4ULL * NSEC_PER_MSEC, &wi_min_boost_abs);
	nanoseconds_to_absolutetime(25ULL * NSEC_PER_MSEC, &wi_max_boost_abs);
	nanoseconds_to_absolutetime(32ULL * NSEC_PER_MSEC, &wi_overrun_abs);
	nanoseconds_to_absolutetime(8ULL * NSEC_PER_MSEC, &wi_wake_gap_abs);
	nanoseconds_to_absolutetime(50ULL * NSEC_PER_MSEC, &wi_run_gap_abs);
	PE_parse_boot_argn("ddr_ib", &ddr_active_ib, sizeof(ddr_active_ib));
	PE_parse_boot_argn("ddr_mid", &ddr_mid_ib, sizeof(ddr_mid_ib));
	PE_parse_boot_argn("ddr_idle", &ddr_idle_ib, sizeof(ddr_idle_ib));
	PE_parse_boot_argn("ddr_dark", &ddr_dark_ib, sizeof(ddr_dark_ib));
	PE_parse_boot_argn("cpufreq_batt_therm_en", &batt_therm_en, sizeof(batt_therm_en));
	PE_parse_boot_argn("cpufreq_hard_j_tenths", &hard_j_trip_tenths, sizeof(hard_j_trip_tenths));
	PE_parse_boot_argn("cpufreq_hard_j_rel_tenths", &hard_j_rel_tenths, sizeof(hard_j_rel_tenths));
	PE_parse_boot_argn("cpufreq_hard_b_tenths", &hard_b_trip_tenths, sizeof(hard_b_trip_tenths));
	PE_parse_boot_argn("cpufreq_hard_b_rel_tenths", &hard_b_rel_tenths, sizeof(hard_b_rel_tenths));
	PE_parse_boot_argn("cpufreq_hard_cap_d0", &hard_cap_d0_mhz, sizeof(hard_cap_d0_mhz));
	PE_parse_boot_argn("cpufreq_hard_cap_d1", &hard_cap_d1_mhz, sizeof(hard_cap_d1_mhz));
	tell("cpufreq: hard guard j>%d.%d->%d.%d C batt>%d.%d->%d.%d C cap=%d/%d MHz\n",
	    hard_j_trip_tenths / 10, hard_j_trip_tenths % 10,
	    hard_j_rel_tenths / 10, hard_j_rel_tenths % 10,
	    hard_b_trip_tenths / 10, hard_b_trip_tenths % 10,
	    hard_b_rel_tenths / 10, hard_b_rel_tenths % 10,
	    hard_cap_d0_mhz, hard_cap_d1_mhz);
	governing = mode == 1 || mode == 3;
	if (governing) {
		cpufreq_ddr_vote(ddr_active_ib);
		os_atomic_store(&touch_at, mach_absolute_time(), relaxed);
		sched_perfcontrol_register_callbacks(&annibale_perfctl_cbs, 0);
	}
	if (kernel_thread_start(governor_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
