/*
 * SM8750 (annibale) MPSS cellular baseband remoteproc, SMEM GLINK IPCRTR transport,
 * QMI service state machine (UIM 0x0b, DMS 0x02, NAS 0x03, WDS 0x01, Voice 0x09, WMS 0x05),
 * /dev/annibale-modem character device, and kern.annibale.* cellular sysctls.
 *
 * Privacy contract: subscriber and device identifiers (IMEI, IMSI, ICCID, MSISDN, MEID, ESN)
 * are never logged or exposed in sysctls; any identifier field is masked as "***".
 */

#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/ioccom.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/annibale_input.h>
#include <sys/annibale_qmi.h>
#include <sys/annibale_qrtr.h>
#include <sys/annibale_rpmh.h>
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
extern int annibale_ufs_part_read(const char *part_name, uint64_t offset, void *buf, uint64_t len);
extern bool annibale_ufs_fat16_path_read(const char *path, uint64_t *size_out, volatile void *dst_buf, uint64_t dst_cap);
extern kern_return_t thread_terminate(thread_t thread);
extern lck_mtx_t annibale_smem_alloc_lock;

/* Multi-node QRTR registration (bsd/dev/annibale_qrtr.c) and QMI codecs (bsd/dev/annibale_qmi.c) */
extern void annibale_qrtr_attach_node(uint32_t peer_node, int (*send)(const void *data, uint32_t length));
extern int annibale_qrtr_query_node(uint32_t peer_node, uint32_t service, uint32_t instance);
extern int annibale_qrtr_publish(struct annibale_qrtr_port *port, uint32_t service, uint32_t version, uint32_t instance);
extern int annibale_qrtr_server_find(uint32_t service, uint32_t *node, uint32_t *port);
extern size_t annibale_qmi_encode_msg(uint8_t *buf, size_t cap, uint8_t flags, uint16_t txn_id,
    uint16_t msg_id, const void *tlvs, uint16_t tlv_len);
extern const uint8_t *annibale_qmi_find_tlv(const uint8_t *tlvs, size_t tlvs_len, uint8_t type, uint16_t *out_len);
extern bool annibale_qmi_uim_parse_card_status(const uint8_t *tlvs, size_t tlvs_len,
    uint8_t *card_state, uint8_t *app_state);
extern bool annibale_qmi_dms_parse_oper_mode(const uint8_t *tlvs, size_t tlvs_len, uint8_t *mode_out);
extern bool annibale_qmi_nas_parse_serving(const uint8_t *tlvs, size_t tlvs_len, uint8_t *reg_state,
    uint8_t *rat_out, uint16_t *mcc_out, uint16_t *mnc_out, char *oper_out, size_t oper_cap);
extern bool annibale_qmi_nas_parse_signal(const uint8_t *tlvs, size_t tlvs_len, int16_t *rsrp_out,
    uint8_t *bars_out, uint8_t *rat_out);
extern bool annibale_qmi_wds_parse_runtime(const uint8_t *tlvs, size_t tlvs_len, uint32_t *ipv4_out,
    uint32_t *gw_out, uint32_t *mask_out, uint32_t *dns1_out, uint32_t *dns2_out, uint32_t *mtu_out);

/* IPA interface & PAS MDT loader callbacks (bsd/dev/annibale_ipa.c) */
extern void annibale_ipa_configure_v4(uint32_t ipv4_addr, uint32_t ipv4_gw, uint32_t ipv4_mask,
    uint32_t dns1, uint32_t dns2, uint32_t mtu);
extern bool annibale_fw_exists(const char *name);
extern bool annibale_load_mdt_image(const char *prefix, uint32_t pas_id, uint32_t alt_pas_id,
    uint64_t mem_phys, uint64_t region_size, uint32_t *used_pas_out);
extern int64_t annibale_tz_pas_auth_reset(uint32_t pas_id);
extern int64_t annibale_tz_pas_is_supported(uint32_t pas_id, uint64_t *res1_out);
extern int64_t annibale_tz_pas_auth_reset_detail(uint32_t pas_id, uint64_t *res1_out);
extern int64_t annibale_tz_assign_mem(uint64_t region_pa, uint64_t region_sz,
    uint32_t peer_vmid, bool shared, uint64_t *res1_out);
extern bool annibale_aoss_send_msg(const char *msg);
extern void annibale_ipa_fw_boot(void);
extern void annibale_ipa_read_regs(void);
extern void annibale_ipa_read_cfg(void);
extern void annibale_ipa_qmi_start(void);
extern void annibale_ipa_read_status(void);
extern void annibale_ipa_test_smem(void);
extern void annibale_ipa_qmi_start_nosmem(void);
extern void annibale_ipa_qmi_start_tlv24(void);
extern void annibale_ipa_qmi_start_noalloc(void);
extern void annibale_ipa_qmi_start_e000(void);
extern void annibale_ipa_diag(void);
extern void annibale_ipa_fwscan(void);
extern void annibale_ipa_step_uc_act(void);
extern void annibale_ipa_step_ap_ep(void);
extern void annibale_ipa_gsi_ev(void);
extern void annibale_ipa_gsi_ch(void);
extern void annibale_ipa_gsi_cmds(void);
extern bool annibale_ipa_auto_tick(void);
extern bool annibale_ipa_fast_poll(void);
extern bool annibale_ipa_is_qmi_ready(void);
extern void annibale_ipa_tx_icmp(void);
extern void annibale_ipa_set_p2_cfg(uint32_t preset);

/* ---- SM8750 MPSS hardware addresses & constants (from annibale.dtb & SM8750 map) ------------------ */

#define SM8750_SMEM_PHYS                0x81d00000ULL
#define SM8750_SMEM_ALT_PHYS            0x86000000ULL
#define SM8750_SMEM_SIZE                0x00200000ULL
#define SM8750_TCSR_SPINLOCK_PHYS       0x01f43000ULL
#define SM8750_IPCC_MPROC_PHYS          0x00406000ULL
#define SM8750_IPCC_MPROC_SIZE          0x00001000ULL

#define MPSS_DSM1_MEM_PHYS              0x84a00000ULL
#define MPSS_DSM1_MEM_SIZE              0x04900000ULL
#define MPSS_DSM2_MEM_PHYS              0x89300000ULL
#define MPSS_DSM2_MEM_SIZE              0x00a80000ULL
#define MPSS_VMID_MSA                   15u
#define MPSS_DTB_MEM_PHYS               0x9b000000ULL
#define MPSS_DTB_MEM_SIZE               0x00080000ULL
#define MPSS_DTB_PAS_ID                 38u
/* pas=37 is cdsp_dtb (sec_id=0x52); modem_dtb is pas=38 (sec_id=0x51). */
#define MPSS_DTB_PAS_ID_ALT             0u
#define MPSS_FW_MEM_PHYS                0x8ba00000ULL
#define MPSS_FW_MEM_SIZE                0x0f600000ULL
#define MPSS_FW_PAS_ID                  4u

#define SMEM_HOST_APPS                  0u
#define SMEM_HOST_MPSS                  1u
#define SMEM_HOST_GLOBAL                0xfffeu
#define SMEM_CANARY                     0xa5a5u
#define ITEM_MPSS_CRASH_REASON          421u
#define ITEM_SMP2P_MPSS_OURS            428u
#define ITEM_SMP2P_MPSS_THEIRS          435u
#define ITEM_GLINK_DESCRIPTOR           478u
#define ITEM_GLINK_OUR_QUEUE            479u
#define ITEM_GLINK_THEIR_QUEUE          480u
#define GLINK_QUEUE_SIZE                16384u
#define SMP2P_MAGIC                     0x504d5324u
#define SMP2P_VERSION                   1u
#define SMP2P_SSR_ACK                   (1u << 0)
#define SMP2P_MPSS_FATAL                (1u << 0)
#define SMP2P_MPSS_READY                (1u << 1)
#define SMP2P_MPSS_HANDOVER             (1u << 2)

#define IPCC_REG_SEND                   0x0c
#define IPCC_CLIENT_MPSS                2u
#define IPCC_SIG_GLINK                  0u
#define IPCC_SIG_SMP2P                  2u

#define GLINK_CMD_VERSION               0u
#define GLINK_CMD_VERSION_ACK           1u
#define GLINK_CMD_OPEN                  2u
#define GLINK_CMD_CLOSE                 3u
#define GLINK_CMD_OPEN_ACK              4u
#define GLINK_CMD_INTENT                5u
#define GLINK_CMD_RX_DONE               6u
#define GLINK_CMD_RX_INTENT_REQ         7u
#define GLINK_CMD_RX_INTENT_REQ_ACK     8u
#define GLINK_CMD_TX_DATA               9u
#define GLINK_CMD_TX_SHORT_DATA         10u
#define GLINK_CMD_CLOSE_ACK             11u
#define GLINK_CMD_TX_DATA_CONT          12u
#define GLINK_CMD_READ_NOTIF            13u
#define GLINK_CMD_RX_DONE_REUSE         14u
#define GLINK_CMD_SIGNALS               15u
#define GLINK_FEATURE_INTENT_REUSE      (1u << 0)
#define GLINK_OUR_CID                   1u
#define MPSS_GLINK_MAX_INTENTS          64u
#define MPSS_GLINK_REASM_MAX            8192u

#define QRTR_NODE_MPSS                  0u

#define QMI_SVC_WDS                     0x01u
#define QMI_SVC_DMS                     0x02u
#define QMI_SVC_NAS                     0x03u
#define QMI_SVC_WMS                     0x05u
#define QMI_SVC_VOICE                   0x09u
#define QMI_SVC_UIM                     0x0bu
#define QMI_SVC_LOC                     0x10u
#define QMI_SVC_WDA                     0x1au
#define QMI_SVC_DPM                     0x2fu
#define QMI_SVC_IMSS                    0x12u
#define QMI_IMSS_SET_SVC_ENABLE         0x008fu
#define QMI_IMSS_BIND_SUB               0x0098u

#define QMI_LOC_GET_SUPPORTED_MSGS      0x001eu
#define QMI_LOC_GET_SUPPORTED_FIELDS    0x001fu
#define QMI_LOC_INFORM_CLIENT_REV       0x0020u
#define QMI_LOC_REG_EVENTS              0x0021u
#define QMI_LOC_START                   0x0022u
#define QMI_LOC_STOP                    0x0023u

#define QMI_WDS_START_NET_IF            0x0020u
#define QMI_WDS_STOP_NET_IF             0x0021u
#define QMI_WDS_GET_RUNTIME_SETTINGS    0x002du
#define QMI_WDS_BIND_SUBSCRIPTION       0x00a1u
#define QMI_WDS_BIND_MUX_DATA_PORT      0x00a2u
#define QMI_WDA_SET_DATA_FORMAT         0x0020u
#define QMI_WDA_GET_DATA_FORMAT         0x0021u
#define QMI_DPM_OPEN_PORT               0x0020u
#define QMI_DPM_CLOSE_PORT              0x0021u
#define QMI_DMS_GET_OPERATING_MODE      0x002du
#define QMI_DMS_SET_OPERATING_MODE      0x002eu
#define QMI_NAS_GET_SIGNAL_STRENGTH     0x0020u
#define QMI_NAS_GET_SERVING_SYSTEM      0x0024u
#define QMI_NAS_GET_HOME_NETWORK        0x0025u
#define QMI_NAS_GET_SYS_SEL_PREF        0x0034u
#define QMI_NAS_GET_SYS_INFO            0x004du
#define QMI_NAS_GET_SIG_INFO            0x004fu
#define QMI_NAS_SIG_INFO_IND            0x0051u
#define QMI_WMS_EVENT_REPORT            0x0001u
#define QMI_WMS_RAW_SEND                0x0020u
#define QMI_VOICE_DIAL_CALL             0x0020u
#define QMI_VOICE_END_CALL              0x0021u
#define QMI_VOICE_ANSWER_CALL           0x0022u
#define QMI_VOICE_ALL_CALL_STATUS_IND   0x002eu
#define QMI_UIM_EVENT_REG               0x002eu
#define QMI_UIM_GET_CARD_STATUS         0x002fu
#define QMI_UIM_GET_SLOTS_STATUS        0x0047u

