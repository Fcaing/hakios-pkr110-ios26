/*
 * Self-contained SM8750 CAMCC/GCC/titan_top_gdsc/PLL0 coordinator for Spectra Titan 980
 * dual-ICP (ported from nx789j hakios_dada_camera.c).
 * Preserves titan_top_gdsc when already powered on by annibale_camera.
 */
static inline uint32_t sp_camcc_rd(vm_offset_t a) { uint32_t v; __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory"); return v; }
static inline void sp_camcc_wr(vm_offset_t a, uint32_t v) { __asm__ volatile("str %w0, [%1]" : : "r"(v), "r"(a) : "memory"); }
static inline void sp_camcc_spin_us(uint32_t n) {
	uint64_t f = 0, s = 0, e = 0;
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
	if (f == 0) f = 19200000ULL;
	__asm__ volatile("mrs %0, cntpct_el0" : "=r"(s));
	uint64_t dt = (f * (uint64_t)n) / 1000000ULL;
	do { __asm__ volatile("mrs %0, cntpct_el0" : "=r"(e)); } while ((e - s) < dt);
}
static inline void sp_camcc_us(uint32_t n) { delay_for_interval(n, NSEC_PER_USEC); }

#define CAMCC_MAP_GCC()    ml_io_map(SPECTRA_GCC_PHYS, SPECTRA_GCC_SIZE)
#define CAMCC_MAP_CAMCC()  ml_io_map(SPECTRA_CAMCC_PHYS, SPECTRA_CAMCC_SIZE)
#define CAMCC_RD(a)        sp_camcc_rd(a)
#define CAMCC_WR(a, v)     sp_camcc_wr((a), (v))
#define CAMCC_US(n)        sp_camcc_us(n)
#define CAMCC_SPIN_US(n)   sp_camcc_spin_us(n)
#define CAMCC_LOG(...)     spectra_say(__VA_ARGS__)
#define HAKIOS_CAMCC_HOST_TEST 1 /* disable duplicate macro defs below */

static LCK_GRP_DECLARE(hakios_camcc_lck_grp, "annibale-camcc");
static LCK_MTX_DECLARE(hakios_camcc_lock, &hakios_camcc_lck_grp);
#define CAMCC_LOCK()       lck_mtx_lock(&hakios_camcc_lock)
#define CAMCC_UNLOCK()     lck_mtx_unlock(&hakios_camcc_lock)
static bool camcc_borrowed_top_on;

#define CAMCC_GCC_CAM_AHB_CBCR          0x26004u
#define CAMCC_GCC_QMIP_NRT_AHB_CBCR     0x26008u
#define CAMCC_GCC_QMIP_RT_AHB_CBCR      0x2600cu
#define CAMCC_GCC_QMIP_CMD_AHB_CBCR     0x26010u
#define CAMCC_GCC_CAM_HF_AXI_CBCR       0x26014u
#define CAMCC_GCC_CAM_SF_AXI_CBCR       0x26024u
#define CAMCC_GCC_CAM_XO_CBCR           0x26034u

#define CAMCC_TITAN_TOP_GDSCR           0x1134cu
#define CAMCC_TITAN_TOP_CFG_GDSCR       0x11350u

#define CAMCC_PLL0_BASE                 0x0000u
#define CAMCC_PLL1_BASE                 0x1000u
#define CAMCC_PLL2_BASE                 0x2000u
#define CAMCC_TPLL_MODE                 0x000u
#define CAMCC_TPLL_OPMODE               0x004u
#define CAMCC_TPLL_STATUS               0x00cu
#define CAMCC_TPLL_L_VAL                0x010u
#define CAMCC_TPLL_ALPHA_VAL            0x014u
#define CAMCC_TPLL_USER_CTL             0x018u
#define CAMCC_TPLL_USER_CTL_U           0x01cu
#define CAMCC_TPLL_CONFIG_CTL           0x020u
#define CAMCC_TPLL_CONFIG_CTL_U         0x024u
#define CAMCC_TPLL_CONFIG_CTL_U1        0x028u
#define CAMCC_TPLL_TEST_CTL             0x02cu
#define CAMCC_TPLL_TEST_CTL_U           0x030u
#define CAMCC_TPLL_OUTCTRL              (1u << 0)
#define CAMCC_TPLL_RESET_N              (1u << 2)
#define CAMCC_TPLL_LOCK_DET             (1u << 31)
#define CAMCC_TPLL_OUT_MASK             0x07u

#define CAMCC_XO_RCGR                   0x11364u
#define CAMCC_SLOW_AHB_RCGR             0x10100u
#define CAMCC_FAST_AHB_RCGR             0x100dcu
#define CAMCC_CAMNOC_AXI_RCGR           0x112e8u

#define CAMCC_CBCR_CAM_TOP_AHB          0x113acu
#define CAMCC_CBCR_CAM_TOP_FAST_AHB     0x1139cu
#define CAMCC_CBCR_CORE_AHB             0x11360u
#define CAMCC_CBCR_QDSS_DEBUG_XO        0x11348u
#define CAMCC_CBCR_CAMNOC_DCD_XO        0x11320u
#define CAMCC_CBCR_CAMNOC_XO            0x11324u
#define CAMCC_CBCR_CAMNOC_RT_AXI        0x11300u
#define CAMCC_CBCR_CAMNOC_NRT_AXI       0x11310u

#ifndef HAKIOS_CAMCC_HOST_TEST
static LCK_GRP_DECLARE(hakios_camcc_lck_grp, "nx789j-camcc");
static LCK_MTX_DECLARE(hakios_camcc_lock, &hakios_camcc_lck_grp);
#define CAMCC_LOCK()            lck_mtx_lock(&hakios_camcc_lock)
#define CAMCC_UNLOCK()          lck_mtx_unlock(&hakios_camcc_lock)
#define CAMCC_MAP_GCC()         ml_io_map(GCC_PHYS, PROBE_GCC_SIZE)
#define CAMCC_MAP_CAMCC()       ml_io_map(PROBE_CAMCC_PHYS, PROBE_CAMCC_SIZE)
#define CAMCC_RD(a)             rd(a)
#define CAMCC_WR(a, v)          wr((a), (v))
#define CAMCC_US(n)             us(n)
#define CAMCC_SPIN_US(n)        s3_spin_us(n)
#define CAMCC_LOG(...)          say(__VA_ARGS__)
#endif

struct camcc_cbcr_entry {
	const char *name;
	uint32_t off;
	bool halt_skip;
	bool clear_hwcg;
};

struct camcc_rcg_entry {
	const char *name;
	uint32_t cmd_off;
	uint32_t cfg_val;
};

static const struct camcc_cbcr_entry camcc_shared_gcc_clks[5] = {
	{ "gcc_camera_ahb",          CAMCC_GCC_CAM_AHB_CBCR,      false, true  },
	{ "gcc_qmip_camera_rt_ahb",  CAMCC_GCC_QMIP_RT_AHB_CBCR,  false, true  },
	{ "gcc_qmip_camera_cmd_ahb", CAMCC_GCC_QMIP_CMD_AHB_CBCR, false, true  },
	{ "gcc_camera_hf_axi",       CAMCC_GCC_CAM_HF_AXI_CBCR,   true,  true  },
	{ "gcc_camera_xo",           CAMCC_GCC_CAM_XO_CBCR,       false, false },
};

static const struct camcc_rcg_entry camcc_shared_rcgs[4] = {
	{ "cam_cc_xo_src",            CAMCC_XO_RCGR,         0x000u },
	{ "cam_cc_slow_ahb_src",      CAMCC_SLOW_AHB_RCGR,   0x20eu },
	{ "cam_cc_fast_ahb_src",      CAMCC_FAST_AHB_RCGR,   0x203u },
	{ "cam_cc_camnoc_rt_axi_src", CAMCC_CAMNOC_AXI_RCGR, 0x202u },
};

static const struct camcc_cbcr_entry camcc_shared_top_clks[7] = {
	{ "cam_top_ahb",      CAMCC_CBCR_CAM_TOP_AHB,      false, true  },
	{ "cam_top_fast_ahb", CAMCC_CBCR_CAM_TOP_FAST_AHB, false, true  },
	{ "core_ahb",         CAMCC_CBCR_CORE_AHB,         true,  false },
	{ "qdss_debug_xo",    CAMCC_CBCR_QDSS_DEBUG_XO,    false, true  },
	{ "camnoc_dcd_xo",    CAMCC_CBCR_CAMNOC_DCD_XO,    false, true  },
	{ "camnoc_xo",        CAMCC_CBCR_CAMNOC_XO,        false, true  },
	{ "camnoc_rt_axi",    CAMCC_CBCR_CAMNOC_RT_AXI,    false, true  },
};

static vm_offset_t camcc_coord_gcc_va;
static vm_offset_t camcc_coord_cc_va;
static uint32_t camcc_cam_refs;         /* live / stage2 / stage3 / stage3b top refs */
static uint32_t camcc_sp_refs;          /* Spectra top refs */
static uint32_t camcc_nrt_refs;         /* Spectra + transient QoS NRT/SF refs */
static bool camcc_top_hw_on;
static bool camcc_nrt_hw_on;

/* Atomic mirrors for lockless reboot/panic quiesce & read-only sysctl */
static volatile uint32_t camcc_cam_refs_atomic;
static volatile uint32_t camcc_sp_refs_atomic;
static volatile uint32_t camcc_nrt_refs_atomic;
static volatile uint32_t camcc_top_hw_atomic;
static volatile uint32_t camcc_nrt_hw_atomic;

static inline void
camcc_wait_us(uint32_t n, bool lockless)
{
	if (lockless) {
		CAMCC_SPIN_US(n);
	} else {
		CAMCC_US(n);
	}
}

static void
camcc_sync_mirrors_locked(void)
{
	__atomic_store_n(&camcc_cam_refs_atomic, camcc_cam_refs, __ATOMIC_RELEASE);
	__atomic_store_n(&camcc_sp_refs_atomic, camcc_sp_refs, __ATOMIC_RELEASE);
	__atomic_store_n(&camcc_nrt_refs_atomic, camcc_nrt_refs, __ATOMIC_RELEASE);
	__atomic_store_n(&camcc_top_hw_atomic, camcc_top_hw_on ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&camcc_nrt_hw_atomic, camcc_nrt_hw_on ? 1u : 0u, __ATOMIC_RELEASE);
#ifndef HAKIOS_CAMCC_HOST_TEST
	if (camcc_coord_gcc_va != 0) {
		s2_gcc_va = camcc_coord_gcc_va;
	}
	if (camcc_coord_cc_va != 0) {
		s2_camcc_va = camcc_coord_cc_va;
	}
	if (camcc_top_hw_on) {
		s2_gdsc_ok = 1u;
	}
#endif
}

static bool
camcc_cbcr_enable_one(vm_offset_t base, uint32_t off, bool halt_skip, bool clear_hwcg, const char *name)
{
	uint32_t before = CAMCC_RD(base + off);
	if (before == UINT32_MAX) {
		CAMCC_LOG("camcc: CBCR %s(%#x) invalid read\n", name, off);
		return false;
	}
	uint32_t target = before | 1u;
	if (clear_hwcg && halt_skip) {
		target &= ~2u;
	}
	CAMCC_WR(base + off, target);
	if (halt_skip) {
		CAMCC_US(20);
		return true;
	}
	for (uint32_t t = 0; t < 400u; t++) {
		uint32_t v = CAMCC_RD(base + off);
		if ((v & (1u << 31)) == 0 || ((v >> 28) & 7u) == 2u) {
			return true;
		}
		CAMCC_US(5);
	}
	if (clear_hwcg && (before & 2u) != 0) {
		CAMCC_WR(base + off, (before | 1u) & ~2u);
		for (uint32_t t = 0; t < 400u; t++) {
			uint32_t v = CAMCC_RD(base + off);
			if ((v & (1u << 31)) == 0 || ((v >> 28) & 7u) == 2u) {
				return true;
			}
			CAMCC_US(5);
		}
	}
	CAMCC_LOG("camcc: CBCR %s(%#x) HALTED (%#x -> %#x)\n", name, off, before, CAMCC_RD(base + off));
	return false;
}

static void
camcc_cbcr_disable_one(vm_offset_t base, uint32_t off, bool halt_skip, bool lockless)
{
	if (base == 0) {
		return;
	}
	uint32_t v = CAMCC_RD(base + off);
	if (v == UINT32_MAX) {
		return;
	}
	CAMCC_WR(base + off, v & ~1u);
	if (halt_skip) {
		camcc_wait_us(20u, lockless);
		return;
	}
	for (uint32_t t = 0; t < 100u; t++) {
		if ((CAMCC_RD(base + off) & (1u << 31)) != 0) {
			return;
		}
		camcc_wait_us(5u, lockless);
	}
}

static bool
camcc_rcg_set_one(vm_offset_t cc, uint32_t cmd_off, uint32_t cfg_val, const char *name)
{
	uint32_t cmd = CAMCC_RD(cc + cmd_off);
	uint32_t orig = CAMCC_RD(cc + cmd_off + 4u);
	uint32_t next = (orig & ~0x371fu) | cfg_val;

	if ((orig & 0x371fu) == cfg_val && (cmd & 2u) != 0 && (cmd & (1u << 31)) == 0) {
		return true;
	}
	CAMCC_WR(cc + cmd_off, cmd | 2u); /* ROOT_EN */
	CAMCC_WR(cc + cmd_off + 4u, next);
	CAMCC_WR(cc + cmd_off, CAMCC_RD(cc + cmd_off) | 1u); /* UPDATE */
	for (uint32_t t = 0; t < 200u; t++) {
		if ((CAMCC_RD(cc + cmd_off) & 1u) == 0) {
			return true;
		}
		CAMCC_US(5);
	}
	CAMCC_LOG("camcc: RCG %s(%#x) update timeout (cmd=%#x cfg=%#x)\n",
	    name, cmd_off, CAMCC_RD(cc + cmd_off), CAMCC_RD(cc + cmd_off + 4u));
	return false;
}

static void
camcc_rcg_park_one(vm_offset_t cc, uint32_t cmd_off, bool lockless)
{
	if (cc == 0) {
		return;
	}
	uint32_t cmd = CAMCC_RD(cc + cmd_off);
	uint32_t cfg = CAMCC_RD(cc + cmd_off + 4u);
	if (cmd == UINT32_MAX || cfg == UINT32_MAX) {
		return;
	}
	if ((cfg & 0x371fu) != 0u) {
		if ((cmd & 2u) == 0) {
			CAMCC_WR(cc + cmd_off, cmd | 2u); /* brief ROOT_EN so UPDATE drains */
		}
		CAMCC_WR(cc + cmd_off + 4u, cfg & ~0x371fu); /* park to safe BI_TCXO (src=0, div=0) */
		CAMCC_WR(cc + cmd_off, CAMCC_RD(cc + cmd_off) | 1u); /* UPDATE */
		for (uint32_t t = 0; t < 200u; t++) {
			if ((CAMCC_RD(cc + cmd_off) & 1u) == 0) {
				break;
			}
			camcc_wait_us(5u, lockless);
		}
	}
	CAMCC_WR(cc + cmd_off, CAMCC_RD(cc + cmd_off) & ~2u); /* clear ROOT_EN */
}

static bool
camcc_pll0_up_one(vm_offset_t cc)
{
	uint32_t mode = CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE);
	uint32_t op = CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_OPMODE);

	if ((op & 1u) != 0 && (mode & CAMCC_TPLL_OUTCTRL) != 0 && (mode & CAMCC_TPLL_LOCK_DET) != 0) {
		return true;
	}
	/* Linux camcc-sm8750.c cam_cc_pll0_config (1200 MHz Main / 600 Even / 400 Odd) */
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_L_VAL, 0x0044003eu);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_ALPHA_VAL, 0x00008000u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_CONFIG_CTL, 0x19660387u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_CONFIG_CTL_U, 0x098060a0u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_CONFIG_CTL_U1, 0xb416cb20u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_USER_CTL, 0x00008400u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_USER_CTL_U, 0x00000002u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_TEST_CTL, 0u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_TEST_CTL_U, 0u);

	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE,
	    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE) & ~CAMCC_TPLL_OUTCTRL);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_OPMODE, 0u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE,
	    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE) | CAMCC_TPLL_RESET_N);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_OPMODE, 1u);

	for (uint32_t i = 0; i < 400u; i++) {
		if ((CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE) & CAMCC_TPLL_LOCK_DET) != 0) {
			CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_USER_CTL,
			    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_USER_CTL) | CAMCC_TPLL_OUT_MASK);
			CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE,
			    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE) | CAMCC_TPLL_OUTCTRL);
			CAMCC_LOG("camcc: PLL0 locked @ 1200/600/400 MHz (mode=%#x uctl=%#x)\n",
			    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE),
			    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_USER_CTL));
			return true;
		}
		CAMCC_US(10);
	}
	CAMCC_LOG("camcc: PLL0 LOCK TIMEOUT (mode=%#x op=%#x st=%#x)\n",
	    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE),
	    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_OPMODE),
	    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_STATUS));
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_OPMODE, 0u);
	CAMCC_WR(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE,
	    CAMCC_RD(cc + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE) & ~CAMCC_TPLL_RESET_N);
	return false;
}

