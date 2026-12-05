/* WCD9395 power, reset, SoundWire v2.0 CMD_FIFO I/O and capture init (PKR110). */

static uint8_t swr_wcmd_id = 1;
static uint8_t swr_rcmd_id = 1;
static uint8_t swr_page1_cache[16];
static uint8_t swr_page2_cache[16];
static uint8_t mic_wcd_dev;
static volatile uint32_t *mic_swrm_base;
static char mic_wcd_diag[256] = "WCD9395: not run";

static void
mic_wcd939x_power_on(void)
{
	bool r1 = annibale_rpmh_regulator("ldob15", 1800, true, 4);
	bool r2 = annibale_rpmh_regulator("bobb1", 3296, true, 0);
	bool r3 = annibale_rpmh_regulator("ldoi2", 1200, true, 4);
	say("WCD9395 RPMh: ldob15=%d bobb1=%d ldoi2=%d\n", r1 ? 1 : 0, r2 ? 1 : 0, r3 ? 1 : 0);
	delay_for_interval(5, NSEC_PER_MSEC);

	if (tlmm_base == 0) {
		tlmm_base = ml_io_map(TLMM_PHYS, TLMM_SIZE);
	}
	if (tlmm_base == 0) {
		say("WCD9395 reset: TLMM mapping failed\n");
		return;
	}
	volatile uint32_t *cfg = (volatile uint32_t *)(tlmm_base + 0x1000UL * 101u);
	volatile uint32_t *io = cfg + 1;
	uint32_t v = (*cfg & ~0x3ffu) | (1u << 9) | (2u << 6); /* GPIO out, 6 mA, bias disable */
	*io = 0u;
	*cfg = v;
	__builtin_arm_dsb(0xf);
	delay_for_interval(2, NSEC_PER_MSEC);
	*io = 2u; /* output high */
	__builtin_arm_dsb(0xf);
	delay_for_interval(20, NSEC_PER_MSEC);
	say("WCD9395 reset gpio101: cfg=%#x io=%#x\n", *cfg, *io);
}

static uint32_t
swr_pack_cmd(uint8_t data, uint8_t dev, uint8_t id, uint16_t reg)
{
	return (uint32_t)reg | ((uint32_t)id << 16) | ((uint32_t)dev << 20) | ((uint32_t)data << 24);
}

static bool
swr_wait_wr_avail(volatile uint32_t *s)
{
	for (unsigned i = 0; i < 200; i++) {
		if (((s[0x5050 / 4] >> 8) & 0x1fu) < 12u) {
			return true;
		}
		delay_for_interval(50, NSEC_PER_USEC);
	}
	return false;
}

static bool
swr_wr_raw(volatile uint32_t *s, uint8_t dev, uint16_t reg, uint8_t val)
{
	uint8_t id;
	if (!swr_wait_wr_avail(s)) {
		return false;
	}
	if (dev == 0x0fu) {
		id = 0x0fu;
	} else {
		swr_wcmd_id = (swr_wcmd_id >= 14u) ? 1u : (uint8_t)(swr_wcmd_id + 1u);
		id = swr_wcmd_id;
	}
	s[0x5020 / 4] = swr_pack_cmd(val, dev, id, reg);
	__builtin_arm_dsb(0xf);
	for (unsigned i = 0; i < 100u; i++) {
		if (((s[0x5050 / 4] >> 8) & 0x1fu) == 0u) {
			break;
		}
		delay_for_interval(50, NSEC_PER_USEC);
	}
	delay_for_interval(dev == 0x0fu ? 5000u : 250u, NSEC_PER_USEC);
	return true;
}

static bool
swr_rd_raw(volatile uint32_t *s, uint8_t dev, uint16_t reg, uint8_t *out)
{
	for (unsigned attempt = 0; attempt < 5u; attempt++) {
		if (!swr_wait_wr_avail(s)) {
			return false;
		}
		swr_rcmd_id = (swr_rcmd_id >= 14u) ? 1u : (uint8_t)(swr_rcmd_id + 1u);
		s[0x5024 / 4] = swr_pack_cmd(1u, dev, swr_rcmd_id, reg);
		__builtin_arm_dsb(0xf);
		delay_for_interval(300, NSEC_PER_USEC);
		uint32_t cnt = 0;
		for (unsigned t = 0; t < 50u; t++) {
			cnt = (s[0x5050 / 4] >> 16) & 0x1fu;
			if (cnt > 0) break;
			delay_for_interval(50, NSEC_PER_USEC);
		}
		if (cnt > 0) {
			uint32_t w = s[0x5040 / 4];
			if (((w >> 8) & 0x0fu) == swr_rcmd_id) {
				*out = (uint8_t)(w & 0xffu);
				return true;
			}
		}
		s[0x0308 / 4] = 1u; /* CMD_FIFO_FLUSH */
		__builtin_arm_dsb(0xf);
		delay_for_interval(500, NSEC_PER_USEC);
	}
	return false;
}

