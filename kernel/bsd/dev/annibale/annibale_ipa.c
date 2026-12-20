/*
 * SM8750 (annibale) IPA v5.5 cellular data path and iOS pdp_ip0 network interface.
 *
 * Registers the pdp_ip0 cellular interface (IFT_CELLULAR), handles QMAP (Qualcomm
 * Multiplexing and Aggregation Protocol) framing/deframing for mux_id 1..16, Synthesizes
 * local L2 resolution so the BSD IPv4/IPv6 stack routes over pdp_ip0 without custom
 * DLIL protocol plumbers, and optionally loads /fw/ipa_fws.mdt (PAS ID 15) into
 * ipa_fw_region (0x9b080000).
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <net/bpf.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_ether.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
#include <net/kpi_protocol.h>
#include <netinet/in.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/annibale_input.h>
#include <sys/annibale_qrtr.h>
#include <sys/annibale_rpmh.h>
#include <sys/sockio.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <vm/memory_types.h>
#include <vm/vm_kern.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern void ml_io_unmap(vm_offset_t addr, vm_size_t sz);
extern uint64_t kvtophys(vm_offset_t va);
extern const uint8_t *annibale_image_file(const char *dir, const char *name, uint64_t *size, int *disk_out);
extern void annibale_bb_on_ipv6_dad(uint8_t mux_id, const uint8_t target_ipv6[16]);
extern int annibale_bb_in_call(void);
int annibale_ipa_rtp_active(void);

#ifndef IFT_CELLULAR
#define IFT_CELLULAR            0xff
#endif

/* SM8750 IPA v5.5 hardware & reserved memory regions from annibale.dtb */
#define IPA_WRAPPER_PHYS        0x03e00000ULL
#define IPA_WRAPPER_SIZE        0x00100000ULL
#define IPA_GSI_PHYS            0x03e04000ULL
#define IPA_FW_MEM_PHYS         0x9b080000ULL
#define IPA_FW_MEM_SIZE         0x00010000ULL
#define IPA_GSI_MEM_PHYS        0x9b090000ULL
#define IPA_GSI_MEM_SIZE        0x0000a000ULL
#define IPA_PAS_ID              15u

#define IPA_DEFAULT_MTU         1500u
#define IPA_FRAME_MAX           2048u
#define QMAP_HDR_LEN            4u
#define QMAP_DEFAULT_MUX_ID     1u
#define IPA_PDP_MAX             4u

struct qmap_hdr {
	uint8_t pad_cd;         /* bit 7: control/data (0 = data), bits 5..0: pad bytes */
	uint8_t mux_id;         /* PDN mux identifier (default 1) */
	uint16_t pkt_len_be;    /* payload length including padding, big-endian */
} __attribute__((packed));

static LCK_GRP_DECLARE(ipa_lck_grp, "annibale-ipa");
static LCK_MTX_DECLARE(ipa_lock, &ipa_lck_grp);

static ifnet_t ipa_ifps[IPA_PDP_MAX];
static bool ipa_inited;
static bool ipa_link_up;
static uint8_t ipa_mux_id = QMAP_DEFAULT_MUX_ID;
static uint8_t ipa_qmap_ver = 1u;

static struct {
	uint64_t tx_pkts, tx_bytes, rx_pkts, rx_bytes, tx_drops, rx_drops;
	uint64_t pdp_tx_pkts[IPA_PDP_MAX], pdp_rx_pkts[IPA_PDP_MAX], dad_ns_intercepted;
	uint32_t ipv4_addr, ipv4_gw, ipv4_mask, ipv4_dns1, ipv4_dns2, mtu;
} ipa_state = { .mtu = IPA_DEFAULT_MTU };

static int (*ipa_modem_tx_fn)(const uint8_t *qmap_frame, size_t len);
static uint32_t ipa_fast_ticks;
static bool ipa_mux_flow_disabled[IPA_PDP_MAX];
static uint64_t ipa_mux_flow_disabled_at[IPA_PDP_MAX];
static uint64_t ipa_flow_dis_cnt, ipa_flow_en_cnt, ipa_flow_wd_cnt, ipa_tx_rsv_drops;
static struct {
	bool active;
	mbuf_t head[IPA_PDP_MAX];
	mbuf_t tail[IPA_PDP_MAX];
	uint32_t pkts[IPA_PDP_MAX];
	uint32_t bytes[IPA_PDP_MAX];
} ipa_rx_batch;

SYSCTL_DECL(_kern_annibale);
static char sysctl_cellular_ipv4[32] = "0.0.0.0";
static char sysctl_cellular_gw[32] = "0.0.0.0";
static char sysctl_cellular_dns[64] = "0.0.0.0";
SYSCTL_STRING(_kern_annibale, OID_AUTO, cellular_ipv4, CTLFLAG_RD | CTLFLAG_LOCKED,
    sysctl_cellular_ipv4, sizeof(sysctl_cellular_ipv4), "Cellular pdp_ip0 IPv4 address");
SYSCTL_STRING(_kern_annibale, OID_AUTO, cellular_gw, CTLFLAG_RD | CTLFLAG_LOCKED,
    sysctl_cellular_gw, sizeof(sysctl_cellular_gw), "Cellular pdp_ip0 IPv4 gateway");
SYSCTL_STRING(_kern_annibale, OID_AUTO, cellular_dns, CTLFLAG_RD | CTLFLAG_LOCKED,
    sysctl_cellular_dns, sizeof(sysctl_cellular_dns), "Cellular pdp_ip0 IPv4 DNS servers");

static void
ipa_format_ip(uint32_t ip, char *buf, size_t cap)
{
	snprintf(buf, cap, "%u.%u.%u.%u",
	    (ip >> 24) & 0xff, (ip >> 16) & 0xff, (ip >> 8) & 0xff, ip & 0xff);
}

static void
ipa_link_event(ifnet_t ifp, uint32_t code)
{
	_Alignas(struct kern_event_msg) char msg[sizeof(struct kern_event_msg) + sizeof(struct net_event_data)] = { 0 };
	struct kern_event_msg *hdr = (struct kern_event_msg *)msg;
	struct net_event_data *ev = (struct net_event_data *)(hdr + 1);

	if (ifp == NULL) {
		return;
	}
	hdr->total_size = sizeof(msg);
	hdr->vendor_code = KEV_VENDOR_APPLE;
	hdr->kev_class = KEV_NETWORK_CLASS;
	hdr->kev_subclass = KEV_DL_SUBCLASS;
	hdr->event_code = code;
	ev->if_family = ifnet_family(ifp);
	ev->if_unit = ifnet_unit(ifp);
	strlcpy(ev->if_name, ifnet_name(ifp), IFNAMSIZ);
	ifnet_event(ifp, hdr);
}

/* Parse an IPv6 DAD Neighbor Solicitation (src=::, nh=58, type=135, dst=ff02::1:ff..) for Proxy-DAD. */
static bool
ipa_parse_ipv6_dad_ns(const uint8_t *pkt, size_t len, uint8_t out_target16[16])
{
	static const uint8_t sol_mcast_prefix[13] = {
		0xFFu, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
		0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0xFFu,
	};
	if (pkt == NULL || out_target16 == NULL || len < 64u) return false;
	if ((pkt[0] >> 4) != 6u || pkt[6] != 58u) return false;
	uint16_t pay_len = (uint16_t)(((uint16_t)pkt[4] << 8) | pkt[5]);
	if (pay_len < 24u || 40u + (size_t)pay_len > len) return false;
	uint8_t src_or = 0u;
	for (uint32_t i = 0u; i < 16u; i++) src_or |= pkt[8u + i];
	if (src_or != 0u || pkt[40] != 135u || pkt[41] != 0u) return false;
	const uint8_t *target = pkt + 48u;
	if (memcmp(pkt + 24u, sol_mcast_prefix, sizeof(sol_mcast_prefix)) != 0 ||
	    pkt[37] != target[13] || pkt[38] != target[14] || pkt[39] != target[15]) {
		return false;
	}
	if (target[0] == 0xFFu || (target[0] == 0xFEu && (target[1] & 0xC0u) == 0x80u)) return false;
	uint8_t hi15 = 0u;
	for (uint32_t i = 0u; i < 15u; i++) hi15 |= target[i];
	if (hi15 == 0u && target[15] <= 1u) return false;
	memcpy(out_target16, target, 16u);
	return true;
}

static void
ipa_log_pdp1_meta(const char *dir, const uint8_t *pkt, size_t len)
{
	static uint32_t tx_logged, rx_logged;
	if (pkt == NULL || len < 20u) return;
	uint8_t ver = (uint8_t)(pkt[0] >> 4);
	uint8_t nh = 0u;
	size_t l4 = 0u;
	if (ver == 6u && len >= 40u) { nh = pkt[6]; l4 = 40u; }
	else if (ver == 4u) { size_t ihl = (size_t)(pkt[0] & 0x0fu) * 4u; if (ihl >= 20u && ihl <= len) { nh = pkt[9]; l4 = ihl; } }
	else return;
	uint32_t *cnt = (dir[0] == 'T') ? &tx_logged : &rx_logged;
	if (*cnt >= 16u) return;
	(*cnt)++;
	if ((nh == 6u || nh == 17u) && l4 != 0u && l4 + 4u <= len) {
		uint16_t sp = (uint16_t)(((uint16_t)pkt[l4] << 8) | pkt[l4 + 1u]);
		uint16_t dp = (uint16_t)(((uint16_t)pkt[l4 + 2u] << 8) | pkt[l4 + 3u]);
		printf("annibale-ipa: pdp_ip1 %s v%u p=%u %u->%u len=%zu\n", dir, ver, nh, sp, dp, len);
	} else {
		printf("annibale-ipa: pdp_ip1 %s v%u p=%u len=%zu\n", dir, ver, nh, len);
	}
}

static uint32_t pdp1_rtp_tx_pkts;
static volatile uint64_t pdp1_rtp_last_seen_abs;
static struct {
	uint32_t rx_pkts;
	uint32_t pt_last;
	uint32_t gap_lt25;
	uint32_t gap_25_40;
	uint32_t gap_40_80;
	uint32_t gap_ge80;
	uint32_t max_gap_ms;
	uint32_t seq_loss;
	uint32_t seq_ooo;
	uint16_t last_seq;
	bool     have_seq;
	uint64_t last_rx_abs;
} pdp1_rtp_rx;

static bool
ipa_pkt_is_rtp_v2(const uint8_t *pkt, size_t len, uint8_t *pt_out, uint16_t *seq_out)
{
	if (pkt == NULL || len < 40u) {
		return false;
	}
	uint8_t ver = (uint8_t)(pkt[0] >> 4);
	uint8_t nh = 0u;
	size_t l4 = 0u;
	if (ver == 6u) {
		nh = pkt[6];
		l4 = 40u;
	} else if (ver == 4u) {
		size_t ihl = (size_t)(pkt[0] & 0x0fu) * 4u;
		if (ihl < 20u || ihl > len) {
			return false;
		}
		nh = pkt[9];
		l4 = ihl;
	} else {
		return false;
	}
	if (nh != 17u || l4 + 20u > len) {
		return false;
	}
	const uint8_t *rtp = pkt + l4 + 8u;
	if ((rtp[0] & 0xC0u) != 0x80u) {
		return false;
	}
	uint8_t pt = (uint8_t)(rtp[1] & 0x7fu);
	/* Ignore RTCP / STUN muxed packets if PT falls in RTCP range (64..95). */
	if (pt >= 64u && pt <= 95u) {
		return false;
	}
	if (pt_out != NULL) *pt_out = pt;
	if (seq_out != NULL) *seq_out = (uint16_t)(((uint16_t)rtp[2] << 8) | rtp[3]);
	return true;
}

static void
ipa_pdp1_rtp_flush_and_reset(void)
{
	uint32_t rx = pdp1_rtp_rx.rx_pkts;
	if (rx == 0u) {
		return;
	}
	uint32_t tx = __atomic_exchange_n(&pdp1_rtp_tx_pkts, 0u, __ATOMIC_RELAXED);
	printf("annibale-ipa: pdp1_rtp rx=%u tx=%u pt=%u gaps(<25=%u 25-40=%u 40-80=%u >=80=%u max=%ums) seq_loss=%u ooo=%u\n",
	    rx, tx, pdp1_rtp_rx.pt_last,
	    pdp1_rtp_rx.gap_lt25, pdp1_rtp_rx.gap_25_40,
	    pdp1_rtp_rx.gap_40_80, pdp1_rtp_rx.gap_ge80,
	    pdp1_rtp_rx.max_gap_ms, pdp1_rtp_rx.seq_loss, pdp1_rtp_rx.seq_ooo);
	bzero(&pdp1_rtp_rx, sizeof(pdp1_rtp_rx));
}

static void
ipa_pdp1_rtp_observe_rx(const uint8_t *pkt, size_t len)
{
	uint8_t pt = 0u;
	uint16_t seq = 0u;
	if (!ipa_pkt_is_rtp_v2(pkt, len, &pt, &seq)) {
		return;
	}
	uint64_t now_abs = mach_absolute_time();
	if (pdp1_rtp_rx.last_rx_abs != 0ULL && now_abs >= pdp1_rtp_rx.last_rx_abs) {
		uint64_t dt_ns = 0ULL;
		absolutetime_to_nanoseconds(now_abs - pdp1_rtp_rx.last_rx_abs, &dt_ns);
		uint32_t dt_ms = (uint32_t)(dt_ns / NSEC_PER_MSEC);
		if (dt_ms < 25u) pdp1_rtp_rx.gap_lt25++;
		else if (dt_ms < 40u) pdp1_rtp_rx.gap_25_40++;
		else if (dt_ms < 80u) pdp1_rtp_rx.gap_40_80++;
		else pdp1_rtp_rx.gap_ge80++;
		if (dt_ms > pdp1_rtp_rx.max_gap_ms) pdp1_rtp_rx.max_gap_ms = dt_ms;
	}
	pdp1_rtp_rx.last_rx_abs = now_abs;
	__atomic_store_n(&pdp1_rtp_last_seen_abs, now_abs, __ATOMIC_RELEASE);
	pdp1_rtp_rx.pt_last = pt;
	if (pdp1_rtp_rx.have_seq) {
		uint16_t diff = (uint16_t)(seq - pdp1_rtp_rx.last_seq);
		if (diff == 0u || diff >= 65436u) {
			pdp1_rtp_rx.seq_ooo++;
		} else if (diff > 1u && diff < 100u) {
			pdp1_rtp_rx.seq_loss += (uint32_t)(diff - 1u);
			pdp1_rtp_rx.last_seq = seq;
		} else {
			pdp1_rtp_rx.last_seq = seq;
		}
	} else {
		pdp1_rtp_rx.last_seq = seq;
		pdp1_rtp_rx.have_seq = true;
	}
	pdp1_rtp_rx.rx_pkts++;
	if (pdp1_rtp_rx.rx_pkts >= 250u) {
		ipa_pdp1_rtp_flush_and_reset();
	}
}

static void
annibale_ipa_rx_ip_mux(uint8_t mux_id, const uint8_t *ip_pkt, size_t ip_len)
{
	if (mux_id < 1u || mux_id > IPA_PDP_MAX || ip_pkt == NULL || ip_len < 20u || ip_len > IPA_FRAME_MAX) {
		ipa_state.rx_drops++;
		return;
	}
	uint32_t unit = (uint32_t)(mux_id - 1u);
	ifnet_t ifp = ipa_ifps[unit];
	uint8_t ver = (uint8_t)(ip_pkt[0] >> 4);
	if (ifp == NULL || (ver != 4u && ver != 6u)) {
		ipa_state.rx_drops++;
		return;
	}
	if (unit == 1u) {
		ipa_log_pdp1_meta("RX", ip_pkt, ip_len);
		ipa_pdp1_rtp_observe_rx(ip_pkt, ip_len);
	}
	struct ifnet_stat_increment_param stats = { .packets_in = 1, .bytes_in = (uint32_t)ip_len };
	unsigned int chunks = 1;
	mbuf_t packet = NULL;
	if (mbuf_allocpacket(MBUF_DONTWAIT, ip_len, &chunks, &packet) != 0 || packet == NULL) {
		ipa_state.rx_drops++;
		return;
	}
	if (mbuf_copyback(packet, 0, ip_len, ip_pkt, MBUF_DONTWAIT) != 0) {
		mbuf_freem(packet);
		ipa_state.rx_drops++;
		return;
	}
	mbuf_pkthdr_setrcvif(packet, ifp);
	bpf_tap_in(ifp, DLT_RAW, packet, NULL, 0);
	ipa_state.rx_pkts++;
	ipa_state.rx_bytes += ip_len;
	ipa_state.pdp_rx_pkts[unit]++;
	if (ipa_rx_batch.active) {
		mbuf_setnextpkt(packet, NULL);
		if (ipa_rx_batch.tail[unit] != NULL) {
			mbuf_setnextpkt(ipa_rx_batch.tail[unit], packet);
		} else {
			ipa_rx_batch.head[unit] = packet;
		}
		ipa_rx_batch.tail[unit] = packet;
		ipa_rx_batch.pkts[unit]++;
		ipa_rx_batch.bytes[unit] += (uint32_t)ip_len;
		return;
	}
	ifnet_input(ifp, packet, &stats);
}

static void
ipa_rx_batch_flush(void)
{
	/* Prioritize pdp_ip1 (IMS/VoNR RTP) ahead of pdp_ip0 bulk traffic. */
	const uint32_t order[IPA_PDP_MAX] = { 1u, 0u, 2u, 3u };
	for (uint32_t k = 0; k < IPA_PDP_MAX; k++) {
		uint32_t u = order[k];
		mbuf_t head = ipa_rx_batch.head[u];
		if (head == NULL) {
			continue;
		}
		mbuf_t tail = ipa_rx_batch.tail[u];
		uint32_t pkts = ipa_rx_batch.pkts[u];
		uint32_t bytes = ipa_rx_batch.bytes[u];
		ipa_rx_batch.head[u] = NULL;
		ipa_rx_batch.tail[u] = NULL;
		ipa_rx_batch.pkts[u] = 0u;
		ipa_rx_batch.bytes[u] = 0u;
		ifnet_t ifp = ipa_ifps[u];
		if (ifp != NULL) {
			struct ifnet_stat_increment_param stats = {
				.packets_in = pkts,
				.bytes_in = bytes,
			};
			ifnet_input_extended(ifp, head, tail, &stats);
		} else {
			mbuf_freem_list(head);
		}
	}
}

void
annibale_ipa_rx_ip(const uint8_t *ip_pkt, size_t ip_len)
{
	annibale_ipa_rx_ip_mux(QMAP_DEFAULT_MUX_ID, ip_pkt, ip_len);
}

void
annibale_ipa_rx_qmap(const uint8_t *data, size_t len)
{
	size_t off = 0;
	uint32_t decoded = 0;
	while (off + QMAP_HDR_LEN <= len) {
		uint8_t flags = data[off + 0u];
		uint8_t mux = data[off + 1u] != 0u ? data[off + 1u] : QMAP_DEFAULT_MUX_ID;
		uint16_t pkt_len = (uint16_t)(((uint16_t)data[off + 2u] << 8) | data[off + 3u]);
		uint8_t pad = flags & 0x3fu;
		off += QMAP_HDR_LEN;
		if ((flags & 0x40u) != 0u) {
			uint32_t eg = 0u;
			bool more = true;
			while (more && off + 4u <= len && eg < 8u) {
				more = (data[off] & 0x01u) != 0u;
				off += 4u;
				eg++;
			}
			if (more) break;
		}
		if (pkt_len == 0u || off + pkt_len > len) break;
		const uint8_t *payload = data + off;
		off += pkt_len;
		if ((flags & 0x80u) != 0u) {
			if (pkt_len >= 8u && pkt_len <= 128u && (payload[1] & 0x03u) == 0u) {
				uint32_t unit = (mux >= 1u && mux <= IPA_PDP_MAX) ? (uint32_t)(mux - 1u) : 0u;
				if (payload[0] == 1u) {
					__atomic_store_n(&ipa_mux_flow_disabled[unit], true, __ATOMIC_RELEASE);
					ipa_mux_flow_disabled_at[unit] = mach_absolute_time();
					ipa_flow_dis_cnt++;
				} else if (payload[0] == 2u) {
					__atomic_store_n(&ipa_mux_flow_disabled[unit], false, __ATOMIC_RELEASE);
					ipa_flow_en_cnt++;
				}
				bool is_v5 = (__atomic_load_n(&ipa_qmap_ver, __ATOMIC_ACQUIRE) == 5u);
				size_t hlen = is_v5 ? 8u : 4u;
				uint8_t ack[136];
				ack[0] = (uint8_t)(0x80u | (is_v5 ? 0x40u : 0u));
				ack[1] = mux;
				ack[2] = (uint8_t)(pkt_len >> 8);
				ack[3] = (uint8_t)(pkt_len & 0xffu);
				if (is_v5) { ack[4] = 0x04u; ack[5] = 0u; ack[6] = 0u; ack[7] = 0u; }
				memcpy(ack + hlen, payload, pkt_len);
				ack[hlen + 1u] = (uint8_t)((payload[1] & 0xfcu) | ((payload[0] == 1u || payload[0] == 2u) ? 1u : 2u));
				lck_mtx_lock(&ipa_lock);
				int (*tx_fn)(const uint8_t *, size_t) = ipa_modem_tx_fn;
				lck_mtx_unlock(&ipa_lock);
				if (tx_fn != NULL) (void)tx_fn(ack, hlen + (size_t)pkt_len);
			}
			continue;
		}
		if (pkt_len > pad) {
			annibale_ipa_rx_ip_mux(mux, payload, (size_t)pkt_len - (size_t)pad);
			decoded++;
		}
	}
	if (decoded == 0u && len >= 20u && ((data[0] >> 4) == 4u || (data[0] >> 4) == 6u)) {
		annibale_ipa_rx_ip_mux(QMAP_DEFAULT_MUX_ID, data, len);
	}
}

static errno_t
ipa_pdp_demux(__unused ifnet_t ifp, mbuf_t data, __unused char *hdr, protocol_family_t *protocol)
{
	while (data != NULL && mbuf_len(data) < 1u) data = mbuf_next(data);
	if (data == NULL || protocol == NULL) return ENOENT;
	uint8_t ver = (uint8_t)(*(const uint8_t *)mbuf_data(data) >> 4);
	if (ver == 4u) { *protocol = PF_INET; return 0; }
	if (ver == 6u) { *protocol = PF_INET6; return 0; }
	return ENOENT;
}

static errno_t
ipa_pdp_framer(__unused ifnet_t ifp, __unused mbuf_t *pkt, __unused const struct sockaddr *dst,
    __unused IFNET_LLADDR_T ll, __unused IFNET_FRAME_TYPE_T ft, u_int32_t *pre, u_int32_t *post)
{
	if (pre != NULL) *pre = 0u;
	if (post != NULL) *post = 0u;
	return 0;
}

static errno_t
ipa_pdp_add_proto(__unused ifnet_t ifp, protocol_family_t proto,
    __unused const struct ifnet_demux_desc *d, __unused u_int32_t c)
{
	return (proto == PF_INET || proto == PF_INET6) ? 0 : ENOPROTOOPT;
}

static errno_t ipa_pdp_del_proto(__unused ifnet_t ifp, __unused protocol_family_t proto) { return 0; }