/* ---- Public ioctl / character device structures for /dev/annibale-modem ----------------------------- */

enum annibale_modem_state_enum {
	MODEM_STATE_OFF = 0, MODEM_STATE_STANDBY = 1, MODEM_STATE_BOOTING = 2,
	MODEM_STATE_GLINK_UP = 3, MODEM_STATE_QMI_READY = 4, MODEM_STATE_REGISTERED = 5,
	MODEM_STATE_DATA_CONNECTED = 6,
};

struct annibale_modem_status {
	uint32_t magic, state, sim_state, reg_state, signal_bars;
	int32_t  rsrp_dbm;
	uint16_t mcc, mnc;
	uint32_t ipv4_addr, ipv4_gw, ipv4_dns1, ipv4_dns2, mtu;
	uint32_t call_state, sms_sent, sms_received;
	char     rat[16];
	char     operator_name[32];
};

struct annibale_modem_voice_cmd {
	uint32_t action;
	uint8_t  call_id;
	char     number[32];
};

struct annibale_modem_sms_cmd {
	uint32_t format;
	uint16_t pdu_len;
	uint8_t  pdu[180];
};

#define ANNIBALE_MODEM_MAGIC             0x414e4e4du
#define ANNIBALE_MODEM_IOC_GET_STATUS    _IOR('M', 1, struct annibale_modem_status)
#define ANNIBALE_MODEM_IOC_POLL          _IO('M', 2)
#define ANNIBALE_MODEM_IOC_DATA_CALL     _IOW('M', 3, uint32_t)
#define ANNIBALE_MODEM_IOC_VOICE_CMD     _IOW('M', 4, struct annibale_modem_voice_cmd)
#define ANNIBALE_MODEM_IOC_SMS_SEND      _IOW('M', 5, struct annibale_modem_sms_cmd)

/* ---- Sysctls under kern.annibale.* ------------------------------------------------------------------ */

SYSCTL_DECL(_kern_annibale);

static int sysctl_modem_state = MODEM_STATE_OFF;
static int sysctl_cellular_bars = 0;
static int sysctl_cellular_sim_state = 0;
static int sysctl_cellular_rsrp = -140;
static char sysctl_cellular_rat[16] = "None";
static char sysctl_cellular_operator[32] = "";
static char sysctl_modem_loc_status[160] =
    "dms_mode=255 dms_err=0 dms_off=0 dms_hw=0 uim_card=255 uim_err=255 loc_reg=0 loc_fb=0 loc_err=0 loc_rev=0 loc_sv=0 loc_eng=-1 loc_fix=255";
static char sysctl_modem_qmi_slots[256] = "";

SYSCTL_INT(_kern_annibale, OID_AUTO, modem_state, CTLFLAG_RW | CTLFLAG_LOCKED,
    &sysctl_modem_state, 0, "SM8750 MPSS modem state (0=off..6=data_connected)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cellular_bars, CTLFLAG_RW | CTLFLAG_LOCKED,
    &sysctl_cellular_bars, 0, "Cellular signal strength in bars (0..4)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cellular_sim_state, CTLFLAG_RW | CTLFLAG_LOCKED,
    &sysctl_cellular_sim_state, 0, "SIM card state (0=absent, 1=present, 2=ready)");
SYSCTL_INT(_kern_annibale, OID_AUTO, cellular_rsrp, CTLFLAG_RW | CTLFLAG_LOCKED,
    &sysctl_cellular_rsrp, 0, "Cellular RSRP in dBm");
SYSCTL_STRING(_kern_annibale, OID_AUTO, cellular_rat, CTLFLAG_RW | CTLFLAG_LOCKED,
    sysctl_cellular_rat, sizeof(sysctl_cellular_rat), "Cellular radio access technology");
SYSCTL_STRING(_kern_annibale, OID_AUTO, cellular_operator, CTLFLAG_RW | CTLFLAG_LOCKED,
    sysctl_cellular_operator, sizeof(sysctl_cellular_operator), "Cellular operator name");
SYSCTL_STRING(_kern_annibale, OID_AUTO, modem_loc_status, CTLFLAG_RD | CTLFLAG_LOCKED,
    sysctl_modem_loc_status, sizeof(sysctl_modem_loc_status), "MPSS DMS/UIM/QMI_LOC status (privacy-safe)");
SYSCTL_STRING(_kern_annibale, OID_AUTO, modem_qmi_slots, CTLFLAG_RD | CTLFLAG_LOCKED,
    sysctl_modem_qmi_slots, sizeof(sysctl_modem_qmi_slots), "MPSS QMI service slot states (privacy-safe)");

/* ---- Driver state ---------------------------------------------------------------------------------- */

static LCK_GRP_DECLARE(modem_lck_grp, "annibale-modem");
static LCK_MTX_DECLARE(modem_lock, &modem_lck_grp);
static LCK_MTX_DECLARE(mpss_glink_lock, &modem_lck_grp);

static bool modem_inited;
static uint32_t modem_boot_arg;
/* bb=1: CommCenter's baseband manager talks QMI to the modem through the bridge (iokit/Kernel/AnnibaleBaseband.cpp);
 * the kernel's own UIM, DMS, NAS, WDS and WMS clients then only look their servers up, and DMS only reads the
 * operating mode (annibale_modem_poll.inc). */
static uint32_t modem_bb_arg;
/* DSM 1 & 2 given to the MSA (once per boot, annibale_modem_boot.inc). */
static bool mpss_dsm_assigned;
static volatile uint32_t *smem_base;
static uint64_t smem_phys_active = SM8750_SMEM_PHYS;
static vm_offset_t ipcc_base;
static vm_offset_t tcsr_lock_base;

struct mpss_glink_intent {
	uint32_t id;
	uint32_t size;
	bool     valid;
	bool     busy;
};

static struct {
	uint32_t desc_off, our_q_off, our_q_sz, their_q_off, their_q_sz;
	uint32_t their_cid;
	uint32_t our_features;
	bool     ready, version_sent, agreed, ipcrtr_asked, ipcrtr_ack, ipcrtr_open;
	bool     intents_sent, qrtr_attached, qrtr_hello_pending, logged_stall;
	struct mpss_glink_intent their_intents[MPSS_GLINK_MAX_INTENTS];
	uint32_t their_intent_count;
	uint32_t next_our_iid;
	uint32_t tx_count, rx_count, rx_log_count, open_log_count;
	uint32_t reasm_len, reasm_total;
	bool     reasm_active, reasm_drop;
	uint8_t  reasm_buf[MPSS_GLINK_REASM_MAX];
} mpss_glink = {
	.our_features = GLINK_FEATURE_INTENT_REUSE,
};

struct qmi_svc_slot {
	uint32_t service_id;
	uint32_t node, port;
	bool     online;
	bool     queried;
	uint16_t next_txn;
	struct annibale_qrtr_port *qrtr_port;
};

enum {
	SLOT_UIM = 0, SLOT_DMS = 1, SLOT_NAS = 2, SLOT_WDS = 3,
	SLOT_VOICE = 4, SLOT_WMS = 5, SLOT_LOC = 6, SLOT_WDA = 7, SLOT_DPM = 8, SLOT_IMSS = 9, SLOT_COUNT = 10,
};

static struct qmi_svc_slot qmi_slots[SLOT_COUNT] = {
	[SLOT_UIM]   = { .service_id = QMI_SVC_UIM },
	[SLOT_DMS]   = { .service_id = QMI_SVC_DMS },
	[SLOT_NAS]   = { .service_id = QMI_SVC_NAS },
	[SLOT_WDS]   = { .service_id = QMI_SVC_WDS },
	[SLOT_VOICE] = { .service_id = QMI_SVC_VOICE },
	[SLOT_WMS]   = { .service_id = QMI_SVC_WMS },
	[SLOT_LOC]   = { .service_id = QMI_SVC_LOC },
	[SLOT_WDA]   = { .service_id = QMI_SVC_WDA },
	[SLOT_DPM]   = { .service_id = QMI_SVC_DPM },
	[SLOT_IMSS]  = { .service_id = QMI_SVC_IMSS },
};

static struct annibale_modem_status modem_status = {
	.magic = ANNIBALE_MODEM_MAGIC,
	.state = MODEM_STATE_OFF,
	.rsrp_dbm = -140,
	.mtu = 1500,
	.rat = "None",
};

static uint32_t wds_pkt_handle;
static bool wds_data_wanted = true;
static bool dpm_auto_opened;
static bool dpm_port_ready;
static bool wda_auto_sent, wda_auto_ok, wds_auto_bound, wds_auto_bound_ok;
static bool bb_nas_queried;
static uint8_t imss_q_step;
static uint32_t imss_q_tick;
static uint32_t wds_auto_retry_at, wds_auto_tries;
static uint8_t dms_retry_count;
static uint32_t modem_tick, dms_retry_at_tick, loc_stop_tick;
static bool loc_rev_done, loc_reg_sent, loc_reg_ok, loc_min_retried, loc_probe_started, loc_probe_stopped;
static const uint8_t loc_start_tlvs[] = { 0x01, 0x01, 0x00, 0x01, 0x10, 0x04, 0x00, 0x01, 0, 0, 0,
    0x12, 0x04, 0x00, 0x01, 0, 0, 0, 0x13, 0x04, 0x00, 0xe8, 0x03, 0, 0 };
static const uint8_t loc_stop_tlvs[] = { 0x01, 0x01, 0x00, 0x01 };

/* ---- Low-level MMIO & SMEM helpers ----------------------------------------------------------------- */

static void
modem_sleep_ms(uint32_t ms)
{
	delay_for_interval(ms, NSEC_PER_MSEC);
}

static inline void
mmio_wr(vm_offset_t addr, uint32_t v)
{
	__builtin_arm_dsb(0xf);
	*(volatile uint32_t *)addr = v;
	__builtin_arm_dsb(0xf);
}

static inline uint32_t
smem_rd(uint32_t byte_off)
{
	uint32_t v = smem_base[byte_off / 4];
	__builtin_arm_dsb(0xf);
	return v;
}

static inline void
smem_wr(uint32_t byte_off, uint32_t v)
{
	__builtin_arm_dsb(0xf);
	smem_base[byte_off / 4] = v;
	__builtin_arm_dsb(0xf);
}

static void modem_format_loc_status(char *out, size_t cap, bool loc_reg, bool loc_fb);

static void
modem_sync_sysctls(void)
{
	if (modem_bb_arg != 0) {
		/* Keep legacy annibale-app statusbar hooks passive so native CommCenter drives UI signal/service. */
		sysctl_modem_state = (int)(modem_status.state > MODEM_STATE_GLINK_UP ?
		    MODEM_STATE_GLINK_UP : modem_status.state);
		sysctl_cellular_bars = 0;
		strlcpy(sysctl_cellular_rat, "None", sizeof(sysctl_cellular_rat));
		sysctl_cellular_operator[0] = '\0';
	} else {
		sysctl_modem_state = (int)modem_status.state;
		sysctl_cellular_bars = (int)modem_status.signal_bars;
		strlcpy(sysctl_cellular_rat, modem_status.rat, sizeof(sysctl_cellular_rat));
		strlcpy(sysctl_cellular_operator, modem_status.operator_name, sizeof(sysctl_cellular_operator));
	}
	sysctl_cellular_sim_state = (int)modem_status.sim_state;
	sysctl_cellular_rsrp = (int)modem_status.rsrp_dbm;
	modem_format_loc_status(sysctl_modem_loc_status, sizeof(sysctl_modem_loc_status),
	    loc_reg_ok, loc_min_retried);
	snprintf(sysctl_modem_qmi_slots, sizeof(sysctl_modem_qmi_slots),
	    "uim=%u(%u:%u) dms=%u(%u:%u) nas=%u(%u:%u) wds=%u(%u:%u) voice=%u(%u:%u) wms=%u(%u:%u) loc=%u(%u:%u) wda=%u(%u:%u) dpm=%u(%u:%u) imss=%u(%u:%u)",
	    qmi_slots[SLOT_UIM].online ? 1u : 0u, qmi_slots[SLOT_UIM].node, qmi_slots[SLOT_UIM].port,
	    qmi_slots[SLOT_DMS].online ? 1u : 0u, qmi_slots[SLOT_DMS].node, qmi_slots[SLOT_DMS].port,
	    qmi_slots[SLOT_NAS].online ? 1u : 0u, qmi_slots[SLOT_NAS].node, qmi_slots[SLOT_NAS].port,
	    qmi_slots[SLOT_WDS].online ? 1u : 0u, qmi_slots[SLOT_WDS].node, qmi_slots[SLOT_WDS].port,
	    qmi_slots[SLOT_VOICE].online ? 1u : 0u, qmi_slots[SLOT_VOICE].node, qmi_slots[SLOT_VOICE].port,
	    qmi_slots[SLOT_WMS].online ? 1u : 0u, qmi_slots[SLOT_WMS].node, qmi_slots[SLOT_WMS].port,
	    qmi_slots[SLOT_LOC].online ? 1u : 0u, qmi_slots[SLOT_LOC].node, qmi_slots[SLOT_LOC].port,
	    qmi_slots[SLOT_WDA].online ? 1u : 0u, qmi_slots[SLOT_WDA].node, qmi_slots[SLOT_WDA].port,
	    qmi_slots[SLOT_DPM].online ? 1u : 0u, qmi_slots[SLOT_DPM].node, qmi_slots[SLOT_DPM].port,
	    qmi_slots[SLOT_IMSS].online ? 1u : 0u, qmi_slots[SLOT_IMSS].node, qmi_slots[SLOT_IMSS].port);
}