static bool
swr_rmw(volatile uint32_t *s, uint8_t dev, uint16_t reg, uint8_t mask, uint8_t val)
{
	uint8_t cur = 0;
	if (!swr_rd_raw(s, dev, reg, &cur)) {
		return false;
	}
	return swr_wr_raw(s, dev, reg, (uint8_t)((cur & ~mask) | (val & mask)));
}

static void
mic_wcd939x_prog_slave_dp(volatile uint32_t *s, uint16_t dp_base, uint16_t boff,
    uint8_t ch_mask, uint8_t si, uint8_t off1, uint8_t lane)
{
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x02u), 0x00u);        /* DPn_PORTCTRL */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x03u), 0x00u);        /* DPn_BLOCKCTRL1 (1-bit PDM) */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x22u + boff), si);    /* DPn_SAMPLECTRL1 */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x24u + boff), off1);  /* DPn_OFFSETCTRL1 */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x25u + boff), 0x00u); /* DPn_OFFSETCTRL2 */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x26u + boff), 0x0fu); /* DPn_HCTRL (hstart=0,hstop=15) */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x27u + boff), 0x00u); /* DPn_BLOCKCTRL3 */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x28u + boff), lane);  /* DPn_LANECTRL */
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x05u), ch_mask);      /* DPn_PREPARECTRL */
	uint8_t pst = 0;
	for (unsigned w = 0; w < 20u; w++) {
		if (swr_rd_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x04u), &pst) &&
		    (pst & ch_mask) == ch_mask) {
			break;
		}
		delay_for_interval(500, NSEC_PER_USEC);
	}
	(void)swr_wr_raw(s, mic_wcd_dev, (uint16_t)(dp_base + 0x20u + boff), ch_mask); /* DPn_CHANNELEN */
}

static uint8_t mic_wcd_last_pre[4];
static uint8_t mic_wcd_last_dp1, mic_wcd_last_dp2;

