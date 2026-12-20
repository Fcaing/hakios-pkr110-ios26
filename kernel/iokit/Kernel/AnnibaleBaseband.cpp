/*
 * AnnibaleBaseband: the IOKit services of Apple's PCIe baseband (AppleBaseband, AppleBasebandPCIControl, one
 * AppleBasebandPCIInterface per channel, the PDP manager and AppleIPAppender) for CommCenter's baseband manager and BBUpdater,
 * over the MPSS that annibale_modem.c starts in this SoC.
 *
 * What each part answers, with its source in iOS 26.6.2 (23G90): bsd/dev/annibale/annibale_bb_board.h (channels, selectors,
 * BHI registers, the board lines) and bsd/dev/annibale/annibale_bb_qmux.h (QMUX on qmux1/qmux2 to QMI over QRTR). The design
 * and its open questions: docs/analysis/2026-11-29-baseband-commcenter.md in the top-level repository.
 *
 * Started only with the boot argument bb=1 (and modem=3, which starts the MPSS).
 *
 * Threads. User threads (ABM's) only copy data and queue: answers to the host go to a channel's frame queue, requests for the
 * modem to the transmit queue. The modem's worker thread (annibale_modem.c) owns QRTR: it calls annibale_bb_poll() each cycle,
 * which opens and closes the clients' QRTR ports and sends what is queued, and the router hands it the modem's messages through
 * bb_qrtr_receive(). One IOLock covers the bridge, the queues and the counters; user memory is copied outside it, and
 * asynchronous reads complete on a thread call.
 *
 * Logs carry QMI header fields only (service, message, transaction, length, error), never TLV contents: no ICCID, IMSI, phone
 * number, APN or address reaches the log.
 */
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>

extern "C" {
#include "../../bsd/sys/annibale_qrtr.h"
/* bsd/dev/annibale/annibale_qrtr.c: the node and port of the first announced server of `service`; 1, or 0 if there is none. */
int annibale_qrtr_server_find(uint32_t service, uint32_t *node, uint32_t *port);
void annibale_bb_start(void);
void annibale_bb_poll(void);
int annibale_bb_pending(void);
int annibale_bb_in_call(void);
void annibale_bb_modem_reset(void);
void annibale_bb_report(void);
void annibale_bb_dump_nas(void);
void annibale_ipa_set_mux_id(uint8_t mux_id);
void annibale_ipa_set_qmap_mode(uint32_t ul_proto, uint32_t dl_proto);
void annibale_bb_on_ipv6_dad(uint8_t mux_id, const uint8_t target_ipv6[16]);
}

#include "../../bsd/dev/annibale/annibale_bb_board.h"
#include "../../bsd/dev/annibale/annibale_bb_qmux.h"

#define BB_FRAME_MAX            65536u  /* one read or write: a QMUX frame is at most 65536 bytes */
/* Frames waiting for ABM on one channel. At start-up some fifty clients register and their indications arrive faster than
 * ABM reads; a dropped frame is a lost answer, so the queue is deep. */
#define BB_QUEUE                1024u
#define BB_READS                8u      /* asynchronous reads waiting, per channel */
#define BB_TX                   128u    /* QMI requests waiting for the worker thread */
#define BB_TX_TRIES             40u     /* worker cycles a request may wait for a GLINK intent (25 ms each) */
#define BB_SYNC_READ_SECONDS    30u

namespace {
struct bb_frame {
	uint32_t len;
	uint8_t *data;
};
struct bb_read {
	OSAsyncReference64 reference;
	IOMemoryDescriptor *memory;
	uint32_t len;
	void *owner;
};
struct bb_channel {
	bb_frame frames[BB_QUEUE];
	uint32_t head, count;
	bb_read reads[BB_READS];
	uint32_t reads_waiting;
	void *owner;
	uint32_t opens, frames_in, frames_out, dropped, bytes_in, bytes_out;
};
struct bb_tx {
	uint32_t slot, node, port, len, tries;
	uint8_t cid, service;
	uint8_t *data;
};
}

static IOLock *bb_lock;
static thread_call_t bb_complete_call;
static int bb_published;
static struct bbq_bridge bb_qmux;
static struct bbb_control bb_board;
static bb_channel bb_ch[BBB_CHANNEL_COUNT];
static bb_tx bb_txq[BB_TX];
static uint32_t bb_tx_head, bb_tx_count, bb_tx_dropped, bb_polls;
#define BB_NAS_DEDICATED_MAX    0u
#define BB_NAS_MUX_TXNS         256u
#define BB_NAS_SHARED_CTX_0     ((void *)(uintptr_t)(BBQ_MAX_CLIENTS + 1u))
#define BB_NAS_SHARED_CTX_1     ((void *)(uintptr_t)(BBQ_MAX_CLIENTS + 2u))

static struct annibale_qrtr_port *bb_port[BBQ_MAX_CLIENTS];    /* the worker thread's alone */
static struct annibale_qrtr_port *bb_nas_shared_port[2];
static uint8_t bb_slot_shared_nas[BBQ_MAX_CLIENTS];
static uint8_t bb_slot_nas_sub[BBQ_MAX_CLIENTS];
static uint8_t bb_nas_pool_bound[2], bb_nas_pool_used[2];
static uint32_t bb_nas_ind_mask[2][4];
static uint32_t bb_nas_bind_count, bb_nas_bind_raw_mask, bb_nas_bind_cached;
static uint32_t bb_nas_txn_evicted, bb_nas_txn_miss, bb_nas_0003_empty_ok;
static uint32_t bb_tlvs_stripped, bb_bsp_a001_sent;
static uint32_t bb_nas_4b_tx, bb_nas_4b_ok, bb_nas_4b_err, bb_active_call_depth;
static bool bb_dms_op_mode_valid;
static uint8_t bb_dms_op_mode;
static struct {
	uint8_t used;
	uint8_t sub;
	uint8_t is_bind;
	uint8_t is_internal;
	uint16_t slot;
	uint16_t orig_txn;
	uint16_t wire_txn;
	uint16_t msg_id;
} bb_nas_txns[BB_NAS_MUX_TXNS];
static uint16_t bb_nas_next_txn, bb_nas_txn_cursor, bb_bsp_ind_txn;
#define BB_UIM_TXNS 16u
struct bb_uim_txn {
	uint8_t used;
	uint8_t slot;
	uint8_t sim_slot;
	uint16_t txn;
	uint16_t file_id;
};
static struct bb_uim_txn bb_uim_txns[BB_UIM_TXNS];
static uint16_t bb_uim_txn_cursor;
static uint32_t bb_bsp_channel;
static uint8_t bb_bsp_cid;
static uint8_t bb_bsp_sim_pushed_mask;
static uint8_t bb_sim_iccid[2][10];
static bool bb_sim_iccid_valid[2];
static uint8_t bb_sim_imsi[2][8];
static bool bb_sim_imsi_valid[2];
static uint8_t bb_out[BB_FRAME_MAX];                           /* answers built under bb_lock */
static uint8_t bb_rx_copy[BB_FRAME_MAX];                       /* scratch RX copy under bb_lock */
static uint8_t bb_clean_buf[BB_FRAME_MAX];                     /* outbound sanitize buffer under bb_lock */

#include "AnnibaleBasebandPhase1.inc"
static uint32_t bb_private_seen[64], bb_private_count, bb_trace_lines, bb_images, bb_registers_seen;
#define BB_WMS_5C_DEFER_MAX     8u
static bool bb_wms_5c_inflight;
static uint32_t bb_wms_5c_polls;
static bb_tx bb_wms_5c_defer[BB_WMS_5C_DEFER_MAX];
static uint32_t bb_wms_5c_defer_head, bb_wms_5c_defer_count;

#define BB_TRACE_BUDGET         4000u

static void
bb_wms_5c_promote_locked(void)
{
	while (!bb_wms_5c_inflight && bb_wms_5c_defer_count != 0u && bb_tx_count < BB_TX) {
		bb_tx next = bb_wms_5c_defer[bb_wms_5c_defer_head];
		bb_wms_5c_defer_head = (bb_wms_5c_defer_head + 1u) % BB_WMS_5C_DEFER_MAX;
		bb_wms_5c_defer_count--;
		bb_txq[(bb_tx_head + bb_tx_count++) % BB_TX] = next;
	}
}

/* Supply a Luhn-valid placeholder IMEI TLV (0x11) and SVN (0x13) on DMS 0x0025 when the modem omits them. */
static void
bb_fixup_dms_serials(uint32_t cid, const uint8_t *sdu, uint32_t len, uint8_t *dst, uint32_t dst_room,
    const uint8_t **out_sdu, uint32_t *out_len)
{
	static uint32_t bb_dms25_logged;
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	uint32_t off = 0, err = 0;
	bool has_imei = false, copied_svn = false;
	char tags_buf[96];
	uint32_t tpos = 0;

	*out_sdu = sdu;
	*out_len = len;
	tags_buf[0] = '\0';

	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vlen = bbq_rd16(tlvs + off + 1);
		if (off + 3u + vlen > avail) {
			break;
		}
		if (tpos + 12u < sizeof(tags_buf)) {
			int n = snprintf(tags_buf + tpos, sizeof(tags_buf) - tpos, "%s%02x:%u",
			    tpos ? "," : "", tag, vlen);
			if (n > 0) {
				tpos += (uint32_t)n;
			}
		}
		if (tag == 0x02u && vlen == 4u) {
			err = bbq_rd16(tlvs + off + 5);
		} else if (tag == 0x11u && vlen >= 15u) {
			has_imei = true;
		}
		off += 3u + vlen;
	}

	if (bb_dms25_logged < 8u) {
		bb_dms25_logged++;
		IOLog("annibale-bb: dms 0x25 cid=%u rx_len=%u err=0x%x has_imei=%u tags=%s\n",
		    cid, len, err, has_imei ? 1u : 0u, tags_buf[0] ? tags_buf : "(none)");
	}

	if (err != 0u || has_imei) {
		return;
	}
	if (BBQ_SDU_HDR + avail + 18u + 5u > dst_room) {
		return;
	}

	memcpy(dst, sdu, BBQ_SDU_HDR);
	uint32_t w = BBQ_SDU_HDR;
	off = 0;
	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vlen = bbq_rd16(tlvs + off + 1);
		if (off + 3u + vlen > avail) {
			break;
		}
		if (tag != 0x11u && !(tag == 0x13u && vlen < 2u)) {
			memcpy(dst + w, tlvs + off, 3u + vlen);
			w += 3u + vlen;
			if (tag == 0x13u) {
				copied_svn = true;
			}
		}
		off += 3u + vlen;
	}

	const char *imei = (cid & 1u) ? "350000000000014" : "350000000000022";
	dst[w++] = 0x11u;
	bbq_wr16(dst + w, 15u);
	w += 2u;
	memcpy(dst + w, imei, 15u);
	w += 15u;

	if (!copied_svn) {
		dst[w++] = 0x13u;
		bbq_wr16(dst + w, 2u);
		w += 2u;
		dst[w++] = '1';
		dst[w++] = '0';
	}

	bbq_wr16(dst + 5, w - BBQ_SDU_HDR);
	*out_sdu = dst;
	*out_len = w;
}

/* On-demand snapshot table for QMI_NAS 0x0024/0x0025/0x004d/0x004e TLVs (no subscriber PII). */
struct bb_nas_snap_entry {
	bool     used;
	uint32_t cid;
	uint8_t  type;
	uint16_t msg;
	uint32_t count;
	uint32_t len;
	uint8_t  sdu[512];
};
static struct bb_nas_snap_entry bb_nas_snaps[16];
struct bb_nas33_hist_entry {
	bool     used;
	uint32_t cid;
	uint8_t  rewrote;
	uint16_t tlv_len;
	uint8_t  tlvs[64];
};
static struct bb_nas33_hist_entry bb_nas33_hist[16];
static uint32_t bb_nas33_cursor, bb_nas33_total, bb_nas33_rewrites;
static uint32_t bb_bsp_b00c_cnt, bb_bsp_a000_fin_cnt;
static uint16_t bb_cached_mcc;
static uint16_t bb_cached_mnc;

static void
bb_cache_plmn_ascii(const uint8_t *mcc3, const uint8_t *mnc3)
{
	uint16_t mcc = 0, mnc = 0;
	for (int i = 0; i < 3; i++) {
		if (mcc3[i] < '0' || mcc3[i] > '9') {
			return;
		}
		mcc = (uint16_t)(mcc * 10u + (mcc3[i] - '0'));
	}
	int mnc_digits = 0;
	for (int i = 0; i < 3; i++) {
		if (mnc3[i] == 0xffu || mnc3[i] == 0u || mnc3[i] == 'f' || mnc3[i] == 'F') {
			break;
		}
		if (mnc3[i] < '0' || mnc3[i] > '9') {
			return;
		}
		mnc = (uint16_t)(mnc * 10u + (mnc3[i] - '0'));
		mnc_digits++;
	}
	if (mcc != 0 && mnc_digits >= 2) {
		bb_cached_mcc = mcc;
		bb_cached_mnc = mnc;
	}
}

