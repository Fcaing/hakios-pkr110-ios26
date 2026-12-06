#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_hooked = 0;
static __thread int g_in_activate = 0;
static uintptr_t (*orig_activate)(id, SEL);
static uintptr_t (*orig_handleCompletion)(id, SEL, uintptr_t);
static int g_arg_is_obj = 0;
static char g_handle_enc[64];
static int g_defer_logs = 0;

static uintptr_t hook_activate(id self, SEL _cmd) {
    g_in_activate++;
    uintptr_t r = orig_activate(self, _cmd);
    g_in_activate--;
    return r;
}

static uintptr_t hook_handleCompletion(id self, SEL _cmd, uintptr_t arg) {
    if (g_in_activate == 0) {
        return orig_handleCompletion(self, _cmd, arg);
    }
    if (g_defer_logs < 8) {
        g_defer_logs++;
        fprintf(stderr, "annibale-camcap-compat: deferring re-entrant -[AudioRemixSubscriber handleReceiveCompletion:] (enc=%s)\n",
                g_handle_enc);
    }
    [self retain];
    if (g_arg_is_obj && arg != 0) {
        [(id)arg retain];
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
        orig_handleCompletion(self, _cmd, arg);
        if (g_arg_is_obj && arg != 0) {
            [(id)arg release];
        }
        [self release];
    });
    return 0;
}

static void try_install_hooks(void) {
    if (__atomic_load_n(&g_hooked, __ATOMIC_ACQUIRE)) return;
    Class cls = objc_getClass("AudioRemixSubscriber");
    if (!cls) return;
    if (__atomic_exchange_n(&g_hooked, 1, __ATOMIC_ACQ_REL)) return;

    SEL selAct = sel_registerName("activate");
    SEL selHandle = sel_registerName("handleReceiveCompletion:");
    Method mAct = class_getInstanceMethod(cls, selAct);
    Method mHandle = class_getInstanceMethod(cls, selHandle);
    const char *actEnc = mAct ? method_getTypeEncoding(mAct) : "none";
    const char *hEnc = mHandle ? method_getTypeEncoding(mHandle) : "none";
    snprintf(g_handle_enc, sizeof(g_handle_enc), "%s", hEnc ? hEnc : "none");

    if (mHandle) {
        char argType[32] = "";
        method_getArgumentType(mHandle, 2, argType, sizeof(argType));
        g_arg_is_obj = (argType[0] == '@') ? 1 : 0;
    }
    if (mAct && mHandle) {
        orig_activate = (void *)method_setImplementation(mAct, (IMP)hook_activate);
        orig_handleCompletion = (void *)method_setImplementation(mHandle, (IMP)hook_handleCompletion);
    }
    fprintf(stderr, "annibale-camcap-compat: hooked AudioRemixSubscriber (act=%s, handle=%s, arg_obj=%d)\n",
            actEnc ? actEnc : "none", g_handle_enc, g_arg_is_obj);
}

static void on_image_added(const struct mach_header *mh, intptr_t vmaddr_slide) {
    (void)mh; (void)vmaddr_slide;
    if (!__atomic_load_n(&g_hooked, __ATOMIC_ACQUIRE)) {
        try_install_hooks();
    }
}

__attribute__((constructor))
static void ann_camcap_compat_init(void) {
    try_install_hooks();
    if (!__atomic_load_n(&g_hooked, __ATOMIC_ACQUIRE)) {
        _dyld_register_func_for_add_image(on_image_added);
    }
}
