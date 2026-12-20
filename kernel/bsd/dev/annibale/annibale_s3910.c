/*
 * The touch screen of the OnePlus Ace 5 Pro (PKR110, "hummer", SM8750): a Synaptics
 * S3910 on the SPI bus of serial engine 4 ("qup1_se4"), published as the same
 * /dev/annibale-touch stream the K90 panel uses, so nothing above this file changes.
 *
 * hummer's spi4 cannot be driven the way annibale_goodix.c drives K90's spi2:
 *
 *   - the engine's FIFO interface is disabled in hardware (GENI_IF_DISABLE_RO bit 0
 *     reads 1) and the SE DMA block at +0x2000 is program RAM that takes a synchronous
 *     external abort on every access, so the only data path left is the GPI/GSI engine
 *     at 0xa00000 - the vendor kernel goes through it too;
 *   - the panel's two rails (PM8550B LDO4 1.8 V and LDO16 3.104 V) have no enable GPIO,
 *     only RPMh votes, which this file casts through the K90 tree's shared cmd-db code;
 *   - GPLL0 never locks on this part, so the serial engine is clocked from the always-on
 *     TCXO reference (DFS level 0, 19.2 MHz) instead of a PLL, which caps the bus at
 *     9.6 MHz; the panel's TouchComm exchange is a few dozen bytes per frame and does
 *     not need more.
 *
 * Verified against the reference driver in /root/refs/UniXNU-hummer-main/package:
 * HummerTouchBoard.h (board facts), HummerGsi.c (GPI register map and TRE layout),
 * HummerTouchProbe.cpp (S3910 TouchComm sequence). Every constant below states which
 * of them it comes from.
 *
 * Enable with boot-arg touchscreen=3 (1 and 2 belong to the K90 panel).
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <pexpert/pexpert.h>
#include <sys/systm.h>
#include <sys/annibale_input.h>
#include <sys/annibale_rpmh.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t kvtophys(vm_offset_t virt);
extern kern_return_t thread_terminate(thread_t thread);
extern kern_return_t kernel_thread_start_priority(thread_continue_t continuation, void *parameter, integer_t priority, thread_t *new_thread);
extern void loader_log_line(const char *line);
extern bool disable_serial_output;
extern bool disable_kprintf_output;

static int s3_say(const char *format, ...) __printflike(1, 2);
static int
s3_say(const char *format, ...)
{
	char line[400];
	va_list list;
	va_start(list, format);
	vsnprintf(line, sizeof(line), format, list);
	va_end(list);
	loader_log_line(line);
	if (!disable_serial_output && !disable_kprintf_output) {
		printf("%s", line);
	}
	return 0;
}
#define printf s3_say

/* ---------------------------------------------------------------------------
 * Board facts (HummerTouchBoard.h).
 */

/* sm8750.dtsi: spi4 = geniqup@ac0000, engine reg 0xa90000 size 0x4000. */
#define S3_SE_PHYS              0x00a90000UL
#define S3_SE_SIZE              0x4000UL
#define S3_QUP_WRAPPER_PHYS     0x00ac0000UL
#define S3_QUP_WRAPPER_SIZE     0x2000UL

/* gpi_dma1 = dma-controller@a00000 size 0x60000, sm6350-compatible (ee_offset 0x10000). */
#define S3_GPI_PHYS             0x00a00000UL
#define S3_GPI_SIZE             0x60000UL
#define S3_GPI_EE_OFF           0x10000u
#define S3_GPI_SEID             4u              /* dmas = <&gpi_dma1 0 4 ...> <&gpi_dma1 1 4 ...> */

/* apps_smmu: the GPI and the QUP wrapper both sit behind it (streams 0xb6 / 0xa3). */
#define S3_SMMU_PHYS            0x15000000UL
#define S3_SMMU_SIZE            0x000d0000UL

/* gcc-sm8750 clock-controller@100000 (reg size 0x1f4200). */
#define S3_GCC_PHYS             0x00100000UL
#define S3_GCC_SIZE             0x001f4200UL
#define S3_GCC_GPLL0_ENABLE     0x00052020u     /* gcc_gpll0 enable_reg, BIT(0) */
#define S3_GCC_GPLL0_MODE       0x00000000u     /* PLL_MODE: BYPASSNL, RESET_N, OUTCTRL, LOCK_DET(31) */
#define S3_GCC_VOTE_ENABLE      0x00052008u     /* every QUPv3 wrap1 branch votes here */
#define S3_VOTE_WRAP1_CORE_2X   (1u << 18)
#define S3_VOTE_WRAP1_CORE      (1u << 19)
#define S3_VOTE_WRAP1_M_AHB     (1u << 20)
#define S3_VOTE_WRAP1_S_AHB     (1u << 21)
#define S3_VOTE_WRAP1_S4        (1u << 26)
#define S3_VOTE_ALL             (S3_VOTE_WRAP1_CORE_2X | S3_VOTE_WRAP1_CORE | \
                                 S3_VOTE_WRAP1_M_AHB | S3_VOTE_WRAP1_S_AHB | S3_VOTE_WRAP1_S4)
#define S3_HALT_CORE_2X         0x0002315cu
#define S3_HALT_CORE            0x00023148u
#define S3_HALT_M_AHB           0x00023140u
#define S3_HALT_S_AHB           0x00023144u
#define S3_HALT_S4              0x000183ccu
#define S3_CBCR_CLK_OFF         (1u << 31)
/* gcc_qupv3_wrap1_s4_clk_src: cmd_rcgr 0x183dc, clk-rcg2 layout. */
#define S3_S4_RCG               0x000183dcu
#define S3_RCG_CMD              0x0u
#define S3_RCG_CFG              0x4u
#define S3_RCG_DFSR_CMD         0x14u           /* bit0 DFS enable, bits 4:1 current level */
#define S3_RCG_PERF_CFG(l)      (0x1cu + 4u * (l))

/* TLMM pinctrl@f100000: ctl_reg 0x1000*gpio, io_reg +4, mux 2, pull 0, drv 6, oe 9, out 1, in 0. */
#define S3_TLMM_PHYS            0x0f100000UL
#define S3_TLMM_SIZE            0x102000UL
#define S3_GPIO_STRIDE          0x1000u
#define S3_PIN_MISO             48              /* qup-spi4-data-clk = "MISO, MOSI, CLK" */
#define S3_PIN_MOSI             49
#define S3_PIN_CLK              50
#define S3_PIN_CS               51              /* qup-spi4-cs */
#define S3_PIN_RESET            161             /* reset-gpios, ACTIVE_LOW */
#define S3_PIN_IRQ              162             /* interrupts = <162 LEVEL_LOW>, polled */
#define S3_FUNC_QUP1_SE4        1u              /* funcs[1] for all four pins in pinctrl-sm8750.c */
#define S3_DRIVE_6MA            2u              /* drive-strength 6: (mA/2)-1 */
#define S3_DRIVE_2MA            0u
#define S3_PIN_OE               (1u << 9)
#define S3_PIN_OUT              (1u << 1)
#define S3_PIN_IN               (1u << 0)

/* bringup dtsi touchscreen@0: spi-max-frequency 19 MHz, no cpha/cpol -> mode 0. */
#define S3_SPI_MODE             0u
#define S3_SPI_HZ               9600000u        /* TCXO 19.2 MHz / (2 * divider 1) */

/* The digitizer normalises X by 30480 and Y by 20320; publish in that space. */
#define S3_HID_X_MAX            65535u
#define S3_HID_Y_MAX            65535u

/* serial engine registers (geni-se.h, same offsets annibale_touch_bus_private.h uses). */
#define S3_GENI_FORCE_DEFAULT   0x020u
#define S3_GENI_OUTPUT_CTRL     0x024u
#define S3_GENI_CGC_CTRL        0x028u
#define S3_GENI_STATUS          0x040u
#define S3_GENI_SER_M_CLK_CFG   0x048u          /* bit0 enable, [15:4] divider */
#define S3_GENI_SER_S_CLK_CFG   0x04cu
#define S3_GENI_CLK_SEL         0x07cu          /* bits 2:0 DFS level */
#define S3_GENI_DMA_MODE_EN     0x258u
#define S3_GENI_M_IRQ_EN        0x614u
#define S3_GENI_M_IRQ_CLEAR     0x618u
#define S3_GENI_S_IRQ_CLEAR     0x648u
#define S3_GENI_M_CFG_0644      0x644u
#define S3_DMA_TX_IRQ_CLR       0xc44u
#define S3_DMA_RX_IRQ_CLR       0xd44u
#define S3_GSI_EVENT_EN         0xe18u
#define S3_SE_IRQ_EN            0xe1cu
#define S3_DMA_GENERAL_CFG      0xe30u
#define S3_M_IRQ_CMD_DONE       (1u << 0)
#define S3_M_IRQ_TX_FIFO_WM     (1u << 30)
#define S3_M_IRQ_RX_FIFO_WM     (1u << 26)
#define S3_M_IRQ_RX_FIFO_LAST   (1u << 27)
#define S3_SER_CLK_EN           (1u << 0)
#define S3_CLK_DIV_SHIFT        4
#define S3_CLK_DIV_MAX          0xfffu