static void
bb_fixup_nas_sysinfo(uint32_t cid, uint16_t msg, const uint8_t *sdu, uint32_t len,
    uint8_t *dst, uint32_t dst_room, const uint8_t **out_sdu, uint32_t *out_len)
{
	static uint32_t bb_nas_fix_logged;
	if (len < BBQ_SDU_HDR || len > dst_room) {
		return;
	}
	if (dst != sdu) {
		memcpy(dst, sdu, len);
	}
	uint8_t *tlvs = dst + BBQ_SDU_HDR;
	uint32_t sdu_tlen = bbq_rd16(dst + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	uint32_t off = 0, patched = 0;

	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vlen = bbq_rd16(tlvs + off + 1);
		if (off + 3u + vlen > avail) {
			break;
		}
		uint8_t *val = tlvs + off + 3u;
		if ((tag == 0x14u || tag == 0x4au || tag == 0x4cu) && vlen == 3u && val[0] == 0x02u) {
			if (val[1] == 0x00u) {
				val[1] = 0x02u; /* true_srv_status = SRV */
				patched++;
			}
			if (val[2] == 0x00u) {
				val[2] = 0x01u; /* is_pref_data_path = TRUE */
				patched++;
			}
		} else if ((tag == 0x19u || tag == 0x4bu || tag == 0x4du) && vlen >= 4u) {
			if (val[0] == 0x01u && val[1] == 0x02u) {
				val[1] = 0x03u; /* srv_domain: PS_ONLY -> CS_PS */
				patched++;
			}
			if (val[2] == 0x01u && val[3] == 0x02u) {
				val[3] = 0x03u; /* srv_capability: PS_ONLY -> CS_PS */
				patched++;
			}
			if (vlen >= 26u && val[19] == 1u) {
				bb_cache_plmn_ascii(val + 20, val + 23);
			}
		} else if ((tag == 0x5fu || tag == 0x61u) && vlen >= 7u) {
			bb_cache_plmn_ascii(val + 1, val + 4);
		}
		off += 3u + vlen;
	}
	if (patched > 0u) {
		*out_sdu = dst;
		*out_len = len;
		if (bb_nas_fix_logged < 8u) {
			bb_nas_fix_logged++;
			IOLog("annibale-bb: nas_fixup msg=0x%04x cid=%u patched=%u mcc=%u mnc=%u\n",
			    msg, cid, patched, bb_cached_mcc, bb_cached_mnc);
		}
	}
}

static void
bb_fixup_nas_serving(uint32_t cid, const uint8_t *sdu, uint32_t len,
    uint8_t *dst, uint32_t dst_room, const uint8_t **out_sdu, uint32_t *out_len)
{
	static uint32_t bb_nas24_fix_logged;
	if (len < BBQ_SDU_HDR || len > dst_room) {
		return;
	}
	if (dst != sdu) {
		memcpy(dst, sdu, len);
	}
	uint8_t *tlvs = dst + BBQ_SDU_HDR;
	uint32_t sdu_tlen = bbq_rd16(dst + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	uint32_t off = 0, patched = 0;
	bool is_reg = false, has_plmn = false;

	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vlen = bbq_rd16(tlvs + off + 1);
		if (off + 3u + vlen > avail) {
			break;
		}
		uint8_t *val = tlvs + off + 3u;
		if (tag == 0x01u && vlen >= 6u && val[0] == 0x01u) {
			is_reg = true;
			if (val[1] == 0x02u && val[2] == 0x01u) {
				val[1] = 0x01u; /* cs_attach_state = ATTACHED when PS attached */
				patched++;
			}
			if (val[3] == 0x00u) {
				val[3] = 0x02u; /* selected_network = 3GPP */
				patched++;
			}
		} else if (tag == 0x12u) {
			has_plmn = true;
		}
		off += 3u + vlen;
	}
	uint32_t w = BBQ_SDU_HDR + avail;
	if (is_reg && !has_plmn && bb_cached_mcc != 0 && w + 8u <= dst_room) {
		/* TLV 0x12 Current PLMN: uint16 mcc, uint16 mnc, uint8 desc_len=0 */
		dst[w++] = 0x12u;
		dst[w++] = 0x05u;
		dst[w++] = 0x00u;
		dst[w++] = (uint8_t)(bb_cached_mcc & 0xffu);
		dst[w++] = (uint8_t)(bb_cached_mcc >> 8);
		dst[w++] = (uint8_t)(bb_cached_mnc & 0xffu);
		dst[w++] = (uint8_t)(bb_cached_mnc >> 8);
		dst[w++] = 0x00u;
		bbq_wr16(dst + 5, (uint16_t)(w - BBQ_SDU_HDR));
		patched++;
	}
	if (patched > 0u) {
		*out_sdu = dst;
		*out_len = w;
		if (bb_nas24_fix_logged < 8u) {
			bb_nas24_fix_logged++;
			IOLog("annibale-bb: nas24_fixup cid=%u patched=%u len=%u->%u mcc=%u mnc=%u\n",
			    cid, patched, len, w, bb_cached_mcc, bb_cached_mnc);
		}
	}
}

static void
bb_save_nas_snap_locked(uint32_t cid, uint8_t type, uint16_t msg, const uint8_t *sdu, uint32_t len)
{
	if (len < BBQ_SDU_HDR) {
		return;
	}
	uint32_t idx = 16u;
	for (uint32_t i = 0; i < 16u; i++) {
		if (bb_nas_snaps[i].used && bb_nas_snaps[i].cid == cid && bb_nas_snaps[i].msg == msg) {
			idx = i;
			break;
		}
		if (!bb_nas_snaps[i].used && idx == 16u) {
			idx = i;
		}
	}
	if (idx >= 16u) {
		return;
	}
	uint32_t copy_len = len < sizeof(bb_nas_snaps[idx].sdu) ? len : (uint32_t)sizeof(bb_nas_snaps[idx].sdu);
	bb_nas_snaps[idx].used = true;
	bb_nas_snaps[idx].cid = cid;
	bb_nas_snaps[idx].type = type;
	bb_nas_snaps[idx].msg = msg;
	bb_nas_snaps[idx].count++;
	bb_nas_snaps[idx].len = copy_len;
	memcpy(bb_nas_snaps[idx].sdu, sdu, copy_len);
}

static void
bb_process_nas_rx_locked(uint8_t rx_sub, uint32_t cid, const uint8_t *sdu, uint32_t len,
    uint8_t *dst, uint32_t dst_room, const uint8_t **out_sdu, uint32_t *out_len)
{
	if (len < BBQ_SDU_HDR) {
		return;
	}
	uint16_t nas_msg = bbq_rd16(sdu + 3);
	if (nas_msg == 0x0024u || nas_msg == 0x0025u ||
	    nas_msg == 0x0034u || nas_msg == 0x004du || nas_msg == 0x004eu) {
		bb_save_nas_snap_locked(cid, sdu[0], nas_msg, sdu, len);
	}
	if (nas_msg == 0x004du || nas_msg == 0x004eu) {
		bb_fixup_nas_sysinfo(cid, nas_msg, sdu, len, dst, dst_room, out_sdu, out_len);
	} else if (nas_msg == 0x0024u) {
		bb_fixup_nas_serving(cid, sdu, len, dst, dst_room, out_sdu, out_len);
	} else if (nas_msg == 0x0074u && sdu[0] == BBQ_INDICATION) {
		bb_fixup_nas_ims_pref(rx_sub, cid, nas_msg, sdu, len, 0x01u, dst, dst_room, out_sdu, out_len);
	} else if (nas_msg == 0x0073u && sdu[0] == BBQ_RESPONSE) {
		bb_fixup_nas_ims_pref(rx_sub, cid, nas_msg, sdu, len, 0x10u, dst, dst_room, out_sdu, out_len);
	}
}

void
annibale_bb_dump_nas(void)
{
	static const char hx[] = "0123456789abcdef";
	if (bb_lock == NULL) {
		return;
	}
	IOLockLock(bb_lock);
	IOLog("annibale-bb: nas33_total=%u nas33_rewrites=%u bsp_b00c=%u bsp_a000_fin=%u a001=%u board_resets=%u board_calls=%u\n",
	    bb_nas33_total, bb_nas33_rewrites, bb_bsp_b00c_cnt, bb_bsp_a000_fin_cnt,
	    bb_bsp_a001_sent, bb_board.resets, bb_board.calls);
	IOLog("annibale-bb: p1 bind_c=%u txn_ev=%u txn_miss=%u nas03_ok=%u tlv_strip=%u dsds=p%u/a%u/ap%u/4b(%u/%u/%u) n33i=%u/%u/%u cand=%u/%u ag=%u obs=%u pf=%u blk=%u rat=%u/%u sig=%d/%d(%u) jit=%u\n",
	    bb_nas_bind_cached, bb_nas_txn_evicted, bb_nas_txn_miss, bb_nas_0003_empty_ok, bb_tlvs_stripped,
	    bb_dsds_guard.uim_present_mask, bb_dsds_guard.uim_absent_mask, bb_dsds_guard.applied_mask,
	    bb_nas_4b_tx, bb_nas_4b_ok, bb_nas_4b_err,
	    bb_nas33_int_req.tx_cnt, bb_nas33_int_req.ok_cnt, bb_nas33_int_req.err_cnt,
	    bb_dsds_guard.uim_cand_present, bb_dsds_guard.uim_cand_absent,
	    bb_dsds_guard.uim_agree_cnt, bb_dsds_guard.uim_obs_cnt, bb_dsds_guard.uim_parse_fail,
	    bb_apple_blocked, bb_radio_obs.rat_code[0], bb_radio_obs.rat_code[1],
	    bb_radio_obs.lte_rsrp[1], bb_radio_obs.nr_rsrp[1], bb_radio_obs.sig_bars[1],
	    bb_radio_obs.rat_jitter_suppressed);
	IOLog("annibale-bb: p2 wms13=%u voice74=%u s73=%u s74=%u dad=%u w5561=%u\n",
	    bb_wms_tlv13_added, bb_nas_ims_voice_fixups, bb_nas_ims_73_synth, bb_nas_ims_74_synth,
	    bb_wds_dad_events, bb_wds_5561_tx);
	for (uint32_t i = 0; i < 16u; i++) {
		if (!bb_nas33_hist[i].used) {
			continue;
		}
		const struct bb_nas33_hist_entry *h = &bb_nas33_hist[i];
		char hexbuf[64u * 2u + 1u];
		uint32_t lim = h->tlv_len < 64u ? h->tlv_len : 64u;
		for (uint32_t j = 0; j < lim; j++) {
			hexbuf[j * 2u] = hx[(h->tlvs[j] >> 4) & 0xfu];
			hexbuf[j * 2u + 1u] = hx[h->tlvs[j] & 0xfu];
		}
		hexbuf[lim * 2u] = '\0';
		IOLog("annibale-bb: nas33_hist[%u] cid=%u rewrote=%u len=%u tlvs=%s\n",
		    i, h->cid, (unsigned)h->rewrote, (unsigned)h->tlv_len, hexbuf);
	}
	for (uint32_t s = 0; s < 16u; s++) {
		if (!bb_nas_snaps[s].used) {
			continue;
		}
		const struct bb_nas_snap_entry *e = &bb_nas_snaps[s];
		IOLog("annibale-bb: nas_snap[%u] cid=%u type=%u msg=0x%04x cnt=%u len=%u\n",
		    s, e->cid, (unsigned)e->type, e->msg, e->count, e->len);
		const uint8_t *tlvs = e->sdu + BBQ_SDU_HDR;
		uint32_t sdu_tlen = bbq_rd16(e->sdu + 5);
		uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= e->len) ? sdu_tlen : (e->len - BBQ_SDU_HDR);
		uint32_t off = 0;
		while (off + 3u <= avail) {
			uint8_t tag = tlvs[off];
			uint32_t vlen = bbq_rd16(tlvs + off + 1);
			if (off + 3u + vlen > avail) {
				break;
			}
			uint32_t lim = vlen < 48u ? vlen : 48u;
			char hexbuf[48u * 2u + 1u];
			for (uint32_t i = 0; i < lim; i++) {
				uint8_t b = tlvs[off + 3u + i];
				hexbuf[i * 2u] = hx[(b >> 4) & 0xfu];
				hexbuf[i * 2u + 1u] = hx[b & 0xfu];
			}
			hexbuf[lim * 2u] = '\0';
			IOLog("annibale-bb:   tlv 0x%02x len=%u hex=%s\n", tag, vlen, hexbuf);
			off += 3u + vlen;
		}
	}
	IOLockUnlock(bb_lock);
}

static uint32_t
bb_count_dedicated_nas(void)
{
	uint32_t count = 0;

	for (unsigned i = 0; i < BBQ_MAX_CLIENTS; i++) {
		if (bb_qmux.client[i].state == BBQ_OPEN && bb_qmux.client[i].service == 0x03u &&
		    bb_port[i] != NULL && !bb_slot_shared_nas[i]) {
			count++;
		}
	}
	return count;
}

/* ------------------------------------------------------------------ logging (bb_lock held) */

/* The header of one QMI message: service, type, message, transaction, length, and the QMI error of a response. */
static void
bb_trace(const char *dir, uint32_t channel, uint32_t service, uint32_t cid, const uint8_t *sdu, uint32_t n)
{
	static uint32_t bb_nas_poll_logged, bb_err_logged;
	uint32_t error = 0, vlen = 0, msg;
	static uint32_t bb_data_trace;
	const uint8_t *v;
	bool force_err = false, data_msg = false;

	if (service == 0 || n < BBQ_SDU_HDR) {
		return;
	}
	msg = bbq_rd16(sdu + 3);
	data_msg = (service == 0x1au && msg == 0x0020u) ||
	    (service == 0x01u && (msg == 0x00a2u || msg == 0x0020u || msg == 0x002du));
	if (bb_trace_lines >= BB_TRACE_BUDGET && !(data_msg && bb_data_trace < 48u)) {
		return;
	}
	if (data_msg && bb_data_trace < 48u) {
		bb_data_trace++;
	}
	if (sdu[0] == BBQ_RESPONSE && (v = bbq_tlv(sdu + BBQ_SDU_HDR, n - BBQ_SDU_HDR, 0x02, &vlen)) != NULL && vlen == 4u) {
		error = bbq_rd16(v + 2);
	}
	if (sdu[0] == BBQ_RESPONSE &&
	    ((service == 0x1au && msg == 0x0020u) || (service == 0x01u && msg == 0x00a2u) ||
	    (error != 0u && error != 0x5eu && bb_err_logged < 40u))) {
		if (error != 0u && error != 0x5eu) {
			bb_err_logged++;
		}
		force_err = true;
	}
	if (!force_err && error != 0x05u && service == 0x03u && (msg == 0x004fu || msg == 0x006cu || msg == 0x0051u)) {
		if (bb_nas_poll_logged >= 6u) {
			return;
		}
		bb_nas_poll_logged++;
	}
	bb_trace_lines++;
	if (sdu[0] == BBQ_REQUEST &&
	    ((service == 0x02u && msg == 0x002eu) || (service == 0x03u && msg == 0x0033u) ||
	    (service == 0x01u && msg == 0x0020u) || (service == 0x1au && msg == 0x0020u))) {
		char hx[40];
		uint32_t pay = n - BBQ_SDU_HDR;
		uint32_t lim = pay < 16u ? pay : 16u;
		uint32_t ho = 0;
		for (uint32_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
			snprintf(hx + ho, sizeof(hx) - ho, "%02x", sdu[BBQ_SDU_HDR + i]);
			ho += 2u;
		}
		hx[ho] = '\0';
		IOLog("annibale-bb: qmi %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x pay=%s\n",
		    dir, channel, service, cid, sdu[0], msg, bbq_rd16(sdu + 1), n, error, hx);
		return;
	}
	IOLog("annibale-bb: qmi %s ch %u svc 0x%x cid %u type %u msg 0x%x txn %u len %u err 0x%x\n", dir, channel, service, cid,
	    sdu[0], msg, bbq_rd16(sdu + 1), n, error);
}