static errno_t
ipa_pdp_proto_input(ifnet_t ifp, protocol_family_t proto, mbuf_t m, __unused char *hdr)
{
	if (proto_input(proto, m) != 0) {
		mbuf_freem(m);
		ifnet_stat_increment_in(ifp, 0, 0, 1);
	}
	return 0;
}

static errno_t
ipa_pdp_proto_pre_output(ifnet_t ifp, protocol_family_t proto, __unused mbuf_t *pkt,
    __unused const struct sockaddr *dst, __unused void *rt, char *ft, __unused char *ll)
{
	if (ifp == NULL) return ENXIO;
	if (ft != NULL) *(protocol_family_t *)(void *)ft = proto;
	return 0;
}

static errno_t
ipa_pdp_attach_proto(ifnet_t ifp, protocol_family_t proto)
{
	struct ifnet_attach_proto_param p;
	bzero(&p, sizeof(p));
	p.input = ipa_pdp_proto_input;
	p.pre_output = ipa_pdp_proto_pre_output;
	errno_t rc = ifnet_attach_protocol(ifp, proto, &p);
	return (rc == EEXIST) ? 0 : rc;
}

static errno_t
ipa_output(ifnet_t ifp, mbuf_t packet)
{
	size_t len = mbuf_pkthdr_len(packet);
	uint32_t unit = ifnet_unit(ifp);
	if (unit >= IPA_PDP_MAX || len < 20u || len > IPA_FRAME_MAX) {
		ipa_state.tx_drops++;
		ifnet_stat_increment_out(ifp, 0, 0, 1);
		mbuf_freem(packet);
		return 0;
	}
	if (__atomic_load_n(&ipa_mux_flow_disabled[unit], __ATOMIC_ACQUIRE)) {
		uint64_t wd_ticks = 0;
		nanoseconds_to_absolutetime(15ULL * NSEC_PER_SEC, &wd_ticks);
		if (mach_absolute_time() - ipa_mux_flow_disabled_at[unit] >= wd_ticks) {
			__atomic_store_n(&ipa_mux_flow_disabled[unit], false, __ATOMIC_RELEASE);
			ipa_flow_wd_cnt++;
		} else {
			ipa_state.tx_drops++;
			ifnet_stat_increment_out(ifp, 0, 0, 1);
			mbuf_freem(packet);
			return 0;
		}
	}
	uint8_t mux_id = (uint8_t)(unit + 1u);
	bpf_tap_out(ifp, DLT_RAW, packet, NULL, 0);
	bool is_v5 = (__atomic_load_n(&ipa_qmap_ver, __ATOMIC_ACQUIRE) == 5u);
	size_t hdr_len = is_v5 ? 8u : QMAP_HDR_LEN;
	size_t pad = is_v5 ? 0u : ((4u - (len & 3u)) & 3u);
	size_t qmap_total = hdr_len + len + pad;
	uint8_t *buf = kalloc_data(qmap_total, Z_WAITOK);
	if (buf == NULL || mbuf_copydata(packet, 0, len, buf + hdr_len) != 0) {
		if (buf != NULL) kfree_data(buf, qmap_total);
		ipa_state.tx_drops++;
		ifnet_stat_increment_out(ifp, 0, 0, 1);
		mbuf_freem(packet);
		return 0;
	}
	mbuf_freem(packet);
	uint8_t *ip_ptr = buf + hdr_len;
	uint8_t dad_target[16];
	if ((ip_ptr[0] >> 4) == 6u && len >= 64u && ipa_parse_ipv6_dad_ns(ip_ptr, len, dad_target)) {
		kfree_data(buf, qmap_total);
		ipa_state.dad_ns_intercepted++;
		annibale_bb_on_ipv6_dad(mux_id, dad_target);
		ifnet_stat_increment_out(ifp, 1, (uint32_t)len, 0);
		return 0;
	}
	if (unit == 1u) {
		ipa_log_pdp1_meta("TX", ip_ptr, len);
		if (ipa_pkt_is_rtp_v2(ip_ptr, len, NULL, NULL)) {
			__atomic_add_fetch(&pdp1_rtp_tx_pkts, 1u, __ATOMIC_RELAXED);
			__atomic_store_n(&pdp1_rtp_last_seen_abs, mach_absolute_time(), __ATOMIC_RELEASE);
		}
	}
	if (pad > 0u) bzero(ip_ptr + len, pad);
	uint16_t plen = (uint16_t)(len + pad);
	buf[0] = (uint8_t)((pad & 0x3fu) | (is_v5 ? 0x40u : 0u));
	buf[1] = mux_id;
	buf[2] = (uint8_t)(plen >> 8);
	buf[3] = (uint8_t)(plen & 0xffu);
	if (is_v5) { buf[4] = 0x04u; buf[5] = 0u; buf[6] = 0u; buf[7] = 0u; }
	lck_mtx_lock(&ipa_lock);
	int (*tx_fn)(const uint8_t *, size_t) = ipa_modem_tx_fn;
	lck_mtx_unlock(&ipa_lock);
	bool ok = ((ifnet_flags(ifp) & IFF_UP) != 0 || (unit == 0u && ipa_link_up)) &&
	    tx_fn != NULL && tx_fn(buf, qmap_total) == 0;
	kfree_data(buf, qmap_total);
	if (ok) {
		ipa_state.tx_pkts++;
		ipa_state.tx_bytes += len;
		ipa_state.pdp_tx_pkts[unit]++;
		ifnet_stat_increment_out(ifp, 1, (uint32_t)len, 0);
	} else {
		ipa_state.tx_drops++;
		ifnet_stat_increment_out(ifp, 0, 0, 1);
	}
	return 0;
}

static errno_t
ipa_ioctl(ifnet_t ifp, u_long command, void *data)
{
	struct ifreq *ifr = data;
	errno_t error = 0;

	switch (command) {
	case SIOCSIFADDR:
		if (ifnet_unit(ifp) == 0u) ipa_link_up = true;
		ifnet_set_flags(ifp, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);
		break;
	case SIOCSIFFLAGS:
		ifnet_set_flags(ifp, (ifnet_flags(ifp) & IFF_UP) ? IFF_RUNNING : 0, IFF_RUNNING);
		break;
	case SIOCGIFDEVMTU:
		ifr->ifr_devmtu.ifdm_current = ifnet_mtu(ifp);
		ifr->ifr_devmtu.ifdm_max = IPA_DEFAULT_MTU;
		ifr->ifr_devmtu.ifdm_min = IF_MINMTU;
		break;
	case SIOCSIFMTU:
		error = (ifr->ifr_mtu > (int)IPA_DEFAULT_MTU || ifr->ifr_mtu < IF_MINMTU) ?
		    EINVAL : ifnet_set_mtu(ifp, ifr->ifr_mtu);
		break;
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		break;
	default:
		error = EOPNOTSUPP;
		break;
	}
	return error;
}

void
annibale_ipa_set_tx_handler(int (*tx_fn)(const uint8_t *qmap_frame, size_t len), uint8_t mux_id)
{
	lck_mtx_lock(&ipa_lock);
	ipa_modem_tx_fn = tx_fn;
	if (mux_id != 0) {
		ipa_mux_id = mux_id;
	}
	lck_mtx_unlock(&ipa_lock);
}

void
annibale_ipa_set_mux_id(uint8_t mux_id)
{
	printf("annibale-ipa: observe mux_id=%u (fixed map pdp_ip0..3 <-> mux 1..4)\n", mux_id);
}

void
annibale_ipa_configure_v4(uint32_t ipv4_addr, uint32_t ipv4_gw, uint32_t ipv4_mask,
    uint32_t dns1, uint32_t dns2, uint32_t mtu)
{
	char dns1_str[24], dns2_str[24];
	bool was_up;

	lck_mtx_lock(&ipa_lock);
	was_up = ipa_link_up;
	ipa_state.ipv4_addr = ipv4_addr;
	ipa_state.ipv4_gw = ipv4_gw;
	ipa_state.ipv4_mask = ipv4_mask ? ipv4_mask : 0xfffffffcU;
	ipa_state.ipv4_dns1 = dns1;
	ipa_state.ipv4_dns2 = dns2;
	if (mtu >= IF_MINMTU && mtu <= IPA_DEFAULT_MTU) {
		ipa_state.mtu = mtu;
	}
	ipa_link_up = (ipv4_addr != 0);
	ipa_format_ip(ipv4_addr, sysctl_cellular_ipv4, sizeof(sysctl_cellular_ipv4));
	ipa_format_ip(ipv4_gw, sysctl_cellular_gw, sizeof(sysctl_cellular_gw));
	ipa_format_ip(dns1, dns1_str, sizeof(dns1_str));
	ipa_format_ip(dns2, dns2_str, sizeof(dns2_str));
	if (dns2 != 0) {
		snprintf(sysctl_cellular_dns, sizeof(sysctl_cellular_dns), "%s,%s", dns1_str, dns2_str);
	} else {
		strlcpy(sysctl_cellular_dns, dns1_str, sizeof(sysctl_cellular_dns));
	}
	lck_mtx_unlock(&ipa_lock);

	ifnet_t ipa_ifp = ipa_ifps[0];
	if (ipa_ifp != NULL) {
		if (mtu >= IF_MINMTU && mtu <= IPA_DEFAULT_MTU) {
			ifnet_set_mtu(ipa_ifp, mtu);
		}
		if (ipa_link_up) {
			ifnet_set_flags(ipa_ifp, IFF_UP | IFF_RUNNING, IFF_UP | IFF_RUNNING);
			if (!was_up) {
				ipa_link_event(ipa_ifp, KEV_DL_LINK_ON);
			}
		} else if (was_up) {
			ifnet_set_flags(ipa_ifp, 0, IFF_RUNNING);
			ipa_link_event(ipa_ifp, KEV_DL_LINK_OFF);
		}
	}
	printf("annibale-ipa: pdp_ip0 runtime configured ip=%s gw=%s dns=%s mtu=%u link=%s\n",
	    sysctl_cellular_ipv4, sysctl_cellular_gw, sysctl_cellular_dns,
	    ipa_state.mtu, ipa_link_up ? "up" : "down");
}

void
annibale_ipa_init(void)
{
	if (!annibale_platform_is_annibale() || ipa_inited) return;
	ipa_inited = true;

	errno_t r4 = proto_register_plumber(PF_INET, IFNET_FAMILY_CELLULAR, ipa_pdp_attach_proto, NULL);
	errno_t r6 = proto_register_plumber(PF_INET6, IFNET_FAMILY_CELLULAR, ipa_pdp_attach_proto, NULL);
	printf("annibale-ipa: plumbers v4=%d v6=%d\n", r4, r6);

	uint32_t attached_mask = 0u;
	for (uint32_t i = 0u; i < IPA_PDP_MAX; i++) {
		char uid[24];
		snprintf(uid, sizeof(uid), "annibale-pdp_ip%u", i);
		struct ifnet_init_eparams init;
		bzero(&init, sizeof(init));
		init.ver = IFNET_INIT_CURRENT_VERSION;
		init.len = sizeof(init);
		init.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO;
		init.uniqueid = uid;
		init.uniqueid_len = (uint32_t)strlen(uid);
		init.name = "pdp_ip";
		init.unit = i;
		init.family = IFNET_FAMILY_CELLULAR;
		init.subfamily = IFNET_SUBFAMILY_ANY;
		init.type = IFT_CELLULAR;
		init.output = ipa_output;
		init.demux = ipa_pdp_demux;
		init.add_proto = ipa_pdp_add_proto;
		init.del_proto = ipa_pdp_del_proto;
		init.framer_extended = ipa_pdp_framer;
		init.ioctl = ipa_ioctl;

		ifnet_t ifp = NULL;
		errno_t err = ifnet_allocate_extended(&init, &ifp);
		if (err != 0 || ifp == NULL) {
			printf("annibale-ipa: pdp_ip%u alloc failed err=%d\n", i, err);
			continue;
		}
		ifnet_set_capabilities_enabled(ifp, 0, -1);
		ifnet_set_addrlen(ifp, 0);
		ifnet_set_hdrlen(ifp, 0);
		ifnet_set_baudrate(ifp, 1000ULL * 1000ULL * 1000ULL);
		ifnet_set_mtu(ifp, IPA_DEFAULT_MTU);
		ifnet_set_flags(ifp, IFF_POINTOPOINT | IFF_MULTICAST | IFF_NOARP, 0xffff);
		ifnet_set_offload(ifp, 0);
		err = ifnet_attach(ifp, NULL);
		if (err != 0) {
			printf("annibale-ipa: pdp_ip%u attach failed err=%d\n", i, err);
			ifnet_release(ifp);
			continue;
		}
		bpfattach(ifp, DLT_RAW, 0);
		ipa_ifps[i] = ifp;
		attached_mask |= (1u << i);
	}
	printf("annibale-ipa: pdp_ip0..3 attached mask=0x%x (IPA v5.5 @ 0x%llx, fw_mem=0x%llx, mtu=%u)\n",
	    attached_mask, IPA_WRAPPER_PHYS, IPA_FW_MEM_PHYS, IPA_DEFAULT_MTU);
}

/* ---- Shared SM8750 TrustZone PAS .mdt + .bNN firmware loader (for IPA & MPSS) ---------------------- */

#define SCM_64                  (1ULL << 30)
#define SCM_SIP                 (2ULL << 24)
#define SCM_CALL(svc, cmd)      ((uint64_t)(svc) << 8 | (cmd))
#define SCM_PAS_INIT_IMAGE      SCM_CALL(2, 1)
#define SCM_PAS_MEM_SETUP       SCM_CALL(2, 2)
#define SCM_PAS_AUTH_AND_RESET  SCM_CALL(2, 5)
#define SCM_PAS_SHUTDOWN        SCM_CALL(2, 6)
#define SCM_MP_ASSIGN           SCM_CALL(0xc, 0x16)
#define SCM_MP_ASSIGN_ARGINFO   0x1117ULL
#define QCOM_VMID_HLOS          3u
#define QCOM_PERM_RW            6u
#define QCOM_PERM_RWX           7u

struct ipa_elf32_phdr {
	uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};