/* ---------------------------------------------------------------------------
 * GPI/GSI engine (HummerGsi.c): channel and event rings, TREs, EE block.
 * Offsets are relative to the EE base; access subtracts ee_offset (0x10000).
 */

#define S3_CH_CNTXT(n, k)       (0x20000u + 0x4000u * (n) + 0x80u * (k))
#define S3_CH_QOS(n, k)         (0x2005Cu + 0x4000u * (n) + 0x80u * (k))
#define S3_CH_SCRATCH(n, k)     (0x20060u + 0x4000u * (n) + 0x80u * (k))
#define S3_CH_DB(n, k)          (0x22000u + 0x4000u * (n) + 0x8u * (k))
#define S3_CH_CMD(n)            (0x23008u + 0x4000u * (n))
#define S3_EE_STATUS(n)         (0x23000u + 0x4000u * (n))
#define S3_EE_SW_VERSION(n)     (0x23044u + 0x4000u * (n))
#define S3_EV_CNTXT(n)          (0x21000u + 0x4000u * (n))
#define S3_EV_DB(n)             (0x22100u + 0x4000u * (n))
#define S3_EV_CMD(n)            (0x23010u + 0x4000u * (n))
#define S3_TYPE_IRQ(n)          (0x23080u + 0x4000u * (n))
#define S3_TYPE_IRQ_MSK(n)      (0x23088u + 0x4000u * (n))
#define S3_SRC_CH_IRQ(n)        (0x23090u + 0x4000u * (n))
#define S3_SRC_EV_CH_IRQ(n)     (0x23094u + 0x4000u * (n))
#define S3_SRC_CH_IRQ_MSK(n)    (0x23098u + 0x4000u * (n))
#define S3_SRC_EV_CH_IRQ_MSK(n) (0x2309cu + 0x4000u * (n))
#define S3_SRC_CH_IRQ_CLR(n)    (0x230A0u + 0x4000u * (n))
#define S3_SRC_EV_CH_IRQ_CLR(n) (0x230A4u + 0x4000u * (n))
#define S3_SRC_IEOB_IRQ_MSK(n)  (0x230B8u + 0x4000u * (n))
#define S3_SRC_IEOB_IRQ_CLR(n)  (0x230C0u + 0x4000u * (n))
#define S3_GLOB_IRQ_STTS(n)     (0x23100u + 0x4000u * (n))
#define S3_GLOB_IRQ_EN(n)       (0x23108u + 0x4000u * (n))
#define S3_GPII_IRQ_EN(n)       (0x23120u + 0x4000u * (n))
#define S3_INTSET(n)            (0x23180u + 0x4000u * (n))
#define S3_MSI_BASE_LSB(n)      (0x23188u + 0x4000u * (n))
#define S3_MSI_BASE_MSB(n)      (0x2318Cu + 0x4000u * (n))
#define S3_GPII_SCRATCH_0(n)    (0x23400u + 0x4000u * (n))
#define S3_GPII_SCRATCH_1(n)    (0x23404u + 0x4000u * (n))
#define S3_ERRL(n)              (0x23200u + 0x4000u * (n))

/* channel/event context sub-offsets. */
#define S3_C_CONFIG             0x00u
#define S3_C_R_LENGTH           0x04u
#define S3_C_RING_BASE_LSB      0x08u
#define S3_C_RING_BASE_MSB      0x0cu
#define S3_C_RING_RP_LSB        0x10u
#define S3_C_RING_RP_MSB        0x14u
#define S3_C_RING_INT_MOD       0x20u
#define S3_C_RING_MSI_LSB       0x28u
#define S3_C_RING_MSI_MSB       0x2cu
#define S3_C_RING_RP_UPDATE_LSB 0x30u
#define S3_C_RING_RP_UPDATE_MSB 0x34u

#define S3_C0_EL_SIZE(bytes)    (((uint32_t)(bytes) & 0xffu) << 24)
#define S3_C0_DIR_OUT           (1u << 3)
#define S3_C0_PROTO_GPI         0x2u
#define S3_C0_SE_PROTO_SPI      1u
#define S3_C0_CHSTATE(v)        (((v) >> 20) & 0xfu)
#define S3_C0_CHSTATE_MASK      (0xfu << 20)
#define S3_EV_C0_INTTYPE_IRQ    (1u << 16)
#define S3_EV_C0_CHTYPE_GPI_EV  0x2u
#define S3_ST_ALLOCATED         1u
#define S3_ST_STARTED           2u
#define S3_ST_ERROR             0xfu
#define S3_CH_ALLOCATE          0u
#define S3_CH_START             1u
#define S3_CH_STOP              2u
#define S3_CH_RESET             9u

#define S3_TRE_BYTES            16u
#define S3_TRE_TYPE_SHIFT       16
#define S3_TRE_TYPE_DMA         0x10u
#define S3_TRE_TYPE_GO          0x20u
#define S3_TRE_TYPE_CONFIG0     0x22u
#define S3_TRE_CHAIN            1u
#define S3_TRE_IEOT             (1u << 9)
#define S3_TRE_LINK             (1u << 11)
#define S3_SPI_CMD_DUPLEX       3u
#define S3_EV_XFER_COMPLETE     0x22u
#define S3_TCE_UNEXP_ERR        16u

#define S3_EV_ELEMS             128u
#define S3_EV_BYTES             (S3_EV_ELEMS * S3_TRE_BYTES)
#define S3_CH_ELEMS             64u
#define S3_TX_BYTES             (S3_CH_ELEMS * S3_TRE_BYTES)
#define S3_RX_BYTES             (S3_CH_ELEMS * S3_TRE_BYTES)
#define S3_RING_BYTES           (S3_EV_BYTES + S3_TX_BYTES + S3_RX_BYTES)
#define S3_DMA_BYTES            16384u          /* 8192 B TX + 8192 B RX, fits 4099 B TCM frame */

#define S3_GPI_STREAM_ID        0x00b6u
#define S3_QUP_STREAM_ID        0x00a3u
#define S3_SMMU_SMR(i)          (0x800u + 4u * (i))
#define S3_SMMU_S2CR(i)         (0xc00u + 4u * (i))

#define S3_POLL_TRIES           1000u           /* * 100 us = 100 ms per command */
#define S3_XFER_TRIES           400000u         /* * 1 us = 400 ms per transfer */

/* ---------------------------------------------------------------------------
 * S3910 TouchComm (synaptics-s3910.c, via HummerTouchProbe.cpp).
 */

#define S3_MAX_PAYLOAD          4096u
#define S3_MARKER               0xa5u
#define S3_PADDING              0x5au
#define S3_STATUS_OK            0x01u
#define S3_CONTINUED_READ       0x03u
#define S3_IDENTIFY             0x02u
#define S3_ENABLE_REPORT        0x05u
#define S3_DISABLE_REPORT       0x06u
#define S3_GET_APP_INFO         0x20u
#define S3_SET_DYNAMIC_CONFIG   0x24u
#define S3_GET_REPORT_CONFIG    0x25u
#define S3_SET_REPORT_CONFIG    0x26u
#define S3_EXIT_SLEEP           0x2du
#define S3_REPORT_IDENTIFY      0x10u
#define S3_REPORT_TOUCH         0x11u
#define S3_REPORT_HBP           0x23u
#define S3_CONFIG_LBP_HBP       0x11u

static const uint8_t s3_report_config[] = {
	0x18, 8,
	0x01,
	0x06, 8,
	0x07, 8,
	0x08, 16,
	0x09, 16,
	0x03,
	0x00,
};

/* ---------------------------------------------------------------------------
 * State.
 */

static volatile uint32_t *s3_se;
static volatile uint32_t *s3_gcc;
static volatile uint32_t *s3_tlmm;
static volatile uint32_t *s3_wrapper;

/* The divider and DFS level the serial clock was programmed with; the GPI DMA engine
 * has to build the same numbers into every CONFIG0 TRE it submits. */
static uint32_t s3_div = 1;
static uint32_t s3_level;

struct s3_gsi {
	uint8_t          *regs;         /* 0xa00000 */
	uint8_t          *rings;        /* event + TX + RX rings, contiguous, page aligned */
	uint64_t         rings_pa;
	uint8_t          *tx, *rx;      /* per-transfer DMA buffers, contiguous */
	uint64_t         tx_pa, rx_pa;
	unsigned         ev_wp, ev_rp, tx_wp, rx_wp;
	unsigned         gpii;
	bool             ready;
};

static struct s3_gsi s3g;

/* ---------------------------------------------------------------------------
 * Register access. The GPI block ignores reads that are not separated from the
 * previous write, so every access carries a full barrier, like the reference.
 */

static inline uint32_t
s3_rd(volatile uint32_t *p)
{
	uint32_t v = *p;

	__asm__ volatile("dsb sy" ::: "memory");
	return v;
}