static void
camcc_taycan_pll_down_one(vm_offset_t cc, uint32_t base)
{
	if (cc == 0) {
		return;
	}
	uint32_t mode = CAMCC_RD(cc + base + CAMCC_TPLL_MODE);
	if (mode == UINT32_MAX) {
		return;
	}
	/* Strict Taycan ELU reverse order: OUTCTRL=0 -> OUT_MASK=0 -> OPMODE=0 -> RESET_N=0 */
	CAMCC_WR(cc + base + CAMCC_TPLL_MODE, mode & ~CAMCC_TPLL_OUTCTRL);
	CAMCC_WR(cc + base + CAMCC_TPLL_USER_CTL,
	    CAMCC_RD(cc + base + CAMCC_TPLL_USER_CTL) & ~CAMCC_TPLL_OUT_MASK);
	CAMCC_WR(cc + base + CAMCC_TPLL_OPMODE, 0u);
	CAMCC_WR(cc + base + CAMCC_TPLL_MODE,
	    CAMCC_RD(cc + base + CAMCC_TPLL_MODE) & ~CAMCC_TPLL_RESET_N);
}

static bool
camcc_gdsc_on_one(vm_offset_t cc)
{
	uint32_t v = CAMCC_RD(cc + CAMCC_TITAN_TOP_GDSCR);
	uint32_t cfg = CAMCC_RD(cc + CAMCC_TITAN_TOP_CFG_GDSCR);
	if (v == UINT32_MAX || cfg == UINT32_MAX) {
		CAMCC_LOG("camcc: titan_top_gdsc bad read (%#x/%#x)\n", v, cfg);
		return false;
	}
	if ((cfg & (1u << 16)) != 0 && (v & 3u) == 0) {
		return true;
	}
	/* Clear SW_COLLAPSE (bit 0) and HW_CONTROL (bit 1) */
	CAMCC_WR(cc + CAMCC_TITAN_TOP_GDSCR, v & ~3u);
	for (uint32_t i = 0; i < 1000u; i++) {
		v = CAMCC_RD(cc + CAMCC_TITAN_TOP_GDSCR);
		cfg = CAMCC_RD(cc + CAMCC_TITAN_TOP_CFG_GDSCR);
		if (cfg != UINT32_MAX && (cfg & (1u << 16)) != 0 && (v & 1u) == 0) {
			CAMCC_LOG("camcc: titan_top_gdsc ON (gdscr=%#x cfg=%#x)\n", v, cfg);
			return true;
		}
		CAMCC_US(10);
	}
	CAMCC_LOG("camcc: titan_top_gdsc failed to power on (gdscr=%#x cfg=%#x)\n", v, cfg);
	return false;
}

