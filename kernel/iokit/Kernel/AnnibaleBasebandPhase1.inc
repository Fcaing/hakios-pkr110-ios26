/*
 * Phase 1.1 kernel helpers for AnnibaleBaseband.cpp (SM8750 MPSS / iOS 26.6.2 23G90).
 * Included inside AnnibaleBaseband.cpp under its static lock/bridge declarations.
 */

#define BB_WDS_C7_MAP_CAP 16u
struct bb_wds_c7_entry {
	uint8_t  used;
	uint8_t  slot;
	uint8_t  cid;
	uint16_t txn;
};
static struct bb_wds_c7_entry bb_wds_c7_map[BB_WDS_C7_MAP_CAP];
static uint32_t bb_wds_c7_cursor;

static inline uint8_t
bb_uim_session_type_to_slot(uint8_t session_type)
{
	return (session_type == 2u || session_type == 3u ||
	    session_type == 5u || session_type == 7u) ? 1u : 0u;
}

static void
bb_wds_c7_record_locked(uint8_t slot, uint8_t cid, uint16_t txn)
{
	uint32_t idx = BB_WDS_C7_MAP_CAP;
	for (uint32_t i = 0; i < BB_WDS_C7_MAP_CAP; i++) {
		if (!bb_wds_c7_map[i].used) {
			idx = i;
			break;
		}
	}
	if (idx == BB_WDS_C7_MAP_CAP) {
		idx = (bb_wds_c7_cursor++) % BB_WDS_C7_MAP_CAP;
	}
	bb_wds_c7_map[idx].used = 1u;
	bb_wds_c7_map[idx].slot = slot;
	bb_wds_c7_map[idx].cid = cid;
	bb_wds_c7_map[idx].txn = txn;
}

static bool
bb_wds_c7_take_locked(uint8_t slot, uint8_t cid, uint16_t txn)
{
	for (uint32_t i = 0; i < BB_WDS_C7_MAP_CAP; i++) {
		if (bb_wds_c7_map[i].used && bb_wds_c7_map[i].slot == slot &&
		    bb_wds_c7_map[i].cid == cid && bb_wds_c7_map[i].txn == txn) {
			bb_wds_c7_map[i].used = 0u;
			return true;
		}
	}
	return false;
}

static uint8_t bb_radio_ims_sys_mode_locked(uint8_t sub);

#include "AnnibaleBasebandPhase2.inc"

static bool
bb_should_strip_outbound_tlv(uint8_t service, uint16_t msg_id, uint8_t tag)
{
	if (service == 0x09u && msg_id == 0x0020u && (tag == 0x60u || tag == 0x61u)) {
		return true;
	}
	if (tag < 0x80u) {
		return false;
	}
	if (service == 0x03u) {
		switch (tag) {
		case 0xA0u: case 0xA1u: case 0xA2u: case 0xA3u:
		case 0xA4u: case 0xA5u: case 0xA6u: case 0xA7u: case 0xA8u:
		case 0xAFu: case 0xB0u: case 0xB2u: case 0xC0u: case 0xD1u: case 0xE0u:
			return true;
		default:
			return false;
		}
	}
	if (service == 0x01u) {
		switch (tag) {
		case 0x90u: case 0x91u: case 0x9Bu: case 0x9Cu:
		case 0xA1u: case 0xA2u: case 0xAAu: case 0xAEu:
		case 0xAFu: case 0xBDu: case 0xC1u: case 0xC2u:
		case 0xD0u: case 0xD1u: case 0xDDu:
			return true;
		default:
			return false;
		}
	}
	return false;
}