static inline uint32_t
bb_rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void
bb_wr_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
	p[2] = (uint8_t)((v >> 16) & 0xffu);
	p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void
bb_translate_embedded_ep(uint8_t service, uint8_t **sdu_io, uint32_t *len_io)
{
	static uint32_t ep_dump_count;
	uint8_t *sdu = *sdu_io;
	uint32_t len = *len_io;
	uint8_t target_tag;
	uint16_t msg, tlv_len;
	uint8_t *p;
	uint32_t off;
	bool found_ep = false;

	if (sdu == NULL || len < BBQ_SDU_HDR || sdu[0] != BBQ_REQUEST) {
		return;
	}
	msg = (uint16_t)bbq_rd16(sdu + 3);
	if (service == 0x1au && msg == 0x0020u) {
		target_tag = 0x17u;
	} else if (service == 0x01u && msg == 0x00a2u) {
		target_tag = 0x10u;
	} else {
		return;
	}
	tlv_len = (uint16_t)bbq_rd16(sdu + 5);
	if ((uint32_t)tlv_len > len - BBQ_SDU_HDR) {
		tlv_len = (uint16_t)(len - BBQ_SDU_HDR);
	}
	p = sdu + BBQ_SDU_HDR;
	if (ep_dump_count < 12u) {
		char hx[160];
		uint32_t lim = tlv_len < 72u ? tlv_len : 72u;
		size_t ho = 0;
		ep_dump_count++;
		for (uint32_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
			snprintf(hx + ho, sizeof(hx) - ho, "%02x", p[i]);
			ho += 2u;
		}
		hx[ho] = '\0';
		IOLog("annibale-bb: ep_req pre svc=0x%x msg=0x%x tlv_len=%u tlvs=%s\n",
		    service, msg, tlv_len, hx);
	}
	for (off = 0; off + 3u <= (uint32_t)tlv_len; ) {
		uint8_t tag = p[off];
		uint16_t l = (uint16_t)(p[off + 1u] | (p[off + 2u] << 8));
		if (off + 3u + l > (uint32_t)tlv_len) {
			break;
		}
		if (tag == target_tag && l == 8u) {
			found_ep = true;
			uint32_t ep_type = bb_rd_le32(p + off + 3u);
			uint32_t iface_id = bb_rd_le32(p + off + 7u);
			if (ep_type != 4u || iface_id != 1u) {
				bb_wr_le32(p + off + 3u, 4u);
				bb_wr_le32(p + off + 7u, 1u);
				IOLog("annibale-bb: ep_id rewrite svc=0x%x msg=0x%x (%u,%u)->(4,1)\n",
				    service, msg, ep_type, iface_id);
			}
		} else if (service == 0x01u && msg == 0x00a2u && tag == 0x11u && l == 1u) {
			uint8_t mux = p[off + 3u];
			IOLog("annibale-bb: bind_mux mux_id=%u\n", mux);
		} else if (service == 0x1au && msg == 0x0020u && (tag == 0x12u || tag == 0x13u) && l == 4u) {
			IOLog("annibale-bb: wda_set tlv=0x%x val=%u\n", tag, bb_rd_le32(p + off + 3u));
		}
		off += 3u + l;
	}
	if (service == 0x01u && msg == 0x00a2u && !found_ep) {
		static const uint8_t ep_tlv[11] = {
			0x10u, 0x08u, 0x00u,
			0x04u, 0x00u, 0x00u, 0x00u,
			0x01u, 0x00u, 0x00u, 0x00u,
		};
		uint32_t new_len = BBQ_SDU_HDR + (uint32_t)tlv_len + 11u;
		uint8_t *nbuf = static_cast<uint8_t *>(IOMallocData(new_len));
		if (nbuf != NULL) {
			memcpy(nbuf, sdu, BBQ_SDU_HDR + (uint32_t)tlv_len);
			bbq_wr16(nbuf + 5, (uint16_t)(tlv_len + 11u));
			memcpy(nbuf + BBQ_SDU_HDR + (uint32_t)tlv_len, ep_tlv, 11u);
			IOFreeData(sdu, len);
			*sdu_io = nbuf;
			*len_io = new_len;
			IOLog("annibale-bb: ep_id append svc=0x1 msg=0xa2 +(4,1) len %u->%u\n",
			    len, new_len);
		}
	}
}

static void
bb_translate_nas_pref(uint32_t cid, uint32_t service, uint8_t *sdu, uint32_t len)
{
	if (service != 0x03u || len < BBQ_SDU_HDR || sdu[0] != BBQ_REQUEST || bbq_rd16(sdu + 3) != 0x0033u) {
		return;
	}
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	uint8_t *p = sdu + BBQ_SDU_HDR;
	uint32_t hidx = (bb_nas33_cursor++) % 16u;
	uint16_t copy_len = (uint16_t)(avail < sizeof(bb_nas33_hist[hidx].tlvs) ? avail : sizeof(bb_nas33_hist[hidx].tlvs));
	bb_nas33_hist[hidx].used = true;
	bb_nas33_hist[hidx].cid = cid;
	bb_nas33_hist[hidx].rewrote = 0u;
	bb_nas33_hist[hidx].tlv_len = copy_len;
	memcpy(bb_nas33_hist[hidx].tlvs, p, copy_len);
	bb_nas33_total++;
	for (uint32_t off = 0; off + 3u <= avail; ) {
		uint8_t tag = p[off];
		uint16_t l = (uint16_t)(p[off + 1u] | (p[off + 2u] << 8));
		if (off + 3u + l > avail) {
			break;
		}
		if (tag == 0x32u && l == 1u && p[off + 3u] == 0x01u) {
			p[off + 3u] = 0x00u;
			bb_nas33_hist[hidx].rewrote = 1u;
			bb_nas33_rewrites++;
			IOLog("annibale-bb: nas 0x0033 tlv 0x32 rewrite 1(disable_sa)->0(allow_sa_nsa)\n");
		} else if (tag == 0x18u && l == 4u && bb_rd_le32(p + off + 3u) == 2u) {
			p[off + 3u] = 0x01u;
			bb_nas33_hist[hidx].rewrote = 1u;
			bb_nas33_rewrites++;
			IOLog("annibale-bb: nas 0x0033 tlv 0x18 rewrite 2(CS_PS)->1(PS_ONLY)\n");
		} else if (tag == 0x20u && l == 4u && bb_rd_le32(p + off + 3u) == 1u) {
			p[off + 3u] = 0x02u;
			bb_nas33_hist[hidx].rewrote = 1u;
			bb_nas33_rewrites++;
			IOLog("annibale-bb: nas 0x0033 tlv 0x20 rewrite 1(VOICE)->2(DATA)\n");
		}
		off += 3u + l;
	}
}


/* ------------------------------------------------------------------ frame queues (bb_lock held) */

static void
bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
	bb_channel *c = &bb_ch[channel];
	uint8_t *copy = len != 0 && len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(len)) : NULL;

	if (copy == NULL || c->count == BB_QUEUE) {
		if (copy != NULL) {
			IOFreeData(copy, len);
		}
		if (c->dropped++ < 32u) {
			IOLog("annibale-bb: %s: frame for the host dropped (%s, %u queued, %u bytes)\n", bbb_channels[channel].name,
			    copy != NULL ? "queue full" : "no memory", c->count, len);
		}
		return;
	}
	memcpy(copy, data, len);
	c->frames[(c->head + c->count++) % BB_QUEUE] = { len, copy };
	c->frames_out++;
	c->bytes_out += len;
	IOLockWakeup(bb_lock, c, false);
	if (c->reads_waiting != 0) {
		thread_call_enter(bb_complete_call);
	}
}

static bb_frame
bb_pop(uint32_t channel)
{
	bb_channel *c = &bb_ch[channel];
	bb_frame f = { 0, NULL };

	if (c->count != 0) {
		f = c->frames[c->head];
		c->head = (c->head + 1) % BB_QUEUE;
		c->count--;
	}
	return f;
}

static uint32_t
bb_qmux_channel(uint32_t qmux)
{
	return qmux == 0 ? BBB_QMUX1 : BBB_QMUX2;
}

/* ------------------------------------------------------------------ QMUX from the host (bb_lock held) */

static int
bb_find_server(void *context, uint32_t service, uint32_t *node, uint32_t *port)
{
	(void)context;
	return annibale_qrtr_server_find(service, node, port);
}

static void
bb_queue_tx(const struct bbq_result &r, const uint8_t *sdu)
{
	uint8_t *copy = static_cast<uint8_t *>(IOMallocData(r.len));

	if (copy == NULL || bb_tx_count == BB_TX) {
		if (copy != NULL) {
			IOFreeData(copy, r.len);
		}
		bb_tx_dropped++;
		return;
	}
	memcpy(copy, sdu, r.len);
	bb_txq[(bb_tx_head + bb_tx_count++) % BB_TX] = { (uint32_t)r.slot, r.node, r.port, r.len, 0, r.cid, r.service, copy };
}

static void
bb_push_bsp_b00c_ind_locked(void)
{
	static const uint8_t base_tlvs[] = {
		0x01u, 0x01u, 0x00u, 0x00u, /* activation state -> ACT_TBL[0]=0 -> kActivated */
		0x52u, 0x01u, 0x00u, 0x00u, /* activation result -> passes tst #0xfffffffd */
		0x50u, 0x01u, 0x00u, 0x03u, /* SIM1 card prov -> CB_50_51[3]=2 -> kProvisioned */
		0x51u, 0x01u, 0x00u, 0x03u, /* SIM2 card prov -> CB_50_51[3]=2 -> kProvisioned */
		0x53u, 0x01u, 0x00u, 0x01u, /* DsdsAllowed */
		0x54u, 0x01u, 0x00u, 0x01u, /* NrAllowed */
		0x56u, 0x01u, 0x00u, 0x01u, /* Slot1IsAccepted */
		0x57u, 0x01u, 0x00u, 0x01u, /* Slot2IsAccepted */
		0x58u, 0x01u, 0x00u, 0x00u, /* Slot1IsEmbedded = 0 */
		0x59u, 0x01u, 0x00u, 0x00u, /* Slot2IsEmbedded = 0 */
		0x63u, 0x01u, 0x00u, 0x00u, /* Slot1IsBootstrap = 0 */
		0x64u, 0x01u, 0x00u, 0x00u, /* Slot2IsBootstrap = 0 */
	};
	uint8_t tlvs[128];
	uint32_t tlen = (uint32_t)sizeof(base_tlvs), n;

	if (bb_bsp_cid == 0u) {
		return;
	}
	bb_bsp_b00c_cnt++;
	memcpy(tlvs, base_tlvs, sizeof(base_tlvs));
	for (uint32_t s = 0u; s < 2u; s++) {
		if (bb_sim_iccid_valid[s]) {
			tlvs[tlen++] = (s == 0u) ? 0x42u : 0x46u;
			tlvs[tlen++] = 10u;
			tlvs[tlen++] = 0x00u;
			memcpy(tlvs + tlen, bb_sim_iccid[s], 10u);
			tlen += 10u;
		}
		if (bb_sim_imsi_valid[s]) {
			tlvs[tlen++] = (s == 0u) ? 0x43u : 0x47u;
			tlvs[tlen++] = 8u;
			tlvs[tlen++] = 0x00u;
			memcpy(tlvs + tlen, bb_sim_imsi[s], 8u);
			tlen += 8u;
		}
	}
	if (++bb_bsp_ind_txn == 0u) {
		++bb_bsp_ind_txn;
	}
	n = bbq_private_message(BBQ_INDICATION, bb_bsp_ind_txn, 0xb00cu, 0xe2u, bb_bsp_cid, 0u,
	    tlvs, tlen, bb_out, sizeof(bb_out));
	if (n != 0) {
		bb_push(bb_bsp_channel, bb_out, n);
	}
	IOLog("annibale-bb: bsp 0xb00c ind ch=%u cid=%u ic=%u/%u im=%u/%u\n",
	    bb_bsp_channel, bb_bsp_cid,
	    bb_sim_iccid_valid[0] ? 1u : 0u, bb_sim_iccid_valid[1] ? 1u : 0u,
	    bb_sim_imsi_valid[0] ? 1u : 0u, bb_sim_imsi_valid[1] ? 1u : 0u);
}