static void
mic_wcd939x_set_port_lane(uint8_t mport, uint8_t lane)
{
	if (mic_wcd_dev == 0 || mic_swrm_base == NULL) {
		return;
	}
	volatile uint32_t *s = mic_swrm_base;
	uint32_t cur = s[0x104c / 4] & 1u;
	uint32_t nb = cur ^ 1u;
	uint16_t boff = (uint16_t)(nb ? 0x10u : 0x00u);
	uint32_t mboff = nb ? 0x40u : 0u;

	/* Ensure SCP address pages are 0 before accessing DP1/DP2 registers. */
	(void)swr_wr_raw(s, mic_wcd_dev, 0x0048u, 0x00u);
	(void)swr_wr_raw(s, mic_wcd_dev, 0x0049u, 0x00u);

	/* Program DP1 (ADC1..2 = 0x03, proven live on PKR110) and retry until readback confirms latch. */
	s[0x5008 / 4] = 0xffffffffu;
	uint8_t pre_ch = 0, pre_si = 0, pre_ln = 0, pre_pc = 0;
	unsigned rok = 0;
	for (unsigned attempt = 0; attempt < 4u; attempt++) {
		mic_wcd939x_prog_slave_dp(s, 0x0100u, boff, 0x03u, 0x01u, 0x00u, lane);
		delay_for_interval(2, NSEC_PER_MSEC);
		rok = 0;
		if (swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0120u + boff), &pre_ch)) rok |= 1u;
		if (swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0122u + boff), &pre_si)) rok |= 2u;
		if (swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0128u + boff), &pre_ln)) rok |= 4u;
		if (swr_rd_raw(s, mic_wcd_dev, 0x0102u, &pre_pc)) rok |= 8u;
		if (pre_ch == 0x03u && pre_si == 0x01u && pre_ln == lane) {
			break;
		}
		s[0x0308 / 4] = 1u; /* CMD_FIFO_FLUSH */
		__builtin_arm_dsb(0xf);
		delay_for_interval(2, NSEC_PER_MSEC);
	}
	mic_wcd_last_pre[0] = pre_ch; mic_wcd_last_pre[1] = pre_si;
	mic_wcd_last_pre[2] = pre_ln; mic_wcd_last_pre[3] = pre_pc;
	if (pre_ch != 0x03u || pre_ln != lane) {
		uint8_t pst = 0, hctrl = 0, scp44 = 0, clk3409 = 0;
		(void)swr_rd_raw(s, mic_wcd_dev, 0x0104u, &pst);
		(void)swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0126u + boff), &hctrl);
		(void)swr_rd_raw(s, mic_wcd_dev, 0x0044u, &scp44);
		(void)swr_rd_raw(s, mic_wcd_dev, 0x3409u, &clk3409);
		say("WCD9395 DP1 fail diag: irq=%#x pst=%#x hctrl=%#x scp44=%#x clk3409=%#x\n",
		    s[0x5000 / 4], pst, hctrl, scp44, clk3409);
	}

	uint32_t other = (mport == 1u) ? 2u : 1u;
	s[(0x1124u + (other - 1u) * 0x100u + mboff) / 4] = 0u;

	uint32_t mbase = 0x1120u + (uint32_t)(mport - 1u) * 0x100u;
	s[(mbase + 0x0cu) / 4] = 0u;                      /* SWRM_DP_BLOCK_CTRL_1: 1-bit */
	s[(mbase + 0x08u + mboff) / 4] = lane;            /* SWRM_DP_PORT_CTRL_2_BANK: lane */
	s[(mbase + 0x10u + mboff) / 4] = 0u;              /* SWRM_DP_BLOCK_CTRL2_BANK */
	s[(mbase + 0x14u + mboff) / 4] = 0xf0u;           /* SWRM_DP_PORT_HCTRL_BANK: hstop=15,hstart=0 */
	s[(mbase + 0x18u + mboff) / 4] = 0u;              /* SWRM_DP_BLOCK_CTRL3_BANK */
	s[(mbase + 0x04u + mboff) / 4] = (0x0fu << 24) | 1u; /* SWRM_DP_PORT_CTRL_BANK: ch=0x0f, si=1 */
	s[(0x101cu + mboff) / 4] = (1u << 3) | 7u;        /* 50 rows x 16 cols */
	__builtin_arm_dsb(0xf);

	uint32_t b1 = cur;
	for (unsigned tries = 0; tries < 3u && b1 == cur; tries++) {
		(void)swr_wr_raw(s, 0x0fu, (uint16_t)(0x0060u + boff), (1u << 3) | 7u);
		delay_for_interval(6, NSEC_PER_MSEC);
		b1 = s[0x104c / 4] & 1u;
		if (b1 == cur) {
			s[0x0308 / 4] = 1u; /* CMD_FIFO_FLUSH */
			__builtin_arm_dsb(0xf);
			delay_for_interval(2, NSEC_PER_MSEC);
		}
	}

	uint16_t aoff = (uint16_t)(b1 ? 0x10u : 0x00u);
	uint8_t post_dp1 = 0, post_dp2 = 0;
	(void)swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0120u + aoff), &post_dp1);
	(void)swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0220u + aoff), &post_dp2);
	mic_wcd_last_dp1 = post_dp1;
	mic_wcd_last_dp2 = post_dp2;
	say("WCD9395 port=%u lane=%u b=%u->%u pre=%#x/%#x/%#x/%#x(ok=%#x) post=dp1:%#x/dp2:%#x mdp=%#x\n",
	    mport, lane, cur, b1, pre_ch, pre_si, pre_ln, pre_pc, rok, post_dp1, post_dp2,
	    s[(mbase + 0x04u + (b1 ? 0x40u : 0u)) / 4]);
}

