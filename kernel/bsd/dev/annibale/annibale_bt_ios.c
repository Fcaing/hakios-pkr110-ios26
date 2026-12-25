/*
 * Bluetooth for iOS 26 (boot-arg bt=4): the Skywalk kernel-pipe nexus and kernel control socket
 * com.apple.uart.sk.bluetooth, the character devices /dev/uart.bluetooth, /dev/cu.bluetooth and
 * /dev/bt_h4, the readiness sysctl kern.annibale.bt_ready, and the H4 pump over SE14.
 *
 * bluetoothd's POSIX H4 transport looks up the IOKit service "bluetooth" (AnnibaleBT.cpp) for its
 * BSD Name and 6-byte local-mac-address, connects the kernel control socket com.apple.uart.sk.bluetooth,
 * reads the 16-byte Skywalk nexus UUID from socket option 0x5412, and opens a Skywalk channel on that
 * nexus. Both the control socket connect and /dev/uart.bluetooth open wait up to 40 s for the kernel's
 * WCN7850 firmware download and HCI Reset (annibale_bt_hci.c) to finish before serving H4 packets.
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <skywalk/os_skywalk_private.h>
#include <skywalk/nexus/kpipe/nx_kernel_pipe.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/systm.h>
#include <sys/ttycom.h>
#include <sys/uio.h>
#include <sys/vnode.h>

#include <os/atomic_private.h>
#include "annibale_bt_private.h"

extern void AnnibaleBTStart(const char *bsdname, const uint8_t *address);
extern void AnnibaleBTSetAddress(const uint8_t *address);

SYSCTL_DECL(_kern_annibale);

#define BT_RING                 (128u << 10)
#define BT_H4_MAX_FRAME         2060u
#define IBS_WAKE_ACK            0xfc
#define IBS_WAKE_IND            0xfd
#define IBS_SLEEP_IND           0xfe

static uint8_t *bt_ring;
static uint32_t bt_ring_in, bt_ring_out, bt_rx_lost;
static lck_mtx_t *bt_ring_lock;
static lck_mtx_t *bt_tx_lock;   /* lock order: bt_tx_lock -> bt_ring_lock */
static struct selinfo bt_sel;
static int bt_serving;
static int bt_ended;                    /* the bring-up thread finished without serving: nothing will come */
static bool bt_ibs_asleep;
static volatile uint32_t bt_irq_event;

/* Whole-frame H4 RX staging buffer (protected by bt_ring_lock). */
static uint8_t bt_stage[BT_H4_MAX_FRAME];
static uint32_t bt_stage_len, bt_stage_need;

/* Diagnostic state and transport counters. */
static uint32_t bt_diag_peach, bt_diag_peri, bt_diag_piece;
static uint32_t bt_ev_rx, bt_acl_rx, bt_sco_rx, bt_iso_rx;
static uint32_t bt_adv_rx, bt_refused_rx, bt_h4_drops, bt_vsc_total;
static uint32_t bt_cmd_tx, bt_acl_tx, bt_sco_tx, bt_iso_tx, bt_tx_err;

/* Stateful H4 TX framer state (protected by bt_tx_lock). */
static uint8_t bt_tx_type;
static uint8_t bt_tx_cmd[264];
static uint32_t bt_tx_cmd_len, bt_tx_cmd_need;
static uint8_t bt_tx_hdr[5];
static uint32_t bt_tx_hdr_len, bt_tx_hdr_need, bt_tx_rem;

static void
bt_tx_reset(void)
{
	if (bt_tx_lock == NULL) {
		return;
	}
	lck_mtx_lock(bt_tx_lock);
	bt_tx_type = 0;
	bt_tx_cmd_len = 0;
	bt_tx_cmd_need = 0;
	bt_tx_hdr_len = 0;
	bt_tx_hdr_need = 0;
	bt_tx_rem = 0;
	lck_mtx_unlock(bt_tx_lock);
}

SYSCTL_INT(_kern_annibale, OID_AUTO, bt_ready, CTLFLAG_RD | CTLFLAG_LOCKED, &bt_serving, 0,
    "whether the WCN7850/QCC2072 Bluetooth firmware and reset are ready");
SYSCTL_INT(_kern_annibale, OID_AUTO, bt_ended, CTLFLAG_RD | CTLFLAG_LOCKED, &bt_ended, 0,
    "whether Bluetooth bring-up ended without serving");

void
annibale_bt_ios_set_diag(uint32_t is_peach, uint32_t peri_ok, uint32_t piece)
{
	__atomic_store_n(&bt_diag_peach, is_peach, __ATOMIC_RELEASE);
	__atomic_store_n(&bt_diag_peri, peri_ok, __ATOMIC_RELEASE);
	__atomic_store_n(&bt_diag_piece, piece, __ATOMIC_RELEASE);
}

static uint32_t
bt_ring_used(void)
{
	return bt_ring_in - bt_ring_out;
}

#include "annibale_bt_hci_adapt.inc"

static int
bt_stats_sysctl(struct sysctl_oid *oidp __unused, void *arg1 __unused, int arg2 __unused, struct sysctl_req *req)
{
	char buf[512];
	uint32_t ring_used = 0, st_len = 0, st_need = 0;
	uint32_t geni_st = 0, rx_fifo = 0, s_irq = 0;

	if (bt_ring_lock != NULL) {
		lck_mtx_lock(bt_ring_lock);
		ring_used = bt_ring_used();
		st_len = bt_stage_len;
		st_need = bt_stage_need;
		lck_mtx_unlock(bt_ring_lock);
	}
	annibale_bt_uart_diag(&geni_st, &rx_fifo, &s_irq);
	snprintf(buf, sizeof(buf),
	    "ready=%d ended=%d peach=%u peri=%u piece=%u baud=%u ovr=%u rx_lost=%u h4_drop=%u "
	    "ev=%u acl_rx=%u sco_rx=%u iso_rx=%u adv=%u ref=%u vsc=%u cmd_tx=%u acl_tx=%u sco_tx=%u iso_tx=%u ring=%u "
	    "st_len=%u st_need=%u tx_err=%u geni=%#x rxf=%#x sirq=%#x",
	    __atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&bt_ended, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&bt_diag_peach, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&bt_diag_peri, __ATOMIC_ACQUIRE),
	    __atomic_load_n(&bt_diag_piece, __ATOMIC_ACQUIRE),
	    annibale_bt_uart_get_baud(),
	    annibale_bt_uart_get_overruns(),
	    __atomic_load_n(&bt_rx_lost, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_h4_drops, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_ev_rx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_acl_rx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_sco_rx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_iso_rx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_adv_rx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_refused_rx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_vsc_total, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_cmd_tx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_acl_tx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_sco_tx, __ATOMIC_RELAXED),
	    __atomic_load_n(&bt_iso_tx, __ATOMIC_RELAXED),
	    ring_used, st_len, st_need,
	    __atomic_load_n(&bt_tx_err, __ATOMIC_RELAXED),
	    geni_st, rx_fifo, s_irq);
	return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}