static uint8_t  slot_nas_4d_tlvs[512];
static uint16_t slot_nas_4d_len;

#define MPSS_RX_PEND_MAX 256u
struct mpss_rx_pkt {
	uint8_t  *data;
	uint32_t  len;
};
static struct mpss_rx_pkt mpss_rx_pend[MPSS_RX_PEND_MAX];
static uint32_t mpss_rx_pend_head, mpss_rx_pend_count;

static void
mpss_glink_reset_pend_locked(void)
{
	while (mpss_rx_pend_count > 0u) {
		struct mpss_rx_pkt *p = &mpss_rx_pend[mpss_rx_pend_head];
		if (p->data != NULL && p->len > 0u) {
			kfree_data(p->data, p->len);
		}
		p->data = NULL;
		p->len = 0u;
		mpss_rx_pend_head = (mpss_rx_pend_head + 1u) % MPSS_RX_PEND_MAX;
		mpss_rx_pend_count--;
	}
	mpss_rx_pend_head = 0u;
}

#include "annibale_modem_proxy.inc"
#include "annibale_modem_boot.inc"
#include "annibale_modem_svc.inc"
extern void annibale_tftp_start(uint32_t instance);
extern void annibale_bb_start(void);
extern void annibale_bb_poll(void);
extern int annibale_bb_pending(void);
extern int annibale_bb_in_call(void);
extern void annibale_bb_modem_reset(void);
extern void annibale_bb_report(void);
extern void annibale_bb_dump_nas(void);
extern void annibale_bb_req_nas33(uint8_t usage_pref, uint8_t srv_domain, uint16_t mode_pref, uint8_t nr5g_disable);
extern void annibale_tftp_poll(void (*rx_poll)(void));
#include "annibale_modem_ssr.inc"

uint64_t annibale_modem_smem_alloc_va(uint32_t item, uint32_t size, volatile void **va_out);
uint64_t annibale_modem_smem_alloc(uint32_t item, uint32_t size);

uint64_t
annibale_modem_smem_alloc_va(uint32_t item, uint32_t size, volatile void **va_out)
{
	if (va_out != NULL) {
		*va_out = NULL;
	}
	if (smem_base == NULL) {
		smem_base = (volatile uint32_t *)ml_io_map_unmappable(SM8750_SMEM_PHYS, SM8750_SMEM_SIZE, VM_WIMG_WCOMB);
	}
	if (smem_base == NULL || size == 0u) {
		return 0ULL;
	}
	uint32_t off = smem_alloc_mpss_item(item, size);
	if (off == 0u) {
		printf("annibale-modem: smem_alloc item=%#x sz=%#x FAILED\n", item, size);
		return 0ULL;
	}
	if (va_out != NULL) {
		*va_out = (volatile void *)((volatile uint8_t *)smem_base + off);
	}
	uint64_t pa = smem_phys_active + (uint64_t)off;
	printf("annibale-modem: smem_alloc item=%#x sz=%#x phys=%#llx\n", item, size, pa);
	return pa;
}

uint64_t
annibale_modem_smem_alloc(uint32_t item, uint32_t size)
{
	return annibale_modem_smem_alloc_va(item, size, NULL);
}

/* ---- SMEM GLINK IPCRTR transport with MPSS (partition 0 <-> 1) ------------------------------------- */

static void mpss_glink_drain_locked(void);

static int
mpss_qrtr_send(const void *data, uint32_t length)
{
	uint32_t iid = 0;
	uint8_t *frame;
	bool sent, got_intent;

	lck_mtx_lock(&mpss_glink_lock);
	if (!mpss_glink.ipcrtr_open) {
		lck_mtx_unlock(&mpss_glink_lock);
		return ENOTCONN;
	}
	got_intent = mpss_glink_take_intent(length, &iid);
	if (!got_intent) {
		mpss_glink_drain_locked();
		got_intent = mpss_glink_take_intent(length, &iid);
	}
	if (!got_intent) {
		uint32_t waits = 0;
		mpss_glink_write_raw(GLINK_CMD_RX_INTENT_REQ, GLINK_OUR_CID, length, NULL, 0);
		while (waits < 100u) {
			waits++;
			lck_mtx_unlock(&mpss_glink_lock);
			modem_sleep_ms(2);
			lck_mtx_lock(&mpss_glink_lock);
			if (!mpss_glink.ipcrtr_open) {
				lck_mtx_unlock(&mpss_glink_lock);
				return ENOTCONN;
			}
			mpss_glink_drain_locked();
			got_intent = mpss_glink_take_intent(length, &iid);
			if (got_intent) {
				break;
			}
		}
		printf("annibale-modem: mpss_qrtr_send intent wait=%u len=%u ok=%d\n",
		    waits, length, got_intent ? 1 : 0);
		if (!got_intent) {
			lck_mtx_unlock(&mpss_glink_lock);
			return EAGAIN;
		}
	}
	frame = kalloc_data(8u + length, Z_WAITOK);
	if (frame == NULL) {
		mpss_glink_complete_intent(iid, true);
		lck_mtx_unlock(&mpss_glink_lock);
		return ENOMEM;
	}
	memcpy(frame, &length, 4u);
	bzero(frame + 4, 4u);
	memcpy(frame + 8, data, length);
	sent = mpss_glink_write_raw(GLINK_CMD_TX_DATA, GLINK_OUR_CID, iid, frame, 8u + length);
	kfree_data(frame, 8u + length);
	if (!sent) {
		mpss_glink_complete_intent(iid, true);
		printf("annibale-modem: mpss_qrtr_send write_raw failed len=%u\n", length);
	}
	lck_mtx_unlock(&mpss_glink_lock);
	return sent ? 0 : EIO;
}