static uint32_t
bb_clean_outbound_sdu_locked(uint8_t slot, uint8_t cid, uint8_t service, uint8_t nas_sub,
    const uint8_t *sdu, uint32_t sdu_len, uint8_t *out, uint32_t out_room)
{
	if (sdu == NULL || out == NULL || sdu_len < BBQ_SDU_HDR || out_room < BBQ_SDU_HDR) {
		return 0u;
	}
	uint16_t orig_msg = (uint16_t)bbq_rd16(sdu + 3);
	uint16_t msg_id = orig_msg;
	if (service == 0x01u && orig_msg == 0x00c7u && sdu[0] == BBQ_REQUEST) {
		msg_id = 0x0028u;
		bb_wds_c7_record_locked(slot, cid, (uint16_t)bbq_rd16(sdu + 1));
	}
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= sdu_len) ? sdu_tlen : (sdu_len - BBQ_SDU_HDR);
	const uint8_t *in_tlvs = sdu + BBQ_SDU_HDR;

	out[0] = sdu[0];
	out[1] = sdu[1];
	out[2] = sdu[2];
	bbq_wr16(out + 3, msg_id);
	bbq_wr16(out + 5, 0u);

	uint32_t w = BBQ_SDU_HDR;
	uint32_t pos = 0u;
	bool saw_wms_ims = false;
	while (pos + 3u <= avail) {
		uint8_t tag = in_tlvs[pos];
		uint32_t vlen = bbq_rd16(in_tlvs + pos + 1u);
		if (pos + 3u + vlen > avail) {
			break;
		}
		if (sdu[0] == BBQ_REQUEST && bb_should_strip_outbound_tlv(service, msg_id, tag)) {
			bb_tlvs_stripped++;
			pos += 3u + vlen;
			continue;
		}
		if (w + 3u + vlen > out_room || w + 3u + vlen > BB_FRAME_MAX - BBQ_HDR) {
			return 0u;
		}
		if (service == 0x05u && msg_id == 0x0020u && tag == 0x13u) {
			saw_wms_ims = true;
		}
		memcpy(out + w, in_tlvs + pos, 3u + vlen);
		if (service == 0x03u && msg_id == 0x0003u && sdu[0] == BBQ_REQUEST &&
		    tag < 0x80u && vlen == 1u && nas_sub < 2u) {
			uint32_t wi = (uint32_t)tag >> 5;
			uint32_t bit = 1u << ((uint32_t)tag & 31u);
			if (out[w + 3u] != 0u) {
				bb_nas_ind_mask[nas_sub][wi] |= bit;
			} else if ((bb_nas_ind_mask[nas_sub][wi] & bit) != 0u) {
				out[w + 3u] = 1u;
			}
		}
		w += 3u + vlen;
		pos += 3u + vlen;
	}
	if (sdu[0] == BBQ_REQUEST && service == 0x05u && msg_id == 0x0020u && !saw_wms_ims &&
	    w + 4u <= out_room && w + 4u <= BB_FRAME_MAX - BBQ_HDR) {
		out[w++] = 0x13u; out[w++] = 0x01u; out[w++] = 0x00u; out[w++] = 0x00u;
		bb_wms_tlv13_added++;
	}
	bbq_wr16(out + 5, (uint16_t)(w - BBQ_SDU_HDR));
	if (service == 0x01u) {
		bb_wds_observe_tx_locked(slot, out, w);
	}
	return w;
}

static uint32_t bb_apple_blocked;

enum bb_apple_policy {
	BB_APPLE_PASS = 0,
	BB_APPLE_OK = 1,
	BB_APPLE_UNSUPP = 2,
};

static enum bb_apple_policy
bb_apple_msg_policy(uint8_t service, uint16_t msg_id)
{
	switch (service) {
	case 0x24u: /* PDC */
		if (msg_id == 0x0027u) {
			return BB_APPLE_UNSUPP;
		}
		return BB_APPLE_PASS;
	case 0x03u: /* NAS */
		if (msg_id == 0x00a1u || msg_id == 0x00e2u || msg_id == 0x010bu ||
		    msg_id == 0x1008u || msg_id == 0x555bu || msg_id == 0x5562u ||
		    msg_id == 0x556au || msg_id == 0x5576u || msg_id == 0x5577u ||
		    msg_id == 0x5578u) {
			return BB_APPLE_OK;
		}
		if ((msg_id >= 0x5556u && msg_id <= 0x557cu) ||
		    msg_id == 0x00ebu || msg_id == 0x00ecu ||
		    (msg_id >= 0x1002u && msg_id <= 0x1006u)) {
			return BB_APPLE_UNSUPP;
		}
		return BB_APPLE_PASS;
	case 0x01u: /* WDS */
		if (msg_id == 0x00cdu) {
			return BB_APPLE_UNSUPP;
		}
		if (msg_id == 0x555bu || msg_id == 0x5566u || msg_id == 0x5568u ||
		    msg_id == 0x5569u || msg_id == 0x5570u) {
			return BB_APPLE_OK;
		}
		if ((msg_id >= 0x5556u && msg_id <= 0x5572u) ||
		    msg_id == 0x00b1u || msg_id == 0x00e1u ||
		    (msg_id >= 0x00e5u && msg_id <= 0x00e8u) ||
		    msg_id == 0x0128u || msg_id == 0x0129u) {
			return BB_APPLE_UNSUPP;
		}
		return BB_APPLE_PASS;
	case 0x0bu: /* UIM */
		if (msg_id >= 0x5558u && msg_id <= 0x555fu) {
			return BB_APPLE_UNSUPP;
		}
		return BB_APPLE_PASS;
	case 0x2au: /* DSD */
		if (msg_id >= 0x5550u && msg_id <= 0x5553u) {
			return BB_APPLE_UNSUPP;
		}
		return BB_APPLE_PASS;
	case 0x09u: /* VOICE */
		if (msg_id == 0x5562u) {
			return BB_APPLE_OK;
		}
		return BB_APPLE_PASS;
	default:
		return BB_APPLE_PASS;
	}
}