static void
camcc_gdsc_collapse_one(vm_offset_t cc, bool lockless)
{
	if (cc == 0) {
		return;
	}
	uint32_t v = CAMCC_RD(cc + CAMCC_TITAN_TOP_GDSCR);
	if (v == UINT32_MAX) {
		return;
	}
	/* Clear HW_CONTROL (bit 1), assert SW_COLLAPSE (bit 0), poll CFG_GDSCR bit 16 == 0 */
	CAMCC_WR(cc + CAMCC_TITAN_TOP_GDSCR, (v & ~2u) | 1u);
	for (uint32_t i = 0; i < 500u; i++) {
		if ((CAMCC_RD(cc + CAMCC_TITAN_TOP_CFG_GDSCR) & (1u << 16)) == 0) {
			break;
		}
		camcc_wait_us(10u, lockless);
	}
	CAMCC_LOG("camcc: titan_top_gdsc collapsed (gdscr=%#x cfg=%#x)\n",
	    CAMCC_RD(cc + CAMCC_TITAN_TOP_GDSCR),
	    CAMCC_RD(cc + CAMCC_TITAN_TOP_CFG_GDSCR));
}

static bool
camcc_nrt_hw_up_locked(void)
{
	if (camcc_nrt_hw_on) {
		return true;
	}
	if (camcc_coord_gcc_va == 0 || camcc_coord_cc_va == 0 || !camcc_top_hw_on) {
		return false;
	}
	if (!camcc_cbcr_enable_one(camcc_coord_gcc_va, CAMCC_GCC_QMIP_NRT_AHB_CBCR, false, true, "gcc_qmip_nrt") ||
	    !camcc_cbcr_enable_one(camcc_coord_gcc_va, CAMCC_GCC_CAM_SF_AXI_CBCR, true, true, "gcc_sf_axi") ||
	    !camcc_cbcr_enable_one(camcc_coord_cc_va, CAMCC_CBCR_CAMNOC_NRT_AXI, false, true, "camnoc_nrt_axi")) {
		camcc_cbcr_disable_one(camcc_coord_cc_va, CAMCC_CBCR_CAMNOC_NRT_AXI, false, false);
		camcc_cbcr_disable_one(camcc_coord_gcc_va, CAMCC_GCC_CAM_SF_AXI_CBCR, true, false);
		camcc_cbcr_disable_one(camcc_coord_gcc_va, CAMCC_GCC_QMIP_NRT_AHB_CBCR, false, false);
		return false;
	}
	camcc_nrt_hw_on = true;
	return true;
}

