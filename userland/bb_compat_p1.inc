#include <dispatch/dispatch.h>
#include <pthread.h>
#include <ptrauth.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>

#define RW_BB26_CAP_PROLOGUE_INSNS     7u
#define RW_BB26_CAP_FRAMED_INSNS       13u
#define RW_BB26_CAP_MAX_DATA_SPAN      0x10000u

#define RW_BB26_IPT_CALL_QUEUE_INSNS   8u
#define RW_BB26_IPT_GET_QUEUE_INSNS    10u
#define RW_BB26_IPT_SEND_STATUS_INSNS  14u
#define RW_BB26_IPT_INSTANCE_INSNS     9u
#define RW_BB26_IPT_MAX_SLOT_SPAN      0x1000u
#define RW_BB26_IPT_MGR_BAMBI_OFF      0xE8u
#define RW_BB26_BAMBI_RTPMGR_OFF       0xD8u
#define RW_BB26_RTPMGR_CTRL_MAP_OFF    0xB8u
#define RW_BB26_CTRL_TYPE_OFF          0x40u
#define RW_BB26_RTP_TYPE_AP            1u
#define RW_BB26_RTP_TYPE_BASEBAND      2u
#define RW_BB26_RTPMGR_MAX_CTRLS       8u
#define RW_BB26_RBTREE_MAX_DEPTH       16u
#define RW_BB26_IPT_CALL_QUEUE_SYM     "_ZN16IMSClientManager14callOnImsQueueEU13block_pointerFvvE"
#define RW_BB26_IPT_SEND_STATUS_SYM 	"_ZN14IMSCallManager21sendCallStatusRequestERKNSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE13UacCallStatusbb"
#define RW_BB26_LIBCXX_REL_SHARED_SYM  "_ZNSt3__119__shared_weak_count16__release_sharedEv"

typedef struct {
	uint64_t guard_addr;
	uint64_t flag_addr;
} rw_bb26_cap_cache_t;

typedef struct {
	uint64_t guard_addr;
	uint64_t value_addr;
	uint8_t  value_width;
} rw_bb26_cap_scalar_cache_t;

typedef struct rw_bb26_shared_cntrl {
	void   *vtable;
	int64_t shared_owners;
	int64_t shared_weak_owners;
} rw_bb26_shared_cntrl_t;

typedef struct rw_bb26_ctrl_node {
	struct rw_bb26_ctrl_node *left;
	struct rw_bb26_ctrl_node *right;
	struct rw_bb26_ctrl_node *parent;
	uint8_t                   is_black;
	uint8_t                   pad0[7];
	uint32_t                  key;
	uint32_t                  pad1;
	void                     *ctrl_ptr;
	rw_bb26_shared_cntrl_t   *ctrl_cntrl;
} rw_bb26_ctrl_node_t;

typedef struct rw_bb26_ctrl_map {
	rw_bb26_ctrl_node_t *begin_node;
	rw_bb26_ctrl_node_t *root;
	size_t               size;
} rw_bb26_ctrl_map_t;

typedef enum {
	RW_BB26_ALIAS_NOT_READY = 0,
	RW_BB26_ALIAS_APPLIED = 1,
	RW_BB26_ALIAS_ALREADY_DONE = 2,
	RW_BB26_ALIAS_INVALID_LAYOUT = 3,
} rw_bb26_alias_status_t;

typedef struct {
	rw_bb26_alias_status_t status;
	void                  *ap_ctrl;
	void                  *prev_bb_ctrl;
	bool                   released_prev;
} rw_bb26_alias_result_t;

static uint32_t g_p1_log_lines;
static _Thread_local uint32_t g_cb_verify_depth;
static uint32_t g_verify_bypass_count;
static int g_ap_media_active;
static uint32_t g_ims_patch_count;
static uint32_t g_ims_idempotent_count;
static uint32_t g_should_ap_count;
static uint32_t g_cfpl_seen;
static uint32_t g_merge_seen;
static uint32_t g_verify_seen;

static volatile uintptr_t *g_ims_queue_slot;
static volatile uintptr_t *g_ipt_mgr_slot;
static void (*g_release_shared_fn)(void *);
static int g_rtp_guard_ready;
static int g_rtp_alias_done;
static int g_rtp_check_queued;
static int g_rtp_burst_active;

static void rw_bb26_maybe_nudge_rtp_guard(bool kick_burst);

__attribute__((format(printf, 1, 2)))
static void
bb_log(const char *fmt, ...)
{
	uint32_t nlines = __atomic_fetch_add(&g_p1_log_lines, 1u, __ATOMIC_RELAXED);
	if (nlines >= 96u) {
		return;
	}
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
		line[--n] = '\0';
	}
	say_line(line);
}

void
rw_bb26_verify_enter(void)
{
	if (__atomic_exchange_n(&g_verify_seen, 1u, __ATOMIC_RELAXED) == 0u) {
		bb_log("bb_compat: interpose alive (VerifyCarrierBundleSignature)");
	}
	if (g_cb_verify_depth < UINT32_MAX) {
		g_cb_verify_depth++;
	}
}

void
rw_bb26_note_merge_call(void)
{
	if (__atomic_exchange_n(&g_merge_seen, 1u, __ATOMIC_RELAXED) == 0u) {
		bb_log("bb_compat: interpose alive (dictAfterMergingPlistsAtPath)");
	}
}

void
rw_bb26_verify_leave(void)
{
	if (g_cb_verify_depth > 0u) {
		g_cb_verify_depth--;
	}
}

static bool
rw_bb26_decode_adrp_reg(uint64_t pc, uint32_t insn, uint32_t expected_rd, uint64_t *out_page)
{
	if (out_page == NULL || expected_rd > 30u || pc == 0u || (pc & 3u) != 0u) {
		return false;
	}
	if ((insn & 0x9F00001Fu) != (0x90000000u | expected_rd)) {
		return false;
	}
	uint32_t immlo = (insn >> 29) & 0x3u;
	uint32_t immhi = (insn >> 5) & 0x7FFFFu;
	uint32_t imm21 = (immhi << 2) | immlo;
	int64_t simm = (imm21 & (1u << 20)) != 0u ? (int64_t)((uint64_t)imm21 | ~0x1FFFFFuLL) : (int64_t)imm21;
	uint64_t base_page = pc & ~0xFFFuLL;
	if (simm < 0) {
		uint64_t mag = (uint64_t)(-simm) * 4096uLL;
		if (mag > base_page) return false;
		*out_page = base_page - mag;
	} else {
		uint64_t mag = (uint64_t)simm * 4096uLL;
		if (mag > UINT64_MAX - base_page) return false;
		*out_page = base_page + mag;
	}
	return true;
}