static uint16_t
bb_nas_txn_alloc_locked(uint8_t sub, uint16_t slot, uint16_t orig_txn,
    uint16_t msg_id, uint8_t is_bind, uint8_t is_internal)
{
	if (++bb_nas_next_txn == 0u) {
		++bb_nas_next_txn;
	}
	uint16_t wire_txn = bb_nas_next_txn;
	unsigned idx = BB_NAS_MUX_TXNS;
	for (unsigned i = 0u; i < BB_NAS_MUX_TXNS; i++) {
		unsigned cand = (bb_nas_txn_cursor + i) % BB_NAS_MUX_TXNS;
		if (!bb_nas_txns[cand].used) {
			idx = cand;
			bb_nas_txn_cursor = (uint16_t)((cand + 1u) % BB_NAS_MUX_TXNS);
			break;
		}
	}
	if (idx == BB_NAS_MUX_TXNS) {
		idx = bb_nas_txn_cursor % BB_NAS_MUX_TXNS;
		bb_nas_txn_cursor = (uint16_t)((idx + 1u) % BB_NAS_MUX_TXNS);
		bb_nas_txn_evicted++;
	}
	bb_nas_txns[idx].used = 1u;
	bb_nas_txns[idx].sub = sub & 1u;
	bb_nas_txns[idx].is_bind = is_bind;
	bb_nas_txns[idx].is_internal = is_internal;
	bb_nas_txns[idx].slot = slot;
	bb_nas_txns[idx].orig_txn = orig_txn;
	bb_nas_txns[idx].wire_txn = wire_txn;
	bb_nas_txns[idx].msg_id = msg_id;
	return wire_txn;
}

enum bb_radio_rat {
	BB_RAT_NONE = 0,
	BB_RAT_GSM = 1,
	BB_RAT_WCDMA = 2,
	BB_RAT_LTE = 3,
	BB_RAT_NR5G_NSA = 4,
	BB_RAT_NR5G_SA = 5,
};

#define BB_RADIO_SIG_UNAVAIL (-32768)
#define BB_RADIO_BAR_HYST_DBM 2

struct bb_radio_obs_state {
	uint32_t srv_status[2];
	uint32_t rat_code[2];
	uint32_t endc_avail[2];
	uint32_t dcnr_restrict[2];
	uint32_t lte_sig_valid[2];
	uint32_t nr_sig_valid[2];
	int32_t  lte_rsrp[2];
	int32_t  nr_rsrp[2];
	uint32_t sig_bars[2];
	uint32_t endc_drop_streak[2];
	uint32_t rat_jitter_suppressed;
	uint32_t sa_guard_hits;
	uint32_t prev_4e_len[2];
};
static struct bb_radio_obs_state bb_radio_obs = {
	.lte_rsrp = { BB_RADIO_SIG_UNAVAIL, BB_RADIO_SIG_UNAVAIL },
	.nr_rsrp = { BB_RADIO_SIG_UNAVAIL, BB_RADIO_SIG_UNAVAIL },
};

static void
bb_radio_reset_locked(void)
{
	memset(&bb_radio_obs, 0, sizeof(bb_radio_obs));
	for (uint32_t s = 0; s < 2u; s++) {
		bb_radio_obs.lte_rsrp[s] = BB_RADIO_SIG_UNAVAIL;
		bb_radio_obs.nr_rsrp[s] = BB_RADIO_SIG_UNAVAIL;
	}
}

static uint8_t
bb_radio_ims_sys_mode_locked(uint8_t sub)
{
	if (sub >= 2u || bb_radio_obs.srv_status[sub] != 2u) {
		return 0u;
	}
	uint32_t rat = bb_radio_obs.rat_code[sub];
	if (rat == BB_RAT_NR5G_SA) {
		return 0x0Cu;
	}
	if (rat == BB_RAT_LTE || rat == BB_RAT_NR5G_NSA) {
		return 0x08u;
	}
	return 0u;
}

static uint32_t
bb_radio_rsrp_to_bars(int32_t rsrp)
{
	if (rsrp == BB_RADIO_SIG_UNAVAIL || rsrp < -140) return 0u;
	if (rsrp >= -85) return 4u;
	if (rsrp >= -95) return 3u;
	if (rsrp >= -105) return 2u;
	if (rsrp >= -115) return 1u;
	return 0u;
}

static uint32_t
bb_radio_rsrp_to_bars_hyst(int32_t rsrp, uint32_t prev_bars)
{
	uint32_t raw = bb_radio_rsrp_to_bars(rsrp);
	if (prev_bars == 0u || prev_bars > 4u ||
	    rsrp == BB_RADIO_SIG_UNAVAIL || rsrp < -140 ||
	    raw >= prev_bars || (prev_bars - raw) >= 2u) {
		return raw;
	}
	int32_t hold_min = -140;
	if (prev_bars == 4u) hold_min = -85 - BB_RADIO_BAR_HYST_DBM;
	else if (prev_bars == 3u) hold_min = -95 - BB_RADIO_BAR_HYST_DBM;
	else if (prev_bars == 2u) hold_min = -105 - BB_RADIO_BAR_HYST_DBM;
	else if (prev_bars == 1u) hold_min = -115 - BB_RADIO_BAR_HYST_DBM;
	return (rsrp >= hold_min) ? prev_bars : raw;
}