static void
bb_snoop_uim_tx_locked(uint32_t slot, const uint8_t *sdu, uint32_t len)
{
	if (len < BBQ_SDU_HDR || sdu[0] != BBQ_REQUEST || bbq_rd16(sdu + 3) != 0x0020u) {
		return;
	}
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	uint32_t off = 0;
	uint8_t session_type = 0xffu;
	uint16_t file_id = 0u, read_off = 0xffffu;

	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vlen = bbq_rd16(tlvs + off + 1);
		if (off + 3u + vlen > avail) {
			break;
		}
		const uint8_t *val = tlvs + off + 3u;
		if (tag == 0x01u && vlen >= 1u) {
			session_type = val[0];
		} else if (tag == 0x02u && vlen >= 2u) {
			file_id = (uint16_t)bbq_rd16(val);
		} else if (tag == 0x03u && vlen >= 2u) {
			read_off = (uint16_t)bbq_rd16(val);
		}
		off += 3u + vlen;
	}
	if (session_type <= 11u &&
	    read_off == 0u && (file_id == 0x2fe2u || file_id == 0x6f07u)) {
		uint32_t idx = BB_UIM_TXNS;
		for (uint32_t i = 0; i < BB_UIM_TXNS; i++) {
			if (!bb_uim_txns[i].used) {
				idx = i;
				break;
			}
		}
		if (idx == BB_UIM_TXNS) {
			idx = (bb_uim_txn_cursor++) % BB_UIM_TXNS;
		}
		bb_uim_txns[idx].used = 1u;
		bb_uim_txns[idx].slot = (uint8_t)slot;
		bb_uim_txns[idx].sim_slot = bb_uim_session_type_to_slot(session_type);
		bb_uim_txns[idx].txn = (uint16_t)bbq_rd16(sdu + 1);
		bb_uim_txns[idx].file_id = file_id;
	}
}

static void
bb_snoop_uim_rx_locked(uint32_t slot, const uint8_t *sdu, uint32_t len)
{
	if (len < BBQ_SDU_HDR || sdu[0] != BBQ_RESPONSE || bbq_rd16(sdu + 3) != 0x0020u) {
		return;
	}
	uint16_t txn = (uint16_t)bbq_rd16(sdu + 1);
	uint16_t file_id = 0u;
	uint8_t ss = 0u;
	for (uint32_t i = 0; i < BB_UIM_TXNS; i++) {
		if (bb_uim_txns[i].used && bb_uim_txns[i].slot == (uint8_t)slot &&
		    bb_uim_txns[i].txn == txn) {
			file_id = bb_uim_txns[i].file_id;
			ss = bb_uim_txns[i].sim_slot & 1u;
			bb_uim_txns[i].used = 0u;
			break;
		}
	}
	if (file_id == 0u) {
		return;
	}
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	uint32_t off = 0, clen = 0;
	const uint8_t *content = NULL;
	bool ok = false;

	while (off + 3u <= avail) {
		uint8_t tag = tlvs[off];
		uint32_t vlen = bbq_rd16(tlvs + off + 1);
		if (off + 3u + vlen > avail) {
			break;
		}
		const uint8_t *val = tlvs + off + 3u;
		if (tag == 0x02u && vlen >= 4u) {
			ok = (bbq_rd16(val) == 0u);
		} else if (tag == 0x11u && vlen >= 2u) {
			uint32_t rlen = bbq_rd16(val);
			if (2u + rlen <= vlen) {
				clen = rlen;
				content = val + 2u;
			}
		}
		off += 3u + vlen;
	}
	if (!ok || content == NULL) {
		return;
	}
	if (file_id == 0x2fe2u && clen == 10u) {
		for (uint32_t i = 0; i < 10u; i++) {
			bb_sim_iccid[ss][i] = (uint8_t)(((content[i] & 0x0fu) << 4) | (content[i] >> 4));
		}
		bb_sim_iccid_valid[ss] = true;
		IOLog("annibale-bb: uim sim%u iccid cached\n", (unsigned)(ss + 1u));
	} else if (file_id == 0x6f07u && clen >= 9u && content[0] == 8u) {
		for (uint32_t i = 0; i < 7u; i++) {
			bb_sim_imsi[ss][i] = (uint8_t)((content[1u + i] & 0xf0u) | (content[2u + i] & 0x0fu));
		}
		bb_sim_imsi[ss][7] = (uint8_t)((content[8] & 0xf0u) | 0x0fu);
		bb_sim_imsi_valid[ss] = true;
		IOLog("annibale-bb: uim sim%u imsi cached\n", (unsigned)(ss + 1u));
	}
	uint8_t bit = (uint8_t)(1u << ss);
	if (bb_sim_iccid_valid[ss] && bb_sim_imsi_valid[ss] &&
	    !(bb_bsp_sim_pushed_mask & bit) && bb_bsp_cid != 0u) {
		bb_bsp_sim_pushed_mask |= bit;
		bb_push_bsp_b00c_ind_locked();
	}
}

/* Apple's private services: no message is implemented yet. Each (service, message) is logged once and answered unsupported. */
static void
bb_private(uint32_t channel, const struct bbq_result &r, const uint8_t *sdu)
{
	uint32_t key = (uint32_t)r.service << 16 | r.message, n;
	bool seen = false;

	bb_track_call_depth_locked(r.service, r.message, sdu, r.len);
	if (r.service == 0xe2u && r.message == 0xb00cu) {
		bb_bsp_channel = channel;
		bb_bsp_cid = r.cid;
		n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu + 1), r.message, r.service, r.cid, 0u,
		    NULL, 0, bb_out, sizeof(bb_out));
		if (n != 0) {
			bb_push(channel, bb_out, n);
		}
		bb_bsp_sim_pushed_mask =
		    (uint8_t)((bb_sim_iccid_valid[0] && bb_sim_imsi_valid[0] ? 1u : 0u) |
		              (bb_sim_iccid_valid[1] && bb_sim_imsi_valid[1] ? 2u : 0u));
		bb_push_bsp_b00c_ind_locked();
		return;
	}
	if (r.service == 0xe2u && r.message == 0xa000u) {
		uint32_t sdu_tlen = (r.len >= BBQ_SDU_HDR) ? bbq_rd16(sdu + 5) : 0u;
		uint32_t avail = (r.len >= BBQ_SDU_HDR + sdu_tlen) ? sdu_tlen :
		    (r.len >= BBQ_SDU_HDR ? r.len - BBQ_SDU_HDR : 0u);
		uint32_t vlen = 0u, v10_len = 0u;
		const uint8_t *v01 = (avail > 0u) ? bbq_tlv(sdu + BBQ_SDU_HDR, avail, 0x01u, &vlen) : NULL;
		const uint8_t *v10 = (avail > 0u) ? bbq_tlv(sdu + BBQ_SDU_HDR, avail, 0x10u, &v10_len) : NULL;
		uint16_t ftype = (v01 != NULL && vlen >= 6u) ? (uint16_t)bbq_rd16(v01) : 0u;
		uint16_t seg = (v01 != NULL && vlen >= 6u) ? (uint16_t)bbq_rd16(v01 + 2) : 0u;
		uint16_t tot = (v01 != NULL && vlen >= 6u) ? (uint16_t)bbq_rd16(v01 + 4) : 0u;
		uint8_t sub_id = (v10 != NULL && v10_len >= 1u) ? v10[0] : 1u;
		uint16_t next_seg = (uint16_t)(seg + 1u);
		uint8_t rsp_tlvs[5] = {
			0x40u, 0x02u, 0x00u,
			(uint8_t)(next_seg & 0xffu),
			(uint8_t)(next_seg >> 8),
		};
		n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu + 1), r.message, r.service, r.cid, 0u,
		    rsp_tlvs, (uint32_t)sizeof(rsp_tlvs), bb_out, sizeof(bb_out));
		if (n != 0) {
			bb_push(channel, bb_out, n);
		}
		if (tot != 0u && (uint32_t)seg + 1u == (uint32_t)tot) {
			bb_bsp_a000_fin_cnt++;
			uint8_t itlvs[9] = {
				0x01u, 0x02u, 0x00u, (uint8_t)(ftype & 0xffu), 0x00u,
				0x10u, 0x01u, 0x00u, sub_id,
			};
			uint32_t in = bbq_private_message(BBQ_INDICATION, 0u, 0xa001u, 0xe2u, r.cid, 0u,
			    itlvs, (uint32_t)sizeof(itlvs), bb_out, sizeof(bb_out));
			if (in != 0u) {
				bb_push(channel, bb_out, in);
				bb_bsp_a001_sent++;
			}
			IOLog("annibale-bb: bsp 0xa000/0xa001 ftype=%u sub=%u seg=%u/%u ch=%u cid=%u\n",
			    ftype, (unsigned)sub_id, seg, tot, channel, r.cid);
		}
		return;
	}
	if ((r.service == 0xe2u &&
	     (r.message == 0x8801u || r.message == 0x8802u || r.message == 0xe009u ||
	      r.message == 0xe014u || r.message == 0xe018u || r.message == 0xe00fu ||
	      r.message == 0xe00du || r.message == 0xe029u)) ||
	    (r.service == 0xe1u &&
	     (r.message == 0x0038u || r.message == 0x0033u || r.message == 0x0034u ||
	      r.message == 0x003bu || r.message == 0x0023u || r.message == 0x002fu)) ||
	    (r.service == 0xe6u && r.message == 0x0001u) ||
	    (r.service == 0xe5u && r.message == 0x0800u)) {
		n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu + 1), r.message, r.service, r.cid, 0u,
		    NULL, 0, bb_out, sizeof(bb_out));
		if (n != 0) {
			bb_push(channel, bb_out, n);
		}
		return;
	}

	for (uint32_t i = 0; i < bb_private_count && !seen; i++) {
		seen = bb_private_seen[i] == key;
	}
	if (!seen) {
		if (bb_private_count < 64u) {
			bb_private_seen[bb_private_count++] = key;
		}
		IOLog("annibale-bb: private service 0x%x message 0x%x (%u bytes) answered not supported\n", r.service, r.message, r.len);
	}
	n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu + 1), r.message, r.service, r.cid, BBQ_ERR_NOT_SUPPORTED, NULL, 0,
	    bb_out, sizeof(bb_out));
	if (n != 0) {
		bb_push(channel, bb_out, n);
	}
}