static void
mpss_glink_drain_locked(void)
{
	uint32_t tail, head;
	bool stop_loop = false;

	if (!mpss_glink.ready && !mpss_glink_locate_queues()) {
		return;
	}
	tail = smem_rd(mpss_glink.desc_off + 8u);
	head = smem_rd(mpss_glink.desc_off + 12u);
	if (tail >= mpss_glink.their_q_sz || head >= mpss_glink.their_q_sz) {
		if (head < mpss_glink.their_q_sz) {
			smem_wr(mpss_glink.desc_off + 8u, head);
			(void)smem_rd(mpss_glink.desc_off + 8u);
		}
		return;
	}
	while (!stop_loop && tail != head && tail < mpss_glink.their_q_sz && head < mpss_glink.their_q_sz) {
		uint32_t w0 = smem_rd(mpss_glink.their_q_off + tail);
		uint32_t w1 = smem_rd(mpss_glink.their_q_off + ((tail + 4u) % mpss_glink.their_q_sz));
		uint16_t cmd = (uint16_t)(w0 & 0xffffu);
		uint16_t p1 = (uint16_t)(w0 >> 16);
		uint32_t p2 = w1;

		tail = (tail + 8u) % mpss_glink.their_q_sz;
		mpss_glink.rx_count++;
		if (mpss_glink.rx_log_count < 32u) {
			mpss_glink.rx_log_count++;
			printf("annibale-modem: GLINK rx #%u cmd=%u p1=%u p2=%#x\n",
			    mpss_glink.rx_count, cmd, p1, p2);
		}

		switch (cmd) {
		case GLINK_CMD_VERSION:
			mpss_glink_write_raw(GLINK_CMD_VERSION_ACK, p1, p2 & mpss_glink.our_features, NULL, 0);
			if (!mpss_glink.version_sent) {
				mpss_glink.version_sent = mpss_glink_write_raw(GLINK_CMD_VERSION, 1u,
				    mpss_glink.our_features, NULL, 0);
			}
			break;
		case GLINK_CMD_VERSION_ACK:
			if (p1 == 1u && (p2 & mpss_glink.our_features) != mpss_glink.our_features) {
				mpss_glink.our_features &= p2;
				mpss_glink_write_raw(GLINK_CMD_VERSION, 1u, mpss_glink.our_features, NULL, 0);
			} else {
				mpss_glink.agreed = true;
				if (!mpss_glink.ipcrtr_asked) {
					mpss_glink.ipcrtr_asked = true;
					mpss_glink_write_raw(GLINK_CMD_OPEN, GLINK_OUR_CID, 7u, "IPCRTR", 7u);
				}
			}
			break;
		case GLINK_CMD_OPEN: {
			char cname[32] = { 0 };
			uint32_t nlen = p2 & 0xffffu;
			uint32_t aligned_len = (nlen + 7u) & ~7u;

			if (nlen == 0 || aligned_len > mpss_glink.their_q_sz) {
				printf("annibale-modem: GLINK OPEN bad nlen=%u (resync tail=%u->%u)\n", nlen, tail, head);
				tail = head;
				stop_loop = true;
				break;
			}
			for (uint32_t i = 0; i < aligned_len && i < sizeof(cname) - 1u; i += 4u) {
				uint32_t cw = smem_rd(mpss_glink.their_q_off + ((tail + i) % mpss_glink.their_q_sz));
				uint32_t take = (sizeof(cname) - 1u - i >= 4u) ? 4u : (sizeof(cname) - 1u - i);
				memcpy(cname + i, &cw, take);
			}
			cname[nlen < sizeof(cname) ? nlen : sizeof(cname) - 1u] = '\0';
			tail = (tail + aligned_len) % mpss_glink.their_q_sz;
			if (mpss_glink.open_log_count < 24u) {
				mpss_glink.open_log_count++;
				printf("annibale-modem: GLINK open rcid=%u name=%s (nlen=%u)\n", p1, cname, nlen);
			}
			mpss_glink_write_raw(GLINK_CMD_OPEN_ACK, p1, 0, NULL, 0);
			if (strcmp(cname, "IPCRTR") == 0) {
				mpss_glink.their_cid = p1;
				if (!mpss_glink.ipcrtr_asked) {
					mpss_glink.ipcrtr_asked = true;
					mpss_glink_write_raw(GLINK_CMD_OPEN, GLINK_OUR_CID, 7u, "IPCRTR", 7u);
				}
				if (mpss_glink.ipcrtr_ack && !mpss_glink.ipcrtr_open) {
					mpss_glink.ipcrtr_open = true;
					mpss_glink_queue_intents();
					if (mpss_glink.their_intent_count == 0) {
						mpss_glink_write_raw(GLINK_CMD_RX_INTENT_REQ, GLINK_OUR_CID, 0x800u, NULL, 0);
					}
					stop_loop = true;
				}
			}
			break;
		}
		case GLINK_CMD_OPEN_ACK:
			if (p1 == GLINK_OUR_CID) {
				mpss_glink.ipcrtr_ack = true;
				if (mpss_glink.their_cid != 0 && !mpss_glink.ipcrtr_open) {
					mpss_glink.ipcrtr_open = true;
					mpss_glink_queue_intents();
					if (mpss_glink.their_intent_count == 0) {
						mpss_glink_write_raw(GLINK_CMD_RX_INTENT_REQ, GLINK_OUR_CID, 0x800u, NULL, 0);
					}
					stop_loop = true;
				}
			}
			break;
		case GLINK_CMD_INTENT:
			if (p2 > 64u || p2 * 8u > mpss_glink.their_q_sz) {
				printf("annibale-modem: GLINK INTENT bad count=%u (resync tail=%u->%u)\n", p2, tail, head);
				tail = head;
				stop_loop = true;
				break;
			}
			for (uint32_t i = 0; i < p2; i++) {
				uint32_t sz = smem_rd(mpss_glink.their_q_off + ((tail + i * 8u) % mpss_glink.their_q_sz));
				uint32_t id = smem_rd(mpss_glink.their_q_off + ((tail + i * 8u + 4u) % mpss_glink.their_q_sz));
				if (p1 == mpss_glink.their_cid && mpss_glink.their_cid != 0) {
					mpss_glink_add_intent(id, sz);
				}
			}
			tail = (tail + p2 * 8u) % mpss_glink.their_q_sz;
			break;
		case GLINK_CMD_RX_DONE:
		case GLINK_CMD_RX_DONE_REUSE:
			if (p1 == mpss_glink.their_cid && mpss_glink.their_cid != 0) {
				mpss_glink_complete_intent(p2, cmd == GLINK_CMD_RX_DONE_REUSE);
			}
			break;
		case GLINK_CMD_RX_INTENT_REQ:
			if (p1 == mpss_glink.their_cid && mpss_glink.their_cid != 0) {
				if (!mpss_glink.intents_sent) {
					mpss_glink_queue_intents();
				} else if (p2 > 0x4400u && p2 <= 0x8000u) {
					uint32_t pair[2] = { p2, ++mpss_glink.next_our_iid };
					mpss_glink_write_raw(GLINK_CMD_INTENT, GLINK_OUR_CID, 1u, pair, sizeof(pair));
				}
				mpss_glink_write_raw(GLINK_CMD_RX_INTENT_REQ_ACK, GLINK_OUR_CID, 1u, NULL, 0);
			}
			break;
		case GLINK_CMD_RX_INTENT_REQ_ACK:
		case GLINK_CMD_CLOSE_ACK:
		case GLINK_CMD_SIGNALS:
			break;
		case GLINK_CMD_READ_NOTIF:
			ipcc_ring_mpss(IPCC_SIG_GLINK);
			break;
		case GLINK_CMD_TX_SHORT_DATA:
			tail = (tail + 16u) % mpss_glink.their_q_sz;
			break;
		case GLINK_CMD_TX_DATA:
		case GLINK_CMD_TX_DATA_CONT: {
			uint32_t frag_sz = smem_rd(mpss_glink.their_q_off + tail);
			uint32_t left_sz = smem_rd(mpss_glink.their_q_off + ((tail + 4u) % mpss_glink.their_q_sz));
			uint32_t aligned_frag = (frag_sz + 7u) & ~7u;

			tail = (tail + 8u) % mpss_glink.their_q_sz;
			if (aligned_frag > mpss_glink.their_q_sz) {
				printf("annibale-modem: GLINK TX_DATA bad frag=%u left=%u (resync tail=%u->%u)\n",
				    frag_sz, left_sz, tail, head);
				tail = head;
				stop_loop = true;
				break;
			}
			if (p1 == mpss_glink.their_cid && mpss_glink.their_cid != 0) {
				if (cmd == GLINK_CMD_TX_DATA) {
					uint64_t total = (uint64_t)frag_sz + (uint64_t)left_sz;
					mpss_glink.reasm_active = true;
					mpss_glink.reasm_len = 0;
					mpss_glink.reasm_total = (uint32_t)total;
					mpss_glink.reasm_drop = (total == 0 || total > MPSS_GLINK_REASM_MAX);
				}
				if (mpss_glink.reasm_active && !mpss_glink.reasm_drop) {
					if ((uint64_t)mpss_glink.reasm_len + (uint64_t)frag_sz > (uint64_t)mpss_glink.reasm_total ||
					    (uint64_t)mpss_glink.reasm_len + (uint64_t)frag_sz > MPSS_GLINK_REASM_MAX) {
						mpss_glink.reasm_drop = true;
					} else {
						for (uint32_t i = 0; i < frag_sz; i += 4u) {
							uint32_t dw = smem_rd(mpss_glink.their_q_off + ((tail + i) % mpss_glink.their_q_sz));
							uint32_t take = (frag_sz - i >= 4u) ? 4u : (frag_sz - i);
							memcpy(mpss_glink.reasm_buf + mpss_glink.reasm_len + i, &dw, take);
						}
						mpss_glink.reasm_len += frag_sz;
					}
				}
				tail = (tail + aligned_frag) % mpss_glink.their_q_sz;
				smem_wr(mpss_glink.desc_off + 8u, tail);
				(void)smem_rd(mpss_glink.desc_off + 8u);
				if (left_sz == 0) {
					uint32_t pkt_len = (!mpss_glink.reasm_drop && mpss_glink.reasm_active &&
					    mpss_glink.reasm_len == mpss_glink.reasm_total) ? mpss_glink.reasm_len : 0u;
					uint8_t *pkt = NULL;

					if (pkt_len > 0) {
						pkt = kalloc_data(pkt_len, Z_NOWAIT);
						if (pkt == NULL) {
							pkt = kalloc_data(pkt_len, Z_WAITOK);
						}
						if (pkt != NULL) {
							memcpy(pkt, mpss_glink.reasm_buf, pkt_len);
						} else {
							printf("annibale-modem: GLINK rx alloc failed (%u B) - dropped\n", pkt_len);
						}
					} else if (mpss_glink.reasm_drop) {
						printf("annibale-modem: GLINK rx reasm drop total=%u len=%u\n",
						    mpss_glink.reasm_total, mpss_glink.reasm_len);
					}
					mpss_glink.reasm_active = false;
					if ((mpss_glink.our_features & GLINK_FEATURE_INTENT_REUSE) != 0) {
						mpss_glink_write_raw(GLINK_CMD_RX_DONE_REUSE, GLINK_OUR_CID, p2, NULL, 0);
					} else {
						uint32_t pair[2] = { 0x4400u, ++mpss_glink.next_our_iid };
						mpss_glink_write_raw(GLINK_CMD_RX_DONE, GLINK_OUR_CID, p2, NULL, 0);
						mpss_glink_write_raw(GLINK_CMD_INTENT, GLINK_OUR_CID, 1u, pair, sizeof(pair));
					}
					if (pkt != NULL) {
						if (mpss_rx_pend_count < MPSS_RX_PEND_MAX) {
							uint32_t slot = (mpss_rx_pend_head + mpss_rx_pend_count) % MPSS_RX_PEND_MAX;
							mpss_rx_pend[slot].data = pkt;
							mpss_rx_pend[slot].len = pkt_len;
							mpss_rx_pend_count++;
						} else {
							kfree_data(pkt, pkt_len);
							printf("annibale-modem: GLINK rx pending queue full, dropped %u B\n", pkt_len);
						}
					}
				}
				tail = smem_rd(mpss_glink.desc_off + 8u);
				head = smem_rd(mpss_glink.desc_off + 12u);
				continue;
			}
			tail = (tail + aligned_frag) % mpss_glink.their_q_sz;
			break;
		}
		case GLINK_CMD_CLOSE:
			mpss_glink_write_raw(GLINK_CMD_CLOSE_ACK, p1, 0, NULL, 0);
			break;
		default:
			printf("annibale-modem: GLINK unknown cmd=%u p1=%u p2=%#x (resync tail=%u->%u)\n",
			    cmd, p1, p2, tail, head);
			tail = head;
			stop_loop = true;
			break;
		}
		smem_wr(mpss_glink.desc_off + 8u, tail);
		(void)smem_rd(mpss_glink.desc_off + 8u);
		head = smem_rd(mpss_glink.desc_off + 12u);
	}
}

static void
mpss_glink_poll_rx(void)
{
	lck_mtx_lock(&mpss_glink_lock);
	mpss_glink_drain_locked();
	while (mpss_rx_pend_count > 0u) {
		uint8_t *pkt = mpss_rx_pend[mpss_rx_pend_head].data;
		uint32_t pkt_len = mpss_rx_pend[mpss_rx_pend_head].len;
		mpss_rx_pend[mpss_rx_pend_head].data = NULL;
		mpss_rx_pend[mpss_rx_pend_head].len = 0;
		mpss_rx_pend_head = (mpss_rx_pend_head + 1u) % MPSS_RX_PEND_MAX;
		mpss_rx_pend_count--;
		lck_mtx_unlock(&mpss_glink_lock);
		annibale_qrtr_input(pkt, pkt_len);
		kfree_data(pkt, pkt_len);
		lck_mtx_lock(&mpss_glink_lock);
		mpss_glink_drain_locked();
	}
	lck_mtx_unlock(&mpss_glink_lock);
}

/* ---- QMI Client State Machine (UIM, DMS, NAS, WDS, Voice, WMS) ------------------------------------- */

static int
modem_qmi_send(unsigned slot_idx, uint16_t msg_id, const void *tlvs, uint16_t tlv_len)
{
	struct qmi_svc_slot *s = &qmi_slots[slot_idx];
	uint8_t buf[512];
	size_t n;

	if (!s->online || s->qrtr_port == NULL) {
		return ENOTCONN;
	}
	if (++s->next_txn == 0) {
		s->next_txn = 1;
	}
	n = annibale_qmi_encode_msg(buf, sizeof(buf), 0x00, s->next_txn, msg_id, tlvs, tlv_len);
	if (n == 0) {
		return EINVAL;
	}
	return annibale_qrtr.send(s->qrtr_port, s->node, s->port, buf, n);
}

static const char *
modem_rat_to_string(uint8_t rat_code)
{
	if (rat_code == 0x0c) return "5G";
	if (rat_code == 0x05 || rat_code == 0x0b) return "3G";
	if (rat_code == 0x04) return "GSM";
	return "LTE";
}

#include "annibale_modem_poll.inc"