SYSCTL_PROC(_kern_annibale, OID_AUTO, bt_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, bt_stats_sysctl, "A", "Bluetooth transport diagnostics");

static void
ms(uint32_t n)
{
	delay_for_interval(n, NSEC_PER_MSEC);
}

/* Copy a whole H4 frame into bt_ring under bt_ring_lock. */
static bool
bt_ring_put_frame(const uint8_t *data, uint32_t len)
{
	uint32_t pos, first;

	if (len == 0) {
		return true;
	}
	if (BT_RING - bt_ring_used() < len) {
		return false;
	}
	pos = bt_ring_in % BT_RING;
	first = MIN(len, BT_RING - pos);
	memcpy(bt_ring + pos, data, first);
	if (len > first) {
		memcpy(bt_ring, data + first, len - first);
	}
	bt_ring_in += len;
	return true;
}

/*
 * Insert a locally synthesized HCI event reply into bt_ring under bt_ring_lock.
 * Because wire bytes are staged in bt_stage until complete, replies never splice inside an ACL/event frame.
 */
static void
bt_insert_reply(const uint8_t *ev, uint32_t len)
{
	if (!bt_ring_put_frame(ev, len)) {
		os_atomic_add(&bt_rx_lost, len, relaxed);
	}
}

static uint32_t
bt_ring_peek(uint8_t *p, uint32_t most)
{
	uint32_t n = MIN(most, bt_ring_used());
	uint32_t pos = bt_ring_out % BT_RING;
	uint32_t first = MIN(n, BT_RING - pos);

	if (n != 0) {
		memcpy(p, bt_ring + pos, first);
		if (n > first) {
			memcpy(p + first, bt_ring, n - first);
		}
	}
	return n;
}

/*
 * Inspect, optionally patch, account, and commit one complete H4 wire frame from bt_stage into bt_ring.
 * Caller holds bt_ring_lock.
 */
static bool
bt_finish_wire_frame(uint8_t *frame, uint32_t len)
{
	static uint32_t said_refused, said_adv, said_acl, patched_cmds;

	if (len == 0) {
		return true;
	}
	if (BT_RING - bt_ring_used() < len) {
		return false;
	}
	if (frame[0] == 0x04) {
		os_atomic_inc(&bt_ev_rx, relaxed);
		(void)bt_hci_adapt_event(&bt_hci_adapt, frame, len);
		/*
		 * Patch Read Local Supported Commands (04 0e 44 01 02 10 00, then 64 octets):
		 * set bits 2 and 3 of octet 18 (Read/Write Default Erroneous Data Reporting), which
		 * bluetoothd requires ("status 628") and bt_answer_vendor answers locally.
		 */
		if (len >= 26 && frame[1] == 0x0e && frame[2] == 0x44 && frame[3] == 0x01 &&
		    frame[4] == 0x02 && frame[5] == 0x10 && frame[6] == 0x00) {
			frame[25] |= 0x0c;
			if (!patched_cmds) {
				patched_cmds = 1;
				bt_say("bt: supported commands: octet 18 now %#x (erroneous data reporting answered here)\n",
				    frame[25]);
			}
		} else if (len >= 7 && frame[1] == 0x0e && frame[6] != 0) {
			os_atomic_inc(&bt_refused_rx, relaxed);
			if (said_refused < 40) {
				said_refused++;
				bt_say("bt: the chip refuses command %#06x: status %#x\n",
				    frame[4] | (frame[5] << 8), frame[6]);
			}
		} else if (len >= 7 && frame[1] == 0x0f && frame[3] != 0) {
			os_atomic_inc(&bt_refused_rx, relaxed);
			if (said_refused < 40) {
				said_refused++;
				bt_say("bt: the chip refuses command %#06x (status event): %#x\n",
				    frame[5] | (frame[6] << 8), frame[3]);
			}
		} else if (len >= 12 && frame[1] == 0x3e && frame[3] == 0x02) {
			os_atomic_inc(&bt_adv_rx, relaxed);
			if (said_adv < 8) {
				said_adv++;
				bt_say("bt: LE advertising report to bluetoothd (%02x:%02x:%02x:xx:xx:xx, %u bytes)\n",
				    frame[11], frame[10], frame[9], frame[2]);
			}
		} else if (len >= 6 && frame[1] == 0x3e && (frame[3] == 0x01 || frame[3] == 0x0a)) {
			bt_say("bt: LE connection established with peripheral (subevent %#x, handle %#x)\n",
			    frame[3], frame[4] | (frame[5] << 8));
		}
	} else if (frame[0] == 0x02) {
		os_atomic_inc(&bt_acl_rx, relaxed);
		if (len >= 5 && said_acl++ < 20) {
			bt_say("bt: ACL data packet (handle %#x, length %u)\n",
			    (frame[1] | (frame[2] << 8)) & 0x0fff, frame[3] | (frame[4] << 8));
		}
	} else if (frame[0] == 0x03) {
		os_atomic_inc(&bt_sco_rx, relaxed);
	} else if (frame[0] == 0x05) {
		os_atomic_inc(&bt_iso_rx, relaxed);
	}
	return bt_ring_put_frame(frame, len);
}

/*
 * Move bytes from SE14's receive buffer into bt_stage / bt_ring under bt_ring_lock, tracking H4 packet
 * boundaries (Event 0x04, ACL 0x02, SCO 0x03, ISO 0x05) so Qualcomm IBS indicators (0xfc/0xfd/0xfe) and
 * local vendor replies never corrupt bluetoothd's H4 stream. If bt_ring is full, stop draining UART so
 * hardware RTS backpressures the controller cleanly.
 */