static void
bb_host_qmux(uint32_t channel, const uint8_t *data, uint32_t len)
{
	uint32_t qmux = channel == BBB_QMUX1 ? 0u : 1u;
	struct bbq_result r = bbq_host(&bb_qmux, qmux, data, len, bb_out, sizeof(bb_out));

	if (len >= BBQ_HDR) {
		bb_trace("host", qmux + 1u, data[4], data[5], data + BBQ_HDR, len - BBQ_HDR);
	}
	switch (r.action) {
	case BBQ_REPLY:
		if (data[4] == 0 && bb_trace_lines < BB_TRACE_BUDGET) {
			bb_trace_lines++;
			IOLog("annibale-bb: ctl ch %u msg 0x%x service 0x%x cid %u slot %d\n", qmux + 1u, r.message, r.service, r.cid, r.slot);
		}
		bb_push(channel, bb_out, r.len);
		break;
	case BBQ_FORWARD: {
		const uint8_t *sdu_in = data + BBQ_HDR;
		uint8_t nas_sub = bb_slot_nas_sub[r.slot] & 1u;
		if (r.service == 0x02u && (r.message == 0x002eu || r.message == 0x002du) && r.len >= BBQ_SDU_HDR) {
			uint32_t ovl = 0u;
			const uint8_t *ov = bbq_tlv(sdu_in + BBQ_SDU_HDR, r.len - BBQ_SDU_HDR, 0x01u, &ovl);
			if (ov != NULL && ovl >= 1u) {
				bb_dms_op_mode = ov[0];
				bb_dms_op_mode_valid = true;
			}
		}
		if (r.service == 0x03u) {
			bb_slot_shared_nas[r.slot] = 1u;
			if (r.message == 0x0073u) {
				bb_nas_ims_73_seen[nas_sub & 1u] = 1u;
			}
			if (r.message == 0x0045u && r.len >= BBQ_SDU_HDR) {
				uint32_t bvl = 0u;
				const uint8_t *bv = bbq_tlv(sdu_in + BBQ_SDU_HDR, r.len - BBQ_SDU_HDR, 0x01u, &bvl);
				if (bv != NULL && bvl >= 1u) {
					uint32_t raw_sub = (bvl >= 4u) ? bb_rd_le32(bv) : (uint32_t)bv[0];
					nas_sub = (raw_sub == 1u) ? 1u : 0u;
					bb_slot_nas_sub[r.slot] = nas_sub;
					bb_nas_bind_count++;
					bb_nas_bind_raw_mask |= (1u << (raw_sub & 31u));
					if (bb_nas_pool_bound[nas_sub] == 2u) {
						uint32_t n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu_in + 1),
						    0x0045u, 0x03u, r.cid, 0u, NULL, 0, bb_out, sizeof(bb_out));
						if (n != 0u) bb_push(channel, bb_out, n);
						bb_nas_bind_cached++;
						break;
					}
					bb_nas_pool_bound[nas_sub] = 1u;
				}
			}
		}
		if (r.len >= BBQ_SDU_HDR && sdu_in[0] == BBQ_REQUEST) {
			bb_track_call_depth_locked(r.service, r.message, sdu_in, r.len);
			enum bb_apple_policy pol = bb_apple_msg_policy(r.service, r.message);
			if (pol != BB_APPLE_PASS) {
				uint32_t err = (pol == BB_APPLE_UNSUPP) ? BBQ_ERR_NOT_SUPPORTED : 0u;
				uint32_t n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu_in + 1),
				    r.message, r.service, r.cid, err, NULL, 0, bb_out, sizeof(bb_out));
				if (n != 0u) bb_push(channel, bb_out, n);
				bb_apple_blocked++;
				if (pol == BB_APPLE_OK && r.service == 0x03u && r.message == 0x00a1u) {
					uint32_t sdu_tlen = bbq_rd16(sdu_in + 5);
					uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= r.len) ? sdu_tlen : (r.len - BBQ_SDU_HDR);
					const uint8_t *tlvs = sdu_in + BBQ_SDU_HDR;
					uint32_t v01_len = 0u, v10_len = 0u, v11_len = 0u;
					const uint8_t *v01 = (avail > 0u) ? bbq_tlv(tlvs, avail, 0x01u, &v01_len) : NULL;
					const uint8_t *v10 = (avail > 0u) ? bbq_tlv(tlvs, avail, 0x10u, &v10_len) : NULL;
					const uint8_t *v11 = (avail > 0u) ? bbq_tlv(tlvs, avail, 0x11u, &v11_len) : NULL;
					if (v01 != NULL && v01_len == 4u && bb_rd_le32(v01) == 0u &&
					    v10 != NULL && v10_len == 8u) {
						uint8_t e4_tlvs[22];
						uint32_t e4_len = 0u;
						/* TLV 0x01: Response = 1 (Success; 0 underflows to Error) */
						e4_tlvs[e4_len++] = 0x01u;
						e4_tlvs[e4_len++] = 4u;
						e4_tlvs[e4_len++] = 0u;
						e4_tlvs[e4_len++] = 1u;
						e4_tlvs[e4_len++] = 0u;
						e4_tlvs[e4_len++] = 0u;
						e4_tlvs[e4_len++] = 0u;
						/* TLV 0x02: 8-byte call_type echoed from req TLV 0x10 */
						e4_tlvs[e4_len++] = 0x02u;
						e4_tlvs[e4_len++] = 8u;
						e4_tlvs[e4_len++] = 0u;
						memcpy(e4_tlvs + e4_len, v10, 8u);
						e4_len += 8u;
						uint8_t has_v11 = 0u, v11_val = 0u;
						if (v11 != NULL && v11_len >= 1u) {
							e4_tlvs[e4_len++] = 0x03u;
							e4_tlvs[e4_len++] = 1u;
							e4_tlvs[e4_len++] = 0u;
							e4_tlvs[e4_len++] = v11[0];
							has_v11 = 1u;
							v11_val = v11[0];
						}
						uint32_t e4_n = bbq_private_message(BBQ_INDICATION, 0u,
						    0x00e4u, 0x03u, r.cid, 0u, e4_tlvs, e4_len,
						    bb_out, sizeof(bb_out));
						if (e4_n != 0u) bb_push(channel, bb_out, e4_n);
						static uint32_t bb_e4_logs;
						if (bb_e4_logs++ < 16u) {
							IOLog("annibale-bb: nas 0x00a1 start -> synth 0x00e4 cid=%u has_v11=%u v11=0x%x\n",
							    r.cid, has_v11, v11_val);
						}
					}
				}
				break;
			}
		}
		if (r.service == 0x0bu) {
			bb_snoop_uim_tx_locked((uint32_t)r.slot, sdu_in, r.len);
		}
		uint32_t clen = bb_clean_outbound_sdu_locked((uint8_t)r.slot, r.cid, r.service, nas_sub,
		    sdu_in, r.len, bb_clean_buf, sizeof(bb_clean_buf));
		if (clen >= BBQ_SDU_HDR) {
			if (r.service == 0x03u && (r.message == 0x0003u || r.message == 0x0033u) &&
			    bbq_rd16(bb_clean_buf + 5) == 0u) {
				uint32_t n = bbq_private_message(BBQ_RESPONSE, bbq_rd16(sdu_in + 1),
				    r.message, 0x03u, r.cid, 0u, NULL, 0, bb_out, sizeof(bb_out));
				if (n != 0u) bb_push(channel, bb_out, n);
				bb_nas_0003_empty_ok++;
				break;
			}
			struct bbq_result r2 = r;
			r2.len = clen;
			bb_queue_tx(r2, bb_clean_buf);
		} else {
			bb_queue_tx(r, sdu_in);
		}
		break;
	}
	case BBQ_PRIVATE:
		bb_private(channel, r, data + BBQ_HDR);
		break;
	case BBQ_DROP:
		break;
	}
}

/* One write from the host on a channel, after its bytes were copied in. */
static void
bb_host_write(uint32_t channel, const uint8_t *data, uint32_t len)
{
	bb_channel *c = &bb_ch[channel];

	c->frames_in++;
	c->bytes_in += len;
	if (channel == BBB_QMUX1 || channel == BBB_QMUX2) {
		bb_host_qmux(channel, data, len);
		return;
	}
	/* Nothing answers the other channels yet. SAHARA packets start with command and length words; their first writes are logged. */
	if (c->frames_in <= 16u) {
		IOLog("annibale-bb: %s write %u: %u bytes, words 0x%x 0x%x\n", bbb_channels[channel].name, c->frames_in, len,
		    len >= 4 ? (uint32_t)(data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24) : 0u,
		    len >= 8 ? (uint32_t)(data[4] | data[5] << 8 | data[6] << 16 | (uint32_t)data[7] << 24) : 0u);
	}
}

/* ------------------------------------------------------------------ the modem side (the worker thread) */

static void bb_wds_observe_rx_locked(uint32_t slot, const uint8_t *sdu, uint32_t len);

static void
bb_maybe_push_nas_74_locked(uint8_t rx_sub)
{
	if (rx_sub >= 2u || !bb_nas_ims_73_seen[rx_sub] || bb_nas_ims_pref_valid[rx_sub]) {
		return;
	}
	uint8_t sm = bb_radio_ims_sys_mode_locked(rx_sub);
	if (sm == 0u) {
		return;
	}
	uint8_t tlv74[12];
	memset(tlv74, 0, sizeof(tlv74));
	tlv74[0] = 0x01u;
	tlv74[1] = 0x09u;
	tlv74[2] = 0x00u;
	tlv74[3] = sm;
	tlv74[4] = 0x03u; /* Voice | Sms */
	uint32_t pushed = 0u;
	for (unsigned s = 0; s < BBQ_MAX_CLIENTS; s++) {
		if (bb_slot_shared_nas[s] && (bb_slot_nas_sub[s] & 1u) == rx_sub &&
		    bb_qmux.client[s].state == BBQ_OPEN && bb_qmux.client[s].service == 0x03u) {
			uint32_t n = bbq_private_message(BBQ_INDICATION, 0u, 0x0074u, 0x03u,
			    bb_qmux.client[s].cid, 0u, tlv74, 12u, bb_out, sizeof(bb_out));
			if (n != 0u) {
				bb_push(bb_qmux_channel(bb_qmux.client[s].channel), bb_out, n);
				pushed++;
			}
		}
	}
	if (pushed > 0u) {
		bb_nas_ims_pref_valid[rx_sub] = 1u;
		bb_nas_ims_74_synth++;
		IOLog("annibale-bb: synth nas 0x0074 sub=%u sm=0x%02x clients=%u\n",
		    (unsigned)rx_sub, (unsigned)sm, pushed);
	}
}