static void
modem_qmi_rx_cb(void *context, uint32_t from_node, uint32_t from_port, const void *data, size_t size)
{
	unsigned slot_idx = (unsigned)(uintptr_t)context;
	const uint8_t *buf = data;
	uint8_t qmi_flags;
	uint16_t txn_id, msg_id, tlv_len;
	const uint8_t *tlvs;

	(void)from_node;
	(void)from_port;
	if (slot_idx >= SLOT_COUNT || size < 7) {
		return;
	}
	qmi_flags = buf[0];
	txn_id = (uint16_t)(buf[1] | (buf[2] << 8));
	msg_id = (uint16_t)(buf[3] | (buf[4] << 8));
	tlv_len = (uint16_t)(buf[5] | (buf[6] << 8));
	if ((size_t)7 + tlv_len > size) {
		return;
	}
	tlvs = buf + 7;

	lck_mtx_lock(&modem_lock);
	switch (slot_idx) {
	case SLOT_UIM:
		modem_uim_handle_rx(qmi_flags, msg_id, tlvs, tlv_len, &modem_status.sim_state);
		break;
	case SLOT_DMS: {
		static bool uim_requeried_online;
		uint8_t mode = 0;
		bool want_online = false, requery = false;
		modem_dms_handle_rx(qmi_flags, msg_id, tlvs, tlv_len, &mode, &want_online, &requery);
		if (msg_id == QMI_DMS_GET_OPERATING_MODE && !want_online && mode == 0 &&
		    !uim_requeried_online && qmi_slots[SLOT_UIM].online) {
			uim_requeried_online = true;
			qmi_slots[SLOT_UIM].queried = false;
		}
		if (want_online && (modem_bb_arg == 0 || mode == 5u) && dms_retry_count < 4u) {
			static const uint8_t online_tlv[] = { 0x01, 0x01, 0x00, 0x00 };
			if (modem_qmi_send(SLOT_DMS, QMI_DMS_SET_OPERATING_MODE, online_tlv, sizeof(online_tlv)) == 0) {
				dms_retry_count++;
			}
		}
		if (requery) {
			qmi_slots[SLOT_DMS].queried = false;
			dms_retry_at_tick = modem_tick + 80u;
		}
		break;
	}
	case SLOT_NAS: {
		uint16_t res_len = 0;
		const uint8_t *res_v = annibale_qmi_find_tlv(tlvs, tlv_len, 0x02, &res_len);
		uint16_t qres = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[0] | (res_v[1] << 8)) : 0u;
		uint16_t qerr = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[2] | (res_v[3] << 8)) : 0u;

		if (msg_id == QMI_NAS_GET_SERVING_SYSTEM || msg_id == QMI_NAS_GET_HOME_NETWORK) {
			uint8_t reg = 0, rat = 0;
			uint16_t mcc = 0, mnc = 0;
			if (annibale_qmi_nas_parse_serving(tlvs, tlv_len, &reg, &rat, &mcc, &mnc,
			    modem_status.operator_name, sizeof(modem_status.operator_name))) {
				modem_status.reg_state = reg;
				if (mcc != 0) {
					modem_status.mcc = mcc;
					modem_status.mnc = mnc;
				}
				if (rat != 0) {
					strlcpy(modem_status.rat, modem_rat_to_string(rat), sizeof(modem_status.rat));
				}
				if (reg == 1 && modem_status.state < MODEM_STATE_REGISTERED) {
					modem_status.state = MODEM_STATE_REGISTERED;
				}
				printf("annibale-modem: QMI NAS reg=%u rat=%s mcc=%u mnc=%u oper=%s\n",
				    reg, modem_status.rat, modem_status.mcc, modem_status.mnc, modem_status.operator_name);
			} else {
				char hx[40];
				size_t ho = 0;
				uint16_t lim = tlv_len < 16u ? tlv_len : 16u;
				for (uint16_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
					snprintf(hx + ho, sizeof(hx) - ho, "%02x", tlvs[i]);
					ho += 2u;
				}
				hx[ho] = '\0';
				printf("annibale-modem: QMI NAS msg=%#x tlv_len=%u res=%u err=%#x parse_serving=0 hex=%s\n",
				    msg_id, tlv_len, qres, qerr, hx);
			}
		} else if (msg_id == QMI_NAS_GET_SYS_INFO) {
			static const char hx[] = "0123456789abcdef";
			uint16_t clen = tlv_len < sizeof(slot_nas_4d_tlvs) ? tlv_len : (uint16_t)sizeof(slot_nas_4d_tlvs);
			if (clen > 0u) {
				memcpy(slot_nas_4d_tlvs, tlvs, clen);
				slot_nas_4d_len = clen;
			}
			printf("annibale-modem: QMI NAS sys_info res=%u err=%#x tlv_len=%u\n",
			    qres, qerr, tlv_len);
			for (size_t off = 0; off + 3u <= tlv_len; ) {
				uint8_t tag = tlvs[off];
				uint16_t vlen = (uint16_t)(tlvs[off + 1u] | (tlvs[off + 2u] << 8));
				const uint8_t *val = tlvs + off + 3u;
				if (off + 3u + vlen > tlv_len) {
					break;
				}
				uint16_t lim = vlen < 48u ? vlen : 48u;
				char hexbuf[48u * 2u + 1u];
				for (uint16_t i = 0; i < lim; i++) {
					hexbuf[i * 2u] = hx[(val[i] >> 4) & 0xfu];
					hexbuf[i * 2u + 1u] = hx[val[i] & 0xfu];
				}
				hexbuf[lim * 2u] = '\0';
				printf("annibale-modem: QMI NAS sys_info tag=0x%02x len=%u hex=%s\n",
				    tag, vlen, hexbuf);
				off += 3u + vlen;
			}
		} else if (msg_id == QMI_NAS_GET_SYS_SEL_PREF) {
			uint16_t l11 = 0, l12 = 0, l16 = 0, l17 = 0;
			const uint8_t *v11 = annibale_qmi_find_tlv(tlvs, tlv_len, 0x11u, &l11);
			const uint8_t *v12 = annibale_qmi_find_tlv(tlvs, tlv_len, 0x12u, &l12);
			const uint8_t *v16 = annibale_qmi_find_tlv(tlvs, tlv_len, 0x16u, &l16);
			const uint8_t *v17 = annibale_qmi_find_tlv(tlvs, tlv_len, 0x17u, &l17);
			uint16_t mode_pref = (v11 != NULL && l11 >= 2u) ? (uint16_t)(v11[0] | (v11[1] << 8)) : 0xffffu;
			uint8_t net_sel = (v16 != NULL && l16 >= 1u) ? v16[0] : 0xffu;
			uint32_t srv_dom = (v17 != NULL && l17 >= 4u) ?
			    (uint32_t)(v17[0] | (v17[1] << 8) | (v17[2] << 16) | (v17[3] << 24)) : 0xffffffffu;
			uint64_t band_pref = 0;
			if (v12 != NULL && l12 >= 8u) {
				memcpy(&band_pref, v12, 8u);
			}
			printf("annibale-modem: QMI NAS sys_sel_pref res=%u err=%#x mode=%#x net_sel=%u srv_dom=%#x band=%#llx\n",
			    qres, qerr, mode_pref, net_sel, srv_dom, band_pref);
		} else if (msg_id == QMI_NAS_GET_SIG_INFO || msg_id == QMI_NAS_SIG_INFO_IND ||
		    msg_id == QMI_NAS_GET_SIGNAL_STRENGTH) {
			int16_t rsrp = -140;
			uint8_t bars = 0, rat = 0;
			bool ok = annibale_qmi_nas_parse_signal(tlvs, tlv_len, &rsrp, &bars, &rat);
			if (ok) {
				modem_status.rsrp_dbm = rsrp;
				modem_status.signal_bars = bars;
				if (rat != 0) {
					strlcpy(modem_status.rat, modem_rat_to_string(rat), sizeof(modem_status.rat));
				}
			}
			printf("annibale-modem: QMI NAS sig msg=%#x ok=%d res=%u err=%#x tlv_len=%u rsrp=%d bars=%u rat=%u\n",
			    msg_id, ok ? 1 : 0, qres, qerr, tlv_len, rsrp, bars, rat);
		}
		break;
	}
	case SLOT_WDS: {
		uint16_t res_len = 0;
		const uint8_t *res_v = annibale_qmi_find_tlv(tlvs, tlv_len, 0x02, &res_len);
		uint16_t qres = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[0] | (res_v[1] << 8)) : 0u;
		uint16_t qerr = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[2] | (res_v[3] << 8)) : 0u;

		if (msg_id == QMI_WDS_BIND_MUX_DATA_PORT) {
			printf("annibale-modem: QMI WDS BIND_MUX res=%u err=%#x tlv_len=%u\n",
			    qres, qerr, tlv_len);
			if (qres == 0u) {
				wds_auto_bound_ok = true;
				static const uint8_t start_tlvs[] = { 0x19, 0x01, 0x00, 0x04 };
				int s_err = modem_qmi_send(SLOT_WDS, QMI_WDS_START_NET_IF, start_tlvs, sizeof(start_tlvs));
				printf("annibale-modem: WDS START_NET_IF sent after BIND_MUX (err=%d)\n", s_err);
			}
		} else if (msg_id == QMI_WDS_START_NET_IF) {
			uint16_t len = 0, cer_len = 0, vcer_len = 0;
			const uint8_t *v = annibale_qmi_find_tlv(tlvs, tlv_len, 0x01, &len);
			const uint8_t *cer = annibale_qmi_find_tlv(tlvs, tlv_len, 0x10, &cer_len);
			const uint8_t *vcer = annibale_qmi_find_tlv(tlvs, tlv_len, 0x11, &vcer_len);
			uint16_t cer_val = (cer != NULL && cer_len >= 2u) ? (uint16_t)(cer[0] | (cer[1] << 8)) : 0u;
			uint16_t vtype = (vcer != NULL && vcer_len >= 4u) ? (uint16_t)(vcer[0] | (vcer[1] << 8)) : 0u;
			uint16_t vreason = (vcer != NULL && vcer_len >= 4u) ? (uint16_t)(vcer[2] | (vcer[3] << 8)) : 0u;
			if (v != NULL && len >= 4) {
				memcpy(&wds_pkt_handle, v, 4);
			}
			printf("annibale-modem: QMI WDS msg=%#x res=%u err=%#x tlv_len=%u handle=%#x cer=%u vcer=(%u,%u)\n",
			    msg_id, qres, qerr, tlv_len, wds_pkt_handle, cer_val, vtype, vreason);
			if (qres == 0u) {
				static const uint8_t rt_tlvs[] = { 0x10, 0x04, 0x00, 0x10, 0x23, 0x00, 0x00 };
				(void)modem_qmi_send(SLOT_WDS, QMI_WDS_GET_RUNTIME_SETTINGS, rt_tlvs, sizeof(rt_tlvs));
			} else if (wds_pkt_handle == 0u && wds_auto_tries < 15u) {
				wds_auto_retry_at = modem_tick + 120u;
			}
		} else if (msg_id == QMI_WDS_GET_RUNTIME_SETTINGS) {
			uint32_t ip = 0, gw = 0, mask = 0, d1 = 0, d2 = 0, mtu = 1500;
			bool ok = annibale_qmi_wds_parse_runtime(tlvs, tlv_len, &ip, &gw, &mask, &d1, &d2, &mtu);
			printf("annibale-modem: QMI WDS msg=%#x res=%u err=%#x tlv_len=%u handle=%#x ok=%d ip=%#x gw=%#x dns=%#x mtu=%u\n",
			    msg_id, qres, qerr, tlv_len, wds_pkt_handle, ok ? 1 : 0, ip, gw, d1, mtu);
			if (ok) {
				modem_status.ipv4_addr = ip;
				modem_status.ipv4_gw = gw;
				modem_status.ipv4_dns1 = d1;
				modem_status.ipv4_dns2 = d2;
				modem_status.mtu = mtu;
				modem_status.state = MODEM_STATE_DATA_CONNECTED;
				modem_sync_sysctls();
				lck_mtx_unlock(&modem_lock);
				annibale_ipa_configure_v4(ip, gw, mask, d1, d2, mtu);
				return;
			}
		} else {
			printf("annibale-modem: QMI WDS msg=%#x res=%u err=%#x tlv_len=%u handle=%#x\n",
			    msg_id, qres, qerr, tlv_len, wds_pkt_handle);
		}
		break;
	}
	case SLOT_VOICE:
		modem_voice_handle_rx(msg_id, tlvs, tlv_len, &modem_status.call_state);
		break;
	case SLOT_WMS:
		modem_wms_handle_rx(qmi_flags, msg_id, tlvs, tlv_len,
		    &modem_status.sms_received, &modem_status.sms_sent);
		break;
	case SLOT_LOC: {
		bool rev_done = false, retry_min = false;
		modem_loc_handle_rx(qmi_flags, txn_id, msg_id, tlvs, tlv_len, &rev_done, &loc_reg_ok, &retry_min);
		if (rev_done) {
			loc_rev_done = true;
		}
		if (loc_rev_done && !loc_reg_sent) {
			/* The event mask, then who registers: clientStrId "gps" and clientType 1. Without the
			 * two the engine refuses the registration (error 48, then 3). */
			static const uint8_t loc_reg_tlvs[] = { 0x01, 0x08, 0x00, 0x87, 0x01, 0, 0, 0, 0, 0, 0,
				0x10, 0x04, 0x00, 'g', 'p', 's', 0, 0x11, 0x04, 0x00, 0x01, 0, 0, 0 };
			loc_reg_sent = true;
			if (modem_qmi_send(SLOT_LOC, QMI_LOC_REG_EVENTS, loc_reg_tlvs, sizeof(loc_reg_tlvs)) == 0) {
				printf("annibale-modem: QMI LOC REG_EVENTS mask=0x187\n");
			}
		}
		if (retry_min && !loc_min_retried) {
			static const uint8_t min_tlvs[] = { 0x01, 0x08, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0,
				0x10, 0x04, 0x00, 'g', 'p', 's', 0, 0x11, 0x04, 0x00, 0x01, 0, 0, 0 };
			loc_min_retried = true;
			if (modem_qmi_send(SLOT_LOC, QMI_LOC_REG_EVENTS, min_tlvs, sizeof(min_tlvs)) == 0) {
				printf("annibale-modem: QMI LOC fallback REG_EVENTS mask=0x01\n");
			}
		}
		break;
	}
	case SLOT_WDA: {
		uint16_t res_len = 0;
		const uint8_t *res_v = annibale_qmi_find_tlv(tlvs, tlv_len, 0x02, &res_len);
		uint16_t qres = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[0] | (res_v[1] << 8)) : 0u;
		uint16_t qerr = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[2] | (res_v[3] << 8)) : 0u;
		char hx[104];
		size_t ho = 0;
		uint16_t lim = tlv_len < 48u ? tlv_len : 48u;
		for (uint16_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
			snprintf(hx + ho, sizeof(hx) - ho, "%02x", tlvs[i]);
			ho += 2u;
		}
		hx[ho] = '\0';
		if (msg_id == QMI_WDA_SET_DATA_FORMAT && qres == 0u) {
			wda_auto_ok = true;
		}
		printf("annibale-modem: QMI WDA msg=%#x txn=%u res=%u err=%#x tlv_len=%u tlvs=%s\n",
		    msg_id, txn_id, qres, qerr, tlv_len, hx);
		break;
	}
	case SLOT_DPM: {
		uint16_t res_len = 0;
		const uint8_t *res_v = annibale_qmi_find_tlv(tlvs, tlv_len, 0x02, &res_len);
		uint16_t qres = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[0] | (res_v[1] << 8)) : 0u;
		uint16_t qerr = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[2] | (res_v[3] << 8)) : 0u;
		char hx[104];
		size_t ho = 0;
		uint16_t lim = tlv_len < 48u ? tlv_len : 48u;
		for (uint16_t i = 0; i < lim && ho + 3u < sizeof(hx); i++) {
			snprintf(hx + ho, sizeof(hx) - ho, "%02x", tlvs[i]);
			ho += 2u;
		}
		hx[ho] = '\0';
		if (msg_id == QMI_DPM_OPEN_PORT && qres == 0) {
			dpm_port_ready = true;
		}
		printf("annibale-modem: QMI DPM msg=%#x txn=%u res=%u err=%#x tlv_len=%u tlvs=%s\n",
		    msg_id, txn_id, qres, qerr, tlv_len, hx);
		break;
	}
	case SLOT_IMSS: {
		uint16_t res_len = 0;
		const uint8_t *res_v = annibale_qmi_find_tlv(tlvs, tlv_len, 0x02, &res_len);
		uint16_t qres = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[0] | (res_v[1] << 8)) : 0u;
		uint16_t qerr = (res_v != NULL && res_len >= 4u) ? (uint16_t)(res_v[2] | (res_v[3] << 8)) : 0u;
		printf("annibale-modem: IMSS step=%u msg=0x%04x res=%u err=0x%x\n",
		    (unsigned)imss_q_step, msg_id, qres, qerr);
		if (imss_q_step >= 1u && imss_q_step <= 4u) {
			imss_q_tick = modem_tick;
		}
		break;
	}
	}
	modem_sync_sysctls();
	lck_mtx_unlock(&modem_lock);
}