static void
bt_ring_fill(void)
{
	static uint32_t ibs_said;
	uint32_t have = 0, consumed = 0;
	const uint8_t *rx;
	bool send_wake_ack = false;

	/* Flush a previously completed frame awaiting ring space first. */
	if (bt_stage_len != 0 && bt_stage_len == bt_stage_need) {
		if (!bt_finish_wire_frame(bt_stage, bt_stage_len)) {
			return;
		}
		bt_stage_len = 0;
		bt_stage_need = 0;
	}

	(void)annibale_bt_uart_poll();
	rx = annibale_bt_uart_rx(&have);
	while (consumed < have) {
		uint8_t b = rx[consumed];

		if (bt_stage_len == 0) {
			if (b == IBS_WAKE_IND) {
				bt_ibs_asleep = false;
				send_wake_ack = true;
				if (ibs_said++ < 8) {
					bt_say("bt: chip sent IBS wake (0xfd); replying 0xfc\n");
				}
				consumed++;
				continue;
			}
			if (b == IBS_SLEEP_IND) {
				bt_ibs_asleep = true;
				if (ibs_said++ < 8) {
					bt_say("bt: chip sent IBS sleep (0xfe)\n");
				}
				consumed++;
				continue;
			}
			if (b == IBS_WAKE_ACK) {
				bt_ibs_asleep = false;
				consumed++;
				continue;
			}
			if (b == 0x04 || b == 0x02 || b == 0x03 || b == 0x05) {
				bt_stage[0] = b;
				bt_stage_len = 1;
				bt_stage_need = (b == 0x04) ? 3u : ((b == 0x03) ? 4u : 5u);
				consumed++;
				continue;
			}
			os_atomic_inc(&bt_h4_drops, relaxed);
			if (ibs_said++ < 8) {
				bt_say("bt: dropped non-H4 byte %#04x at packet boundary\n", b);
			}
			consumed++;
			continue;
		}

		if (bt_stage_len < BT_H4_MAX_FRAME) {
			bt_stage[bt_stage_len] = b;
		}
		bt_stage_len++;
		if (bt_stage[0] == 0x04 && bt_stage_len == 3) {
			bt_stage_need = 3u + bt_stage[2];
		} else if (bt_stage[0] == 0x02 && bt_stage_len == 5) {
			bt_stage_need = 5u + (bt_stage[3] | ((uint32_t)bt_stage[4] << 8));
		} else if (bt_stage[0] == 0x03 && bt_stage_len == 4) {
			bt_stage_need = 4u + bt_stage[3];
		} else if (bt_stage[0] == 0x05 && bt_stage_len == 5) {
			bt_stage_need = 5u + (bt_stage[3] | (((uint32_t)bt_stage[4] & 0x3fu) << 8));
		}

		if (bt_stage_need > BT_H4_MAX_FRAME) {
			os_atomic_inc(&bt_h4_drops, relaxed);
			bt_stage_len = 0;
			bt_stage_need = 0;
			consumed++;
			continue;
		}
		if (bt_stage_len >= bt_stage_need) {
			consumed++;
			if (bt_stage_len > BT_H4_MAX_FRAME) {
				os_atomic_inc(&bt_h4_drops, relaxed);
				bt_stage_len = 0;
				bt_stage_need = 0;
				continue;
			}
			if (BT_RING - bt_ring_used() < bt_stage_len) {
				/* Keep the complete frame in bt_stage until the reader frees ring space. */
				break;
			}
			(void)bt_finish_wire_frame(bt_stage, bt_stage_len);
			bt_stage_len = 0;
			bt_stage_need = 0;
			continue;
		}
		consumed++;
	}
	if (consumed != 0) {
		annibale_bt_uart_take(consumed);
	}
	if (send_wake_ack) {
		uint8_t ack = IBS_WAKE_ACK;

		(void)annibale_bt_uart_write(&ack, 1);
	}
}

static bool
bt_uart_send_locked(const uint8_t *data, uint32_t len)
{
	bool ok;

	lck_mtx_lock(bt_ring_lock);
	if (bt_ibs_asleep) {
		uint8_t wake = IBS_WAKE_IND;

		bt_ibs_asleep = false;
		(void)annibale_bt_uart_write(&wake, 1);
	}
	ok = annibale_bt_uart_write(data, len);
	bt_ring_fill();
	lck_mtx_unlock(bt_ring_lock);
	return ok;
}

/* ---- Skywalk kernel-pipe nexus (com.apple.uart.sk.bluetooth) -------------------------------- */

static uuid_t btsk_dom_uuid, btsk_prov_uuid, btsk_nx_uuid;
static nexus_controller_t btsk_ncd;
static kern_pbufpool_t btsk_rx_pp;
static kern_channel_t btsk_active_ch;
static kern_channel_ring_t btsk_txring, btsk_rxring;
static uint64_t btsk_bufsz;
static volatile int btsk_up;
static uint32_t btsk_said;

#define BTSK_SAY(...) do { if (btsk_said++ < 40) bt_say("btsk: " __VA_ARGS__); } while (0)

static bool bt_ios_put(const uint8_t *p, uint32_t n);

static errno_t
btsk_dom_init(kern_nexus_domain_provider_t domprov __unused)
{
	return 0;
}

static void
btsk_dom_fini(kern_nexus_domain_provider_t domprov __unused)
{
}

static errno_t
btsk_pre_connect(kern_nexus_provider_t nxprov __unused, proc_t p __unused, kern_nexus_t nexus,
    nexus_port_t port, kern_channel_t channel, void **ch_ctx)
{
	if (!__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE)) {
		*ch_ctx = NULL;
		return ENXIO;
	}
	kern_pbufpool_t tx_pp = NULL, rx_pp = NULL;
	errno_t error = kern_nexus_get_pbufpool(nexus, &tx_pp, &rx_pp);

	if (error == 0) {
		lck_mtx_lock(bt_ring_lock);
		btsk_active_ch = channel;
		btsk_rx_pp = rx_pp;
		lck_mtx_unlock(bt_ring_lock);
	}
	*ch_ctx = NULL;
	BTSK_SAY("bluetoothd opens a channel (port %u): pools %d\n", port, error);
	return error;
}

static errno_t
btsk_connected(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_t channel)
{
	lck_mtx_lock(bt_ring_lock);
	btsk_active_ch = channel;
	btsk_up = 1;
	lck_mtx_unlock(bt_ring_lock);
	BTSK_SAY("channel is connected: the H4 stream runs through it\n");
	return 0;
}

static void
btsk_pre_disconnect(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_t channel)
{
	lck_mtx_lock(bt_ring_lock);
	if (channel == btsk_active_ch) {
		btsk_up = 0;
	}
	lck_mtx_unlock(bt_ring_lock);
}

static void
btsk_disconnected(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_t channel)
{
	lck_mtx_lock(bt_ring_lock);
	if (channel == btsk_active_ch) {
		btsk_up = 0;
		btsk_rx_pp = NULL;
		btsk_active_ch = NULL;
	}
	lck_mtx_unlock(bt_ring_lock);
	bt_tx_reset();
	BTSK_SAY("channel is closed\n");
}

static errno_t
btsk_ring_init(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_t channel __unused,
    kern_channel_ring_t ring, boolean_t is_tx_ring, void **ring_ctx)
{
	if (is_tx_ring) {
		btsk_txring = ring;
	} else {
		btsk_rxring = ring;
	}
	*ring_ctx = NULL;
	return 0;
}