static bool
mic_wcd939x_init(volatile uint32_t *s)
{
	uint32_t st = 0;
	uint8_t wcd_dev = 0;
	for (unsigned i = 0; i < 200u && wcd_dev == 0; i++) {
		st = s[0x1090 / 4]; /* SWRM_MCP_SLV_STATUS */
		for (unsigned d = 1u; d <= 11u; d++) {
			if (((st >> (d * 2u)) & 3u) == 1u) {
				uint32_t id2 = s[(0x0534 + d * 8u) / 4];
				if ((id2 & 0xffffu) == 0x0223u || wcd_dev == 0) {
					wcd_dev = (uint8_t)d;
				}
			}
		}
		if (wcd_dev == 0) {
			delay_for_interval(1, NSEC_PER_MSEC);
		}
	}
	say("VA SWR slv_st=%#x irq=%#x fifo=%#x, dev-ids", st, s[0x5000 / 4], s[0x5050 / 4]);
	for (unsigned m = 0; m < 5u; m++) {
		say(" %u:%#x/%#x", m, s[(0x0530 + m * 8) / 4], s[(0x0534 + m * 8) / 4]);
	}
	say(" (picked dev %u)\n", wcd_dev);
	if (wcd_dev == 0 && (st & 3u) == 1u) {
		uint8_t did[6] = {0};
		for (unsigned k = 0; k < 6u; k++) {
			(void)swr_rd_raw(s, 0u, (uint16_t)(0x0050 + k), &did[k]);
		}
		say("VA SWR dev0 DEVID=%02x %02x %02x %02x %02x %02x; assigning dev 1\n",
		    did[0], did[1], did[2], did[3], did[4], did[5]);
		(void)swr_wr_raw(s, 0u, 0x0046, 1u);
		delay_for_interval(5, NSEC_PER_MSEC);
		st = s[0x1090 / 4];
		say("VA SWR slv_st after assign: %#x\n", st);
		wcd_dev = 1u;
	}
	if (wcd_dev == 0) {
		snprintf(mic_wcd_diag, sizeof(mic_wcd_diag),
		    "WCD9395 diag: NO_SLV st=%#x irq=%#x fifo=%#x id1=%#x/%#x",
		    st, s[0x5000 / 4], s[0x5050 / 4], s[0x0530 / 4], s[0x0538 / 4]);
		return false;
	}
	mic_wcd_dev = wcd_dev;
	mic_swrm_base = s;

	uint8_t cid[4] = {0, 0, 0, 0};
	(void)swr_rd_raw(s, wcd_dev, 0x3401, &cid[0]);
	(void)swr_rd_raw(s, wcd_dev, 0x3402, &cid[1]);
	(void)swr_rd_raw(s, wcd_dev, 0x3403, &cid[2]);
	(void)swr_rd_raw(s, wcd_dev, 0x3404, &cid[3]);
	say("WCD9395 chip id: %02x %02x %02x %02x\n", cid[0], cid[1], cid[2], cid[3]);
	if (cid[0] == 0 && cid[1] == 0 && cid[2] == 0 && cid[3] == 0) {
		snprintf(mic_wcd_diag, sizeof(mic_wcd_diag),
		    "WCD9395 diag: CID_ZERO dev=%u st=%#x irq=%#x fifo=%#x",
		    wcd_dev, st, s[0x5000 / 4], s[0x5050 / 4]);
		say("WCD9395 CMD_FIFO read returned zeros; aborting WCD init\n");
		return false;
	}

	/* Analog bias precharge & release (10 ms HW req) */
	(void)swr_wr_raw(s, wcd_dev, 0x3001, 0xc0);
	delay_for_interval(10, NSEC_PER_MSEC);
	(void)swr_wr_raw(s, wcd_dev, 0x3001, 0x80);

	/* MICB1..4 noise filter & driver bias */
	static const uint16_t ctl1[] = { 0x306b, 0x306e, 0x3071, 0x3074 };
	static const uint16_t ctl2[] = { 0x306c, 0x306f, 0x3072, 0x3075 };
	for (unsigned i = 0; i < 4u; i++) {
		(void)swr_rmw(s, wcd_dev, ctl1[i], 0xe0, 0xe0);
		(void)swr_rmw(s, wcd_dev, ctl2[i], 0x07, 0x01);
	}

	/* TX clocks: TXD0..3 digital clks, ANA TX + DIV2, TXSCBIAS + TX0..3 ADC */
	(void)swr_wr_raw(s, wcd_dev, 0x3409, 0xf0);
	(void)swr_wr_raw(s, wcd_dev, 0x3408, 0x18);
	(void)swr_wr_raw(s, wcd_dev, 0x3417, 0x1f);

	/* MICB1..4 @ 2.7 V: MICB_ENABLE=1 (bits 7:6 = 0x40), VOUT=(2700-1000)/50 = 34 (0x22) */
	(void)swr_wr_raw(s, wcd_dev, 0x3022, 0x62);
	(void)swr_wr_raw(s, wcd_dev, 0x3023, 0x62);
	(void)swr_wr_raw(s, wcd_dev, 0x3025, 0x62);
	(void)swr_wr_raw(s, wcd_dev, 0x3026, 0x62);
	delay_for_interval(2, NSEC_PER_MSEC);

	/* FS_RATE_4P8, AMIC mux (ADC1<-AMIC1, ADC2<-AMIC2, ADC3<-AMIC3, ADC4<-AMIC4),
	 * NORMAL mode, SWR TX 9.6 MHz */
	(void)swr_wr_raw(s, wcd_dev, 0x3457, 0x02);
	(void)swr_wr_raw(s, wcd_dev, 0x3127, 0x19);
	(void)swr_wr_raw(s, wcd_dev, 0x3128, 0x1a);
	(void)swr_wr_raw(s, wcd_dev, 0x3410, 0x33);
	(void)swr_wr_raw(s, wcd_dev, 0x3411, 0x33);
	(void)swr_wr_raw(s, wcd_dev, 0x3405, 0x00);

	/* Enable ANA_TX_CH1..4 (preserve CH1/CH3 bit5=0x20, +12 dB gain=8, HPF init) */
	(void)swr_wr_raw(s, wcd_dev, 0x300e, 0xa8);
	(void)swr_wr_raw(s, wcd_dev, 0x300f, 0xe8);
	(void)swr_wr_raw(s, wcd_dev, 0x3010, 0xa8);
	(void)swr_wr_raw(s, wcd_dev, 0x3011, 0xe8);
	delay_for_interval(2, NSEC_PER_MSEC);
	(void)swr_wr_raw(s, wcd_dev, 0x300f, 0x88);
	(void)swr_wr_raw(s, wcd_dev, 0x3011, 0x88);

	uint32_t b0 = s[0x104c / 4] & 1u;
	mic_wcd939x_set_port_lane(2u, 2u);

	uint32_t b1 = s[0x104c / 4] & 1u;
	uint16_t aoff = (uint16_t)(b1 ? 0x10u : 0x00u);
	uint32_t maoff = b1 ? 0x40u : 0u;
	uint8_t post_ch = 0, mb1 = 0, rst = 0;
	(void)swr_rd_raw(s, wcd_dev, (uint16_t)(0x0120u + aoff), &post_ch);
	(void)swr_rd_raw(s, wcd_dev, 0x3022, &mb1);
	(void)swr_rd_raw(s, wcd_dev, 0x3406, &rst);
	snprintf(mic_wcd_diag, sizeof(mic_wcd_diag),
	    "WCD9395 diag: OK dev=%u cid=%02x%02x%02x%02x b=%u->%u pre=%#x/%#x/%#x/%#x post=dp1:%#x/dp2:%#x rst=%#x mb1=%#x mdp2=%#x",
	    wcd_dev, cid[0], cid[1], cid[2], cid[3], b0, b1,
	    mic_wcd_last_pre[0], mic_wcd_last_pre[1], mic_wcd_last_pre[2], mic_wcd_last_pre[3],
	    mic_wcd_last_dp1, mic_wcd_last_dp2, rst, mb1, s[(0x1224u + maoff) / 4]);
	say("%s\n", mic_wcd_diag);
	return true;
}