static void
modem_qmi_server_cb(void *context, bool arrived, uint32_t service, uint32_t svc_version,
    uint32_t instance, uint32_t node, uint32_t port)
{
	unsigned slot_idx = (unsigned)(uintptr_t)context;

	(void)svc_version;
	(void)instance;
	if (slot_idx >= SLOT_COUNT) {
		return;
	}
	lck_mtx_lock(&modem_lock);
	if (arrived) {
		qmi_slots[slot_idx].node = node;
		qmi_slots[slot_idx].port = port;
		qmi_slots[slot_idx].online = true;
		qmi_slots[slot_idx].queried = false;
		if (modem_status.state < MODEM_STATE_QMI_READY) {
			modem_status.state = MODEM_STATE_QMI_READY;
		}
		printf("annibale-modem: QMI service 0x%02x online at node %u port %u\n", service, node, port);
	} else if (qmi_slots[slot_idx].node == node && qmi_slots[slot_idx].port == port) {
		qmi_slots[slot_idx].online = false;
		qmi_slots[slot_idx].queried = false;
	}
	modem_sync_sysctls();
	lck_mtx_unlock(&modem_lock);
}

static void
modem_open_qmi_clients(void)
{
	for (unsigned i = 0; i < SLOT_COUNT; i++) {
		if (qmi_slots[i].qrtr_port == NULL) {
			qmi_slots[i].qrtr_port = annibale_qrtr.open(modem_qmi_rx_cb, modem_qmi_server_cb, (void *)(uintptr_t)i);
			if (qmi_slots[i].qrtr_port != NULL) {
				annibale_qrtr.lookup(qmi_slots[i].qrtr_port, qmi_slots[i].service_id, 0, 0);
			}
		}
	}
}

/* ---- Voice & SMS action helpers -------------------------------------------------------------------- */

static int
modem_voice_action(const struct annibale_modem_voice_cmd *cmd)
{
	if (cmd == NULL) {
		return EINVAL;
	}
	if (cmd->action == 1) {
		uint8_t tlv[36];
		size_t nlen = strnlen(cmd->number, sizeof(cmd->number) - 1);
		if (nlen == 0) {
			return EINVAL;
		}
		tlv[0] = 0x01;
		tlv[1] = (uint8_t)nlen;
		tlv[2] = 0x00;
		memcpy(tlv + 3, cmd->number, nlen);
		modem_status.call_state = 1;
		printf("annibale-modem: initiating voice dial (number=***)\n");
		return modem_qmi_send(SLOT_VOICE, QMI_VOICE_DIAL_CALL, tlv, (uint16_t)(3 + nlen));
	} else if (cmd->action == 2 || cmd->action == 3) {
		uint8_t tlv[4] = { 0x01, 0x01, 0x00, cmd->call_id ? cmd->call_id : 1 };
		modem_status.call_state = cmd->action == 2 ? 3 : 0;
		return modem_qmi_send(SLOT_VOICE, cmd->action == 2 ? QMI_VOICE_ANSWER_CALL : QMI_VOICE_END_CALL,
		    tlv, sizeof(tlv));
	}
	return EINVAL;
}

static int
modem_sms_send(const struct annibale_modem_sms_cmd *sms)
{
	uint8_t tlv[192];
	uint16_t plen;

	if (sms == NULL || sms->pdu_len == 0 || sms->pdu_len > sizeof(sms->pdu)) {
		return EINVAL;
	}
	plen = 4 + sms->pdu_len;
	tlv[0] = 0x01;
	tlv[1] = (uint8_t)(plen & 0xff);
	tlv[2] = (uint8_t)(plen >> 8);
	tlv[3] = (uint8_t)(sms->format ? sms->format : 6);
	tlv[4] = (uint8_t)(sms->pdu_len & 0xff);
	tlv[5] = (uint8_t)(sms->pdu_len >> 8);
	memcpy(tlv + 6, sms->pdu, sms->pdu_len);
	printf("annibale-modem: sending QMI WMS PDU (%u bytes, recipient=***)\n", sms->pdu_len);
	return modem_qmi_send(SLOT_WMS, QMI_WMS_RAW_SEND, tlv, (uint16_t)(3 + plen));
}

/* ---- Background bringup & polling thread ----------------------------------------------------------- */

static void
modem_worker_thread(__unused void *arg, __unused wait_result_t wres)
{
	for (unsigned w = 0; w < 75 && rootvnode == NULLVP; w++) {
		modem_sleep_ms(200);
	}

	smem_base = (volatile uint32_t *)ml_io_map_unmappable(SM8750_SMEM_PHYS, SM8750_SMEM_SIZE, VM_WIMG_WCOMB);
	ipcc_base = ml_io_map(SM8750_IPCC_MPROC_PHYS, SM8750_IPCC_MPROC_SIZE);
	tcsr_lock_base = ml_io_map(SM8750_TCSR_SPINLOCK_PHYS, 0x1000);

	modem_open_qmi_clients();
	modem_start_local_services();
	annibale_tftp_start(0u);
	modem_bringup_sequence();
	bool smp2p_seen = false;
	uint32_t smp2p_last_val = 0, smp2p_last_flags = 0;
	for (unsigned tick = 0; !mpss_stopping; tick++) {
		bool newly_open = false, retry_hello = false, is_open = false;
		uint32_t rcid_snap = 0, intent_snap = 0;

		modem_worker_glink_tick(tick, &smp2p_seen, &smp2p_last_val, &smp2p_last_flags,
		    &newly_open, &retry_hello, &is_open, &rcid_snap, &intent_snap);
		modem_ssr_tick();

		if (newly_open) {
			lck_mtx_lock(&modem_lock);
			if (modem_status.state < MODEM_STATE_GLINK_UP) {
				modem_status.state = MODEM_STATE_GLINK_UP;
				modem_sync_sysctls();
			}
			lck_mtx_unlock(&modem_lock);
			annibale_qrtr_attach_node(QRTR_NODE_MPSS, mpss_qrtr_send);
			printf("annibale-modem: SMEM GLINK IPCRTR up with MPSS (node %u, rcid=%u, intents=%u)\n",
			    QRTR_NODE_MPSS, rcid_snap, intent_snap);
		} else if (retry_hello) {
			annibale_qrtr_attach_node(QRTR_NODE_MPSS, mpss_qrtr_send);
		}

		lck_mtx_lock(&modem_lock);
		modem_tick = tick;
		if (is_open && (tick % 20 == 0)) {
			modem_qmi_poll_services();
		}
		if (is_open && loc_probe_started && !loc_probe_stopped && tick >= loc_stop_tick &&
		    modem_qmi_send(SLOT_LOC, QMI_LOC_STOP, loc_stop_tlvs, sizeof(loc_stop_tlvs)) == 0) {
			loc_probe_stopped = true;
			printf("annibale-modem: QMI LOC probe auto-STOP\n");
		}
		if ((uint32_t)sysctl_cellular_bars <= 4 && sysctl_cellular_bars != (int)modem_status.signal_bars &&
		    !qmi_slots[SLOT_NAS].online) {
			modem_status.signal_bars = (uint32_t)sysctl_cellular_bars;
		}
		lck_mtx_unlock(&modem_lock);

		if (is_open && tick >= 60u && ((tick - 60u) % 80u == 0u)) {
			static uint8_t qrtr_relookup_tries[SLOT_COUNT];
			uint32_t missing_svcs[SLOT_COUNT];
			uint8_t missing_try[SLOT_COUNT];
			unsigned nmiss = 0;

			lck_mtx_lock(&modem_lock);
			for (unsigned i = 0; i < SLOT_COUNT; i++) {
				if (!qmi_slots[i].online && qmi_slots[i].service_id != 0u &&
				    qrtr_relookup_tries[i] < 15u) {
					qrtr_relookup_tries[i]++;
					missing_svcs[nmiss] = qmi_slots[i].service_id;
					missing_try[nmiss] = qrtr_relookup_tries[i];
					nmiss++;
				}
			}
			lck_mtx_unlock(&modem_lock);
			for (unsigned k = 0; k < nmiss; k++) {
				int lerr = annibale_qrtr_query_node(QRTR_NODE_MPSS, missing_svcs[k], 0u);
				printf("annibale-modem: QRTR re-lookup missing svc=0x%02x try=%u err=%d\n",
				    missing_svcs[k], missing_try[k], lerr);
			}
		}

		bool ipa_busy = false;
		if (is_open) {
			annibale_qrtr_fresh();
			annibale_bb_poll();
			annibale_tftp_poll(mpss_glink_poll_rx);
			ipa_busy = annibale_ipa_auto_tick();
		}
		if (modem_bb_arg != 0) {
			static uint64_t last_bb_report_abs = 0;
			uint64_t now_abs = mach_absolute_time();
			uint64_t report_ivl = 0;
			nanoseconds_to_absolutetime(10ULL * NSEC_PER_SEC, &report_ivl);
			if (last_bb_report_abs == 0 || (now_abs - last_bb_report_abs) >= report_ivl) {
				last_bb_report_abs = now_abs;
				annibale_bb_report();
			}
		}
		bool fast_poll = annibale_bb_pending() || ipa_busy || annibale_bb_in_call() || annibale_ipa_fast_poll();
		modem_sleep_ms(fast_poll ? 1 : is_open ? 25 : 200);
	}
	annibale_bb_modem_reset();
}