static void
camcc_nrt_hw_down_locked(bool lockless)
{
	if (camcc_coord_cc_va != 0 && camcc_coord_gcc_va != 0 &&
	    (CAMCC_RD(camcc_coord_gcc_va + CAMCC_GCC_CAM_AHB_CBCR) & (1u << 31)) == 0) {
		camcc_cbcr_disable_one(camcc_coord_cc_va, CAMCC_CBCR_CAMNOC_NRT_AXI, false, lockless);
	}
	if (camcc_coord_gcc_va != 0) {
		camcc_cbcr_disable_one(camcc_coord_gcc_va, CAMCC_GCC_CAM_SF_AXI_CBCR, true, lockless);
		camcc_cbcr_disable_one(camcc_coord_gcc_va, CAMCC_GCC_QMIP_NRT_AHB_CBCR, false, lockless);
	}
	camcc_nrt_hw_on = false;
}

static void
camcc_top_hw_down_locked(bool lockless)
{
	vm_offset_t gcc = camcc_coord_gcc_va;
	vm_offset_t cc = camcc_coord_cc_va;

	if (camcc_borrowed_top_on) {
		CAMCC_LOG("camcc: releasing borrowed titan_top_gdsc (leaving ON for camera)\n");
		camcc_borrowed_top_on = false;
		camcc_nrt_hw_on = false;
		camcc_top_hw_on = false;
		return;
	}
	if (cc != 0 && gcc != 0 && (CAMCC_RD(gcc + CAMCC_GCC_CAM_AHB_CBCR) & (1u << 31)) == 0) {
		/* 1. Ensure all 8 top/CAMNOC CBCRs (including camnoc_nrt_axi & camnoc_xo) are gated */
		camcc_cbcr_disable_one(cc, CAMCC_CBCR_CAMNOC_NRT_AXI, false, lockless);
		for (int i = (int)(sizeof(camcc_shared_top_clks) / sizeof(camcc_shared_top_clks[0])) - 1; i >= 0; i--) {
			camcc_cbcr_disable_one(cc, camcc_shared_top_clks[i].off,
			    camcc_shared_top_clks[i].halt_skip, lockless);
		}
		/* 2. Park all 4 shared RCGs back to XO and clear ROOT_EN */
		for (int i = (int)(sizeof(camcc_shared_rcgs) / sizeof(camcc_shared_rcgs[0])) - 1; i >= 0; i--) {
			camcc_rcg_park_one(cc, camcc_shared_rcgs[i].cmd_off, lockless);
		}
		/* 3. Power down PLL0 (and guard-check PLL1/PLL2 are off before collapsing titan_top_gdsc) */
		camcc_taycan_pll_down_one(cc, CAMCC_PLL0_BASE);
		/* 4. Collapse titan_top_gdsc and poll CFG_GDSCR bit 16 == 0 */
		camcc_gdsc_collapse_one(cc, lockless);
	}
	/* 5. Gate all 7 shared GCC camera branches in reverse order */
	if (gcc != 0) {
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_CAM_XO_CBCR, false, lockless);
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_CAM_SF_AXI_CBCR, true, lockless);
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_CAM_HF_AXI_CBCR, true, lockless);
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_QMIP_CMD_AHB_CBCR, false, lockless);
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_QMIP_RT_AHB_CBCR, false, lockless);
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_QMIP_NRT_AHB_CBCR, false, lockless);
		camcc_cbcr_disable_one(gcc, CAMCC_GCC_CAM_AHB_CBCR, false, lockless);
	}
	camcc_nrt_hw_on = false;
	camcc_top_hw_on = false;
}