static void
btsk_ring_fini(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_ring_t ring)
{
	if (ring == btsk_txring) {
		btsk_txring = NULL;
	} else if (ring == btsk_rxring) {
		btsk_rxring = NULL;
	}
}

static errno_t
btsk_slot_init(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_ring_t ring __unused,
    channel_slot_t slot __unused, uint32_t slot_id __unused, struct kern_slot_prop **slot_prop_addr, void **pslot_ctx)
{
	*slot_prop_addr = NULL;
	*pslot_ctx = NULL;
	return 0;
}

static void
btsk_slot_fini(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_ring_t ring __unused,
    channel_slot_t slot __unused, uint32_t slot_id __unused)
{
}

static errno_t
btsk_sync_tx(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_ring_t ring,
    uint32_t flags __unused)
{
	kern_channel_slot_t ts, last = NULL;

	for (ts = kern_channel_get_next_slot(ring, NULL, NULL); ts != NULL; ts = kern_channel_get_next_slot(ring, ts, NULL)) {
		kern_packet_t ph = kern_channel_slot_get_packet(ring, ts);
		kern_buflet_t buf = ph != 0 ? kern_packet_get_next_buflet(ph, NULL) : NULL;

		if (buf != NULL) {
			uint8_t *base = kern_buflet_get_data_address(buf);
			uint32_t len = kern_buflet_get_data_length(buf), off = kern_buflet_get_data_offset(buf);

			if (base != NULL && len != 0) {
				(void)bt_ios_put(base + off, len);
			}
		}
		last = ts;
	}
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	return 0;
}

static errno_t
btsk_sync_rx(kern_nexus_provider_t nxprov __unused, kern_nexus_t nexus __unused, kern_channel_ring_t ring,
    uint32_t flags __unused)
{
	kern_channel_slot_t rs, last = NULL;

	(void)kern_channel_reclaim(ring);
	if (btsk_rx_pp == NULL) {
		return 0;
	}
	for (rs = kern_channel_get_next_slot(ring, NULL, NULL); rs != NULL; rs = kern_channel_get_next_slot(ring, rs, NULL)) {
		kern_packet_t ph = 0;
		kern_buflet_t buf;
		uint8_t *base;
		uint32_t n, room;

		if (kern_pbufpool_alloc_nosleep(btsk_rx_pp, 1, &ph) != 0 || ph == 0) {
			break;
		}
		buf = kern_packet_get_next_buflet(ph, NULL);
		base = buf != NULL ? kern_buflet_get_data_address(buf) : NULL;
		room = (uint32_t)MIN(btsk_bufsz, (uint64_t)BT_H4_MAX_FRAME);
		if (base != NULL && bt_ring_lock != NULL) {
			lck_mtx_lock(bt_ring_lock);
			n = bt_ring_peek(base, room);
			bt_ring_out += n;
			lck_mtx_unlock(bt_ring_lock);
		} else {
			n = 0;
		}
		if (n == 0) {
			kern_pbufpool_free(btsk_rx_pp, ph);
			break;
		}
		(void)kern_buflet_set_data_offset(buf, 0);
		(void)kern_buflet_set_data_length(buf, (uint16_t)n);
		(void)kern_packet_finalize(ph);
		if (kern_channel_slot_attach_packet(ring, rs, ph) != 0) {
			kern_pbufpool_free(btsk_rx_pp, ph);
			break;
		}
		last = rs;
	}
	if (last != NULL) {
		kern_channel_advance_slot(ring, last);
	}
	return 0;
}

static void
btsk_kick(void)
{
	kern_channel_ring_t ring = btsk_rxring;

	if (btsk_up && ring != NULL) {
		kern_channel_notify(ring, 0);
	}
}

static bool
btsk_uuid(uint8_t uuid[16])
{
	if (uuid_is_null(btsk_nx_uuid)) {
		return false;
	}
	memcpy(uuid, btsk_nx_uuid, 16);
	return true;
}

static void
btsk_start(void)
{
	nexus_attr_t nxa = NULL;
	errno_t error;
	uuid_string_t text;

	struct kern_nexus_domain_provider_init dom_init = {
		.nxdpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxdpi_flags = 0,
		.nxdpi_init = btsk_dom_init,
		.nxdpi_fini = btsk_dom_fini,
	};
	struct kern_nexus_provider_init prov_init = {
		.nxpi_version = KERN_NEXUS_DOMAIN_PROVIDER_CURRENT_VERSION,
		.nxpi_flags = NXPIF_VIRTUAL_DEVICE,
		.nxpi_pre_connect = btsk_pre_connect,
		.nxpi_connected = btsk_connected,
		.nxpi_pre_disconnect = btsk_pre_disconnect,
		.nxpi_disconnected = btsk_disconnected,
		.nxpi_ring_init = btsk_ring_init,
		.nxpi_ring_fini = btsk_ring_fini,
		.nxpi_slot_init = btsk_slot_init,
		.nxpi_slot_fini = btsk_slot_fini,
		.nxpi_sync_tx = btsk_sync_tx,
		.nxpi_sync_rx = btsk_sync_rx,
		.nxpi_tx_doorbell = NULL,
	};
	struct kern_nexus_init nx_init = {
		.nxi_version = KERN_NEXUS_CURRENT_VERSION,
		.nxi_flags = 0,
		.nxi_tx_pbufpool = NULL,
		.nxi_rx_pbufpool = NULL,
	};

	if (!uuid_is_null(btsk_nx_uuid)) {
		return;
	}
	error = kern_nexus_register_domain_provider(NEXUS_TYPE_KERNEL_PIPE, (const uint8_t *)"com.apple.uart.sk.bluetooth",
	    &dom_init, sizeof(dom_init), &btsk_dom_uuid);
	if (error == 0) {
		error = kern_nexus_controller_create(&btsk_ncd);
	}
	if (error == 0) {
		error = kern_nexus_attr_create(&nxa);
	}
	if (error == 0) {
		error = kern_nexus_attr_set(nxa, NEXUS_ATTR_ANONYMOUS, 1);
	}
	if (error == 0) {
		error = kern_nexus_controller_register_provider(btsk_ncd, btsk_dom_uuid,
		    (const uint8_t *)"com.apple.nexus.uart.sk.bluetooth", &prov_init, sizeof(prov_init), nxa, &btsk_prov_uuid);
	}
	if (error == 0) {
		(void)kern_nexus_controller_read_provider_attr(btsk_ncd, btsk_prov_uuid, nxa);
		(void)kern_nexus_attr_get(nxa, NEXUS_ATTR_SLOT_BUF_SIZE, &btsk_bufsz);
		error = kern_nexus_controller_alloc_provider_instance(btsk_ncd, btsk_prov_uuid, NULL, NULL, &btsk_nx_uuid,
		    &nx_init);
	}
	if (nxa != NULL) {
		kern_nexus_attr_destroy(nxa);
	}
	uuid_unparse_upper(btsk_nx_uuid, text);
	bt_say("btsk: the Bluetooth UART's nexus: %s (error %d), buffers of %llu bytes\n", error == 0 ? text : "NONE", error,
	    btsk_bufsz);
}

