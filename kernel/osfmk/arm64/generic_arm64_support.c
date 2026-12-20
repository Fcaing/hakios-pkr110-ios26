/*
 * Routines the open-source tree references but only defines for Apple SoCs.
 * Needed when building for a generic ARMv8 board without a monitor (PPL).
 */
#include <mach/mach_types.h>
#include <arm/machine_routines.h>
#include <arm/caches_internal.h>
#include <arm/pmap.h>
#include <machine/machine_routines.h>

/* No PPL / secure monitor to switch on. */
void
ml_enable_monitor(void)
{
}

/*
 * xnu-12377 asks it for the sysctl kern.eng_sample_dev_fused (bsd/kern/kern_mib.c): this board
 * passes for a production device, as the iPhone it stands in for is one.
 */
boolean_t
ml_device_is_prod_fused(void)
{
	return TRUE;
}

/*
 * On Apple cores the "_nohid" variant skips toggling a HID chicken bit;
 * elsewhere it is simply a forced clean to the point of coherency.
 */
void
CleanPoC_DcacheRegion_Force_nopreempt_nohid(vm_offset_t va, size_t length)
{
	CleanPoC_DcacheRegion_Force(va, length);
}

/*
 * Stock LLVM lowers Mach-O static destructors to __cxa_atexit registrations
 * (Apple's clang emits __mod_term_func entries in kernel mode instead).
 * The kernel never exits, so registration is a no-op.
 */
int __cxa_atexit(void (*func)(void *), void *arg, void *dso);
int
__cxa_atexit(void (*func)(void *) __unused, void *arg __unused, void *dso __unused)
{
	return 0;
}

/*
 * Profile-guided-optimisation runtime hooks, normally supplied by Apple's
 * compiler-rt build for the kernel. Report "no profile data".
 */
uint64_t __llvm_profile_get_size_for_buffer_internal(const void *, const void *, const void *, const void *, const void *, const void *);
int __llvm_profile_write_buffer_internal(char *, const void *, const void *, const void *, const void *, const void *, const void *);

uint64_t
__llvm_profile_get_size_for_buffer_internal(const void *a __unused, const void *b __unused,
    const void *c __unused, const void *d __unused, const void *e __unused, const void *f __unused)
{
	return 0;
}

/*
 * SM8750 big.LITTLE idle & up-migration CPU routing (aligned with NX789J v58 Wave-46):
 * Cluster 1 (phys_id bits [23:16] == 1) holds Prime cores; Cluster 0 holds Gold cores.
 * Supports runtime mode switching (kern.annibale.prime_bias: 0=off, 1=balanced, 2=gaming)
 * and dark-screen Prime isolation so Cluster 1 stays asleep in PSCI CL5 while panel is off.
 */
static uint32_t annibale_masks_ready;
static uint64_t annibale_prime_mask_cached;
static uint64_t annibale_perf_mask_cached;
static uint32_t annibale_prime_bias_mode = 1u;  /* 0=off, 1=balanced, 2=gaming */
static uint32_t annibale_sched_panel_dark;
static uint64_t annibale_sched_upmig;

static inline void
annibale_cluster_masks_cached(uint64_t *prime_out, uint64_t *perf_out)
{
	if (__atomic_load_n(&annibale_masks_ready, __ATOMIC_ACQUIRE) == 0u) {
		const ml_topology_info_t *topo = ml_get_topology_info();
		uint64_t prime = 0ULL, perf = 0ULL;
		if (topo != NULL) {
			unsigned n = topo->num_cpus < 64u ? topo->num_cpus : 64u;
			for (unsigned i = 0; i < n; i++) {
				uint32_t cl = (topo->cpus[i].phys_id >> 16) & 0xffu;
				if (cl == 1u) {
					prime |= (1ULL << i);
				} else {
					perf |= (1ULL << i);
				}
			}
			if (prime != 0ULL || perf != 0ULL) {
				annibale_prime_mask_cached = prime;
				annibale_perf_mask_cached = perf;
				__atomic_store_n(&annibale_masks_ready, 1u, __ATOMIC_RELEASE);
			}
		}
		*prime_out = prime;
		*perf_out = perf;
		return;
	}
	*prime_out = annibale_prime_mask_cached;
	*perf_out = annibale_perf_mask_cached;
}

void annibale_cpu_sched_set_panel_dark(bool dark);
void
annibale_cpu_sched_set_panel_dark(bool dark)
{
	__atomic_store_n(&annibale_sched_panel_dark, dark ? 1u : 0u, __ATOMIC_RELEASE);
}

int annibale_prime_bias_get(void);
int
annibale_prime_bias_get(void)
{
	return (int)__atomic_load_n(&annibale_prime_bias_mode, __ATOMIC_RELAXED);
}

void annibale_prime_bias_set(int mode);
void
annibale_prime_bias_set(int mode)
{
	uint32_t m = (mode <= 0) ? 0u : (mode >= 2) ? 2u : 1u;
	__atomic_store_n(&annibale_prime_bias_mode, m, __ATOMIC_RELAXED);
}

uint64_t annibale_prime_upmig_get(void);
uint64_t
annibale_prime_upmig_get(void)
{
	return __atomic_load_n(&annibale_sched_upmig, __ATOMIC_RELAXED);
}

static inline int
annibale_rr_pick(uint64_t mask, int *rr_cursor)
{
	if (mask == 0ULL) {
		return -1;
	}
	int start = (rr_cursor != NULL && *rr_cursor >= 0 && *rr_cursor < 63) ? (*rr_cursor + 1) : 0;
	uint64_t hi = mask & (~0ULL << (unsigned)start);
	int cpu = __builtin_ctzll(hi ? hi : mask);
	if (rr_cursor != NULL) {
		*rr_cursor = cpu;
	}
	return cpu;
}