static int64_t
annibale_tz_smc(uint64_t fn, uint64_t arginfo, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *res1_out)
{
	uint64_t x0 = fn | SCM_SIP | SCM_64;
	uint64_t x1 = arginfo, x2 = a0, x3 = a1, x4 = a2, x5 = a3, x6 = 0;
	unsigned ebusy_tries = 0;

	for (unsigned tries = 0; tries < 2000; tries++) {
		register uint64_t rx0 __asm__("x0") = x0;
		register uint64_t rx1 __asm__("x1") = x1;
		register uint64_t rx2 __asm__("x2") = x2;
		register uint64_t rx3 __asm__("x3") = x3;
		register uint64_t rx4 __asm__("x4") = x4;
		register uint64_t rx5 __asm__("x5") = x5;
		register uint64_t rx6 __asm__("x6") = x6;
		register uint64_t rx7 __asm__("x7") = 0;

		__asm__ volatile("smc #0"
		    : "+r"(rx0), "+r"(rx1), "+r"(rx2), "+r"(rx3), "+r"(rx4), "+r"(rx5), "+r"(rx6), "+r"(rx7)
		    :
		    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
		if (rx0 == 1) {
			x0 = 1ULL;
			x1 = arginfo;
			x2 = a0;
			x3 = a1;
			x4 = a2;
			x5 = a3;
			x6 = rx6;
			delay_for_interval(1, NSEC_PER_MSEC);
			continue;
		}
		if (rx0 == 2 || rx0 == 6 || (int64_t)rx0 == -6 || (int64_t)rx0 == -13) {
			x0 = fn | SCM_SIP | SCM_64;
			x1 = arginfo;
			x2 = a0;
			x3 = a1;
			x4 = a2;
			x5 = a3;
			x6 = 0;
			delay_for_interval(1, NSEC_PER_MSEC);
			continue;
		}
		if ((int64_t)rx0 == -12 && ebusy_tries < 120u) {
			ebusy_tries++;
			x0 = fn | SCM_SIP | SCM_64;
			x1 = arginfo;
			x2 = a0;
			x3 = a1;
			x4 = a2;
			x5 = a3;
			x6 = 0;
			delay_for_interval(30, NSEC_PER_MSEC);
			continue;
		}
		if (res1_out != NULL) {
			*res1_out = rx1;
		}
		return (int64_t)rx0;
	}
	if (res1_out != NULL) {
		*res1_out = 0;
	}
	return -1;
}

extern bool annibale_ufs_fat16_fw_read(const char *name, uint64_t *size_out, volatile void *dst_buf, uint64_t dst_cap);

int64_t
annibale_tz_pas_auth_reset(uint32_t pas_id)
{
	uint64_t res1 = 0;
	int64_t rc = annibale_tz_smc(SCM_PAS_AUTH_AND_RESET, 1u, pas_id, 0, 0, 0, &res1);

	return rc != 0 ? rc : (int64_t)res1;
}

int64_t
annibale_tz_pas_is_supported(uint32_t pas_id, uint64_t *res1_out)
{
	return annibale_tz_smc(SCM_CALL(2, 7), 1u, pas_id, 0, 0, 0, res1_out);
}

int64_t
annibale_tz_pas_auth_reset_detail(uint32_t pas_id, uint64_t *res1_out)
{
	return annibale_tz_smc(SCM_PAS_AUTH_AND_RESET, 1u, pas_id, 0, 0, 0, res1_out);
}

int64_t
annibale_tz_pas_shutdown(uint32_t pas_id, uint64_t *res1_out)
{
	return annibale_tz_smc(SCM_PAS_SHUTDOWN, 1u, pas_id, 0, 0, 0, res1_out);
}

static uint8_t *
annibale_read_fw_override(const char *name, uint64_t *size_out, bool *needs_free_out)
{
	static const char *const fw_dirs[] = { "/fw", "/annibale/fw", "/System/Volumes/iOS/fw" };
	const uint8_t *img_data;
	vfs_context_t ctx;

	*size_out = 0;
	*needs_free_out = false;
	img_data = annibale_image_file("fw", name, size_out, NULL);
	if (img_data != NULL && *size_out > 0) {
		return __DECONST(uint8_t *, img_data);
	}
	if (rootvnode != NULLVP) {
		ctx = vfs_context_kernel();
		for (unsigned d = 0; d < sizeof(fw_dirs) / sizeof(fw_dirs[0]); d++) {
			char path[96];
			vnode_t vp = NULLVP;
			struct vnode_attr va;
			uint8_t *buf;
			int resid = 0, err;

			snprintf(path, sizeof(path), "%s/%s", fw_dirs[d], name);
			if (vnode_lookup(path, 0, &vp, ctx) != 0) {
				continue;
			}
			VATTR_INIT(&va);
			VATTR_WANTED(&va, va_data_size);
			if (vnode_getattr(vp, &va, ctx) != 0 || va.va_data_size == 0 || va.va_data_size > 0x0f600000ULL) {
				vnode_put(vp);
				continue;
			}
			buf = kalloc_data(va.va_data_size, Z_WAITOK);
			if (buf == NULL) {
				vnode_put(vp);
				return NULL;
			}
			err = vn_rdwr(UIO_READ, vp, (caddr_t)buf, (int)va.va_data_size, 0, UIO_SYSSPACE, 0,
			    vfs_context_ucred(ctx), &resid, vfs_context_proc(ctx));
			vnode_put(vp);
			if (err == 0 && resid == 0) {
				*size_out = va.va_data_size;
				*needs_free_out = true;
				return buf;
			}
			kfree_data(buf, va.va_data_size);
		}
	}
	return NULL;
}

static uint8_t *
annibale_read_fw_file(const char *name, uint64_t *size_out, bool *needs_free_out)
{
	uint8_t *buf = annibale_read_fw_override(name, size_out, needs_free_out);
	uint64_t fat_sz = 0;

	if (buf != NULL) {
		return buf;
	}
	if (annibale_ufs_fat16_fw_read(name, &fat_sz, NULL, 0) && fat_sz > 0 && fat_sz <= 0x400000ULL) {
		buf = kalloc_data(fat_sz, Z_WAITOK);
		if (buf != NULL) {
			if (annibale_ufs_fat16_fw_read(name, &fat_sz, buf, fat_sz)) {
				*size_out = fat_sz;
				*needs_free_out = true;
				return buf;
			}
			kfree_data(buf, fat_sz);
		}
	}
	return NULL;
}

static void
ipa_wcomb_copy(volatile uint8_t *dst, const uint8_t *src, uint32_t len)
{
	uint32_t i = 0;

	while (i < len && (((uintptr_t)(dst + i)) & 7UL) != 0) {
		dst[i] = src[i];
		i++;
	}
	while (i + 8u <= len) {
		uint64_t w;
		memcpy(&w, src + i, sizeof(w));
		*(volatile uint64_t *)(dst + i) = w;
		i += 8u;
	}
	while (i < len) {
		dst[i] = src[i];
		i++;
	}
}

static void
ipa_wcomb_zero(volatile uint8_t *dst, uint32_t len)
{
	uint32_t i = 0;

	while (i < len && (((uintptr_t)(dst + i)) & 7UL) != 0) {
		dst[i++] = 0;
	}
	while (i + 8u <= len) {
		*(volatile uint64_t *)(dst + i) = 0ULL;
		i += 8u;
	}
	while (i < len) {
		dst[i++] = 0;
	}
}

#define IPA_CARVEOUT_MAP_CHUNK  0x00400000ULL

static vm_offset_t
ipa_carveout_map_range(uint64_t phys, uint64_t len, vm_size_t *map_sz_out, uint64_t *va_off_out)
{
	uint64_t pa_start, pa_end, span_sz;
	vm_size_t map_sz;

	if (len == 0 || len > UINT64_MAX - (uint64_t)PAGE_MASK ||
	    phys > UINT64_MAX - len - (uint64_t)PAGE_MASK) {
		return 0;
	}
	pa_start = phys & ~(uint64_t)PAGE_MASK;
	pa_end = (phys + len + (uint64_t)PAGE_MASK) & ~(uint64_t)PAGE_MASK;
	span_sz = pa_end - pa_start;
	map_sz = (vm_size_t)span_sz;
	if (pa_end <= pa_start || (uint64_t)map_sz != span_sz) {
		return 0;
	}
	*map_sz_out = map_sz;
	*va_off_out = phys - pa_start;
	return ml_io_map_unmappable((vm_offset_t)pa_start, map_sz, VM_WIMG_WCOMB);
}

static bool
ipa_carveout_copy(uint64_t phys, const uint8_t *src, uint32_t len)
{
	uint32_t done = 0;

	while (done < len) {
		uint32_t chunk = len - done;
		vm_size_t map_sz = 0;
		uint64_t va_off = 0;
		vm_offset_t va;

		if (chunk > IPA_CARVEOUT_MAP_CHUNK) {
			chunk = (uint32_t)IPA_CARVEOUT_MAP_CHUNK;
		}
		va = ipa_carveout_map_range(phys + done, chunk, &map_sz, &va_off);
		if (va == 0) {
			return false;
		}
		ipa_wcomb_copy((volatile uint8_t *)(va + va_off), src + done, chunk);
		__builtin_arm_dsb(0xf);
		ml_io_unmap(va, map_sz);
		done += chunk;
	}
	return true;
}

static bool
ipa_carveout_zero(uint64_t phys, uint64_t len)
{
	uint64_t done = 0;

	while (done < len) {
		uint64_t rem = len - done;
		uint32_t chunk = rem > IPA_CARVEOUT_MAP_CHUNK ?
		    (uint32_t)IPA_CARVEOUT_MAP_CHUNK : (uint32_t)rem;
		vm_size_t map_sz = 0;
		uint64_t va_off = 0;
		vm_offset_t va;

		va = ipa_carveout_map_range(phys + done, chunk, &map_sz, &va_off);
		if (va == 0) {
			return false;
		}
		ipa_wcomb_zero((volatile uint8_t *)(va + va_off), chunk);
		__builtin_arm_dsb(0xf);
		ml_io_unmap(va, map_sz);
		done += chunk;
	}
	return true;
}

static bool
ipa_carveout_read32(uint64_t phys, uint32_t *val_out)
{
	vm_size_t map_sz = 0;
	uint64_t va_off = 0;
	vm_offset_t va = ipa_carveout_map_range(phys, sizeof(uint32_t), &map_sz, &va_off);

	if (va == 0) {
		return false;
	}
	*val_out = *(volatile const uint32_t *)(va + va_off);
	ml_io_unmap(va, map_sz);
	return true;
}

static int64_t
pas_init_try(uint32_t pas, uint64_t hdr_pa, uint64_t *res1)
{
	return annibale_tz_smc(SCM_PAS_INIT_IMAGE, 2u | (2u << 6), pas, hdr_pa, 0, 0, res1);
}

bool
annibale_fw_exists(const char *name)
{
	uint64_t sz = 0;
	bool need_free = false;
	uint8_t *buf;

	if (annibale_ufs_fat16_fw_read(name, &sz, NULL, 0) && sz > 0) {
		return true;
	}
	buf = annibale_read_fw_override(name, &sz, &need_free);
	if (buf == NULL) {
		return false;
	}
	if (need_free) {
		kfree_data(buf, sz);
	}
	return true;
}

#define IPA_TZ_HDR_SLOTS        3u
#define IPA_TZ_HDR_SLOT_SZ      0x10000u

static vm_offset_t ipa_tz_hdr_va[IPA_TZ_HDR_SLOTS];
static uint64_t ipa_tz_hdr_pa[IPA_TZ_HDR_SLOTS];

static bool
ipa_ensure_tz_hdr_pages(void)
{
	vm_offset_t va[IPA_TZ_HDR_SLOTS] = { 0 };
	uint64_t pa[IPA_TZ_HDR_SLOTS] = { 0 };
	bool from_lowdma = false;
	uint64_t low = 0, mb = 0;

	lck_mtx_lock(&ipa_lock);
	if (ipa_tz_hdr_va[0] != 0 && ipa_tz_hdr_va[1] != 0 && ipa_tz_hdr_va[2] != 0) {
		lck_mtx_unlock(&ipa_lock);
		return true;
	}
	lck_mtx_unlock(&ipa_lock);

	/* SM8750 TZ PAS rejects metadata headers >= 4 GiB and pins f120=1 SHM bridges until AUTH_AND_RESET. */
	if (PE_parse_boot_argn("lowdma", &low, sizeof(low)) &&
	    PE_parse_boot_argn("lowdma_mb", &mb, sizeof(mb)) &&
	    low >= 0x80000000ULL && mb >= 32 && mb <= 1024) {
		uint64_t pool_sz = IPA_TZ_HDR_SLOTS * (uint64_t)IPA_TZ_HDR_SLOT_SZ;
		uint64_t low_end = low + (mb << 20);
		uint64_t base_pa = low_end - pool_sz;

		if (low_end <= 0x100000000ULL && base_pa >= low + 0x02000000ULL) {
			vm_offset_t mapped = ml_io_map_unmappable((vm_offset_t)base_pa,
			    (vm_size_t)pool_sz, VM_WIMG_DEFAULT);
			if (mapped != 0) {
				for (unsigned s = 0; s < IPA_TZ_HDR_SLOTS; s++) {
					va[s] = mapped + s * IPA_TZ_HDR_SLOT_SZ;
					pa[s] = base_pa + s * IPA_TZ_HDR_SLOT_SZ;
				}
				from_lowdma = true;
			}
		}
	}

	if (!from_lowdma) {
		ppnum_t max_pnum_4g = (ppnum_t)(0xffffffffULL >> PAGE_SHIFT);

		for (unsigned s = 0; s < IPA_TZ_HDR_SLOTS; s++) {
			vm_offset_t sva = 0;
			uint64_t p0 = 0;
			bool contig = true;

			if (kmem_alloc_contig(kernel_map, &sva, IPA_TZ_HDR_SLOT_SZ, PAGE_MASK, max_pnum_4g, 0,
			    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS &&
			    kmem_alloc_contig(kernel_map, &sva, IPA_TZ_HDR_SLOT_SZ, PAGE_MASK, 0, 0,
			    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
				for (unsigned k = 0; k < s; k++) {
					kmem_free(kernel_map, va[k], IPA_TZ_HDR_SLOT_SZ);
				}
				return false;
			}
			p0 = kvtophys(sva);
			if (p0 == 0 || (p0 & 0xfffULL) != 0) {
				contig = false;
			}
			for (uint32_t p = 0; contig && p < IPA_TZ_HDR_SLOT_SZ; p += 4096u) {
				if (kvtophys(sva + p) != p0 + p) {
					contig = false;
				}
			}
			if (!contig) {
				kmem_free(kernel_map, sva, IPA_TZ_HDR_SLOT_SZ);
				for (unsigned k = 0; k < s; k++) {
					kmem_free(kernel_map, va[k], IPA_TZ_HDR_SLOT_SZ);
				}
				return false;
			}
			va[s] = sva;
			pa[s] = p0;
		}
	}

	lck_mtx_lock(&ipa_lock);
	if (ipa_tz_hdr_va[0] == 0) {
		for (unsigned s = 0; s < IPA_TZ_HDR_SLOTS; s++) {
			ipa_tz_hdr_va[s] = va[s];
			ipa_tz_hdr_pa[s] = pa[s];
			va[s] = 0;
		}
		printf("annibale-ipa: tz hdr %s slots pa0=%#llx pa1=%#llx pa2=%#llx sz=%#x\n",
		    from_lowdma ? "lowdma" : "kmem",
		    ipa_tz_hdr_pa[0], ipa_tz_hdr_pa[1], ipa_tz_hdr_pa[2], IPA_TZ_HDR_SLOT_SZ);
	}
	lck_mtx_unlock(&ipa_lock);
	if (va[0] != 0) {
		if (from_lowdma) {
			ml_io_unmap(va[0], IPA_TZ_HDR_SLOTS * IPA_TZ_HDR_SLOT_SZ);
		} else {
			for (unsigned s = 0; s < IPA_TZ_HDR_SLOTS; s++) {
				if (va[s] != 0) {
					kmem_free(kernel_map, va[s], IPA_TZ_HDR_SLOT_SZ);
				}
			}
		}
	}
	return true;
}

struct tz_assign_mem {
	uint64_t addr;
	uint64_t size;
};

struct tz_assign_perm {
	uint32_t vmid;
	uint32_t perm;
	uint64_t ctx;
	uint32_t ctx_size;
	uint32_t pad;
};

int64_t
annibale_tz_assign_mem_perms(uint64_t region_pa, uint64_t region_sz,
    const uint32_t *dst_vmids, const uint32_t *dst_perms, uint32_t dst_cnt, uint64_t *res1_out)
{
	if (res1_out != NULL) {
		*res1_out = 0;
	}
	if (region_sz == 0 || dst_vmids == NULL || dst_perms == NULL ||
	    dst_cnt == 0u || dst_cnt > 4u || !ipa_ensure_tz_hdr_pages()) {
		return -1;
	}

	lck_mtx_lock(&ipa_lock);
	vm_offset_t va = ipa_tz_hdr_va[2];
	uint64_t pa = ipa_tz_hdr_pa[2];
	uint64_t src_pa = pa + 0x000ULL, mem_pa = pa + 0x040ULL;
	uint64_t dst_pa = pa + 0x080ULL, ext_pa = pa + 0x100ULL;
	uint32_t src_vmid = QCOM_VMID_HLOS;
	struct tz_assign_mem mem = { .addr = region_pa, .size = region_sz };
	struct tz_assign_perm dst[4] = { 0 };
	uint64_t dst_sz = (uint64_t)dst_cnt * sizeof(struct tz_assign_perm);
	for (uint32_t i = 0; i < dst_cnt; i++) {
		dst[i].vmid = dst_vmids[i];
		dst[i].perm = dst_perms[i];
	}
	uint64_t ext[7] = { 4ULL, dst_pa, dst_sz, 0ULL, 0ULL, 0ULL, 0ULL };

	bzero((void *)va, 0x200u);
	memcpy((void *)(va + 0x000u), &src_vmid, sizeof(src_vmid));
	memcpy((void *)(va + 0x040u), &mem, sizeof(mem));
	memcpy((void *)(va + 0x080u), dst, (size_t)dst_sz);
	memcpy((void *)(va + 0x100u), ext, sizeof(ext));
	for (uint32_t off = 0; off < 0x200u; off += 64u) {
		uintptr_t line = (uintptr_t)va + off;
		__asm__ volatile("dc civac, %0" :: "r"(line) : "memory");
	}
	__builtin_arm_dsb(0xf);

	int64_t rc = annibale_tz_smc(SCM_MP_ASSIGN, SCM_MP_ASSIGN_ARGINFO, mem_pa, 16ULL, src_pa, ext_pa, res1_out);
	lck_mtx_unlock(&ipa_lock);
	return rc;
}

int64_t
annibale_tz_assign_mem(uint64_t region_pa, uint64_t region_sz, uint32_t peer_vmid, bool shared, uint64_t *res1_out)
{
	/* Match qcom_q6v5_pas.ko sun_mpss_resource (region_assign_shared=0): exclusive peer or HLOS+peer. */
	uint32_t vmids[2] = { shared ? QCOM_VMID_HLOS : peer_vmid, peer_vmid };
	uint32_t perms[2] = { QCOM_PERM_RW, QCOM_PERM_RW };
	return annibale_tz_assign_mem_perms(region_pa, region_sz, vmids, perms, shared ? 2u : 1u, res1_out);
}

bool
annibale_load_mdt_image(const char *prefix, uint32_t pas_id, uint32_t alt_pas_id,
    uint64_t mem_phys, uint64_t region_size, uint32_t *used_pas_out)
{
	char mdt_name[32];
	uint64_t mdt_sz = 0, res1 = 0;
	bool mdt_free = false, ok = false, reloc = false;
	uint8_t *mdt_buf;
	uint32_t phnum, lowest = ~0u, highest_off = 0, base_paddr, span, active_pas = pas_id;
	int64_t rc;

	snprintf(mdt_name, sizeof(mdt_name), "%s.mdt", prefix);
	mdt_buf = annibale_read_fw_file(mdt_name, &mdt_sz, &mdt_free);
	if (mdt_buf == NULL || mdt_sz < 52 || mdt_sz > IPA_TZ_HDR_SLOT_SZ) {
		printf("annibale-ipa: %s invalid mdt (buf=%p sz=%llu)\n", mdt_name, (const void *)mdt_buf, mdt_sz);
		if (mdt_buf != NULL && mdt_free) {
			kfree_data(mdt_buf, mdt_sz);
		}
		return false;
	}
	phnum = mdt_buf[44] | ((uint32_t)mdt_buf[45] << 8);
	if (memcmp(mdt_buf, "\177ELF\1", 5) != 0 || phnum < 2 || phnum > 128 || 52 + phnum * 32 > mdt_sz) {
		printf("annibale-ipa: %s bad ELF header (phnum=%u sz=%llu)\n", mdt_name, phnum, mdt_sz);
		goto out;
	}
	for (uint32_t i = 0; i < phnum; i++) {
		struct ipa_elf32_phdr ph;
		memcpy(&ph, mdt_buf + 52 + i * 32, sizeof(ph));
		if (ph.type != 1 || ((ph.flags >> 24) & 7u) == 2u || ph.memsz == 0) {
			continue;
		}
		if ((ph.flags & (1u << 27)) != 0) {
			reloc = true;
		}
		if (ph.paddr < lowest) {
			lowest = ph.paddr;
		}
	}
	if (lowest == ~0u) {
		printf("annibale-ipa: %s has no loadable segments\n", mdt_name);
		goto out;
	}
	base_paddr = reloc ? lowest : (uint32_t)mem_phys;
	for (uint32_t i = 0; i < phnum; i++) {
		struct ipa_elf32_phdr ph;
		uint32_t end_off;

		memcpy(&ph, mdt_buf + 52 + i * 32, sizeof(ph));
		if (ph.type != 1 || ((ph.flags >> 24) & 7u) == 2u || ph.memsz == 0) {
			continue;
		}
		if (ph.paddr < base_paddr || ph.filesz > ph.memsz ||
		    (uint64_t)(ph.paddr - base_paddr) + ph.memsz > region_size) {
			printf("annibale-ipa: %s seg %u out of range (paddr=%#x base=%#x filesz=%#x memsz=%#x)\n",
			    mdt_name, i, ph.paddr, base_paddr, ph.filesz, ph.memsz);
			goto out;
		}
		end_off = (ph.paddr - base_paddr) + ph.memsz;
		if (end_off > highest_off) {
			highest_off = end_off;
		}
	}
	span = (highest_off + 0xfffu) & ~0xfffu;
	if (span == 0 || (uint64_t)span > region_size) {
		printf("annibale-ipa: %s bad span (%#x vs region %#llx)\n", mdt_name, span, region_size);
		goto out;
	}
	if (!ipa_ensure_tz_hdr_pages()) {
		printf("annibale-ipa: %s tz hdr page alloc failed\n", mdt_name);
		goto out;
	}

	unsigned slot = (pas_id == 4u) ? 1u : 0u;
	vm_offset_t hdr_va = ipa_tz_hdr_va[slot];
	uint64_t hdr_pa = ipa_tz_hdr_pa[slot];

	bzero((void *)hdr_va, IPA_TZ_HDR_SLOT_SZ);
	memcpy((void *)hdr_va, mdt_buf, mdt_sz);
	for (uint32_t off = 0; off < IPA_TZ_HDR_SLOT_SZ; off += 64u) {
		uintptr_t line = (uintptr_t)hdr_va + off;
		__asm__ volatile("dc civac, %0" :: "r"(line) : "memory");
	}
	__builtin_arm_dsb(0xf);

	uint32_t hdr0 = 0;
	memcpy(&hdr0, mdt_buf, sizeof(hdr0));
	rc = pas_init_try(active_pas, hdr_pa, &res1);
	if ((rc != 0 || res1 != 0) && alt_pas_id != 0) {
		printf("annibale-ipa: PAS_INIT_IMAGE(%s, pas=%u) returned %lld (%#llx)/%#llx hdr_pa=%#llx mdt_sz=%llu hdr0=%#x; retrying alt pas=%u\n",
		    prefix, active_pas, rc, (uint64_t)rc, res1, hdr_pa, mdt_sz, hdr0, alt_pas_id);
		active_pas = alt_pas_id;
		rc = pas_init_try(active_pas, hdr_pa, &res1);
	}
	if (rc != 0 || res1 != 0) {
		printf("annibale-ipa: PAS_INIT_IMAGE(%s, pas=%u) returned %lld (%#llx)/%#llx hdr_pa=%#llx mdt_sz=%llu hdr0=%#x\n",
		    prefix, active_pas, rc, (uint64_t)rc, res1, hdr_pa, mdt_sz, hdr0);
		goto out;
	}
	printf("annibale-ipa: PAS_INIT_IMAGE(%s, pas=%u) ok hdr_pa=%#llx mdt_sz=%llu\n",
	    prefix, active_pas, hdr_pa, mdt_sz);
	rc = annibale_tz_smc(SCM_PAS_MEM_SETUP, 3u, active_pas, mem_phys, region_size, 0, &res1);
	if (rc != 0 || res1 != 0) {
		printf("annibale-ipa: PAS_MEM_SETUP(%s, pas=%u) returned %lld (%#llx)/%#llx\n",
		    prefix, active_pas, rc, (uint64_t)rc, res1);
		goto out;
	}
	printf("annibale-ipa: PAS_MEM_SETUP(%s, pas=%u) ok phys=%#llx sz=%#llx span=%#x\n",
	    prefix, active_pas, mem_phys, region_size, span);
	/* Map each segment and zeroing pass as bounded page-aligned windows to avoid multi-hundred-MiB kmem_alloc. */
	for (uint32_t i = 0; i < phnum; i++) {
		struct ipa_elf32_phdr ph;
		char seg_name[32];
		uint64_t seg_sz = 0;
		bool seg_free = false;
		uint8_t *seg_buf;
		uint32_t rel_off;

		memcpy(&ph, mdt_buf + 52 + i * 32, sizeof(ph));
		if (ph.type != 1 || ((ph.flags >> 24) & 7u) == 2u || ph.memsz == 0) {
			continue;
		}
		rel_off = ph.paddr - base_paddr;
		if (ph.filesz > 0) {
			snprintf(seg_name, sizeof(seg_name), "%s.b%02u", prefix, i);
			seg_buf = annibale_read_fw_override(seg_name, &seg_sz, &seg_free);
			if (seg_buf != NULL) {
				bool copied;

				if (seg_sz != ph.filesz) {
					printf("annibale-ipa: %s seg %s size mismatch (%llu != %u)\n",
					    mdt_name, seg_name, seg_sz, ph.filesz);
					if (seg_free) {
						kfree_data(seg_buf, seg_sz);
					}
					goto out;
				}
				copied = ipa_carveout_copy(mem_phys + rel_off, seg_buf, ph.filesz);
				if (seg_free) {
					kfree_data(seg_buf, seg_sz);
				}
				if (!copied) {
					printf("annibale-ipa: %s seg %s map failed (phys=%#llx sz=%#x)\n",
					    mdt_name, seg_name, mem_phys + rel_off, ph.filesz);
					goto out;
				}
			} else {
				vm_size_t seg_map_sz = 0;
				uint64_t seg_va_off = 0;
				vm_offset_t seg_va = ipa_carveout_map_range(mem_phys + rel_off,
				    ph.filesz, &seg_map_sz, &seg_va_off);
				bool read_ok;

				if (seg_va == 0) {
					printf("annibale-ipa: %s seg %s map failed (phys=%#llx sz=%#x)\n",
					    mdt_name, seg_name, mem_phys + rel_off, ph.filesz);
					goto out;
				}
				read_ok = annibale_ufs_fat16_fw_read(seg_name, &seg_sz,
				    (volatile uint8_t *)(seg_va + seg_va_off), ph.filesz);
				__builtin_arm_dsb(0xf);
				ml_io_unmap(seg_va, seg_map_sz);
				if (!read_ok || seg_sz != ph.filesz) {
					printf("annibale-ipa: %s seg %s read failed (got=%llu exp=%u)\n",
					    mdt_name, seg_name, seg_sz, ph.filesz);
					goto out;
				}
			}
		}
		if (ph.memsz > ph.filesz &&
		    !ipa_carveout_zero(mem_phys + rel_off + ph.filesz, ph.memsz - ph.filesz)) {
			printf("annibale-ipa: %s seg %u zero map failed (phys=%#llx sz=%#x)\n",
			    mdt_name, i, mem_phys + rel_off + ph.filesz, ph.memsz - ph.filesz);
			goto out;
		}
	}
	if (span > highest_off && !ipa_carveout_zero(mem_phys + highest_off, span - highest_off)) {
		printf("annibale-ipa: %s tail zero map failed (phys=%#llx sz=%#x)\n",
		    mdt_name, mem_phys + highest_off, span - highest_off);
		goto out;
	}
	uint32_t w0 = 0, wlast = 0;
	(void)ipa_carveout_read32(mem_phys, &w0);
	if (highest_off >= 4u) {
		(void)ipa_carveout_read32(mem_phys + ((highest_off - 4u) & ~3u), &wlast);
	}
	printf("annibale-ipa: staged %s phys=%#llx span=%#x highest=%#x w0=%#x wlast=%#x\n",
	    prefix, mem_phys, span, highest_off, w0, wlast);
	if (used_pas_out != NULL) {
		*used_pas_out = active_pas;
	}
	ok = true;
out:
	if (mdt_buf != NULL && mdt_free) {
		kfree_data(mdt_buf, mdt_sz);
	}
	return ok;
}

extern bool annibale_smmu_configure_bypass(uint16_t stream);
extern uint64_t annibale_modem_smem_alloc(uint32_t item, uint32_t size);
extern uint64_t annibale_modem_smem_alloc_va(uint32_t item, uint32_t size, volatile void **va_out);

#define IPA_Q6_SMEM_ITEM        0x1f1u
#define IPA_Q6_SMEM_SIZE        0xd800u
#define IPA_Q6_SMEM_ALLOC_SIZE  0xe000u
#define IPA_PERIPH_STATS_SIZE   0x0800u
void annibale_ipa_read_status(void);
void annibale_ipa_diag(void);
void annibale_ipa_fwscan(void);
void annibale_ipa_step_uc_act(void);
void annibale_ipa_step_ap_ep(void);
void annibale_ipa_gsi_ev(void);
void annibale_ipa_gsi_ch(void);
void annibale_ipa_gsi_cmds(void);
void annibale_ipa_test_smem(void);
void annibale_ipa_qmi_start_nosmem(void);
void annibale_ipa_qmi_start_tlv24(void);
void annibale_ipa_qmi_start_noalloc(void);
void annibale_ipa_qmi_start_e000(void);
bool annibale_ipa_is_fw_booted(void);
bool annibale_ipa_is_qmi_ready(void);
bool annibale_ipa_auto_tick(void);
bool annibale_ipa_fast_poll(void);
void annibale_ipa_set_mux_id(uint8_t mux_id);
void annibale_ipa_tx_icmp(void);
void annibale_ipa_set_p2_dma(void);

#define IPA_SRAM_PHYS           0x03f50000ULL
#define IPA_SRAM_SIZE           0x00005000UL
#define IPA_MEM_CANARY_VAL      0xdeadbeefu

static vm_offset_t ipa_gsi_va;
static vm_offset_t ipa_cfg_va;
static vm_offset_t ipa_sram_va;
static vm_offset_t ipa_apps_smmu_va;
static bool ipa_fw_booted;

bool
annibale_ipa_is_fw_booted(void)
{
	return ipa_fw_booted;
}

static inline uint32_t
ipa_rd32(vm_offset_t base, uint32_t off)
{
	uint32_t v;
	__asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(base + off) : "memory");
	return v;
}

static inline void
ipa_wr32(vm_offset_t base, uint32_t off, uint32_t val)
{
	__asm__ volatile("str %w0, [%1]" :: "r"(val), "r"(base + off) : "memory");
	__builtin_arm_dsb(0xf);
}

static inline uint32_t
ipa_pack_rsrc_pair(uint32_t min0, uint32_t max0, uint32_t min1, uint32_t max1)
{
	return (min0 & 0x3fu) | ((max0 & 0x3fu) << 8) |
	    ((min1 & 0x3fu) << 16) | ((max1 & 0x3fu) << 24);
}

#define IPA_GSI_DMA_POOL_SZ     0x40000u

static vm_offset_t ipa_gsi_dma_va;
static uint64_t ipa_gsi_dma_pa;
static bool ipa_gsi_dma_from_lowdma;

static void
ipa_dma_zero(vm_offset_t va, uint32_t sz)
{
	volatile uint64_t *p = (volatile uint64_t *)va;
	for (uint32_t i = 0; i < sz / sizeof(uint64_t); i++) {
		p[i] = 0ULL;
	}
	__builtin_arm_dsb(0xf);
}

static bool
ipa_ensure_gsi_dma_pool(void)
{
	vm_offset_t va = 0;
	uint64_t pa = 0;
	bool from_lowdma = false;
	uint64_t low = 0, mb = 0;

	lck_mtx_lock(&ipa_lock);
	if (ipa_gsi_dma_va != 0 && ipa_gsi_dma_pa != 0) {
		lck_mtx_unlock(&ipa_lock);
		return true;
	}
	lck_mtx_unlock(&ipa_lock);

	/* Carve 256 KiB directly below ipa_tz_hdr (which uses low_end - 0x30000 .. low_end). */
	if (PE_parse_boot_argn("lowdma", &low, sizeof(low)) &&
	    PE_parse_boot_argn("lowdma_mb", &mb, sizeof(mb)) &&
	    low >= 0x80000000ULL && mb >= 32 && mb <= 1024) {
		uint64_t low_end = low + (mb << 20);
		uint64_t base_pa = low_end - 0x70000ULL;

		if (low_end <= 0x100000000ULL && base_pa >= low + 0x02000000ULL) {
			vm_offset_t mapped = ml_io_map_unmappable((vm_offset_t)base_pa,
			    (vm_size_t)IPA_GSI_DMA_POOL_SZ, VM_WIMG_WCOMB);
			if (mapped != 0) {
				va = mapped;
				pa = base_pa;
				from_lowdma = true;
			}
		}
	}

	if (!from_lowdma) {
		ppnum_t max_pnum_4g = (ppnum_t)(0xffffffffULL >> PAGE_SHIFT);
		bool contig = true;

		if (kmem_alloc_contig(kernel_map, &va, IPA_GSI_DMA_POOL_SZ, PAGE_MASK, max_pnum_4g, 0,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS &&
		    kmem_alloc_contig(kernel_map, &va, IPA_GSI_DMA_POOL_SZ, PAGE_MASK, 0, 0,
		    KMA_KOBJECT | KMA_ZERO | KMA_DATA, VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
			printf("annibale-ipa: gsi_dma alloc failed\n");
			return false;
		}
		pa = kvtophys(va);
		if (pa == 0 || (pa & 0xfffULL) != 0) {
			contig = false;
		}
		for (uint32_t p = 0; contig && p < IPA_GSI_DMA_POOL_SZ; p += 4096u) {
			if (kvtophys(va + p) != pa + p) {
				contig = false;
			}
		}
		if (!contig) {
			kmem_free(kernel_map, va, IPA_GSI_DMA_POOL_SZ);
			printf("annibale-ipa: gsi_dma non-contig\n");
			return false;
		}
	}

	ipa_dma_zero(va, IPA_GSI_DMA_POOL_SZ);

	lck_mtx_lock(&ipa_lock);
	if (ipa_gsi_dma_va == 0) {
		ipa_gsi_dma_va = va;
		ipa_gsi_dma_pa = pa;
		ipa_gsi_dma_from_lowdma = from_lowdma;
		va = 0;
		printf("annibale-ipa: gsi_dma %s pa=%#llx va=%#lx sz=%#x\n",
		    from_lowdma ? "lowdma" : "kmem",
		    ipa_gsi_dma_pa, (unsigned long)ipa_gsi_dma_va, IPA_GSI_DMA_POOL_SZ);
	}
	lck_mtx_unlock(&ipa_lock);

	if (va != 0) {
		if (from_lowdma) {
			ml_io_unmap(va, IPA_GSI_DMA_POOL_SZ);
		} else {
			kmem_free(kernel_map, va, IPA_GSI_DMA_POOL_SZ);
		}
	}
	return ipa_gsi_dma_va != 0;
}

static void
ipa_hw_setup(void)
{
	static bool hw_setup_done;
	static const uint32_t canary_offs[] = {
		0x1288u, 0x1308u, 0x1388u, 0x1408u,
		0x1488u, 0x1528u, 0x15c8u, 0x1668u,
		0x1708u, 0x1b40u, 0x2868u, 0x4680u, 0x4f88u,
	};
	static const uint32_t src_rsrc_tbl[5][3][4] = {
		{ { 3u, 9u, 4u, 10u }, { 0u, 0u, 0u, 0u }, { 1u, 63u, 0u, 63u } },
		{ { 9u, 9u, 12u, 12u }, { 0u, 0u, 0u, 0u }, { 10u, 10u, 0u, 0u } },
		{ { 9u, 9u, 24u, 24u }, { 0u, 0u, 0u, 0u }, { 20u, 20u, 0u, 0u } },
		{ { 0u, 63u, 0u, 63u }, { 0u, 63u, 0u, 63u }, { 1u, 63u, 0u, 63u } },
		{ { 22u, 22u, 16u, 16u }, { 0u, 0u, 0u, 0u }, { 16u, 16u, 0u, 0u } },
	};
	static const uint32_t dst_rsrc_tbl[3][4][4] = {
		{ { 6u, 6u, 5u, 5u }, { 0u, 0u, 0u, 0u }, { 0u, 0u, 0u, 0u }, { 39u, 39u, 0u, 0u } },
		{ { 0u, 3u, 0u, 3u }, { 0u, 0u, 0u, 0u }, { 0u, 0u, 0u, 0u }, { 0u, 0u, 0u, 0u } },
		{ { 0u, 63u, 0u, 63u }, { 0u, 0u, 0u, 0u }, { 0u, 0u, 0u, 0u }, { 0u, 0u, 0u, 0u } },
	};

	if (hw_setup_done) {
		return;
	}
	bool smmu_ap = annibale_smmu_configure_bypass(0x4a0u);
	bool smmu_uc = annibale_smmu_configure_bypass(0x4a2u);

	if (ipa_gsi_va == 0) {
		ipa_gsi_va = ml_io_map(IPA_GSI_PHYS, 0x000fc000UL);
	}
	if (ipa_cfg_va == 0) {
		ipa_cfg_va = ml_io_map(IPA_WRAPPER_PHYS + 0x00140000UL, 0x00040000UL);
	}
	if (ipa_sram_va == 0) {
		ipa_sram_va = ml_io_map(IPA_SRAM_PHYS, IPA_SRAM_SIZE);
	}
	if (ipa_apps_smmu_va == 0) {
		ipa_apps_smmu_va = ml_io_map(0x15000000ULL, 0x1000UL);
	}
	if (ipa_cfg_va == 0 || ipa_sram_va == 0) {
		printf("annibale-ipa: ipa_hw_setup map failed cfg=%#lx sram=%#lx\n",
		    (unsigned long)ipa_cfg_va, (unsigned long)ipa_sram_va);
		return;
	}

	uint32_t comp = ipa_rd32(ipa_cfg_va, 0x0048u);
	comp |= (1u << 7) | (1u << 8);
	ipa_wr32(ipa_cfg_va, 0x0048u, comp);

	ipa_wr32(ipa_cfg_va, 0x0070u, (8u << 4) | 12u); /* IPA_QSB_MAX_WRITES = 0x8c */
	uint32_t qrd = ipa_rd32(ipa_cfg_va, 0x0074u);
	ipa_wr32(ipa_cfg_va, 0x0074u, qrd & ~0x00ff00ffu); /* IPA_QSB_MAX_READS: preserve upper bits (0x98000000) */

	ipa_wr32(ipa_cfg_va, 0x0478u, 0x1b40u); /* LOCAL_PKT_PROC_CNTXT */

	uint32_t qtime = ipa_rd32(ipa_cfg_va, 0x04acu);
	qtime = (qtime & ~0x001f1f00u) | (14u << 8) | (24u << 16);
	ipa_wr32(ipa_cfg_va, 0x04acu, qtime);

	uint32_t rsrc_s0_pre = ipa_rd32(ipa_cfg_va, 0x0500u);
	uint32_t rsrc_d0_pre = ipa_rd32(ipa_cfg_va, 0x0600u);
	for (uint32_t n = 0; n < 5u; n++) {
		for (uint32_t g = 0; g < 3u; g++) {
			uint32_t val = ipa_pack_rsrc_pair(
			    src_rsrc_tbl[n][g][0], src_rsrc_tbl[n][g][1],
			    src_rsrc_tbl[n][g][2], src_rsrc_tbl[n][g][3]);
			ipa_wr32(ipa_cfg_va, 0x0500u + 0x20u * n + 4u * g, val);
		}
	}
	for (uint32_t n = 0; n < 3u; n++) {
		for (uint32_t g = 0; g < 4u; g++) {
			uint32_t val = ipa_pack_rsrc_pair(
			    dst_rsrc_tbl[n][g][0], dst_rsrc_tbl[n][g][1],
			    dst_rsrc_tbl[n][g][2], dst_rsrc_tbl[n][g][3]);
			ipa_wr32(ipa_cfg_va, 0x0600u + 0x20u * n + 4u * g, val);
		}
	}
	ipa_wr32(ipa_cfg_va, 0x06a0u, 0u);
	ipa_wr32(ipa_cfg_va, 0x06a4u, 0u);
	uint32_t rsrc_s0_post = ipa_rd32(ipa_cfg_va, 0x0500u);
	uint32_t rsrc_d0_post = ipa_rd32(ipa_cfg_va, 0x0600u);

	ipa_wr32(ipa_cfg_va, 0x04b0u, 0u);
	ipa_wr32(ipa_cfg_va, 0x04b4u, 0x00000b63u);
	ipa_wr32(ipa_cfg_va, 0x04b0u, 191u);
	ipa_wr32(ipa_cfg_va, 0x04b0u, 191u | (1u << 31));
	ipa_wr32(ipa_cfg_va, 0x04a8u, 256u);
	ipa_wr32(ipa_cfg_va, 0x0934u, 0u);      /* IPA_ULSO_CFG_IP_ID_MIN_VALUE_0 */
	ipa_wr32(ipa_cfg_va, 0x0924u, 0xffffu); /* IPA_ULSO_CFG_IP_ID_MAX_VALUE_0 */

	for (uint32_t off = 0x1000u; off < 0x4ff0u; off += 4u) {
		ipa_wr32(ipa_sram_va, off, 0u);
	}
	for (unsigned i = 0; i < sizeof(canary_offs) / sizeof(canary_offs[0]); i++) {
		ipa_wr32(ipa_sram_va, canary_offs[i] - 8u, IPA_MEM_CANARY_VAL);
		ipa_wr32(ipa_sram_va, canary_offs[i] - 4u, IPA_MEM_CANARY_VAL);
	}

	/* Initialize empty filter/route tables in IPA SRAM (ep_cfg=22, ep_flt_bitmap=0x94fe, tbl_addr(0x1000)=0x10001). */
	static const uint32_t flt_tbl_offs[4] = { 0x1288u, 0x1308u, 0x1388u, 0x1408u };
	static const uint32_t rt_tbl_offs[4]  = { 0x1488u, 0x1528u, 0x15c8u, 0x1668u };
	for (unsigned i = 0; i < 4u; i++) {
		uint32_t base = flt_tbl_offs[i];
		ipa_wr32(ipa_sram_va, base + 0u, 0x000094feu);
		ipa_wr32(ipa_sram_va, base + 4u, 0u);
		for (uint32_t j = 1u; j <= 10u; j++) {
			ipa_wr32(ipa_sram_va, base + j * 8u, 0x00010001u);
			ipa_wr32(ipa_sram_va, base + j * 8u + 4u, 0u);
		}
	}
	for (unsigned i = 0; i < 4u; i++) {
		uint32_t base = rt_tbl_offs[i];
		for (uint32_t j = 0u; j < 19u; j++) {
			ipa_wr32(ipa_sram_va, base + j * 8u, 0x00010001u);
			ipa_wr32(ipa_sram_va, base + j * 8u + 4u, 0u);
		}
	}

	/* IPA_TX_CFG: clear bit 12 + set tx0/tx1_prefetch_disable bits 17/18 */
	uint32_t tx_cfg = ipa_rd32(ipa_cfg_va, 0x0488u);
	tx_cfg = (tx_cfg & ~(1u << 12)) | (1u << 17) | (1u << 18);
	ipa_wr32(ipa_cfg_va, 0x0488u, tx_cfg);

	/* IPA_ROUTE: stock SM8750 default route (ROUTE_DEF_RETAIN_HDR=1, def_pipe=17, frag_def_pipe=17) */
	ipa_wr32(ipa_cfg_va, 0x0054u, 0x08001111u);

	uint32_t irq_en = ipa_rd32(ipa_cfg_va, 0x0000c00cu);
	irq_en |= (1u << 2) | (1u << 3) | (1u << 4);
	ipa_wr32(ipa_cfg_va, 0x0000c00cu, irq_en);

	hw_setup_done = true;
	printf("annibale-ipa: ipa_hw_setup done smmu=(%d,%d) comp=%#x qsb_wr=%#x qsb_rd=%#x gsi=%#x irq_en=%#x irq_stts=%#x rsrc_pre=(%#x,%#x) rsrc_post=(%#x,%#x) qtime=%#x\n",
	    smmu_ap ? 1 : 0, smmu_uc ? 1 : 0,
	    ipa_rd32(ipa_cfg_va, 0x0048u),
	    ipa_rd32(ipa_cfg_va, 0x0070u),
	    ipa_rd32(ipa_cfg_va, 0x0074u),
	    ipa_gsi_va != 0 ? ipa_rd32(ipa_gsi_va, 0x25000u) : 0u,
	    ipa_rd32(ipa_cfg_va, 0x0000c00cu),
	    ipa_rd32(ipa_cfg_va, 0x0000c008u),
	    rsrc_s0_pre, rsrc_d0_pre,
	    rsrc_s0_post, rsrc_d0_post,
	    ipa_rd32(ipa_cfg_va, 0x04acu));
}

static uint32_t gsi_ch12_idx;

static bool
ipa_gsi_setup_ch(uint32_t ch, uint32_t dir, uint32_t erindex, uint64_t ring_pa, uint32_t qos)
{
	uint32_t base = 0x14000u + 0x80u * ch;
	uint32_t c0 = 0;
	bool alloc_ok = false, start_ok = false;

	ipa_wr32(ipa_gsi_va, 0x25008u, (0u << 24) | ch); /* GSI_CH_CMD: ALLOCATE */
	for (uint32_t i = 0; i < 1000u; i++) {
		c0 = ipa_rd32(ipa_gsi_va, base + 0x00u);
		if (((c0 >> 20) & 0xfu) == 1u) {
			alloc_ok = true;
			break;
		}
		delay(100);
	}
	if (!alloc_ok) {
		printf("annibale-ipa: gsi ch%u ALLOC timeout c0=%#x err=%#x\n",
		    ch, c0, ipa_rd32(ipa_gsi_va, 0x25240u));
		return false;
	}

	ipa_wr32(ipa_gsi_va, base + 0x00u, (16u << 24) | ((dir & 1u) << 7) | 2u); /* prot=2 (GPI) */
	ipa_wr32(ipa_gsi_va, base + 0x04u, ((erindex & 0xffu) << 24) | 0x1000u);
	ipa_wr32(ipa_gsi_va, base + 0x08u, (uint32_t)(ring_pa & 0xffffffffu));
	ipa_wr32(ipa_gsi_va, base + 0x0cu, (uint32_t)(ring_pa >> 32));
	ipa_wr32(ipa_gsi_va, base + 0x48u, qos);
	ipa_wr32(ipa_gsi_va, base + 0x4cu, 0u);
	ipa_wr32(ipa_gsi_va, base + 0x50u, 0u);
	ipa_wr32(ipa_gsi_va, base + 0x54u, 0u);
	ipa_wr32(ipa_gsi_va, base + 0x58u, 0u);
	__builtin_arm_dsb(0xf);

	ipa_wr32(ipa_gsi_va, 0x25008u, (1u << 24) | ch); /* GSI_CH_CMD: START */
	for (uint32_t i = 0; i < 1000u; i++) {
		c0 = ipa_rd32(ipa_gsi_va, base + 0x00u);
		if (((c0 >> 20) & 0xfu) == 2u) {
			start_ok = true;
			break;
		}
		delay(100);
	}
	printf("annibale-ipa: gsi ch%u start=%d c0=%#x rp=%#x wp=%#x err=%#x\n",
	    ch, start_ok ? 1 : 0, c0,
	    ipa_rd32(ipa_gsi_va, base + 0x10u),
	    ipa_rd32(ipa_gsi_va, base + 0x18u),
	    ipa_rd32(ipa_gsi_va, 0x25240u));
	return start_ok;
}

static bool
ipa_gsi_send_imm_cmd(const char *tag, uint16_t opcode, const void *pyld, uint32_t pyld_len)
{
	uint64_t ev_pa = ipa_gsi_dma_pa + 0x00000ULL;
	uint64_t ch12_pa = ipa_gsi_dma_pa + 0x01000ULL;
	vm_offset_t ch12_va = ipa_gsi_dma_va + 0x01000UL;
	uint64_t pyld_pa = ipa_gsi_dma_pa + 0x03000ULL;
	vm_offset_t pyld_va = ipa_gsi_dma_va + 0x03000UL;

	ipa_dma_zero(pyld_va, 64u);
	const uint8_t *src_b = (const uint8_t *)pyld;
	volatile uint8_t *dst_b = (volatile uint8_t *)pyld_va;
	for (uint32_t i = 0; i < pyld_len; i++) {
		dst_b[i] = src_b[i];
	}
	__builtin_arm_dsb(0xf);

	uint32_t old_ev_rp = ipa_rd32(ipa_gsi_va, 0x1c010u);
	vm_offset_t tre = ch12_va + (vm_offset_t)gsi_ch12_idx * 16UL;
	*(volatile uint64_t *)(tre + 0u) = pyld_pa;
	*(volatile uint16_t *)(tre + 8u) = opcode;
	*(volatile uint16_t *)(tre + 10u) = 0u;
	*(volatile uint16_t *)(tre + 12u) = 0x0600u; /* IEOT | EOT */
	*(volatile uint8_t *)(tre + 14u) = 3u;       /* GSI_XFER_ELEM_IMME_CMD + 2 */
	*(volatile uint8_t *)(tre + 15u) = 0u;

	gsi_ch12_idx = (gsi_ch12_idx + 1u) & 0xffu;
	uint64_t wp = ch12_pa + (uint64_t)gsi_ch12_idx * 16ULL;
	__builtin_arm_dsb(0xf);

	ipa_wr32(ipa_gsi_va, 0x24004u + 8u * 12u, (uint32_t)(wp >> 32));
	ipa_wr32(ipa_gsi_va, 0x24000u + 8u * 12u, (uint32_t)(wp & 0xffffffffu));

	uint32_t want_rp = (uint32_t)(wp & 0xffffffffu);
	uint32_t ch12_rp = 0, ev_rp = old_ev_rp, ev_wp = 0;
	bool done = false;
	for (uint32_t i = 0; i < 1000u; i++) {
		ch12_rp = ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 12u + 0x10u);
		ev_rp = ipa_rd32(ipa_gsi_va, 0x1c010u);
		ev_wp = ipa_rd32(ipa_gsi_va, 0x1c018u);
		if (ch12_rp == want_rp && ev_rp != old_ev_rp) {
			done = true;
			break;
		}
		if (ch12_rp == want_rp && i >= 10u) {
			done = true;
			break;
		}
		delay(100);
	}

	uint32_t ev_w0 = 0, ev_w1 = 0, ev_w2 = 0, ev_w3 = 0;
	if (ev_rp != old_ev_rp) {
		uint32_t ev_off = (old_ev_rp - (uint32_t)(ev_pa & 0xffffffffu)) & 0xff0u;
		volatile uint32_t *evp = (volatile uint32_t *)(ipa_gsi_dma_va + ev_off);
		ev_w0 = evp[0];
		ev_w1 = evp[1];
		ev_w2 = evp[2];
		ev_w3 = evp[3];
		ipa_wr32(ipa_gsi_va, 0x250b0u, 0xffffffffu); /* SRC_IEOB_IRQ_CLR_0 */
		uint64_t ev_db = ev_pa + (((ev_rp - (uint32_t)(ev_pa & 0xffffffffu)) + 0xff0u) & 0xff0u);
		ipa_wr32(ipa_gsi_va, 0x24804u, (uint32_t)(ev_db >> 32));
		ipa_wr32(ipa_gsi_va, 0x24800u, (uint32_t)(ev_db & 0xffffffffu));
		ev_wp = (uint32_t)(ev_db & 0xffffffffu);
	}

	uint32_t err_log = ipa_rd32(ipa_gsi_va, 0x25240u);
	printf("annibale-ipa: imm_cmd(%s, op=%u) done=%d want_rp=%#x ch12_rp=%#x ev=(rp:%#x->%#x, wp:%#x) ev_elem=(%08x,%08x,%08x,%08x) err=%#x\n",
	    tag, (unsigned)opcode, done ? 1 : 0, want_rp, ch12_rp,
	    old_ev_rp, ev_rp, ev_wp, ev_w0, ev_w1, ev_w2, ev_w3, err_log);
	return done && err_log == 0u;
}

static bool gsi_ev_done;
static bool gsi_ev1_done;
static bool gsi_ch_done;
static bool gsi_data_ready;
static uint32_t gsi_ev1_rp;
static uint32_t gsi_ch1_idx;
static uint32_t gsi_ch11_idx;
static uint8_t gsi_rx_tre_slot[256];
static uint8_t gsi_rx_copy[8192];
static uint64_t gsi_tx_submitted;
static uint64_t gsi_tx_completed;
static uint64_t gsi_rx_pkts;
static uint32_t gsi_tx_log_cnt;
static uint32_t gsi_rx_log_cnt;
static uint32_t gsi_ev1_other_log_cnt;

void
annibale_ipa_step_uc_act(void)
{
	if (ipa_cfg_va == 0) {
		ipa_cfg_va = ml_io_map(IPA_WRAPPER_PHYS + 0x00140000UL, 0x00040000UL);
	}
	if (ipa_cfg_va == 0 || !ipa_ensure_gsi_dma_pool()) {
		printf("annibale-ipa: step1 uc_act skipped (cfg=%#lx)\n", (unsigned long)ipa_cfg_va);
		return;
	}
	printf("annibale-ipa: step1 dma_pool ready pa=%#llx\n", ipa_gsi_dma_pa);
}

static void
ipa_apply_wan_qmap_regs(void)
{
	if (ipa_cfg_va == 0) return;
	bool is_v5 = (__atomic_load_n(&ipa_qmap_ver, __ATOMIC_ACQUIRE) == 5u);
	uint32_t hdr_len = is_v5 ? 8u : 4u;
	ipa_wr32(ipa_cfg_va, 0x1008u + 0x80u * 2u,
	    (is_v5 ? ((1u << 1) | (1u << 3)) : 0u) | (1u << 9));
	ipa_wr32(ipa_cfg_va, 0x1010u + 0x80u * 2u, (hdr_len & 0x3fu) | (1u << 6));
	ipa_wr32(ipa_cfg_va, 0x1008u + 0x80u * 24u,
	    (is_v5 ? (1u << 1) : 0u) | (1u << 9));
	ipa_wr32(ipa_cfg_va, 0x1010u + 0x80u * 24u,
	    (hdr_len & 0x3fu) | (1u << 6) | (1u << 7) | (1u << 19) | (2u << 20));
	__builtin_arm_dsb(0xf);
}

void
annibale_ipa_set_qmap_mode(uint32_t ul_proto, uint32_t dl_proto)
{
	uint8_t ver;
	if (ul_proto == 9u || dl_proto == 9u) ver = 5u;
	else if (ul_proto == 5u || dl_proto == 5u) ver = 1u;
	else return;
	__atomic_store_n(&ipa_qmap_ver, ver, __ATOMIC_RELEASE);
	ipa_apply_wan_qmap_regs();
	printf("annibale-ipa: qmap_mode switched to v%u (ul=%u dl=%u)\n", ver, ul_proto, dl_proto);
}

void
annibale_ipa_step_ap_ep(void)
{
	if (ipa_cfg_va == 0) {
		ipa_cfg_va = ml_io_map(IPA_WRAPPER_PHYS + 0x00140000UL, 0x00040000UL);
	}
	if (ipa_cfg_va == 0) {
		printf("annibale-ipa: step2 ap_ep skipped\n");
		return;
	}
	ipa_wr32(ipa_cfg_va, 0x1038u + 0x80u * 14u, 0u);
	ipa_wr32(ipa_cfg_va, 0x1020u + 0x80u * 14u, 0u);
	ipa_wr32(ipa_cfg_va, 0x1008u + 0x80u * 14u, 0u);
	ipa_wr32(ipa_cfg_va, 0x1038u + 0x80u * 17u, 0u);
	ipa_wr32(ipa_cfg_va, 0x102cu + 0x80u * 17u, 0u);
	/* Pipe 2: APPS_WAN_PROD (GSI ch 11), AGGR=BYPASS(0), HDR_ENDIANNESS=1 only */
	ipa_wr32(ipa_cfg_va, 0x100cu + 0x80u * 2u, 0u);          /* NAT */
	ipa_wr32(ipa_cfg_va, 0x1078u + 0x80u * 2u, 0u);          /* NAT_EXC_SUP */
	ipa_wr32(ipa_cfg_va, 0x1050u + 0x80u * 2u, 0u);          /* CONN_TRACK */
	ipa_wr32(ipa_cfg_va, 0x1014u + 0x80u * 2u, 1u);          /* HDR_EXT: BE=1 only */
	ipa_wr32(ipa_cfg_va, 0x1020u + 0x80u * 2u, 0u);          /* MODE: IPA_BASIC */
	ipa_wr32(ipa_cfg_va, 0x1024u + 0x80u * 2u, 0u);          /* AGGR: BYPASS */
	ipa_wr32(ipa_cfg_va, 0x1034u + 0x80u * 2u, 0u);          /* DEAGGR */
	ipa_wr32(ipa_cfg_va, 0x1038u + 0x80u * 2u, 0u);          /* RSRC_GRP = 0 */
	ipa_wr32(ipa_cfg_va, 0x103cu + 0x80u * 2u, 4u);          /* SEQ: HPS_SEQ_TYPE=4 */
	ipa_wr32(ipa_cfg_va, 0x1040u + 0x80u * 2u, 1u | (22u << 1) | (1u << 9)); /* STATUS */
	/* Pipe 24: APPS_WAN_CONS (GSI ch 1), QMAP AGGR + metadata_mask=0xFF000000 + TX_SEL=DL */
	ipa_wr32(ipa_cfg_va, 0x1014u + 0x80u * 24u, (1u << 0) | (1u << 1) | (1u << 3)); /* HDR_EXT */
	ipa_wr32(ipa_cfg_va, 0x1018u + 0x80u * 24u, 0xff000000u); /* HDR_META */
	ipa_wr32(ipa_cfg_va, 0x1024u + 0x80u * 24u, 1u | (4u << 2) | (6u << 5) | (5u << 12) | (1u << 23));
	ipa_wr32(ipa_cfg_va, 0x102cu + 0x80u * 24u, 0u);         /* HOLB_EN */
	ipa_wr32(ipa_cfg_va, 0x1030u + 0x80u * 24u, 0x011fu);    /* HOLB_TMR */
	ipa_wr32(ipa_cfg_va, 0x102cu + 0x80u * 24u, 1u);         /* HOLB_EN */
	ipa_wr32(ipa_cfg_va, 0x1038u + 0x80u * 24u, 1u);         /* RSRC_GRP = 1 */
	ipa_wr32(ipa_cfg_va, 0x106cu + 0x80u * 24u, 1u);         /* PROD_CFG: TX_SEL=DL */
	ipa_wr32(ipa_cfg_va, 0x1040u + 0x80u * 24u, 0u);         /* STATUS */
	ipa_apply_wan_qmap_regs();

	printf("annibale-ipa: step2 ap_ep v%u p2=(cfg:%#x hdr:%#x hdre:%#x aggr:%#x st:%#x) p24=(cfg:%#x hdr:%#x meta:%#x aggr:%#x)\n",
	    ipa_qmap_ver,
	    ipa_rd32(ipa_cfg_va, 0x1008u + 0x80u * 2u), ipa_rd32(ipa_cfg_va, 0x1010u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1014u + 0x80u * 2u), ipa_rd32(ipa_cfg_va, 0x1024u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1040u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1008u + 0x80u * 24u), ipa_rd32(ipa_cfg_va, 0x1010u + 0x80u * 24u),
	    ipa_rd32(ipa_cfg_va, 0x1018u + 0x80u * 24u), ipa_rd32(ipa_cfg_va, 0x1024u + 0x80u * 24u));
}

void
annibale_ipa_gsi_ev(void)
{
	if (gsi_ev_done) {
		printf("annibale-ipa: step3 gsi_ev already done\n");
		return;
	}
	if (ipa_gsi_va == 0) {
		ipa_gsi_va = ml_io_map(IPA_GSI_PHYS, 0x000fc000UL);
	}
	if (ipa_gsi_va == 0 || !ipa_ensure_gsi_dma_pool()) {
		printf("annibale-ipa: step3 gsi_ev skipped (va=%#lx)\n", (unsigned long)ipa_gsi_va);
		return;
	}
	uint32_t gst = ipa_rd32(ipa_gsi_va, 0x25000u);
	if ((gst & 1u) == 0u) {
		printf("annibale-ipa: step3 gsi_ev skipped (GSI_STATUS=%#x not enabled)\n", gst);
		return;
	}

	ipa_wr32(ipa_gsi_va, 0x25088u, 0xffffffffu); /* CNTXT_TYPE_IRQ_MSK */
	ipa_wr32(ipa_gsi_va, 0x25094u, 0xffffffffu); /* SRC_GSI_CH_IRQ_MSK_0 */
	ipa_wr32(ipa_gsi_va, 0x25098u, 0xffffffffu); /* SRC_GSI_CH_IRQ_CLR_0 */
	ipa_wr32(ipa_gsi_va, 0x250a0u, 0xffffffffu); /* SRC_EV_CH_IRQ_MSK_0 */
	ipa_wr32(ipa_gsi_va, 0x250a4u, 0xffffffffu); /* SRC_EV_CH_IRQ_CLR_0 */
	ipa_wr32(ipa_gsi_va, 0x250acu, 0xffffffffu); /* SRC_IEOB_IRQ_MSK_0 */
	ipa_wr32(ipa_gsi_va, 0x250b0u, 0xffffffffu); /* SRC_IEOB_IRQ_CLR_0 */
	ipa_wr32(ipa_gsi_va, 0x25204u, 0xffffffffu); /* GLOB_IRQ_EN */
	ipa_wr32(ipa_gsi_va, 0x25208u, 0xffffffffu); /* GLOB_IRQ_CLR */
	ipa_wr32(ipa_gsi_va, 0x25210u, 0x00000007u); /* GSI_IRQ_EN */
	ipa_wr32(ipa_gsi_va, 0x25214u, 0xffffffffu); /* GSI_IRQ_CLR */
	ipa_wr32(ipa_gsi_va, 0x25220u, 0x00000001u); /* CNTXT_INTSET = IRQ */
	ipa_wr32(ipa_gsi_va, 0x25240u, 0u);          /* ERROR_LOG = 0 (matches gsi_register_device) */

	uint64_t ev_pa = ipa_gsi_dma_pa + 0x00000ULL;
	uint32_t ev_c0 = 0;
	bool ev_alloc = false;
	ipa_wr32(ipa_gsi_va, 0x25010u, (0u << 24) | 0u); /* EV_CH_CMD: ALLOCATE ev=0 */
	for (uint32_t i = 0; i < 1000u; i++) {
		ev_c0 = ipa_rd32(ipa_gsi_va, 0x1c000u);
		if (((ev_c0 >> 20) & 0xfu) == 1u) {
			ev_alloc = true;
			break;
		}
		delay(100);
	}
	printf("annibale-ipa: step3 ev0_alloc=%d c0=%#x err=%#x\n",
	    ev_alloc ? 1 : 0, ev_c0, ipa_rd32(ipa_gsi_va, 0x25240u));
	if (!ev_alloc) {
		return;
	}

	ipa_wr32(ipa_gsi_va, 0x1c000u, (16u << 24) | (1u << 7) | 2u); /* 16B, IRQ, GPI_EV */
	ipa_wr32(ipa_gsi_va, 0x1c004u, 0x1000u);
	ipa_wr32(ipa_gsi_va, 0x1c008u, (uint32_t)(ev_pa & 0xffffffffu));
	ipa_wr32(ipa_gsi_va, 0x1c00cu, (uint32_t)(ev_pa >> 32));
	for (uint32_t r = 0x1c020u; r <= 0x1c034u; r += 4u) {
		ipa_wr32(ipa_gsi_va, r, 0u);
	}
	uint64_t ev_db = ev_pa + 0x1000ULL - 16ULL;
	ipa_wr32(ipa_gsi_va, 0x24804u, (uint32_t)(ev_db >> 32));
	ipa_wr32(ipa_gsi_va, 0x24800u, (uint32_t)(ev_db & 0xffffffffu));
	__builtin_arm_dsb(0xf);
	gsi_ev_done = true;
	printf("annibale-ipa: step3 gsi_ev primed c0=%#x rp=%#x wp=%#x err=%#x\n",
	    ipa_rd32(ipa_gsi_va, 0x1c000u), ipa_rd32(ipa_gsi_va, 0x1c010u),
	    ipa_rd32(ipa_gsi_va, 0x1c018u), ipa_rd32(ipa_gsi_va, 0x25240u));

	uint64_t ev1_pa = ipa_gsi_dma_pa + 0x06000ULL;
	ipa_dma_zero(ipa_gsi_dma_va + 0x06000UL, 0x1000u);
	uint32_t ev1_c0 = 0;
	bool ev1_alloc = false;
	ipa_wr32(ipa_gsi_va, 0x25010u, (0u << 24) | 1u); /* EV_CH_CMD: ALLOCATE ev=1 */
	for (uint32_t i = 0; i < 1000u; i++) {
		ev1_c0 = ipa_rd32(ipa_gsi_va, 0x1c080u);
		if (((ev1_c0 >> 20) & 0xfu) == 1u) {
			ev1_alloc = true;
			break;
		}
		delay(100);
	}
	if (!ev1_alloc) {
		printf("annibale-ipa: step3 ev1_alloc=0 c0=%#x err=%#x\n",
		    ev1_c0, ipa_rd32(ipa_gsi_va, 0x25240u));
		return;
	}
	ipa_wr32(ipa_gsi_va, 0x1c080u, (16u << 24) | (1u << 7) | 2u); /* 16B, IRQ, GPI_EV */
	ipa_wr32(ipa_gsi_va, 0x1c084u, 0x1000u);
	ipa_wr32(ipa_gsi_va, 0x1c088u, (uint32_t)(ev1_pa & 0xffffffffu));
	ipa_wr32(ipa_gsi_va, 0x1c08cu, (uint32_t)(ev1_pa >> 32));
	for (uint32_t r = 0x1c0a0u; r <= 0x1c0b4u; r += 4u) {
		ipa_wr32(ipa_gsi_va, r, 0u);
	}
	uint64_t ev1_db = ev1_pa + 0x1000ULL - 16ULL;
	ipa_wr32(ipa_gsi_va, 0x2480cu, (uint32_t)(ev1_db >> 32));
	ipa_wr32(ipa_gsi_va, 0x24808u, (uint32_t)(ev1_db & 0xffffffffu));
	__builtin_arm_dsb(0xf);
	gsi_ev1_rp = (uint32_t)(ev1_pa & 0xffffffffu);
	gsi_ev1_done = true;
	printf("annibale-ipa: step3 ev1 primed c0=%#x rp=%#x wp=%#x err=%#x\n",
	    ipa_rd32(ipa_gsi_va, 0x1c080u), ipa_rd32(ipa_gsi_va, 0x1c090u),
	    ipa_rd32(ipa_gsi_va, 0x1c098u), ipa_rd32(ipa_gsi_va, 0x25240u));
}

static void
ipa_gsi_rx_post_slot(uint8_t slot)
{
	vm_offset_t ch1_va = ipa_gsi_dma_va + 0x02000UL;
	uint64_t rx_pa = ipa_gsi_dma_pa + 0x18000ULL + (uint64_t)(slot & 15u) * 0x2000ULL;
	vm_offset_t tre = ch1_va + (vm_offset_t)gsi_ch1_idx * 16UL;

	*(volatile uint64_t *)(tre + 0u) = rx_pa;
	*(volatile uint16_t *)(tre + 8u) = 0x2000u;
	*(volatile uint16_t *)(tre + 10u) = 0u;
	*(volatile uint16_t *)(tre + 12u) = 0x0600u; /* IEOT | EOT */
	*(volatile uint8_t *)(tre + 14u) = 2u;       /* GSI_XFER_ELEM_DATA + 2 */
	*(volatile uint8_t *)(tre + 15u) = 0u;
	gsi_rx_tre_slot[gsi_ch1_idx] = (uint8_t)(slot & 15u);
	gsi_ch1_idx = (gsi_ch1_idx + 1u) & 0xffu;
}

void
annibale_ipa_gsi_ch(void)
{
	if (gsi_ch_done) {
		printf("annibale-ipa: step4 gsi_ch already done\n");
		return;
	}
	if (!gsi_ev_done || ipa_gsi_va == 0 || ipa_gsi_dma_pa == 0) {
		printf("annibale-ipa: step4 gsi_ch requires gsi_ev\n");
		return;
	}
	ipa_dma_zero(ipa_gsi_dma_va + 0x02000UL, 0x1000u);
	ipa_dma_zero(ipa_gsi_dma_va + 0x07000UL, 0x1000u);
	if (!ipa_gsi_setup_ch(12u, 1u, 0u, ipa_gsi_dma_pa + 0x01000ULL, 0x0100040fu)) {
		return;
	}
	uint32_t data_er = gsi_ev1_done ? 1u : 0u;
	bool ch1_ok = ipa_gsi_setup_ch(1u, 0u, data_er, ipa_gsi_dma_pa + 0x02000ULL, 0x01030801u);
	bool ch11_ok = ipa_gsi_setup_ch(11u, 1u, data_er, ipa_gsi_dma_pa + 0x07000ULL, 0x01040801u);
	gsi_ch_done = true;

	if (ch1_ok && ch11_ok && gsi_ev1_done) {
		gsi_ch1_idx = 0u;
		gsi_ch11_idx = 0u;
		for (uint32_t slot = 0; slot < 16u; slot++) {
			ipa_gsi_rx_post_slot((uint8_t)slot);
		}
		uint64_t ch1_wp = ipa_gsi_dma_pa + 0x02000ULL + (uint64_t)gsi_ch1_idx * 16ULL;
		__builtin_arm_dsb(0xf);
		ipa_wr32(ipa_gsi_va, 0x2400cu, (uint32_t)(ch1_wp >> 32));
		ipa_wr32(ipa_gsi_va, 0x24008u, (uint32_t)(ch1_wp & 0xffffffffu));
		gsi_data_ready = true;
		printf("annibale-ipa: step4 data plane armed (ch1 rx_posted=16x8K, ch11 ready)\n");
	}
}

static int
ipa_gsi_tx_qmap(const uint8_t *qmap_frame, size_t len)
{
	if (qmap_frame == NULL || len == 0 || len > 0x800u ||
	    !gsi_data_ready || ipa_gsi_va == 0 || ipa_gsi_dma_va == 0) {
		return -1;
	}

	__atomic_store_n(&ipa_fast_ticks, 500u, __ATOMIC_RELEASE);
	lck_mtx_lock(&ipa_lock);
	uint64_t comp = __atomic_load_n(&gsi_tx_completed, __ATOMIC_ACQUIRE);
	uint64_t sub = __atomic_load_n(&gsi_tx_submitted, __ATOMIC_RELAXED);
	uint32_t inflight = (sub >= comp) ? (uint32_t)(sub - comp) : 0u;
	uint8_t mux = (len >= 2u) ? qmap_frame[1] : QMAP_DEFAULT_MUX_ID;
	bool is_pri = ((qmap_frame[0] & 0x80u) != 0u) || (mux == 2u);
	bool reserve_ims = (annibale_bb_in_call() != 0 || annibale_ipa_rtp_active() != 0);
	uint32_t limit = is_pri ? 31u : (reserve_ims ? 23u : 31u);
	if (inflight >= limit) {
		ipa_tx_rsv_drops++;
		lck_mtx_unlock(&ipa_lock);
		return -1;
	}
	uint32_t slot = gsi_ch11_idx & 31u;
	uint64_t tx_pa = ipa_gsi_dma_pa + 0x08000ULL + (uint64_t)slot * 0x800ULL;
	vm_offset_t tx_va = ipa_gsi_dma_va + 0x08000UL + (vm_offset_t)slot * 0x800UL;
	uint64_t ch11_pa = ipa_gsi_dma_pa + 0x07000ULL;
	vm_offset_t ch11_va = ipa_gsi_dma_va + 0x07000UL;

	volatile uint8_t *dst = (volatile uint8_t *)tx_va;
	for (size_t i = 0; i < len; i++) {
		dst[i] = qmap_frame[i];
	}
	vm_offset_t tre = ch11_va + (vm_offset_t)gsi_ch11_idx * 16UL;
	*(volatile uint64_t *)(tre + 0u) = tx_pa;
	*(volatile uint16_t *)(tre + 8u) = (uint16_t)len;
	*(volatile uint16_t *)(tre + 10u) = 0u;
	*(volatile uint16_t *)(tre + 12u) = 0x0600u; /* IEOT | EOT */
	*(volatile uint8_t *)(tre + 14u) = 2u;       /* GSI_XFER_ELEM_DATA + 2 */
	*(volatile uint8_t *)(tre + 15u) = 0u;

	gsi_ch11_idx = (gsi_ch11_idx + 1u) & 0xffu;
	uint64_t wp = ch11_pa + (uint64_t)gsi_ch11_idx * 16ULL;
	__builtin_arm_dsb(0xf);
	ipa_wr32(ipa_gsi_va, 0x24004u + 8u * 11u, (uint32_t)(wp >> 32));
	ipa_wr32(ipa_gsi_va, 0x24000u + 8u * 11u, (uint32_t)(wp & 0xffffffffu));
	__atomic_add_fetch(&gsi_tx_submitted, 1u, __ATOMIC_RELEASE);
	extern uint32_t ipa_rx_event;
	thread_wakeup((event_t)&ipa_rx_event);

	if (gsi_tx_log_cnt < 8u) {
		gsi_tx_log_cnt++;
		uint8_t b0 = len > 0 ? qmap_frame[0] : 0;
		uint8_t b1 = len > 1 ? qmap_frame[1] : 0;
		uint8_t b2 = len > 2 ? qmap_frame[2] : 0;
		uint8_t b3 = len > 3 ? qmap_frame[3] : 0;
		uint8_t b4 = len > 4 ? qmap_frame[4] : 0;
		uint8_t b5 = len > 5 ? qmap_frame[5] : 0;
		uint8_t b6 = len > 6 ? qmap_frame[6] : 0;
		uint8_t b7 = len > 7 ? qmap_frame[7] : 0;
		printf("annibale-ipa: gsi_tx #%u len=%zu idx=%u head=%02x%02x%02x%02x_%02x%02x%02x%02x\n",
		    gsi_tx_log_cnt, len, gsi_ch11_idx, b0, b1, b2, b3, b4, b5, b6, b7);
	}
	lck_mtx_unlock(&ipa_lock);
	return 0;
}

static bool
ipa_gsi_poll_rx(void)
{
	if (!gsi_data_ready || ipa_gsi_va == 0 || ipa_gsi_dma_va == 0) {
		return false;
	}
	uint64_t ev1_pa = ipa_gsi_dma_pa + 0x06000ULL;
	vm_offset_t ev1_va = ipa_gsi_dma_va + 0x06000UL;
	uint32_t ev1_lo = (uint32_t)(ev1_pa & 0xffffffffu);
	uint32_t ch1_lo = (uint32_t)((ipa_gsi_dma_pa + 0x02000ULL) & 0xffffffffu);
	uint32_t hw_rp = ipa_rd32(ipa_gsi_va, 0x1c080u + 0x10u);
	if (hw_rp == gsi_ev1_rp) {
		return false;
	}
	bool did_work = false;
	ipa_rx_batch.active = true;
	bool reposted = false;
	uint32_t budget = 64u;
	while (gsi_ev1_rp != hw_rp && budget > 0u) {
		did_work = true;
		budget--;
		uint32_t ev_off = (gsi_ev1_rp - ev1_lo) & 0xff0u;
		volatile uint32_t *evp = (volatile uint32_t *)(ev1_va + ev_off);
		__builtin_arm_dsb(0xf);
		uint32_t w0 = evp[0];
		uint32_t w2 = evp[2];
		uint32_t w3 = evp[3];
		gsi_ev1_rp = ev1_lo + (((gsi_ev1_rp - ev1_lo) + 16u) & 0xff0u);

		uint32_t chid = (w3 >> 24) & 0xffu;
		uint32_t xfer_len = w2 & 0xffffu;
		if (chid == 11u) {
			__atomic_add_fetch(&gsi_tx_completed, 1u, __ATOMIC_RELEASE);
			if (gsi_tx_completed <= 8u) {
				printf("annibale-ipa: gsi_tx_done #%llu w0=%#x w2=%#x w3=%#x\n",
				    (unsigned long long)gsi_tx_completed, w0, w2, w3);
			}
		} else if (chid == 1u) {
			gsi_rx_pkts++;
			uint32_t tre_idx = ((w0 - ch1_lo) >> 4) & 0xffu;
			uint8_t slot = gsi_rx_tre_slot[tre_idx] & 15u;
			size_t rx_len = (xfer_len <= 0x2000u) ? (size_t)xfer_len : 0x2000u;
			const volatile uint8_t *rx_src = (const volatile uint8_t *)(ipa_gsi_dma_va +
			    0x18000UL + (vm_offset_t)slot * 0x2000UL);
			for (size_t i = 0; i < rx_len; i++) {
				gsi_rx_copy[i] = rx_src[i];
			}
			ipa_gsi_rx_post_slot(slot);
			reposted = true;
			if (gsi_rx_log_cnt < 8u) {
				gsi_rx_log_cnt++;
				printf("annibale-ipa: gsi_rx #%u len=%zu w3=%#x head=%02x%02x%02x%02x_%02x%02x%02x%02x_%02x%02x%02x%02x_%02x%02x%02x%02x\n",
				    gsi_rx_log_cnt, rx_len, w3,
				    rx_len > 0 ? gsi_rx_copy[0] : 0, rx_len > 1 ? gsi_rx_copy[1] : 0,
				    rx_len > 2 ? gsi_rx_copy[2] : 0, rx_len > 3 ? gsi_rx_copy[3] : 0,
				    rx_len > 4 ? gsi_rx_copy[4] : 0, rx_len > 5 ? gsi_rx_copy[5] : 0,
				    rx_len > 6 ? gsi_rx_copy[6] : 0, rx_len > 7 ? gsi_rx_copy[7] : 0,
				    rx_len > 8 ? gsi_rx_copy[8] : 0, rx_len > 9 ? gsi_rx_copy[9] : 0,
				    rx_len > 10 ? gsi_rx_copy[10] : 0, rx_len > 11 ? gsi_rx_copy[11] : 0,
				    rx_len > 12 ? gsi_rx_copy[12] : 0, rx_len > 13 ? gsi_rx_copy[13] : 0,
				    rx_len > 14 ? gsi_rx_copy[14] : 0, rx_len > 15 ? gsi_rx_copy[15] : 0);
			}
			if (rx_len > 0) {
				annibale_ipa_rx_qmap(gsi_rx_copy, rx_len);
			}
		} else if (gsi_ev1_other_log_cnt < 8u) {
			gsi_ev1_other_log_cnt++;
			printf("annibale-ipa: ev1 other #%u w0=%#x w2=%#x w3=%#x\n",
			    gsi_ev1_other_log_cnt, w0, w2, w3);
		}
	}

	ipa_wr32(ipa_gsi_va, 0x250b0u, (1u << 1)); /* SRC_IEOB_IRQ_CLR_0 ev1 */
	uint64_t ev1_db = ev1_pa + (((gsi_ev1_rp - ev1_lo) + 0xff0u) & 0xff0u);
	ipa_wr32(ipa_gsi_va, 0x2480cu, (uint32_t)(ev1_db >> 32));
	ipa_wr32(ipa_gsi_va, 0x24808u, (uint32_t)(ev1_db & 0xffffffffu));
	if (reposted) {
		uint64_t ch1_wp = ipa_gsi_dma_pa + 0x02000ULL + (uint64_t)gsi_ch1_idx * 16ULL;
		__builtin_arm_dsb(0xf);
		ipa_wr32(ipa_gsi_va, 0x2400cu, (uint32_t)(ch1_wp >> 32));
		ipa_wr32(ipa_gsi_va, 0x24008u, (uint32_t)(ch1_wp & 0xffffffffu));
	}
	ipa_rx_batch.active = false;
	ipa_rx_batch_flush();
	if (did_work) {
		__atomic_store_n(&ipa_fast_ticks, 500u, __ATOMIC_RELEASE);
	}
	return did_work;
}

static void
ipa_gsi_send_reg_write(const char *tag, uint32_t reg_off, uint32_t val)
{
	uint32_t rw[4];
	rw[0] = ((reg_off & 0xffffu) << 16) | (((reg_off >> 16) & 0xfu) << 11);
	rw[1] = val;
	rw[2] = 0xffffffffu;
	rw[3] = 0u;
	(void)ipa_gsi_send_imm_cmd(tag, 12u, rw, sizeof(rw));
}

static void
ipa_gsi_send_dma_shared_mem(const char *tag, uint32_t sram_off, uint32_t size, uint64_t sys_pa)
{
	uint64_t cmd[2];
	cmd[0] = (((uint64_t)(size & 0xffffu)) << 16) | (((uint64_t)(sram_off & 0xffffu)) << 32);
	cmd[1] = sys_pa;
	(void)ipa_gsi_send_imm_cmd(tag, 19u, cmd, sizeof(cmd));
}

void
annibale_ipa_gsi_cmds(void)
{
	if (!gsi_ch_done || ipa_gsi_va == 0 || ipa_gsi_dma_va == 0) {
		printf("annibale-ipa: step5 gsi_cmds requires gsi_ch\n");
		return;
	}
	uint64_t hdr_buf_pa  = ipa_gsi_dma_pa + 0x04000ULL;
	uint64_t rt_buf_pa   = ipa_gsi_dma_pa + 0x04500ULL;
	uint64_t flt_buf_pa  = ipa_gsi_dma_pa + 0x04600ULL;
	uint64_t zero_buf_pa = ipa_gsi_dma_pa + 0x05000ULL;
	ipa_dma_zero(ipa_gsi_dma_va + 0x04000UL, 0x1000u);
	ipa_dma_zero(ipa_gsi_dma_va + 0x05000UL, 0x1000u);
	volatile uint64_t *rt_va  = (volatile uint64_t *)(ipa_gsi_dma_va + 0x04500UL);
	volatile uint64_t *flt_va = (volatile uint64_t *)(ipa_gsi_dma_va + 0x04600UL);
	for (uint32_t i = 0; i < 19u; i++) {
		rt_va[i] = 0x0000000000010001ULL;
	}
	flt_va[0] = 0x00000000000094feULL;
	for (uint32_t i = 1u; i <= 10u; i++) {
		flt_va[i] = 0x0000000000010001ULL;
	}
	__builtin_arm_dsb(0xf);

	uint64_t hdr_cmd[2];
	hdr_cmd[0] = hdr_buf_pa;
	hdr_cmd[1] = (0x420ULL & 0xfffULL) | (0x1708ULL << 12);
	(void)ipa_gsi_send_imm_cmd("hdr_init", 9u, hdr_cmd, sizeof(hdr_cmd));

	uint64_t rt4_cmd[3];
	rt4_cmd[0] = rt_buf_pa;
	rt4_cmd[1] = 152ULL | (0x1488ULL << 12) | (152ULL << 28) | (0x1528ULL << 40);
	rt4_cmd[2] = rt_buf_pa;
	(void)ipa_gsi_send_imm_cmd("rt4_init", 7u, rt4_cmd, sizeof(rt4_cmd));

	uint64_t rt6_cmd[3];
	rt6_cmd[0] = rt_buf_pa;
	rt6_cmd[1] = 152ULL | (0x15c8ULL << 12) | (152ULL << 28) | (0x1668ULL << 40);
	rt6_cmd[2] = rt_buf_pa;
	(void)ipa_gsi_send_imm_cmd("rt6_init", 8u, rt6_cmd, sizeof(rt6_cmd));

	uint64_t flt4_cmd[3];
	flt4_cmd[0] = flt_buf_pa;
	flt4_cmd[1] = 88ULL | (0x1288ULL << 12) | (88ULL << 28) | (0x1308ULL << 40);
	flt4_cmd[2] = flt_buf_pa;
	(void)ipa_gsi_send_imm_cmd("flt4_init", 3u, flt4_cmd, sizeof(flt4_cmd));

	uint64_t flt6_cmd[3];
	flt6_cmd[0] = flt_buf_pa;
	flt6_cmd[1] = 88ULL | (0x1388ULL << 12) | (88ULL << 28) | (0x1408ULL << 40);
	flt6_cmd[2] = flt_buf_pa;
	(void)ipa_gsi_send_imm_cmd("flt6_init", 4u, flt6_cmd, sizeof(flt6_cmd));

	ipa_gsi_send_dma_shared_mem("proc_ctx_clr",   0x1b40u, 0x0d20u, zero_buf_pa);
	ipa_gsi_send_dma_shared_mem("modem_mem_clr",  0x3938u, 0x0d48u, zero_buf_pa);
	ipa_gsi_send_dma_shared_mem("stat_fltrt_clr", 0x2cd0u, 0x0c40u, zero_buf_pa);
	ipa_gsi_send_dma_shared_mem("stat_quota_clr", 0x28c8u, 0x0048u, zero_buf_pa);
	ipa_gsi_send_dma_shared_mem("stat_teth_clr",  0x2910u, 0x03c0u, zero_buf_pa);
	ipa_gsi_send_dma_shared_mem("stat_drop_clr",  0x3910u, 0x0020u, zero_buf_pa);

	ipa_gsi_send_reg_write("stat_flt4",     0x0700u, 0x2cd0u);
	ipa_gsi_send_reg_write("stat_flt6",     0x0704u, 0x2cd0u);
	ipa_gsi_send_reg_write("stat_rt4",      0x0708u, 0x2cd0u);
	ipa_gsi_send_reg_write("stat_rt6",      0x070cu, 0x2cd0u);
	ipa_gsi_send_reg_write("stat_quota_b",  0x06d0u, 0x28c8u);
	ipa_gsi_send_reg_write("stat_teth_b",   0x06e0u, 0x2910u);
	ipa_gsi_send_reg_write("stat_drop_b",   0x06f0u, 0x3910u);
	ipa_gsi_send_reg_write("stat_quota_m0", 0x0710u, 0u);
	ipa_gsi_send_reg_write("stat_quota_m1", 0x0714u, 0u);
	ipa_gsi_send_reg_write("stat_teth_m0",  0x0750u, 0u);
	ipa_gsi_send_reg_write("stat_teth_m1",  0x0754u, 0u);
	ipa_gsi_send_reg_write("stat_drop_m0",  0x0790u, 0u);
	ipa_gsi_send_reg_write("stat_drop_m1",  0x0794u, 0u);

	printf("annibale-ipa: step5 cmds done stat_flt4=%#x stat_quota=%#x stat_teth=%#x stat_drop=%#x sram[0x1288]=%#x\n",
	    ipa_rd32(ipa_cfg_va, 0x0700u),
	    ipa_rd32(ipa_cfg_va, 0x06d0u),
	    ipa_rd32(ipa_cfg_va, 0x06e0u),
	    ipa_rd32(ipa_cfg_va, 0x06f0u),
	    ipa_sram_va != 0 ? ipa_rd32(ipa_sram_va, 0x1288u) : 0u);
}

void
annibale_ipa_fw_boot(void)
{
	const uint8_t *ip0_data = NULL;
	uint32_t ip0_len = 0;
	uint32_t ip0_addr = annibale_cmd_db_lookup("IP0", &ip0_data, &ip0_len);
	if (ip0_data != NULL && ip0_len >= 8u) {
		printf("annibale-ipa: cmd_db IP0 addr=%#x len=%u raw=%02x%02x%02x%02x %02x%02x%02x%02x\n",
		    ip0_addr, ip0_len,
		    ip0_data[0], ip0_data[1], ip0_data[2], ip0_data[3],
		    ip0_data[4], ip0_data[5], ip0_data[6], ip0_data[7]);
	} else {
		printf("annibale-ipa: cmd_db IP0 addr=%#x len=%u\n", ip0_addr, ip0_len);
	}

	bool cx_ok = annibale_rpmh_arc_request(ANNIBALE_RPMH_CLIENT_MODEM, "cx.lvl", ANNIBALE_RPMPD_LEVEL_NOM);
	bool ip0_ok = annibale_rpmh_bcm_request(ANNIBALE_RPMH_CLIENT_MODEM, "IP0", 5000u, 5000u, false);
	bool cn0_ok = annibale_rpmh_bcm_vote("CN0", 200ULL * 1000000ULL, 0);
	bool sh0_ok = annibale_rpmh_bcm_vote("SH0", 200ULL * 1000000ULL, 0);
	bool mc0_ok = annibale_rpmh_bcm_vote("MC0", 200ULL * 1000000ULL, 0);
	printf("annibale-ipa: rpmh votes cx=%d IP0(5000)=%d CN0=%d SH0=%d MC0=%d\n",
	    cx_ok ? 1 : 0, ip0_ok ? 1 : 0, cn0_ok ? 1 : 0, sh0_ok ? 1 : 0, mc0_ok ? 1 : 0);
	delay(10000);

	ipa_hw_setup();

	uint64_t res1 = 0;
	int64_t sup = annibale_tz_pas_is_supported(IPA_PAS_ID, &res1);
	printf("annibale-ipa: PAS_IS_SUPPORTED(pas=%u) rc=%lld res1=%#llx\n",
	    IPA_PAS_ID, sup, res1);

	uint32_t used_pas = 0;
	uint64_t used_mem = IPA_GSI_MEM_PHYS;
	bool loaded = annibale_load_mdt_image("ipa_fws", IPA_PAS_ID, 0,
	    IPA_GSI_MEM_PHYS, IPA_GSI_MEM_SIZE, &used_pas);
	if (!loaded) {
		printf("annibale-ipa: ipa_fws load at gsi_mem %#llx failed, retrying fw_mem %#llx\n",
		    IPA_GSI_MEM_PHYS, IPA_FW_MEM_PHYS);
		used_mem = IPA_FW_MEM_PHYS;
		loaded = annibale_load_mdt_image("ipa_fws", IPA_PAS_ID, 0,
		    IPA_FW_MEM_PHYS, IPA_FW_MEM_SIZE, &used_pas);
	}
	if (!loaded) {
		printf("annibale-ipa: ipa_fws load FAILED on both regions\n");
		return;
	}
	res1 = 0;
	int64_t auth = annibale_tz_pas_auth_reset_detail(used_pas, &res1);
	printf("annibale-ipa: PAS_AUTH_AND_RESET(ipa_fws, pas=%u, mem=%#llx) rc=%lld (%#llx) res1=%#llx\n",
	    used_pas, used_mem, auth, (uint64_t)auth, res1);
	if (auth == 0) {
		ipa_fw_booted = true;
		delay(50000);
		annibale_ipa_step_uc_act();
		annibale_ipa_step_ap_ep();
		annibale_ipa_read_status();
	}
}

extern int annibale_qrtr_server_find(uint32_t service, uint32_t *node, uint32_t *port);

void
annibale_ipa_read_regs(void)
{
	uint32_t qnode = 0, qport = 0;
	int qfound = annibale_qrtr_server_find(0x31u, &qnode, &qport);
	printf("annibale-ipa: qrtr QMI_IPA(0x31) found=%d node=%u port=%u\n",
	    qfound, qnode, qport);

	if (ipa_gsi_va == 0) {
		ipa_gsi_va = ml_io_map(IPA_GSI_PHYS, 0x000fc000UL);
	}
	printf("annibale-ipa: map gsi_va=%#lx (phys=%#llx)\n", (unsigned long)ipa_gsi_va, IPA_GSI_PHYS);
	if (ipa_gsi_va != 0) {
		printf("annibale-ipa: gsi_v5 status=%#x hp2=%#x hp4=%#x err=%#x scratch0=%#x\n",
		    ipa_rd32(ipa_gsi_va, 0x25000u), ipa_rd32(ipa_gsi_va, 0x25040u),
		    ipa_rd32(ipa_gsi_va, 0x25050u), ipa_rd32(ipa_gsi_va, 0x25240u),
		    ipa_rd32(ipa_gsi_va, 0x25400u));
		printf("annibale-ipa: gsi_v5 irq type=%#x ch=%#x ev=%#x gsi_stts=%#x\n",
		    ipa_rd32(ipa_gsi_va, 0x25080u), ipa_rd32(ipa_gsi_va, 0x25090u),
		    ipa_rd32(ipa_gsi_va, 0x2509cu), ipa_rd32(ipa_gsi_va, 0x2520cu));
	}
}

void
annibale_ipa_read_cfg(void)
{
	if (ipa_cfg_va == 0) {
		ipa_cfg_va = ml_io_map(IPA_WRAPPER_PHYS + 0x00140000UL, 0x00040000UL);
	}
	printf("annibale-ipa: map cfg_va=%#lx (phys=%#llx)\n",
	    (unsigned long)ipa_cfg_va, IPA_WRAPPER_PHYS + 0x00140000ULL);
	if (ipa_cfg_va != 0) {
		printf("annibale-ipa: v5.5 flavor0=%#x comp=%#x clkon=%#x route=%#x shmem=%#x qsb_wr=%#x qsb_rd=%#x\n",
		    ipa_rd32(ipa_cfg_va, 0x0000u), ipa_rd32(ipa_cfg_va, 0x0048u),
		    ipa_rd32(ipa_cfg_va, 0x0050u), ipa_rd32(ipa_cfg_va, 0x0054u),
		    ipa_rd32(ipa_cfg_va, 0x005cu), ipa_rd32(ipa_cfg_va, 0x0070u),
		    ipa_rd32(ipa_cfg_va, 0x0074u));
		static const uint32_t pipes[] = { 2u, 12u, 22u, 24u };
		for (unsigned i = 0; i < sizeof(pipes) / sizeof(pipes[0]); i++) {
			uint32_t p = pipes[i];
			uint32_t b = 0x1000u + 0x80u * p;
			printf("annibale-ipa: pipe %u ctrl=%#x cfg=%#x hdr=%#x hdre=%#x mmask=%#x meta=%#x mode=%#x aggr=%#x hol=%#x deag=%#x rsrc=%#x seq=%#x stts=%#x\n",
			    p, ipa_rd32(ipa_cfg_va, b + 0x00u), ipa_rd32(ipa_cfg_va, b + 0x08u),
			    ipa_rd32(ipa_cfg_va, b + 0x10u), ipa_rd32(ipa_cfg_va, b + 0x14u),
			    ipa_rd32(ipa_cfg_va, b + 0x18u), ipa_rd32(ipa_cfg_va, b + 0x1cu),
			    ipa_rd32(ipa_cfg_va, b + 0x20u), ipa_rd32(ipa_cfg_va, b + 0x24u),
			    ipa_rd32(ipa_cfg_va, b + 0x2cu), ipa_rd32(ipa_cfg_va, b + 0x34u),
			    ipa_rd32(ipa_cfg_va, b + 0x38u), ipa_rd32(ipa_cfg_va, b + 0x3cu),
			    ipa_rd32(ipa_cfg_va, b + 0x68u));
		}
	}
	if (ipa_sram_va != 0) {
		printf("annibale-ipa: sram_flt4(0x1308)=%#x %#x %#x %#x %#x %#x\n",
		    ipa_rd32(ipa_sram_va, 0x1308u), ipa_rd32(ipa_sram_va, 0x130cu),
		    ipa_rd32(ipa_sram_va, 0x1310u), ipa_rd32(ipa_sram_va, 0x1314u),
		    ipa_rd32(ipa_sram_va, 0x1318u), ipa_rd32(ipa_sram_va, 0x131cu));
		printf("annibale-ipa: sram_rt4(0x1528)=%#x %#x %#x %#x %#x %#x\n",
		    ipa_rd32(ipa_sram_va, 0x1528u), ipa_rd32(ipa_sram_va, 0x152cu),
		    ipa_rd32(ipa_sram_va, 0x1530u), ipa_rd32(ipa_sram_va, 0x1534u),
		    ipa_rd32(ipa_sram_va, 0x1538u), ipa_rd32(ipa_sram_va, 0x153cu));
		printf("annibale-ipa: sram_hdr(0x1708)=%#x %#x %#x %#x\n",
		    ipa_rd32(ipa_sram_va, 0x1708u), ipa_rd32(ipa_sram_va, 0x170cu),
		    ipa_rd32(ipa_sram_va, 0x1710u), ipa_rd32(ipa_sram_va, 0x1714u));
	}
	if (ipa_gsi_va != 0) {
		printf("annibale-ipa: gsi err=%#x ch11=(c0=%#x rp=%#x wp=%#x) ch1=(c0=%#x rp=%#x wp=%#x) ev1=(c0=%#x rp=%#x wp=%#x)\n",
		    ipa_rd32(ipa_gsi_va, 0x25240u),
		    ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 11u + 0x00u),
		    ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 11u + 0x10u),
		    ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 11u + 0x18u),
		    ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 1u + 0x00u),
		    ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 1u + 0x10u),
		    ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 1u + 0x18u),
		    ipa_rd32(ipa_gsi_va, 0x1c080u + 0x00u),
		    ipa_rd32(ipa_gsi_va, 0x1c080u + 0x10u),
		    ipa_rd32(ipa_gsi_va, 0x1c080u + 0x18u));
	}
}

