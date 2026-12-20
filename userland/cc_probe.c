#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <mach-o/dyld.h>

struct live_sec {
    char seg[20];
    char name[20];
    uint64_t addr;
    uint64_t size;
    uint32_t flags;
};

static void print_safe(const char *s, size_t max_chars) {
    int digits = 0;
    for (size_t i = 0; i < max_chars && s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= '0' && c <= '9') {
            digits++;
            if (digits == 9) printf("***");
            if (digits < 9) putchar(c);
        } else {
            digits = 0;
            if (c >= 0x20 && c < 0x7f) putchar(c);
            else printf("\\x%02x", c);
        }
    }
}

static int find_loaded_image(const char *suffix, const struct mach_header_64 **mh_out, intptr_t *slide_out) {
    uint32_t cnt = _dyld_image_count();
    size_t slen = strlen(suffix);
    for (uint32_t i = 0; i < cnt; i++) {
        const char *name = _dyld_get_image_name(i);
        if (!name) continue;
        size_t nlen = strlen(name);
        if (nlen >= slen && strcmp(name + nlen - slen, suffix) == 0) {
            *mh_out = (const struct mach_header_64 *)_dyld_get_image_header(i);
            *slide_out = _dyld_get_image_vmaddr_slide(i);
            return 0;
        }
    }
    return -1;
}

static int parse_live_macho(const struct mach_header_64 *mh, intptr_t slide,
                            struct live_sec *secs, int *n_secs, struct live_sec *text_out) {
    *n_secs = 0;
    memset(text_out, 0, sizeof(*text_out));
    if (!mh || mh->magic != MH_MAGIC_64) return -1;

    const uint8_t *lc_ptr = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)lc_ptr;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc_ptr;
            const struct section_64 *s = (const struct section_64 *)(seg + 1);
            for (uint32_t j = 0; j < seg->nsects; j++) {
                if (s[j].size == 0) continue;
                struct live_sec ls;
                memset(&ls, 0, sizeof(ls));
                snprintf(ls.seg, sizeof(ls.seg), "%.16s", s[j].segname);
                snprintf(ls.name, sizeof(ls.name), "%.16s", s[j].sectname);
                ls.addr = (uint64_t)((intptr_t)s[j].addr + slide);
                ls.size = s[j].size;
                ls.flags = s[j].flags;
                if (strcmp(ls.seg, "__TEXT") == 0) {
                    if (*n_secs < 64) secs[(*n_secs)++] = ls;
                    if (strcmp(ls.name, "__text") == 0) *text_out = ls;
                }
            }
        }
        lc_ptr += lc->cmdsize;
    }
    return text_out->size ? 0 : -1;
}

static int is_string_sec(const struct live_sec *s) {
    if (strcmp(s->seg, "__TEXT") != 0) return 0;
    if ((s->flags & SECTION_TYPE) == S_CSTRING_LITERALS) return 1;
    if (strstr(s->name, "string") != NULL || strcmp(s->name, "__cstring") == 0 ||
        strcmp(s->name, "__oslogstring") == 0 || strcmp(s->name, "__objc_classname") == 0 ||
        strcmp(s->name, "__objc_methname") == 0) return 1;
    return 0;
}

static const char *va_to_str(const struct live_sec *secs, int n_secs, uint64_t va) {
    for (int i = 0; i < n_secs; i++) {
        if (va >= secs[i].addr && va < secs[i].addr + secs[i].size && is_string_sec(&secs[i])) {
            return (const char *)(uintptr_t)va;
        }
    }
    return NULL;
}

static int decode_adrp_add(const uint32_t *insns, size_t n_insns, size_t idx,
                           uint64_t text_addr, uint64_t *target_out) {
    uint32_t w0 = insns[idx];
    if ((w0 & 0x9f000000u) != 0x90000000u) return 0;
    uint32_t rd = w0 & 0x1fu;
    int64_t immlo = (w0 >> 29) & 0x3;
    int64_t immhi = (w0 >> 5) & 0x7ffff;
    int64_t simm = ((immhi << 2) | immlo);
    if (simm & (1LL << 20)) simm |= ~((1LL << 21) - 1);
    uint64_t pc = text_addr + idx * 4ULL;
    uint64_t page = (pc & ~0xfffULL) + (uint64_t)(simm << 12);
    for (size_t k = 1; k <= 8 && idx + k < n_insns; k++) {
        uint32_t wk = insns[idx + k];
        if ((wk & 0xff800000u) == 0x91000000u) {
            uint32_t rn = (wk >> 5) & 0x1fu;
            uint32_t rdk = wk & 0x1fu;
            if (rn == rd) {
                uint32_t imm12 = (wk >> 10) & 0xfffu;
                uint32_t sh = (wk >> 22) & 1u;
                *target_out = page + (imm12 << (sh ? 12 : 0));
                return 1;
            }
            if (rdk == rd) return 0;
        }
        if ((wk & 0xfc000000u) == 0x94000000u || (wk & 0xfc000000u) == 0x14000000u) return 0;
    }
    return 0;
}