static void
bb_qrtr_receive(void *context, uint32_t node, uint32_t port, const void *data, size_t length)
{
	const uint8_t *sdu = static_cast<const uint8_t *>(data);
	struct bbq_result r;

	if (length > BB_FRAME_MAX - BBQ_HDR || bb_lock == NULL) {
		return;
	}
	if (context == BB_NAS_SHARED_CTX_0 || context == BB_NAS_SHARED_CTX_1) {
		uint8_t rx_sub = (context == BB_NAS_SHARED_CTX_1) ? 1u : 0u;
		if (length < BBQ_SDU_HDR) {
			return;
		}
		IOLockLock(bb_lock);
		if (sdu[0] == BBQ_RESPONSE) {
			uint16_t wire_txn = (uint16_t)bbq_rd16(sdu + 1);
			bool matched = false;
			for (unsigned i = 0; i < BB_NAS_MUX_TXNS; i++) {
				if (bb_nas_txns[i].used && bb_nas_txns[i].wire_txn == wire_txn &&
				    bb_nas_txns[i].sub == rx_sub) {
					matched = true;
					unsigned target_slot = bb_nas_txns[i].slot;
					uint16_t orig_txn = bb_nas_txns[i].orig_txn;
					uint8_t is_bind = bb_nas_txns[i].is_bind;
					uint8_t is_int = bb_nas_txns[i].is_internal;
					uint16_t int_msg = bb_nas_txns[i].msg_id;
					bb_nas_txns[i].used = 0;
					if (is_int) {
						uint16_t r_err = 0u;
						uint32_t rvl = 0u;
						const uint8_t *rv = bbq_tlv(sdu + BBQ_SDU_HDR, (uint32_t)length - BBQ_SDU_HDR, 0x02u, &rvl);
						if (rv != NULL && rvl >= 4u) r_err = (bbq_rd16(rv) == 0u) ? 0u : (uint16_t)bbq_rd16(rv + 2);
						if (int_msg == 0x004bu) {
							bb_dsds_guard.sent_pending = 0u;
							if (r_err == 0u) bb_nas_4b_ok++; else bb_nas_4b_err++;
							IOLog("annibale-bb: nas 0x004b rsp sub=%u mask=0x%x err=0x%x\n",
							    (unsigned)rx_sub, (unsigned)bb_dsds_guard.applied_mask, (unsigned)r_err);
							if (r_err == 0u) {
								uint8_t act_sub = (bb_dsds_guard.applied_mask == 0x02u) ? 1u : 0u;
								if ((bb_nas33_int_req.auto_sent_mask & (1u << act_sub)) == 0u) {
									bb_nas33_int_req.auto_sent_mask |= (uint8_t)(1u << act_sub);
									bb_nas33_int_req.fallback_stage = 0u;
									bb_nas33_int_req.sub = act_sub;
									bb_nas33_int_req.usage_pref = 2u;
									bb_nas33_int_req.srv_domain = 1u;
									bb_nas33_int_req.mode_pref = 0x005cu;
									bb_nas33_int_req.nr5g_disable = 0u;
									bb_nas33_int_req.pending = 1u;
								}
							}
						} else if (int_msg == 0x0033u) {
							IOLog("annibale-bb: nas 0x0033 int rsp sub=%u stage=%u err=0x%x\n",
							    (unsigned)rx_sub, (unsigned)bb_nas33_int_req.fallback_stage, (unsigned)r_err);
							if (r_err == 0u) {
								bb_nas33_int_req.ok_cnt++;
								bb_nas33_int_req.fallback_stage = 0u;
							} else {
								bb_nas33_int_req.err_cnt++;
								if (bb_nas33_int_req.fallback_stage == 0u) {
									bb_nas33_int_req.fallback_stage = 1u;
									bb_nas33_int_req.sub = rx_sub;
									bb_nas33_int_req.mode_pref = 0u;
									bb_nas33_int_req.nr5g_disable = 0xffu;
									bb_nas33_int_req.pending = 1u;
								} else if (bb_nas33_int_req.fallback_stage == 1u) {
									bb_nas33_int_req.fallback_stage = 2u;
									bb_nas33_int_req.sub = rx_sub;
									bb_nas33_int_req.usage_pref = 0u;
									bb_nas33_int_req.mode_pref = 0u;
									bb_nas33_int_req.nr5g_disable = 0xffu;
									bb_nas33_int_req.pending = 1u;
								}
							}
						}
						break;
					}
					if (is_bind) {
						uint32_t rvl = 0u;
						const uint8_t *rv = bbq_tlv(sdu + BBQ_SDU_HDR, (uint32_t)length - BBQ_SDU_HDR, 0x02u, &rvl);
						if (rv != NULL && rvl >= 4u && bbq_rd16(rv) == 0u) bb_nas_pool_bound[rx_sub] = 2u;
						else if (bb_nas_pool_bound[rx_sub] != 2u) bb_nas_pool_bound[rx_sub] = 0u;
					}
					uint16_t nas_msg = (uint16_t)bbq_rd16(sdu + 3);
					const uint8_t *rx_sdu = bb_rx_copy;
					uint32_t rx_len = (uint32_t)length;
					memcpy(bb_rx_copy, sdu, length);
					bbq_wr16(bb_rx_copy + 1, orig_txn);
					bb_radio_observe_nas_locked(rx_sub, bb_rx_copy, (uint32_t)length);
					bb_process_nas_rx_locked(rx_sub, bb_qmux.client[target_slot].cid, bb_rx_copy,
					    (uint32_t)length, bb_rx_copy, sizeof(bb_rx_copy), &rx_sdu, &rx_len);
					r = bbq_modem(&bb_qmux, target_slot, node, port, rx_sdu,
					    rx_len, bb_out, sizeof(bb_out));
					if (r.action == BBQ_REPLY) {
						bb_trace("modem", r.channel + 1u, r.service, r.cid, rx_sdu, rx_len);
						bb_push(bb_qmux_channel(r.channel), bb_out, r.len);
					}
					if (nas_msg == 0x004du || nas_msg == 0x004eu) {
						bb_maybe_push_nas_74_locked(rx_sub);
					}
					break;
				}
			}
			if (!matched) bb_nas_txn_miss++;
		} else if (sdu[0] == BBQ_INDICATION) {
			uint16_t nas_msg = (uint16_t)bbq_rd16(sdu + 3);
			bool traced = false;
			const uint8_t *rx_sdu = sdu;
			uint32_t rx_len = (uint32_t)length;
			bb_radio_observe_nas_locked(rx_sub, sdu, (uint32_t)length);
			bb_process_nas_rx_locked(rx_sub, 0u, sdu, (uint32_t)length,
			    bb_rx_copy, sizeof(bb_rx_copy), &rx_sdu, &rx_len);
			for (unsigned s = 0; s < BBQ_MAX_CLIENTS; s++) {
				if (bb_slot_shared_nas[s] && (bb_slot_nas_sub[s] & 1u) == rx_sub &&
				    bb_qmux.client[s].state == BBQ_OPEN) {
					r = bbq_modem(&bb_qmux, s, node, port, rx_sdu, rx_len, bb_out, sizeof(bb_out));
					if (r.action == BBQ_REPLY) {
						if (!traced) {
							bb_trace("modem", r.channel + 1u, r.service, r.cid, rx_sdu, rx_len);
							traced = true;
						}
						bb_push(bb_qmux_channel(r.channel), bb_out, r.len);
					}
				}
			}
			if (nas_msg == 0x004du || nas_msg == 0x004eu) {
				bb_maybe_push_nas_74_locked(rx_sub);
			}
		}
		IOLockUnlock(bb_lock);
		return;
	}
	unsigned slot = (unsigned)((uintptr_t)context - 1u);
	const uint8_t *rx_sdu = sdu;
	uint32_t rx_len = (uint32_t)length;
	bool wda_qmap_set = false;
	uint32_t wda_ul = 0u, wda_dl = 0u;
	IOLockLock(bb_lock);
	if (slot < BBQ_MAX_CLIENTS && bb_qmux.client[slot].state == BBQ_OPEN) {
		if (bb_qmux.client[slot].service == 0x05u && rx_len >= BBQ_SDU_HDR &&
		    sdu[0] == BBQ_RESPONSE && bbq_rd16(sdu + 3) == 0x005cu) {
			bb_wms_5c_inflight = false;
			bb_wms_5c_polls = 0;
			bb_wms_5c_promote_locked();
		} else if (bb_qmux.client[slot].service == 0x01u && rx_len >= BBQ_SDU_HDR &&
		    sdu[0] == BBQ_RESPONSE && bbq_rd16(sdu + 3) == 0x0028u &&
		    bb_wds_c7_take_locked((uint8_t)slot, bb_qmux.client[slot].cid, (uint16_t)bbq_rd16(sdu + 1))) {
			memcpy(bb_rx_copy, sdu, rx_len);
			bbq_wr16(bb_rx_copy + 3, 0x00c7u);
			rx_sdu = bb_rx_copy;
		} else if (bb_qmux.client[slot].service == 0x01u && rx_len >= BBQ_SDU_HDR &&
		    rx_len <= sizeof(bb_rx_copy) &&
		    sdu[0] == BBQ_RESPONSE && bbq_rd16(sdu + 3) == 0x0020u) {
			uint32_t sdu_tlen = bbq_rd16(sdu + 5);
			uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= rx_len) ? sdu_tlen : (rx_len - BBQ_SDU_HDR);
			const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
			uint32_t rvl = 0u, vvl = 0u;
			const uint8_t *rv = bbq_tlv(tlvs, avail, 0x02u, &rvl);
			const uint8_t *vcer = bbq_tlv(tlvs, avail, 0x11u, &vvl);
			if (rv != NULL && rvl >= 4u &&
			    bbq_rd16(rv) == 1u && bbq_rd16(rv + 2) == 0x000Eu &&
			    vcer != NULL && vvl >= 4u && bbq_rd16(vcer) == 0x0006u) {
				uint16_t vcause = (uint16_t)bbq_rd16(vcer + 2);
				if (vcause == 0x0033u || vcause == 0x0032u) {
					uint16_t new_cause = (vcause == 0x0033u) ? 0x00D0u : 0x00D1u;
					size_t off = (size_t)(vcer - sdu);
					memcpy(bb_rx_copy, sdu, rx_len);
					bbq_wr16(bb_rx_copy + off, 0x0002u);
					bbq_wr16(bb_rx_copy + off + 2, new_cause);
					rx_sdu = bb_rx_copy;
					IOLog("annibale-bb: wds 0x0020 vcer 3gpp:0x%x -> internal:0x%x slot=%u cid=%u\n",
					    (unsigned)vcause, (unsigned)new_cause, slot,
					    (unsigned)bb_qmux.client[slot].cid);
				}
			}
		} else if (bb_qmux.client[slot].service == 0x02u && rx_len >= BBQ_SDU_HDR &&
		    sdu[0] == BBQ_RESPONSE && bbq_rd16(sdu + 3) == 0x0025u) {
			bb_fixup_dms_serials(bb_qmux.client[slot].cid, sdu, rx_len,
			    bb_rx_copy, sizeof(bb_rx_copy), &rx_sdu, &rx_len);
		} else if (bb_qmux.client[slot].service == 0x02u && rx_len >= BBQ_SDU_HDR &&
		    sdu[0] == BBQ_RESPONSE && bbq_rd16(sdu + 3) == 0x002du) {
			uint32_t rvl = 0u, ovl = 0u;
			const uint8_t *rv = bbq_tlv(sdu + BBQ_SDU_HDR, rx_len - BBQ_SDU_HDR, 0x02u, &rvl);
			const uint8_t *ov = bbq_tlv(sdu + BBQ_SDU_HDR, rx_len - BBQ_SDU_HDR, 0x01u, &ovl);
			if (rv != NULL && rvl >= 4u && bbq_rd16(rv) == 0u && ov != NULL && ovl >= 1u) {
				bb_dms_op_mode = ov[0];
				bb_dms_op_mode_valid = true;
			}
		} else if (bb_qmux.client[slot].service == 0x03u && rx_len >= BBQ_SDU_HDR) {
			bb_radio_observe_nas_locked(0u, sdu, rx_len);
			bb_process_nas_rx_locked(0u, bb_qmux.client[slot].cid, sdu, rx_len,
			    bb_rx_copy, sizeof(bb_rx_copy), &rx_sdu, &rx_len);
		} else if (bb_qmux.client[slot].service == 0x0bu && rx_len >= BBQ_SDU_HDR) {
			bb_dsds_observe_uim_sdu_locked(sdu, rx_len);
		}
	}
	r = bbq_modem(&bb_qmux, slot, node, port, rx_sdu, rx_len, bb_out, sizeof(bb_out));
	if (r.action == BBQ_REPLY) {
		bb_trace("modem", r.channel + 1u, r.service, r.cid, rx_sdu, rx_len);
		bb_push(bb_qmux_channel(r.channel), bb_out, r.len);
		if (slot < BBQ_MAX_CLIENTS && bb_qmux.client[slot].state == BBQ_OPEN) {
			if (bb_qmux.client[slot].service == 0x0bu && rx_len >= BBQ_SDU_HDR &&
			    rx_sdu[0] == BBQ_RESPONSE && bbq_rd16(rx_sdu + 3) == 0x0020u) {
				bb_snoop_uim_rx_locked(slot, rx_sdu, rx_len);
			} else if (bb_qmux.client[slot].service == 0x01u) {
				bb_wds_observe_rx_locked(slot, rx_sdu, rx_len);
			} else if (bb_qmux.client[slot].service == 0x1au && rx_len >= BBQ_SDU_HDR &&
			    rx_sdu[0] == BBQ_RESPONSE && bbq_rd16(rx_sdu + 3) == 0x0020u) {
				uint32_t sdu_tlen = bbq_rd16(rx_sdu + 5);
				uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= rx_len) ? sdu_tlen : (rx_len - BBQ_SDU_HDR);
				const uint8_t *tlvs = rx_sdu + BBQ_SDU_HDR;
				uint32_t rvl = 0u, uvl = 0u, dvl = 0u;
				const uint8_t *rv = bbq_tlv(tlvs, avail, 0x02u, &rvl);
				if (rv != NULL && rvl >= 4u && bbq_rd16(rv) == 0u) {
					const uint8_t *uv = bbq_tlv(tlvs, avail, 0x12u, &uvl);
					const uint8_t *dv = bbq_tlv(tlvs, avail, 0x13u, &dvl);
					if (uv != NULL && uvl >= 4u) wda_ul = bb_rd_le32(uv);
					if (dv != NULL && dvl >= 4u) wda_dl = bb_rd_le32(dv);
					if (wda_ul != 0u || wda_dl != 0u) wda_qmap_set = true;
				}
			}
		}
	}
	IOLockUnlock(bb_lock);
	if (wda_qmap_set) {
		annibale_ipa_set_qmap_mode(wda_ul, wda_dl);
	}
}
static void
bb_wds_push_dad_slot_locked(uint32_t slot, const uint8_t target_ipv6[16], uint8_t prefix_len)
{
	if (slot >= BBQ_MAX_CLIENTS || bb_qmux.client[slot].state != BBQ_OPEN) return;
	uint8_t tlv[20];
	tlv[0] = 0x01u;
	tlv[1] = 17u;
	tlv[2] = 0u;
	memcpy(tlv + 3u, target_ipv6, 16u);
	tlv[19] = (prefix_len != 0u) ? prefix_len : 64u;
	uint32_t n = bbq_private_message(BBQ_INDICATION, 0u, 0x5561u, 0x01u,
	    bb_qmux.client[slot].cid, 0u, tlv, 20u, bb_out, sizeof(bb_out));
	if (n != 0u) {
		bb_push(bb_qmux_channel(bb_qmux.client[slot].channel), bb_out, n);
		bb_wds_5561_tx++;
	}
}

static void
bb_wds_observe_rx_locked(uint32_t slot, const uint8_t *sdu, uint32_t len)
{
	if (slot >= BBQ_MAX_CLIENTS || sdu == NULL || len < BBQ_SDU_HDR ||
	    bb_qmux.client[slot].service != 0x01u) return;
	uint16_t msg_id = (uint16_t)bbq_rd16(sdu + 3);
	uint32_t sdu_tlen = bbq_rd16(sdu + 5);
	uint32_t avail = (BBQ_SDU_HDR + sdu_tlen <= len) ? sdu_tlen : (len - BBQ_SDU_HDR);
	const uint8_t *tlvs = sdu + BBQ_SDU_HDR;
	uint8_t mux = bb_wds_track[slot].mux_id;
	uint32_t vl = 0u;
	if (sdu[0] == BBQ_INDICATION && msg_id == 0x0022u) {
		const uint8_t *fv = bbq_tlv(tlvs, avail, 0x12u, &vl);
		if (fv != NULL && vl >= 1u && (fv[0] == 4u || fv[0] == 6u)) {
			bb_wds_track[slot].ip_ver = fv[0];
		}
		const uint8_t *sv = bbq_tlv(tlvs, avail, 0x01u, &vl);
		if (sv != NULL && vl >= 1u) {
			if (sv[0] == 2u) {
				bb_wds_track[slot].up = 1u;
			} else if (sv[0] == 1u) {
				bb_wds_track[slot].up = 0u;
				if (mux >= 1u && mux <= BB_WDS_PDP_MAX) {
					bb_wds_dad_last[mux - 1u].valid = 0u;
				}
			}
		}
	} else if (sdu[0] == BBQ_RESPONSE && msg_id == 0x0020u) {
		const uint8_t *rv = bbq_tlv(tlvs, avail, 0x02u, &vl);
		if (rv != NULL && vl >= 4u && bbq_rd16(rv) == 0u) {
			bb_wds_track[slot].up = 1u;
		}
	} else if (sdu[0] == BBQ_RESPONSE && msg_id == 0x002Du) {
		const uint8_t *rv = bbq_tlv(tlvs, avail, 0x02u, &vl);
		if (rv != NULL && vl >= 4u && bbq_rd16(rv) == 0u) {
			uint32_t v25_len = 0u;
			const uint8_t *v25 = bbq_tlv(tlvs, avail, 0x25u, &v25_len);
			if (v25 != NULL && v25_len >= 17u && bb_ipv6_is_global_unicast(v25)) {
				bb_wds_track[slot].ip_ver = 6u;
			}
			if (bb_wds_track[slot].ip_ver == 6u) {
				if (mux >= 1u && mux <= BB_WDS_PDP_MAX && bb_wds_dad_last[mux - 1u].valid) {
					bb_wds_push_dad_slot_locked(slot, bb_wds_dad_last[mux - 1u].addr, 64u);
					IOLog("annibale-bb: wds 0x002d dad_push slot=%u cid=%u mux=%u src=cache\n",
					    slot, (unsigned)bb_qmux.client[slot].cid, (unsigned)mux);
				} else if (v25 != NULL && v25_len >= 17u && bb_ipv6_is_global_unicast(v25)) {
					uint8_t plen = (v25[16] >= 1u && v25[16] <= 128u) ? v25[16] : 64u;
					bb_wds_push_dad_slot_locked(slot, v25, plen);
					IOLog("annibale-bb: wds 0x002d dad_push slot=%u cid=%u mux=%u src=tlv25\n",
					    slot, (unsigned)bb_qmux.client[slot].cid, (unsigned)mux);
				}
			}
		}
	}
}

void
annibale_bb_on_ipv6_dad(uint8_t mux_id, const uint8_t target_ipv6[16])
{
	if (mux_id < 1u || mux_id > BB_WDS_PDP_MAX || target_ipv6 == NULL ||
	    bb_lock == NULL || !bb_published || !bb_ipv6_is_global_unicast(target_ipv6)) {
		return;
	}
	IOLockLock(bb_lock);
	bb_wds_dad_events++;
	bb_wds_dad_last[mux_id - 1u].valid = 1u;
	memcpy(bb_wds_dad_last[mux_id - 1u].addr, target_ipv6, 16u);
	for (uint32_t slot = 0u; slot < BBQ_MAX_CLIENTS; slot++) {
		if (bb_qmux.client[slot].state == BBQ_OPEN &&
		    bb_qmux.client[slot].service == 0x01u &&
		    bb_wds_track[slot].up != 0u &&
		    bb_wds_track[slot].mux_id == mux_id &&
		    bb_wds_track[slot].ip_ver == 6u) {
			bb_wds_push_dad_slot_locked(slot, target_ipv6, 64u);
		}
	}
	IOLockUnlock(bb_lock);
}