extern int annibale_qrtr_publish(struct annibale_qrtr_port *port, uint32_t service, uint32_t version, uint32_t instance);
extern size_t annibale_qmi_encode_msg(uint8_t *buf, size_t cap, uint8_t flags, uint16_t txn_id,
    uint16_t msg_id, const void *tlvs, uint16_t tlv_len);
extern const uint8_t *annibale_qmi_find_tlv(const uint8_t *tlvs, size_t tlvs_len, uint8_t type, uint16_t *out_len);

#define IPA_QMI_SVC_ID                  0x31u
#define IPA_QMI_HOST_VER                1u
#define IPA_QMI_HOST_INST               1u
#define IPA_QMI_INDICATION_REGISTER     0x0020u
#define IPA_QMI_INIT_DRIVER             0x0021u
#define IPA_QMI_INIT_COMPLETE           0x0022u
#define IPA_QMI_DRIVER_INIT_COMPLETE    0x0035u

static struct annibale_qrtr_port *ipa_qmi_srv_port;
static struct annibale_qrtr_port *ipa_qmi_cli_port;
static uint32_t ipa_qmi_peer_node;
static uint32_t ipa_qmi_peer_port;
static bool ipa_qmi_modem_ready;
static bool ipa_qmi_uc_ready;
static bool ipa_qmi_ind_reg;
static bool ipa_qmi_ind_sent;
static uint16_t ipa_qmi_next_txn;