/* ---- /dev/annibale-modem character device ----------------------------------------------------------- */

static int
modem_dev_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
modem_dev_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
modem_dev_read(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	struct annibale_modem_status snap;
	char line[256];
	int len;

	if (uio_offset(uio) > 0) {
		return 0;
	}
	lck_mtx_lock(&modem_lock);
	snap = modem_status;
	lck_mtx_unlock(&modem_lock);

	if (uio_resid(uio) == (user_ssize_t)sizeof(snap)) {
		if (modem_bb_arg != 0) {
			if (snap.state > MODEM_STATE_GLINK_UP) {
				snap.state = MODEM_STATE_GLINK_UP;
			}
			snap.signal_bars = 0;
			snap.rat[0] = '\0';
			snap.operator_name[0] = '\0';
		}
		return uiomove((caddr_t)&snap, sizeof(snap), uio);
	}
	len = snprintf(line, sizeof(line),
	    "state=%u sim=%u reg=%u bars=%u rsrp=%d rat=%s operator=%s mcc=%u mnc=%u mtu=%u call=%u sms_tx=%u sms_rx=%u\n",
	    snap.state, snap.sim_state, snap.reg_state, snap.signal_bars, snap.rsrp_dbm,
	    snap.rat[0] ? snap.rat : "None", snap.operator_name[0] ? snap.operator_name : "None",
	    snap.mcc, snap.mnc, snap.mtu, snap.call_state, snap.sms_sent, snap.sms_received);
	return len > 0 ? uiomove(line, (int)min((user_ssize_t)len, uio_resid(uio)), uio) : 0;
}

static int
modem_parse_u32_args(const char *s, uint32_t *out, int max_n)
{
	int n = 0;
	while (n < max_n && *s != '\0') {
		if (*s < '0' || *s > '9') {
			break;
		}
		uint32_t v = 0;
		while (*s >= '0' && *s <= '9') {
			v = v * 10u + (uint32_t)(*s - '0');
			s++;
		}
		out[n++] = v;
		if (*s == '_') {
			s++;
		} else {
			break;
		}
	}
	return n;
}

static inline void
modem_put_le32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v & 0xffu);
	dst[1] = (uint8_t)((v >> 8) & 0xffu);
	dst[2] = (uint8_t)((v >> 16) & 0xffu);
	dst[3] = (uint8_t)((v >> 24) & 0xffu);
}

static int
modem_dev_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	char cmd[128] = { 0 };
	int copy_len = (int)min((user_ssize_t)(sizeof(cmd) - 1), uio_resid(uio));
	int err;

	if (copy_len <= 0) {
		return 0;
	}
	err = uiomove(cmd, copy_len, uio);
	if (err != 0) {
		return err;
	}
	lck_mtx_lock(&modem_lock);
	if (strncmp(cmd, "poll", 4) == 0) {
		for (unsigned i = 0; i < SLOT_COUNT; i++) {
			qmi_slots[i].queried = false;
		}
		modem_qmi_poll_services();
	} else if (strncmp(cmd, "dpm_open_ctrl_", 14) == 0) {
		uint32_t args[4] = { 0, 0, 0, 0 };
		if (modem_parse_u32_args(cmd + 14, args, 4) >= 4 && qmi_slots[SLOT_DPM].online) {
			uint8_t tlvs[48];
			size_t off = 0;
			/* TLV 0x10 ctrl_port_list: count=1, len=10, "DATA5_CNTL", ep_type, iface_id (20 bytes) */
			static const char cname[] = "DATA5_CNTL";
			tlvs[off++] = 0x10; tlvs[off++] = 20; tlvs[off++] = 0;
			tlvs[off++] = 1; tlvs[off++] = 10;
			memcpy(tlvs + off, cname, 10); off += 10;
			modem_put_le32(tlvs + off, args[0]); off += 4;
			modem_put_le32(tlvs + off, args[1]); off += 4;
			/* TLV 0x11 hw_data_port_list: count=1, ep, iface, rx_ep, tx_ep (17 bytes) */
			tlvs[off++] = 0x11; tlvs[off++] = 17; tlvs[off++] = 0;
			tlvs[off++] = 1;
			modem_put_le32(tlvs + off, args[0]); off += 4;
			modem_put_le32(tlvs + off, args[1]); off += 4;
			modem_put_le32(tlvs + off, args[2]); off += 4;
			modem_put_le32(tlvs + off, args[3]); off += 4;
			int derr = modem_qmi_send(SLOT_DPM, QMI_DPM_OPEN_PORT, tlvs, off);
			printf("annibale-modem: manual DPM OPEN_PORT_CTRL(%u,%u,rx=%u,tx=%u) sent (err=%d)\n",
			    args[0], args[1], args[2], args[3], derr);
		} else {
			printf("annibale-modem: DPM OPEN_PORT_CTRL skipped (online=%d)\n",
			    qmi_slots[SLOT_DPM].online ? 1 : 0);
		}
	} else if (strncmp(cmd, "dpm_open_", 9) == 0) {
		uint32_t args[4] = { 0, 0, 0, 0 };
		if (modem_parse_u32_args(cmd + 9, args, 4) >= 4 && qmi_slots[SLOT_DPM].online) {
			uint8_t tlvs[24];
			size_t off = 0;
			/* TLV 0x11 hw_data_port_list: count=1, ep, iface, rx_ep, tx_ep (17 bytes) */
			tlvs[off++] = 0x11; tlvs[off++] = 17; tlvs[off++] = 0;
			tlvs[off++] = 1;
			modem_put_le32(tlvs + off, args[0]); off += 4;
			modem_put_le32(tlvs + off, args[1]); off += 4;
			modem_put_le32(tlvs + off, args[2]); off += 4;
			modem_put_le32(tlvs + off, args[3]); off += 4;
			int derr = modem_qmi_send(SLOT_DPM, QMI_DPM_OPEN_PORT, tlvs, off);
			printf("annibale-modem: manual DPM OPEN_PORT(%u,%u,rx=%u,tx=%u) sent (err=%d)\n",
			    args[0], args[1], args[2], args[3], derr);
		} else {
			printf("annibale-modem: DPM OPEN_PORT skipped (online=%d)\n",
			    qmi_slots[SLOT_DPM].online ? 1 : 0);
		}
	} else if (strncmp(cmd, "wda_probe", 9) == 0) {
		if (!qmi_slots[SLOT_WDA].online) {
			printf("annibale-modem: WDA slot not online\n");
		} else {
			static const uint32_t cands[][2] = {
				{ 4u, 1u }, { 4u, 0u }, { 4u, 8u },
				{ 5u, 0u }, { 5u, 1u }, { 2u, 1u }, { 4u, 22u },
			};
			int e0 = modem_qmi_send(SLOT_WDA, QMI_WDA_GET_DATA_FORMAT, NULL, 0);
			printf("annibale-modem: wda_probe ep=(0,0) sent (err=%d)\n", e0);
			for (unsigned ci = 0; ci < sizeof(cands) / sizeof(cands[0]); ci++) {
				uint8_t ep_tlv[11] = { 0x10u, 0x08u, 0x00u };
				modem_put_le32(ep_tlv + 3u, cands[ci][0]);
				modem_put_le32(ep_tlv + 7u, cands[ci][1]);
				int er = modem_qmi_send(SLOT_WDA, QMI_WDA_GET_DATA_FORMAT, ep_tlv, sizeof(ep_tlv));
				printf("annibale-modem: wda_probe ep=(%u,%u) sent (err=%d)\n",
				    cands[ci][0], cands[ci][1], er);
			}
		}
	} else if (strncmp(cmd, "wda_set_", 8) == 0) {
		uint32_t args[3] = { 0, 0, 0 };
		if (modem_parse_u32_args(cmd + 8, args, 3) >= 3 && qmi_slots[SLOT_WDA].online) {
			uint8_t tlvs[64];
			size_t off = 0;
			/* 0x11 link_prot=2 (RAW_IP), 0x12 ul_agg=proto, 0x13 dl_agg=proto */
			static const uint8_t hdr1[] = { 0x11, 4, 0, 2, 0, 0, 0 };
			memcpy(tlvs + off, hdr1, sizeof(hdr1)); off += sizeof(hdr1);
			tlvs[off++] = 0x12; tlvs[off++] = 4; tlvs[off++] = 0; modem_put_le32(tlvs + off, args[2]); off += 4;
			tlvs[off++] = 0x13; tlvs[off++] = 4; tlvs[off++] = 0; modem_put_le32(tlvs + off, args[2]); off += 4;
			/* 0x15 dl_max_datagrams=1, 0x16 dl_max_size=2048 */
			tlvs[off++] = 0x15; tlvs[off++] = 4; tlvs[off++] = 0; modem_put_le32(tlvs + off, 1u); off += 4;
			tlvs[off++] = 0x16; tlvs[off++] = 4; tlvs[off++] = 0; modem_put_le32(tlvs + off, 2048u); off += 4;
			/* 0x17 ep_id=(ep, iface) */
			tlvs[off++] = 0x17; tlvs[off++] = 8; tlvs[off++] = 0;
			modem_put_le32(tlvs + off, args[0]); off += 4;
			modem_put_le32(tlvs + off, args[1]); off += 4;
			/* 0x1b ul_max_datagrams=1, 0x1c ul_max_size=2048 */
			tlvs[off++] = 0x1b; tlvs[off++] = 4; tlvs[off++] = 0; modem_put_le32(tlvs + off, 1u); off += 4;
			tlvs[off++] = 0x1c; tlvs[off++] = 4; tlvs[off++] = 0; modem_put_le32(tlvs + off, 2048u); off += 4;
			int err_s = modem_qmi_send(SLOT_WDA, QMI_WDA_SET_DATA_FORMAT, tlvs, off);
			printf("annibale-modem: manual WDA SET_DATA_FORMAT(%u,%u,proto=%u) sent (err=%d)\n",
			    args[0], args[1], args[2], err_s);
		}
	} else if (strncmp(cmd, "bind_sub", 8) == 0) {
		static const uint8_t sub_tlv[] = { 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00 };
		int bs_err = modem_qmi_send(SLOT_WDS, QMI_WDS_BIND_SUBSCRIPTION, sub_tlv, sizeof(sub_tlv));
		printf("annibale-modem: manual WDS BIND_SUBSCRIPTION(PRIMARY=0) sent (err=%d)\n", bs_err);
	} else if (strncmp(cmd, "bind_", 5) == 0) {
		uint32_t args[4] = { 0, 0, 0, 0 };
		int argc = modem_parse_u32_args(cmd + 5, args, 4);
		if (argc >= 3 && qmi_slots[SLOT_WDS].online) {
			uint8_t tlvs[24];
			size_t off = 0;
			tlvs[off++] = 0x10; tlvs[off++] = 8; tlvs[off++] = 0;
			modem_put_le32(tlvs + off, args[0]); off += 4;
			modem_put_le32(tlvs + off, args[1]); off += 4;
			tlvs[off++] = 0x11; tlvs[off++] = 1; tlvs[off++] = 0;
			tlvs[off++] = (uint8_t)(args[2] & 0xffu);
			if (argc >= 4 && args[3] != 0u) {
				tlvs[off++] = 0x13; tlvs[off++] = 4; tlvs[off++] = 0;
				modem_put_le32(tlvs + off, args[3]); off += 4;
			}
			int b_err = modem_qmi_send(SLOT_WDS, QMI_WDS_BIND_MUX_DATA_PORT, tlvs, off);
			printf("annibale-modem: manual WDS BIND_MUX(%u,%u,mux=%u,ct=%u) sent (err=%d)\n",
			    args[0], args[1], args[2], argc >= 4 ? args[3] : 0u, b_err);
		}
	} else if (strncmp(cmd, "start_net_p1", 12) == 0) {
		static const uint8_t tlvs[] = { 0x19, 0x01, 0x00, 0x04,  0x31, 0x01, 0x00, 0x01 };
		int s_err = modem_qmi_send(SLOT_WDS, QMI_WDS_START_NET_IF, tlvs, sizeof(tlvs));
		printf("annibale-modem: manual WDS START_NET_IF(p1) sent (err=%d)\n", s_err);
	} else if (strncmp(cmd, "start_net", 9) == 0) {
		static const uint8_t tlvs[] = { 0x19, 0x01, 0x00, 0x04 };
		int s_err = modem_qmi_send(SLOT_WDS, QMI_WDS_START_NET_IF, tlvs, sizeof(tlvs));
		printf("annibale-modem: manual WDS START_NET_IF sent (err=%d)\n", s_err);
	} else if (strncmp(cmd, "rt_get", 6) == 0) {
		static const uint8_t rt_tlvs[] = { 0x10, 0x04, 0x00, 0x10, 0x23, 0x00, 0x00 };
		int r_err = modem_qmi_send(SLOT_WDS, QMI_WDS_GET_RUNTIME_SETTINGS, rt_tlvs, sizeof(rt_tlvs));
		printf("annibale-modem: manual WDS GET_RUNTIME_SETTINGS sent (err=%d)\n", r_err);
	} else if (strncmp(cmd, "data_up", 7) == 0) {
		wds_data_wanted = true;
		qmi_slots[SLOT_WDS].queried = false;
		if (qmi_slots[SLOT_WDS].online) {
			static const uint8_t bind_tlvs[] = {
				0x10, 0x08, 0x00,  0x04, 0x00, 0x00, 0x00,  0x01, 0x00, 0x00, 0x00, /* ep_id=(EMBEDDED=4, iface=1) */
				0x11, 0x01, 0x00,  0x01,                                           /* mux_id=1 */
			};
			int b_err = modem_qmi_send(SLOT_WDS, QMI_WDS_BIND_MUX_DATA_PORT, bind_tlvs, sizeof(bind_tlvs));
			printf("annibale-modem: manual WDS BIND_MUX_DATA_PORT(4,1,mux=1) sent (err=%d)\n", b_err);
		}
		modem_qmi_poll_services();
	} else if (strncmp(cmd, "data_down", 9) == 0) {
		wds_data_wanted = false;
		if (wds_pkt_handle != 0) {
			uint8_t tlv[7] = { 0x01, 0x04, 0x00 };
			memcpy(tlv + 3, &wds_pkt_handle, 4);
			modem_qmi_send(SLOT_WDS, QMI_WDS_STOP_NET_IF, tlv, sizeof(tlv));
			wds_pkt_handle = 0;
		}
	} else if (strncmp(cmd, "hangup", 6) == 0) {
		struct annibale_modem_voice_cmd vc = { .action = 3, .call_id = 1 };
		modem_voice_action(&vc);
	} else if (strncmp(cmd, "answer", 6) == 0) {
		struct annibale_modem_voice_cmd vc = { .action = 2, .call_id = 1 };
		modem_voice_action(&vc);
	} else if (strncmp(cmd, "gps_start", 9) == 0) {
		modem_qmi_send(SLOT_LOC, QMI_LOC_START, loc_start_tlvs, sizeof(loc_start_tlvs));
	} else if (strncmp(cmd, "gps_stop", 8) == 0) {
		modem_qmi_send(SLOT_LOC, QMI_LOC_STOP, loc_stop_tlvs, sizeof(loc_stop_tlvs));
	} else if (strncmp(cmd, "nas_nronly", 10) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_bb_req_nas33(2u, 1u, 0x0040u, 0u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "nas_ltelock", 11) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_bb_req_nas33(2u, 1u, 0x0050u, 0u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "nas_dc", 6) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_bb_req_nas33(2u, 1u, 0x005cu, 0u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "imss_q", 6) == 0) {
		imss_q_step = 0u;
		imss_q_tick = 0u;
		modem_qmi_poll_services();
	} else if (strncmp(cmd, "nas_vc", 6) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_bb_req_nas33(1u, 2u, 0x005cu, 0u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "online", 6) == 0) {
		static const uint8_t online_tlv[] = { 0x01, 0x01, 0x00, 0x00 };
		int s_err = modem_qmi_send(SLOT_DMS, QMI_DMS_SET_OPERATING_MODE, online_tlv, sizeof(online_tlv));
		printf("annibale-modem: manual DMS SET_OPERATING_MODE(ONLINE) sent (err=%d)\n", s_err);
		qmi_slots[SLOT_DMS].queried = false;
		qmi_slots[SLOT_UIM].queried = false;
		qmi_slots[SLOT_NAS].queried = false;
	} else if (strncmp(cmd, "ipafw", 5) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_fw_boot();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "iparegs", 7) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_read_regs();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipacfg", 6) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_read_cfg();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "tx_icmp", 7) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_tx_icmp();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "p2_deaggr", 9) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_set_p2_cfg(0u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "p2_single", 9) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_set_p2_cfg(1u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "p2_retain", 9) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_set_p2_cfg(2u);
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipaqmi_nosmem", 13) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_qmi_start_nosmem();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "smemdump", 8) == 0) {
		lck_mtx_unlock(&modem_lock);
		smem_dump_toc_and_mpss();
		smp2p_dump_mpss_entries();
		modem_log_crash_reason();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipaqmi_e000", 11) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_qmi_start_e000();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipaqmi_noalloc", 14) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_qmi_start_noalloc();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipaqmi24", 8) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_qmi_start_tlv24();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipasmem", 7) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_test_smem();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipaqmi", 6) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_qmi_start();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipastatus", 9) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_read_status();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipadiag", 7) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_diag();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipastep1", 8) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_step_uc_act();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipastep2", 8) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_step_ap_ep();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipagsi_ev", 9) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_gsi_ev();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipagsi_ch", 9) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_gsi_ch();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "ipagsi_cmd", 10) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_gsi_cmds();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "fwscan", 6) == 0) {
		lck_mtx_unlock(&modem_lock);
		annibale_ipa_fwscan();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "uim", 3) == 0) {
		(void)modem_qmi_send(SLOT_DMS, QMI_DMS_GET_OPERATING_MODE, NULL, 0);
		(void)modem_qmi_send(SLOT_UIM, QMI_UIM_GET_SLOTS_STATUS, NULL, 0);
		(void)modem_qmi_send(SLOT_UIM, QMI_UIM_GET_CARD_STATUS, NULL, 0);
		(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SERVING_SYSTEM, NULL, 0);
		(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SYS_INFO, NULL, 0);
		(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SYS_SEL_PREF, NULL, 0);
		(void)modem_qmi_send(SLOT_NAS, QMI_NAS_GET_SIG_INFO, NULL, 0);
		printf("annibale-modem: mpss_last_crash='%s' crashes=%u\n",
		    mpss_last_crash[0] ? mpss_last_crash : "none", mpss_crash_count);
		if (slot_nas_4d_len > 0u) {
			static const char hx[] = "0123456789abcdef";
			printf("annibale-modem: saved_4d tlv_len=%u\n", slot_nas_4d_len);
			for (size_t off = 0; off + 3u <= slot_nas_4d_len; ) {
				uint8_t tag = slot_nas_4d_tlvs[off];
				uint16_t vlen = (uint16_t)(slot_nas_4d_tlvs[off + 1u] | (slot_nas_4d_tlvs[off + 2u] << 8));
				const uint8_t *val = slot_nas_4d_tlvs + off + 3u;
				if (off + 3u + vlen > slot_nas_4d_len) {
					break;
				}
				uint16_t lim = vlen < 48u ? vlen : 48u;
				char hexbuf[48u * 2u + 1u];
				for (uint16_t i = 0; i < lim; i++) {
					hexbuf[i * 2u] = hx[(val[i] >> 4) & 0xfu];
					hexbuf[i * 2u + 1u] = hx[val[i] & 0xfu];
				}
				hexbuf[lim * 2u] = '\0';
				printf("annibale-modem: saved_4d tag=0x%02x len=%u hex=%s\n",
				    tag, vlen, hexbuf);
				off += 3u + vlen;
			}
		}
		lck_mtx_unlock(&modem_lock);
		annibale_bb_dump_nas();
		lck_mtx_lock(&modem_lock);
	} else if (strncmp(cmd, "qrtr", 4) == 0) {
		static const uint32_t svcs[] = { 0x01u, 0x02u, 0x03u, 0x05u, 0x09u, 0x0bu, 0x1au, 0x2fu, 0x31u, 0x42u };
		static const char *const names[] = { "WDS", "DMS", "NAS", "WMS", "VOICE", "UIM", "WDA", "DPM", "IPA", "SERVREG" };
		char line[256];
		size_t pos = 0;
		for (unsigned i = 0; i < sizeof(svcs) / sizeof(svcs[0]) && pos + 24u < sizeof(line); i++) {
			uint32_t n = 0, p = 0;
			int f = annibale_qrtr_server_find(svcs[i], &n, &p);
			int w = snprintf(line + pos, sizeof(line) - pos, "%s%s(0x%x)=%d(%u:%u)",
			    i ? " " : "", names[i], svcs[i], f, n, p);
			if (w > 0) {
				pos += (size_t)w;
			}
		}
		printf("annibale-modem: qrtr %s\n", line);
	}
	modem_sync_sysctls();
	lck_mtx_unlock(&modem_lock);
	return 0;
}