/* ---- Kernel control socket (com.apple.uart.sk.bluetooth) ----------------------------------- */

static kern_ctl_ref bt_kctl;
static uint32_t bt_kctl_unit;
static volatile int bt_kctl_up;
static bool bt_answer_vendor(const uint8_t *packet, uint32_t n);

static errno_t
bt_kctl_connect(kern_ctl_ref ref __unused, struct sockaddr_ctl *sac, void **unitinfo)
{
	int waited;

	for (waited = 0; !__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&bt_ended, __ATOMIC_ACQUIRE) && waited < 40000; waited += 50) {
		ms(50);
	}
	int ready = __atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE);
	bt_kctl_unit = sac->sc_unit;
	*unitinfo = NULL;
	bt_kctl_up = 1;
	bt_say("bt: connected to com.apple.uart.sk.bluetooth (unit %u, waited %d ms, ready %d)\n",
	    sac->sc_unit, waited, ready);
	return ready ? 0 : ENXIO;
}

static errno_t
bt_kctl_disconnect(kern_ctl_ref ref __unused, u_int32_t unit __unused, void *unitinfo __unused)
{
	bt_kctl_up = 0;
	bt_tx_reset();
	bt_say("bt: disconnected from com.apple.uart.sk.bluetooth\n");
	return 0;
}

static errno_t
bt_kctl_send(kern_ctl_ref ref __unused, u_int32_t unit __unused, void *unitinfo __unused, mbuf_t m, int flags __unused)
{
	if (!__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE)) {
		mbuf_freem(m);
		return ENXIO;
	}
	static uint32_t said;
	uint8_t buf[BT_H4_MAX_FRAME];
	size_t n = mbuf_pkthdr_len(m);

	if (n > sizeof(buf)) {
		n = sizeof(buf);
	}
	if (mbuf_copydata(m, 0, n, buf) == 0 && n != 0) {
		if (said++ < 24) {
			annibale_bt_hex("iOS sends (socket)", buf, (uint32_t)(n < 16 ? n : 16));
		}
		(void)bt_ios_put(buf, (uint32_t)n);
	}
	mbuf_freem(m);
	return 0;
}

static errno_t
bt_kctl_setopt(kern_ctl_ref ref __unused, u_int32_t unit __unused, void *unitinfo __unused, int opt, void *data __unused,
    size_t len)
{
	static uint32_t said;

	if (said++ < 16) {
		bt_say("bt: bluetoothd sets socket option %#x (%zu bytes): taken\n", opt, len);
	}
	return 0;
}

static errno_t
bt_kctl_getopt(kern_ctl_ref ref __unused, u_int32_t unit __unused, void *unitinfo __unused, int opt, void *data,
    size_t *len)
{
	static uint32_t said;

	if (data != NULL && len != NULL) {
		bzero(data, *len);
		if ((opt & 0xffff) == 0x5412 && *len >= 16) {
			(void)btsk_uuid(data);
		}
	}
	if (said++ < 16) {
		bt_say("bt: bluetoothd asks socket option %#x (%zu bytes)%s\n", opt, len ? *len : 0,
		    (opt & 0xffff) == 0x5412 ? ": the nexus UUID" : ": zeros");
	}
	return 0;
}

static void
bt_kctl_register(void)
{
	struct kern_ctl_reg reg;
	errno_t error;

	if (bt_kctl != NULL) {
		return;
	}
	bzero(&reg, sizeof(reg));
	strlcpy(reg.ctl_name, "com.apple.uart.sk.bluetooth", sizeof(reg.ctl_name));
	reg.ctl_flags = CTL_FLAG_REG_SOCK_STREAM;
	reg.ctl_sendsize = 64 * 1024;
	reg.ctl_recvsize = 64 * 1024;
	reg.ctl_connect = bt_kctl_connect;
	reg.ctl_disconnect = bt_kctl_disconnect;
	reg.ctl_send = bt_kctl_send;
	reg.ctl_setopt = bt_kctl_setopt;
	reg.ctl_getopt = bt_kctl_getopt;
	error = ctl_register(&reg, &bt_kctl);
	bt_say("bt: kernel control com.apple.uart.sk.bluetooth: %s (%d)\n", error == 0 ? "registered" : "NOT registered", error);
}

/* ---- H4 stream & vendor command responder -------------------------------------------------- */

/*
 * Stateful H4 TX framer (lock order: bt_tx_lock -> bt_ring_lock).
 * Reassembles split 0x01 command packets before invoking bt_answer_vendor(), and forwards ACL/SCO/ISO
 * headers and payloads verbatim so bt_answer_vendor() is never triggered inside a data payload.
 */
