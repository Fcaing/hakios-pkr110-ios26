#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t strip_ptr(const void *p) {
    return (uint64_t)(uintptr_t)p & 0x0000ffffffffffffULL;
}

static int find_image(const char *path, const struct mach_header_64 **mh_out, intptr_t *slide_out) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    uint32_t cnt = _dyld_image_count();
    for (uint32_t i = 0; i < cnt; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && (strcmp(nm, path) == 0 || strstr(nm, base) != NULL)) {
            *mh_out = (const struct mach_header_64 *)_dyld_get_image_header(i);
            *slide_out = _dyld_get_image_vmaddr_slide(i);
            return 1;
        }
    }
    return 0;
}

static const struct section_64 *find_section(const struct mach_header_64 *mh,
                                             const char *seg_prefix, const char *sect_name) {
    const uint8_t *lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *cmd = (const struct load_command *)lc;
        if (cmd->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (!seg_prefix || strncmp(seg->segname, seg_prefix, strlen(seg_prefix)) == 0) {
                const struct section_64 *sects = (const struct section_64 *)(seg + 1);
                for (uint32_t s = 0; s < seg->nsects; s++) {
                    if (strncmp(sects[s].sectname, sect_name, 16) == 0) {
                        return &sects[s];
                    }
                }
            }
        }
        lc += cmd->cmdsize;
    }
    return NULL;
}

static uint64_t find_cstring(const char *cs, uint64_t sz, const char *needle) {
    size_t nl = strlen(needle);
    uint64_t off = 0;
    while (off < sz) {
        const char *s = cs + off;
        size_t slen = strnlen(s, (size_t)(sz - off));
        if (slen >= nl && strcmp(s, needle) == 0) {
            return (uint64_t)(uintptr_t)s;
        }
        off += slen + 1;
    }
    /* fallback substring match */
    off = 0;
    while (off < sz) {
        const char *s = cs + off;
        size_t slen = strnlen(s, (size_t)(sz - off));
        if (strstr(s, needle) != NULL) {
            return (uint64_t)(uintptr_t)s;
        }
        off += slen + 1;
    }
    return 0;
}

static void dump_cstrings_around(FILE *out, const char *cs, uint64_t sz, const char *anchor,
                                 uint64_t back, uint64_t fwd) {
    uint64_t hit = find_cstring(cs, sz, anchor);
    fprintf(out, "\n--- Strings around '%s' (hit=0x%llx) ---\n", anchor, (unsigned long long)hit);
    if (!hit) return;
    uint64_t base = (uint64_t)(uintptr_t)cs;
    uint64_t start = (hit > base + back) ? (hit - back) : base;
    uint64_t stop = (hit + fwd < base + sz) ? (hit + fwd) : (base + sz);
    /* advance start to next NUL if in middle of string */
    if (start > base && *(const char *)(uintptr_t)(start - 1) != '\0') {
        while (start < stop && *(const char *)(uintptr_t)start != '\0') start++;
        if (start < stop) start++;
    }
    uint64_t cur = start;
    while (cur < stop) {
        const char *s = (const char *)(uintptr_t)cur;
        size_t slen = strnlen(s, (size_t)(stop - cur));
        if (slen > 0 && slen < 240) {
            int ok = 1;
            for (size_t i = 0; i < slen; i++) {
                unsigned char c = (unsigned char)s[i];
                if (c != '\n' && c != '\r' && c != '\t' && (c < 0x20 || c > 0x7e)) {
                    ok = 0; break;
                }
            }
            if (ok) fprintf(out, "  +0x%llx: %s\n", (unsigned long long)(cur - base), s);
        }
        cur += slen + 1;
    }
}

static void dump_insns(FILE *out, const char *label, uint64_t addr, uint32_t count) {
    const uint32_t *p = (const uint32_t *)(uintptr_t)addr;
    fprintf(out, "  CODE %s base=0x%llx count=%u:\n", label, (unsigned long long)addr, count);
    for (uint32_t i = 0; i < count; i++) {
        if ((i % 8) == 0) fprintf(out, "    0x%llx:", (unsigned long long)(addr + i * 4ULL));
        fprintf(out, " %08x", p[i]);
        if ((i % 8) == 7 || i + 1 == count) fprintf(out, "\n");
    }
}

