#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATCHED_TRN_PATH "/annibale/fw/trn_processor_air2.metallib"

static int ann_set_owner_with_identity(id self, SEL _cmd, unsigned int identity) {
    (void)self; (void)_cmd; (void)identity;
    return 0;
}

static id (*orig_newLibFile)(id, SEL, NSString *, NSError **);
static id (*orig_newLibURL)(id, SEL, NSURL *, NSError **);
static id (*orig_newLibData)(id, SEL, dispatch_data_t, NSError **);
static __thread int ann_in_lib_hook = 0;

static BOOL ann_is_trn_path(NSString *p) {
    if (!p) return NO;
    return [p containsString:@"trn_processor"] || [p containsString:@"VideoProcessor"];
}

static dispatch_data_t ann_load_patched_trn_data(size_t *out_len) {
    int fd = open(PATCHED_TRN_PATH, O_RDONLY);
    if (fd < 0) return nil;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); return nil; }
    size_t sz = (size_t)st.st_size;
    void *buf = malloc(sz);
    if (!buf) { close(fd); return nil; }
    ssize_t n = read(fd, buf, sz);
    close(fd);
    if (n != (ssize_t)sz) { free(buf); return nil; }
    if (out_len) *out_len = sz;
    return dispatch_data_create(buf, sz, NULL, DISPATCH_DATA_DESTRUCTOR_FREE);
}

static id hook_newLibFile(id self, SEL _cmd, NSString *path, NSError **err) {
    if (!ann_in_lib_hook && ann_is_trn_path(path) && access(PATCHED_TRN_PATH, R_OK) == 0) {
        fprintf(stderr, "annibale-metal-compat: redirecting file %s -> %s\n", [path UTF8String], PATCHED_TRN_PATH);
        ann_in_lib_hook++;
        id r = orig_newLibFile(self, _cmd, @PATCHED_TRN_PATH, err);
        ann_in_lib_hook--;
        return r;
    }
    return orig_newLibFile(self, _cmd, path, err);
}

static id hook_newLibURL(id self, SEL _cmd, NSURL *url, NSError **err) {
    if (!ann_in_lib_hook && url && ann_is_trn_path([url path]) && access(PATCHED_TRN_PATH, R_OK) == 0) {
        fprintf(stderr, "annibale-metal-compat: redirecting url %s -> %s\n", [[url path] UTF8String], PATCHED_TRN_PATH);
        ann_in_lib_hook++;
        id r = orig_newLibURL(self, _cmd, [NSURL fileURLWithPath:@PATCHED_TRN_PATH], err);
        ann_in_lib_hook--;
        return r;
    }
    return orig_newLibURL(self, _cmd, url, err);
}

static id hook_newLibData(id self, SEL _cmd, dispatch_data_t data, NSError **err) {
    if (!ann_in_lib_hook && data && access(PATCHED_TRN_PATH, R_OK) == 0) {
        const void *ptr = NULL;
        size_t sz = 0;
        dispatch_data_t mapped = dispatch_data_create_map(data, &ptr, &sz);
        struct stat pst;
        size_t patched_sz = (stat(PATCHED_TRN_PATH, &pst) == 0 && pst.st_size > 0) ? (size_t)pst.st_size : 0;
        BOOL match = (ptr != NULL && sz >= 64 && sz != patched_sz && memcmp(ptr, "MTLB", 4) == 0 &&
                      memmem(ptr, sz, "frag_common_shader_plane_count_2", 32) != NULL);
        if (mapped) dispatch_release(mapped);
        if (match) {
            size_t psz = 0;
            dispatch_data_t rep = ann_load_patched_trn_data(&psz);
            if (rep) {
                fprintf(stderr, "annibale-metal-compat: substituting trn_processor data (%zu -> %zu B)\n", sz, psz);
                ann_in_lib_hook++;
                id r = orig_newLibData(self, _cmd, rep, err);
                ann_in_lib_hook--;
                dispatch_release(rep);
                return r;
            }
        }
    }
    return orig_newLibData(self, _cmd, data, err);
}

__attribute__((constructor))
static void ann_metal_compat_init(void) {
    if (objc_getClass("_MTLResource") == Nil) {
        dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_LAZY | RTLD_GLOBAL);
    }
    SEL sel = sel_registerName("setOwnerWithIdentity:");
    const char *names[] = { "_MTLResource", "_MTLObjectWithLabel", "_MTLCommandBuffer" };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        Class cls = objc_getClass(names[i]);
        if (cls != Nil) class_addMethod(cls, sel, (IMP)ann_set_owner_with_identity, "i@:I");
    }
    Class devCls = objc_getClass("_MTLDevice");
    if (devCls != Nil) {
        Method m1 = class_getInstanceMethod(devCls, sel_registerName("newLibraryWithFile:error:"));
        if (m1) orig_newLibFile = (void *)method_setImplementation(m1, (IMP)hook_newLibFile);
        Method m2 = class_getInstanceMethod(devCls, sel_registerName("newLibraryWithURL:error:"));
        if (m2) orig_newLibURL = (void *)method_setImplementation(m2, (IMP)hook_newLibURL);
        Method m3 = class_getInstanceMethod(devCls, sel_registerName("newLibraryWithData:error:"));
        if (m3) orig_newLibData = (void *)method_setImplementation(m3, (IMP)hook_newLibData);
    }
    const char *prog = getprogname();
    if (prog && (strcmp(prog, "Aweme") == 0 || strcmp(prog, "com.apple.WebKit.GPU") == 0)) {
        fprintf(stderr, "annibale-metal-compat: loaded in %s (hooks=%d%d%d)\n", prog,
                orig_newLibFile != NULL, orig_newLibURL != NULL, orig_newLibData != NULL);
    }
}