static void
bb_radio_recompute_bars_locked(uint8_t sub, bool allow_hyst)
{
	int32_t best = BB_RADIO_SIG_UNAVAIL;
	if (bb_radio_obs.nr_sig_valid[sub] && bb_radio_obs.lte_sig_valid[sub]) {
		int32_t nr_r = bb_radio_obs.nr_rsrp[sub];
		int32_t lte_r = bb_radio_obs.lte_rsrp[sub];
		if (bb_radio_obs.rat_code[sub] == BB_RAT_NR5G_SA) best = nr_r;
		else if (bb_radio_obs.rat_code[sub] == BB_RAT_LTE) best = lte_r;
		else best = (nr_r < -115 && lte_r > nr_r) ? lte_r : nr_r;
	} else if (bb_radio_obs.nr_sig_valid[sub]) {
		best = bb_radio_obs.nr_rsrp[sub];
	} else if (bb_radio_obs.lte_sig_valid[sub]) {
		best = bb_radio_obs.lte_rsrp[sub];
	}
	uint32_t prev = bb_radio_obs.sig_bars[sub];
	bb_radio_obs.sig_bars[sub] = allow_hyst ?
	    bb_radio_rsrp_to_bars_hyst(best, prev) : bb_radio_rsrp_to_bars(best);
}

static void
bb_log_nas_tlvs_locked(const char *kind, uint8_t sub, uint16_t msg_id, const uint8_t *sdu, uint32_t len)
{
	static const char hx[] = "0123456789abcdef";
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	char line[220];
	size_t o = 0;
	uint32_t off = 0;
	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vl = bbq_rd16(tlvs + off + 1u);
		if (off + 3u + vl > avail) break;
		uint32_t show = (vl <= 6u) ? vl : 4u;
		char one[36];
		int p = snprintf(one, sizeof(one), "%s%02x(%u)=", o ? " " : "", (unsigned)tag, vl);
		if (p < 0) break;
		for (uint32_t i = 0; i < show && (size_t)p + 3u < sizeof(one); i++) {
			uint8_t b = tlvs[off + 3u + i];
			one[p++] = hx[(b >> 4) & 0xfu];
			one[p++] = hx[b & 0xfu];
		}
		one[p] = '\0';
		if (o + (size_t)p >= sizeof(line)) {
			line[o] = '\0';
			IOLog("annibale-bb: %s sub=%u msg=0x%04x len=%u %s\n", kind, (unsigned)sub, (unsigned)msg_id, len, line);
			o = 0;
			p = snprintf(one, sizeof(one), "%02x(%u)=", (unsigned)tag, vl);
			for (uint32_t i = 0; i < show && (size_t)p + 3u < sizeof(one); i++) {
				uint8_t b = tlvs[off + 3u + i];
				one[p++] = hx[(b >> 4) & 0xfu];
				one[p++] = hx[b & 0xfu];
			}
			one[p] = '\0';
		}
		memcpy(line + o, one, (size_t)p);
		o += (size_t)p;
		off += 3u + vl;
	}
	line[o] = '\0';
	IOLog("annibale-bb: %s sub=%u msg=0x%04x len=%u %s\n", kind, (unsigned)sub, (unsigned)msg_id, len, line);
}