/* Clients whose server has gone are revoked (bb_lock held). */
static void
bb_check_servers(void)
{
	for (unsigned i = 0; i < BBQ_MAX_CLIENTS; i++) {
		const struct bbq_client *c = &bb_qmux.client[i];
		uint32_t node = 0, port = 0, service, old_node, old_port;
		struct bbq_result r;

		if (c->state != BBQ_OPEN || c->private_service ||
		    (annibale_qrtr_server_find(c->service, &node, &port) && node == c->node && port == c->port)) {
			continue;
		}
		service = c->service;
		old_node = c->node;
		old_port = c->port;
		IOLog("annibale-bb: service 0x%x at %u:%u has gone; its clients are revoked\n", service, old_node, old_port);
		for (r = bbq_revoke_next(&bb_qmux, service, old_node, old_port, bb_out, sizeof(bb_out)); r.action == BBQ_REPLY;
		    r = bbq_revoke_next(&bb_qmux, service, old_node, old_port, bb_out, sizeof(bb_out))) {
			bb_push(bb_qmux_channel(r.channel), bb_out, r.len);
		}
	}
}

int
annibale_bb_pending(void)
{
	int pending;

	if (!bb_published) {
		return 0;
	}
	uint8_t dsds_w = 0u;
	IOLockLock(bb_lock);
	bool nas33_ready = bb_nas33_int_req.pending && bb_nas33_int_req.sub < 2u &&
	    bb_nas_pool_used[bb_nas33_int_req.sub] && bb_nas_shared_port[bb_nas33_int_req.sub] != NULL &&
	    bb_nas_pool_bound[bb_nas33_int_req.sub] == 2u;
	pending = bb_tx_count != 0 || bbq_next_closing(&bb_qmux) >= 0 ||
	    (!bb_wms_5c_inflight && bb_wms_5c_defer_count != 0u) ||
	    bb_dsds_should_send_004b_locked(&dsds_w) || nas33_ready;
	IOLockUnlock(bb_lock);
	return pending;
}

int
annibale_bb_in_call(void)
{
	if (!bb_published) {
		return 0;
	}
	IOLockLock(bb_lock);
	int active = (bb_active_call_depth > 0u) ? 1 : 0;
	IOLockUnlock(bb_lock);
	return active;
}

void
annibale_bb_poll(void)
{
	if (!bb_published) {
		return;
	}
	/* Released clients: their ports are closed (the router sends DEL_CLIENT), then the slot is free. */
	for (;;) {
		struct annibale_qrtr_port *port;
		int slot;

		IOLockLock(bb_lock);
		slot = bbq_next_closing(&bb_qmux);
		if (slot >= 0 && bb_slot_shared_nas[slot]) {
			bb_slot_shared_nas[slot] = 0;
			bb_slot_nas_sub[slot] = 0;
			port = NULL;
			for (unsigned i = 0; i < BB_NAS_MUX_TXNS; i++) {
				if (bb_nas_txns[i].used && bb_nas_txns[i].slot == (uint16_t)slot) {
					bb_nas_txns[i].used = 0;
				}
			}
		} else {
			port = slot >= 0 ? bb_port[slot] : NULL;
			if (slot >= 0) {
				bb_port[slot] = NULL;
			}
		}
		IOLockUnlock(bb_lock);
		if (slot < 0) {
			break;
		}
		if (port != NULL) {
			annibale_qrtr.close(port);
		}
		IOLockLock(bb_lock);
		for (uint32_t k = 0u; k < BB_WDS_C7_MAP_CAP; k++) {
			if (bb_wds_c7_map[k].used && bb_wds_c7_map[k].slot == (uint8_t)slot) bb_wds_c7_map[k].used = 0u;
		}
		for (uint32_t k = 0u; k < BB_UIM_TXNS; k++) {
			if (bb_uim_txns[k].used && bb_uim_txns[k].slot == (uint8_t)slot) bb_uim_txns[k].used = 0u;
		}
		memset(&bb_wds_track[(unsigned)slot], 0, sizeof(bb_wds_track[0]));
		bbq_slot_free(&bb_qmux, (unsigned)slot);
		bool any_v = false;
		for (unsigned k = 0u; k < BBQ_MAX_CLIENTS; k++) {
			if (bb_qmux.client[k].state == BBQ_OPEN && bb_qmux.client[k].service == 0x09u) { any_v = true; break; }
		}
		if (!any_v) bb_active_call_depth = 0u;
		IOLockUnlock(bb_lock);
	}
	IOLockLock(bb_lock);
	if (bb_wms_5c_inflight && ++bb_wms_5c_polls >= 200u) {
		bb_wms_5c_inflight = false;
		bb_wms_5c_polls = 0;
	}
	bb_wms_5c_promote_locked();
	IOLockUnlock(bb_lock);

	/* Requests for the modem, in order; one that the link cannot take now waits at the head for the next cycle. */
	for (;;) {
		struct annibale_qrtr_port *port = NULL;
		bool live, use_shared = false, is_wms_5c = false;
		uint8_t nas_sub = 0;
		bb_tx tx;
		int error;

		IOLockLock(bb_lock);
		bb_wms_5c_promote_locked();
		if (bb_tx_count == 0) {
			IOLockUnlock(bb_lock);
			break;
		}
		tx = bb_txq[bb_tx_head];
		live = bb_qmux.client[tx.slot].state == BBQ_OPEN && bb_qmux.client[tx.slot].cid == tx.cid &&
		    bb_qmux.client[tx.slot].service == tx.service;
		is_wms_5c = live && tx.service == 0x05u && tx.len >= BBQ_SDU_HDR &&
		    tx.data[0] == BBQ_REQUEST && bbq_rd16(tx.data + 3) == 0x005cu;
		if (is_wms_5c && bb_wms_5c_inflight) {
			if (bb_wms_5c_defer_count < BB_WMS_5C_DEFER_MAX) {
				bb_wms_5c_defer[(bb_wms_5c_defer_head + bb_wms_5c_defer_count++) % BB_WMS_5C_DEFER_MAX] = tx;
				bb_tx_head = (bb_tx_head + 1) % BB_TX;
				bb_tx_count--;
				IOLockUnlock(bb_lock);
				continue;
			}
			IOLockUnlock(bb_lock);
			break;
		}
		if (live) {
			port = bb_port[tx.slot];
			if (port == NULL && tx.service == 0x03u &&
			    (bb_slot_shared_nas[tx.slot] || bb_count_dedicated_nas() >= BB_NAS_DEDICATED_MAX)) {
				bb_slot_shared_nas[tx.slot] = 1;
				use_shared = true;
				nas_sub = bb_slot_nas_sub[tx.slot] & 1u;
				port = bb_nas_shared_port[nas_sub];
			}
		}
		IOLockUnlock(bb_lock);
		if (live && port == NULL) {
			if (use_shared) {
				void *ctx = (nas_sub == 0u) ? BB_NAS_SHARED_CTX_0 : BB_NAS_SHARED_CTX_1;
				struct annibale_qrtr_port *opened = annibale_qrtr.open(bb_qrtr_receive, NULL, ctx);
				struct annibale_qrtr_port *dup = NULL;
				IOLockLock(bb_lock);
				if (bb_nas_shared_port[nas_sub] == NULL) {
					bb_nas_shared_port[nas_sub] = opened;
				} else {
					dup = opened;
				}
				port = bb_nas_shared_port[nas_sub];
				IOLockUnlock(bb_lock);
				if (dup != NULL) {
					annibale_qrtr.close(dup);
				}
			} else {
				port = annibale_qrtr.open(bb_qrtr_receive, NULL, (void *)(uintptr_t)(tx.slot + 1u));
				IOLockLock(bb_lock);
				bb_port[tx.slot] = port;
				IOLockUnlock(bb_lock);
			}
		}
		if (live && port != NULL && use_shared && tx.tries == 0 && tx.len >= BBQ_SDU_HDR) {
			IOLockLock(bb_lock);
			uint16_t orig_txn = (uint16_t)bbq_rd16(tx.data + 1);
			uint16_t m_id = (uint16_t)bbq_rd16(tx.data + 3);
			uint8_t is_b = (tx.data[0] == BBQ_REQUEST && m_id == 0x0045u) ? 1u : 0u;
			uint16_t wire_txn = bb_nas_txn_alloc_locked(nas_sub, (uint16_t)tx.slot, orig_txn, m_id, is_b, 0u);
			bbq_wr16(tx.data + 1, wire_txn);
			IOLockUnlock(bb_lock);
		}
		if (live && tx.tries == 0 && tx.len >= BBQ_SDU_HDR) {
			IOLockLock(bb_lock);
			bb_translate_embedded_ep(tx.service, &tx.data, &tx.len);
			bb_translate_nas_pref(tx.cid, tx.service, tx.data, tx.len);
			bb_txq[bb_tx_head].data = tx.data;
			bb_txq[bb_tx_head].len = tx.len;
			IOLockUnlock(bb_lock);
		}
		if (is_wms_5c) {
			IOLockLock(bb_lock);
			bb_wms_5c_inflight = true;
			bb_wms_5c_polls = 0;
			IOLockUnlock(bb_lock);
		}
		error = !live ? 0 : port == NULL ? ENOSPC : annibale_qrtr.send(port, tx.node, tx.port, tx.data, tx.len);
		IOLockLock(bb_lock);
		if (is_wms_5c && error != 0) {
			bb_wms_5c_inflight = false;
			bb_wms_5c_polls = 0;
		}
		if (error != 0 && error != ENOSPC && ++bb_txq[bb_tx_head].tries < BB_TX_TRIES) {
			IOLockUnlock(bb_lock);
			break;
		}
		if (error != 0) {
			bb_tx_dropped++;
			IOLog("annibale-bb: request svc 0x%x for %u:%u not sent (error %d)\n", tx.service, tx.node, tx.port, error);
		} else if (live) {
			if (use_shared) bb_nas_pool_used[nas_sub] = 1u;
			bb_trace("modem-tx", bb_qmux.client[tx.slot].channel + 1u, tx.service, tx.cid, tx.data, tx.len);
		}
		bb_tx_head = (bb_tx_head + 1) % BB_TX;
		bb_tx_count--;
		IOLockUnlock(bb_lock);
		IOFreeData(tx.data, tx.len);
	}
	uint8_t dsds_want = 0u;
	struct annibale_qrtr_port *dsds_port = NULL;
	uint16_t dsds_wtxn = 0u;
	uint32_t dsds_node = 0u, dsds_qport = 0u;
	IOLockLock(bb_lock);
	if (bb_dsds_should_send_004b_locked(&dsds_want) &&
	    annibale_qrtr_server_find(0x03u, &dsds_node, &dsds_qport)) {
		dsds_port = bb_nas_shared_port[0];
		dsds_wtxn = bb_nas_txn_alloc_locked(0u, 0xffu, 0u, 0x004bu, 0u, 1u);
		bb_dsds_guard.sent_pending = 1u;
		bb_dsds_guard.triggers++;
		bb_nas_4b_tx++;
	}
	IOLockUnlock(bb_lock);
	if (dsds_port != NULL) {
		uint8_t sdu4b[18];
		bb_dsds_build_nas_004b_sdu(dsds_wtxn, dsds_want, sdu4b);
		int err4b = annibale_qrtr.send(dsds_port, dsds_node, dsds_qport, sdu4b, sizeof(sdu4b));
		IOLockLock(bb_lock);
		if (err4b != 0) {
			bb_dsds_guard.sent_pending = 0u;
			for (unsigned i = 0; i < BB_NAS_MUX_TXNS; i++) {
				if (bb_nas_txns[i].used && bb_nas_txns[i].is_internal &&
				    bb_nas_txns[i].sub == 0u && bb_nas_txns[i].wire_txn == dsds_wtxn) {
					bb_nas_txns[i].used = 0u;
					break;
				}
			}
		} else {
			bb_dsds_guard.applied_mask = dsds_want;
			IOLog("annibale-bb: nas 0x004b tx active_subs=0x%x (uim p=0x%x a=0x%x)\n",
			    (unsigned)dsds_want, (unsigned)bb_dsds_guard.uim_present_mask,
			    (unsigned)bb_dsds_guard.uim_absent_mask);
		}
		IOLockUnlock(bb_lock);
	}
	struct annibale_qrtr_port *n33_port = NULL;
	uint8_t n33_sub = 0u, n33_usage = 0u, n33_dom = 0xffu, n33_nrdis = 0xffu;
	uint16_t n33_wtxn = 0u, n33_mode = 0u;
	uint32_t n33_node = 0u, n33_qport = 0u;
	IOLockLock(bb_lock);
	if (bb_nas33_int_req.pending && bb_nas33_int_req.sub < 2u &&
	    bb_nas_pool_used[bb_nas33_int_req.sub] &&
	    bb_nas_shared_port[bb_nas33_int_req.sub] != NULL &&
	    bb_nas_pool_bound[bb_nas33_int_req.sub] == 2u &&
	    annibale_qrtr_server_find(0x03u, &n33_node, &n33_qport)) {
		n33_sub = bb_nas33_int_req.sub;
		n33_usage = bb_nas33_int_req.usage_pref;
		n33_dom = bb_nas33_int_req.srv_domain;
		n33_mode = bb_nas33_int_req.mode_pref;
		n33_nrdis = bb_nas33_int_req.nr5g_disable;
		bb_nas33_int_req.pending = 0u;
		n33_port = bb_nas_shared_port[n33_sub];
		n33_wtxn = bb_nas_txn_alloc_locked(n33_sub, 0xffu, 0u, 0x0033u, 0u, 1u);
		bb_nas33_int_req.tx_cnt++;
	}
	IOLockUnlock(bb_lock);
	if (n33_port != NULL) {
		uint8_t sdu33[48];
		uint32_t sdu33_len = bb_build_nas_0033_sdu(n33_wtxn, n33_usage, n33_dom, n33_mode, n33_nrdis, sdu33);
		int err33 = annibale_qrtr.send(n33_port, n33_node, n33_qport, sdu33, sdu33_len);
		IOLockLock(bb_lock);
		if (err33 != 0) {
			for (unsigned i = 0; i < BB_NAS_MUX_TXNS; i++) {
				if (bb_nas_txns[i].used && bb_nas_txns[i].is_internal &&
				    bb_nas_txns[i].sub == n33_sub && bb_nas_txns[i].wire_txn == n33_wtxn) {
					bb_nas_txns[i].used = 0u;
					break;
				}
			}
		}
		IOLockUnlock(bb_lock);
		IOLog("annibale-bb: nas 0x0033 int tx sub=%u usage=%u dom=%u mode=0x%x nrdis=%u err=%d\n",
		    (unsigned)n33_sub, (unsigned)n33_usage, (unsigned)n33_dom, (unsigned)n33_mode, (unsigned)n33_nrdis, err33);
	}
	IOLockLock(bb_lock);
	if ((++bb_polls & 7u) == 0) {
		bb_check_servers();
	}
	IOLockUnlock(bb_lock);
}