static inline void
s3_wr(volatile uint32_t *p, uint32_t v)
{
	*p = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

static inline volatile uint32_t *
s3_gpi_at(uint32_t off)
{
	return (volatile uint32_t *)(s3g.regs + (off - S3_GPI_EE_OFF));
}

static inline uint32_t
s3_gpi_rd(uint32_t off)
{
	return s3_rd(s3_gpi_at(off));
}

static inline void
s3_gpi_wr(uint32_t off, uint32_t v)
{
	s3_wr(s3_gpi_at(off), v);
}

static inline uint32_t
s3_se_rd(uint32_t off)
{
	return s3_rd((volatile uint32_t *)((uintptr_t)s3_se + off));
}

static inline void
s3_se_wr(uint32_t off, uint32_t v)
{
	s3_wr((volatile uint32_t *)((uintptr_t)s3_se + off), v);
}

/* One microsecond of busy wait on the virtual counter: the engine needs tens of
 * microseconds between a command and its state change, and delay_for_interval's
 * timer programming costs more than the wait. */
static void
s3_wait_us(unsigned us)
{
	uint64_t freq, start = 0, now = 0, ticks;

	__asm__ volatile("isb\n\tmrs %0, cntfrq_el0" : "=r"(freq));
	__asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(start));
	ticks = (freq ? freq : 19200000ULL) * us / 1000000ULL + 1ULL;
	do {
		__asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
	} while (now - start < ticks);
}

static void
s3_sleep_ms(unsigned ms)
{
	delay_for_interval(ms, 1000000u);
}

/* 0 clean, 1 clean+invalidate, 2 invalidate: the rings and buffers are cached memory
 * the engine reaches by physical address. */