static void find_adrp_add_refs(FILE *out, const char *tag, const uint32_t *text, uint64_t text_sz,
                               uint64_t target_va, uint32_t before, uint32_t after) {
    fprintf(out, "\n--- Code refs to %s (0x%llx) ---\n", tag, (unsigned long long)target_va);
    if (!target_va) return;
    uint64_t text_base = (uint64_t)(uintptr_t)text;
    uint32_t n = (uint32_t)(text_sz / 4);
    uint64_t want_page = target_va & ~0xfffULL;
    uint32_t want_off = (uint32_t)(target_va & 0xfffULL);
    int hits = 0;
    for (uint32_t i = 0; i < n && hits < 8; i++) {
        uint32_t insn = text[i];
        if ((insn & 0x9f000000u) == 0x90000000u) {
            int64_t immhi = (int64_t)((int32_t)(insn << 8) >> 13); /* bits 23..5, signed 19b */
            uint32_t immlo = (insn >> 29) & 3u;
            int64_t imm = (immhi << 2) | immlo;
            uint64_t pc = text_base + (uint64_t)i * 4ULL;
            uint64_t page = (pc & ~0xfffULL) + (uint64_t)(imm << 12);
            if (page == want_page) {
                uint32_t rd = insn & 31u;
                for (uint32_t j = 1; j <= 4 && i + j < n; j++) {
                    uint32_t insn2 = text[i + j];
                    if ((insn2 & 0xffc00000u) == 0x91000000u) { /* ADD Xd, Xn, #imm12 */
                        uint32_t rn = (insn2 >> 5) & 31u;
                        uint32_t imm12 = (insn2 >> 10) & 0xfffu;
                        if (rn == rd && imm12 == want_off) {
                            fprintf(out, "  HIT @ 0x%llx (adrp+add +%u)\n", (unsigned long long)pc, j);
                            uint32_t s = (i > before) ? (i - before) : 0;
                            uint32_t e = (i + after < n) ? (i + after) : n;
                            dump_insns(out, tag, text_base + (uint64_t)s * 4ULL, e - s);
                            hits++;
                            break;
                        }
                    }
                }
            }
        }
    }
}

static void scan_pointer_slots(FILE *out, const struct mach_header_64 *mh, intptr_t slide,
                               const char *name, uint64_t target_va) {
    if (!target_va) return;
    const uint8_t *lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *cmd = (const struct load_command *)lc;
        if (cmd->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (strncmp(seg->segname, "__DATA", 6) == 0 || strncmp(seg->segname, "__AUTH", 6) == 0) {
                const struct section_64 *sects = (const struct section_64 *)(seg + 1);
                for (uint32_t s = 0; s < seg->nsects; s++) {
                    if (strstr(sects[s].sectname, "got") || strstr(sects[s].sectname, "ptr") ||
                        strstr(sects[s].sectname, "const") || strstr(sects[s].sectname, "data")) {
                        uint64_t base = sects[s].addr + (uint64_t)slide;
                        uint64_t cnt = sects[s].size / 8ULL;
                        const uint64_t *slots = (const uint64_t *)(uintptr_t)base;
                        for (uint64_t k = 0; k < cnt; k++) {
                            uint64_t raw = slots[k];
                            uint64_t st = raw & 0x0000ffffffffffffULL;
                            if (st == target_va || (target_va != 0 && (raw & 0xffffffffULL) == (target_va & 0xffffffffULL))) {
                                fprintf(out, "  SLOT MATCH %s: %s,%s slot=0x%llx raw=0x%llx stripped=0x%llx\n",
                                        name, seg->segname, sects[s].sectname,
                                        (unsigned long long)(base + k * 8ULL),
                                        (unsigned long long)raw, (unsigned long long)st);
                            }
                        }
                    }
                }
            }
        }
        lc += cmd->cmdsize;
    }
}