static bool
bt_ios_put(const uint8_t *p, uint32_t n)
{
	static uint32_t said;
	uint32_t off = 0;
	bool ok = true;

	if (!__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE) || bt_tx_lock == NULL) {
		return false;
	}
	if (said++ < 120) {
		annibale_bt_hex("iOS sends (channel)", p, n < 16 ? n : 16);
	}
	lck_mtx_lock(bt_tx_lock);
	while (off < n) {
		if (bt_tx_rem != 0) {
			uint32_t chunk = MIN(n - off, bt_tx_rem);

			if (!bt_uart_send_locked(p + off, chunk)) {
				os_atomic_inc(&bt_tx_err, relaxed);
				ok = false;
			}
			off += chunk;
			bt_tx_rem -= chunk;
			if (bt_tx_rem == 0) {
				bt_tx_type = 0;
			}
			continue;
		}
		if (bt_tx_type == 0x01) {
			bt_tx_cmd[bt_tx_cmd_len++] = p[off++];
			if (bt_tx_cmd_len == 4) {
				bt_tx_cmd_need = 4u + bt_tx_cmd[3];
			}
			if (bt_tx_cmd_len >= bt_tx_cmd_need) {
				os_atomic_inc(&bt_cmd_tx, relaxed);
				if (!bt_answer_vendor(bt_tx_cmd, bt_tx_cmd_len)) {
					uint8_t bt_adapt_buf[BT_H4_MAX_FRAME];
					const uint8_t *tx_ptr = bt_tx_cmd;
					uint32_t tx_len = bt_tx_cmd_len;
					if (tx_len <= sizeof(bt_adapt_buf)) {
						memcpy(bt_adapt_buf, bt_tx_cmd, tx_len);
						uint32_t new_len = bt_hci_adapt_command(&bt_hci_adapt, bt_adapt_buf, tx_len);
						if (new_len > 0) { tx_ptr = bt_adapt_buf; tx_len = new_len; }
					}
					if (!bt_uart_send_locked(tx_ptr, tx_len)) {
						os_atomic_inc(&bt_tx_err, relaxed);
				ok = false;
					}
				}
				bt_tx_type = 0;
				bt_tx_cmd_len = 0;
				bt_tx_cmd_need = 0;
			}
			continue;
		}
		if (bt_tx_type == 0x02 || bt_tx_type == 0x03 || bt_tx_type == 0x05) {
			bt_tx_hdr[bt_tx_hdr_len++] = p[off++];
			if (bt_tx_hdr_len == bt_tx_hdr_need) {
				if (bt_tx_type == 0x02) {
					bt_tx_rem = bt_tx_hdr[3] | ((uint32_t)bt_tx_hdr[4] << 8);
					os_atomic_inc(&bt_acl_tx, relaxed);
				} else if (bt_tx_type == 0x03) {
					bt_tx_rem = bt_tx_hdr[3];
					os_atomic_inc(&bt_sco_tx, relaxed);
				} else {
					bt_tx_rem = bt_tx_hdr[3] | (((uint32_t)bt_tx_hdr[4] & 0x3fu) << 8);
					os_atomic_inc(&bt_iso_tx, relaxed);
				}
				if (!bt_uart_send_locked(bt_tx_hdr, bt_tx_hdr_len)) {
					os_atomic_inc(&bt_tx_err, relaxed);
				ok = false;
				}
				bt_tx_hdr_len = 0;
				bt_tx_hdr_need = 0;
				if (bt_tx_rem == 0) {
					bt_tx_type = 0;
				}
			}
			continue;
		}
		{
			uint8_t b = p[off++];

			if (b == 0x01) {
				bt_tx_type = 0x01;
				bt_tx_cmd[0] = b;
				bt_tx_cmd_len = 1;
				bt_tx_cmd_need = 4;
			} else if (b == 0x02 || b == 0x03 || b == 0x05) {
				bt_tx_type = b;
				bt_tx_hdr[0] = b;
				bt_tx_hdr_len = 1;
				bt_tx_hdr_need = (b == 0x03) ? 4u : 5u;
			} else {
				if (!bt_uart_send_locked(&b, 1)) {
					os_atomic_inc(&bt_tx_err, relaxed);
				ok = false;
				}
			}
		}
	}
	lck_mtx_unlock(bt_tx_lock);
	return ok;
}