static bool
rw_bb26_decode_bl_target(uint64_t pc, uint32_t insn, uint64_t *out_target)
{
	if (out_target == NULL || pc == 0u || (pc & 3u) != 0u || (insn & 0xFC000000u) != 0x94000000u) {
		return false;
	}
	uint32_t imm26 = insn & 0x03FFFFFFu;
	int64_t simm = (imm26 & (1u << 25)) != 0u ? (int64_t)((uint64_t)imm26 | ~0x03FFFFFFuLL) : (int64_t)imm26;
	uint64_t target;
	if (simm < 0) {
		uint64_t mag = (uint64_t)(-simm) * 4uLL;
		if (mag > pc) return false;
		target = pc - mag;
	} else {
		uint64_t mag = (uint64_t)simm * 4uLL;
		if (mag > UINT64_MAX - pc) return false;
		target = pc + mag;
	}
	if (target == 0u || (target & 3u) != 0u) return false;
	*out_target = target;
	return true;
}

#include "bb_compat_p2.inc"

static bool
rw_bb26_decode_cap_bool_cache(uint64_t fn_pc, const uint32_t insns[RW_BB26_CAP_PROLOGUE_INSNS],
    rw_bb26_cap_cache_t *out)
{
	uint64_t guard_page = 0, flag_page = 0;
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out == NULL) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc, insns[0], 8u, &guard_page)) return false;
	if ((insns[1] & 0xFFC003FFu) != 0x91000108u) return false;
	uint32_t guard_off = (insns[1] >> 10) & 0xFFFu;
	if (insns[2] != 0x38BFC108u) return false;
	if ((insns[3] & 0xFFF8001Fu) != 0x36000008u) return false;
	uint32_t tbz_imm14 = (insns[3] >> 5) & 0x3FFFu;
	if (tbz_imm14 == 0u || (tbz_imm14 & 0x2000u) != 0u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 16u, insns[4], 8u, &flag_page)) return false;
	if ((insns[5] & 0xFFC003FFu) != 0x39400100u || insns[6] != 0xD65F03C0u) return false;
	uint32_t flag_off = (insns[5] >> 10) & 0xFFFu;
	uint64_t guard_addr = guard_page + guard_off, flag_addr = flag_page + flag_off;
	if (guard_addr == 0u || flag_addr == 0u || guard_addr == flag_addr) return false;
	uint64_t span = guard_addr > flag_addr ? (guard_addr - flag_addr) : (flag_addr - guard_addr);
	if (span > RW_BB26_CAP_MAX_DATA_SPAN) return false;
	out->guard_addr = guard_addr;
	out->flag_addr = flag_addr;
	return true;
}

static bool
rw_bb26_decode_cap_framed_scalar_cache(uint64_t fn_pc, const uint32_t insns[RW_BB26_CAP_FRAMED_INSNS],
    rw_bb26_cap_scalar_cache_t *out)
{
	uint64_t guard_page = 0, val_page = 0;
	uint32_t val_off;
	uint8_t width;
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out == NULL) return false;
	if (insns[0] != 0xD503237Fu || insns[1] != 0xA9BE4FF4u ||
	    insns[2] != 0xA9017BFDu || insns[3] != 0x910043FDu) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 16u, insns[4], 8u, &guard_page)) return false;
	if ((insns[5] & 0xFFC003FFu) != 0x91000108u || insns[6] != 0x38BFC108u) return false;
	uint32_t guard_off = (insns[5] >> 10) & 0xFFFu;
	if ((insns[7] & 0xFFF8001Fu) != 0x36000008u) return false;
	uint32_t tbz_imm14 = (insns[7] >> 5) & 0x3FFFu;
	if (tbz_imm14 == 0u || (tbz_imm14 & 0x2000u) != 0u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 32u, insns[8], 8u, &val_page)) return false;
	if ((insns[9] & 0xFFC003FFu) == 0x39400100u) { val_off = (insns[9] >> 10) & 0xFFFu; width = 1u; }
	else if ((insns[9] & 0xFFC003FFu) == 0xB9400100u) { val_off = ((insns[9] >> 10) & 0xFFFu) * 4u; width = 4u; }
	else if ((insns[9] & 0xFFC003FFu) == 0xF9400100u) { val_off = ((insns[9] >> 10) & 0xFFFu) * 8u; width = 8u; }
	else return false;
	if (insns[10] != 0xA9417BFDu || insns[11] != 0xA8C24FF4u || insns[12] != 0xD65F0FFFu) return false;
	uint64_t guard_addr = guard_page + guard_off, val_addr = val_page + val_off;
	if (guard_addr == 0u || val_addr == 0u || guard_addr == val_addr) return false;
	if ((val_addr & (uint64_t)(width - 1u)) != 0u) return false;
	uint64_t span = guard_addr > val_addr ? (guard_addr - val_addr) : (val_addr - guard_addr);
	if (span > RW_BB26_CAP_MAX_DATA_SPAN) return false;
	out->guard_addr = guard_addr;
	out->value_addr = val_addr;
	out->value_width = width;
	return true;
}

static bool
rw_bb26_decode_ipt_call_on_queue_bl(uint64_t fn_pc, const uint32_t insns[RW_BB26_IPT_CALL_QUEUE_INSNS],
    uint64_t *out_get_queue_pc)
{
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out_get_queue_pc == NULL) return false;
	if (insns[0] != 0xD503237Fu || insns[1] != 0xD100C3FFu ||
	    insns[2] != 0xA9014FF4u || insns[3] != 0xA9027BFDu ||
	    insns[4] != 0x910083FDu || insns[5] != 0xAA0003F4u ||
	    insns[6] != 0x910023E8u) return false;
	return rw_bb26_decode_bl_target(fn_pc + 7u * 4u, insns[7], out_get_queue_pc);
}