int main(void) {
    FILE *out = fopen("/tmp/bb_peek.txt", "w");
    if (!out) { printf("bb_peek: fopen failed\n"); return 1; }

    void *h_abm = dlopen("/usr/lib/libBasebandManager.dylib", RTLD_LAZY);
    void *h_bbu = dlopen("/usr/lib/libBBUpdaterDynamic.dylib", RTLD_LAZY);
    void *h_tb  = dlopen("/usr/lib/libTelephonyBasebandDynamic.dylib", RTLD_LAZY);
    void *h_abp = dlopen("/usr/lib/libIOABP.dylib", RTLD_LAZY);
    fprintf(out, "dlopen abm=%p bbu=%p tb=%p abp=%p\n", h_abm, h_bbu, h_tb, h_abp);

    const struct mach_header_64 *mh_abm = NULL, *mh_tb = NULL;
    intptr_t sl_abm = 0, sl_tb = 0;
    find_image("/usr/lib/libBasebandManager.dylib", &mh_abm, &sl_abm);
    find_image("/usr/lib/libTelephonyBasebandDynamic.dylib", &mh_tb, &sl_tb);

    static const char *const syms[] = {
        "BBUpdaterExecCommand", "BBUpdaterExtremeCreate", "BBUpdaterExtremeCreateWithError",
        "BBUpdaterExtremeCreateWithParams", "BasebandUpdaterExecCommand", NULL
    };
    uint64_t sym_addrs[5] = {0};
    for (int i = 0; syms[i] && h_bbu; i++) {
        void *p = dlsym(h_bbu, syms[i]);
        sym_addrs[i] = p ? strip_ptr(p) : 0;
        fprintf(out, "SYM %s: raw=%p stripped=0x%llx\n", syms[i], p, (unsigned long long)sym_addrs[i]);
        if (i == 0 && sym_addrs[i]) {
            dump_insns(out, "BBUpdaterExecCommand", sym_addrs[i], 32);
        }
    }

    if (mh_abm) {
        const struct section_64 *cs_s = find_section(mh_abm, "__TEXT", "__cstring");
        const struct section_64 *tx_s = find_section(mh_abm, "__TEXT", "__text");
        const char *cs = cs_s ? (const char *)(uintptr_t)(cs_s->addr + (uint64_t)sl_abm) : NULL;
        const uint32_t *tx = tx_s ? (const uint32_t *)(uintptr_t)(tx_s->addr + (uint64_t)sl_abm) : NULL;
        if (cs) {
            dump_cstrings_around(out, cs, cs_s->size, "boot::debugArguments", 1024, 2048);
            dump_cstrings_around(out, cs, cs_s->size, "BBUpdaterExecCommand failed returning output", 512, 1024);
            dump_cstrings_around(out, cs, cs_s->size, "performBootup", 512, 1024);
        }
        fprintf(out, "\n--- GOT/PTR slots in libBasebandManager ---\n");
        for (int i = 0; syms[i]; i++) {
            scan_pointer_slots(out, mh_abm, sl_abm, syms[i], sym_addrs[i]);
        }
        if (cs && tx) {
            uint64_t h1 = find_cstring(cs, cs_s->size, "BBUpdaterExecCommand failed returning output");
            uint64_t h2 = find_cstring(cs, cs_s->size, "performBootup");
            find_adrp_add_refs(out, "BBUpdaterExecCommand failed returning output", tx, tx_s->size, h1, 64, 32);
            find_adrp_add_refs(out, "performBootup", tx, tx_s->size, h2, 64, 32);
        }
    }

    if (mh_tb) {
        const struct section_64 *cs_s = find_section(mh_tb, "__TEXT", "__cstring");
        const struct section_64 *tx_s = find_section(mh_tb, "__TEXT", "__text");
        const char *cs = cs_s ? (const char *)(uintptr_t)(cs_s->addr + (uint64_t)sl_tb) : NULL;
        const uint32_t *tx = tx_s ? (const uint32_t *)(uintptr_t)(tx_s->addr + (uint64_t)sl_tb) : NULL;
        if (cs && tx) {
            uint64_t h_abp = find_cstring(cs, cs_s->size, "failed to retrieve ABP boot stage property");
            uint64_t h_bs = find_cstring(cs, cs_s->size, "bootstage");
            fprintf(out, "\nlibTB bootstage str=0x%llx, failed_abp str=0x%llx\n",
                    (unsigned long long)h_bs, (unsigned long long)h_abp);
            find_adrp_add_refs(out, "failed to retrieve ABP boot stage property", tx, tx_s->size, h_abp, 64, 64);

            fprintf(out, "\n--- MOV W?, #33 in libTelephonyBasebandDynamic ---\n");
            uint32_t n = (uint32_t)(tx_s->size / 4);
            uint64_t tb_base = (uint64_t)(uintptr_t)tx;
            for (uint32_t i = 0; i < n; i++) {
                uint32_t w = tx[i];
                if ((w & 0xffffffe0u) == 0x52800420u || (w & 0xffffffe0u) == 0xd2800420u) {
                    fprintf(out, "  MOV #33 @ 0x%llx (insn=%08x rd=%u)\n",
                            (unsigned long long)(tb_base + i * 4ULL), w, w & 31u);
                    uint32_t s = (i > 16) ? (i - 16) : 0;
                    uint32_t e = (i + 16 < n) ? (i + 16) : n;
                    dump_insns(out, "sel33", tb_base + s * 4ULL, e - s);
                }
            }
        }
    }

    long sz = ftell(out);
    fclose(out);
    printf("bb_peek: wrote %ld bytes to /tmp/bb_peek.txt\n", sz);
    return 0;
}
