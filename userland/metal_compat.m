#import <objc/runtime.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int ann_set_owner_with_identity(id self, SEL _cmd, unsigned int identity) {
    (void)self;
    (void)_cmd;
    (void)identity;
    return 0;
}

__attribute__((constructor))
static void ann_metal_compat_init(void) {
    if (objc_getClass("_MTLResource") == Nil) {
        dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_LAZY | RTLD_GLOBAL);
    }
    SEL sel = sel_registerName("setOwnerWithIdentity:");
    const char *names[] = { "_MTLResource", "_MTLObjectWithLabel", "_MTLCommandBuffer" };
    int added = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        Class cls = objc_getClass(names[i]);
        if (cls != Nil && class_addMethod(cls, sel, (IMP)ann_set_owner_with_identity, "i@:I")) {
            added++;
        }
    }
    const char *prog = getprogname();
    if (prog != NULL && strcmp(prog, "com.apple.WebKit.GPU") == 0) {
        fprintf(stderr, "annibale-metal-compat: loaded in %s (added setOwnerWithIdentity: to %d classes)\n", prog, added);
    }
}