static void
bb_radio_observe_nas_locked(uint8_t sub, const uint8_t *sdu, uint32_t len)
{
	if (sub >= 2u || sdu == NULL || len < BBQ_SDU_HDR) {
		return;
	}
	uint8_t flags = sdu[0];
	uint16_t msg_id = (uint16_t)bbq_rd16(sdu + 3);
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint32_t vl = 0u;
	const uint8_t *v;

	if (msg_id == 0x004du || msg_id == 0x004eu) {
		bool is_ind = (flags == BBQ_INDICATION);
		if (!is_ind && (v = bbq_tlv(tlvs, avail, 0x02u, &vl)) != NULL && (vl < 4u || bbq_rd16(v) != 0u)) {
			return;
		}
		uint8_t g = 0xffu, w = 0xffu, l = 0xffu, n = 0xffu;
		uint32_t endc = bb_radio_obs.endc_avail[sub], dcnr = bb_radio_obs.dcnr_restrict[sub];
		if ((v = bbq_tlv(tlvs, avail, 0x12u, &vl)) != NULL && vl >= 1u) g = v[0];
		if ((v = bbq_tlv(tlvs, avail, 0x13u, &vl)) != NULL && vl >= 1u) w = v[0];
		if ((v = bbq_tlv(tlvs, avail, 0x14u, &vl)) != NULL && vl >= 1u) l = v[0];
		if ((v = bbq_tlv(tlvs, avail, is_ind ? 0x4cu : 0x4au, &vl)) != NULL && vl >= 1u) n = v[0];
		else if (is_ind && msg_id == 0x004du && (v = bbq_tlv(tlvs, avail, 0x4au, &vl)) != NULL && vl >= 1u) n = v[0];
		if ((v = bbq_tlv(tlvs, avail, is_ind ? 0x50u : 0x4eu, &vl)) != NULL && vl >= 1u) endc = (v[0] != 0u) ? 1u : 0u;
		if ((v = bbq_tlv(tlvs, avail, is_ind ? 0x51u : 0x4fu, &vl)) != NULL && vl >= 1u) dcnr = (v[0] != 0u) ? 1u : 0u;
		uint32_t rat = BB_RAT_NONE, srv = 0u;
		if (n == 2u) { rat = BB_RAT_NR5G_SA; srv = 2u; }
		else if (l == 2u) { rat = (endc && !dcnr) ? BB_RAT_NR5G_NSA : BB_RAT_LTE; srv = 2u; }
		else if (w == 2u) { rat = BB_RAT_WCDMA; srv = 2u; }
		else if (g == 2u) { rat = BB_RAT_GSM; srv = 2u; }
		else if (n == 1u || l == 1u || w == 1u || g == 1u) { srv = 1u; }
		if (g != 0xffu || w != 0xffu || l != 0xffu || n != 0xffu) {
			uint32_t prev_rat = bb_radio_obs.rat_code[sub];
			if (is_ind && l == 2u && n != 2u && rat == BB_RAT_LTE &&
			    prev_rat == BB_RAT_NR5G_NSA && dcnr == 0u &&
			    bb_radio_obs.nr_sig_valid[sub] && bb_radio_obs.nr_rsrp[sub] >= -110) {
				if (++bb_radio_obs.endc_drop_streak[sub] < 2u) {
					rat = BB_RAT_NR5G_NSA;
					endc = 1u;
					bb_radio_obs.rat_jitter_suppressed++;
				} else {
					bb_radio_obs.endc_drop_streak[sub] = 0u;
				}
			} else {
				bb_radio_obs.endc_drop_streak[sub] = 0u;
			}
			static uint32_t bb_radio_log_cnt, bb_4e_tlv_log_cnt;
			bool st_chg = (bb_radio_obs.srv_status[sub] != srv || prev_rat != rat ||
			    bb_radio_obs.endc_avail[sub] != endc || bb_radio_obs.dcnr_restrict[sub] != dcnr);
			if (st_chg && bb_radio_log_cnt < 32u) {
				bb_radio_log_cnt++;
				IOLog("annibale-bb: radio sub=%u msg=0x%04x len=%u lte=%u nr=%u endc=%u dcnr=%u rat=%u->%u\n",
				    (unsigned)sub, (unsigned)msg_id, len, (unsigned)l, (unsigned)n, endc, dcnr, prev_rat, rat);
			}
			if ((st_chg || bb_radio_obs.prev_4e_len[sub] != len) && bb_4e_tlv_log_cnt < 16u) {
				bb_4e_tlv_log_cnt++;
				bb_log_nas_tlvs_locked("nas4e", sub, msg_id, sdu, len);
			}
			bb_radio_obs.prev_4e_len[sub] = len;
			bb_radio_obs.srv_status[sub] = srv;
			bb_radio_obs.rat_code[sub] = rat;
			bb_radio_obs.endc_avail[sub] = endc;
			bb_radio_obs.dcnr_restrict[sub] = dcnr;
			if (srv == 2u && rat == BB_RAT_LTE) {
				bb_radio_obs.nr_sig_valid[sub] = 0u;
				bb_radio_obs.nr_rsrp[sub] = BB_RADIO_SIG_UNAVAIL;
				bb_radio_recompute_bars_locked(sub, false);
			}
		}
	} else if (msg_id == 0x0024u) {
		if ((v = bbq_tlv(tlvs, avail, 0x01u, &vl)) != NULL && vl >= 5u && vl == 5u + (uint32_t)v[4]) {
			if (v[0] == 1u) {
				uint32_t best = BB_RAT_NONE;
				for (uint8_t i = 0; i < v[4]; i++) {
					uint8_t rt = v[5u + i];
					if (rt == 0x0cu) { best = BB_RAT_NR5G_SA; break; }
					else if (rt == 0x08u) best = BB_RAT_LTE;
					else if (rt == 0x05u && best < BB_RAT_WCDMA) best = BB_RAT_WCDMA;
					else if (rt == 0x04u && best == BB_RAT_NONE) best = BB_RAT_GSM;
				}
				if (best == BB_RAT_LTE && bb_radio_obs.rat_code[sub] == BB_RAT_NR5G_SA && bb_radio_obs.nr_sig_valid[sub]) {
					best = BB_RAT_NR5G_SA;
					bb_radio_obs.sa_guard_hits++;
					bb_radio_obs.rat_jitter_suppressed++;
				}
				bb_radio_obs.srv_status[sub] = 2u;
				if (best != BB_RAT_NONE) bb_radio_obs.rat_code[sub] = best;
			} else if (v[0] == 0u) {
				bb_radio_obs.srv_status[sub] = 0u;
				bb_radio_obs.rat_code[sub] = BB_RAT_NONE;
				bb_radio_obs.sig_bars[sub] = 0u;
			}
		}
	} else if (msg_id == 0x004fu || msg_id == 0x0051u) {
		if (flags == BBQ_RESPONSE && (v = bbq_tlv(tlvs, avail, 0x02u, &vl)) != NULL && (vl < 4u || bbq_rd16(v) != 0u)) {
			return;
		}
		bool changed = false;
		if ((v = bbq_tlv(tlvs, avail, 0x14u, &vl)) != NULL && vl >= 6u) {
			int32_t rsrp = (int32_t)(int16_t)bbq_rd16(v + 2u);
			if (rsrp >= -140 && rsrp <= -40) { bb_radio_obs.lte_rsrp[sub] = rsrp; bb_radio_obs.lte_sig_valid[sub] = 1u; }
			else { bb_radio_obs.lte_sig_valid[sub] = 0u; bb_radio_obs.lte_rsrp[sub] = BB_RADIO_SIG_UNAVAIL; }
			changed = true;
		}
		if ((v = bbq_tlv(tlvs, avail, 0x17u, &vl)) != NULL && vl >= 4u) {
			int32_t rsrp = (int32_t)(int16_t)bbq_rd16(v);
			if (rsrp >= -156 && rsrp <= -31) { bb_radio_obs.nr_rsrp[sub] = rsrp; bb_radio_obs.nr_sig_valid[sub] = 1u; }
			else { bb_radio_obs.nr_sig_valid[sub] = 0u; bb_radio_obs.nr_rsrp[sub] = BB_RADIO_SIG_UNAVAIL; }
			changed = true;
		}
		if (changed) {
			bb_radio_recompute_bars_locked(sub, true);
			static uint32_t bb_sig_log_cnt;
			if (bb_sig_log_cnt < 8u) {
				bb_sig_log_cnt++;
				IOLog("annibale-bb: sig sub=%u msg=0x%04x lte_rsrp=%d nr_rsrp=%d bars=%u\n",
				    (unsigned)sub, (unsigned)msg_id, bb_radio_obs.lte_rsrp[sub],
				    bb_radio_obs.nr_rsrp[sub], bb_radio_obs.sig_bars[sub]);
			}
		}
	} else if (msg_id == 0x0068u) {
		static uint32_t bb_68_log_cnt;
		if (bb_68_log_cnt < 8u) {
			bb_68_log_cnt++;
			bb_log_nas_tlvs_locked("nas68", sub, msg_id, sdu, len);
		}
	} else if (msg_id == 0x0074u) {
		static uint32_t bb_74_log_cnt;
		if (bb_74_log_cnt < 8u) {
			bb_74_log_cnt++;
			bb_log_nas_tlvs_locked("nas74", sub, msg_id, sdu, len);
		}
	}
}