static size_t
ipa_tlv_u8(uint8_t *dst, uint8_t tag, uint8_t val)
{
	dst[0] = tag;
	dst[1] = 1u;
	dst[2] = 0u;
	dst[3] = val;
	return 4u;
}

static size_t
ipa_tlv_u32(uint8_t *dst, uint8_t tag, uint32_t val)
{
	dst[0] = tag;
	dst[1] = 4u;
	dst[2] = 0u;
	dst[3] = (uint8_t)(val & 0xffu);
	dst[4] = (uint8_t)((val >> 8) & 0xffu);
	dst[5] = (uint8_t)((val >> 16) & 0xffu);
	dst[6] = (uint8_t)((val >> 24) & 0xffu);
	return 7u;
}

static size_t
ipa_tlv_pair32(uint8_t *dst, uint8_t tag, uint32_t a, uint32_t b)
{
	dst[0] = tag;
	dst[1] = 8u;
	dst[2] = 0u;
	dst[3] = (uint8_t)(a & 0xffu);
	dst[4] = (uint8_t)((a >> 8) & 0xffu);
	dst[5] = (uint8_t)((a >> 16) & 0xffu);
	dst[6] = (uint8_t)((a >> 24) & 0xffu);
	dst[7] = (uint8_t)(b & 0xffu);
	dst[8] = (uint8_t)((b >> 8) & 0xffu);
	dst[9] = (uint8_t)((b >> 16) & 0xffu);
	dst[10] = (uint8_t)((b >> 24) & 0xffu);
	return 11u;
}