static void
s3_cache(void *p, size_t len, int op)
{
	uint64_t ctr;
	size_t line;
	uintptr_t a, end;

	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	line = 4u << ((ctr >> 16) & 15u);
	a = (uintptr_t)p & ~(uintptr_t)(line - 1u);
	end = (uintptr_t)p + len;
	for (; a < end; a += line) {
		if (op == 0) {
			__asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
		} else if (op == 1) {
			__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
		} else {
			__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
		}
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

/* ---------------------------------------------------------------------------
 * Pins.
 */

#define S3_TLMM_CTL(gpio) ((volatile uint32_t *)((uintptr_t)s3_tlmm + (gpio) * S3_GPIO_STRIDE))
#define S3_TLMM_IO(gpio)  ((volatile uint32_t *)((uintptr_t)s3_tlmm + (gpio) * S3_GPIO_STRIDE + 4u))

static uint32_t
s3_pin_cfg(unsigned func, unsigned drive)
{
	return ((func & 15u) << 2) | ((drive & 7u) << 6);
}

static void
s3_reset_line(bool high)
{
	s3_wr(S3_TLMM_IO(S3_PIN_RESET), high ? S3_PIN_OUT : 0u);
}

/* ---------------------------------------------------------------------------
 * Clocks: GPLL0 (only if it locks), the QUPv3 wrap1 branch votes, and the S4 RCG
 * pinned to DFS level 0 (TCXO 19.2 MHz) - GPLL0 does not lock on this board, so
 * level 0 is the only source that is always there.
 */

static bool
s3_branch_running(uint32_t cbcr)
{
	return !(cbcr & S3_CBCR_CLK_OFF) || (cbcr & 2u);
}

static bool
s3_clocks_on(void)
{
	uint32_t v;
	unsigned i;
	bool ok = false;

	/* GPLL0 is already running and S4 runs off TCXO DFS level 0; do not disturb GPLL0_MODE. */

	/* Vote the wrap1 branches, then wait for them to leave their halt state. Branches
	 * with hardware clock gating (bit 1) idle as CLK_OFF; only the others must clear it. */
	v = s3_rd(s3_gcc + S3_GCC_VOTE_ENABLE / 4);
	s3_wr(s3_gcc + S3_GCC_VOTE_ENABLE / 4, v | S3_VOTE_ALL);
	for (i = 0; i < 2000u && !ok; i++) {
		ok = s3_branch_running(s3_rd(s3_gcc + S3_HALT_M_AHB / 4)) &&
		    s3_branch_running(s3_rd(s3_gcc + S3_HALT_S_AHB / 4)) &&
		    !(s3_rd(s3_gcc + S3_HALT_CORE / 4) & S3_CBCR_CLK_OFF) &&
		    !(s3_rd(s3_gcc + S3_HALT_CORE_2X / 4) & S3_CBCR_CLK_OFF) &&
		    !(s3_rd(s3_gcc + S3_HALT_S4 / 4) & S3_CBCR_CLK_OFF);
		if (!ok) {
			s3_wait_us(10);
		}
	}
	if (!ok) {
		printf("s3910: QUPv3 wrap1 branches never left reset (vote=%08x s4=%08x)\n",
		    s3_rd(s3_gcc + S3_GCC_VOTE_ENABLE / 4), s3_rd(s3_gcc + S3_HALT_S4 / 4));
		return false;
	}

	/* The S4 RCG must run off DFS level 0: writing DFSR_CMD with the DFS bit and level
	 * 0 makes the TCXO-backed rate the active one whatever the RCG's CMD default is. */
	s3_wr(s3_gcc + (S3_S4_RCG + S3_RCG_DFSR_CMD) / 4, 1u);
	s3_wait_us(10);
	printf("s3910: clocks on (gpll0 mode=%08x s4 halt=%08x dfsr=%08x perf0=%08x)\n",
	    s3_rd(s3_gcc + S3_GCC_GPLL0_MODE / 4), s3_rd(s3_gcc + S3_HALT_S4 / 4),
	    s3_rd(s3_gcc + (S3_S4_RCG + S3_RCG_DFSR_CMD) / 4),
	    s3_rd(s3_gcc + (S3_S4_RCG + S3_RCG_PERF_CFG(0)) / 4));
	return true;
}

static void
s3_pins(void)
{
	unsigned i;
	const uint32_t cfg = s3_pin_cfg(S3_FUNC_QUP1_SE4, S3_DRIVE_6MA);

	for (i = 0; i < 4; i++) {
		s3_wr(S3_TLMM_CTL(S3_PIN_MISO + i), cfg);
	}
	/* Reset: plain GPIO output, physically high = released (ACTIVE_LOW). */
	s3_wr(S3_TLMM_CTL(S3_PIN_RESET), s3_pin_cfg(0, S3_DRIVE_2MA) | S3_PIN_OE);
	s3_reset_line(true);
	/* IRQ: input with a pull-up; the level says whether the part is powered. */
	s3_wr(S3_TLMM_CTL(S3_PIN_IRQ), s3_pin_cfg(0, S3_DRIVE_2MA) | 3u); /* pull-up */
	printf("s3910: pins (irq162=%08x reset161=%08x)\n",
	    s3_rd(S3_TLMM_IO(S3_PIN_IRQ)), s3_rd(S3_TLMM_IO(S3_PIN_RESET)));
}

/* The serial clock: the SE runs from DFS level 0 (19.2 MHz) with an even divider. */
static void
s3_serial_clock(void)
{
	uint32_t div = (19200000u + 2u * S3_SPI_HZ - 1u) / (2u * S3_SPI_HZ);

	if (div < 1u) {
		div = 1u;
	}
	if (div > S3_CLK_DIV_MAX) {
		div = S3_CLK_DIV_MAX;
	}
	s3_se_wr(S3_GENI_SER_M_CLK_CFG, S3_SER_CLK_EN | (div << S3_CLK_DIV_SHIFT));
	s3_se_wr(S3_GENI_SER_S_CLK_CFG, S3_SER_CLK_EN | (div << S3_CLK_DIV_SHIFT));
	s3_se_wr(S3_GENI_CLK_SEL, 0);
	s3_div = div;
	s3_level = 0;
	printf("s3910: serial clock divider %u (%u Hz), se info=%08x if_disable=%08x\n", div,
	    19200000u / (2u * div), s3_se_rd(0x68), s3_se_rd(0x64) & 1u);
}

/* geni_se_init() + geni_se_select_gpi_mode(), exactly the sequence the reference uses:
 * without OUTPUT_CTRL / FORCE_DEFAULT / CGC_CTRL the GPI runs a whole transfer to
 * completion (TREs consumed, event posted) while nothing appears on CLK/MOSI/CS. */
static void
s3_se_gpi_mode(void)
{
	uint32_t v;

	s3_se_wr(S3_GSI_EVENT_EN, 0);
	s3_se_wr(S3_GENI_S_IRQ_CLEAR, 0xffffffffu);
	s3_se_wr(S3_GENI_M_IRQ_CLEAR, 0xffffffffu);
	s3_se_wr(S3_DMA_TX_IRQ_CLR, 0xffffffffu);
	s3_se_wr(S3_DMA_RX_IRQ_CLR, 0xffffffffu);
	s3_se_wr(S3_GENI_CGC_CTRL, s3_se_rd(S3_GENI_CGC_CTRL) | 0x7fu);
	s3_se_wr(S3_DMA_GENERAL_CFG, s3_se_rd(S3_DMA_GENERAL_CFG) | 0xfu);
	s3_se_wr(S3_GENI_OUTPUT_CTRL, 0x7fu);
	s3_se_wr(S3_GENI_FORCE_DEFAULT, 1u);
	s3_se_wr(S3_SE_IRQ_EN, 0);
	v = s3_se_rd(S3_GENI_M_IRQ_EN);
	v &= ~(S3_M_IRQ_CMD_DONE | S3_M_IRQ_TX_FIFO_WM | S3_M_IRQ_RX_FIFO_WM | S3_M_IRQ_RX_FIFO_LAST);
	s3_se_wr(S3_GENI_M_IRQ_EN, v);
	s3_se_wr(S3_GENI_M_CFG_0644, s3_se_rd(S3_GENI_M_CFG_0644) & ~1u);
	s3_se_wr(S3_GENI_DMA_MODE_EN, s3_se_rd(S3_GENI_DMA_MODE_EN) | 1u);
	s3_se_wr(S3_GSI_EVENT_EN, s3_se_rd(S3_GSI_EVENT_EN) | 0xfu);
	printf("s3910: gpi mode (out=%08x cgc=%08x dma=%08x gsi=%08x)\n",
	    s3_se_rd(S3_GENI_OUTPUT_CTRL), s3_se_rd(S3_GENI_CGC_CTRL),
	    s3_se_rd(S3_GENI_DMA_MODE_EN), s3_se_rd(S3_GSI_EVENT_EN));
}

/* ---------------------------------------------------------------------------
 * GPI/GSI bring-up.
 */

/* Copy UFS's bypass S2CR onto free stream-match slots for the GPI and QUP streams.
 * Nothing else is programmed: the context banks are never written (that is what took
 * the reference kernel down twice), and a failure here is not fatal - the SE's DMA
 * master reaches physical memory without translation when the bootloader left the
 * stream unmatched. */
static void
s3_share_smmu(volatile uint32_t *smmu)
{
	static const uint16_t sids[2] = { S3_GPI_STREAM_ID, S3_QUP_STREAM_ID };
	unsigned nsmr, i, j;
	uint32_t s2cr = 0;
	bool found = false;

	if (smmu == NULL) {
		return;
	}
	nsmr = smmu[0x020u / 4u] & 0xffu;
	if (nsmr == 0) {
		return;
	}
	for (i = 0; i < nsmr; i++) {
		const uint32_t smr = smmu[S3_SMMU_SMR(i) / 4u];
		if ((smr & 0x80000000u) && ((0x60u ^ smr) & ~(smr >> 16) & 0x7fffu) == 0) {
			s2cr = smmu[S3_SMMU_S2CR(i) / 4u];
			found = true;
			break;
		}
	}
	if (!found || ((s2cr >> 16) & 3u) != 0) {
		printf("s3910: apps_smmu has no UFS bypass entry (found=%d s2cr=%08x), leaving it alone\n",
		    found, s2cr);
		return;
	}
	for (j = 0; j < 2; j++) {
		unsigned free_slot = 0xffffu;

		for (i = 0; i < nsmr; i++) {
			const uint32_t smr = smmu[S3_SMMU_SMR(i) / 4u];
			if (!(smr & 0x80000000u)) {
				if (free_slot == 0xffffu) {
					free_slot = i;
				}
				continue;
			}
			if (((sids[j] ^ smr) & ~(smr >> 16) & 0x7fffu) == 0) {
				break;
			}
		}
		if (i < nsmr) {
			continue;                       /* already matched */
		}
		if (free_slot == 0xffffu) {
			printf("s3910: no free SMR slot for stream %#x\n", sids[j]);
			return;
		}
		smmu[S3_SMMU_S2CR(free_slot) / 4u] = s2cr;
		__asm__ volatile("dsb sy" ::: "memory");
		smmu[S3_SMMU_SMR(free_slot) / 4u] = 0x80000000u | sids[j];
		__asm__ volatile("dsb sy" ::: "memory");
		printf("s3910: apps_smmu stream %#x -> UFS s2cr=%08x (smr %u = %08x)\n",
		    sids[j], s2cr, free_slot, smmu[S3_SMMU_SMR(free_slot) / 4u]);
	}
}

static bool
s3_alloc_contig(uint32_t size, uint32_t align, uint8_t **va_out, uint64_t *pa_out)
{
	vm_offset_t kva = 0;
	vm_size_t len = round_page(size + align);
	kern_return_t kr;
	uint64_t pa;
	uint32_t off;

	kr = kmem_alloc_contig(kernel_map, &kva, len, PAGE_MASK, 0, 0,
	    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT);
	if (kr != KERN_SUCCESS || kva == 0) {
		printf("s3910: %u B contiguous DMA memory not available (kr=%d)\n", size, kr);
		return false;
	}
	pa = kvtophys(kva);
	if (pa == 0) {
		kmem_free(kernel_map, kva, len);
		return false;
	}
	/* The VA and the PA must share their page offset before one padding step can align
	 * both; kmem_alloc_contig hands out whole pages at both ends, so they do. */
	off = (uint32_t)((align - (pa & (align - 1u))) & (align - 1u));
	*va_out = (uint8_t *)(kva + off);
	*pa_out = pa + off;
	return true;
}

static void
s3_gsi_cmd(unsigned ch, unsigned opcode)
{
	s3_gpi_wr(S3_CH_CMD(s3g.gpii), ((uint32_t)opcode << 24) | (ch & 0xffu));
}

/* Wait for a command to take effect. Only CHSTATE counts (the reference found that a
 * set SRC bit can also mean "command rejected"); 0xf is the error state. */
static int
s3_gsi_wait_state(uint32_t cntxt, uint32_t want)
{
	unsigned i;

	for (i = 0; i < S3_POLL_TRIES; i++) {
		const uint32_t st = S3_C0_CHSTATE(s3_gpi_rd(cntxt + S3_C_CONFIG));
		if (st == want) {
			return 0;
		}
		if (st == S3_ST_ERROR) {
			return -5;
		}
		s3_wait_us(100);
	}
	return -110;
}

static void
s3_gsi_program_chan(unsigned ch, unsigned dir_out, uint8_t *ring, uint64_t phys, uint32_t len)
{
	const unsigned n = s3g.gpii;
	const uint32_t base = S3_CH_CNTXT(n, ch);
	uint32_t keep;

	(void)ring;
	keep = s3_gpi_rd(base + S3_C_CONFIG) & S3_C0_CHSTATE_MASK;
	s3_gpi_wr(base + S3_C_CONFIG,
	    keep | S3_C0_EL_SIZE(S3_TRE_BYTES) | (dir_out ? S3_C0_DIR_OUT : 0u) | S3_C0_PROTO_GPI);
	s3_gpi_wr(base + S3_C_R_LENGTH, len);
	s3_gpi_wr(base + S3_C_RING_BASE_LSB, (uint32_t)phys);
	s3_gpi_wr(base + S3_C_RING_BASE_MSB, (uint32_t)(phys >> 32));
	s3_gpi_wr(S3_CH_DB(n, ch) + (S3_C_RING_RP_MSB - S3_C_RING_RP_LSB), (uint32_t)(phys >> 32));
	/* SCRATCH_0 = pair<<16 | proto<<4 | seid: the GPIO DMA pairs the two channels of
	 * the instance so a GO TRE with LINK releases the RX ring. */
	s3_gpi_wr(S3_CH_SCRATCH(n, ch),
	    ((uint32_t)(ch ? 0u : 1u) << 16) | (S3_C0_SE_PROTO_SPI << 4) | (S3_GPI_SEID & 0x7u));
	s3_gpi_wr(S3_CH_SCRATCH(n, ch) + 0x4u, 0);
	s3_gpi_wr(S3_CH_SCRATCH(n, ch) + 0x8u, 0);
	s3_gpi_wr(S3_CH_SCRATCH(n, ch) + 0xcu, 0);
	s3_gpi_wr(S3_CH_QOS(n, ch), 1);
}

static void
s3_gsi_program_ev(void)
{
	const unsigned n = s3g.gpii;
	const uint32_t base = S3_EV_CNTXT(n);
	const uint64_t phys = s3g.rings_pa;

	s3_gpi_wr(base + S3_C_CONFIG,
	    S3_C0_EL_SIZE(S3_TRE_BYTES) | S3_EV_C0_INTTYPE_IRQ | S3_EV_C0_CHTYPE_GPI_EV);
	s3_gpi_wr(base + S3_C_R_LENGTH, S3_EV_BYTES);
	s3_gpi_wr(base + S3_C_RING_BASE_LSB, (uint32_t)phys);
	s3_gpi_wr(base + S3_C_RING_BASE_MSB, (uint32_t)(phys >> 32));
	s3_gpi_wr(S3_EV_DB(n) + (S3_C_RING_RP_MSB - S3_C_RING_RP_LSB), (uint32_t)(phys >> 32));
	s3_gpi_wr(base + S3_C_RING_INT_MOD, 0);
	s3_gpi_wr(base + S3_C_RING_MSI_LSB, 0);
	s3_gpi_wr(base + S3_C_RING_MSI_MSB, 0);
	s3_gpi_wr(base + S3_C_RING_RP_UPDATE_LSB, 0);
	s3_gpi_wr(base + S3_C_RING_RP_UPDATE_MSB, 0);
}

/* Mainline's gpi_config_interrupts(): no handler is installed for this board's GPI
 * lines, so every source is left masked and progress is read from the ring. */
static void
s3_gsi_ee_setup(void)
{
	const unsigned n = s3g.gpii;

	s3_gpi_wr(S3_TYPE_IRQ_MSK(n), 0x4fu);
	s3_gpi_wr(S3_SRC_IEOB_IRQ_MSK(n), 0x1u);
	s3_gpi_wr(S3_SRC_CH_IRQ_MSK(n), 0x0u);
	s3_gpi_wr(S3_SRC_EV_CH_IRQ_MSK(n), 0x0u);
	s3_gpi_wr(S3_GLOB_IRQ_EN(n), 1u);
	s3_gpi_wr(S3_GPII_IRQ_EN(n), 0xfu);
	s3_gpi_wr(S3_MSI_BASE_LSB(n), 0);
	s3_gpi_wr(S3_MSI_BASE_MSB(n), 0);
	s3_gpi_wr(S3_GPII_SCRATCH_0(n), 0);
	s3_gpi_wr(S3_GPII_SCRATCH_1(n), 0);
	s3_gpi_wr(S3_INTSET(n), 1);
	s3_gpi_wr(S3_ERRL(n), 0);
}

static int
s3_gsi_channels_start(void)
{
	const unsigned n = s3g.gpii;
	unsigned ch;
	int rc;

	/* Mainline order: ALLOCATE first (it initialises the channel context), then the
	 * context word, then START. */
	for (ch = 0; ch < 2; ch++) {
		s3_gpi_wr(S3_SRC_CH_IRQ_CLR(n), 1u << ch);
		s3_gsi_cmd(ch, S3_CH_ALLOCATE);
		rc = s3_gsi_wait_state(S3_CH_CNTXT(n, ch), S3_ST_ALLOCATED);
		if (rc) {
			printf("s3910: gpi %u channel %u allocate failed (%d, cntxt=%08x err=%08x)\n",
			    n, ch, rc, s3_gpi_rd(S3_CH_CNTXT(n, ch)), s3_gpi_rd(S3_ERRL(n)));
			return rc;
		}
		s3_gsi_program_chan(ch, ch == 0,
		    ch == 0 ? s3g.rings + S3_EV_BYTES : s3g.rings + S3_EV_BYTES + S3_TX_BYTES,
		    s3g.rings_pa + (ch == 0 ? S3_EV_BYTES : S3_EV_BYTES + S3_TX_BYTES),
		    ch == 0 ? S3_TX_BYTES : S3_RX_BYTES);
	}
	s3g.tx_wp = 0;
	s3g.rx_wp = 0;
	for (ch = 0; ch < 2; ch++) {
		s3_gpi_wr(S3_SRC_CH_IRQ_CLR(n), 1u << ch);
		s3_gsi_cmd(ch, S3_CH_START);
		rc = s3_gsi_wait_state(S3_CH_CNTXT(n, ch), S3_ST_STARTED);
		if (rc) {
			printf("s3910: gpi %u channel %u start failed (%d, cntxt=%08x err=%08x)\n",
			    n, ch, rc, s3_gpi_rd(S3_CH_CNTXT(n, ch)), s3_gpi_rd(S3_ERRL(n)));
			return rc;
		}
	}
	printf("s3910: gpi %u channels started (ch0=%08x ch1=%08x ev=%08x)\n", n,
	    s3_gpi_rd(S3_CH_CNTXT(n, 0)), s3_gpi_rd(S3_CH_CNTXT(n, 1)),
	    s3_gpi_rd(S3_EV_CNTXT(n)));
	return 0;
}

static int
s3_gsi_try(void)
{
	const unsigned n = s3g.gpii;
	int rc;

	s3_gsi_ee_setup();
	s3_gpi_wr(S3_SRC_CH_IRQ_CLR(n), 0x3u);
	s3_gpi_wr(S3_SRC_IEOB_IRQ_CLR(n), 0x1u);

	s3_gpi_wr(S3_SRC_EV_CH_IRQ_CLR(n), 1u);
	s3_gpi_wr(S3_EV_CMD(n), (S3_CH_ALLOCATE << 24) | 0u);
	(void)s3_gsi_wait_state(S3_EV_CNTXT(n), S3_ST_ALLOCATED);
	s3_gsi_program_ev();
	/* Pre-seed the ring pointers like gpi_alloc_ev_chan(): the write pointer starts one
	 * slot behind the base so the first recycled event wraps it onto the base. */
	s3g.ev_rp = 0;
	s3g.ev_wp = S3_EV_ELEMS - 1u;
	s3_gpi_wr(S3_EV_DB(n), (uint32_t)(s3g.rings_pa + (uint64_t)s3g.ev_wp * S3_TRE_BYTES));

	rc = s3_gsi_channels_start();
	if (rc) {
		return rc;
	}
	if (s3_gpi_rd(S3_ERRL(n)) != 0) {
		printf("s3910: gpi %u error log %08x after allocate\n", n, s3_gpi_rd(S3_ERRL(n)));
	}
	/* A clean pair of channels is what matters; an EV-only or error-log complaint must
	 * not veto an otherwise usable instance. */
	s3g.tx_wp = 0;
	s3g.rx_wp = 0;
	return 0;
}

static bool
s3_gsi_init(volatile uint32_t *smmu)
{
	unsigned n;
	int rc = -110;

	if (!s3_alloc_contig(S3_RING_BYTES + PAGE_SIZE, PAGE_SIZE, &s3g.rings, &s3g.rings_pa)) {
		return false;
	}
	if (!s3_alloc_contig(S3_DMA_BYTES, PAGE_SIZE, &s3g.tx, &s3g.tx_pa)) {
		return false;
	}
	/* Two independent blocks are not enough: tx and rx must be contiguous with each
	 * other, so the second half of one 8192-byte window is the RX buffer. */
	s3g.rx = s3g.tx + S3_DMA_BYTES / 2u;
	s3g.rx_pa = s3g.tx_pa + S3_DMA_BYTES / 2u;
	printf("s3910: rings va=%p pa=%#llx tx pa=%#llx rx pa=%#llx\n", s3g.rings,
	    (unsigned long long)s3g.rings_pa, (unsigned long long)s3g.tx_pa,
	    (unsigned long long)s3g.rx_pa);

	s3_share_smmu(smmu);
	s3_se_gpi_mode();

	printf("s3910: gsi ee status(1)=%08x sw=%08x\n", s3_gpi_rd(S3_EE_STATUS(1)),
	    s3_gpi_rd(S3_EE_SW_VERSION(1)));
	for (n = 1; n <= 4; n++) {
		s3g.gpii = n;
		s3g.tx_wp = 0;
		s3g.rx_wp = 0;
		s3g.ev_rp = 0;
		s3g.ev_wp = 0;
		rc = s3_gsi_try();
		if (!rc) {
			s3g.ready = true;
			printf("s3910: gpi dma ready on instance %u (seid %u)\n", n, S3_GPI_SEID);
			return true;
		}
	}
	printf("s3910: no gpi dma instance accepted the channels (last rc=%d)\n", rc);
	return false;
}

/* Parse one event element: 1 = this transfer is complete, 0 = keep polling,
 * a negative value = the engine reported an error. */
static int
s3_gsi_take_event(unsigned idx, bool *failed)
{
	volatile uint32_t *e = (volatile uint32_t *)(s3g.rings + (size_t)idx * S3_TRE_BYTES);
	const uint32_t d2 = e[2], d3 = e[3];
	const uint32_t type = (d3 >> 16) & 0xffu;
	const uint32_t chid = (d3 >> 24) & 0xffu;
	const uint32_t code = (d2 >> 24) & 0xffu;

	if (type != S3_EV_XFER_COMPLETE) {
		return 0;
	}
	if (code == S3_TCE_UNEXP_ERR) {
		*failed = true;
		return 1;
	}
	/* Channel 0 carries the GO TRE, so its completion ends the SPI transaction. */
	return chid == 0 ? 1 : 0;
}

static int
s3_gsi_xfer(const void *tx, void *rx, size_t len)
{
	const unsigned n = s3g.gpii;
	unsigned tx0, tx1, tx2, rx_idx, i;
	int done = 0;
	bool failed = false;

	if (!s3g.ready || len == 0 || len > S3_DMA_BYTES / 2u) {
		return -22;
	}
	tx0 = s3g.tx_wp;
	tx1 = (tx0 + 1u) % S3_CH_ELEMS;
	tx2 = (tx0 + 2u) % S3_CH_ELEMS;
	rx_idx = s3g.rx_wp;

	if (tx != NULL) {
		memcpy(s3g.tx, tx, len);
	} else {
		memset(s3g.tx, 0xff, len);
	}
	memset(s3g.rx, 0xaa, len);

	/* CONFIG0: word length (bits_per_word - 4), mode, packing and the divider/source the
	 * SE actually runs with; the GPI programs the SE from this TRE. */
	{
		volatile uint32_t *t = (volatile uint32_t *)(s3g.rings + S3_EV_BYTES) + (size_t)tx0 * 4u;
		const uint32_t mode = S3_SPI_MODE;

		t[0] = ((8u - 4u) & 0x1fu) | ((mode & 1u) << 12) | (((mode >> 1) & 1u) << 13) |
		    (1u << 24) | (1u << 25);
		t[1] = 0;
		t[2] = (s3_div & 0xfffu) | ((s3_level & 0xfu) << 16);
		t[3] = (S3_TRE_TYPE_CONFIG0 << S3_TRE_TYPE_SHIFT) | S3_TRE_CHAIN;
	}
	{
		volatile uint32_t *t = (volatile uint32_t *)(s3g.rings + S3_EV_BYTES) + (size_t)tx1 * 4u;

		t[0] = ((0u & 0x7u) << 8) | S3_SPI_CMD_DUPLEX;
		t[1] = 0;
		t[2] = 0;
		t[3] = (S3_TRE_TYPE_GO << S3_TRE_TYPE_SHIFT) | S3_TRE_CHAIN | S3_TRE_LINK;
	}
	{
		volatile uint32_t *t = (volatile uint32_t *)(s3g.rings + S3_EV_BYTES) + (size_t)tx2 * 4u;

		t[0] = (uint32_t)s3g.tx_pa;
		t[1] = (uint32_t)(s3g.tx_pa >> 32);
		t[2] = (uint32_t)len;
		t[3] = (S3_TRE_TYPE_DMA << S3_TRE_TYPE_SHIFT) | S3_TRE_IEOT;
	}
	{
		volatile uint32_t *t = (volatile uint32_t *)(s3g.rings + S3_EV_BYTES + S3_TX_BYTES) +
		    (size_t)rx_idx * 4u;

		t[0] = (uint32_t)s3g.rx_pa;
		t[1] = (uint32_t)(s3g.rx_pa >> 32);
		t[2] = (uint32_t)len;
		t[3] = (S3_TRE_TYPE_DMA << S3_TRE_TYPE_SHIFT);
	}

	s3g.tx_wp = (tx0 + 3u) % S3_CH_ELEMS;
	s3g.rx_wp = (rx_idx + 1u) % S3_CH_ELEMS;

	s3_cache(s3g.tx, len, 0);
	s3_cache(s3g.rx, len, 1);
	s3_cache(s3g.rings + S3_EV_BYTES, S3_TX_BYTES, 0);
	s3_cache(s3g.rings + S3_EV_BYTES + S3_TX_BYTES, S3_RX_BYTES, 0);

	/* Arm RX first, then kick TX: the GO TRE releases the paired RX ring. */
	s3_gpi_wr(S3_CH_DB(n, 1), (uint32_t)(s3g.rings_pa + S3_EV_BYTES + S3_TX_BYTES +
	    (uint64_t)s3g.rx_wp * S3_TRE_BYTES));
	s3_gpi_wr(S3_CH_DB(n, 0), (uint32_t)(s3g.rings_pa + S3_EV_BYTES +
	    (uint64_t)s3g.tx_wp * S3_TRE_BYTES));

	for (i = 0; i < S3_XFER_TRIES && !done; i++) {
		const uint32_t ev_base = (uint32_t)s3g.rings_pa;
		const uint32_t hw_rp = s3_gpi_rd(S3_EV_CNTXT(n) + S3_C_RING_RP_LSB);
		unsigned hw_idx = s3g.ev_rp;
		bool progressed = false;

		if (hw_rp >= ev_base && hw_rp < ev_base + S3_EV_BYTES) {
			hw_idx = (hw_rp - ev_base) / S3_TRE_BYTES;
		}
		while (s3g.ev_rp != hw_idx) {
			s3_cache(s3g.rings + (size_t)s3g.ev_rp * S3_TRE_BYTES, S3_TRE_BYTES, 2);
			done = s3_gsi_take_event(s3g.ev_rp, &failed);
			s3g.ev_rp = (s3g.ev_rp + 1u) % S3_EV_ELEMS;
			s3g.ev_wp = (s3g.ev_wp + 1u) % S3_EV_ELEMS;
			progressed = true;
			if (done) {
				break;
			}
		}
		if (progressed) {
			s3_gpi_wr(S3_SRC_IEOB_IRQ_CLR(n), 1u);
			s3_gpi_wr(S3_EV_DB(n), (uint32_t)(s3g.rings_pa +
			    (uint64_t)s3g.ev_wp * S3_TRE_BYTES));
		}
		if (!done) {
			s3_wait_us(1);
		}
	}

	if (!done) {
		printf("s3910: transfer of %u B timed out (ch0=%08x ch1=%08x ev=%08x rp=%08x)\n",
		    (unsigned)len, s3_gpi_rd(S3_CH_CNTXT(n, 0)), s3_gpi_rd(S3_CH_CNTXT(n, 1)),
		    s3_gpi_rd(S3_EV_CNTXT(n)), s3_gpi_rd(S3_EV_CNTXT(n) + S3_C_RING_RP_LSB));
		return -110;
	}
	s3_cache(s3g.rx, len, 2);
	if (rx != NULL) {
		memcpy(rx, s3g.rx, len);
	}
	if (failed) {
		return -5;
	}
	return 0;
}

/* ---------------------------------------------------------------------------
 * S3910 TouchComm: the application-mode exchange synaptics-s3910.c performs, in the
 * same order (HummerTouchProbe.cpp's tcmRead / tcmReceive / tcmCommand / tcmIdentify).
 */

static uint8_t s3_txbuf[S3_MAX_PAYLOAD + 3];
static uint8_t s3_rxbuf[S3_MAX_PAYLOAD + 3];
static uint32_t s3_last_len;            /* bytes of the accepted body, header included */
static uint32_t s3_last_code;           /* the report code of the accepted body */
static uint32_t s3_config_size;
static uint32_t s3_max_write = 1024;
static uint32_t s3_max_x = 30479;       /* overwritten by GET_APP_INFO */
static uint32_t s3_max_y = 20319;
static int s3_fw_version = -1;

static int
s3_tcm_read(size_t len)
{
	if (len == 0 || len > sizeof(s3_txbuf)) {
		return -22;
	}
	memset(s3_txbuf, 0xff, len);
	memset(s3_rxbuf, 0xaa, len);
	return s3_gsi_xfer(s3_txbuf, s3_rxbuf, len);
}

/* Read one response: 4 bytes of header, then the body when the header announces one.
 * Returns the report code (0x01 for a status, 0x10 for IDENTIFY, 0x11 for TOUCH), or a
 * negative errno: -11 nothing there yet, -71 protocol, -110 the bus. */
static int
s3_tcm_receive(void)
{
	const uint8_t *h = s3_rxbuf;
	uint8_t code;
	uint32_t len;
	int rc;

	s3_last_len = 0;
	rc = s3_tcm_read(4);
	if (rc) {
		return rc;
	}
	if (h[0] != S3_MARKER) {
		/* All zeroes is what an unpowered or still-resetting part shifts out. */
		if (h[0] == 0 && h[1] == 0 && h[2] == 0 && h[3] == 0) {
			return -11;
		}
		return -71;
	}
	code = h[1];
	if (code == S3_CONTINUED_READ) {
		return -71;
	}
	if (code == 0x00 || code == 0xff) {
		return -11;
	}
	len = (uint32_t)h[2] | ((uint32_t)h[3] << 8);
	if (len > S3_MAX_PAYLOAD) {
		return -90;
	}
	if (len == 0) {
		s3_last_code = code;
		return (int)code;
	}
	rc = s3_tcm_read(len + 3u);
	if (rc) {
		return rc;
	}
	if (s3_rxbuf[0] != S3_MARKER || s3_rxbuf[1] != S3_CONTINUED_READ ||
	    s3_rxbuf[len + 2u] != S3_PADDING) {
		return -71;
	}
	s3_last_len = len;
	s3_last_code = code;
	return (int)code;
}

static int
s3_tcm_command(uint8_t cmd, const uint8_t *payload, size_t len)
{
	unsigned i;
	int rc;

	if (len > S3_MAX_PAYLOAD) {
		return -90;
	}
	s3_txbuf[0] = cmd;
	s3_txbuf[1] = (uint8_t)(len & 0xffu);
	s3_txbuf[2] = (uint8_t)((len >> 8) & 0xffu);
	if (payload != NULL && len != 0) {
		memcpy(s3_txbuf + 3, payload, len);
	}
	rc = s3_gsi_xfer(s3_txbuf, s3_rxbuf, len + 3u);
	if (rc) {
		return rc;
	}
	/* The status arrives within a frame; poll it every 6 ms for up to a second. */
	for (i = 0; i < 166u; i++) {
		s3_sleep_ms(6);
		rc = s3_tcm_receive();
		if (rc == S3_STATUS_OK) {
			return 0;
		}
		if (rc == S3_REPORT_IDENTIFY && cmd == S3_IDENTIFY) {
			return 0;
		}
		if (rc == -11 || rc >= S3_REPORT_IDENTIFY) {
			continue;
		}
		if (rc > 0) {
			return -5;
		}
		return rc;
	}
	return -110;
}

/* Reset pulse (active-low GPIO 161: assert 10 ms, release, 200 ms) and the identity
 * report. A powered part volunteers IDENTIFY once reset is released. */
static int
s3_identify(void)
{
	const uint8_t *data = s3_rxbuf + 2;
	int rc;

	printf("s3910: pulsing reset (irq162=%08x)\n", s3_rd(S3_TLMM_IO(S3_PIN_IRQ)));
	s3_reset_line(false);
	s3_sleep_ms(10);
	s3_reset_line(true);
	s3_sleep_ms(200);
	printf("s3910: post-reset irq162=%08x, starting first SPI transfer\n", s3_rd(S3_TLMM_IO(S3_PIN_IRQ)));
	rc = s3_tcm_receive();
	printf("s3910: first receive rc=%d len=%u rx=%02x %02x %02x %02x\n",
	    rc, s3_last_len, s3_rxbuf[0], s3_rxbuf[1], s3_rxbuf[2], s3_rxbuf[3]);
	if (rc != S3_REPORT_IDENTIFY) {
		rc = s3_tcm_command(S3_IDENTIFY, NULL, 0);
		if (rc) {
			printf("s3910: IDENTIFY failed (%d, irq162=%08x rx=%02x %02x %02x %02x)\n",
			    rc, s3_rd(S3_TLMM_IO(S3_PIN_IRQ)), s3_rxbuf[0], s3_rxbuf[1],
			    s3_rxbuf[2], s3_rxbuf[3]);
			return rc;
		}
	}
	if (s3_last_len < 24u || memcmp(data + 2, "S3910", 5) != 0) {
		printf("s3910: not an S3910 (len=%u id=%02x %02x %02x %02x %02x)\n", s3_last_len,
		    data[2], data[3], data[4], data[5], data[6]);
		return -19;
	}
	if (data[1] != 1) {
		printf("s3910: not in application mode (mode=%u)\n", data[1]);
		return -19;
	}
	s3_fw_version = (int)((uint32_t)data[18] | ((uint32_t)data[19] << 8) |
	    ((uint32_t)data[20] << 16) | ((uint32_t)data[21] << 24));
	{
		uint32_t max_write = (uint32_t)data[22] | ((uint32_t)data[23] << 8);

		if (max_write != 0 && max_write < s3_max_write) {
			s3_max_write = max_write;
		}
	}
	printf("s3910: identified, firmware %d, max_write %u\n", s3_fw_version, s3_max_write);
	return 0;
}

static int
s3_app_info(void)
{
	const uint8_t *data = s3_rxbuf + 2;
	uint32_t status;
	int rc;

	rc = s3_tcm_command(S3_GET_APP_INFO, NULL, 0);
	if (rc) {
		return rc;
	}
	if (s3_last_len < 38u) {
		printf("s3910: GET_APP_INFO short (%u B)\n", s3_last_len);
		return -19;
	}
	status = (uint32_t)data[2] | ((uint32_t)data[3] << 8);
	if (status != 0) {
		printf("s3910: GET_APP_INFO status %u\n", status);
		return -5;
	}
	s3_config_size = (uint32_t)data[12] | ((uint32_t)data[13] << 8);
	s3_max_x = (uint32_t)data[32] | ((uint32_t)data[33] << 8);
	s3_max_y = (uint32_t)data[34] | ((uint32_t)data[35] << 8);
	if (s3_max_x == 0u || s3_max_y == 0u) {
		printf("s3910: GET_APP_INFO returned an empty panel (%u x %u)\n", s3_max_x, s3_max_y);
		return -90;
	}
	printf("s3910: app info, config %u B, panel %u x %u, %u report objects\n", s3_config_size,
	    s3_max_x, s3_max_y, (uint32_t)data[36] | ((uint32_t)data[37] << 8));
	return 0;
}

static int
s3_configure(void)
{
	const uint8_t mode[] = { S3_CONFIG_LBP_HBP, 2, 0 };
	uint8_t report;
	int rc;

	report = S3_REPORT_HBP;
	rc = s3_tcm_command(S3_DISABLE_REPORT, &report, 1);
	if (rc) {
		return rc;
	}
	report = S3_REPORT_TOUCH;
	rc = s3_tcm_command(S3_DISABLE_REPORT, &report, 1);
	if (rc) {
		return rc;
	}
	rc = s3_tcm_command(S3_SET_DYNAMIC_CONFIG, mode, sizeof(mode));
	if (rc) {
		return rc;
	}
	/* The report configuration is a fixed 13-byte block; the part only accepts up to the
	 * config size it announced. */
	{
		uint8_t config[256];
		uint32_t len = s3_config_size;

		if (len == 0u) {
			len = sizeof(s3_report_config);
		}
		if (len > sizeof(config)) {
			printf("s3910: report config of %u B is larger than expected\n", len);
			return -90;
		}
		memset(config, 0, sizeof(config));
		memcpy(config, s3_report_config,
		    len < sizeof(s3_report_config) ? len : sizeof(s3_report_config));
		rc = s3_tcm_command(S3_SET_REPORT_CONFIG, config, len);
		if (rc) {
			return rc;
		}
	}
	rc = s3_tcm_command(S3_GET_REPORT_CONFIG, NULL, 0);
	if (rc) {
		return rc;
	}
	if (s3_last_len < sizeof(s3_report_config) ||
	    memcmp(s3_rxbuf + 2, s3_report_config, sizeof(s3_report_config)) != 0) {
		printf("s3910: report configuration did not read back\n");
		return -71;
	}
	rc = s3_tcm_command(S3_EXIT_SLEEP, NULL, 0);
	if (rc) {
		return rc;
	}
	report = S3_REPORT_TOUCH;
	rc = s3_tcm_command(S3_ENABLE_REPORT, &report, 1);
	if (rc) {
		return rc;
	}
	printf("s3910: touch reporting on\n");
	return 0;
}

/* ---------------------------------------------------------------------------
 * Report parsing: the touches go to /dev/annibale-touch as the same incremental
 * DOWN / MOVE / UP events the K90 panel publishes.
 */

#define S3_MAX_FINGERS 10

static bool s3_active[S3_MAX_FINGERS];
static uint32_t s3_last_x[S3_MAX_FINGERS];
static uint32_t s3_last_y[S3_MAX_FINGERS];
static uint32_t s3_flip;        /* boot-arg touch_flip: 1 = flip X, 2 = flip Y, 4 = swap XY */

static uint32_t
s3_hid_x(uint32_t x, uint32_t max_x)
{
	uint64_t v = (uint64_t)x * S3_HID_X_MAX / (max_x > 1u ? max_x - 1u : 1u);
	uint32_t r = v > S3_HID_X_MAX ? S3_HID_X_MAX : (uint32_t)v;

	return (s3_flip & 1u) ? (S3_HID_X_MAX - r) : r;
}

static uint32_t
s3_hid_y(uint32_t y, uint32_t max_y)
{
	uint64_t v = (uint64_t)y * S3_HID_Y_MAX / (max_y > 1u ? max_y - 1u : 1u);
	uint32_t r = v > S3_HID_Y_MAX ? S3_HID_Y_MAX : (uint32_t)v;

	return (s3_flip & 2u) ? (S3_HID_Y_MAX - r) : r;
}

static void
s3_report_touch(void)
{
	const uint8_t *data = s3_rxbuf + 2;
	bool present[S3_MAX_FINGERS];
	uint32_t xs[S3_MAX_FINGERS], ys[S3_MAX_FINGERS];
	uint32_t count, i;
	unsigned id;

	if (s3_last_len < 1u) {
		return;
	}
	memset(present, 0, sizeof(present));
	count = data[0];
	if (count > S3_MAX_FINGERS || s3_last_len < 1u + count * 6u) {
		return;
	}
	for (i = 0; i < count; i++) {
		const uint8_t *o = data + 1u + i * 6u;
		const uint32_t x = (uint32_t)o[2] | ((uint32_t)o[3] << 8);
		const uint32_t y = (uint32_t)o[4] | ((uint32_t)o[5] << 8);

		id = o[0] & 0xfu;
		if (id >= S3_MAX_FINGERS) {
			continue;
		}
		if (o[1] != 1u && o[1] != 2u) {
			continue;                       /* a lift or an object we do not carry */
		}
		uint32_t rx = x, ry = y;
		uint32_t mx = s3_max_x, my = s3_max_y;
		if (s3_flip & 4u) {
			uint32_t tmp = rx; rx = ry; ry = tmp;
			tmp = mx; mx = my; my = tmp;
		}
		if (rx > mx) {
			rx = mx;
		}
		if (ry > my) {
			ry = my;
		}
		present[id] = true;
		xs[id] = s3_hid_x(rx, mx);
		ys[id] = s3_hid_y(ry, my);
	}
	for (id = 0; id < S3_MAX_FINGERS; id++) {
		if (present[id] && !s3_active[id]) {
			s3_active[id] = true;
			s3_last_x[id] = xs[id];
			s3_last_y[id] = ys[id];
			annibale_touch_post(ANNIBALE_TOUCH_DOWN, id, xs[id], ys[id]);
		} else if (present[id]) {
			if (xs[id] != s3_last_x[id] || ys[id] != s3_last_y[id]) {
				s3_last_x[id] = xs[id];
				s3_last_y[id] = ys[id];
				annibale_touch_post(ANNIBALE_TOUCH_MOVE, id, xs[id], ys[id]);
			}
		} else if (s3_active[id]) {
			s3_active[id] = false;
			annibale_touch_post(ANNIBALE_TOUCH_UP, id, s3_last_x[id], s3_last_y[id]);
		}
	}
}

/* ---------------------------------------------------------------------------
 * The poll loop. The part pulls its IRQ line low while a report waits, so the line is
 * the cheap check; the two slower periods are the reference driver's fallbacks.
 */

static bool s3_poll_once(void)
{
	int rc;

	rc = s3_tcm_receive();
	if (rc == S3_REPORT_TOUCH) {
		s3_report_touch();
		return true;
	}
	if (rc == S3_REPORT_IDENTIFY) {
		printf("s3910: controller reset detected, reconfiguring\n");
		(void)s3_configure();
		return true;
	}
	if (rc == S3_STATUS_OK) {
		return true;
	}
	if (rc == -71) {
		/* A protocol miss is not fatal: the next frame starts clean. */
		printf("s3910: protocol miss (rx %02x %02x %02x %02x)\n", s3_rxbuf[0],
		    s3_rxbuf[1], s3_rxbuf[2], s3_rxbuf[3]);
		return true;
	}
	return false;
}

#define S3_PANEL_OFF_MS         30u

static bool s3_panel_off;

void
annibale_s3910_display_power(bool on)
{
	__atomic_store_n(&s3_panel_off, !on, __ATOMIC_RELEASE);
	if (on) {
		thread_wakeup((event_t)&s3_panel_off);
	}
}

static void
s3_loop(void)
{
	bool was_active = false;

	for (;;) {
		const bool irq = (s3_rd(S3_TLMM_IO(S3_PIN_IRQ)) & S3_PIN_IN) == 0;

		if (irq) {
			was_active = true;
			(void)s3_poll_once();
			delay_for_interval(1000, NSEC_PER_USEC);
			continue;
		}
		if (was_active) {
			/* Drain one final report on finger-up, then stop touching SPI while idle. */
			was_active = s3_poll_once();
			delay_for_interval(2000, NSEC_PER_USEC);
			continue;
		}
		if (__atomic_load_n(&s3_panel_off, __ATOMIC_ACQUIRE)) {
			assert_wait_timeout((event_t)&s3_panel_off, THREAD_UNINT, S3_PANEL_OFF_MS, NSEC_PER_MSEC);
			if (!__atomic_load_n(&s3_panel_off, __ATOMIC_ACQUIRE)) {
				thread_wakeup((event_t)&s3_panel_off);
			}
			thread_block(THREAD_CONTINUE_NULL);
		} else {
			delay_for_interval(4000, NSEC_PER_USEC);
		}
	}
}

static void s3_power_rails(void);

static void
s3_thread(void *param, wait_result_t wres)
{
	volatile uint32_t *smmu = NULL;
	vm_offset_t va;

	(void)param;
	(void)wres;

	s3_sleep_ms(3000);
	printf("s3910: bring-up thread starting (touch_flip=%u)\n", s3_flip);
	va = ml_io_map(S3_GCC_PHYS, S3_GCC_SIZE);
	if (va != 0) {
		s3_gcc = (volatile uint32_t *)va;
	}
	va = ml_io_map(S3_TLMM_PHYS, S3_TLMM_SIZE);
	if (va != 0) {
		s3_tlmm = (volatile uint32_t *)va;
	}
	va = ml_io_map(S3_SE_PHYS, S3_SE_SIZE);
	if (va != 0) {
		s3_se = (volatile uint32_t *)va;
	}
	va = ml_io_map(S3_QUP_WRAPPER_PHYS, S3_QUP_WRAPPER_SIZE);
	if (va != 0) {
		s3_wrapper = (volatile uint32_t *)va;
	}
	va = ml_io_map(S3_GPI_PHYS, S3_GPI_SIZE);
	if (va != 0) {
		s3g.regs = (uint8_t *)va;
	}
	va = ml_io_map(S3_SMMU_PHYS, S3_SMMU_SIZE);
	if (va != 0) {
		smmu = (volatile uint32_t *)va;
	}
	if (s3_gcc == NULL || s3_tlmm == NULL || s3_se == NULL || s3g.regs == NULL) {
		printf("s3910: register windows not available (gcc=%p tlmm=%p se=%p gpi=%p)\n",
		    (void *)s3_gcc, (void *)s3_tlmm, (void *)s3_se, (void *)s3g.regs);
		goto out;
	}
	if (!s3_clocks_on()) {
		goto out;
	}
	s3_pins();
	s3_power_rails();
	s3_serial_clock();
	if (!s3_gsi_init(smmu)) {
		goto out;
	}
	if (s3_identify() != 0) {
		goto out;
	}
	if (s3_app_info() != 0 || s3_configure() != 0) {
		goto out;
	}
	s3_loop();
out:
	thread_terminate(current_thread());
}

/* ---------------------------------------------------------------------------
 * rails: PM8550B LDO4 (1.8 V) and LDO16 (3.104 V) are RPMh regulators with no enable
 * GPIO, so only a vote in the apps RSC switches the panel on. The cmd-db on this board
 * does not key them the way the reference device keys its L4I, so each one is tried as
 * "<id>B_E0", "<id>B_E1", "<id>B" and the legacy "ldob<id>" form.
 */

static bool
s3_ldo_vote(unsigned id, uint32_t mv)
{
	char name[12];
	unsigned s;

	for (s = 0; s < 4; s++) {
		unsigned p = 0;

		if (s < 3) {
			name[p++] = 'L';
			if (id >= 10u) {
				name[p++] = (char)('0' + id / 10u);
			}
			name[p++] = (char)('0' + id % 10u);
			name[p++] = 'B';
			if (s == 0) {
				name[p++] = '_';
				name[p++] = 'E';
				name[p++] = '0';
			} else if (s == 1) {
				name[p++] = '_';
				name[p++] = 'E';
				name[p++] = '1';
			}
		} else {
			name[p++] = 'l';
			name[p++] = 'd';
			name[p++] = 'o';
			name[p++] = 'b';
			if (id >= 10u) {
				name[p++] = (char)('0' + id / 10u);
			}
			name[p++] = (char)('0' + id % 10u);
		}
		name[p] = 0;
		if (annibale_rpmh_regulator(name, mv, true, ANNIBALE_RPMH_MODE_HPM)) {
			printf("s3910: rail %s voted to %u mV\n", name, mv);
			return true;
		}
	}
	printf("s3910: no cmd-db entry for LDO%u (tried %u mV)\n", id, mv);
	return false;
}

static void
s3_power_rails(void)
{
	bool io, av;

	io = s3_ldo_vote(4, 1800);
	av = s3_ldo_vote(16, 3104);
	printf("s3910: rails io=%d avdd=%d, irq162=%08x\n", io, av, s3_rd(S3_TLMM_IO(S3_PIN_IRQ)));
	s3_sleep_ms(20);
}

/* ---------------------------------------------------------------------------
 * Entry point, called from annibale_input_init() next to annibale_goodix_init().
 */

void
annibale_s3910_init(void)
{
	thread_t thread;
	int enabled = 0;
	kern_return_t kr;

	if (!PE_parse_boot_argn("touchscreen", &enabled, sizeof(enabled)) || enabled != 3) {
		return;
	}
	PE_parse_boot_argn("touch_flip", &s3_flip, sizeof(s3_flip));
	printf("s3910: scheduling Synaptics S3910 probe on spi4 (touchscreen=%d)\n", enabled);
	kr = kernel_thread_start_priority(s3_thread, NULL, 92, &thread);
	if (kr != KERN_SUCCESS) {
		printf("s3910: bring-up thread did not start (kr=%d)\n", kr);
		return;
	}
	thread_deallocate(thread);
}