struct bb_dsds_guard_state {
	uint8_t  uim_present_mask;
	uint8_t  uim_absent_mask;
	uint8_t  uim_cand_present;
	uint8_t  uim_cand_absent;
	uint8_t  uim_agree_cnt;
	uint8_t  uim_confirmed;
	uint8_t  uim_obs_cnt;
	uint8_t  uim_parse_fail;
	uint8_t  applied_mask;
	uint8_t  desired_mask;
	uint8_t  sent_pending;
	uint32_t triggers;
	uint32_t call_defers;
};
static struct bb_dsds_guard_state bb_dsds_guard;

static void
bb_dsds_reset_locked(void)
{
	memset(&bb_dsds_guard, 0, sizeof(bb_dsds_guard));
}

static bool
bb_dsds_parse_uim_slots_tlv(const uint8_t *v, uint32_t vl, uint8_t *pres_out, uint8_t *abs_out)
{
	if (v == NULL || vl < 1u || v[0] < 2u) return false;
	uint8_t nslots = v[0];
	uint32_t off = 1u;
	uint8_t pres = 0u, abs_m = 0u;
	for (uint8_t s = 0u; s < nslots && s < 4u; s++) {
		if (off + 10u > vl) return false;
		uint32_t card_st = (uint32_t)v[off] | ((uint32_t)v[off + 1u] << 8) |
		    ((uint32_t)v[off + 2u] << 16) | ((uint32_t)v[off + 3u] << 24);
		uint8_t id_len = v[off + 9u];
		off += 10u;
		if (off + (uint32_t)id_len > vl) return false;
		off += (uint32_t)id_len;
		if (s < 2u) {
			if (card_st == 2u) pres |= (uint8_t)(1u << s);
			else if (card_st == 1u || card_st == 3u) abs_m |= (uint8_t)(1u << s);
		}
	}
	if ((pres | abs_m) != 0x03u) return false;
	*pres_out = pres;
	*abs_out = abs_m;
	return true;
}