static size_t
ipa_tlv_hw_flt_stats(uint8_t *dst, uint8_t tag, uint32_t start, uint32_t sz, uint8_t sidx, uint8_t eidx)
{
	dst[0] = tag;
	dst[1] = 10u;
	dst[2] = 0u;
	dst[3] = (uint8_t)(start & 0xffu);
	dst[4] = (uint8_t)((start >> 8) & 0xffu);
	dst[5] = (uint8_t)((start >> 16) & 0xffu);
	dst[6] = (uint8_t)((start >> 24) & 0xffu);
	dst[7] = (uint8_t)(sz & 0xffu);
	dst[8] = (uint8_t)((sz >> 8) & 0xffu);
	dst[9] = (uint8_t)((sz >> 16) & 0xffu);
	dst[10] = (uint8_t)((sz >> 24) & 0xffu);
	dst[11] = sidx;
	dst[12] = eidx;
	return 13u;
}

static void
ipa_qmi_maybe_complete(void)
{
	static const uint8_t ok_tlv[] = { 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
	uint8_t pkt[64];
	size_t n;

	if (!ipa_qmi_modem_ready || !ipa_qmi_ind_reg ||
	    ipa_qmi_ind_sent || ipa_qmi_srv_port == NULL) {
		return;
	}
	if (++ipa_qmi_next_txn == 0) {
		ipa_qmi_next_txn = 1u;
	}
	n = annibale_qmi_encode_msg(pkt, sizeof(pkt), 0x04u, ipa_qmi_next_txn,
	    IPA_QMI_INIT_COMPLETE, ok_tlv, sizeof(ok_tlv));
	if (n > 0) {
		int err = annibale_qrtr.send(ipa_qmi_srv_port, ipa_qmi_peer_node,
		    ipa_qmi_peer_port, pkt, n);
		if (err == 0) {
			ipa_qmi_ind_sent = true;
			printf("annibale-ipa: QMI_IPA handshake COMPLETE (modem_ready=1 uc_ready=%d ind_sent=1)\n", ipa_qmi_uc_ready ? 1 : 0);
		} else {
			printf("annibale-ipa: QMI_IPA INIT_COMPLETE ind send err=%d\n", err);
		}
	}
}

static void
ipa_qmi_srv_rx(__unused void *ctx, uint32_t from_node, uint32_t from_port, const void *data, size_t len)
{
	static const uint8_t ok_tlv[] = { 0x02, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
	const uint8_t *buf = data;
	uint8_t flags;
	uint16_t txn, msg_id, tlv_len;
	const uint8_t *tlvs;
	uint8_t rsp[64];
	size_t n;

	if (len < 7u) {
		return;
	}
	flags = buf[0];
	txn = (uint16_t)(buf[1] | (buf[2] << 8));
	msg_id = (uint16_t)(buf[3] | (buf[4] << 8));
	tlv_len = (uint16_t)(buf[5] | (buf[6] << 8));
	if ((size_t)7u + tlv_len > len) {
		return;
	}
	tlvs = buf + 7u;
	printf("annibale-ipa: QMI_IPA srv_rx from=%u:%u flags=%#x txn=%u msg=%#x tlv_len=%u\n",
	    from_node, from_port, flags, txn, msg_id, tlv_len);

	if (msg_id == IPA_QMI_INDICATION_REGISTER) {
		ipa_qmi_peer_node = from_node;
		ipa_qmi_peer_port = from_port;
		n = annibale_qmi_encode_msg(rsp, sizeof(rsp), 0x02u, txn, msg_id, ok_tlv, sizeof(ok_tlv));
		if (n > 0) {
			int serr = annibale_qrtr.send(ipa_qmi_srv_port, from_node, from_port, rsp, n);
			printf("annibale-ipa: QMI_IPA INDICATION_REGISTER rsp err=%d\n", serr);
		}
		ipa_qmi_ind_reg = true;
		ipa_qmi_maybe_complete();
	} else if (msg_id == IPA_QMI_DRIVER_INIT_COMPLETE) {
		uint16_t slen = 0;
		const uint8_t *sv = annibale_qmi_find_tlv(tlvs, tlv_len, 0x01u, &slen);
		printf("annibale-ipa: QMI_IPA DRIVER_INIT_COMPLETE status=%u (len=%u)\n",
		    (sv != NULL && slen >= 1u) ? sv[0] : 255u, slen);
		n = annibale_qmi_encode_msg(rsp, sizeof(rsp), 0x02u, txn, msg_id, ok_tlv, sizeof(ok_tlv));
		if (n > 0) {
			int serr = annibale_qrtr.send(ipa_qmi_srv_port, from_node, from_port, rsp, n);
			printf("annibale-ipa: QMI_IPA DRIVER_INIT_COMPLETE rsp err=%d\n", serr);
		}
		ipa_qmi_uc_ready = true;
		ipa_qmi_maybe_complete();
	} else if (flags == 0u) {
		static uint32_t ipa_srv_other_dump = 0u;
		if (ipa_srv_other_dump < 2u) {
			ipa_srv_other_dump++;
			char hx[40];
			size_t ho = 0;
			uint16_t lim = tlv_len < 16u ? tlv_len : 16u;
			for (uint16_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
				snprintf(hx + ho, sizeof(hx) - ho, "%02x", tlvs[i]);
				ho += 2u;
			}
			hx[ho] = '\0';
			printf("annibale-ipa: QMI_IPA msg=%#x dump=%s\n", msg_id, hx);
		}
		n = annibale_qmi_encode_msg(rsp, sizeof(rsp), 0x02u, txn, msg_id, ok_tlv, sizeof(ok_tlv));
		if (n > 0) {
			int serr = annibale_qrtr.send(ipa_qmi_srv_port, from_node, from_port, rsp, n);
			printf("annibale-ipa: QMI_IPA msg=%#x ok rsp err=%d\n", msg_id, serr);
		}
	}
}

static void
ipa_qmi_cli_rx(__unused void *ctx, uint32_t from_node, uint32_t from_port, const void *data, size_t len)
{
	const uint8_t *buf = data;
	uint8_t flags;
	uint16_t txn, msg_id, tlv_len, rlen = 0, elen = 0, dlen = 0;
	const uint8_t *tlvs, *rv, *ev, *dv;

	if (len < 7u) {
		return;
	}
	flags = buf[0];
	txn = (uint16_t)(buf[1] | (buf[2] << 8));
	msg_id = (uint16_t)(buf[3] | (buf[4] << 8));
	tlv_len = (uint16_t)(buf[5] | (buf[6] << 8));
	printf("annibale-ipa: QMI_IPA cli_rx from=%u:%u flags=%#x txn=%u msg=%#x tlv_len=%u\n",
	    from_node, from_port, flags, txn, msg_id, tlv_len);
	if ((size_t)7u + tlv_len > len) {
		return;
	}
	tlvs = buf + 7u;
	if (msg_id != IPA_QMI_INIT_DRIVER) {
		char hx[128];
		uint16_t lim = tlv_len < 56u ? tlv_len : 56u;
		size_t ho = 0;
		for (uint16_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
			snprintf(hx + ho, sizeof(hx) - ho, "%02x", tlvs[i]);
			ho += 2u;
		}
		hx[ho] = '\0';
		printf("annibale-ipa: cli_rx unexpected msg=%#x tlvs=%s\n", msg_id, hx);
		return;
	}
	rv = annibale_qmi_find_tlv(tlvs, tlv_len, 0x02u, &rlen);
	ev = annibale_qmi_find_tlv(tlvs, tlv_len, 0x10u, &elen);
	dv = annibale_qmi_find_tlv(tlvs, tlv_len, 0x11u, &dlen);
	uint16_t res = (rv != NULL && rlen >= 4u) ? (uint16_t)(rv[0] | (rv[1] << 8)) : 0xffffu;
	uint16_t err = (rv != NULL && rlen >= 4u) ? (uint16_t)(rv[2] | (rv[3] << 8)) : 0xffffu;
	uint32_t ep = (ev != NULL && elen >= 4u) ?
	    (uint32_t)(ev[0] | (ev[1] << 8) | (ev[2] << 16) | (ev[3] << 24)) : 0xffffffffu;
	uint32_t dep = (dv != NULL && dlen >= 4u) ?
	    (uint32_t)(dv[0] | (dv[1] << 8) | (dv[2] << 16) | (dv[3] << 24)) : 0xffffffffu;
	printf("annibale-ipa: QMI_IPA INIT_DRIVER rsp res=%u err=%#x ctrl_ep=%u data_ep=%u\n",
	    res, err, ep, dep);
	if (res != 0u) {
		char hx[128];
		uint16_t lim = tlv_len < 56u ? tlv_len : 56u;
		size_t ho = 0;
		for (uint16_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
			snprintf(hx + ho, sizeof(hx) - ho, "%02x", tlvs[i]);
			ho += 2u;
		}
		hx[ho] = '\0';
		printf("annibale-ipa: INIT_DRIVER rsp tlvs=%s\n", hx);
	} else {
		ipa_qmi_modem_ready = true;
		if ((ipa_cfg_va != 0 && (ipa_rd32(ipa_cfg_va, 0x0000c008u) & ((1u << 2) | (1u << 3))) != 0u) ||
		    (ipa_sram_va != 0 && (ipa_rd32(ipa_sram_va, 0x100cu) & 0xffu) == 1u)) {
			ipa_qmi_uc_ready = true;
		}
		ipa_qmi_maybe_complete();
	}
}

void
annibale_ipa_read_status(void)
{
	uint32_t irq_stts = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x0000c008u) : 0u;
	uint32_t gsi_stts = ipa_gsi_va != 0 ? ipa_rd32(ipa_gsi_va, 0x25000u) : 0u;
	uint32_t uc0 = 0, uc1 = 0, uc2 = 0, uc3 = 0, uc4 = 0, uc5 = 0;
	if (ipa_sram_va != 0) {
		uc0 = ipa_rd32(ipa_sram_va, 0x1000u);
		uc1 = ipa_rd32(ipa_sram_va, 0x1004u);
		uc2 = ipa_rd32(ipa_sram_va, 0x1008u);
		uc3 = ipa_rd32(ipa_sram_va, 0x100cu);
		uc4 = ipa_rd32(ipa_sram_va, 0x1010u);
		uc5 = ipa_rd32(ipa_sram_va, 0x1014u);
	}
	if (ipa_apps_smmu_va == 0) {
		ipa_apps_smmu_va = ml_io_map(0x15000000ULL, 0x1000UL);
	}
	uint32_t canary = ipa_sram_va != 0 ? ipa_rd32(ipa_sram_va, 0x1280u) : 0u;
	uint32_t gfsr = ipa_apps_smmu_va != 0 ? ipa_rd32(ipa_apps_smmu_va, 0x48u) : 0u;
	uint32_t syn0 = ipa_apps_smmu_va != 0 ? ipa_rd32(ipa_apps_smmu_va, 0x50u) : 0u;
	uint32_t syn1 = ipa_apps_smmu_va != 0 ? ipa_rd32(ipa_apps_smmu_va, 0x54u) : 0u;
	uint32_t rsrc_s0 = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x0500u) : 0u;
	uint32_t rsrc_d0 = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x0600u) : 0u;
	uint32_t route = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x0054u) : 0u;
	uint32_t clkon = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x0050u) : 0u;
	uint32_t tx_cfg = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x0488u) : 0u;
	uint32_t smem_sz = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x005cu) : 0u;
	bool uc_irq = ((irq_stts & ((1u << 2) | (1u << 3))) != 0u) || ((uc3 & 0xffu) == 1u);
	uint32_t p2_mode = ipa_cfg_va != 0 ? ipa_rd32(ipa_cfg_va, 0x1020u + 0x80u * 2u) : 0u;
	uint32_t ch11_rp = ipa_gsi_va != 0 ? ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 11u + 0x10u) : 0u;
	uint32_t ch1_rp = ipa_gsi_va != 0 ? ipa_rd32(ipa_gsi_va, 0x14000u + 0x80u * 1u + 0x10u) : 0u;
	uint32_t ev1_rp = ipa_gsi_va != 0 ? ipa_rd32(ipa_gsi_va, 0x1c080u + 0x10u) : 0u;
	printf("annibale-ipa: status modem_ready=%d uc_ready=%d ind_reg=%d ind_sent=%d uc_irq=%d irq_stts=%#x gsi=%#x uc_shared=%08x,%08x,%08x,%08x,%08x,%08x smmu_gfsr=%#x syn0=%#x syn1=%#x canary=%#x rsrc=(%#x,%#x) route=%#x clkon=%#x tx_cfg=%#x smem_sz=%#x gsi_tx=%llu/%llu gsi_rx=%llu p2_mode=%#x ch11_rp=%#x ch1_rp=%#x ev1_rp=%#x\n",
	    ipa_qmi_modem_ready ? 1 : 0, ipa_qmi_uc_ready ? 1 : 0,
	    ipa_qmi_ind_reg ? 1 : 0, ipa_qmi_ind_sent ? 1 : 0,
	    uc_irq ? 1 : 0, irq_stts, gsi_stts, uc0, uc1, uc2, uc3, uc4, uc5,
	    gfsr, syn0, syn1, canary, rsrc_s0, rsrc_d0, route, clkon, tx_cfg, smem_sz,
	    (unsigned long long)gsi_tx_submitted, (unsigned long long)gsi_tx_completed,
	    (unsigned long long)gsi_rx_pkts, p2_mode, ch11_rp, ch1_rp, ev1_rp);
}

