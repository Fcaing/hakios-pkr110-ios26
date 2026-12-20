/*
 * annibale_gps.c -- Bridge QMI_LOC (QRTR service 16 on MPSS) to redwood_gps on PKR110.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <sys/annibale_qrtr.h>
#include <sys/systm.h>
#include "redwood_gps.h"

extern kern_return_t thread_terminate(thread_t);
extern void delay_for_interval(uint32_t interval, uint32_t scale_factor);

static struct annibale_qrtr_port *gps_port;

static uint64_t
gps_now_ms(void)
{
	uint64_t abst = 0, ns = 0;
	clock_get_uptime(&abst);
	absolutetime_to_nanoseconds(abst, &ns);
	return ns / 1000000ULL;
}

static int
gps_qrtr_tx(void *ctx, uint32_t src_port, uint32_t dst_node,
    uint32_t dst_port, const uint8_t *qmi_pkt, uint32_t len)
{
	(void)src_port;
	struct annibale_qrtr_port *p = (struct annibale_qrtr_port *)ctx;
	if (p == NULL || qmi_pkt == NULL || len == 0u) {
		return -1;
	}
	return annibale_qrtr.send(p, dst_node, dst_port, qmi_pkt, (size_t)len);
}

static void
gps_qrtr_rx(void *ctx, uint32_t node, uint32_t port, const void *data, size_t length)
{
	(void)ctx;
	if (data == NULL || length == 0) {
		return;
	}
	redwood_gps_on_qmi_rx(node, port, (const uint8_t *)data, (uint32_t)length, gps_now_ms());
}

static void
gps_qrtr_server(void *ctx, bool arrived, uint32_t service, uint32_t version,
    uint32_t instance, uint32_t node, uint32_t port)
{
	(void)ctx;
	if (service != RW_GPS_QRTR_SVC_LOC) {
		return;
	}
	if (arrived) {
		uint32_t inst_word = (version & 0xffu) | ((instance & 0xffffffu) << 8);
		redwood_gps_bind_transport(gps_qrtr_tx, gps_port);
		redwood_gps_on_qrtr_server(service, inst_word, node, port);
		redwood_gps_on_dms_op_mode(0);
	} else {
		redwood_gps_unbind_transport();
	}
}

__attribute__((noreturn))
static void
gps_poll_thread(void *arg, wait_result_t w)
{
	(void)arg;
	(void)w;
	for (;;) {
		delay_for_interval(500, NSEC_PER_MSEC);
		redwood_gps_poll_runtime(gps_now_ms());
	}
}

void
annibale_gps_init(void)
{
	thread_t th = THREAD_NULL;
	redwood_gps_init();
	gps_port = annibale_qrtr.open(gps_qrtr_rx, gps_qrtr_server, NULL);
	if (gps_port != NULL) {
		(void)annibale_qrtr.lookup(gps_port, RW_GPS_QRTR_SVC_LOC, 0, 0);
	}
	if (kernel_thread_start(gps_poll_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
	printf("annibale-gps: initialized (QMI_LOC svc=16 over annibale_qrtr, port=%p)\n",
	    (void *)gps_port);
}
