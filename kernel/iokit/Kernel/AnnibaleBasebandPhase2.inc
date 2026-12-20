/*
 * Phase 2 kernel helpers for AnnibaleBaseband.cpp (SMS + VoLTE/VoNR + WDS 0x5561 Proxy-DAD).
 * Included from AnnibaleBasebandPhase1.inc inside AnnibaleBaseband.cpp under bb_lock.
 */

static uint32_t bb_wms_tlv13_added;
static uint32_t bb_nas_ims_voice_fixups;
static uint8_t bb_nas_ims_73_seen[2];
static uint8_t bb_nas_ims_pref_valid[2];
static uint32_t bb_nas_ims_73_synth;
static uint32_t bb_nas_ims_74_synth;
static uint32_t bb_wds_5561_tx;
static uint32_t bb_wds_dad_events;

struct bb_wds_slot_track {
	uint8_t mux_id;
	uint8_t ip_ver; /* 4 or 6 */
	uint8_t up;
};
static struct bb_wds_slot_track bb_wds_track[BBQ_MAX_CLIENTS];

#define BB_WDS_PDP_MAX 4u
struct bb_wds_dad_entry {
	uint8_t valid;
	uint8_t addr[16];
};
static struct bb_wds_dad_entry bb_wds_dad_last[BB_WDS_PDP_MAX];

static void
bb_wds_reset_locked(void)
{
	memset(bb_wds_track, 0, sizeof(bb_wds_track));
	memset(bb_wds_dad_last, 0, sizeof(bb_wds_dad_last));
}

static bool
bb_ipv6_is_global_unicast(const uint8_t addr[16])
{
	if (addr == NULL || addr[0] == 0xFFu ||
	    (addr[0] == 0xFEu && (addr[1] & 0xC0u) == 0x80u)) {
		return false;
	}
	uint8_t hi15 = 0u;
	for (uint32_t i = 0u; i < 15u; i++) hi15 |= addr[i];
	return !(hi15 == 0u && addr[15] <= 1u);
}

static void
bb_fixup_nas_ims_pref(uint8_t sub, uint32_t cid, uint16_t msg, const uint8_t *sdu, uint32_t len,
    uint8_t target_tlv, uint8_t *dst, uint32_t dst_room, const uint8_t **out_sdu, uint32_t *out_len)
{
	(void)cid;
	if (sub >= 2u) return;
	if (msg == 0x0073u) bb_nas_ims_73_seen[sub] = 1u;
	if (len < BBQ_SDU_HDR || len > dst_room || dst == NULL) return;
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	bool res_ok = true;
	if (msg == 0x0073u) {
		uint32_t rvl = 0u;
		const uint8_t *rv = bbq_tlv(tlvs, avail, 0x02u, &rvl);
		res_ok = (rv != NULL && rvl >= 4u && bbq_rd16(rv) == 0u);
	}
	if (msg == 0x0074u || res_ok) {
		for (uint32_t off = 0u; off + 3u <= avail; ) {
			uint8_t tag = tlvs[off];
			uint32_t vlen = bbq_rd16(tlvs + off + 1u);
			if (off + 3u + vlen > avail) break;
			if (tag == target_tlv && vlen == 9u) {
				const uint8_t *v = tlvs + off + 3u;
				uint8_t sm = v[0];
				if (sm == 0x08u || sm == 0x0Cu) {
					uint8_t any = (uint8_t)(v[1] | v[2] | v[3] | v[4] | v[5] | v[6] | v[7] | v[8]);
					if (any != 0u) {
						bb_nas_ims_pref_valid[sub] = 1u;
						if ((v[1] & 0x01u) == 0u) {
							if (dst != sdu) memcpy(dst, sdu, len);
							dst[BBQ_SDU_HDR + off + 3u + 1u] |= 0x01u;
							*out_sdu = dst;
							*out_len = len;
							bb_nas_ims_voice_fixups++;
						}
						return;
					}
				}
				break;
			}
			off += 3u + vlen;
		}
	}
	if (msg == 0x0073u) {
		uint8_t sm = bb_radio_ims_sys_mode_locked(sub);
		if (sm != 0u && dst_room >= 26u) {
			dst[0] = sdu[0];
			dst[1] = sdu[1];
			dst[2] = sdu[2];
			dst[3] = sdu[3];
			dst[4] = sdu[4];
			bbq_wr16(dst + 5u, 19u);
			static const uint8_t tlv02[7] = { 0x02u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
			memcpy(dst + 7u, tlv02, 7u);
			memset(dst + 14u, 0, 12u);
			dst[14] = 0x10u;
			dst[15] = 0x09u;
			dst[16] = 0x00u;
			dst[17] = sm;
			dst[18] = 0x03u;
			*out_sdu = dst;
			*out_len = 26u;
			bb_nas_ims_pref_valid[sub] = 1u;
			bb_nas_ims_73_synth++;
		}
	}
}

static void
bb_wds_observe_tx_locked(uint8_t slot, const uint8_t *sdu, uint32_t len)
{
	if (slot >= BBQ_MAX_CLIENTS || sdu == NULL || len < BBQ_SDU_HDR || sdu[0] != BBQ_REQUEST) return;
	uint16_t msg_id = (uint16_t)bbq_rd16(sdu + 3);
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint32_t vl = 0u;
	if (msg_id == 0x00A2u) {
		const uint8_t *v = bbq_tlv(tlvs, avail, 0x11u, &vl);
		if (v != NULL && vl >= 1u) bb_wds_track[slot].mux_id = v[0];
	} else if (msg_id == 0x004Du) {
		const uint8_t *v = bbq_tlv(tlvs, avail, 0x01u, &vl);
		if (v != NULL && vl >= 1u && (v[0] == 4u || v[0] == 6u)) bb_wds_track[slot].ip_ver = v[0];
	} else if (msg_id == 0x0020u) {
		const uint8_t *v = bbq_tlv(tlvs, avail, 0x19u, &vl);
		if (v != NULL && vl >= 1u && (v[0] == 4u || v[0] == 6u)) bb_wds_track[slot].ip_ver = v[0];
	} else if (msg_id == 0x0021u) {
		uint8_t mux = bb_wds_track[slot].mux_id;
		bb_wds_track[slot].up = 0u;
		if (mux >= 1u && mux <= BB_WDS_PDP_MAX) {
			bb_wds_dad_last[mux - 1u].valid = 0u;
		}
	}
}