static bool
rw_bb26_decode_ipt_get_queue_slot(uint64_t fn_pc, const uint32_t insns[RW_BB26_IPT_GET_QUEUE_INSNS],
    uint64_t *out_queue_slot)
{
	uint64_t page = 0;
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out_queue_slot == NULL) return false;
	if (insns[0] != 0xD503237Fu || insns[1] != 0xA9BD57F6u ||
	    insns[2] != 0xA9014FF4u || insns[3] != 0xA9027BFDu ||
	    insns[4] != 0x910083FDu || insns[5] != 0xAA0803F3u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 6u * 4u, insns[6], 21u, &page)) return false;
	if ((insns[7] & 0xFFC003FFu) != 0xF94002B4u) return false;
	if ((insns[8] & 0xFF00001Fu) != 0xB4000014u) return false;
	uint32_t imm19 = (insns[8] >> 5) & 0x7FFFFu;
	if (imm19 == 0u || (imm19 & 0x40000u) != 0u || insns[9] != 0xF9000274u) return false;
	uint64_t slot = page + (uint64_t)(((insns[7] >> 10) & 0xFFFu) * 8u);
	if (slot == 0u || (slot & 7u) != 0u) return false;
	*out_queue_slot = slot;
	return true;
}

static bool
rw_bb26_decode_ipt_send_status_bl(uint64_t fn_pc, const uint32_t insns[RW_BB26_IPT_SEND_STATUS_INSNS],
    uint64_t *out_instance_pc)
{
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out_instance_pc == NULL) return false;
	if (insns[0] != 0xD503237Fu || insns[1] != 0xD10283FFu ||
	    insns[2] != 0xA90757F6u || insns[3] != 0xA9084FF4u ||
	    insns[4] != 0xA9097BFDu || insns[5] != 0x910243FDu ||
	    insns[6] != 0xAA0403F5u || insns[7] != 0xAA0303F6u ||
	    insns[8] != 0xAA0203F3u || insns[9] != 0xAA0103F4u ||
	    insns[10] != 0xB81D83A2u || insns[11] != 0xD10103A8u ||
	    insns[13] != 0xF85C03A0u) return false;
	return rw_bb26_decode_bl_target(fn_pc + 12u * 4u, insns[12], out_instance_pc);
}

static bool
rw_bb26_decode_ipt_instance_slot(uint64_t fn_pc, const uint32_t insns[RW_BB26_IPT_INSTANCE_INSNS],
    uint64_t *out_mgr_slot)
{
	uint64_t page = 0;
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out_mgr_slot == NULL) return false;
	if (insns[0] != 0xD503237Fu || insns[1] != 0xD10103FFu ||
	    insns[2] != 0xA9024FF4u || insns[3] != 0xA9037BFDu ||
	    insns[4] != 0x9100C3FDu || insns[5] != 0xAA0803F3u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 6u * 4u, insns[6], 20u, &page)) return false;
	if ((insns[7] & 0xFFC003FFu) != 0xF9400288u) return false;
	if ((insns[8] & 0xFF00001Fu) != 0xB5000008u) return false;
	uint32_t imm19 = (insns[8] >> 5) & 0x7FFFFu;
	if (imm19 == 0u || (imm19 & 0x40000u) != 0u) return false;
	uint64_t slot = page + (uint64_t)(((insns[7] >> 10) & 0xFFFu) * 8u);
	if (slot == 0u || (slot & 7u) != 0u) return false;
	*out_mgr_slot = slot;
	return true;
}

static rw_bb26_ctrl_node_t *
rw_bb26_ctrl_map_find(const rw_bb26_ctrl_map_t *map, uint32_t key, bool *out_corrupt)
{
	if (out_corrupt != NULL) *out_corrupt = false;
	if (map == NULL || map->root == NULL) return NULL;
	rw_bb26_ctrl_node_t *cur = map->root;
	for (uint32_t depth = 0u; depth < RW_BB26_RBTREE_MAX_DEPTH && cur != NULL; depth++) {
		if (((uintptr_t)cur & 7u) != 0u) {
			if (out_corrupt != NULL) *out_corrupt = true;
			return NULL;
		}
		if (cur->key == key) return cur;
		cur = (key < cur->key) ? cur->left : cur->right;
	}
	if (cur != NULL && out_corrupt != NULL) *out_corrupt = true;
	return NULL;
}

static rw_bb26_alias_status_t
rw_bb26_alias_rtp_controllers_raw(rw_bb26_ctrl_map_t *map, void (*release_fn)(void *),
    rw_bb26_alias_result_t *out)
{
	if (out != NULL) { memset(out, 0, sizeof(*out)); out->status = RW_BB26_ALIAS_NOT_READY; }
	if (map == NULL) return RW_BB26_ALIAS_NOT_READY;
	if (map->size > RW_BB26_RTPMGR_MAX_CTRLS) {
		if (out != NULL) out->status = RW_BB26_ALIAS_INVALID_LAYOUT;
		return RW_BB26_ALIAS_INVALID_LAYOUT;
	}
	if (map->root == NULL || map->size < 2u) return RW_BB26_ALIAS_NOT_READY;
	bool corrupt_ap = false, corrupt_bb = false;
	rw_bb26_ctrl_node_t *node_ap = rw_bb26_ctrl_map_find(map, RW_BB26_RTP_TYPE_AP, &corrupt_ap);
	rw_bb26_ctrl_node_t *node_bb = rw_bb26_ctrl_map_find(map, RW_BB26_RTP_TYPE_BASEBAND, &corrupt_bb);
	if (corrupt_ap || corrupt_bb) {
		if (out != NULL) out->status = RW_BB26_ALIAS_INVALID_LAYOUT;
		return RW_BB26_ALIAS_INVALID_LAYOUT;
	}
	if (node_ap == NULL || node_bb == NULL) return RW_BB26_ALIAS_NOT_READY;
	void *ap_ptr = node_ap->ctrl_ptr, *bb_ptr = node_bb->ctrl_ptr;
	rw_bb26_shared_cntrl_t *ap_cntrl = node_ap->ctrl_cntrl, *bb_cntrl = node_bb->ctrl_cntrl;
	if (!ap_ptr || !ap_cntrl || !bb_ptr || !bb_cntrl ||
	    ((uintptr_t)ap_ptr & 7u) || ((uintptr_t)ap_cntrl & 7u) ||
	    ((uintptr_t)bb_ptr & 7u) || ((uintptr_t)bb_cntrl & 7u)) {
		if (out != NULL) out->status = RW_BB26_ALIAS_INVALID_LAYOUT;
		return RW_BB26_ALIAS_INVALID_LAYOUT;
	}
	uint32_t ap_type = *(const uint32_t *)((const uint8_t *)ap_ptr + RW_BB26_CTRL_TYPE_OFF);
	uint32_t bb_type = *(const uint32_t *)((const uint8_t *)bb_ptr + RW_BB26_CTRL_TYPE_OFF);
	if (ap_type != RW_BB26_RTP_TYPE_AP) {
		if (out != NULL) out->status = RW_BB26_ALIAS_INVALID_LAYOUT;
		return RW_BB26_ALIAS_INVALID_LAYOUT;
	}
	if (bb_ptr == ap_ptr && bb_cntrl == ap_cntrl) {
		if (out != NULL) { out->status = RW_BB26_ALIAS_ALREADY_DONE; out->ap_ctrl = ap_ptr; out->prev_bb_ctrl = bb_ptr; }
		return RW_BB26_ALIAS_ALREADY_DONE;
	}
	if (bb_type != RW_BB26_RTP_TYPE_BASEBAND) {
		if (out != NULL) out->status = RW_BB26_ALIAS_INVALID_LAYOUT;
		return RW_BB26_ALIAS_INVALID_LAYOUT;
	}
	int64_t ap_owners = __atomic_load_n(&ap_cntrl->shared_owners, __ATOMIC_ACQUIRE);
	int64_t bb_owners = __atomic_load_n(&bb_cntrl->shared_owners, __ATOMIC_ACQUIRE);
	if (ap_owners < 0 || ap_owners == INT64_MAX || bb_owners < 0) {
		if (out != NULL) out->status = RW_BB26_ALIAS_INVALID_LAYOUT;
		return RW_BB26_ALIAS_INVALID_LAYOUT;
	}
	(void)__atomic_fetch_add(&ap_cntrl->shared_owners, 1, __ATOMIC_RELAXED);
	node_bb->ctrl_ptr = ap_ptr;
	node_bb->ctrl_cntrl = ap_cntrl;
	bool released = false;
	if (release_fn != NULL) { release_fn(bb_cntrl); released = true; }
	if (out != NULL) { out->status = RW_BB26_ALIAS_APPLIED; out->ap_ctrl = ap_ptr; out->prev_bb_ctrl = bb_ptr; out->released_prev = released; }
	return RW_BB26_ALIAS_APPLIED;
}

