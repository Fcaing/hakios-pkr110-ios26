#include <ctype.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ci_contains(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    if (!nl) return 1;
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, nl) == 0) return 1;
    }
    return 0;
}

static uint64_t read_uleb(const uint8_t **p, const uint8_t *end) {
    uint64_t v = 0;
    unsigned shift = 0;
    while (*p < end && shift < 64) {
        uint8_t b = *(*p)++;
        v |= (uint64_t)(b & 0x7f) << shift;
        if ((b & 0x80) == 0) break;
        shift += 7;
    }
    return v;
}

static void walk_trie(FILE *out, const uint8_t *base, const uint8_t *end,
                      const uint8_t *node, char *buf, size_t pos, size_t cap,
                      const char *const *filters, int depth, int *hits) {
    if (!node || node < base || node >= end || depth > 64 || *hits >= 400) return;
    const uint8_t *p = node;
    uint64_t term_sz = read_uleb(&p, end);
    if (term_sz > 0 && p + term_sz <= end) {
        buf[pos] = '\0';
        for (int i = 0; filters[i]; i++) {
            if (ci_contains(buf, filters[i])) {
                uint64_t flags = read_uleb(&p, end);
                uint64_t addr_off = read_uleb(&p, end);
                fprintf(out, "  EXP 0x%llx (f=%llu) %s\n",
                        (unsigned long long)addr_off, (unsigned long long)flags, buf);
                (*hits)++;
                break;
            }
        }
        p = node;
        term_sz = read_uleb(&p, end);
        p += term_sz;
    }
    if (p >= end) return;
    uint8_t children = *p++;
    for (uint8_t c = 0; c < children && p < end && *hits < 400; c++) {
        size_t npos = pos;
        while (p < end && *p != '\0') {
            if (npos + 1 < cap) buf[npos++] = (char)*p;
            p++;
        }
        if (p >= end) break;
        p++; /* skip NUL */
        uint64_t child_off = read_uleb(&p, end);
        if (child_off > 0 && base + child_off < end) {
            walk_trie(out, base, end, base + child_off, buf, npos, cap, filters, depth + 1, hits);
        }
    }
}