static bool
bt_answer_vendor(const uint8_t *packet, uint32_t n)
{
	static uint32_t pass = 0xffffffffu;
	static uint32_t bt_vsc_answered;
	const uint8_t event[7] = { 0x04, 0x0e, 0x04, 0x01, packet[1], packet[2], 0x00 };

	if (pass == 0xffffffffu) {
		uint32_t answer = 1;

		if (!PE_parse_boot_argn("bt_vsc", &answer, sizeof(answer))) {
			(void)PE_parse_boot_argn("dadabt_vsc", &answer, sizeof(answer));
		}
		pass = answer == 0;
	}
	if (pass || n < 4 || packet[0] != 0x01 || n != 4u + packet[3]) {
		return false;
	}
	if ((packet[2] & 0xfc) != 0xfc) {
		/*
		 * 0x204a (HCI_LE_Read_Periodic_Advertiser_List_Size) is in Bluetooth 5.0 Table 3.2 (Extended
		 * advertising commands); once WCN7850 receives it, it rejects Legacy advertising/scanning commands
		 * 0x2007 and 0x200b with status 0x0c (Command Disallowed). Answer 0x204a locally so WCN7850 stays in
		 * Legacy mode for bluetoothd's 0x2007/0x200b/0x200c sequence.
		 */
		static uint32_t fake[16] = { 0x0c5b, 0x0c5a, 0x204a, 0x2074, 0x207d, 0x2031, 0x2024 };
		static int fake_read;
		uint32_t op = packet[1] | (uint32_t)packet[2] << 8;
		bool hit = false;

		if (!fake_read) {
			char list[96] = { 0 };
			char *q = list;
			unsigned k = 7;

			fake_read = 1;
			if (PE_parse_boot_arg_str("bt_fake", list, sizeof(list)) ||
			    PE_parse_boot_arg_str("dadabt_fake", list, sizeof(list))) {
				while (*q != 0 && k < 16) {
					fake[k++] = (uint32_t)strtoul(q, &q, 0);
					while (*q == ',') {
						q++;
					}
				}
			}
		}
		for (unsigned k = 0; k < 16; k++) {
			hit |= fake[k] != 0 && fake[k] == op;
		}
		if (!hit) {
			return false;
		}
	}
	if (packet[1] == 0x48 && packet[2] == 0xfc) {
		uint32_t old_baud = annibale_bt_uart_get_baud();
		uint32_t req_baud = (n > 4 && packet[4] == 0x11) ? BT_BAUD_HIGH : ((n > 4 && packet[4] == 0x0e) ? BT_BAUD_3M : BT_BAUD);
		bool chip_acked = false;

		bt_say("bt: baud transition: sending vendor command 0xFC48 (param %#x for %u baud, current %u)\n",
		    n > 4 ? packet[4] : 0, req_baud, old_baud);

		/* 1. 向物理芯片下发指令并检查返回值 */
		if (!bt_uart_send_locked(packet, n)) {
			bt_say("bt: stop: failed to transmit 0xFC48 command to chip\n");
			const uint8_t ev_err[7] = { 0x04, 0x0e, 0x04, 0x01, 0x48, 0xfc, 0x12 };
			lck_mtx_lock(bt_ring_lock);
			bt_insert_reply(ev_err, sizeof(ev_err));
			wakeup(&bt_ring_in);
			lck_mtx_unlock(bt_ring_lock);
			selwakeup(&bt_sel);
			return true;
		}

		/* 2. 等待芯片以当前波特率回复 Command Complete 事件（最多等待 200 ms） */
		for (int t = 0; t < 200; t++) {
			delay_for_interval(1, NSEC_PER_MSEC);
			lck_mtx_lock(bt_ring_lock);
			bt_ring_fill();
			if (bt_ring_used() >= 7) {
				for (uint32_t pos = bt_ring_out; pos + 7 <= bt_ring_in; pos++) {
					if (bt_ring[pos % BT_RING] == 0x04 &&
					    bt_ring[(pos + 1) % BT_RING] == 0x0e &&
					    bt_ring[(pos + 4) % BT_RING] == 0x48 &&
					    bt_ring[(pos + 5) % BT_RING] == 0xfc) {
						chip_acked = (bt_ring[(pos + 6) % BT_RING] == 0x00);
						break;
					}
				}
			}
			lck_mtx_unlock(bt_ring_lock);
			if (chip_acked) {
				break;
			}
		}

		if (!chip_acked) {
			bt_say("bt: stop: WCN7850 chip did not acknowledge 0xFC48, aborting baud transition\n");
			const uint8_t ev_fail[7] = { 0x04, 0x0e, 0x04, 0x01, 0x48, 0xfc, 0x1f };
			lck_mtx_lock(bt_ring_lock);
			bt_insert_reply(ev_fail, sizeof(ev_fail));
			wakeup(&bt_ring_in);
			lck_mtx_unlock(bt_ring_lock);
			selwakeup(&bt_sel);
			return true;
		}

		/* 3. 延时 10 ms 待物理总线稳定 */
		delay_for_interval(10, NSEC_PER_MSEC);

		/* 4. 切换主机串口时钟，失败时执行降级回滚 */
		if (!annibale_bt_uart_set_baud(req_baud)) {
			bt_say("bt: stop: host UART switch to %u failed; performing rollback to %u baud\n", req_baud, old_baud);
			(void)annibale_bt_uart_set_baud(old_baud ? old_baud : 115200u);
			return true;
		}

		delay_for_interval(10, NSEC_PER_MSEC);
		bt_say("bt: baud transition to %u completed successfully\n", req_baud);

		/* 5. 唤醒上层处理协议栈 */
		lck_mtx_lock(bt_ring_lock);
		if (bt_ring_used() != 0 && (btsk_up || bt_kctl_up)) {
			lck_mtx_unlock(bt_ring_lock);
			btsk_kick();
			lck_mtx_lock(bt_ring_lock);
		}
		wakeup(&bt_ring_in);
		lck_mtx_unlock(bt_ring_lock);
		selwakeup(&bt_sel);
		return true;
	}
	lck_mtx_lock(bt_ring_lock);
	{
		bool vendor = (packet[2] & 0xfc) == 0xfc;
		bool one_more = (packet[1] == 0x5a && packet[2] == 0x0c) ||
		    (packet[1] == 0x4a && packet[2] == 0x20);
		uint8_t ev[16];
		unsigned len;
		static uint32_t shorts[8];
		static int shorts_read;
		uint32_t op = packet[1] | (uint32_t)packet[2] << 8;

		if (!shorts_read) {
			char list[96] = { 0 };
			char *q = list;
			unsigned k = 0;

			shorts_read = 1;
			if (PE_parse_boot_arg_str("bt_short", list, sizeof(list)) ||
			    PE_parse_boot_arg_str("dadabt_short", list, sizeof(list))) {
				while (*q != 0 && k < 8) {
					shorts[k++] = (uint32_t)strtoul(q, &q, 0);
					while (*q == ',') {
						q++;
					}
				}
			}
		}
		for (unsigned k = 0; k < 8; k++) {
			if (shorts[k] != 0 && shorts[k] == op) {
				vendor = false;
			}
		}
		bzero(ev, sizeof(ev));
		memcpy(ev, event, sizeof(event));
		if (vendor) {
			ev[7] = n > 4 ? packet[4] : 0;
			len = 7 + 1 + 8;
		} else {
			len = 7 + (one_more ? 1 : 0);
		}
		ev[2] = (uint8_t)(len - 3);
		bt_insert_reply(ev, len);
		os_atomic_inc(&bt_vsc_total, relaxed);
	}
	wakeup(&bt_ring_in);
	lck_mtx_unlock(bt_ring_lock);
	if (btsk_up || bt_kctl_up) {
		btsk_kick();
	}
	selwakeup(&bt_sel);
	if (bt_vsc_answered++ < 120) {
		bt_say("bt: iOS's command %#06x (%u bytes of parameters) answered here, not sent\n",
		    packet[1] | packet[2] << 8, packet[3]);
	}
	return true;
}

void
annibale_bt_uart_isr(void *ctx __unused, uint32_t intid)
{
	/* 1. Mask level-triggered GIC SPI; bt_pump_thread drains RX FIFO and clears S_IRQ under bt_ring_lock. */
	extern void gic_v3_spi_mask(uint32_t intid);
	gic_v3_spi_mask(intid);

	/* 2. Zero-MMIO wakeup of bt_pump_thread (no sleep lock, no S_IRQ_CLEAR race). */
	os_atomic_inc(&bt_irq_event, relaxed);
	thread_wakeup((event_t)&bt_irq_event);
}

__dead2
static void
bt_pump_thread(void *arg __unused, wait_result_t w __unused)
{
	extern void gic_v3_spi_unmask(uint32_t intid);
	for (;;) {
		bool woke = false;

		/* 等待中断唤醒或 20 ms 保底超时轮询 */
		assert_wait_timeout((event_t)&bt_irq_event, THREAD_INTERRUPTIBLE, 2, NSEC_PER_MSEC);
		thread_block(THREAD_CONTINUE_NULL);

		lck_mtx_lock(bt_ring_lock);
		bt_ring_fill();
		if (bt_ring_used() != 0 && (btsk_up || bt_kctl_up)) {
			lck_mtx_unlock(bt_ring_lock);
			btsk_kick();
			lck_mtx_lock(bt_ring_lock);
		}
		if (bt_ring_used() != 0) {
			woke = true;
			wakeup(&bt_ring_in);
		}
		lck_mtx_unlock(bt_ring_lock);
		if (woke) {
			selwakeup(&bt_sel);
		}

		/* 处理完毕后重新使能 GIC 电平中断 */
		gic_v3_spi_unmask(32u + 0x1cdu);
	}
}

/* ---- Character devices (/dev/uart.bluetooth, /dev/cu.bluetooth, /dev/bt_h4) ---------------- */

static uint32_t bt_opens, bt_writes, bt_ioctls;

static int
bt_dev_open(dev_t dev __unused, int flags, int devtype __unused, struct proc *p __unused)
{
	int waited;

	if (bt_opens < 8) {
		bt_opens++;
		bt_say("bt: /dev/uart.bluetooth opened (flags %#x; chip %s)\n", flags,
		    __atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE) ? "up" : "not up yet");
	}
	for (waited = 0; !__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE) &&
	    !__atomic_load_n(&bt_ended, __ATOMIC_ACQUIRE) && waited < 40000; waited += 50) {
		ms(50);
	}
	return __atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE) ? 0 : ENXIO;
}