static void
rw_bb26_override_capability_bool(const char *dlsym_name, const char *label, bool write_enable, uint8_t desired)
{
	void *sym = dlsym(RTLD_DEFAULT, dlsym_name);
	if (sym == NULL) { bb_log("bb_compat: %s not loaded (skipped)", label); return; }
	uintptr_t fn_pc = (uintptr_t)ptrauth_strip(sym, ptrauth_key_function_pointer);
	uint32_t insns[RW_BB26_CAP_PROLOGUE_INSNS];
	memcpy(insns, (const void *)fn_pc, sizeof(insns));
	rw_bb26_cap_cache_t cache;
	if (!rw_bb26_decode_cap_bool_cache((uint64_t)fn_pc, insns, &cache)) {
		bb_log("bb_compat: %s prologue mismatch at %p (skipped)", label, (void *)fn_pc);
		return;
	}
	typedef uint8_t (*cap_bool_fn_t)(void);
	cap_bool_fn_t fn = (cap_bool_fn_t)sym;
	uint8_t before = fn();
	if (!write_enable) {
		bb_log("bb_compat: %s probe val=%u (prologue ok flag=0x%llx)", label, (unsigned)before, (unsigned long long)cache.flag_addr);
		return;
	}
	if ((__atomic_load_n((volatile uint8_t *)(uintptr_t)cache.guard_addr, __ATOMIC_ACQUIRE) & 1u) == 0u) {
		bb_log("bb_compat: %s guard uninit (skipped)", label);
		return;
	}
	__atomic_store_n((volatile uint8_t *)(uintptr_t)cache.flag_addr, desired ? 1u : 0u, __ATOMIC_RELEASE);
	uint8_t after = fn();
	bb_log("bb_compat: %s %u -> %u", label, (unsigned)before, (unsigned)after);
}

static void
rw_bb26_override_capability_scalar(const char *dlsym_name, const char *label, uint8_t expected_width, uint64_t desired)
{
	void *sym = dlsym(RTLD_DEFAULT, dlsym_name);
	if (sym == NULL) { bb_log("bb_compat: %s not loaded (skipped)", label); return; }
	uintptr_t fn_pc = (uintptr_t)ptrauth_strip(sym, ptrauth_key_function_pointer);
	uint32_t insns[RW_BB26_CAP_FRAMED_INSNS];
	memcpy(insns, (const void *)fn_pc, sizeof(insns));
	rw_bb26_cap_scalar_cache_t cache;
	if (!rw_bb26_decode_cap_framed_scalar_cache((uint64_t)fn_pc, insns, &cache) || cache.value_width != expected_width) {
		bb_log("bb_compat: %s framed prologue mismatch at %p (skipped)", label, (void *)fn_pc);
		return;
	}
	uint64_t before = 0, after = 0;
	volatile uint8_t *gp = (volatile uint8_t *)(uintptr_t)cache.guard_addr;
	volatile void *vp = (volatile void *)(uintptr_t)cache.value_addr;
	if (expected_width == 1u) {
		uint8_t (*fn)(void) = (uint8_t (*)(void))sym;
		before = fn();
		if ((__atomic_load_n(gp, __ATOMIC_ACQUIRE) & 1u) == 0u) { bb_log("bb_compat: %s guard uninit", label); return; }
		__atomic_store_n((volatile uint8_t *)vp, desired ? 1u : 0u, __ATOMIC_RELEASE);
		after = fn();
	} else if (expected_width == 4u) {
		uint32_t (*fn)(void) = (uint32_t (*)(void))sym;
		before = fn();
		if ((__atomic_load_n(gp, __ATOMIC_ACQUIRE) & 1u) == 0u) { bb_log("bb_compat: %s guard uninit", label); return; }
		__atomic_store_n((volatile uint32_t *)vp, (uint32_t)desired, __ATOMIC_RELEASE);
		after = fn();
	} else {
		uint64_t (*fn)(void) = (uint64_t (*)(void))sym;
		before = fn();
		if ((__atomic_load_n(gp, __ATOMIC_ACQUIRE) & 1u) == 0u) { bb_log("bb_compat: %s guard uninit", label); return; }
		__atomic_store_n((volatile uint64_t *)vp, desired, __ATOMIC_RELEASE);
		after = fn();
	}
	bb_log("bb_compat: %s %llu -> %llu (w=%u)", label,
	    (unsigned long long)before, (unsigned long long)after, (unsigned)expected_width);
}

