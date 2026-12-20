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
    return 0;
}

int main(void) {
    FILE *out = fopen("/tmp/bb_peek2.txt", "w");
    if (!out) {
        printf("bb_peek2: fopen failed\n");
        return 1;
    }

    void *h_abm = dlopen("/usr/lib/libBasebandManager.dylib", RTLD_LAZY);
    void *h_bbu = dlopen("/usr/lib/libBBUpdaterDynamic.dylib", RTLD_LAZY);
    uint64_t bbu_addr = strip_ptr(dlsym(h_bbu, "BBUpdaterExecCommand"));
    fprintf(out, "dlopen abm=%p bbu=%p BBUpdaterExecCommand=0x%llx\n",
            h_abm, h_bbu, (unsigned long long)bbu_addr);

    const struct mach_header_64 *mh_abm = NULL;
    intptr_t sl_abm = 0;
    find_image("/usr/lib/libBasebandManager.dylib", &mh_abm, &sl_abm);
    fprintf(out, "sl_abm=0x%llx\n", (unsigned long long)sl_abm);

    uint64_t hit = 0;
    if (mh_abm) {
        const struct section_64 *cs_s = find_section(mh_abm, "__TEXT", "__cstring");
        const struct section_64 *tx_s = find_section(mh_abm, "__TEXT", "__text");
        const char *cs = cs_s ? (const char *)(uintptr_t)(cs_s->addr + (uint64_t)sl_abm) : NULL;
        const uint32_t *tx = tx_s ? (const uint32_t *)(uintptr_t)(tx_s->addr + (uint64_t)sl_abm) : NULL;
        if (cs && tx) {
            uint64_t s_fail = find_cstring(cs, cs_s->size, "BBUpdaterExecCommand failed returning output");
            uint64_t text_base = (uint64_t)(uintptr_t)tx;
            uint32_t n = (uint32_t)(tx_s->size / 4);
            for (uint32_t i = 0; i + 1 < n; i++) {
                uint32_t w0 = tx[i], w1 = tx[i + 1];
                if ((w0 & 0x9f000000u) == 0x90000000u && (w1 & 0xffc00000u) == 0x91000000u) {
                    uint32_t rd = w0 & 31u, rn = (w1 >> 5) & 31u;
                    if (rd == rn) {
                        int64_t immhi = (int32_t)(w0 << 8) >> 13;
                        int64_t immlo = (w0 >> 29) & 3;
                        int64_t pg_off = (immhi << 2) | immlo;
                        uint64_t pc = text_base + i * 4ULL;
                        uint64_t adrp_val = (pc & ~0xfffULL) + (uint64_t)(pg_off << 12);
                        uint64_t add_imm = (w1 >> 10) & 0xfffu;
                        if (w1 & (1u << 22)) add_imm <<= 12;
                        if (adrp_val + add_imm == s_fail) {
                            hit = pc;
                            break;
                        }
                    }
                }
            }
            fprintf(out, "hit=0x%llx\n", (unsigned long long)hit);
            if (hit) {
                uint32_t hit_idx = (uint32_t)((hit - text_base) / 4ULL);
                uint32_t start_idx = (hit_idx >= 256) ? (hit_idx - 256) : 0;
                uint32_t end_idx = (hit_idx >= 64) ? (hit_idx - 64) : hit_idx;
                fprintf(out, "CODE pre_fail base=0x%llx count=%u:\n",
                        (unsigned long long)(text_base + start_idx * 4ULL), end_idx - start_idx);
                for (uint32_t j = start_idx; j < end_idx; j++) {
                    if (((j - start_idx) % 8) == 0)
                        fprintf(out, "  0x%llx:", (unsigned long long)(text_base + j * 4ULL));
                    fprintf(out, " %08x", tx[j]);
                    if (((j - start_idx) % 8) == 7 || j + 1 == end_idx)
                        fprintf(out, "\n");
                }
                fprintf(out, "--- BL refs in window ---\n");
                for (uint32_t j = start_idx; j < end_idx; j++) {
                    uint32_t w = tx[j];
                    uint64_t pc = text_base + j * 4ULL;
                    if ((w & 0xfc000000u) == 0x94000000u) {
                        int32_t off26 = (int32_t)(w << 6) >> 6;
                        uint64_t tgt = pc + (int64_t)off26 * 4LL;
                        Dl_info info;
                        memset(&info, 0, sizeof(info));
                        int dlok = dladdr((const void *)(uintptr_t)tgt, &info);
                        const uint32_t *st = (const uint32_t *)(uintptr_t)tgt;
                        uint64_t stub_tgt = 0;
                        Dl_info sinfo;
                        memset(&sinfo, 0, sizeof(sinfo));
                        if ((st[0] & 0x9f00001fu) == 0x90000010u && (st[1] & 0xffc003ffu) == 0xf9400210u) {
                            int64_t immhi = (int32_t)(st[0] << 8) >> 13;
                            int64_t immlo = (st[0] >> 29) & 3;
                            uint64_t pg = (tgt & ~0xfffULL) + (uint64_t)(((immhi << 2) | immlo) << 12);
                            uint64_t loff = ((st[1] >> 10) & 0xfffu) << 3;
                            uint64_t got_val = *(const uint64_t *)(uintptr_t)(pg + loff);
                            stub_tgt = got_val & 0x0000ffffffffffffULL;
                        } else if ((st[0] & 0x9f00001fu) == 0x90000011u && (st[1] & 0xffc003ffu) == 0x91000231u) {
                            int64_t immhi = (int32_t)(st[0] << 8) >> 13;
                            int64_t immlo = (st[0] >> 29) & 3;
                            uint64_t pg = (tgt & ~0xfffULL) + (uint64_t)(((immhi << 2) | immlo) << 12);
                            uint64_t aoff = (st[1] >> 10) & 0xfffu;
                            uint64_t got_val = *(const uint64_t *)(uintptr_t)(pg + aoff);
                            stub_tgt = got_val & 0x0000ffffffffffffULL;
                        }
                        if (stub_tgt) dladdr((const void *)(uintptr_t)stub_tgt, &sinfo);
                        fprintf(out, "  0x%llx: BL 0x%llx (dl=%d %s : %s) stub=0x%llx (%s : %s)\n",
                                (unsigned long long)pc, (unsigned long long)tgt,
                                dlok, info.dli_fname ? info.dli_fname : "-", info.dli_sname ? info.dli_sname : "-",
                                (unsigned long long)stub_tgt,
                                sinfo.dli_fname ? sinfo.dli_fname : "-", sinfo.dli_sname ? sinfo.dli_sname : "-");
                    }
                }
            }
        }
    }

    long sz = ftell(out);
    fclose(out);
    printf("bb_peek2b: sz=%ld hit=0x%llx\n", sz, (unsigned long long)hit);
    return 0;
}