__attribute__((unused)) static uint64_t find_func_start(const uint32_t *insns, size_t idx, uint64_t text_addr) {
    for (size_t back = 0; back <= 512 && back <= idx; back++) {
        size_t j = idx - back;
        if (insns[j] == 0xd503237fu)
            return text_addr + j * 4ULL;
    }
    return text_addr + idx * 4ULL;
}

static void dump_va_range(const char *label, const struct live_sec *secs, int n_secs,
                          const uint32_t *insns, size_t n_insns, uint64_t text_addr,
                          uint64_t lo_va, uint64_t hi_va) {
    size_t lo = (lo_va > text_addr) ? (size_t)((lo_va - text_addr) / 4ULL) : 0;
    size_t hi = (hi_va > text_addr) ? (size_t)((hi_va - text_addr) / 4ULL) : 0;
    if (hi > n_insns) hi = n_insns;
    printf("=== %s [0x%llx..0x%llx) ===\n", label,
           (unsigned long long)(text_addr + lo * 4ULL),
           (unsigned long long)(text_addr + hi * 4ULL));
    for (size_t i = lo; i < hi; i++) {
        uint64_t va = text_addr + i * 4ULL;
        uint32_t w = insns[i];
        printf("CODE 0x%llx: 0x%02x 0x%02x 0x%02x 0x%02x",
               (unsigned long long)va, w & 0xff, (w >> 8) & 0xff, (w >> 16) & 0xff, (w >> 24) & 0xff);
        uint64_t tgt = 0;
        if (decode_adrp_add(insns, n_insns, i, text_addr, &tgt)) {
            const char *s = va_to_str(secs, n_secs, tgt);
            if (s) { printf(" ; str@0x%llx=\"", (unsigned long long)tgt); print_safe(s, 72); printf("\""); }
            else printf(" ; addr@0x%llx", (unsigned long long)tgt);
        } else if ((w & 0xfc000000u) == 0x94000000u || (w & 0xfc000000u) == 0x14000000u) {
            int64_t off = ((int32_t)(w << 6) >> 6) * 4LL;
            printf(" ; %s 0x%llx", ((w & 0x80000000u) ? "BL" : "B"), (unsigned long long)(va + off));
        }
        printf("\n");
    }
}

__attribute__((unused)) static uint64_t find_str_in_secs(const struct live_sec *secs, int n_secs, const char *needle,
                                 const char **secname_out) {
    size_t nlen = strlen(needle);
    for (int i = 0; i < n_secs; i++) {
        if (strcmp(secs[i].name, "__text") == 0 || secs[i].size < nlen) continue;
        const uint8_t *base = (const uint8_t *)(uintptr_t)secs[i].addr;
        const uint8_t *m = (const uint8_t *)memmem(base, (size_t)secs[i].size, needle, nlen);
        if (m) {
            size_t back = 0;
            uint64_t off = (uint64_t)(m - base);
            while (back < 128 && off - back > 0 && base[off - back - 1] != 0) back++;
            if (secname_out) *secname_out = secs[i].name;
            return secs[i].addr + off - back;
        }
    }
    return 0;
}

int main(void) {
    printf("TEXT=0x0\n");

    const char *path = "/System/Library/Frameworks/CoreTelephony.framework/Support/libCommCenterMCommandDrivers.dylib";
    void *h = dlopen(path, RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        printf("DLOPEN_FAIL: %s\n", dlerror());
        return 1;
    }

    const struct mach_header_64 *mh = NULL;
    intptr_t slide = 0;
    struct live_sec secs[64];
    int n_secs = 0;
    struct live_sec text_sec;
    if (find_loaded_image("libCommCenterMCommandDrivers.dylib", &mh, &slide) != 0 ||
        parse_live_macho(mh, slide, secs, &n_secs, &text_sec) != 0) {
        printf("CCDRV: not loaded\n");
        return 1;
    }

    printf("CCDRV TEXT=0x%llx+0x%llx slide=0x%llx\n",
           (unsigned long long)text_sec.addr, (unsigned long long)text_sec.size,
           (unsigned long long)slide);

    const uint32_t *insns = (const uint32_t *)(uintptr_t)text_sec.addr;
    size_t n_insns = (size_t)(text_sec.size / 4ULL);
    uint64_t s = (uint64_t)slide;

    dump_va_range("DECODE_RES", secs, n_secs, insns, n_insns, text_sec.addr, 0x23e185ee0ULL + s, 0x23e186040ULL + s);
    return 0;
}