static bool
rw_bb26_ims_ap_already_patched(CFDictionaryRef orig_ims)
{
	CFTypeRef orig_media = CFDictionaryGetValue(orig_ims, CFSTR("Media"));
	if (!orig_media || CFGetTypeID(orig_media) != CFDictionaryGetTypeID()) return false;
	CFTypeRef orig_voap = CFDictionaryGetValue((CFDictionaryRef)orig_media, CFSTR("VoiceOnAP"));
	if (!orig_voap || CFGetTypeID(orig_voap) != CFDictionaryGetTypeID()) return false;
	if (CFDictionaryGetValue((CFDictionaryRef)orig_voap, CFSTR("EnableAPOnlyMode")) != kCFBooleanTrue) return false;
	CFTypeRef orig_int = CFDictionaryGetValue(orig_ims, CFSTR("Internal"));
	if (!orig_int || CFGetTypeID(orig_int) != CFDictionaryGetTypeID()) return false;
	return CFDictionaryGetValue((CFDictionaryRef)orig_int, CFSTR("UseAPMediaStack")) == kCFBooleanTrue &&
	       CFDictionaryGetValue((CFDictionaryRef)orig_int, CFSTR("AllowRTPStackHandover")) == kCFBooleanFalse;
}

static bool
rw_bb26_ims_sms_already_patched(CFDictionaryRef orig_sms)
{
	return CFDictionaryGetValue(orig_sms, CFSTR("TransportFallback")) == kCFBooleanTrue;
}

static CFMutableDictionaryRef
rw_bb26_clone_or_create_subdict(CFDictionaryRef parent, CFStringRef key)
{
	CFTypeRef existing = CFDictionaryGetValue(parent, key);
	if (existing != NULL && CFGetTypeID(existing) == CFDictionaryGetTypeID()) {
		return CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, (CFDictionaryRef)existing);
	}
	return CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

CFTypeRef
rw_bb26_patch_ims_config_plist(CFTypeRef plist, const char *src)
{
	if (__builtin_expect(plist == NULL || __atomic_load_n(&g_ap_media_active, __ATOMIC_ACQUIRE) == 0, 1)) return plist;
	if (__builtin_expect(g_cb_verify_depth > 0u, 0)) {
		uint32_t bcnt = __atomic_add_fetch(&g_verify_bypass_count, 1u, __ATOMIC_RELAXED);
		if (bcnt <= 4u) bb_log("bb_compat: skip IMSConfig patch during CB verify (src=%s n=%u)", src ? src : "?", bcnt);
		return plist;
	}
	if (CFGetTypeID(plist) != CFDictionaryGetTypeID()) return plist;
	CFDictionaryRef root = (CFDictionaryRef)plist;
	CFTypeRef orig_ims = CFDictionaryGetValue(root, CFSTR("IMSConfig"));
	if (!orig_ims || CFGetTypeID(orig_ims) != CFDictionaryGetTypeID()) return plist;
	CFTypeRef orig_sms = CFDictionaryGetValue((CFDictionaryRef)orig_ims, CFSTR("SMS"));
	bool need_ap = !rw_bb26_ims_ap_already_patched((CFDictionaryRef)orig_ims);
	bool need_sms = (orig_sms != NULL && CFGetTypeID(orig_sms) == CFDictionaryGetTypeID() &&
	    !rw_bb26_ims_sms_already_patched((CFDictionaryRef)orig_sms));
	if (!need_ap && !need_sms) {
		__atomic_fetch_add(&g_ims_idempotent_count, 1u, __ATOMIC_RELAXED);
		return plist;
	}
	CFMutableDictionaryRef root_mut = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, root);
	CFMutableDictionaryRef ims_mut = root_mut ? CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, (CFDictionaryRef)orig_ims) : NULL;
	CFMutableDictionaryRef media_mut = (ims_mut && need_ap) ? rw_bb26_clone_or_create_subdict(ims_mut, CFSTR("Media")) : NULL;
	CFMutableDictionaryRef voap_mut = media_mut ? rw_bb26_clone_or_create_subdict(media_mut, CFSTR("VoiceOnAP")) : NULL;
	CFMutableDictionaryRef int_mut = (ims_mut && need_ap) ? rw_bb26_clone_or_create_subdict(ims_mut, CFSTR("Internal")) : NULL;
	CFMutableDictionaryRef sms_mut = (ims_mut && need_sms) ? CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, (CFDictionaryRef)orig_sms) : NULL;
	if (!root_mut || !ims_mut || (need_ap && (!media_mut || !voap_mut || !int_mut)) || (need_sms && !sms_mut)) {
		if (sms_mut) CFRelease(sms_mut);
		if (int_mut) CFRelease(int_mut);
		if (voap_mut) CFRelease(voap_mut);
		if (media_mut) CFRelease(media_mut);
		if (ims_mut) CFRelease(ims_mut);
		if (root_mut) CFRelease(root_mut);
		return plist;
	}
	if (need_ap) {
		CFDictionarySetValue(voap_mut, CFSTR("EnableAPOnlyMode"), kCFBooleanTrue);
		CFDictionarySetValue(media_mut, CFSTR("VoiceOnAP"), voap_mut); CFRelease(voap_mut);
		CFDictionarySetValue(ims_mut, CFSTR("Media"), media_mut); CFRelease(media_mut);
		CFDictionarySetValue(int_mut, CFSTR("UseAPMediaStack"), kCFBooleanTrue);
		CFDictionarySetValue(int_mut, CFSTR("AllowRTPStackHandover"), kCFBooleanFalse);
		CFDictionarySetValue(ims_mut, CFSTR("Internal"), int_mut); CFRelease(int_mut);
	}
	if (need_sms) {
		CFDictionarySetValue(sms_mut, CFSTR("TransportFallback"), kCFBooleanTrue);
		CFDictionarySetValue(ims_mut, CFSTR("SMS"), sms_mut); CFRelease(sms_mut);
		uint32_t sc = __atomic_add_fetch(&g_sms_fallback_patch_count, 1u, __ATOMIC_RELAXED);
		if (sc == 1u) bb_log("bb_compat: patched IMSConfig SMS TransportFallback=true");
	}
	CFDictionarySetValue(root_mut, CFSTR("IMSConfig"), ims_mut);
	CFRelease(ims_mut);
	CFRelease(plist);
	uint32_t cnt = __atomic_add_fetch(&g_ims_patch_count, 1u, __ATOMIC_RELAXED);
	if (cnt <= 4u) bb_log("bb_compat: patched IMSConfig plist (src=%s count=%u)", src ? src : "?", cnt);
	rw_bb26_maybe_nudge_rtp_guard(true);
	return root_mut;
}

