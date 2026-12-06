#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PATCHED_TRN_PATH "/annibale/fw/trn_processor_air2.metallib"
#define AWEME_SHARE_DIR  "/annibale/share/aweme-metal"

static int ann_set_owner_with_identity(id self, SEL _cmd, unsigned int identity) {
    (void)self; (void)_cmd; (void)identity;
    return 0;
}

static id (*orig_newLibFile)(id, SEL, NSString *, NSError **);
static id (*orig_newLibURL)(id, SEL, NSURL *, NSError **);
static id (*orig_newLibData)(id, SEL, dispatch_data_t, NSError **);
static __thread int ann_in_lib_hook = 0;

struct ann_data_map {
    size_t orig_size;
    const char *marker;
    const char *patched_path;
};

static const struct ann_data_map kAwemeDataMaps[] = {
    { 112182, "panorama_vertex_shader_vod", AWEME_SHARE_DIR "/trn_processor.metallib" },
    { 145081, "pro_rgb_nv12_compute_ypass", AWEME_SHARE_DIR "/processor.metallib" },
    {  56647, "y_tofloatbuffer",            AWEME_SHARE_DIR "/ttplayer.metallib" },
    {  48693, "iesscBottomMaskFragment",    AWEME_SHARE_DIR "/IESLiveResource_douyin_local.bundle/file/linkmic/IESSCDefault.metallib" },
    {  22928, "maskFragmentShaderV2",       AWEME_SHARE_DIR "/IESLiveVideoGift.bundle/default.metallib" },
    {  45825, "denoise_v4",                 AWEME_SHARE_DIR "/hydra_lite.metallib" },
    { 393024, "denoise_v6_enforce",         AWEME_SHARE_DIR "/bmf_hydra_lite.metallib" },
    { 781957, "sr_raisr_20x_roi",           AWEME_SHARE_DIR "/bmf_hydra/hydra.metallib" },
    {  98933, "kernel105",                  AWEME_SHARE_DIR "/vhdr.bundle/vhdr.metallib" },
    {  84401, "kernel000",                  AWEME_SHARE_DIR "/umvfi.bundle/umvfi.metallib" },
};

static NSString *ann_map_aweme_path(NSString *p) {
    if (!p) return nil;
    if ([p hasPrefix:@AWEME_SHARE_DIR] || [p isEqualToString:@PATCHED_TRN_PATH]) return nil;
    NSRange r = [p rangeOfString:@"Aweme.app/"];
    if (r.location != NSNotFound) {
        NSString *rel = [p substringFromIndex:r.location + r.length];
        NSString *cand = [NSString stringWithFormat:@"%s/%@", AWEME_SHARE_DIR, rel];
        if (access([cand UTF8String], R_OK) == 0) return cand;
    }
    if (([p containsString:@"trn_processor"] || [p containsString:@"VideoProcessor"]) &&
        access(PATCHED_TRN_PATH, R_OK) == 0) {
        return @PATCHED_TRN_PATH;
    }
    return nil;
}

static dispatch_data_t ann_load_file_data(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY);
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
    if (!ann_in_lib_hook) {
        NSString *mapped = ann_map_aweme_path(path);
        if (mapped) {
            fprintf(stderr, "annibale-metal-compat: redirecting file %s -> %s\n",
                    [path UTF8String], [mapped UTF8String]);
            ann_in_lib_hook++;
            id r = orig_newLibFile(self, _cmd, mapped, err);
            ann_in_lib_hook--;
            return r;
        }
    }
    return orig_newLibFile(self, _cmd, path, err);
}

static id hook_newLibURL(id self, SEL _cmd, NSURL *url, NSError **err) {
    if (!ann_in_lib_hook && url) {
        NSString *mapped = ann_map_aweme_path([url path]);
        if (mapped) {
            fprintf(stderr, "annibale-metal-compat: redirecting url %s -> %s\n",
                    [[url path] UTF8String], [mapped UTF8String]);
            ann_in_lib_hook++;
            id r = orig_newLibURL(self, _cmd, [NSURL fileURLWithPath:mapped], err);
            ann_in_lib_hook--;
            return r;
        }
    }
    return orig_newLibURL(self, _cmd, url, err);
}

static id hook_newLibData(id self, SEL _cmd, dispatch_data_t data, NSError **err) {
    if (!ann_in_lib_hook && data) {
        const void *ptr = NULL;
        size_t sz = 0;
        dispatch_data_t mapped = dispatch_data_create_map(data, &ptr, &sz);
        const char *target = NULL;
        if (mapped && ptr != NULL && sz >= 64 && memcmp(ptr, "MTLB", 4) == 0) {
            for (unsigned i = 0; i < sizeof(kAwemeDataMaps) / sizeof(kAwemeDataMaps[0]); i++) {
                const struct ann_data_map *m = &kAwemeDataMaps[i];
                if ((sz == m->orig_size || memmem(ptr, sz, m->marker, strlen(m->marker)) != NULL) &&
                    memmem(ptr, sz, m->marker, strlen(m->marker)) != NULL &&
                    access(m->patched_path, R_OK) == 0) {
                    struct stat pst;
                    if (stat(m->patched_path, &pst) == 0 && (size_t)pst.st_size != sz) {
                        target = m->patched_path;
                    }
                    break;
                }
            }
        }
        if (target) {
            size_t psz = 0;
            dispatch_data_t rep = ann_load_file_data(target, &psz);
            if (rep) {
                fprintf(stderr, "annibale-metal-compat: substituting data (%zu -> %zu B) -> %s\n",
                        sz, psz, target);
                ann_in_lib_hook++;
                id r = orig_newLibData(self, _cmd, rep, err);
                ann_in_lib_hook--;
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