static void
ipa_format_ascii(const uint8_t *src, size_t len, char *dst, size_t cap)
{
	size_t i;
	if (cap == 0) {
		return;
	}
	for (i = 0; i < len && i + 1u < cap; i++) {
		uint8_t c = src[i];
		dst[i] = (c >= 0x20u && c <= 0x7eu) ? (char)c : '.';
	}
	dst[i] = '\0';
}

static uint32_t
ipa_scan_hal_pair(const uint8_t *buf, uint32_t sz, uint32_t seg_vaddr, const char *seg_name,
    const uint32_t *hal_vas, uint32_t hal_va_cnt, uint32_t max_hits)
{
	uint32_t hits = 0;

	if (hal_va_cnt == 0 || sz < 8u) {
		return 0;
	}
	for (uint32_t off = 0; off + 4u <= sz && hits < max_hits; off += 4u) {
		uint32_t w;
		bool matched_va = false;
		memcpy(&w, buf + off, 4);
		for (uint32_t k = 0; k < hal_va_cnt; k++) {
			if (w == hal_vas[k]) {
				matched_va = true;
				break;
			}
		}
		if (!matched_va) {
			continue;
		}
		int32_t s = (off >= 16u) ? ((int32_t)off - 16) : 0;
		uint32_t e = (off + 20u <= sz) ? (off + 20u) : sz;
		bool found_line = false;
		for (uint32_t p = (uint32_t)s; p + 2u <= e; p += 2u) {
			uint16_t h;
			memcpy(&h, buf + p, 2);
			if (h == 10708u) {
				found_line = true;
				break;
			}
		}
		if (!found_line) {
			continue;
		}
		uint32_t words[6] = { 0 };
		for (int wi = 0; wi < 6; wi++) {
			int64_t wo = (int64_t)off + (int64_t)(wi - 2) * 4;
			if (wo >= 0 && (uint64_t)wo + 4ULL <= sz) {
				memcpy(&words[wi], buf + wo, 4);
			}
		}
		printf("annibale-ipa: fwscan %s+%#x (va=%#x) [hal+10708]: w=%08x %08x [%08x] %08x %08x %08x\n",
		    seg_name, off, seg_vaddr + off,
		    words[0], words[1], words[2], words[3], words[4], words[5]);
		for (int wi = 0; wi < 6; wi++) {
			if (words[wi] >= seg_vaddr && words[wi] - seg_vaddr < sz) {
				uint32_t soff = words[wi] - seg_vaddr;
				uint32_t slen = (sz - soff > 80u) ? 80u : (sz - soff);
				char str[84];
				ipa_format_ascii(buf + soff, slen, str, sizeof(str));
				printf("annibale-ipa: fwscan   str@%#x: %s\n", words[wi], str);
			}
		}
		hits++;
	}
	return hits;
}

void
annibale_ipa_diag(void)
{
	if (ipa_cfg_va == 0) {
		ipa_cfg_va = ml_io_map(IPA_WRAPPER_PHYS + 0x00140000UL, 0x00040000UL);
	}
	if (ipa_gsi_va == 0) {
		ipa_gsi_va = ml_io_map(IPA_GSI_PHYS, 0x000fc000UL);
	}
	if (ipa_sram_va == 0) {
		ipa_sram_va = ml_io_map(IPA_SRAM_PHYS, IPA_SRAM_SIZE);
	}
	if (ipa_cfg_va == 0 || ipa_gsi_va == 0 || ipa_sram_va == 0) {
		printf("annibale-ipa: diag map failed cfg=%#lx gsi=%#lx sram=%#lx\n",
		    (unsigned long)ipa_cfg_va, (unsigned long)ipa_gsi_va, (unsigned long)ipa_sram_va);
		return;
	}

	printf("annibale-ipa: diag comp=%#x clkon=%#x route=%#x shmem=%#x proc_cntxt=%#x tx_cfg=%#x ee0_stts=%#x ee0_en=%#x\n",
	    ipa_rd32(ipa_cfg_va, 0x0048u),
	    ipa_rd32(ipa_cfg_va, 0x0050u),
	    ipa_rd32(ipa_cfg_va, 0x0054u),
	    ipa_rd32(ipa_cfg_va, 0x005cu),
	    ipa_rd32(ipa_cfg_va, 0x0478u),
	    ipa_rd32(ipa_cfg_va, 0x0488u),
	    ipa_rd32(ipa_cfg_va, 0xc008u),
	    ipa_rd32(ipa_cfg_va, 0xc00cu));

	printf("annibale-ipa: diag gsi_ee0 stts=%#x irq=(%#x,%#x,%#x) glob=%#x gsi_stts=%#x err=%#x scr=%#x\n",
	    ipa_rd32(ipa_gsi_va, 0x25000u),
	    ipa_rd32(ipa_gsi_va, 0x25080u),
	    ipa_rd32(ipa_gsi_va, 0x25090u),
	    ipa_rd32(ipa_gsi_va, 0x2509cu),
	    ipa_rd32(ipa_gsi_va, 0x25200u),
	    ipa_rd32(ipa_gsi_va, 0x2520cu),
	    ipa_rd32(ipa_gsi_va, 0x25240u),
	    ipa_rd32(ipa_gsi_va, 0x25400u));

	printf("annibale-ipa: diag state=(%#x,%#x,%#x,%#x,%#x,%#x,%#x) timers=%#x stat_b=(%#x,%#x,%#x,%#x)\n",
	    ipa_rd32(ipa_cfg_va, 0x0090u),
	    ipa_rd32(ipa_cfg_va, 0x00c0u),
	    ipa_rd32(ipa_cfg_va, 0x00c4u),
	    ipa_rd32(ipa_cfg_va, 0x00c8u),
	    ipa_rd32(ipa_cfg_va, 0x00ccu),
	    ipa_rd32(ipa_cfg_va, 0x00d4u),
	    ipa_rd32(ipa_cfg_va, 0x00d8u),
	    ipa_rd32(ipa_cfg_va, 0x04b4u),
	    ipa_rd32(ipa_cfg_va, 0x06d0u),
	    ipa_rd32(ipa_cfg_va, 0x06e0u),
	    ipa_rd32(ipa_cfg_va, 0x06f0u),
	    ipa_rd32(ipa_cfg_va, 0x0700u));

	printf("annibale-ipa: diag gsi_ch ev0=(%#x,%#x) ch12=(%#x,%#x) ch1=(%#x,%#x)\n",
	    ipa_rd32(ipa_gsi_va, 0x1c000u),
	    ipa_rd32(ipa_gsi_va, 0x1c010u),
	    ipa_rd32(ipa_gsi_va, 0x14600u),
	    ipa_rd32(ipa_gsi_va, 0x14610u),
	    ipa_rd32(ipa_gsi_va, 0x14080u),
	    ipa_rd32(ipa_gsi_va, 0x14090u));

	uint32_t sram_words = 0, sram_empty_words = 0, lines = 0;
	uint32_t grp_off[4] = { 0 }, grp_val[4] = { 0 };
	uint32_t grp_cnt = 0;
	for (uint32_t off = 0x1000u; off < 0x4ff0u; off += 4u) {
		uint32_t v = ipa_rd32(ipa_sram_va, off);
		if (v == 0u || v == IPA_MEM_CANARY_VAL) {
			continue;
		}
		if (v == 0x00010001u) {
			sram_empty_words++;
			continue;
		}
		sram_words++;
		grp_off[grp_cnt] = off;
		grp_val[grp_cnt] = v;
		grp_cnt++;
		if (grp_cnt == 4u) {
			if (lines < 64u) {
				printf("annibale-ipa: diag sram %#04x=%08x %#04x=%08x %#04x=%08x %#04x=%08x\n",
				    grp_off[0], grp_val[0], grp_off[1], grp_val[1],
				    grp_off[2], grp_val[2], grp_off[3], grp_val[3]);
				lines++;
			}
			grp_cnt = 0;
		}
	}
	if (grp_cnt > 0u && lines < 64u) {
		char line[128];
		size_t pos = 0;
		for (uint32_t i = 0; i < grp_cnt && pos + 20u < sizeof(line); i++) {
			int w = snprintf(line + pos, sizeof(line) - pos, "%s%#04x=%08x",
			    i ? " " : "", grp_off[i], grp_val[i]);
			if (w > 0) {
				pos += (size_t)w;
			}
		}
		printf("annibale-ipa: diag sram %s\n", line);
	}
	printf("annibale-ipa: diag sram_nonzero_words=%u empty_hdr_words=%u\n", sram_words, sram_empty_words);
}