#define DYLD_INTERPOSE(_replacement, _replacee) 	__attribute__((used)) static const struct { 		const void *replacement; 		const void *replacee; 	} _interpose_##_replacee __attribute__((section("__AUTH_CONST,__interpose,interposing"))) = { 		(const void *)(uintptr_t)&_replacement, 		(const void *)(uintptr_t)&_replacee 	};

static CFPropertyListRef
rw_CFPropertyListCreateWithData(CFAllocatorRef allocator, CFDataRef data, CFOptionFlags options,
    CFPropertyListFormat *format, CFErrorRef *error)
{
	if (__atomic_exchange_n(&g_cfpl_seen, 1u, __ATOMIC_RELAXED) == 0u) {
		bb_log("bb_compat: interpose alive (CFPropertyListCreateWithData)");
	}
	return rw_bb26_patch_ims_config_plist(
	    CFPropertyListCreateWithData(allocator, data, options, format, error),
	    "CFPropertyListCreateWithData");
}
DYLD_INTERPOSE(rw_CFPropertyListCreateWithData, CFPropertyListCreateWithData)

static CFPropertyListRef
rw_CFPropertyListCreateWithStream(CFAllocatorRef allocator, CFReadStreamRef stream, CFIndex streamLength,
    CFOptionFlags options, CFPropertyListFormat *format, CFErrorRef *error)
{
	if (__atomic_exchange_n(&g_cfpl_seen, 1u, __ATOMIC_RELAXED) == 0u) {
		bb_log("bb_compat: interpose alive (CFPropertyListCreateWithStream)");
	}
	return rw_bb26_patch_ims_config_plist(
	    CFPropertyListCreateWithStream(allocator, stream, streamLength, options, format, error),
	    "CFPropertyListCreateWithStream");
}
DYLD_INTERPOSE(rw_CFPropertyListCreateWithStream, CFPropertyListCreateWithStream)

extern bool orig_shouldUseAPMediaStack(bool isWifi, bool isAPOnly, bool isCS)
    __asm__("__ZN2sd28IMSSubscriberConfigInterface21shouldUseAPMediaStackEbbb");

static bool
rw_shouldUseAPMediaStack(bool isWifi, bool isAPOnly, bool isCS)
{
	bool active = __atomic_load_n(&g_ap_media_active, __ATOMIC_ACQUIRE) != 0;
	bool res = active ? (isCS ? false : true) : orig_shouldUseAPMediaStack(isWifi, isAPOnly, isCS);
	if (__builtin_expect(active, 0)) {
		uint32_t cnt = __atomic_add_fetch(&g_should_ap_count, 1u, __ATOMIC_RELAXED);
		if (cnt <= 4u) bb_log("bb_compat: shouldUseAPMediaStack(w=%d ap=%d cs=%d)->%d", isWifi, isAPOnly, isCS, res);
		rw_bb26_maybe_nudge_rtp_guard(true);
	}
	return res;
}
DYLD_INTERPOSE(rw_shouldUseAPMediaStack, orig_shouldUseAPMediaStack)

extern bool orig_os_feature_enabled_impl(const char *domain, const char *feature)
    __asm__("__os_feature_enabled_impl");

static bool
rw_os_feature_enabled_impl(const char *domain, const char *feature)
{
	rw_bb26_maybe_nudge_rtp_guard(false);
	bool active = __atomic_load_n(&g_disable_skywalk_active, __ATOMIC_ACQUIRE) != 0;
	if (__builtin_expect(rw_bb26_should_disable_skywalk_ff(active, domain, feature), 0)) {
		uint32_t cnt = __atomic_add_fetch(&g_skywalk_ff_count, 1u, __ATOMIC_RELAXED);
		if (cnt <= 4u) bb_log("bb_compat: interpose _os_feature_enabled_impl(%s/%s)->0 (%u)", domain, feature, cnt);
		return false;
	}
	return orig_os_feature_enabled_impl(domain, feature);
}
DYLD_INTERPOSE(rw_os_feature_enabled_impl, orig_os_feature_enabled_impl)

static void
rw_bb26_disable_skywalk_feature_flag(void)
{
	char ff_env[512];
	__atomic_store_n(&g_disable_skywalk_active, 1, __ATOMIC_RELEASE);
	if (rw_bb26_append_ff_disabled(getenv("FEATUREFLAGS_DISABLED"), RW_BB26_FF_SKYWALK_ENTRY, ff_env, sizeof(ff_env))) {
		(void)setenv("FEATUREFLAGS_DISABLED", ff_env, 1);
	}
	uintptr_t fn_pc = (uintptr_t)ptrauth_strip((const void *)&_os_feature_enabled_impl, ptrauth_key_function_pointer);
	uint32_t insns[RW_BB26_FF_PROLOGUE_INSNS];
	memcpy(insns, (const void *)fn_pc, sizeof(insns));
	rw_bb26_ff_env_t ff;
	if (!rw_bb26_decode_ff_env_flag((uint64_t)fn_pc, insns, &ff)) {
		bool after = _os_feature_enabled_impl(RW_BB26_FF_SKYWALK_DOMAIN, RW_BB26_FF_SKYWALK_FEATURE);
		bb_log("bb_compat: PSVoiceOnApUseSkywalk prologue mismatch at %p (after=%u env+interpose)", (void *)fn_pc, after ? 1u : 0u);
		return;
	}
	volatile int64_t *once_ptr = (volatile int64_t *)(uintptr_t)ff.once_addr;
	volatile uint8_t *flag_ptr = (volatile uint8_t *)(uintptr_t)ff.flag_addr;
	int64_t once_before = __atomic_load_n(once_ptr, __ATOMIC_ACQUIRE);
	uint8_t flag_before = __atomic_load_n(flag_ptr, __ATOMIC_ACQUIRE);
	bool before = false, after = false;
	if (once_before == -1) {
		before = _os_feature_enabled_impl(RW_BB26_FF_SKYWALK_DOMAIN, RW_BB26_FF_SKYWALK_FEATURE);
		if (flag_before == 0u) __atomic_store_n(flag_ptr, 1u, __ATOMIC_RELEASE);
		after = _os_feature_enabled_impl(RW_BB26_FF_SKYWALK_DOMAIN, RW_BB26_FF_SKYWALK_FEATURE);
	} else {
		after = _os_feature_enabled_impl(RW_BB26_FF_SKYWALK_DOMAIN, RW_BB26_FF_SKYWALK_FEATURE);
		before = after;
	}
	uint8_t flag_after = __atomic_load_n(flag_ptr, __ATOMIC_ACQUIRE);
	bb_log("bb_compat: PSVoiceOnApUseSkywalk %u->%u (once=%lld flag=%u->%u)",
	    before ? 1u : 0u, after ? 1u : 0u, (long long)once_before, (unsigned)flag_before, (unsigned)flag_after);
}