static bool
camcc_top_hw_up_locked(void)
{
	if (camcc_top_hw_on) {
		return true;
	}
	if (camcc_coord_gcc_va == 0) {
		camcc_coord_gcc_va = CAMCC_MAP_GCC();
	}
	if (camcc_coord_cc_va == 0) {
		camcc_coord_cc_va = CAMCC_MAP_CAMCC();
	}
	if (camcc_coord_gcc_va == 0 || camcc_coord_cc_va == 0) {
		CAMCC_LOG("camcc: MMIO map failed gcc=%u camcc=%u\n",
		    (unsigned)(camcc_coord_gcc_va != 0), (unsigned)(camcc_coord_cc_va != 0));
		return false;
	}

	/* Safety: if annibale_camera already brought up titan_top_gdsc + PLL0, borrow without resetting. */
	if ((CAMCC_RD(camcc_coord_gcc_va + CAMCC_GCC_CAM_AHB_CBCR) & (1u << 31)) == 0 &&
	    (CAMCC_RD(camcc_coord_cc_va + CAMCC_TITAN_TOP_CFG_GDSCR) & (1u << 16)) != 0 &&
	    (CAMCC_RD(camcc_coord_cc_va + CAMCC_PLL0_BASE + CAMCC_TPLL_MODE) & CAMCC_TPLL_LOCK_DET) != 0) {
		CAMCC_LOG("camcc: borrowing already-active titan_top_gdsc + PLL0\n");
		camcc_borrowed_top_on = true;
		camcc_top_hw_on = true;
		return true;
	}
	camcc_borrowed_top_on = false;
	/* 1. Shared GCC camera branches */
	for (uint32_t i = 0; i < (uint32_t)(sizeof(camcc_shared_gcc_clks) / sizeof(camcc_shared_gcc_clks[0])); i++) {
		if (!camcc_cbcr_enable_one(camcc_coord_gcc_va, camcc_shared_gcc_clks[i].off,
		    camcc_shared_gcc_clks[i].halt_skip, camcc_shared_gcc_clks[i].clear_hwcg,
		    camcc_shared_gcc_clks[i].name)) {
			goto fail;
		}
	}
	/* 2. titan_top_gdsc */
	if (!camcc_gdsc_on_one(camcc_coord_cc_va)) {
		goto fail;
	}
	/* 3. CAMCC PLL0 (1200/600/400 MHz) */
	if (!camcc_pll0_up_one(camcc_coord_cc_va)) {
		goto fail;
	}
	/* 4. 4 shared CAMCC RCGs */
	for (uint32_t i = 0; i < (uint32_t)(sizeof(camcc_shared_rcgs) / sizeof(camcc_shared_rcgs[0])); i++) {
		if (!camcc_rcg_set_one(camcc_coord_cc_va, camcc_shared_rcgs[i].cmd_off,
		    camcc_shared_rcgs[i].cfg_val, camcc_shared_rcgs[i].name)) {
			goto fail;
		}
	}
	/* 5. 7 shared top/RT/XO CAMCC CBCRs (including camnoc_xo 0x11324) */
	for (uint32_t i = 0; i < (uint32_t)(sizeof(camcc_shared_top_clks) / sizeof(camcc_shared_top_clks[0])); i++) {
		if (!camcc_cbcr_enable_one(camcc_coord_cc_va, camcc_shared_top_clks[i].off,
		    camcc_shared_top_clks[i].halt_skip, camcc_shared_top_clks[i].clear_hwcg,
		    camcc_shared_top_clks[i].name)) {
			goto fail;
		}
	}

	camcc_top_hw_on = true;
	return true;

fail:
	camcc_top_hw_down_locked(false);
	return false;
}