static int
modem_dev_ioctl(__unused dev_t dev, u_long cmd, caddr_t data, __unused int fflag, __unused struct proc *p)
{
	int err = 0;

	lck_mtx_lock(&modem_lock);
	switch (cmd) {
	case ANNIBALE_MODEM_IOC_GET_STATUS:
		*(struct annibale_modem_status *)data = modem_status;
		break;
	case ANNIBALE_MODEM_IOC_POLL:
		for (unsigned i = 0; i < SLOT_COUNT; i++) {
			qmi_slots[i].queried = false;
		}
		modem_qmi_poll_services();
		break;
	case ANNIBALE_MODEM_IOC_DATA_CALL:
		wds_data_wanted = (*(uint32_t *)data != 0);
		qmi_slots[SLOT_WDS].queried = false;
		modem_qmi_poll_services();
		break;
	case ANNIBALE_MODEM_IOC_VOICE_CMD:
		err = modem_voice_action((const struct annibale_modem_voice_cmd *)data);
		break;
	case ANNIBALE_MODEM_IOC_SMS_SEND:
		err = modem_sms_send((const struct annibale_modem_sms_cmd *)data);
		break;
	default:
		err = ENOTTY;
		break;
	}
	modem_sync_sysctls();
	lck_mtx_unlock(&modem_lock);
	return err;
}

static const struct cdevsw modem_cdevsw = {
	.d_open = modem_dev_open,
	.d_close = modem_dev_close,
	.d_read = modem_dev_read,
	.d_write = modem_dev_write,
	.d_ioctl = modem_dev_ioctl,
	.d_stop = eno_stop,
	.d_reset = eno_reset,
	.d_select = eno_select,
	.d_mmap = eno_mmap,
	.d_strategy = eno_strat,
	.d_type = 0,
};

void
annibale_modem_init(void)
{
	thread_t th;
	int major;

	if (!annibale_platform_is_annibale() || modem_inited) {
		return;
	}
	modem_inited = true;
	PE_parse_boot_argn("modem", &modem_boot_arg, sizeof(modem_boot_arg));
	PE_parse_boot_argn("bb", &modem_bb_arg, sizeof(modem_bb_arg));

	major = cdevsw_add(-1, &modem_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "annibale-modem") == NULL) {
		printf("annibale-modem: failed to create /dev/annibale-modem\n");
	}
	modem_sync_sysctls();

	if (modem_boot_arg == 0) {
		printf("annibale-modem: modem=0 (disabled)\n");
		return;
	}
	/* Here, on bsd_init's thread before it starts process 1: launchd picks CommCenter's job by the device tree node that
	 * annibale_bb_start() makes, and checks only when it loads the job (iokit/Kernel/AnnibaleBasebandClients.inc). */
	if (modem_bb_arg != 0) {
		annibale_bb_start();
	}
	if (kernel_thread_start(modem_worker_thread, NULL, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
	}
	printf("annibale-modem: initialized (remoteproc-mss@04080000, dtb=0x%llx, mpss=0x%llx, modem=%u)\n",
	    MPSS_DTB_MEM_PHYS, MPSS_FW_MEM_PHYS, modem_boot_arg);
}