static const uint32_t k_rw_bb26_rtp_burst_delays_ms[] = { 50u, 100u, 150u, 250u, 500u, 1000u, 2000u, 3000u };

static void
rw_bb26_check_rtp_on_ims_queue(void *ctx)
{
	(void)ctx;
	__atomic_store_n(&g_rtp_check_queued, 0, __ATOMIC_RELEASE);
	if (__atomic_load_n(&g_rtp_guard_ready, __ATOMIC_ACQUIRE) == 0 ||
	    __atomic_load_n(&g_rtp_alias_done, __ATOMIC_ACQUIRE) != 0 || g_ipt_mgr_slot == NULL) return;
	uintptr_t mgr_raw = __atomic_load_n(g_ipt_mgr_slot, __ATOMIC_ACQUIRE);
	if (mgr_raw == 0u || (mgr_raw & 7u) != 0u) return;
	uintptr_t bambi_raw = *(const uintptr_t *)(const void *)(mgr_raw + RW_BB26_IPT_MGR_BAMBI_OFF);
	if (bambi_raw == 0u || (bambi_raw & 7u) != 0u) return;
	uintptr_t rtp_raw = *(const uintptr_t *)(const void *)(bambi_raw + RW_BB26_BAMBI_RTPMGR_OFF);
	if (rtp_raw == 0u || (rtp_raw & 7u) != 0u) return;
	rw_bb26_ctrl_map_t *ctrl_map = (rw_bb26_ctrl_map_t *)(void *)(rtp_raw + RW_BB26_RTPMGR_CTRL_MAP_OFF);
	rw_bb26_alias_result_t res;
	rw_bb26_alias_status_t st = rw_bb26_alias_rtp_controllers_raw(ctrl_map, g_release_shared_fn, &res);
	if (st == RW_BB26_ALIAS_APPLIED || st == RW_BB26_ALIAS_ALREADY_DONE) {
		__atomic_store_n(&g_rtp_alias_done, 1, __ATOMIC_RELEASE);
		bb_log("bb_compat: aliased RTPManager::m_controllers[BB(2)]->AVC(1) (st=%u rel=%u)",
		    (unsigned)st, res.released_prev ? 1u : 0u);
	} else if (st == RW_BB26_ALIAS_INVALID_LAYOUT) {
		__atomic_store_n(&g_rtp_guard_ready, 0, __ATOMIC_RELEASE);
		bb_log("bb_compat: RTPManager layout mismatch at %p (fail-closed)", (void *)rtp_raw);
	}
}

static void
rw_bb26_enqueue_rtp_check_if_ready(void)
{
	if (g_ims_queue_slot == NULL) return;
	uintptr_t q_raw = __atomic_load_n(g_ims_queue_slot, __ATOMIC_ACQUIRE);
	if (q_raw == 0u || (q_raw & 7u) != 0u) return;
	int expected = 0;
	if (__atomic_compare_exchange_n(&g_rtp_check_queued, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
		dispatch_async_f((dispatch_queue_t)(void *)q_raw, NULL, rw_bb26_check_rtp_on_ims_queue);
	}
}

static void
rw_bb26_rtp_burst_step(void *ctx)
{
	size_t step = (size_t)(uintptr_t)ctx;
	size_t nsteps = sizeof(k_rw_bb26_rtp_burst_delays_ms) / sizeof(k_rw_bb26_rtp_burst_delays_ms[0]);
	if (__atomic_load_n(&g_rtp_guard_ready, __ATOMIC_ACQUIRE) == 0 ||
	    __atomic_load_n(&g_rtp_alias_done, __ATOMIC_ACQUIRE) != 0) {
		__atomic_store_n(&g_rtp_burst_active, 0, __ATOMIC_RELEASE);
		return;
	}
	rw_bb26_enqueue_rtp_check_if_ready();
	if (step < nsteps && __atomic_load_n(&g_rtp_alias_done, __ATOMIC_ACQUIRE) == 0) {
		int64_t delay_ns = (int64_t)k_rw_bb26_rtp_burst_delays_ms[step] * (int64_t)NSEC_PER_MSEC;
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, delay_ns),
		    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0),
		    (void *)(uintptr_t)(step + 1u), rw_bb26_rtp_burst_step);
	} else {
		__atomic_store_n(&g_rtp_burst_active, 0, __ATOMIC_RELEASE);
	}
}

static void
rw_bb26_maybe_nudge_rtp_guard(bool kick_burst)
{
	if (__builtin_expect(__atomic_load_n(&g_rtp_guard_ready, __ATOMIC_ACQUIRE) == 0 ||
	    __atomic_load_n(&g_rtp_alias_done, __ATOMIC_ACQUIRE) != 0, 1)) return;
	rw_bb26_enqueue_rtp_check_if_ready();
	if (kick_burst) {
		int expected = 0;
		if (__atomic_compare_exchange_n(&g_rtp_burst_active, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			int64_t delay_ns = (int64_t)k_rw_bb26_rtp_burst_delays_ms[0] * (int64_t)NSEC_PER_MSEC;
			dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, delay_ns),
			    dispatch_get_global_queue(QOS_CLASS_UTILITY, 0),
			    (void *)(uintptr_t)1u, rw_bb26_rtp_burst_step);
		}
	}
}

