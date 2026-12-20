#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <unistd.h>

static void say_line(const char *s);

#include "bb_compat_p1.inc"

typedef uint8_t (*bbu_exec_fn)(void *ref, CFStringRef cmd, CFTypeRef *outOutput, CFErrorRef *outError);
static bbu_exec_fn g_orig_bbu = NULL;

static void say_line(const char *s) {
    if (!s || !*s) return;
    sysctlbyname("kern.annibale.say", NULL, NULL, (void *)s, strlen(s));
}

static uint64_t strip_ptr(const void *p) {
    return (uint64_t)(uintptr_t)p & 0x0000ffffffffffffULL;
}

static int wait_modem_qmi_ready(unsigned *waited_ms_out) {
    unsigned waited = 0;
    int ready = 0;
    for (unsigned i = 0; i < 120u; i++) {
        char slots[256] = {0};
        size_t slen = sizeof(slots) - 1;
        if (sysctlbyname("kern.annibale.modem_qmi_slots", slots, &slen, NULL, 0) == 0) {
            if (strstr(slots, "uim=1") && strstr(slots, "dms=1") &&
                strstr(slots, "nas=1") && strstr(slots, "wds=1") &&
                strstr(slots, "voice=1") && strstr(slots, "wms=1")) {
                ready = 1;
                break;
            }
        }
        usleep(250000);
        waited += 250u;
    }
    if (ready) {
        for (unsigned j = 0; j < 32u; j++) {
            char loc[256] = {0};
            size_t llen = sizeof(loc) - 1;
            if (sysctlbyname("kern.annibale.modem_loc_status", loc, &llen, NULL, 0) == 0) {
                if (strstr(loc, "dms_mode=0") != NULL) {
                    break;
                }
            }
            usleep(250000);
            waited += 250u;
        }
        usleep(500000);
        waited += 500u;
    }
    *waited_ms_out = waited;
    return ready;
}

static uint8_t hook_BBUpdaterExecCommand(void *ref, CFStringRef cmd, CFTypeRef *outOutput, CFErrorRef *outError) {
    char cmd_buf[128] = "(null)";
    if (cmd != NULL) {
        if (!CFStringGetCString(cmd, cmd_buf, sizeof(cmd_buf), kCFStringEncodingUTF8)) {
            snprintf(cmd_buf, sizeof(cmd_buf), "(non-utf8)");
        }
    }

    char logbuf[256];
    snprintf(logbuf, sizeof(logbuf), "bb_compat[%d]: BBUpdaterExecCommand(cmd=%s)", (int)getpid(), cmd_buf);
    say_line(logbuf);

    if (strcmp(cmd_buf, "performBootup") == 0) {
        unsigned waited_ms = 0;
        int ready = wait_modem_qmi_ready(&waited_ms);

        CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (dict != NULL) {
            CFDictionarySetValue(dict, CFSTR("done"), kCFBooleanTrue);
        }
        if (outOutput != NULL) {
            *outOutput = dict;
        } else if (dict != NULL) {
            CFRelease(dict);
        }
        if (outError != NULL) {
            *outError = NULL;
        }
        snprintf(logbuf, sizeof(logbuf),
                 "bb_compat: performBootup waited %u ms ready=%d -> done=true ok=1",
                 waited_ms, ready);
        say_line(logbuf);
        return 1;
    }

    if (g_orig_bbu != NULL) {
        uint8_t ok = g_orig_bbu(ref, cmd, outOutput, outError);
        snprintf(logbuf, sizeof(logbuf), "bb_compat: cmd=%s orig ok=%u", cmd_buf, (unsigned)ok);
        say_line(logbuf);
        return ok;
    }

    if (outError != NULL) {
        *outError = NULL;
    }
    snprintf(logbuf, sizeof(logbuf), "bb_compat: cmd=%s no orig -> ok=1", cmd_buf);
    say_line(logbuf);
    return 1;
}