bool
hakios_camcc_top_get(vm_offset_t *gcc_out, vm_offset_t *camcc_out)
{
	CAMCC_LOCK();
	if ((camcc_cam_refs + camcc_sp_refs) == 0u) {
		if (!camcc_top_hw_up_locked()) {
			camcc_sync_mirrors_locked();
			CAMCC_UNLOCK();
			return false;
		}
	}
	camcc_cam_refs++;
	camcc_sync_mirrors_locked();
	if (gcc_out != NULL) {
		*gcc_out = camcc_coord_gcc_va;
	}
	if (camcc_out != NULL) {
		*camcc_out = camcc_coord_cc_va;
	}
	CAMCC_UNLOCK();
	return true;
}

void
hakios_camcc_top_put(void)
{
	CAMCC_LOCK();
	if (camcc_cam_refs == 0u) {
		CAMCC_UNLOCK();
		return;
	}
	camcc_cam_refs--;
	if ((camcc_cam_refs + camcc_sp_refs) == 0u) {
		if (camcc_nrt_hw_on && camcc_nrt_refs == 0u) {
			camcc_nrt_hw_down_locked(false);
		}
		camcc_top_hw_down_locked(false);
	}
	camcc_sync_mirrors_locked();
	CAMCC_UNLOCK();
}