static void
rw_bb26_init_ipt_rtp_guard(void)
{
	void *sym_callq = dlsym(RTLD_DEFAULT, RW_BB26_IPT_CALL_QUEUE_SYM);
	void *sym_sendst = dlsym(RTLD_DEFAULT, RW_BB26_IPT_SEND_STATUS_SYM);
	if (!sym_callq || !sym_sendst) {
		bb_log("bb_compat: libIPTelephony symbols unavailable (%p/%p; Belt #1 active)", sym_callq, sym_sendst);
		return;
	}
	uintptr_t callq_pc = (uintptr_t)ptrauth_strip(sym_callq, ptrauth_key_function_pointer);
	uint32_t callq_insns[RW_BB26_IPT_CALL_QUEUE_INSNS];
	memcpy(callq_insns, (const void *)callq_pc, sizeof(callq_insns));
	uint64_t getq_pc = 0;
	if (!rw_bb26_decode_ipt_call_on_queue_bl((uint64_t)callq_pc, callq_insns, &getq_pc)) {
		bb_log("bb_compat: callOnImsQueue prologue mismatch at %p (skipped)", (void *)callq_pc);
		return;
	}
	uint32_t getq_insns[RW_BB26_IPT_GET_QUEUE_INSNS];
	memcpy(getq_insns, (const void *)(uintptr_t)getq_pc, sizeof(getq_insns));
	uint64_t queue_slot = 0;
	if (!rw_bb26_decode_ipt_get_queue_slot(getq_pc, getq_insns, &queue_slot)) {
		bb_log("bb_compat: ims::getQueue prologue mismatch at %p (skipped)", (void *)(uintptr_t)getq_pc);
		return;
	}
	uintptr_t sendst_pc = (uintptr_t)ptrauth_strip(sym_sendst, ptrauth_key_function_pointer);
	uint32_t sendst_insns[RW_BB26_IPT_SEND_STATUS_INSNS];
	memcpy(sendst_insns, (const void *)sendst_pc, sizeof(sendst_insns));
	uint64_t inst_pc = 0;
	if (!rw_bb26_decode_ipt_send_status_bl((uint64_t)sendst_pc, sendst_insns, &inst_pc)) {
		bb_log("bb_compat: sendCallStatusRequest prologue mismatch at %p (skipped)", (void *)sendst_pc);
		return;
	}
	uint32_t inst_insns[RW_BB26_IPT_INSTANCE_INSNS];
	memcpy(inst_insns, (const void *)(uintptr_t)inst_pc, sizeof(inst_insns));
	uint64_t mgr_slot = 0;
	if (!rw_bb26_decode_ipt_instance_slot(inst_pc, inst_insns, &mgr_slot)) {
		bb_log("bb_compat: IPTelephonyManager::instance prologue mismatch at %p (skipped)", (void *)(uintptr_t)inst_pc);
		return;
	}
	if (!mgr_slot || !queue_slot || queue_slot <= mgr_slot || (queue_slot - mgr_slot) > RW_BB26_IPT_MAX_SLOT_SPAN) {
		bb_log("bb_compat: ipt slot span invalid (mgr=0x%llx q=0x%llx)",
		    (unsigned long long)mgr_slot, (unsigned long long)queue_slot);
		return;
	}
	g_release_shared_fn = (void (*)(void *))dlsym(RTLD_DEFAULT, RW_BB26_LIBCXX_REL_SHARED_SYM);
	g_ims_queue_slot = (volatile uintptr_t *)(uintptr_t)queue_slot;
	g_ipt_mgr_slot = (volatile uintptr_t *)(uintptr_t)mgr_slot;
	__atomic_store_n(&g_rtp_guard_ready, 1, __ATOMIC_RELEASE);
	bb_log("bb_compat: ipt rtp guard armed (span=0x%llx rel=%d)",
	    (unsigned long long)(queue_slot - mgr_slot), g_release_shared_fn != NULL ? 1 : 0);
	rw_bb26_maybe_nudge_rtp_guard(true);
}

static void
bb_compat_phase1_init(const char *prog)
{
	bool is_cc = (prog != NULL && strcmp(prog, "CommCenter") == 0);
	bb_log("bb_compat[%d %s]: phase1 init (is_cc=%d)", (int)getpid(), prog ? prog : "?", (int)is_cc);
	if (is_cc) {
		__atomic_store_n(&g_ap_media_active, 1, __ATOMIC_RELEASE);
		bb_log("bb_compat: sym probe merge=%d vcb=%d apm=%d",
		    dlsym(RTLD_DEFAULT, "_Z28dictAfterMergingPlistsAtPathRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEERKNS_6vectorIS5_NS3_IS5_EEEE") != NULL ? 1 : 0,
		    dlsym(RTLD_DEFAULT, "_Z28VerifyCarrierBundleSignatureRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE15CBSignatureType16SignatureKeyType") != NULL ? 1 : 0,
		    dlsym(RTLD_DEFAULT, "_ZN2sd28IMSSubscriberConfigInterface21shouldUseAPMediaStackEbbb") != NULL ? 1 : 0);
		rw_bb26_init_ipt_rtp_guard();
		rw_bb26_override_capability_bool("_ZN12capabilities3abs10shouldBootEv",
		    "shouldBoot", false, 0u);
	}
	rw_bb26_override_capability_bool("_ZN12capabilities3abs26shouldPanicOnBasebandResetEv",
	    "shouldPanicOnBasebandReset", true, 0u);
	rw_bb26_override_capability_scalar("_ZN12capabilities2ct29getProvisioningProfileSupportEv",
	    "getProvisioningProfileSupport", 4u, 0uLL);
	rw_bb26_override_capability_scalar("_ZN12capabilities2ct23supportedVinylSlotCountEv",
	    "supportedVinylSlotCount", 8u, 0uLL);
	if (is_cc) {
		rw_bb26_override_capability_scalar("_ZN12capabilities2ct45supportsSimultaneousNRStandaloneInDualSIMModeEv",
		    "supportsSimultaneousNRStandaloneInDualSIMMode", 1u, 0uLL);
		rw_bb26_override_capability_scalar("_ZN12capabilities5radio25getPacketFilteringVersionEv",
		    "getPacketFilteringVersion", 4u, 0uLL);
		rw_bb26_override_capability_scalar("_ZN12capabilities2ct24supportedPDPContextCountEv",
		    "supportedPDPContextCount", 8u, 4uLL);
		rw_bb26_override_capability_scalar("_ZN12capabilities2ct30supportsEmergencyQMIExtensionsEv",
		    "supportsEmergencyQMIExtensions", 1u, 0uLL);
		rw_bb26_disable_skywalk_feature_flag();
	}
}