static int
bt_dev_close(dev_t dev __unused, int flags __unused, int devtype __unused, struct proc *p __unused)
{
	return 0;
}

static int
bt_dev_read(dev_t dev __unused, struct uio *uio, int ioflag)
{
	uint8_t chunk[1024];
	int error = 0;

	lck_mtx_lock(bt_ring_lock);
	while (bt_ring_used() == 0) {
		if (ioflag & IO_NDELAY) {
			lck_mtx_unlock(bt_ring_lock);
			return EWOULDBLOCK;
		}
		error = msleep(&bt_ring_in, bt_ring_lock, PCATCH, "btread", NULL);
		if (error != 0) {
			lck_mtx_unlock(bt_ring_lock);
			return error == ERESTART ? 0 : error;
		}
	}
	lck_mtx_unlock(bt_ring_lock);
	while (uio_resid(uio) > 0 && error == 0) {
		user_ssize_t resid = uio_resid(uio);
		uint32_t want = resid > (user_ssize_t)sizeof(chunk) ? (uint32_t)sizeof(chunk) : (uint32_t)resid;
		uint32_t n;

		lck_mtx_lock(bt_ring_lock);
		n = bt_ring_peek(chunk, want);
		bt_ring_out += n;
		lck_mtx_unlock(bt_ring_lock);
		if (n == 0) {
			break;
		}
		error = uiomove((caddr_t)chunk, (int)n, uio);
	}
	return error;
}

static int
bt_dev_write(dev_t dev __unused, struct uio *uio, int ioflag __unused)
{
	if (!__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE)) {
		return ENXIO;
	}
	uint8_t buf[512];
	int error = 0;

	while (uio_resid(uio) > 0 && error == 0) {
		user_ssize_t want = uio_resid(uio);
		uint32_t n = want > (user_ssize_t)sizeof(buf) ? (uint32_t)sizeof(buf) : (uint32_t)want;

		error = uiomove((caddr_t)buf, (int)n, uio);
		if (error != 0) {
			break;
		}
		if (bt_writes < 12) {
			bt_writes++;
			annibale_bt_hex(buf[0] == 1 ? "iOS writes a command" : buf[0] == 2 ? "iOS writes ACL" : "iOS writes",
			    buf, n < 16 ? n : 16);
		}
		if (!bt_ios_put(buf, n)) {
			error = EIO;
		}
	}
	return error;
}

static int
bt_dev_select(dev_t dev __unused, int which, void *wql, struct proc *p)
{
	int ready = 0;

	if (which == FREAD) {
		lck_mtx_lock(bt_ring_lock);
		if (bt_ring_used() != 0) {
			ready = 1;
		} else {
			selrecord(p, &bt_sel, wql);
		}
		lck_mtx_unlock(bt_ring_lock);
	} else if (which == FWRITE) {
		ready = 1;
	}
	return ready;
}

static int
bt_dev_ioctl(dev_t dev __unused, u_long command, caddr_t data __unused, int flags __unused, struct proc *p __unused)
{
	if (bt_ioctls < 16) {
		bt_ioctls++;
		bt_say("bt: ioctl %#lx\n", command);
	}
	switch (command) {
	case TIOCGETA:
	case TIOCSETA:
	case TIOCSETAW:
	case TIOCSETAF:
	case TIOCMGET:
	case TIOCMSET:
	case TIOCMBIS:
	case TIOCMBIC:
	case TIOCFLUSH:
	case TIOCEXCL:
	case TIOCNXCL:
	default:
		return 0;
	}
}

static const struct cdevsw bt_cdevsw = {
	.d_open = bt_dev_open, .d_close = bt_dev_close, .d_read = bt_dev_read, .d_write = bt_dev_write,
	.d_ioctl = bt_dev_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = bt_dev_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

void
annibale_bt_ios_early(void)
{
	static lck_grp_t *grp;
	int major;

	if (bt_ring != NULL) {
		return;
	}
	bt_ring = kalloc_data(BT_RING, Z_WAITOK | Z_ZERO);
	if (bt_ring == NULL) {
		return;
	}
	grp = lck_grp_alloc_init("bt-uart", LCK_GRP_ATTR_NULL);
	bt_ring_lock = lck_mtx_alloc_init(grp, LCK_ATTR_NULL);
	bt_tx_lock = lck_mtx_alloc_init(grp, LCK_ATTR_NULL);
	major = cdevsw_add(-1, &bt_cdevsw);
	if (major < 0) {
		bt_say("bt: cannot register the bluetooth cdev\n");
		return;
	}
	(void)devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "cu.bluetooth");
	(void)devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "uart.bluetooth");
	(void)devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "bt_h4");
	bt_say("bt: /dev/cu.bluetooth, /dev/uart.bluetooth and /dev/bt_h4 made (opens wait for bt_ready)\n");
	AnnibaleBTStart("uart.bluetooth", NULL);
	btsk_start();
	bt_kctl_register();
}

/*
 * The bring-up thread has finished. bluetoothd holds its stack mutex while it opens the transport, and its
 * watchdog aborts the daemon when that lock is held through two of its periods (31 s in the 2026-11-18 log), so
 * an open that waits the full 40 s for a chip the bring-up has given up on ends in an abort and a respawn, with
 * every synchronous XPC client of bluetoothd blocked meanwhile. Once the thread is done without serving, opens
 * and connects answer ENXIO at once.
 */
void
annibale_bt_ios_ended(void)
{
	if (!__atomic_load_n(&bt_serving, __ATOMIC_ACQUIRE)) {
		__atomic_store_n(&bt_ended, 1, __ATOMIC_RELEASE);
		bt_say("bt: bring-up ended without the chip; /dev/uart.bluetooth and the control socket answer ENXIO\n");
	}
}

void
annibale_bt_ios_serve(const uint8_t addr[6])
{
	thread_t thread;

	annibale_bt_ios_early();
	if (bt_ring == NULL) {
		return;
	}
	if (addr != NULL && (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]) != 0) {
		AnnibaleBTSetAddress(addr);
	}
	extern void AnnibaleBTSetPowerState(bool on);
	AnnibaleBTSetPowerState(true);
	lck_mtx_lock(bt_ring_lock);
	bt_ring_fill();
	__atomic_store_n(&bt_serving, 1, __ATOMIC_RELEASE);
	lck_mtx_unlock(bt_ring_lock);
	if (kernel_thread_start(bt_pump_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_set_thread_name(thread, "bt-uart-pump");
		thread_deallocate(thread);
	}
	annibale_bt_uart_enable_irq();
	bt_say("bt: /dev/uart.bluetooth and com.apple.uart.sk.bluetooth serving; iOS's bluetoothd drives the chip now\n");
}