static bool
hakios_camcc_nrt_get(void)
{
	CAMCC_LOCK();
	if (!camcc_top_hw_on || (camcc_cam_refs + camcc_sp_refs) == 0u) {
		CAMCC_UNLOCK();
		return false;
	}
	if (camcc_nrt_refs == 0u) {
		if (!camcc_nrt_hw_up_locked()) {
			camcc_sync_mirrors_locked();
			CAMCC_UNLOCK();
			return false;
		}
	}
	camcc_nrt_refs++;
	camcc_sync_mirrors_locked();
	CAMCC_UNLOCK();
	return true;
}

static void
hakios_camcc_nrt_put(void)
{
	CAMCC_LOCK();
	if (camcc_nrt_refs == 0u) {
		CAMCC_UNLOCK();
		return;
	}
	camcc_nrt_refs--;
	if (camcc_nrt_refs == 0u && camcc_nrt_hw_on) {
		camcc_nrt_hw_down_locked(false);
	}
	camcc_sync_mirrors_locked();
	CAMCC_UNLOCK();
}

bool
hakios_camcc_spectra_get(vm_offset_t *gcc_out, vm_offset_t *camcc_out)
{
	CAMCC_LOCK();
	bool brought_top = false;
	if ((camcc_cam_refs + camcc_sp_refs) == 0u) {
		if (!camcc_top_hw_up_locked()) {
			camcc_sync_mirrors_locked();
			CAMCC_UNLOCK();
			return false;
		}
		brought_top = true;
	}
	if (camcc_nrt_refs == 0u) {
		if (!camcc_nrt_hw_up_locked()) {
			if (brought_top) {
				camcc_top_hw_down_locked(false);
			}
			camcc_sync_mirrors_locked();
			CAMCC_UNLOCK();
			return false;
		}
	}
	camcc_sp_refs++;
	camcc_nrt_refs++;
	camcc_sync_mirrors_locked();
	if (gcc_out != NULL) {
		*gcc_out = camcc_coord_gcc_va;
	}
	if (camcc_out != NULL) {
		*camcc_out = camcc_coord_cc_va;
	}
	CAMCC_UNLOCK();
	return true;
}