static void
mic_wcd939x_live_diag(void)
{
	if (!mic_wcd_present || mic_swrm_base == NULL || mic_wcd_dev == 0) {
		return;
	}
	volatile uint32_t *s = mic_swrm_base;
	uint32_t slv = s[0x1090 / 4];
	uint32_t b = s[0x104c / 4] & 1u;
	uint16_t aoff = (uint16_t)(b ? 0x10u : 0x00u);
	uint32_t maoff = b ? 0x40u : 0u;
	uint8_t dp1 = 0, dp2 = 0, mb1 = 0, si1 = 0, ln1 = 0;
	bool ok1 = swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0120u + aoff), &dp1);
	bool okd2 = swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0220u + aoff), &dp2);
	(void)swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0122u + aoff), &si1);
	(void)swr_rd_raw(s, mic_wcd_dev, (uint16_t)(0x0128u + aoff), &ln1);
	bool ok2 = swr_rd_raw(s, mic_wcd_dev, 0x3022, &mb1);
	say("WCD9395 live: slv=%#x b=%u dp1=%#x(%d) dp2=%#x(%d) si1=%#x ln1=%#x mb1=%#x(%d) mdp1=%#x mdp2=%#x\n",
	    slv, b, dp1, ok1 ? 1 : 0, dp2, okd2 ? 1 : 0, si1, ln1, mb1, ok2 ? 1 : 0,
	    s[(0x1124u + maoff) / 4], s[(0x1224u + maoff) / 4]);
}