static bool
bb_dsds_parse_uim_cards_block(const uint8_t *v, uint32_t vl, uint32_t start_off, uint8_t ncards,
    uint8_t *pres_out, uint8_t *abs_out)
{
	if (v == NULL || ncards < 2u) return false;
	uint32_t off = start_off;
	uint8_t pres = 0u, abs_m = 0u;
	for (uint8_t c = 0u; c < ncards && c < 4u; c++) {
		if (off + 6u > vl) return false;
		uint8_t cstate = v[off], napps = v[off + 5u];
		off += 6u;
		for (uint8_t a = 0u; a < napps; a++) {
			if (off + 7u > vl) return false;
			uint8_t aid_len = v[off + 6u];
			uint32_t step = 7u + (uint32_t)aid_len + 7u;
			if (off + step > vl) return false;
			off += step;
		}
		if (c < 2u) {
			if (cstate == 1u) pres |= (uint8_t)(1u << c);
			else if (cstate == 0u || cstate == 2u) abs_m |= (uint8_t)(1u << c);
		}
	}
	if ((pres | abs_m) != 0x03u) return false;
	*pres_out = pres;
	*abs_out = abs_m;
	return true;
}

static void
bb_dsds_observe_uim_sdu_locked(const uint8_t *sdu, uint32_t len)
{
	if (sdu == NULL || len < BBQ_SDU_HDR) return;
	uint8_t flags = sdu[0];
	uint16_t msg_id = (uint16_t)bbq_rd16(sdu + 3);
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint32_t vl = 0u;
	const uint8_t *v;
	uint8_t pres = 0u, abs_m = 0u;
	bool parsed = false;

	if ((flags == BBQ_RESPONSE && msg_id == 0x0047u) || (flags == BBQ_INDICATION && msg_id == 0x0048u)) {
		if (flags == BBQ_RESPONSE && ((v = bbq_tlv(tlvs, avail, 0x02u, &vl)) == NULL || vl < 4u || bbq_rd16(v) != 0u)) return;
		if ((v = bbq_tlv(tlvs, avail, 0x10u, &vl)) != NULL) parsed = bb_dsds_parse_uim_slots_tlv(v, vl, &pres, &abs_m);
	} else if ((flags == BBQ_RESPONSE && msg_id == 0x002fu) || (flags == BBQ_INDICATION && msg_id == 0x0032u)) {
		bool is_ind = (flags == BBQ_INDICATION);
		if (!is_ind && ((v = bbq_tlv(tlvs, avail, 0x02u, &vl)) == NULL || vl < 4u || bbq_rd16(v) != 0u)) return;
		if ((v = bbq_tlv(tlvs, avail, is_ind ? 0x12u : 0x13u, &vl)) != NULL && vl >= 3u) {
			uint32_t off = 1u + 2u * (uint32_t)v[0];
			if (off < vl) {
				off += 1u + 2u * (uint32_t)v[off];
				if (off < vl) parsed = bb_dsds_parse_uim_cards_block(v, vl, off + 1u, v[off], &pres, &abs_m);
			}
		}
		if (!parsed && (v = bbq_tlv(tlvs, avail, 0x10u, &vl)) != NULL && vl >= 9u) {
			parsed = bb_dsds_parse_uim_cards_block(v, vl, 9u, v[8], &pres, &abs_m);
		}
	} else {
		return;
	}
	if (bb_dsds_guard.uim_obs_cnt < 255u) bb_dsds_guard.uim_obs_cnt++;
	if (!parsed || (pres | abs_m) != 0x03u || (pres & abs_m) != 0u) {
		if (bb_dsds_guard.uim_parse_fail < 255u) bb_dsds_guard.uim_parse_fail++;
		if (bb_dsds_guard.uim_parse_fail <= 4u) {
			IOLog("annibale-bb: dsds uim parse_fail msg=0x%04x fl=0x%x len=%u parsed=%d p=0x%x a=0x%x\n",
			    (unsigned)msg_id, (unsigned)flags, len, parsed ? 1 : 0, (unsigned)pres, (unsigned)abs_m);
		}
		return;
	}
	uint8_t prev_conf = bb_dsds_guard.uim_confirmed;
	if (bb_dsds_guard.uim_cand_present == pres && bb_dsds_guard.uim_cand_absent == abs_m) {
		if (bb_dsds_guard.uim_agree_cnt < 255u) bb_dsds_guard.uim_agree_cnt++;
	} else {
		bb_dsds_guard.uim_cand_present = pres;
		bb_dsds_guard.uim_cand_absent = abs_m;
		bb_dsds_guard.uim_agree_cnt = 1u;
	}
	bool auth_002f = (flags == BBQ_RESPONSE && msg_id == 0x002fu && (pres == 0x01u || pres == 0x02u));
	if (bb_dsds_guard.uim_agree_cnt >= 2u || auth_002f) {
		bb_dsds_guard.uim_present_mask = pres;
		bb_dsds_guard.uim_absent_mask = abs_m;
		bb_dsds_guard.uim_confirmed = 1u;
		bb_dsds_guard.desired_mask = (pres == 0x01u || pres == 0x02u || pres == 0x03u) ? pres : 0u;
	}
	if (bb_dsds_guard.uim_agree_cnt == 1u || (!prev_conf && bb_dsds_guard.uim_confirmed)) {
		IOLog("annibale-bb: dsds uim msg=0x%04x fl=0x%x p=0x%x a=0x%x agree=%u conf=%u\n",
		    (unsigned)msg_id, (unsigned)flags, (unsigned)pres, (unsigned)abs_m,
		    (unsigned)bb_dsds_guard.uim_agree_cnt, (unsigned)bb_dsds_guard.uim_confirmed);
	}
}