void
annibale_ipa_fwscan(void)
{
	uint64_t mdt_sz = 0;
	bool mdt_free = false;
	uint8_t *mdt_buf = annibale_read_fw_file("modem.mdt", &mdt_sz, &mdt_free);
	if (mdt_buf == NULL || mdt_sz < 52u) {
		printf("annibale-ipa: fwscan modem.mdt read failed (buf=%p sz=%llu)\n",
		    (const void *)mdt_buf, mdt_sz);
		if (mdt_buf != NULL && mdt_free) {
			kfree_data(mdt_buf, mdt_sz);
		}
		return;
	}
	uint32_t phnum = (uint32_t)mdt_buf[44] | ((uint32_t)mdt_buf[45] << 8);
	if (memcmp(mdt_buf, "\177ELF\1", 5) != 0 || phnum < 2u || phnum > 128u ||
	    52ULL + (uint64_t)phnum * 32ULL > mdt_sz) {
		printf("annibale-ipa: fwscan modem.mdt bad ELF (phnum=%u sz=%llu)\n", phnum, mdt_sz);
		if (mdt_free) {
			kfree_data(mdt_buf, mdt_sz);
		}
		return;
	}

	printf("annibale-ipa: fwscan modem.mdt phnum=%u\n", phnum);
	uint32_t hal_vas[8] = { 0 };
	uint32_t hal_va_cnt = 0;
	uint32_t pair_hits = 0;

	for (uint32_t i = 0; i < phnum; i++) {
		struct ipa_elf32_phdr ph;
		memcpy(&ph, mdt_buf + 52u + i * 32u, sizeof(ph));
		if (ph.type != 1u || ph.filesz == 0u) {
			continue;
		}
		if (phnum <= 32u || ph.filesz >= 0x1000u) {
			printf("annibale-ipa: fwscan seg %02u: vaddr=%#x paddr=%#x filesz=%#x memsz=%#x flags=%#x\n",
			    i, ph.vaddr, ph.paddr, ph.filesz, ph.memsz, ph.flags);
		}
		if (ph.filesz > 0x04000000u) {
			printf("annibale-ipa: fwscan seg %02u: skip >64MiB (filesz=%#x)\n", i, ph.filesz);
			continue;
		}

		char seg_name[32];
		snprintf(seg_name, sizeof(seg_name), "modem.b%02u", i);
		vm_size_t alloc_sz = round_page((vm_size_t)ph.filesz);
		vm_offset_t kva = 0;
		if (kmem_alloc(kernel_map, &kva, alloc_sz, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
		    VM_KERN_MEMORY_BSD) != KERN_SUCCESS) {
			printf("annibale-ipa: fwscan %s kmem_alloc(%#lx) failed\n", seg_name, (unsigned long)alloc_sz);
			continue;
		}

		uint64_t seg_sz = 0;
		if (!annibale_ufs_fat16_fw_read(seg_name, &seg_sz, (volatile void *)kva, ph.filesz) ||
		    seg_sz != ph.filesz) {
			printf("annibale-ipa: fwscan %s read failed (sz=%llu exp=%u)\n", seg_name, seg_sz, ph.filesz);
			kmem_free(kernel_map, kva, alloc_sz);
			continue;
		}

		const uint8_t *buf = (const uint8_t *)kva;
		uint32_t hal_hits = 0, assert_hits = 0;
		for (uint32_t off = 0; off + 9u <= ph.filesz && hal_hits < 16u; off++) {
			if (buf[off] == 'i' && memcmp(buf + off, "ipa_hal.c", 9) == 0) {
				if (hal_va_cnt < 8u) {
					hal_vas[hal_va_cnt++] = ph.vaddr + off;
				}
				uint32_t s = (off > 120u) ? (off - 120u) : 0u;
				uint32_t e = (off + 9u + 120u < ph.filesz) ? (off + 9u + 120u) : ph.filesz;
				char snip[256];
				ipa_format_ascii(buf + s, e - s, snip, sizeof(snip));
				printf("annibale-ipa: fwscan %s+%#x (va=%#x) [ipa_hal.c]: %s\n",
				    seg_name, off, ph.vaddr + off, snip);
				hal_hits++;
			}
		}
		for (uint32_t off = 0; off + 10u <= ph.filesz && assert_hits < 8u; off++) {
			if (buf[off] == 'I' && memcmp(buf + off, "IPA Assert", 10) == 0) {
				uint32_t s = (off > 96u) ? (off - 96u) : 0u;
				uint32_t e = (off + 10u + 96u < ph.filesz) ? (off + 10u + 96u) : ph.filesz;
				char snip[216];
				ipa_format_ascii(buf + s, e - s, snip, sizeof(snip));
				printf("annibale-ipa: fwscan %s+%#x (va=%#x) [IPA Assert]: %s\n",
				    seg_name, off, ph.vaddr + off, snip);
				assert_hits++;
			}
		}
		if (hal_va_cnt > 0u && pair_hits < 8u) {
			pair_hits += ipa_scan_hal_pair(buf, ph.filesz, ph.vaddr, seg_name,
			    hal_vas, hal_va_cnt, 8u - pair_hits);
		}

		kmem_free(kernel_map, kva, alloc_sz);
	}

	if (hal_va_cnt > 0u && pair_hits == 0u) {
		for (uint32_t i = 0; i < phnum && pair_hits < 8u; i++) {
			struct ipa_elf32_phdr ph;
			memcpy(&ph, mdt_buf + 52u + i * 32u, sizeof(ph));
			if (ph.type != 1u || ph.filesz == 0u || ph.filesz > 0x01000000u) {
				continue;
			}
			char seg_name[32];
			snprintf(seg_name, sizeof(seg_name), "modem.b%02u", i);
			vm_size_t alloc_sz = round_page((vm_size_t)ph.filesz);
			vm_offset_t kva = 0;
			if (kmem_alloc(kernel_map, &kva, alloc_sz, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
			    VM_KERN_MEMORY_BSD) != KERN_SUCCESS) {
				continue;
			}
			uint64_t seg_sz = 0;
			if (annibale_ufs_fat16_fw_read(seg_name, &seg_sz, (volatile void *)kva, ph.filesz) &&
			    seg_sz == ph.filesz) {
				pair_hits += ipa_scan_hal_pair((const uint8_t *)kva, ph.filesz, ph.vaddr,
				    seg_name, hal_vas, hal_va_cnt, 8u - pair_hits);
			}
			kmem_free(kernel_map, kva, alloc_sz);
		}
	}

	if (mdt_free) {
		kfree_data(mdt_buf, mdt_sz);
	}
	printf("annibale-ipa: fwscan done (hal_va_cnt=%u pair_hits=%u)\n", hal_va_cnt, pair_hits);
}

static void
ipa_peripheral_stats_init(volatile uint8_t *va)
{
	static const uint32_t ids[12] = { 0u, 1u, 2u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 17u, 19u };

	*(volatile uint16_t *)(va + 0x04u) = 12u;
	for (unsigned i = 0; i < 11u; i++) {
		*(volatile uint64_t *)(va + 0x08u + i * 8u) = (0x00040000ULL | (uint64_t)ids[i]);
	}
	*(volatile uint32_t *)(va + 0x60u) = (0x00040000u | ids[11]);
	*(volatile uint16_t *)(va + 0x64u) = 0u;
	*(volatile uint16_t *)(va + 0x66u) = 0u;
	__builtin_arm_dsb(0xf);
	printf("annibale-ipa: periph_stats_init cnt=%u e0=%#x e11=%#x\n",
	    *(volatile uint16_t *)(va + 0x04u),
	    *(volatile uint32_t *)(va + 0x08u),
	    *(volatile uint32_t *)(va + 0x60u));
}

void
annibale_ipa_test_smem(void)
{
	volatile void *va = NULL;
	uint64_t pa = annibale_modem_smem_alloc_va(IPA_Q6_SMEM_ITEM, IPA_Q6_SMEM_SIZE, &va);
	if (pa != 0ULL && va != NULL) {
		ipa_peripheral_stats_init((volatile uint8_t *)va);
	}
	printf("annibale-ipa: test_smem 0x1f1 sz=0xd800 pa=%#llx va=%p\n", pa, va);
}

static void
ipa_qmi_start_impl(uint32_t smem_flags)
{
	uint32_t mnode = 0, mport = 0;
	uint8_t tlvs[256], pkt[300];
	size_t off = 0, n;
	uint64_t smem_pa = 0ULL;
	volatile void *smem_va = NULL;

	ipa_hw_setup();

	if (ipa_qmi_srv_port == NULL) {
		ipa_qmi_srv_port = annibale_qrtr.open(ipa_qmi_srv_rx, NULL, NULL);
		if (ipa_qmi_srv_port != NULL) {
			int perr = annibale_qrtr_publish(ipa_qmi_srv_port, IPA_QMI_SVC_ID,
			    IPA_QMI_HOST_VER, IPA_QMI_HOST_INST);
			printf("annibale-ipa: published QMI_IPA host server (svc=0x31 v=1 inst=1) err=%d\n", perr);
		}
	}
	if (ipa_qmi_cli_port == NULL) {
		ipa_qmi_cli_port = annibale_qrtr.open(ipa_qmi_cli_rx, NULL, NULL);
	}
	if (ipa_qmi_cli_port == NULL) {
		printf("annibale-ipa: QMI_IPA cli_port open failed\n");
		return;
	}
	if (!annibale_qrtr_server_find(IPA_QMI_SVC_ID, &mnode, &mport)) {
		printf("annibale-ipa: QMI_IPA modem server (0x31) not found on QRTR\n");
		return;
	}

	if ((smem_flags & 1u) != 0u) {
		smem_pa = annibale_modem_smem_alloc_va(IPA_Q6_SMEM_ITEM, IPA_Q6_SMEM_SIZE, &smem_va);
		if (smem_pa != 0ULL && smem_va != NULL) {
			ipa_peripheral_stats_init((volatile uint8_t *)smem_va);
		}
		printf("annibale-ipa: SMEM 0x1f1 sz=0xd800 pa=%#llx\n", smem_pa);
	} else if ((smem_flags & 8u) != 0u) {
		smem_pa = annibale_modem_smem_alloc_va(IPA_Q6_SMEM_ITEM, IPA_Q6_SMEM_ALLOC_SIZE, &smem_va);
		if (smem_pa != 0ULL && smem_va != NULL) {
			ipa_peripheral_stats_init((volatile uint8_t *)smem_va);
		}
		printf("annibale-ipa: SMEM 0x1f1 sz=0xe000 pa=%#llx\n", smem_pa);
	}

	off += ipa_tlv_u32(tlvs + off, 0x10u, 1u);               /* MSM_ANDROID */
	off += ipa_tlv_pair32(tlvs + off, 0x11u, 0x1708u, 0x1947u); /* MODEM_HEADER */
	off += ipa_tlv_pair32(tlvs + off, 0x12u, 0x1528u, 10u);  /* V4_ROUTE */
	off += ipa_tlv_pair32(tlvs + off, 0x13u, 0x1668u, 10u);  /* V6_ROUTE */
	off += ipa_tlv_u32(tlvs + off, 0x14u, 0x1308u);          /* V4_FILTER */
	off += ipa_tlv_u32(tlvs + off, 0x15u, 0x1408u);          /* V6_FILTER */
	off += ipa_tlv_pair32(tlvs + off, 0x16u, 0x3938u, 0x0d48u); /* MODEM_MEM */
	bool uc_loaded = (ipa_sram_va != 0 && (ipa_rd32(ipa_sram_va, 0x100cu) & 0xffu) == 1u) ||
	    (ipa_cfg_va != 0 && (ipa_rd32(ipa_cfg_va, 0x0000c008u) & (1u << 3)) != 0u);
	off += ipa_tlv_u32(tlvs + off, 0x17u, 24u);              /* APPS_WAN_CONS (GSI chan 1) */
	if (uc_loaded) {
		off += ipa_tlv_u8(tlvs + off, 0x18u, 1u);         /* is_uc_loaded */
	}
	off += ipa_tlv_pair32(tlvs + off, 0x19u, 0x1b40u, 0x265fu); /* MODEM_PROC_CTX */
	off += ipa_tlv_pair32(tlvs + off, 0x1bu, 0x1488u, 10u);  /* V4_HASH_ROUTE */
	off += ipa_tlv_pair32(tlvs + off, 0x1cu, 0x15c8u, 10u);  /* V6_HASH_ROUTE */
	off += ipa_tlv_u32(tlvs + off, 0x1du, 0x1288u);          /* V4_HASH_FILTER */
	off += ipa_tlv_u32(tlvs + off, 0x1eu, 0x1388u);          /* V6_HASH_FILTER */
	off += ipa_tlv_u32(tlvs + off, 0x1fu, 0x2868u);          /* STATS_QUOTA_MODEM base */
	off += ipa_tlv_u32(tlvs + off, 0x20u, 0x0060u);          /* STATS_QUOTA_MODEM size */
	off += ipa_tlv_u32(tlvs + off, 0x21u, 0x3910u);          /* STATS_DROP base */
	off += ipa_tlv_u32(tlvs + off, 0x22u, 0x0020u);          /* STATS_DROP size */
	off += ipa_tlv_hw_flt_stats(tlvs + off, 0x23u, 0x2cd0u, 0x0440u, 0x80u, 0xc3u);
	if ((smem_flags & (1u | 4u | 8u)) != 0u) {
		off += ipa_tlv_pair32(tlvs + off, 0x24u, 0u, IPA_Q6_SMEM_SIZE);
	}
	if ((smem_flags & (2u | 8u)) != 0u && smem_pa != 0ULL) {
		off += ipa_tlv_pair32(tlvs + off, 0x25u, (uint32_t)smem_pa, IPA_PERIPH_STATS_SIZE);
	}

	if (++ipa_qmi_next_txn == 0) {
		ipa_qmi_next_txn = 1u;
	}
	n = annibale_qmi_encode_msg(pkt, sizeof(pkt), 0x00u, ipa_qmi_next_txn,
	    IPA_QMI_INIT_DRIVER, tlvs, (uint16_t)off);
	printf("annibale-ipa: sending INIT_DRIVER off=%zu smem_flags=%#x uc_loaded=%d\n",
	    off, smem_flags, uc_loaded ? 1 : 0);
	int serr = annibale_qrtr.send(ipa_qmi_cli_port, mnode, mport, pkt, n);
	printf("annibale-ipa: sent QMI_IPA INIT_DRIVER to %u:%u len=%zu err=%d\n",
	    mnode, mport, n, serr);
}

void
annibale_ipa_qmi_start(void)
{
	ipa_qmi_start_impl(3u);
}

void
annibale_ipa_qmi_start_tlv24(void)
{
	ipa_qmi_start_impl(1u);
}

void
annibale_ipa_qmi_start_nosmem(void)
{
	ipa_qmi_start_impl(0u);
}

void
annibale_ipa_qmi_start_noalloc(void)
{
	ipa_qmi_start_impl(4u);
}

void
annibale_ipa_qmi_start_e000(void)
{
	ipa_qmi_start_impl(8u);
}

bool
annibale_ipa_is_qmi_ready(void)
{
	return ipa_qmi_modem_ready && ipa_qmi_ind_sent && gsi_data_ready;
}

uint32_t ipa_rx_event;
static bool ipa_rx_thread_started;

int
annibale_ipa_rtp_active(void)
{
	uint64_t last = __atomic_load_n(&pdp1_rtp_last_seen_abs, __ATOMIC_ACQUIRE);
	uint64_t now_abs;
	uint64_t elapsed_ns = 0ULL;

	if (last == 0ULL) {
		return 0;
	}
	now_abs = mach_absolute_time();
	if (now_abs <= last) {
		return 1;
	}
	absolutetime_to_nanoseconds(now_abs - last, &elapsed_ns);
	return (elapsed_ns < 3000ULL * NSEC_PER_MSEC) ? 1 : 0;
}

static void
annibale_ipa_rx_thread(__unused void *arg, __unused wait_result_t wres)
{
	printf("annibale-ipa: dedicated RX thread active (annibale-ipa-rx)\n");
	uint32_t burst = 0u;
	for (;;) {
		bool busy = ipa_gsi_poll_rx();
		if (pdp1_rtp_rx.rx_pkts > 0u && pdp1_rtp_rx.last_rx_abs != 0ULL) {
			uint64_t now_abs = mach_absolute_time();
			if (now_abs >= pdp1_rtp_rx.last_rx_abs) {
				uint64_t idle_ns = 0ULL;
				absolutetime_to_nanoseconds(now_abs - pdp1_rtp_rx.last_rx_abs, &idle_ns);
				if (idle_ns >= 2ULL * NSEC_PER_SEC) {
					ipa_pdp1_rtp_flush_and_reset();
				}
			}
		}
		if (busy && burst < 4u) {
			burst++;
			continue;
		}
		burst = 0u;
		bool in_call = (annibale_bb_in_call() != 0 || annibale_ipa_rtp_active() != 0);
		uint32_t wait_us = (in_call || annibale_ipa_fast_poll()) ? 500u : 5000u;
		uint64_t deadline = 0ULL;
		clock_interval_to_deadline(wait_us, NSEC_PER_USEC, &deadline);
		assert_wait_deadline((event_t)&ipa_rx_event, THREAD_UNINT, deadline);
		thread_block(THREAD_CONTINUE_NULL);
	}
}

bool
annibale_ipa_auto_tick(void)
{
	static bool ipa_auto_started = false;

	if (!ipa_auto_started) {
		uint32_t mnode = 0, mport = 0;
		if (annibale_qrtr_server_find(IPA_QMI_SVC_ID, &mnode, &mport)) {
			ipa_auto_started = true;
			printf("annibale-ipa: auto bringup starting (mpss 0x31 at %u:%u)\n", mnode, mport);
			if (!ipa_fw_booted) {
				annibale_ipa_fw_boot();
			}
			if (ipa_fw_booted) {
				annibale_ipa_gsi_ev();
				annibale_ipa_gsi_ch();
				annibale_ipa_gsi_cmds();
				annibale_ipa_qmi_start_e000();
				annibale_ipa_set_tx_handler(ipa_gsi_tx_qmap, QMAP_DEFAULT_MUX_ID);
				printf("annibale-ipa: auto bringup complete (data_ready=%d)\n",
				    gsi_data_ready ? 1 : 0);
			}
		}
	}
	if (gsi_data_ready && !ipa_rx_thread_started) {
		thread_t th = THREAD_NULL;
		if (kernel_thread_start(annibale_ipa_rx_thread, NULL, &th) == KERN_SUCCESS) {
			ipa_rx_thread_started = true;
			thread_set_thread_name(th, "annibale-ipa-rx");
			thread_deallocate(th);
		}
	}
	if (gsi_data_ready && !ipa_rx_thread_started) {
		return ipa_gsi_poll_rx();
	}
	return false;
}

bool
annibale_ipa_fast_poll(void)
{
	uint32_t t = __atomic_load_n(&ipa_fast_ticks, __ATOMIC_ACQUIRE);
	if (t > 0u) {
		__atomic_compare_exchange_n(&ipa_fast_ticks, &t, t - 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
		return true;
	}
	return false;
}

void
annibale_ipa_set_p2_dma(void)
{
	if (ipa_cfg_va == 0) {
		return;
	}
	ipa_wr32(ipa_cfg_va, 0x1010u + 0x80u * 2u, 0u);
	ipa_wr32(ipa_cfg_va, 0x1014u + 0x80u * 2u, 0u);
	ipa_wr32(ipa_cfg_va, 0x1018u + 0x80u * 2u, 0u);
	ipa_wr32(ipa_cfg_va, 0x1020u + 0x80u * 2u, (22u << 4) | 3u);
	printf("annibale-ipa: p2 switched to DMA dst=22 (mode=%#x)\n",
	    ipa_rd32(ipa_cfg_va, 0x1020u + 0x80u * 2u));
}

void
annibale_ipa_set_p2_cfg(uint32_t preset)
{
	if (ipa_cfg_va == 0) {
		return;
	}
	if (preset == 0u) {
		ipa_wr32(ipa_cfg_va, 0x1010u + 0x80u * 2u, 0x00280044u);
		ipa_wr32(ipa_cfg_va, 0x1014u + 0x80u * 2u, 0x00000803u);
		ipa_wr32(ipa_cfg_va, 0x1024u + 0x80u * 2u, 0x0000001au);
		ipa_wr32(ipa_cfg_va, 0x1020u + 0x80u * 2u, 0u);
		ipa_wr32(ipa_cfg_va, 0x103cu + 0x80u * 2u, 4u);
	} else if (preset == 1u) {
		ipa_wr32(ipa_cfg_va, 0x1010u + 0x80u * 2u, 0x00000044u);
		ipa_wr32(ipa_cfg_va, 0x1014u + 0x80u * 2u, 0x00000001u);
		ipa_wr32(ipa_cfg_va, 0x1024u + 0x80u * 2u, 0u);
		ipa_wr32(ipa_cfg_va, 0x1020u + 0x80u * 2u, 0u);
		ipa_wr32(ipa_cfg_va, 0x103cu + 0x80u * 2u, 4u);
	} else if (preset == 2u) {
		uint32_t route = ipa_rd32(ipa_cfg_va, 0x0054u);
		route |= (1u << 27); /* ROUTE_DEF_RETAIN_HDR */
		ipa_wr32(ipa_cfg_va, 0x0054u, route);
	}
	__builtin_arm_dsb(0xf);
	printf("annibale-ipa: p2_cfg preset=%u seq=%#x hdr=%#x hdre=%#x aggr=%#x mode=%#x route=%#x\n",
	    preset,
	    ipa_rd32(ipa_cfg_va, 0x103cu + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1010u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1014u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1024u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x1020u + 0x80u * 2u),
	    ipa_rd32(ipa_cfg_va, 0x0054u));
}

static uint16_t
ipa_inet_csum(const uint8_t *buf, size_t len)
{
	uint32_t sum = 0;
	for (size_t i = 0; i + 1u < len; i += 2u) {
		sum += ((uint32_t)buf[i] << 8) | buf[i + 1u];
	}
	if ((len & 1u) != 0u) {
		sum += (uint32_t)buf[len - 1u] << 8;
	}
	while ((sum >> 16) != 0u) {
		sum = (sum & 0xffffu) + (sum >> 16);
	}
	return (uint16_t)(~sum & 0xffffu);
}

void
annibale_ipa_tx_icmp(void)
{
	static uint16_t icmp_seq = 0;
	uint8_t pkt[40];
	uint32_t src_ip;

	lck_mtx_lock(&ipa_lock);
	src_ip = ipa_state.ipv4_addr;
	uint8_t mux = ipa_mux_id;
	lck_mtx_unlock(&ipa_lock);

	if (src_ip == 0u || !gsi_data_ready) {
		printf("annibale-ipa: tx_icmp skipped (ip=%#x ready=%d)\n",
		    src_ip, gsi_data_ready ? 1 : 0);
		return;
	}

	uint16_t seq = ++icmp_seq;
	memset(pkt, 0, sizeof(pkt));
	/* 4-byte QMAP header: pad=0, mux=ipa_mux_id, payload=36 (0x0024) */
	pkt[0] = 0x00u;
	pkt[1] = mux;
	pkt[2] = 0x00u;
	pkt[3] = 0x24u;

	/* 20-byte IPv4 header */
	uint8_t *ip = pkt + 4;
	ip[0] = 0x45u;
	ip[1] = 0x00u;
	ip[2] = 0x00u;
	ip[3] = 0x24u;
	ip[4] = (uint8_t)(seq >> 8);
	ip[5] = (uint8_t)(seq & 0xffu);
	ip[6] = 0x40u;
	ip[7] = 0x00u;
	ip[8] = 64u;
	ip[9] = 1u; /* ICMP */
	ip[12] = (uint8_t)((src_ip >> 24) & 0xffu);
	ip[13] = (uint8_t)((src_ip >> 16) & 0xffu);
	ip[14] = (uint8_t)((src_ip >> 8) & 0xffu);
	ip[15] = (uint8_t)(src_ip & 0xffu);
	ip[16] = 223u;
	ip[17] = 5u;
	ip[18] = 5u;
	ip[19] = 5u;
	uint16_t ip_csum = ipa_inet_csum(ip, 20u);
	ip[10] = (uint8_t)(ip_csum >> 8);
	ip[11] = (uint8_t)(ip_csum & 0xffu);

	/* 16-byte ICMP Echo Request */
	uint8_t *icmp = ip + 20;
	icmp[0] = 8u;
	icmp[1] = 0u;
	icmp[4] = 0x12u;
	icmp[5] = 0x34u;
	icmp[6] = (uint8_t)(seq >> 8);
	icmp[7] = (uint8_t)(seq & 0xffu);
	memcpy(icmp + 8, "ANNIBALE", 8u);
	uint16_t icmp_csum = ipa_inet_csum(icmp, 16u);
	icmp[2] = (uint8_t)(icmp_csum >> 8);
	icmp[3] = (uint8_t)(icmp_csum & 0xffu);

	int rc = ipa_gsi_tx_qmap(pkt, sizeof(pkt));
	printf("annibale-ipa: tx_icmp seq=%u src=%u.%u.%u.%u dst=223.5.5.5 rc=%d\n",
	    seq, ip[12], ip[13], ip[14], ip[15], rc);
}