static inline int
annibale_prime_tier_for_pri(int pri, uint32_t mode)
{
	int prime_min = (mode == 2u) ? 31 : 37;
	if (pri >= prime_min && pri < 80) {
		return 1;
	}
	if (pri < prime_min || (pri >= 80 && pri <= 85) || (pri >= 93 && pri < 97)) {
		return -1;
	}
	return 0;
}

bool annibale_should_override_idle_hint(int hint_cpu, uint64_t idle_map, int pri);
bool
annibale_should_override_idle_hint(int hint_cpu, uint64_t idle_map, int pri)
{
	uint64_t prime_mask = 0ULL, perf_mask = 0ULL;
	uint32_t mode = __atomic_load_n(&annibale_prime_bias_mode, __ATOMIC_RELAXED);
	uint32_t dark = __atomic_load_n(&annibale_sched_panel_dark, __ATOMIC_ACQUIRE);
	int tier;
	bool hint_is_prime;

	if (mode == 0u || hint_cpu < 0 || hint_cpu >= 64 || idle_map == 0ULL) {
		return false;
	}
	annibale_cluster_masks_cached(&prime_mask, &perf_mask);
	if (prime_mask == 0ULL || perf_mask == 0ULL) {
		return false;
	}
	hint_is_prime = ((prime_mask >> (unsigned)hint_cpu) & 1ULL) != 0ULL;
	if (dark != 0u) {
		return (pri < 97 && hint_is_prime && (idle_map & perf_mask) != 0ULL);
	}
	tier = annibale_prime_tier_for_pri(pri, mode);
	if (tier == 0) {
		return false;
	}
	if (tier > 0 && !hint_is_prime && (idle_map & prime_mask) != 0ULL) {
		return true;
	}
	if (tier < 0 && hint_is_prime && (pri <= 20 || (pri >= 80 && pri <= 85)) &&
	    (idle_map & perf_mask) != 0ULL) {
		return true;
	}
	return false;
}

int annibale_pick_idle_cpu(uint64_t idle_map, int pri, int *rr_cursor);
int
annibale_pick_idle_cpu(uint64_t idle_map, int pri, int *rr_cursor)
{
	uint64_t prime_mask = 0ULL, perf_mask = 0ULL;
	uint32_t mode = __atomic_load_n(&annibale_prime_bias_mode, __ATOMIC_RELAXED);
	uint32_t dark = __atomic_load_n(&annibale_sched_panel_dark, __ATOMIC_ACQUIRE);
	int tier;

	if (idle_map == 0ULL) {
		return -1;
	}
	if (mode == 0u) {
		return __builtin_ctzll(idle_map);
	}
	annibale_cluster_masks_cached(&prime_mask, &perf_mask);
	if (prime_mask == 0ULL || perf_mask == 0ULL) {
		return __builtin_ctzll(idle_map);
	}
	if (dark != 0u && pri < 97) {
		uint64_t perf_idle = idle_map & perf_mask;
		return perf_idle ? __builtin_ctzll(perf_idle) : __builtin_ctzll(idle_map);
	}
	tier = annibale_prime_tier_for_pri(pri, mode);
	if (tier > 0) {
		uint64_t prime_idle = idle_map & prime_mask;
		if (prime_idle != 0ULL) {
			return annibale_rr_pick(prime_idle, rr_cursor);
		}
		uint64_t perf_idle = idle_map & perf_mask;
		return perf_idle ? __builtin_ctzll(perf_idle) : __builtin_ctzll(idle_map);
	}
	if (tier < 0) {
		uint64_t perf_idle = idle_map & perf_mask;
		if (perf_idle != 0ULL) {
			return __builtin_ctzll(perf_idle);
		}
		return __builtin_ctzll(idle_map);
	}
	return __builtin_ctzll(idle_map);
}

bool annibale_should_migrate_perf_to_prime(int cur_cpu, uint64_t idle_map, int pri, bool count_mig);
bool
annibale_should_migrate_perf_to_prime(int cur_cpu, uint64_t idle_map, int pri, bool count_mig)
{
	uint64_t prime_mask = 0ULL, perf_mask = 0ULL;
	uint32_t mode = __atomic_load_n(&annibale_prime_bias_mode, __ATOMIC_RELAXED);
	uint32_t dark = __atomic_load_n(&annibale_sched_panel_dark, __ATOMIC_ACQUIRE);

	if (mode == 0u || dark != 0u || cur_cpu < 0 || cur_cpu >= 64 || idle_map == 0ULL) {
		return false;
	}
	annibale_cluster_masks_cached(&prime_mask, &perf_mask);
	if (prime_mask == 0ULL || perf_mask == 0ULL) {
		return false;
	}
	if (((perf_mask >> (unsigned)cur_cpu) & 1ULL) == 0ULL) {
		return false;
	}
	if (annibale_prime_tier_for_pri(pri, mode) <= 0) {
		return false;
	}
	if ((idle_map & prime_mask) == 0ULL) {
		return false;
	}
	if (count_mig) {
		__atomic_fetch_add(&annibale_sched_upmig, 1ULL, __ATOMIC_RELAXED);
	}
	return true;
}

int
__llvm_profile_write_buffer_internal(char *buf __unused, const void *a __unused, const void *b __unused,
    const void *c __unused, const void *d __unused, const void *e __unused, const void *f __unused)
{
	return -1;
}