static uint8_t
bb_dsds_compute_desired_mask_locked(void)
{
	if (!bb_dsds_guard.uim_confirmed) return 0u;
	if (bb_dsds_guard.uim_present_mask == 0x01u && bb_dsds_guard.uim_absent_mask == 0x02u) return 0x01u;
	if (bb_dsds_guard.uim_present_mask == 0x02u && bb_dsds_guard.uim_absent_mask == 0x01u) return 0x02u;
	if (bb_dsds_guard.uim_present_mask == 0x03u &&
	    (bb_dsds_guard.applied_mask == 1u || bb_dsds_guard.applied_mask == 2u)) return 0x03u;
	return 0u;
}

static bool
bb_dsds_should_send_004b_locked(uint8_t *want_out)
{
	uint8_t want = bb_dsds_compute_desired_mask_locked();
	bb_dsds_guard.desired_mask = want;
	if (want == 0u || want == bb_dsds_guard.applied_mask || bb_dsds_guard.sent_pending) {
		return false;
	}
	if (!bb_dms_op_mode_valid || bb_dms_op_mode != 0u ||
	    !bb_nas_pool_used[0] || bb_nas_shared_port[0] == NULL) {
		return false;
	}
	if (bb_active_call_depth != 0u) {
		bb_dsds_guard.call_defers++;
		return false;
	}
	*want_out = want;
	return true;
}

static void
bb_dsds_build_nas_004b_sdu(uint16_t wire_txn, uint8_t active_mask, uint8_t out[18])
{
	memset(out, 0, 18u);
	out[0] = BBQ_REQUEST;
	bbq_wr16(out + 1, wire_txn);
	bbq_wr16(out + 3, 0x004bu);
	bbq_wr16(out + 5, 11u);
	out[7] = 0x14u;
	out[8] = 8u;
	out[9] = 0u;
	out[10] = active_mask;
}

static void
bb_track_call_depth_locked(uint8_t service, uint16_t msg_id, const uint8_t *sdu, uint32_t len)
{
	if (len < BBQ_SDU_HDR || sdu[0] != BBQ_REQUEST) return;
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	if (service == 0xe1u && msg_id == 0x0033u) {
		uint32_t vl = 0u;
		const uint8_t *v = bbq_tlv(tlvs, avail, 0x01u, &vl);
		if (v != NULL && vl >= 1u) {
			uint32_t cst = (vl >= 4u) ? ((uint32_t)v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24)) : (uint32_t)v[0];
			if (cst == 0u) {
				if (bb_active_call_depth < 0xffu) bb_active_call_depth++;
			} else if ((cst == 2u || cst == 4u) && bb_active_call_depth > 0u) {
				bb_active_call_depth--;
			}
		}
	}
}

struct bb_nas33_int_state {
	uint8_t  pending;
	uint8_t  sub;
	uint8_t  usage_pref;
	uint8_t  srv_domain;
	uint8_t  nr5g_disable;
	uint8_t  auto_sent_mask;
	uint8_t  fallback_stage;
	uint16_t mode_pref;
	uint32_t tx_cnt;
	uint32_t ok_cnt;
	uint32_t err_cnt;
};
static struct bb_nas33_int_state bb_nas33_int_req;

static uint32_t
bb_build_nas_0033_sdu(uint16_t wire_txn, uint8_t usage_pref, uint8_t srv_domain,
    uint16_t mode_pref, uint8_t nr5g_disable, uint8_t out[48])
{
	memset(out, 0, 48u);
	out[0] = BBQ_REQUEST;
	bbq_wr16(out + 1, wire_txn);
	bbq_wr16(out + 3, 0x0033u);
	uint32_t w = BBQ_SDU_HDR;
	/* TLV 0x17: change_duration = 0x00 (POWER_CYCLE, never writes NV/EFS) */
	out[w++] = 0x17u; out[w++] = 1u; out[w++] = 0u; out[w++] = 0x00u;
	if (mode_pref != 0u) {
		out[w++] = 0x11u; out[w++] = 2u; out[w++] = 0u;
		out[w++] = (uint8_t)(mode_pref & 0xffu);
		out[w++] = (uint8_t)(mode_pref >> 8);
	}
	if (srv_domain != 0xffu) {
		out[w++] = 0x18u; out[w++] = 4u; out[w++] = 0u;
		out[w++] = srv_domain; out[w++] = 0u; out[w++] = 0u; out[w++] = 0u;
	}
	(void)usage_pref; /* Rejected by SM8750 MPSS on 0x0033; omit */
	if (nr5g_disable != 0xffu) {
		out[w++] = 0x32u; out[w++] = 1u; out[w++] = 0u;
		out[w++] = nr5g_disable;
	}
	bbq_wr16(out + 5, (uint16_t)(w - BBQ_SDU_HDR));
	return w;
}