static void bb_compat_patch_commcenter_activation(void) {
    char info[192];
    const char *img_name = NULL;
    const struct mach_header_64 *mh = NULL;
    intptr_t slide = 0;
    uint32_t nimg = _dyld_image_count();
    uint32_t img_idx = 0;
    for (uint32_t idx = 0; idx < nimg; idx++) {
        const struct mach_header_64 *cand =
            (const struct mach_header_64 *)_dyld_get_image_header(idx);
        if (cand != NULL && cand->magic == MH_MAGIC_64 && cand->filetype == MH_EXECUTE) {
            mh = cand;
            slide = _dyld_get_image_vmaddr_slide(idx);
            img_name = _dyld_get_image_name(idx);
            img_idx = idx;
            break;
        }
    }
    if (mh == NULL) {
        snprintf(info, sizeof(info), "bb_compat: activation guard no MH_EXECUTE in %u images (skipped)", nimg);
        say_line(info);
        return;
    }
    const uint8_t *lc_ptr = (const uint8_t *)(mh + 1);
    const struct section_64 *text_sec = NULL;
    for (uint32_t c = 0; c < mh->ncmds; c++) {
        const struct load_command *lc = (const struct load_command *)(const void *)lc_ptr;
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)(const void *)lc_ptr;
            if (strncmp(seg->segname, "__TEXT", 16) == 0) {
                const struct section_64 *secs = (const struct section_64 *)(seg + 1);
                for (uint32_t s = 0; s < seg->nsects; s++) {
                    if (strncmp(secs[s].sectname, "__text", 16) == 0) { text_sec = &secs[s]; break; }
                }
                break;
            }
        }
        lc_ptr += lc->cmdsize;
    }
    if (text_sec == NULL || text_sec->size < 64u) {
        say_line("bb_compat: activation guard __text not found (skipped)");
        return;
    }
    snprintf(info, sizeof(info), "bb_compat: cc img[%u]=%s mh=%p slide=0x%llx text=0x%llx sz=0x%llx",
        img_idx, img_name ? img_name : "?", (const void *)mh, (unsigned long long)slide,
        (unsigned long long)text_sec->addr, (unsigned long long)text_sec->size);
    say_line(info);
    if ((uint64_t)text_sec->offset + text_sec->size > 0x8f4e0uLL) {
        const uint32_t *p1 = (const uint32_t *)(const void *)((const uint8_t *)mh + 0x8c440u);
        const uint32_t *p2 = (const uint32_t *)(const void *)((const uint8_t *)mh + 0x8f4ccu);
        snprintf(info, sizeof(info), "bb_compat: off 8c440=[%08x %08x %08x %08x] 8f4cc=[%08x %08x %08x %08x]",
            p1[0], p1[1], p1[2], p1[3], p2[0], p2[1], p2[2], p2[3]);
        say_line(info);
    }
    const uint32_t *text = (const uint32_t *)(uintptr_t)(text_sec->addr + (uint64_t)slide);
    size_t nwords = (size_t)(text_sec->size / 4u);
    uintptr_t sites[4] = {0};
    uint32_t found = 0, loose = 0;
    for (size_t i = 12u; i + 5u <= nwords; i++) {
        if (text[i] == 0xd73f0910u && text[i + 1] == 0x34000080u &&
            text[i + 2] == 0x12800028u && text[i + 3] == 0xb9000268u &&
            text[i + 4] == 0x52800020u &&
            text[i - 11] == 0x52800000u && (text[i - 10] & 0xfc000000u) == 0x14000000u) {
            if (found < 4u) sites[found] = (uintptr_t)&text[i + 1];
            found++;
        } else if (text[i + 2] == 0x12800028u && text[i + 3] == 0xb9000268u && text[i + 4] == 0x52800020u) {
            if (loose < 4u) {
                uint64_t off = (uint64_t)((uintptr_t)&text[i + 1] - (uintptr_t)mh);
                snprintf(info, sizeof(info), "bb_compat: loose[%u] off=0x%llx w[-12..1]=%08x %08x | %08x %08x %08x",
                    loose, (unsigned long long)off, text[i - 11], text[i - 10], text[i], text[i + 1], text[i + 2]);
                say_line(info);
            }
            loose++;
        }
    }
    if (found != 2u) {
        snprintf(info, sizeof(info), "bb_compat: activation guard scan found=%u loose=%u (skipped)", found, loose);
        say_line(info);
        return;
    }
    for (uint32_t k = 0; k < 2u; k++) {
        uintptr_t addr = sites[k], page = addr & ~(uintptr_t)0x3fffu;
        kern_return_t kr1 = vm_protect(mach_task_self(), page, 0x4000, FALSE,
            VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
        kern_return_t kr2 = -1;
        if (kr1 == KERN_SUCCESS) {
            *(volatile uint32_t *)addr = 0x17fffff4u;
            sys_icache_invalidate((void *)addr, 4);
            kr2 = vm_protect(mach_task_self(), page, 0x4000, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
        }
        snprintf(info, sizeof(info), "bb_compat: patched activation guard[%u] off=0x%llx kr1=%d kr2=%d",
            k, (unsigned long long)(addr - (uintptr_t)mh), (int)kr1, (int)kr2);
        say_line(info);
    }
}

__attribute__((constructor))
static void bb_compat_init(void) {
    const char *prog = getprogname();
    if (!prog) return;
    if (strcmp(prog, "CommCenter") != 0 && strcmp(prog, "abm-helper") != 0) {
        return;
    }

    void *h_bbu = dlopen("/usr/lib/libBBUpdaterDynamic.dylib", RTLD_LAZY);
    if (!h_bbu) {
        say_line("bb_compat: dlopen libBBUpdaterDynamic failed");
        return;
    }
    void *sym = dlsym(h_bbu, "BBUpdaterExecCommand");
    if (!sym) {
        say_line("bb_compat: dlsym BBUpdaterExecCommand failed");
        return;
    }

    uint64_t target = strip_ptr(sym);
    const uint32_t *orig = (const uint32_t *)(uintptr_t)target;

    void *tramp = mmap(NULL, 0x4000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (tramp != MAP_FAILED) {
        volatile uint32_t *tp = (volatile uint32_t *)tramp;
        tp[0] = orig[0];
        tp[1] = orig[1];
        tp[2] = orig[2];
        tp[3] = orig[3];
        tp[4] = 0x58000050u; /* ldr x16, #8 */
        tp[5] = 0xd61f0200u; /* br x16 */
        uint64_t cont = target + 16ULL;
        tp[6] = (uint32_t)(cont & 0xffffffffu);
        tp[7] = (uint32_t)(cont >> 32);
        sys_icache_invalidate(tramp, 32);
        if (mprotect(tramp, 0x4000, PROT_READ | PROT_EXEC) == 0) {
            g_orig_bbu = (bbu_exec_fn)__builtin_ptrauth_sign_unauthenticated(
                tramp, 0 /*asia*/, 0);
        }
    }

    uint64_t page = target & ~0x3fffULL;
    kern_return_t kr1 = vm_protect(mach_task_self(), page, 0x4000, FALSE,
                                   VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    kern_return_t kr2 = -1;
    if (kr1 == KERN_SUCCESS) {
        volatile uint32_t *p32 = (volatile uint32_t *)(uintptr_t)target;
        uint64_t hk = strip_ptr((const void *)&hook_BBUpdaterExecCommand);
        p32[0] = 0x58000050u; /* ldr x16, #8 */
        p32[1] = 0xd61f0200u; /* br x16 */
        p32[2] = (uint32_t)(hk & 0xffffffffu);
        p32[3] = (uint32_t)(hk >> 32);
        sys_icache_invalidate((void *)(uintptr_t)target, 16);
        kr2 = vm_protect(mach_task_self(), page, 0x4000, FALSE,
                         VM_PROT_READ | VM_PROT_EXECUTE);
    }

    char msg[192];
    snprintf(msg, sizeof(msg), "bb_compat[%d %s]: hooked BBUpdaterExecCommand@0x%llx kr1=%d kr2=%d orig=%p",
             (int)getpid(), prog, (unsigned long long)target, (int)kr1, (int)kr2, (void *)g_orig_bbu);
    say_line(msg);
    if (strcmp(prog, "CommCenter") == 0) {
        bb_compat_patch_commcenter_activation();
    }
    bb_compat_phase1_init(prog);
}
