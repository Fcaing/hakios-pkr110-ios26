/*
 * Phase 2 helpers for bb_compat_p1.inc: NoSkywalk (PSVoiceOnApUseSkywalk=false) decoder.
 */
#define RW_BB26_FF_PROLOGUE_INSNS      22u
#define RW_BB26_FF_MAX_DATA_SPAN       64u
#define RW_BB26_FF_SKYWALK_DOMAIN      "ipTelephony"
#define RW_BB26_FF_SKYWALK_FEATURE     "PSVoiceOnApUseSkywalk"
#define RW_BB26_FF_SKYWALK_ENTRY       "ipTelephony/PSVoiceOnApUseSkywalk"

typedef struct {
	uint64_t once_addr;
	uint64_t flag_addr;
} rw_bb26_ff_env_t;

static int g_disable_skywalk_active;
static uint32_t g_skywalk_ff_count;
static uint32_t g_sms_fallback_patch_count;

extern bool _os_feature_enabled_impl(const char *domain, const char *feature);

static bool
rw_bb26_should_disable_skywalk_ff(bool active, const char *domain, const char *feature)
{
	return active && domain != NULL && feature != NULL &&
	    strcmp(domain, RW_BB26_FF_SKYWALK_DOMAIN) == 0 &&
	    strcmp(feature, RW_BB26_FF_SKYWALK_FEATURE) == 0;
}

static bool
rw_bb26_append_ff_disabled(const char *existing, const char *entry, char *out, size_t out_cap)
{
	if (entry == NULL || entry[0] == '\0' || out == NULL || out_cap == 0u) return false;
	size_t entry_len = strlen(entry);
	if (existing == NULL || existing[0] == '\0') {
		if (entry_len + 1u > out_cap) return false;
		memcpy(out, entry, entry_len + 1u);
		return true;
	}
	const char *p = existing;
	while (*p != '\0') {
		const char *sep = strchr(p, ':');
		size_t tok_len = (sep != NULL) ? (size_t)(sep - p) : strlen(p);
		if (tok_len == entry_len && memcmp(p, entry, entry_len) == 0) {
			size_t ex_len = strlen(existing);
			if (ex_len + 1u > out_cap) return false;
			memcpy(out, existing, ex_len + 1u);
			return true;
		}
		if (sep == NULL) break;
		p = sep + 1;
	}
	size_t ex_len = strlen(existing);
	bool need_sep = existing[ex_len - 1u] != ':';
	size_t total = ex_len + (need_sep ? 1u : 0u) + entry_len;
	if (total + 1u > out_cap) return false;
	memcpy(out, existing, ex_len);
	if (need_sep) out[ex_len++] = ':';
	memcpy(out + ex_len, entry, entry_len);
	out[ex_len + entry_len] = '\0';
	return true;
}

static bool
rw_bb26_decode_ff_env_flag(uint64_t fn_pc, const uint32_t insns[RW_BB26_FF_PROLOGUE_INSNS],
    rw_bb26_ff_env_t *out)
{
	uint64_t canary_page = 0, once_page = 0, flag_page = 0;
	if (fn_pc == 0u || (fn_pc & 3u) != 0u || insns == NULL || out == NULL) return false;
	if (insns[0] != 0xD503237Fu || insns[1] != 0xD101C3FFu ||
	    insns[2] != 0xA9035FF8u || insns[3] != 0xA90457F6u ||
	    insns[4] != 0xA9054FF4u || insns[5] != 0xA9067BFDu ||
	    insns[6] != 0x910183FDu || insns[7] != 0xAA0103F4u ||
	    insns[8] != 0xAA0003F5u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 9u * 4u, insns[9], 8u, &canary_page)) return false;
	if ((insns[10] & 0xFFC003FFu) != 0xF9400108u || insns[11] != 0xF9400108u ||
	    (insns[12] & 0xFFC003FFu) != 0xF90003E8u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 13u * 4u, insns[13], 8u, &once_page)) return false;
	if ((insns[14] & 0xFFC003FFu) != 0xF9400108u || insns[15] != 0xB100051Fu ||
	    (insns[16] & 0xFF00001Fu) != 0x54000001u) return false;
	uint32_t bne_i = (insns[16] >> 5) & 0x7FFFFu;
	if (bne_i == 0u || (bne_i & 0x40000u) != 0u) return false;
	if ((insns[17] & 0xFC000000u) != 0x94000000u || (insns[18] & 0xFF00001Fu) != 0xB4000000u) return false;
	uint32_t cbz_i = (insns[18] >> 5) & 0x7FFFFu;
	if (cbz_i == 0u || (cbz_i & 0x40000u) != 0u) return false;
	if (!rw_bb26_decode_adrp_reg(fn_pc + 19u * 4u, insns[19], 8u, &flag_page)) return false;
	if ((insns[20] & 0xFFC003FFu) != 0x39400108u || (insns[21] & 0xFFF8001Fu) != 0x37000008u) return false;
	uint32_t tbnz_i = (insns[21] >> 5) & 0x3FFFu;
	if (tbnz_i == 0u || (tbnz_i & 0x2000u) != 0u) return false;
	uint64_t once_addr = once_page + ((insns[14] >> 10) & 0xFFFu) * 8u;
	uint64_t flag_addr = flag_page + ((insns[20] >> 10) & 0xFFFu);
	if (once_addr <= flag_addr || (once_addr & 7u) != 0u ||
	    (once_addr - flag_addr) > RW_BB26_FF_MAX_DATA_SPAN) return false;
	out->once_addr = once_addr;
	out->flag_addr = flag_addr;
	return true;
}