static void inspect_image(FILE *out, const char *want_path, const char *const *str_filters,
                          const char *const *sym_filters) {
    void *h = dlopen(want_path, RTLD_LAZY);
    fprintf(out, "\n=== %s (dlopen=%p err=%s) ===\n", want_path, h, h ? "ok" : dlerror());
    if (!h) return;

    const char *base_name = strrchr(want_path, '/');
    base_name = base_name ? base_name + 1 : want_path;

    uint32_t cnt = _dyld_image_count();
    uint32_t found_idx = UINT32_MAX;
    for (uint32_t i = 0; i < cnt; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && (strcmp(nm, want_path) == 0 || strstr(nm, base_name) != NULL)) {
            found_idx = i;
            break;
        }
    }
    if (found_idx == UINT32_MAX) {
        fprintf(out, "  NOT FOUND in dyld image list\n");
        return;
    }

    const struct mach_header_64 *mh = (const struct mach_header_64 *)_dyld_get_image_header(found_idx);
    intptr_t slide = _dyld_get_image_vmaddr_slide(found_idx);
    fprintf(out, "  image[%u]=%s mh=%p slide=0x%lx ncmds=%u\n",
            found_idx, _dyld_get_image_name(found_idx), (const void *)mh, (unsigned long)slide, mh->ncmds);

    const struct segment_command_64 *linkedit = NULL;
    const struct linkedit_data_command *exports_cmd = NULL;
    const struct dyld_info_command *dyld_info = NULL;

    const uint8_t *lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *cmd = (const struct load_command *)lc;
        if (cmd->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (strcmp(seg->segname, "__LINKEDIT") == 0) {
                linkedit = seg;
            }
            const struct section_64 *sects = (const struct section_64 *)(seg + 1);
            for (uint32_t s = 0; s < seg->nsects; s++) {
                if (strcmp(sects[s].sectname, "__cstring") == 0) {
                    const char *cs = (const char *)(uintptr_t)(sects[s].addr + slide);
                    uint64_t sz = sects[s].size;
                    fprintf(out, "  __cstring @ %p size=0x%llx\n", (const void *)cs, (unsigned long long)sz);
                    uint64_t off = 0;
                    int hits = 0;
                    while (off < sz && hits < 300) {
                        const char *str = cs + off;
                        size_t slen = strnlen(str, (size_t)(sz - off));
                        if (slen > 0) {
                            for (int f = 0; str_filters[f]; f++) {
                                if (ci_contains(str, str_filters[f])) {
                                    fprintf(out, "  STR: %s\n", str);
                                    hits++;
                                    break;
                                }
                            }
                        }
                        off += slen + 1;
                    }
                }
            }
        } else if (cmd->cmd == LC_DYLD_EXPORTS_TRIE) {
            exports_cmd = (const struct linkedit_data_command *)lc;
        } else if (cmd->cmd == LC_DYLD_INFO || cmd->cmd == LC_DYLD_INFO_ONLY) {
            dyld_info = (const struct dyld_info_command *)lc;
        }
        lc += cmd->cmdsize;
    }

    if (linkedit && sym_filters && sym_filters[0]) {
        uintptr_t le_base = (uintptr_t)(linkedit->vmaddr + slide - linkedit->fileoff);
        uint32_t off = 0, sz = 0;
        if (exports_cmd) {
            off = exports_cmd->dataoff;
            sz = exports_cmd->datasize;
        } else if (dyld_info && dyld_info->export_size > 0) {
            off = dyld_info->export_off;
            sz = dyld_info->export_size;
        }
        if (sz > 0 && off >= linkedit->fileoff && (uint64_t)off + sz <= linkedit->fileoff + linkedit->filesize) {
            const uint8_t *trie = (const uint8_t *)(le_base + off);
            char sbuf[512];
            int hits = 0;
            fprintf(out, "  exports trie @ %p size=0x%x\n", (const void *)trie, sz);
            walk_trie(out, trie, trie + sz, trie, sbuf, 0, sizeof(sbuf), sym_filters, 0, &hits);
        } else {
            fprintf(out, "  no exports trie (off=0x%x sz=0x%x le_off=0x%llx le_sz=0x%llx)\n",
                    off, sz, (unsigned long long)linkedit->fileoff, (unsigned long long)linkedit->filesize);
        }
    }
}

int main(void) {
    FILE *out = fopen("/tmp/bb_inspect.txt", "w");
    if (!out) {
        printf("bb_inspect: fopen /tmp/bb_inspect.txt failed\n");
        return 1;
    }

    static const char *const abm_str[] = {
        "boot::", "Skip", "NoBoot", "PerformBootup", "BootState",
        "AppleBasebandManager.plist", "qmux", "bootstage", "debugArguments",
        "BBUpdater", NULL
    };
    static const char *const bbu_str[] = {
        "performBootup", "Skip", "Mav25", "SequencerRam", "SignedFirmwareSOCView",
        "XBLsc", "bootupInternal", "unfused", "bootstage", "debugArguments",
        "kBBUReturn", "Fusing", "efs", NULL
    };
    static const char *const bbu_sym[] = { "BBUpdater", "Boot", "Command", "performBootup", NULL };
    static const char *const ioabp_str[] = {
        "bootstage", "logSnapshotBufferSize", "AppleBasebandPCIControl",
        "AppleBasebandPCIInterface", "ABPInterfaceProtocol", "AMSS", "SBL", "PBL", "mission", NULL
    };
    static const char *const tb_str[] = {
        "TelephonyBaseband", "selector", "AppleBaseband", "Fail", "Method", NULL
    };
    static const char *const tb_sym[] = { "TelephonyBaseband", NULL };

    inspect_image(out, "/usr/lib/libBasebandManager.dylib", abm_str, NULL);
    inspect_image(out, "/usr/lib/libBBUpdaterDynamic.dylib", bbu_str, bbu_sym);
    inspect_image(out, "/usr/lib/libIOABP.dylib", ioabp_str, NULL);
    inspect_image(out, "/usr/lib/libTelephonyBasebandDynamic.dylib", tb_str, tb_sym);

    long sz = ftell(out);
    fclose(out);
    printf("bb_inspect: wrote %ld bytes to /tmp/bb_inspect.txt\n", sz);
    return 0;
}