/* The MPSS has stopped or restarted: every client is released and ABM is told with CTL Sync on both channels. */
void
annibale_bb_modem_reset(void)
{
	uint32_t n;

	if (!bb_published) {
		return;
	}
	IOLockLock(bb_lock);
	memset(bb_slot_shared_nas, 0, sizeof(bb_slot_shared_nas));
	memset(bb_slot_nas_sub, 0, sizeof(bb_slot_nas_sub));
	memset(bb_nas_pool_bound, 0, sizeof(bb_nas_pool_bound));
	memset(bb_nas_pool_used, 0, sizeof(bb_nas_pool_used));
	memset(bb_nas_ind_mask, 0, sizeof(bb_nas_ind_mask));
	bb_nas_bind_count = 0;
	bb_nas_bind_raw_mask = 0;
	bb_active_call_depth = 0;
	bb_dms_op_mode_valid = false;
	bb_dms_op_mode = 0;
	memset(bb_nas_txns, 0, sizeof(bb_nas_txns));
	memset(bb_uim_txns, 0, sizeof(bb_uim_txns));
	memset(bb_wds_c7_map, 0, sizeof(bb_wds_c7_map));
	bb_radio_reset_locked();
	bb_dsds_reset_locked();
	bb_wds_reset_locked();
	memset(bb_nas_ims_73_seen, 0, sizeof(bb_nas_ims_73_seen));
	memset(bb_nas_ims_pref_valid, 0, sizeof(bb_nas_ims_pref_valid));
	bb_bsp_cid = 0;
	bb_bsp_sim_pushed_mask = 0;
	memset(bb_sim_iccid_valid, 0, sizeof(bb_sim_iccid_valid));
	memset(bb_sim_imsi_valid, 0, sizeof(bb_sim_imsi_valid));
	while (bb_wms_5c_defer_count != 0u) {
		bb_tx d = bb_wms_5c_defer[bb_wms_5c_defer_head];
		bb_wms_5c_defer_head = (bb_wms_5c_defer_head + 1u) % BB_WMS_5C_DEFER_MAX;
		bb_wms_5c_defer_count--;
		if (d.data != NULL) {
			IOFreeData(d.data, d.len);
		}
	}
	bb_wms_5c_inflight = false;
	bb_wms_5c_polls = 0;
	bb_wms_5c_defer_head = 0;
	n = bbq_restart(&bb_qmux, bb_out, sizeof(bb_out));
	if (n != 0) {
		bb_push(BBB_QMUX1, bb_out, n);
		bb_push(BBB_QMUX2, bb_out, n);
	}
	IOLockUnlock(bb_lock);
	IOLog("annibale-bb: modem restarted, QMUX clients released\n");
}

void
annibale_bb_report(void)
{
	uint32_t clients = 0;

	if (!bb_published) {
		return;
	}
	IOLockLock(bb_lock);
	for (unsigned i = 0; i < BBQ_MAX_CLIENTS; i++) {
		clients += bb_qmux.client[i].state == BBQ_OPEN;
	}
	uint32_t c_wds = 0, c_dms = 0, c_nas = 0, c_nas_sh = 0, c_nas_s0 = 0, c_nas_s1 = 0, c_wms = 0, c_voice = 0, c_uim = 0, c_wda = 0;
	for (unsigned i = 0; i < BBQ_MAX_CLIENTS; i++) {
		if (bb_qmux.client[i].state != BBQ_OPEN) {
			continue;
		}
		switch (bb_qmux.client[i].service) {
		case 0x01u: c_wds++; break;
		case 0x02u: c_dms++; break;
		case 0x03u:
			c_nas++;
			if (bb_slot_shared_nas[i]) {
				c_nas_sh++;
				if (bb_slot_nas_sub[i] & 1u) c_nas_s1++; else c_nas_s0++;
			}
			break;
		case 0x05u: c_wms++; break;
		case 0x09u: c_voice++; break;
		case 0x0bu: c_uim++; break;
		case 0x1au: c_wda++; break;
		}
	}
	IOLog("annibale-bb: %u clients, dropped %u/%u, ctl accepted %u (last 0x%x), private %u, board calls %u (%u unsupported, last %u, "
	    "selectors 0x%llx), images %u\n", clients, bb_qmux.dropped, bb_tx_dropped, bb_qmux.ctl_accepted, bb_qmux.last_ctl,
	    bb_qmux.private_requests, bb_board.calls, bb_board.unsupported, bb_board.last_unsupported,
	    (unsigned long long)bb_board.unsupported_seen, bb_images);
	IOLog("annibale-bb: svcs wds=%u dms=%u nas=%u(shared=%u,s0=%u,s1=%u,binds=%u,rm=0x%x) wms=%u voice=%u uim=%u wda=%u\n",
	    c_wds, c_dms, c_nas, c_nas_sh, c_nas_s0, c_nas_s1, bb_nas_bind_count, bb_nas_bind_raw_mask,
	    c_wms, c_voice, c_uim, c_wda);
	for (unsigned c = 0; c < BBB_CHANNEL_COUNT; c++) {
		const bb_channel *ch = &bb_ch[c];
		if (ch->opens != 0) {
			IOLog("annibale-bb: %s: opens %u, in %u/%u B, out %u/%u B, dropped %u, queued %u, reads %u\n", bbb_channels[c].name,
			    ch->opens, ch->frames_in, ch->bytes_in, ch->frames_out, ch->bytes_out, ch->dropped, ch->count, ch->reads_waiting);
		}
	}
	IOLockUnlock(bb_lock);
}

/* ------------------------------------------------------------------ asynchronous completions */

/* IOUserClient::sendAsyncResult64 is a protected static; the user client classes forward to it through this one. */
class AnnibaleBBAsync : public IOUserClient
{
	OSDeclareDefaultStructors(AnnibaleBBAsync);
public:
	static IOReturn
	send(OSAsyncReference64 reference, IOReturn result, io_user_reference_t *args, UInt32 count)
	{
		return sendAsyncResult64(reference, result, args, count);
	}
};
OSDefineMetaClassAndStructors(AnnibaleBBAsync, IOUserClient);

static void
bb_copy_reference(OSAsyncReference64 to, const IOExternalMethodArguments *args)
{
	uint32_t n = args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : kOSAsyncRef64Count;

	memset(to, 0, sizeof(OSAsyncReference64));
	memcpy(to, args->asyncReference, n * sizeof(io_user_reference_t));
}

static bool
bb_is_async(const IOExternalMethodArguments *args)
{
	return args->asyncWakePort != MACH_PORT_NULL && args->asyncReference != NULL;
}

static void
bb_reply(const IOExternalMethodArguments *args, IOReturn result, uint32_t count, uint64_t a = 0, uint64_t b = 0)
{
	io_user_reference_t values[2] = { a, b };
	OSAsyncReference64 reference;

	bb_copy_reference(reference, args);
	AnnibaleBBAsync::send(reference, result, values, count);
}

static void
bb_finish_read(bb_read *read, IOReturn result, const uint8_t *data, uint32_t len)
{
	io_user_reference_t args[1] = { 0 };

	if (data != NULL && read->memory != NULL) {
		uint32_t n = len < read->len ? len : read->len;
		args[0] = read->memory->writeBytes(0, data, n);
		if (len > read->len) {
			result = kIOReturnOverrun;
		}
	}
	if (read->memory != NULL) {
		read->memory->complete();
		read->memory->release();
		read->memory = NULL;
	}
	AnnibaleBBAsync::send(read->reference, result, args, 1);
}

static void
bb_complete(thread_call_param_t, thread_call_param_t)
{
	for (;;) {
		bb_read read;
		bb_frame frame = { 0, NULL };
		bool found = false;

		IOLockLock(bb_lock);
		for (uint32_t c = 0; c < BBB_CHANNEL_COUNT && !found; c++) {
			bb_channel *ch = &bb_ch[c];
			if (ch->reads_waiting == 0 || ch->count == 0) {
				continue;
			}
			read = ch->reads[0];
			memmove(&ch->reads[0], &ch->reads[1], (--ch->reads_waiting) * sizeof(ch->reads[0]));
			frame = bb_pop(c);
			found = true;
		}
		IOLockUnlock(bb_lock);
		if (!found) {
			return;
		}
		bb_finish_read(&read, kIOReturnSuccess, frame.data, frame.len);
		IOFreeData(frame.data, frame.len);
	}
}

/* Every read `owner` has waiting on `channel` ends with `result` (close, abort). */
static void
bb_abort_reads(uint32_t channel, void *owner, IOReturn result)
{
	bb_read ended[BB_READS];
	uint32_t n = 0;
	bb_channel *ch = &bb_ch[channel];

	IOLockLock(bb_lock);
	for (uint32_t i = 0; i < ch->reads_waiting;) {
		if (ch->reads[i].owner == owner) {
			ended[n++] = ch->reads[i];
			memmove(&ch->reads[i], &ch->reads[i + 1], (--ch->reads_waiting - i) * sizeof(ch->reads[0]));
		} else {
			i++;
		}
	}
	IOLockWakeup(bb_lock, ch, false);
	IOLockUnlock(bb_lock);
	for (uint32_t i = 0; i < n; i++) {
		bb_finish_read(&ended[i], result, NULL, 0);
	}
}

/* ------------------------------------------------------------------ user memory */

static uint8_t *
bb_copy_in(task_t task, mach_vm_address_t address, uint32_t len)
{
	IOMemoryDescriptor *memory;
	uint8_t *copy;
	bool ok;

	if (len == 0 || len > BB_FRAME_MAX) {
		return NULL;
	}
	memory = IOMemoryDescriptor::withAddressRange(address, len, kIODirectionOut, task);
	copy = static_cast<uint8_t *>(IOMallocData(len));
	ok = memory != NULL && copy != NULL && memory->prepare() == kIOReturnSuccess;
	if (ok) {
		ok = memory->readBytes(0, copy, len) == len;
		memory->complete();
	}
	OSSafeReleaseNULL(memory);
	if (!ok && copy != NULL) {
		IOFreeData(copy, len);
		copy = NULL;
	}
	return copy;
}

/* The bytes of a synchronous write: inline structure input, or a descriptor for a large one. */
static uint8_t *
bb_copy_struct(const IOExternalMethodArguments *args, uint32_t *len)
{
	uint8_t *copy = NULL;

	*len = 0;
	if (args->structureInputDescriptor != NULL) {
		IOMemoryDescriptor *memory = args->structureInputDescriptor;
		bool ok;

		*len = (uint32_t)memory->getLength();
		copy = *len != 0 && *len <= BB_FRAME_MAX ? static_cast<uint8_t *>(IOMallocData(*len)) : NULL;
		ok = copy != NULL && memory->prepare() == kIOReturnSuccess;
		if (ok) {
			ok = memory->readBytes(0, copy, *len) == *len;
			memory->complete();
		}
		if (!ok && copy != NULL) {
			IOFreeData(copy, *len);
			copy = NULL;
		}
	} else if (args->structureInput != NULL && args->structureInputSize != 0 && args->structureInputSize <= BB_FRAME_MAX) {
		*len = args->structureInputSize;
		copy = static_cast<uint8_t *>(IOMallocData(*len));
		if (copy != NULL) {
			memcpy(copy, args->structureInput, *len);
		}
	}
	return copy;
}

/* `data` into the caller's structure output; kIOReturnOverrun when it held less. */
static IOReturn
bb_copy_out(IOExternalMethodArguments *args, const uint8_t *data, uint32_t len)
{
	if (args->structureOutputDescriptor != NULL) {
		IOMemoryDescriptor *memory = args->structureOutputDescriptor;
		uint32_t room = (uint32_t)memory->getLength(), n = len < room ? len : room;

		if (memory->prepare() != kIOReturnSuccess) {
			return kIOReturnVMError;
		}
		memory->writeBytes(0, data, n);
		memory->complete();
		args->structureOutputDescriptorSize = n;
		return len > room ? kIOReturnOverrun : kIOReturnSuccess;
	}
	if (args->structureOutput != NULL) {
		uint32_t n = len < args->structureOutputSize ? len : args->structureOutputSize;

		memcpy(args->structureOutput, data, n);
		args->structureOutputSize = n;
		return len > n ? kIOReturnOverrun : kIOReturnSuccess;
	}
	return kIOReturnBadArgument;
}

extern "C" void
annibale_bb_req_nas33(uint8_t usage_pref, uint8_t srv_domain, uint16_t mode_pref, uint8_t nr5g_disable)
{
	if (bb_lock == NULL || !bb_published) {
		return;
	}
	IOLockLock(bb_lock);
	uint8_t act_sub = (bb_dsds_guard.applied_mask == 0x02u) ? 1u : 0u;
	bb_nas33_int_req.fallback_stage = 0u;
	bb_nas33_int_req.sub = act_sub;
	bb_nas33_int_req.usage_pref = usage_pref;
	bb_nas33_int_req.srv_domain = srv_domain;
	bb_nas33_int_req.mode_pref = mode_pref;
	bb_nas33_int_req.nr5g_disable = nr5g_disable;
	bb_nas33_int_req.pending = 1u;
	IOLockUnlock(bb_lock);
}

#include "AnnibaleBasebandClients.inc"