void
hakios_camcc_spectra_put(void)
{
	CAMCC_LOCK();
	if (camcc_sp_refs == 0u) {
		CAMCC_UNLOCK();
		return;
	}
	camcc_sp_refs--;
	if (camcc_nrt_refs > 0u) {
		camcc_nrt_refs--;
	}
	if (camcc_nrt_refs == 0u && camcc_nrt_hw_on) {
		camcc_nrt_hw_down_locked(false);
	}
	if ((camcc_cam_refs + camcc_sp_refs) == 0u) {
		camcc_top_hw_down_locked(false);
	}
	camcc_sync_mirrors_locked();
	CAMCC_UNLOCK();
}

void
hakios_camcc_quiesce_release_lockless(bool is_spectra)
{
	/* Lockless single-CPU IRQ-off reboot/panic path: no mutexes, spin-only waits. */
	if (is_spectra) {
		__atomic_store_n(&camcc_sp_refs_atomic, 0u, __ATOMIC_RELEASE);
		__atomic_store_n(&camcc_nrt_refs_atomic, 0u, __ATOMIC_RELEASE);
		camcc_sp_refs = 0u;
		camcc_nrt_refs = 0u;
		if (__atomic_exchange_n(&camcc_nrt_hw_atomic, 0u, __ATOMIC_ACQ_REL) != 0u) {
			camcc_nrt_hw_down_locked(true);
		}
	} else {
		__atomic_store_n(&camcc_cam_refs_atomic, 0u, __ATOMIC_RELEASE);
		camcc_cam_refs = 0u;
	}

	uint32_t rem_cam = __atomic_load_n(&camcc_cam_refs_atomic, __ATOMIC_ACQUIRE);
	uint32_t rem_sp = __atomic_load_n(&camcc_sp_refs_atomic, __ATOMIC_ACQUIRE);
	if (rem_cam == 0u && rem_sp == 0u &&
	    __atomic_exchange_n(&camcc_top_hw_atomic, 0u, __ATOMIC_ACQ_REL) != 0u) {
		camcc_top_hw_down_locked(true);
	}
}

void
hakios_camcc_get_refcounts(uint32_t *top_refs_out, uint32_t *spectra_refs_out)
{
	uint32_t c = __atomic_load_n(&camcc_cam_refs_atomic, __ATOMIC_ACQUIRE);
	uint32_t s = __atomic_load_n(&camcc_sp_refs_atomic, __ATOMIC_ACQUIRE);
	if (top_refs_out != NULL) {
		*top_refs_out = c + s;
	}
	if (spectra_refs_out != NULL) {
		*spectra_refs_out = s;
	}
}
