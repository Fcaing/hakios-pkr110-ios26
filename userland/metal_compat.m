#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <dlfcn.h>
#include <time.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define PATCHED_TRN_PATH "/annibale/fw/trn_processor_air2.metallib"
#define AWEME_SHARE_DIR  "/annibale/share/aweme-metal"
#define BILI_SHARE_DIR   "/annibale/share/bili-metal"

static void ann_console_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static atomic_uint ann_lib_log_count = 0;
static void ann_console_log(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(buf)) n = (int)(sizeof(buf) - 1);
    int fd = open("/dev/console", O_WRONLY);
    if (fd >= 0) {
        (void)write(fd, buf, (size_t)n);
        close(fd);
    }
}

static int ann_is_sb(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *prog = getprogname();
        cached = (prog && strcmp(prog, "SpringBoard") == 0) ? 1 : 0;
    }
    return cached;
}

static int ann_sb_grabber_hooked = 0;
static int ann_sb_hg_view_hooked = 0;
typedef void (*ann_sb_grabber_void_fn)(id, SEL);
typedef void (*ann_sb_grabber_set_int_fn)(id, SEL, NSInteger);
typedef void (*ann_sb_grabber_set_bool_fn)(id, SEL, BOOL);
static ann_sb_grabber_void_fn orig_sb_grabber_setDefaults = NULL;
static ann_sb_grabber_set_int_fn orig_sb_grabber_setAutoHideOverride = NULL;
static ann_sb_grabber_set_bool_fn orig_sb_hgview_setAutoHides = NULL;

static int ann_enc_ret_is_bool(const char *enc) {
    return enc && (enc[0] == 'B' || enc[0] == 'c');
}

static int ann_enc_ret_is_double(const char *enc) {
    return enc && enc[0] == 'd';
}

static int ann_enc_ret_is_integer(const char *enc) {
    return enc && (enc[0] == 'q' || enc[0] == 'i' || enc[0] == 'l');
}

static int ann_enc_void_one_bool_arg(const char *enc) {
    if (!enc || enc[0] != 'v') return 0;
    const char *p = strchr(enc, ':');
    if (!p) return 0;
    p++;
    while (*p >= '0' && *p <= '9') p++;
    return (*p == 'B' || *p == 'c');
}

static int ann_enc_void_one_int_arg(const char *enc) {
    if (!enc || enc[0] != 'v') return 0;
    const char *p = strchr(enc, ':');
    if (!p) return 0;
    p++;
    while (*p >= '0' && *p <= '9') p++;
    return (*p == 'q' || *p == 'i' || *p == 'l');
}

static NSInteger hook_sb_grabber_autoHideOverride(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return 0; /* Off: keep in-app Home Indicator visible */
}

static void hook_sb_grabber_setAutoHideOverride(id self, SEL _cmd, NSInteger val) {
    (void)val;
    if (orig_sb_grabber_setAutoHideOverride) orig_sb_grabber_setAutoHideOverride(self, _cmd, 0);
}

static double hook_sb_grabber_autoHideTime(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return 1e9;
}

static BOOL hook_sb_grabber_returnNO(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    return NO;
}

static void hook_sb_hgview_setAutoHides(id self, SEL _cmd, BOOL autoHides) {
    (void)autoHides;
    if (orig_sb_hgview_setAutoHides) orig_sb_hgview_setAutoHides(self, _cmd, NO);
}

static void ann_apply_sb_grabber_fields(id s) {
    if (s == nil) return;
    @try {
        if (orig_sb_grabber_setAutoHideOverride) {
            orig_sb_grabber_setAutoHideOverride(s, sel_registerName("setAutoHideOverride:"), 0);
        } else if ([s respondsToSelector:sel_registerName("setAutoHideOverride:")]) {
            ((void (*)(id, SEL, NSInteger))objc_msgSend)(s, sel_registerName("setAutoHideOverride:"), 0);
        }
        if ([s respondsToSelector:sel_registerName("setAutoHideTime:")]) {
            ((void (*)(id, SEL, double))objc_msgSend)(s, sel_registerName("setAutoHideTime:"), 1e9);
        }
        if ([s respondsToSelector:sel_registerName("setAutoHideTimeOnAppRequest:")]) {
            ((void (*)(id, SEL, double))objc_msgSend)(s, sel_registerName("setAutoHideTimeOnAppRequest:"), 1e9);
        }
        if ([s respondsToSelector:sel_registerName("setRemoveViewOnHide:")]) {
            ((void (*)(id, SEL, BOOL))objc_msgSend)(s, sel_registerName("setRemoveViewOnHide:"), NO);
        }
    } @catch (id e) {}
}

static void hook_sb_grabber_setDefaults(id self, SEL _cmd) {
    if (orig_sb_grabber_setDefaults) orig_sb_grabber_setDefaults(self, _cmd);
    ann_apply_sb_grabber_fields(self);
}

static void ann_apply_sb_grabber_root(void) {
    @try {
        Class dom = objc_getClass("SBFHomeGrabberDomain");
        if (dom == Nil) return;
        id root = ((id (*)(id, SEL))objc_msgSend)((id)dom, sel_registerName("rootSettings"));
        ann_apply_sb_grabber_fields(root);
    } @catch (id e) {}
}

typedef struct { double x; double y; } ann_cgpoint_t;
typedef struct { double width; double height; } ann_cgsize_t;
typedef struct { ann_cgpoint_t origin; ann_cgsize_t size; } ann_cgrect_t;

static int ann_sb_cc_hooked = 0;
typedef BOOL (*ann_sb_cc_should_recv_fn)(id, SEL, id, id);
static ann_sb_cc_should_recv_fn orig_sb_cc_should_recv = NULL;

static id ann_sb_ui_app(void) {
    Class uiAppCls = objc_getClass("UIApplication");
    if (uiAppCls == Nil) return nil;
    return ((id (*)(id, SEL))objc_msgSend)((id)uiAppCls, sel_registerName("sharedApplication"));
}

static NSInteger ann_sb_active_orientation(id app) {
    if (app != nil) {
        SEL s = sel_registerName("activeInterfaceOrientation");
        if ([app respondsToSelector:s]) {
            return ((NSInteger (*)(id, SEL))objc_msgSend)(app, s);
        }
    }
    return 1; /* Portrait fallback */
}

static BOOL ann_sb_is_rtl(void) {
    id app = ann_sb_ui_app();
    if (app != nil) {
        SEL s = sel_registerName("userInterfaceLayoutDirection");
        if ([app respondsToSelector:s]) {
            return ((NSInteger (*)(id, SEL))objc_msgSend)(app, s) == 1;
        }
    }
    return NO;
}

static double ann_sb_active_top_width(BOOL *isLandscapeOut) {
    id app = ann_sb_ui_app();
    NSInteger orient = ann_sb_active_orientation(app);
    BOOL isLand = (orient == 3 || orient == 4);
    if (isLandscapeOut != NULL) *isLandscapeOut = isLand;

    double w = 0.0, h = 0.0;
    Class scrCls = objc_getClass("UIScreen");
    if (scrCls != Nil) {
        id scr = ((id (*)(id, SEL))objc_msgSend)((id)scrCls, sel_registerName("mainScreen"));
        if (scr != nil) {
            SEL sBounds = sel_registerName("bounds");
            if ([scr respondsToSelector:sBounds]) {
                ann_cgrect_t b = ((ann_cgrect_t (*)(id, SEL))objc_msgSend)(scr, sBounds);
                w = b.size.width;
                h = b.size.height;
            }
        }
    }
    if (w < 100.0 || h < 100.0) {
        return isLand ? 932.0 : 430.0;
    }
    double shortSide = (w < h) ? w : h;
    double longSide = (w > h) ? w : h;
    return isLand ? longSide : shortSide;
}

static double hook_sb_cc_trailingWidth(id self, SEL _cmd) {
    (void)self; (void)_cmd;
    /* Exact midpoint: 215 pt in portrait (center of Ace 5 Pro camera cutout), 466 pt in landscape. */
    return ann_sb_active_top_width(NULL) * 0.5;
}

static BOOL hook_sb_cc_isLocXInTrailing(id self, SEL _cmd, double x, double padding) {
    (void)self; (void)_cmd; (void)padding;
    /* Intentionally ignore regionPadding so CC never crosses the cutout center into NC (no dead zone). */
    double splitX = ann_sb_active_top_width(NULL) * 0.5;
    return ann_sb_is_rtl() ? (x <= splitX) : (x >= splitX);
}

static BOOL hook_sb_cc_shouldReceiveTouch(id self, SEL _cmd, id gr, id touch) {
    BOOL ok = orig_sb_cc_should_recv ? orig_sb_cc_should_recv(self, _cmd, gr, touch) : NO;
    if (ok) return YES;

    BOOL isLand = NO;
    double activeW = ann_sb_active_top_width(&isLand);
    if (!isLand) return NO;

    SEL sPres = sel_registerName("isPresentedOrDismissing");
    if ([self respondsToSelector:sPres] && ((BOOL (*)(id, SEL))objc_msgSend)(self, sPres)) {
        return NO;
    }
    SEL sPull = sel_registerName("statusBarPullGestureRecognizer");
    if (![self respondsToSelector:sPull]) return NO;
    id sbPullGr = ((id (*)(id, SEL))objc_msgSend)(self, sPull);
    if (gr == nil || gr != sbPullGr) return NO;

    SEL sLoc = sel_registerName("_locationOfTouchInActiveInterfaceOrientation:gestureRecognizer:");
    if (![self respondsToSelector:sLoc]) return NO;
    ann_cgpoint_t pt = ((ann_cgpoint_t (*)(id, SEL, id, id))objc_msgSend)(self, sLoc, touch, gr);

    id app = ann_sb_ui_app();
    NSInteger orient = ann_sb_active_orientation(app);
    double sbh = 0.0;
    if (app != nil) {
        SEL sSbh = sel_registerName("statusBarHeightForOrientation:");
        if ([app respondsToSelector:sSbh]) {
            sbh = ((double (*)(id, SEL, NSInteger))objc_msgSend)(app, sSbh, orient);
        }
    }
    double reach = 0.0;
    SEL sReach = sel_registerName("_reachabilityOffset");
    if ([self respondsToSelector:sReach]) {
        reach = ((double (*)(id, SEL))objc_msgSend)(self, sReach);
    }
    double topBand = (sbh > 48.0 ? sbh : 48.0) + reach;
    if (pt.x >= 0.0 && pt.x <= activeW && pt.y >= 0.0 && pt.y <= topBand) {
        double splitX = activeW * 0.5;
        return ann_sb_is_rtl() ? (pt.x <= splitX) : (pt.x >= splitX);
    }
    return NO;
}

static int ann_is_prox_ui(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *prog = getprogname();
        cached = (prog && (strcmp(prog, "HeadphoneProxService") == 0 ||
                           strcmp(prog, "SharingViewService") == 0)) ? 1 : 0;
    }
    return cached;
}

static char kAnnHpAvplKey = 0;
static __weak id g_hp_last_player = nil;
static int ann_hp_avp_hooked = 0;
static os_unfair_lock g_hp_sched_lock = OS_UNFAIR_LOCK_INIT;
static uintptr_t g_hp_last_sched_ptr = 0;
static uint64_t g_hp_last_sched_ns = 0;

typedef void (*ann_hp_avp_play_fn)(id, SEL);
typedef void (*ann_hp_avp_setrate_fn)(id, SEL, float);
typedef void (*ann_hp_avqp_insert_fn)(id, SEL, id, id);
static ann_hp_avp_play_fn orig_hp_avp_play = NULL;
static ann_hp_avp_setrate_fn orig_hp_avp_setRate = NULL;
static ann_hp_avqp_insert_fn orig_hp_avqp_insert = NULL;

static NSMutableArray *ann_hp_collect_windows(void) {
    NSMutableArray *wins = [NSMutableArray array];
    Class uiAppCls = objc_getClass("UIApplication");
    if (!uiAppCls) return wins;
    id app = ((id (*)(id, SEL))objc_msgSend)((id)uiAppCls, sel_registerName("sharedApplication"));
    if (!app) return wins;
    @try {
        id scenes = [app valueForKey:@"connectedScenes"];
        if ([scenes respondsToSelector:@selector(allObjects)]) {
            for (id sc in [(NSSet *)scenes allObjects]) {
                @try {
                    id sw = [sc valueForKey:@"windows"];
                    if ([sw respondsToSelector:@selector(count)]) {
                        for (id w in (NSArray *)sw) {
                            if (![wins containsObject:w]) [wins addObject:w];
                        }
                    }
                } @catch (id e) {}
            }
        }
    } @catch (id e) {}
    if (wins.count == 0) {
        @try {
            id aw = [app valueForKey:@"windows"];
            if ([aw respondsToSelector:@selector(count)]) {
                for (id w in (NSArray *)aw) {
                    if (![wins containsObject:w]) [wins addObject:w];
                }
            }
        } @catch (id e) {}
    }
    return wins;
}

static void ann_hp_find_pvvs(id view, NSMutableArray *out, int depth) {
    if (!view || depth > 28) return;
    const char *vcls = object_getClassName(view);
    if (vcls && strstr(vcls, "PersonalizedVideoView") != NULL) {
        [out addObject:view];
    }
    @try {
        id subs = [view valueForKey:@"subviews"];
        if ([subs respondsToSelector:@selector(count)]) {
            for (id sub in (NSArray *)subs) {
                ann_hp_find_pvvs(sub, out, depth + 1);
            }
        }
    } @catch (id e) {}
}

static NSString *ann_hp_player_asset_url(id player) {
    if (!player) return nil;
    @try {
        id item = [player valueForKey:@"currentItem"];
        if (!item) return nil;
        id asset = [item valueForKey:@"asset"];
        if (!asset) return nil;
        id url = nil;
        @try { url = [asset valueForKey:@"URL"]; } @catch (id e) {}
        if (url) return [url description];
        return [asset description];
    } @catch (id e) {
        return nil;
    }
}

static int ann_hp_player_is_video(id player) {
    if (!player) return 0;
    id item = nil;
    @try { item = [player valueForKey:@"currentItem"]; } @catch (id e) {}
    if (!item) return 0;
    NSString *urlStr = ann_hp_player_asset_url(player);
    if (urlStr) {
        NSString *low = [urlStr lowercaseString];
        if ([low containsString:@".caf"] || [low containsString:@".wav"] ||
            [low containsString:@".m4a"] || [low containsString:@".aac"] ||
            [low containsString:@".aiff"] || [low containsString:@".mp3"]) {
            return 0;
        }
        if ([low containsString:@".mov"] || [low containsString:@".mp4"] ||
            [low containsString:@"proxcard"] || [low containsString:@"devicebundle"]) {
            return 1;
        }
    }
    @try {
        id tracks = [item valueForKey:@"tracks"];
        if ([tracks respondsToSelector:@selector(count)] && [(NSArray *)tracks count] > 0) {
            for (id tr in (NSArray *)tracks) {
                id at = nil;
                @try { at = [tr valueForKey:@"assetTrack"]; } @catch (id e) {}
                id mt = nil;
                @try { mt = at ? [at valueForKey:@"mediaType"] : nil; } @catch (id e) {}
                if (mt && [[mt description] isEqualToString:@"vide"]) return 1;
            }
            return 0;
        }
    } @catch (id e) {}
    return 1;
}

static void ann_hp_pause_scn_subviews(id pvv) {
    @try {
        id subs = [pvv valueForKey:@"subviews"];
        if (![subs respondsToSelector:@selector(count)]) return;
        for (id sub in (NSArray *)subs) {
            const char *scls = object_getClassName(sub);
            if (scls && strstr(scls, "SCNView") != NULL) {
                @try {
                    ((void (*)(id, SEL, BOOL))objc_msgSend)(sub, sel_registerName("setPaused:"), YES);
                } @catch (id e) {}
                @try {
                    ((void (*)(id, SEL, BOOL))objc_msgSend)(sub, sel_registerName("setHidden:"), YES);
                } @catch (id e) {}
            }
        }
    } @catch (id e) {}
}

static void ann_hp_attach_player_layer(id player) {
    if (!ann_is_prox_ui()) return;
    id usePlayer = player ?: g_hp_last_player;
    if (!usePlayer) return;
    if (!ann_hp_player_is_video(usePlayer)) {
        if (g_hp_last_player && g_hp_last_player != usePlayer && ann_hp_player_is_video(g_hp_last_player)) {
            usePlayer = g_hp_last_player;
        } else {
            return;
        }
    }
    @try {
        Class avplCls = objc_getClass("AVPlayerLayer");
        if (!avplCls) return;
        NSMutableArray *wins = ann_hp_collect_windows();
        NSMutableArray *pvvs = [NSMutableArray array];
        for (id w in wins) {
            ann_hp_find_pvvs(w, pvvs, 0);
        }
        if (pvvs.count == 0) return;
        for (id pvv in pvvs) {
            id pvvLayer = nil;
            @try { pvvLayer = [pvv valueForKey:@"layer"]; } @catch (id e) {}
            if (!pvvLayer) continue;
            id boundsVal = nil;
            @try { boundsVal = [pvvLayer valueForKey:@"bounds"]; } @catch (id e) {}
            id existing = objc_getAssociatedObject(pvv, &kAnnHpAvplKey);
            if (existing) {
                @try {
                    id curP = [existing valueForKey:@"player"];
                    if (curP != usePlayer) {
                        ((void (*)(id, SEL, id))objc_msgSend)(existing, sel_registerName("setPlayer:"), usePlayer);
                    }
                } @catch (id e) {}
                if (boundsVal) {
                    @try { [existing setValue:boundsVal forKey:@"frame"]; } @catch (id e) {}
                }
                id sup = nil;
                @try { sup = [existing valueForKey:@"superlayer"]; } @catch (id e) {}
                if (sup != pvvLayer) {
                    ((void (*)(id, SEL, id, unsigned int))objc_msgSend)(
                        pvvLayer, sel_registerName("insertSublayer:atIndex:"), existing, 0u);
                }
                ann_hp_pause_scn_subviews(pvv);
                continue;
            }
            id avpl = ((id (*)(id, SEL, id))objc_msgSend)(
                (id)avplCls, sel_registerName("playerLayerWithPlayer:"), usePlayer);
            if (!avpl) continue;
            @try {
                ((void (*)(id, SEL, BOOL))objc_msgSend)(avpl, sel_registerName("setOpaque:"), NO);
            } @catch (id e) {}
            @try {
                ((void (*)(id, SEL, void *))objc_msgSend)(avpl, sel_registerName("setBackgroundColor:"), NULL);
            } @catch (id e) {}
            @try {
                ((void (*)(id, SEL, id))objc_msgSend)(
                    avpl, sel_registerName("setVideoGravity:"), @"AVLayerVideoGravityResizeAspect");
            } @catch (id e) {}
            @try {
                ((void (*)(id, SEL, unsigned int))objc_msgSend)(
                    avpl, sel_registerName("setAutoresizingMask:"), 18u);
            } @catch (id e) {}
            if (boundsVal) {
                @try { [avpl setValue:boundsVal forKey:@"frame"]; } @catch (id e) {}
            }
            ((void (*)(id, SEL, id, unsigned int))objc_msgSend)(
                pvvLayer, sel_registerName("insertSublayer:atIndex:"), avpl, 0u);
            objc_setAssociatedObject(pvv, &kAnnHpAvplKey, avpl, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
            ann_hp_pause_scn_subviews(pvv);
        }
    } @catch (id e) {}
}

static void ann_hp_schedule_attach(id player) {
    if (!ann_is_prox_ui() || !player) return;
    if (!ann_hp_player_is_video(player)) return;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    uintptr_t pval = (uintptr_t)player;
    os_unfair_lock_lock(&g_hp_sched_lock);
    if (pval == g_hp_last_sched_ptr && (now - g_hp_last_sched_ns) < 250000000ULL) {
        os_unfair_lock_unlock(&g_hp_sched_lock);
        return;
    }
    g_hp_last_sched_ptr = pval;
    g_hp_last_sched_ns = now;
    os_unfair_lock_unlock(&g_hp_sched_lock);

    g_hp_last_player = player;
    __weak id weakP = player;
    dispatch_async(dispatch_get_main_queue(), ^{
        ann_hp_attach_player_layer(weakP);
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        ann_hp_attach_player_layer(weakP);
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.75 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
        ann_hp_attach_player_layer(weakP);
    });
}

static void hook_hp_avp_play(id self, SEL _cmd) {
    if (orig_hp_avp_play) orig_hp_avp_play(self, _cmd);
    ann_hp_schedule_attach(self);
}

static void hook_hp_avp_setRate(id self, SEL _cmd, float rate) {
    if (orig_hp_avp_setRate) orig_hp_avp_setRate(self, _cmd, rate);
    if (rate > 0.0f) {
        ann_hp_schedule_attach(self);
    }
}

static void hook_hp_avqp_insert(id self, SEL _cmd, id item, id after) {
    if (orig_hp_avqp_insert) orig_hp_avqp_insert(self, _cmd, item, after);
    ann_hp_schedule_attach(self);
}

static void ann_apply_caenv_bootargs(void) {
    char args[2048];
    size_t len = sizeof(args) - 1;
    if (sysctlbyname("kern.bootargs", args, &len, NULL, 0) != 0) return;
    if (len >= sizeof(args)) len = sizeof(args) - 1;
    args[len] = '\0';

    const char *prog = getprogname();
    int log_it = (prog && (strcmp(prog, "backboardd") == 0 || strcmp(prog, "SpringBoard") == 0));

    char *p = args;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char *tok = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
        size_t tlen = (size_t)(p - tok);
        if (tlen > 6 && memcmp(tok, "caenv=", 6) == 0) {
            const char *kv = tok + 6;
            size_t kvlen = tlen - 6;
            const char *eq = (const char *)memchr(kv, '=', kvlen);
            if (eq && eq > kv) {
                size_t klen = (size_t)(eq - kv);
                size_t vlen = kvlen - klen - 1;
                if (klen < 128 && vlen < 256) {
                    char key[128], val[256];
                    memcpy(key, kv, klen);
                    key[klen] = '\0';
                    memcpy(val, eq + 1, vlen);
                    val[vlen] = '\0';
                    setenv(key, val, 0);
                    if (log_it) {
                        ann_console_log("annibale-metal-compat[%s]: applied caenv %s=%s\n", prog, key, val);
                    }
                }
            }
        }
    }
}

static int ann_set_owner_with_identity(id self, SEL _cmd, unsigned int identity) {
    (void)self; (void)_cmd; (void)identity;
    return 0;
}

typedef __attribute__((ns_returns_retained)) id (*ann_newlib_file_fn)(id, SEL, NSString *, NSError **);
typedef __attribute__((ns_returns_retained)) id (*ann_newlib_url_fn)(id, SEL, NSURL *, NSError **);
typedef __attribute__((ns_returns_retained)) id (*ann_newlib_data_fn)(id, SEL, dispatch_data_t, NSError **);
typedef __attribute__((ns_returns_retained)) id (*ann_newlib_bundle_fn)(id, SEL, NSBundle *, NSError **);

static ann_newlib_file_fn   orig_newLibFile = NULL;
static ann_newlib_url_fn    orig_newLibURL = NULL;
static ann_newlib_data_fn   orig_newLibData = NULL;
static ann_newlib_bundle_fn orig_newLibBundle = NULL;
static ann_newlib_file_fn   orig_nb_newLibFile = NULL;
static ann_newlib_url_fn    orig_nb_newLibURL = NULL;
static ann_newlib_data_fn   orig_nb_newLibData = NULL;
static ann_newlib_bundle_fn orig_nb_newLibBundle = NULL;
static __thread int ann_in_lib_hook = 0;

static void ann_try_install_late_hooks(void);

static void ann_log_metallib_redirect(const char *kind, const char *from_s, const char *to_s) {
    if (atomic_fetch_add(&ann_lib_log_count, 1) < 16) {
        const char *me = getprogname() ?: "?";
        ann_console_log("annibale-metal-compat[%s]: %s %s -> %s\n",
                        me, kind, from_s ?: "?", to_s ?: "?");
    }
}

struct ann_data_map {
    size_t orig_size;
    const char *marker;
    const char *patched_path;
};

static const struct ann_data_map kAwemeDataMaps[] = {
    { 132112, "panorama_vertex_shader_vod",   AWEME_SHARE_DIR "/trn_processor.metallib" },
    { 145081, "pro_rgb_nv12_compute_ypass",   AWEME_SHARE_DIR "/processor.metallib" },
    {  67716, "y_tofloatbuffer",              AWEME_SHARE_DIR "/ttplayer.metallib" },
    {  48693, "iesscBottomMaskFragment",      AWEME_SHARE_DIR "/IESLiveResource_douyin_local.bundle/file/linkmic/IESSCDefault.metallib" },
    {  22928, "maskFragmentShaderV2",         AWEME_SHARE_DIR "/IESLiveVideoGift.bundle/default.metallib" },
    {  45825, "denoise_v4",                   AWEME_SHARE_DIR "/hydra_lite.metallib" },
    { 393024, "denoise_v6_enforce",           AWEME_SHARE_DIR "/bmf_hydra_lite.metallib" },
    { 812705, "sr_raisr_20x_roi",             AWEME_SHARE_DIR "/bmf_hydra/hydra.metallib" },
    { 104758, "kernel105",                    AWEME_SHARE_DIR "/vhdr.bundle/vhdr.metallib" },
    {  84401, "kernel000",                    AWEME_SHARE_DIR "/umvfi.bundle/umvfi.metallib" },
    {  14658, "uam_attachment_vertex_shader", BILI_SHARE_DIR "/uam_default.metallib" },
};

static NSString *ann_map_bundle_rel(NSString *p, NSString *marker, const char *share_dir) {
    NSRange r = [p rangeOfString:marker];
    if (r.location == NSNotFound) return nil;
    NSString *rel = [p substringFromIndex:r.location + r.length];
    NSString *cand = [NSString stringWithFormat:@"%s/%@", share_dir, rel];
    if (access([cand UTF8String], R_OK) == 0) return cand;
    return nil;
}

static NSString *ann_map_aweme_path(NSString *p) {
    if (!p) return nil;
    if ([p hasPrefix:@AWEME_SHARE_DIR] || [p hasPrefix:@BILI_SHARE_DIR] || [p isEqualToString:@PATCHED_TRN_PATH]) {
        return nil;
    }
    NSString *cand = ann_map_bundle_rel(p, @"Aweme.app/", AWEME_SHARE_DIR);
    if (cand) return cand;
    cand = ann_map_bundle_rel(p, @"bili-universal.app/", BILI_SHARE_DIR);
    if (cand) return cand;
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

static __attribute__((ns_returns_retained)) id ann_run_new_lib_file(id self, SEL _cmd, NSString *path, NSError **err, ann_newlib_file_fn orig) {
    if (!ann_in_lib_hook) {
        NSString *mapped = ann_map_aweme_path(path);
        if (mapped) {
            ann_log_metallib_redirect("file", [path UTF8String], [mapped UTF8String]);
            ann_in_lib_hook++;
            id r = orig(self, _cmd, mapped, err);
            ann_in_lib_hook--;
            return r;
        }
    }
    return orig(self, _cmd, path, err);
}

static __attribute__((ns_returns_retained)) id ann_run_new_lib_url(id self, SEL _cmd, NSURL *url, NSError **err, ann_newlib_url_fn orig) {
    if (!ann_in_lib_hook && url) {
        NSString *mapped = ann_map_aweme_path([url path]);
        if (mapped) {
            ann_log_metallib_redirect("url", [[url path] UTF8String], [mapped UTF8String]);
            ann_in_lib_hook++;
            id r = orig(self, _cmd, [NSURL fileURLWithPath:mapped], err);
            ann_in_lib_hook--;
            return r;
        }
    }
    return orig(self, _cmd, url, err);
}

static __attribute__((ns_returns_retained)) id ann_run_new_lib_data(id self, SEL _cmd, dispatch_data_t data, NSError **err, ann_newlib_data_fn orig) {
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
                char szbuf[64];
                snprintf(szbuf, sizeof(szbuf), "%zu->%zuB", sz, psz);
                ann_log_metallib_redirect("data", szbuf, target);
                ann_in_lib_hook++;
                id r = orig(self, _cmd, rep, err);
                ann_in_lib_hook--;
                return r;
            }
        }
    }
    return orig(self, _cmd, data, err);
}

static __attribute__((ns_returns_retained)) id ann_run_new_lib_bundle(id self, SEL _cmd, NSBundle *bundle, NSError **err, ann_newlib_bundle_fn orig) {
    if (!ann_in_lib_hook && bundle) {
        NSString *p = [bundle pathForResource:@"default" ofType:@"metallib"];
        NSString *mapped = ann_map_aweme_path(p);
        if (mapped) {
            ann_log_metallib_redirect("bundle", [p UTF8String], [mapped UTF8String]);
            ann_in_lib_hook++;
            id r = [(id<MTLDevice>)self newLibraryWithFile:mapped error:err];
            ann_in_lib_hook--;
            return r;
        }
    }
    return orig(self, _cmd, bundle, err);
}

static __attribute__((ns_returns_retained)) id hook_newLibFile(id self, SEL _cmd, NSString *path, NSError **err) {
    return ann_run_new_lib_file(self, _cmd, path, err, orig_newLibFile);
}
static __attribute__((ns_returns_retained)) id hook_newLibURL(id self, SEL _cmd, NSURL *url, NSError **err) {
    return ann_run_new_lib_url(self, _cmd, url, err, orig_newLibURL);
}
static __attribute__((ns_returns_retained)) id hook_newLibData(id self, SEL _cmd, dispatch_data_t data, NSError **err) {
    return ann_run_new_lib_data(self, _cmd, data, err, orig_newLibData);
}
static __attribute__((ns_returns_retained)) id hook_newLibBundle(id self, SEL _cmd, NSBundle *bundle, NSError **err) {
    return ann_run_new_lib_bundle(self, _cmd, bundle, err, orig_newLibBundle);
}
static __attribute__((ns_returns_retained)) id hook_nb_newLibFile(id self, SEL _cmd, NSString *path, NSError **err) {
    return ann_run_new_lib_file(self, _cmd, path, err, orig_nb_newLibFile);
}
static __attribute__((ns_returns_retained)) id hook_nb_newLibURL(id self, SEL _cmd, NSURL *url, NSError **err) {
    return ann_run_new_lib_url(self, _cmd, url, err, orig_nb_newLibURL);
}
static __attribute__((ns_returns_retained)) id hook_nb_newLibData(id self, SEL _cmd, dispatch_data_t data, NSError **err) {
    return ann_run_new_lib_data(self, _cmd, data, err, orig_nb_newLibData);
}
static __attribute__((ns_returns_retained)) id hook_nb_newLibBundle(id self, SEL _cmd, NSBundle *bundle, NSError **err) {
    return ann_run_new_lib_bundle(self, _cmd, bundle, err, orig_nb_newLibBundle);
}

/* ---- Hook B: RGBX8Unorm (300/301) sanitization & Pipeline Reflection bypass ---- */

typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_desc_fn)(id, SEL, MTLTextureDescriptor *);
typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_surf_fn)(id, SEL, MTLTextureDescriptor *, IOSurfaceRef, NSUInteger);
typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_heap_off_fn)(id, SEL, MTLTextureDescriptor *, NSUInteger);
typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_buf_fn)(id, SEL, MTLTextureDescriptor *, NSUInteger, NSUInteger);
typedef MTLSizeAndAlign (*ann_heap_tex_size_fn)(id, SEL, MTLTextureDescriptor *);
typedef __attribute__((ns_returns_retained)) id (*ann_new_rps_opt_refl_fn)(id, SEL, MTLRenderPipelineDescriptor *, MTLPipelineOption, id *, NSError **);
typedef void (*ann_new_rps_opt_ch_fn)(id, SEL, MTLRenderPipelineDescriptor *, MTLPipelineOption, void (^)(id<MTLRenderPipelineState>, id, NSError *));

static ann_new_tex_desc_fn orig_nb_newTex = NULL;
static ann_new_tex_surf_fn orig_nb_newTexSurf = NULL;
static ann_heap_tex_size_fn orig_nb_heapTexSize = NULL;
static ann_new_rps_opt_refl_fn orig_nb_newRPSOptRefl = NULL;
static ann_new_rps_opt_ch_fn orig_nb_newRPSOptCH = NULL;
static ann_new_tex_desc_fn orig_nbheap_newTex = NULL;
static ann_new_tex_heap_off_fn orig_nbheap_newTexOff = NULL;
static ann_new_tex_buf_fn orig_nbbuf_newTex = NULL;
static atomic_uint ann_rgbx_log_count = 0;
static atomic_uint ann_refl_log_count = 0;

static MTLTextureDescriptor *ann_sanitize_tex_desc(MTLTextureDescriptor *desc) {
    if (!desc) return desc;
    NSUInteger pf = (NSUInteger)desc.pixelFormat;
    if (pf != 300 && pf != 301) return desc;
    MTLTextureDescriptor *copy = [desc copy];
    copy.pixelFormat = (pf == 300) ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatRGBA8Unorm_sRGB;
    MTLTextureUsage u = copy.usage;
    if ((u & (MTLTextureUsageRenderTarget | MTLTextureUsageShaderWrite)) == 0) {
        MTLTextureSwizzleChannels sw = copy.swizzle;
        if (sw.red == MTLTextureSwizzleRed && sw.green == MTLTextureSwizzleGreen &&
            sw.blue == MTLTextureSwizzleBlue && sw.alpha == MTLTextureSwizzleAlpha) {
            sw.alpha = MTLTextureSwizzleOne;
            copy.swizzle = sw;
        }
    }
    unsigned n = atomic_fetch_add(&ann_rgbx_log_count, 1u);
    if (n < 8u) {
        ann_console_log("annibale-metal-compat[%s]: map RGBX(%lu) %lux%lu usage=%#lx -> RGBA8(%lu)\n",
                        getprogname() ?: "?", (unsigned long)pf,
                        (unsigned long)copy.width, (unsigned long)copy.height,
                        (unsigned long)u, (unsigned long)copy.pixelFormat);
    }
    return copy;
}

typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_view1_fn)(id, SEL, MTLPixelFormat);
typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_view2_fn)(id, SEL, MTLPixelFormat, MTLTextureType, NSRange, NSRange);
typedef __attribute__((ns_returns_retained)) id (*ann_new_tex_view3_fn)(id, SEL, MTLPixelFormat, MTLTextureType, NSRange, NSRange, MTLTextureSwizzleChannels);

static ann_new_tex_view1_fn orig_nbtex_view1 = NULL;
static ann_new_tex_view2_fn orig_nbtex_view2 = NULL;
static ann_new_tex_view3_fn orig_nbtex_view3 = NULL;

static MTLPixelFormat ann_map_rgbx_fmt(MTLPixelFormat pf) {
    if ((NSUInteger)pf == 300) return MTLPixelFormatRGBA8Unorm;
    if ((NSUInteger)pf == 301) return MTLPixelFormatRGBA8Unorm_sRGB;
    return pf;
}

static __attribute__((ns_returns_retained)) id hook_nbtex_view1(id self, SEL _cmd, MTLPixelFormat pf) {
    return orig_nbtex_view1(self, _cmd, ann_map_rgbx_fmt(pf));
}
static __attribute__((ns_returns_retained)) id hook_nbtex_view2(id self, SEL _cmd, MTLPixelFormat pf, MTLTextureType tt, NSRange levels, NSRange slices) {
    return orig_nbtex_view2(self, _cmd, ann_map_rgbx_fmt(pf), tt, levels, slices);
}
static __attribute__((ns_returns_retained)) id hook_nbtex_view3(id self, SEL _cmd, MTLPixelFormat pf, MTLTextureType tt, NSRange levels, NSRange slices, MTLTextureSwizzleChannels sw) {
    return orig_nbtex_view3(self, _cmd, ann_map_rgbx_fmt(pf), tt, levels, slices, sw);
}

/* ---- Hook E: GPU-shader rotated IOSurface bridge (fence-synced on NBCommandBuffer) ---- */

static int ann_is_backboardd(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *prog = getprogname();
        cached = (prog && strcmp(prog, "backboardd") == 0) ? 1 : 0;
    }
    return cached;
}

static char kAnnRotPortraitViewKey = 0;
static char kAnnRotPortraitSidKey = 0;
static char kAnnRotPortraitFmtMapKey = 0;
static atomic_uint ann_rot_diag_tex = 0;
static atomic_uint ann_rot_diag_surf = 0;
static atomic_uint ann_rot_diag_rp = 0;
static atomic_uint ann_rot_sub_log = 0;
static atomic_uint ann_rot_frag_log = 0;
static int ann_rot_enc_hooked = 0;
struct ann_rot_frag_key {
    NSUInteger w, h, fmt, rot;
    uint32_t sid;
};
static struct ann_rot_frag_key ann_rot_frag_seen[24];
static unsigned ann_rot_frag_seen_n = 0;
static os_unfair_lock ann_turned_lock = OS_UNFAIR_LOCK_INIT;
struct ann_rot_rp_key {
    NSUInteger w, h, rot, load, store;
    int fbOnly;
    uint32_t sid;
};
static struct ann_rot_rp_key ann_rot_rp_seen[16];
static unsigned ann_rot_rp_seen_n = 0;
static atomic_uint_fast64_t ann_turned_native = 0;
static atomic_uint_fast64_t ann_turned_made = 0;

static __attribute__((ns_returns_retained)) id hook_nb_newTex(id self, SEL _cmd, MTLTextureDescriptor *desc) {
    MTLTextureDescriptor *san = ann_sanitize_tex_desc(desc);
    if (san != nil && ann_is_backboardd() &&
        (atomic_load(&ann_turned_native) > 0 || atomic_load(&ann_turned_made) > 0)) {
        NSUInteger rotation = 0;
        SEL sRot = sel_registerName("rotation");
        if ([san respondsToSelector:sRot]) {
            rotation = ((NSUInteger (*)(id, SEL))objc_msgSend)(san, sRot);
        }
        if (rotation != 0 || san.width > san.height) {
            if (atomic_fetch_add(&ann_rot_diag_tex, 1u) < 20u) {
                BOOL fbOnly = NO;
                SEL sFB = sel_registerName("framebufferOnly");
                if ([san respondsToSelector:sFB]) {
                    fbOnly = ((BOOL (*)(id, SEL))objc_msgSend)(san, sFB);
                }
                ann_console_log("annibale-metal-compat[backboardd]: rot-diag newTex %lux%lu fmt=%lu usage=%#lx rot=%lu fbOnly=%d\n",
                                (unsigned long)san.width, (unsigned long)san.height,
                                (unsigned long)san.pixelFormat, (unsigned long)san.usage,
                                (unsigned long)rotation, fbOnly ? 1 : 0);
            }
        }
    }
    return orig_nb_newTex(self, _cmd, san);
}

@interface AnnTurnedSurfBox : NSObject
@property (nonatomic, assign) IOSurfaceRef surface;
@property (nonatomic, assign) unsigned turn;
@property (nonatomic, strong) id<MTLTexture> surfTex;
@property (nonatomic, strong) id<MTLRenderPipelineState> rps;
@property (nonatomic, assign) BOOL needsInitLoad;
@end

@implementation AnnTurnedSurfBox
- (void)dealloc {
    if (_surface != NULL) {
        CFRelease(_surface);
        _surface = NULL;
    }
}
@end

@interface AnnRotDeviceCache : NSObject
@property (nonatomic, strong) id<MTLLibrary> library;
@property (nonatomic, strong) id<MTLFunction> vs;
@property (nonatomic, strong) id<MTLFunction> fs;
@property (nonatomic, strong) NSMutableDictionary<NSNumber *, id> *pipelines;
@property (nonatomic, assign) BOOL libFailed;
@end

@implementation AnnRotDeviceCache
- (instancetype)init {
    if ((self = [super init]) != nil) {
        _pipelines = [[NSMutableDictionary alloc] init];
    }
    return self;
}
@end

static char kAnnTurnedSurfKey = 0;
static char kAnnTurnedSetKey = 0;
static char kAnnTurnedCpuSetKey = 0;
static char kAnnRotDevCacheKey = 0;
static pthread_mutex_t ann_rot_mutex = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint_fast64_t ann_turned_out = 0;
static atomic_uint_fast64_t ann_turned_gpu_out = 0;
static atomic_uint_fast64_t ann_turned_ticks = 0;

struct ann_rot_params {
    uint32_t turn;
    uint32_t srcW;
    uint32_t srcH;
    uint32_t pad;
};

static NSString *const kAnnRotShaderSrc = @
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct AnnRotParams { uint turn; uint srcW; uint srcH; uint pad; };\n"
    "vertex float4 ann_rot_vs(uint vid [[vertex_id]]) {\n"
    "    float2 p = float2((vid == 1) ? 3.0f : -1.0f, (vid == 2) ? 3.0f : -1.0f);\n"
    "    return float4(p, 0.0f, 1.0f);\n"
    "}\n"
    "fragment float4 ann_rot_fs(float4 pos [[position]],\n"
    "                           texture2d<float> src [[texture(0)]],\n"
    "                           constant AnnRotParams &u [[buffer(0)]]) {\n"
    "    uint dx = uint(pos.x);\n"
    "    uint dy = uint(pos.y);\n"
    "    uint sx, sy;\n"
    "    if (u.turn == 1u)      { sx = dy;              sy = u.srcH - 1u - dx; }\n"
    "    else if (u.turn == 2u) { sx = u.srcW - 1u - dx; sy = u.srcH - 1u - dy; }\n"
    "    else                   { sx = u.srcW - 1u - dy; sy = dx; }\n"
    "    sx = min(sx, u.srcW - 1u);\n"
    "    sy = min(sy, u.srcH - 1u);\n"
    "    return src.read(uint2(sx, sy));\n"
    "}\n";

static id<MTLRenderPipelineState> ann_rot_pipeline_for(id<MTLDevice> dev, MTLPixelFormat fmt) {
    if (dev == nil || fmt == MTLPixelFormatInvalid) return nil;
    pthread_mutex_lock(&ann_rot_mutex);
    AnnRotDeviceCache *cache = objc_getAssociatedObject(dev, &kAnnRotDevCacheKey);
    if (cache == nil) {
        cache = [[AnnRotDeviceCache alloc] init];
        objc_setAssociatedObject(dev, &kAnnRotDevCacheKey, cache, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    NSNumber *key = @((NSUInteger)fmt);
    id cached = cache.pipelines[key];
    if (cached != nil) {
        pthread_mutex_unlock(&ann_rot_mutex);
        return (cached == [NSNull null]) ? nil : (id<MTLRenderPipelineState>)cached;
    }
    if (cache.libFailed) {
        pthread_mutex_unlock(&ann_rot_mutex);
        return nil;
    }
    if (cache.library == nil) {
        NSError *err = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:kAnnRotShaderSrc options:nil error:&err];
        if (lib == nil) {
            cache.libFailed = YES;
            const char *emsg = err ? [[err localizedDescription] UTF8String] : "nil";
            ann_console_log("annibale-metal-compat[%s]: gpu-rot compile failed fmt=%lu err=%s (cpu fallback)\n",
                            getprogname() ?: "?", (unsigned long)fmt, emsg ?: "?");
            pthread_mutex_unlock(&ann_rot_mutex);
            return nil;
        }
        id<MTLFunction> vs = [lib newFunctionWithName:@"ann_rot_vs"];
        id<MTLFunction> fs = [lib newFunctionWithName:@"ann_rot_fs"];
        if (vs == nil || fs == nil) {
            cache.libFailed = YES;
            ann_console_log("annibale-metal-compat[%s]: gpu-rot compile failed fmt=%lu err=missing-fn (cpu fallback)\n",
                            getprogname() ?: "?", (unsigned long)fmt);
            pthread_mutex_unlock(&ann_rot_mutex);
            return nil;
        }
        cache.library = lib;
        cache.vs = vs;
        cache.fs = fs;
    }
    MTLRenderPipelineDescriptor *rpd = [[MTLRenderPipelineDescriptor alloc] init];
    rpd.vertexFunction = cache.vs;
    rpd.fragmentFunction = cache.fs;
    rpd.colorAttachments[0].pixelFormat = fmt;
    NSError *perr = nil;
    id<MTLRenderPipelineState> rps = [dev newRenderPipelineStateWithDescriptor:rpd error:&perr];
    if (rps == nil) {
        cache.pipelines[key] = [NSNull null];
        const char *emsg = perr ? [[perr localizedDescription] UTF8String] : "nil";
        ann_console_log("annibale-metal-compat[%s]: gpu-rot compile failed fmt=%lu err=%s (cpu fallback)\n",
                        getprogname() ?: "?", (unsigned long)fmt, emsg ?: "?");
        pthread_mutex_unlock(&ann_rot_mutex);
        return nil;
    }
    cache.pipelines[key] = rps;
    ann_console_log("annibale-metal-compat[%s]: gpu-rot pipeline ready fmt=%lu\n",
                    getprogname() ?: "?", (unsigned long)fmt);
    pthread_mutex_unlock(&ann_rot_mutex);
    return rps;
}

typedef id (*ann_cb_enc_desc_fn)(id, SEL, id);
static ann_cb_enc_desc_fn orig_nb_renderEnc = NULL;

static void ann_gpu_rotate_pass(id cb, id<MTLTexture> srcTex, id<MTLTexture> dstTex,
                                unsigned effTurn, id<MTLRenderPipelineState> rps) {
    if (cb == nil || srcTex == nil || dstTex == nil || rps == nil || orig_nb_renderEnc == NULL) return;
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = dstTex;
    rp.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> enc = orig_nb_renderEnc(cb, sel_registerName("renderCommandEncoderWithDescriptor:"), rp);
    if (enc == nil) return;
    MTLViewport vp = { 0.0, 0.0, (double)dstTex.width, (double)dstTex.height, 0.0, 1.0 };
    [enc setViewport:vp];
    [enc setRenderPipelineState:rps];
    [enc setFragmentTexture:srcTex atIndex:0];
    struct ann_rot_params params = { (uint32_t)effTurn, (uint32_t)srcTex.width, (uint32_t)srcTex.height, 0u };
    [enc setFragmentBytes:&params length:sizeof(params) atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [enc endEncoding];
}

static int ann_turn_flip(void) {
    static int flip = -1;
    if (flip < 0) {
        char args[2048] = "";
        size_t n = sizeof(args) - 1;
        flip = (sysctlbyname("kern.bootargs", args, &n, NULL, 0) == 0 && strstr(args, "rot_flip=1") != NULL) ? 1 : 0;
    }
    return flip;
}

static void ann_turn_copy(id<MTLTexture> t, IOSurfaceRef s, unsigned turn, bool toSurface) {
    if (t == nil || s == NULL) return;
    const size_t w = t.width;
    const size_t h = t.height;
    const size_t bpp = IOSurfaceGetBytesPerElement(s);
    if (!w || !h || (bpp != 4 && bpp != 8 && bpp != 2)) return;
    const size_t rowBytes = w * bpp;
    const size_t totalBytes = rowBytes * h;
    uint8_t *texels = (uint8_t *)malloc(totalBytes);
    if (texels == NULL) return;

    const uint64_t start = mach_absolute_time();
    const MTLRegion r = MTLRegionMake2D(0, 0, w, h);
    if (toSurface) {
        [t getBytes:texels bytesPerRow:rowBytes fromRegion:r mipmapLevel:0];
    }
    IOSurfaceLock(s, toSurface ? 0 : kIOSurfaceLockReadOnly, NULL);
    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(s);
    const size_t row = IOSurfaceGetBytesPerRow(s);
    const size_t sw = IOSurfaceGetWidth(s);
    const size_t sh = IOSurfaceGetHeight(s);
    unsigned effTurn = turn;
    if (ann_turn_flip() && effTurn != 2) effTurn = 4 - effTurn;
    if (base != NULL) {
        const size_t T = 64;
        const size_t tilesX = (w + T - 1) / T;
        const size_t tilesY = (h + T - 1) / T;
        dispatch_apply(tilesY, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0), ^(size_t ty) {
            const size_t y0 = ty * T;
            const size_t y1 = (y0 + T < h) ? (y0 + T) : h;
            for (size_t tx = 0; tx < tilesX; tx++) {
                const size_t x0 = tx * T;
                const size_t x1 = (x0 + T < w) ? (x0 + T) : w;
                for (size_t y = y0; y < y1; y++) {
                    uint8_t *tr = texels + y * rowBytes;
                    for (size_t x = x0; x < x1; x++) {
                        size_t sx, sy;
                        if (effTurn == 1) { sx = h - 1 - y; sy = x; }
                        else if (effTurn == 2) { sx = w - 1 - x; sy = h - 1 - y; }
                        else { sx = y; sy = w - 1 - x; }
                        if (sx >= sw || sy >= sh) continue;
                        uint8_t *sp = base + sy * row + sx * bpp;
                        uint8_t *tp = tr + x * bpp;
                        if (bpp == 4) {
                            if (toSurface) *(uint32_t *)sp = *(const uint32_t *)tp;
                            else *(uint32_t *)tp = *(const uint32_t *)sp;
                        } else if (toSurface) {
                            memcpy(sp, tp, bpp);
                        } else {
                            memcpy(tp, sp, bpp);
                        }
                    }
                }
            }
        });
    }
    IOSurfaceUnlock(s, toSurface ? 0 : kIOSurfaceLockReadOnly, NULL);
    if (!toSurface) {
        [t replaceRegion:r mipmapLevel:0 withBytes:texels bytesPerRow:rowBytes];
    }
    free(texels);

    if (toSurface) {
        const uint64_t dt = mach_absolute_time() - start;
        const uint64_t ticks = atomic_fetch_add(&ann_turned_ticks, dt) + dt;
        const uint64_t n = atomic_fetch_add(&ann_turned_out, 1) + 1;
        if (n % 600 == 0) {
            mach_timebase_info_data_t tb;
            mach_timebase_info(&tb);
            ann_console_log("annibale-metal-compat[%s]: turned out %llu frames, %.2f ms avg (%zux%zu)\n",
                            getprogname() ?: "?", (unsigned long long)n,
                            (double)ticks * tb.numer / tb.denom / 1e6 / (double)n, w, h);
        }
    }
}

static void ann_cb_note_turned_tex(id cb, id tex, BOOL isLoad) {
    if (cb == nil || tex == nil) return;
    id cur = tex;
    AnnTurnedSurfBox *box = nil;
    for (int hop = 0; hop < 4 && cur != nil; hop++) {
        box = objc_getAssociatedObject(cur, &kAnnTurnedSurfKey);
        if (box != nil) break;
        SEL sPar = sel_registerName("parent");
        SEL sParTex = sel_registerName("parentTexture");
        id next = nil;
        if ([cur respondsToSelector:sPar]) {
            next = ((id (*)(id, SEL))objc_msgSend)(cur, sPar);
        }
        if (next == nil && [cur respondsToSelector:sParTex]) {
            next = ((id (*)(id, SEL))objc_msgSend)(cur, sParTex);
        }
        if (next == cur) break;
        cur = next;
    }
    if (box == nil || cur == nil) return;
    BOOL doInitLoad = NO;
    os_unfair_lock_lock(&ann_turned_lock);
    const BOOL isGpu = (box.surfTex != nil && box.rps != nil);
    if (isGpu && isLoad) {
        doInitLoad = YES;
    }
    const void *setKey = isGpu ? &kAnnTurnedSetKey : &kAnnTurnedCpuSetKey;
    NSMutableSet *set = objc_getAssociatedObject(cb, setKey);
    if (set == nil) {
        set = [NSMutableSet set];
        objc_setAssociatedObject(cb, setKey, set, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    [set addObject:cur];
    os_unfair_lock_unlock(&ann_turned_lock);
    if (doInitLoad) {
        unsigned effTurn = box.turn;
        if (ann_turn_flip() && effTurn != 2) effTurn = 4 - effTurn;
        unsigned invTurn = (effTurn == 2) ? 2 : (4 - effTurn);
        ann_gpu_rotate_pass(cb, box.surfTex, (id<MTLTexture>)cur, invTurn, box.rps);
    }
}

static void ann_cb_note_render_pass(id cb, id desc) {
    if (cb == nil || desc == nil || ![desc isKindOfClass:[MTLRenderPassDescriptor class]]) return;
    MTLRenderPassDescriptor *d = (MTLRenderPassDescriptor *)desc;
    if (ann_is_backboardd() &&
        (atomic_load(&ann_turned_native) > 0 || atomic_load(&ann_turned_made) > 0)) {
        MTLRenderPassColorAttachmentDescriptor *c0 = d.colorAttachments[0];
        id<MTLTexture> t0 = (c0 != nil) ? c0.texture : nil;
        if (t0 != nil && (t0.width > t0.height || ([t0 respondsToSelector:sel_registerName("rotation")] && ((NSUInteger (*)(id, SEL))objc_msgSend)(t0, sel_registerName("rotation")) != 0))) {
            NSUInteger rot = 0;
            SEL sRot = sel_registerName("rotation");
            if ([t0 respondsToSelector:sRot]) {
                rot = ((NSUInteger (*)(id, SEL))objc_msgSend)(t0, sRot);
            }
            int fbOnly = t0.framebufferOnly ? 1 : 0;
            uint32_t sid = 0;
            SEL sSurf = sel_registerName("iosurface");
            if ([t0 respondsToSelector:sSurf]) {
                IOSurfaceRef isf = ((IOSurfaceRef (*)(id, SEL))objc_msgSend)(t0, sSurf);
                if (isf != NULL) sid = IOSurfaceGetID(isf);
            }
            struct ann_rot_rp_key k = {
                t0.width, t0.height, rot,
                (NSUInteger)c0.loadAction, (NSUInteger)c0.storeAction,
                fbOnly, sid
            };
            bool is_new = false;
            os_unfair_lock_lock(&ann_turned_lock);
            bool found = false;
            for (unsigned i = 0; i < ann_rot_rp_seen_n; i++) {
                const struct ann_rot_rp_key *e = &ann_rot_rp_seen[i];
                if (e->w == k.w && e->h == k.h && e->rot == k.rot &&
                    e->load == k.load && e->store == k.store &&
                    e->fbOnly == k.fbOnly && e->sid == k.sid) {
                    found = true;
                    break;
                }
            }
            if (!found && ann_rot_rp_seen_n < 16u) {
                ann_rot_rp_seen[ann_rot_rp_seen_n++] = k;
                is_new = true;
            }
            os_unfair_lock_unlock(&ann_turned_lock);
            if (is_new && atomic_fetch_add(&ann_rot_diag_rp, 1u) < 16u) {
                ann_console_log("annibale-metal-compat[backboardd]: rot-diag rp0 sid=%u %lux%lu rot=%lu load=%lu store=%lu fbOnly=%d\n",
                                k.sid, (unsigned long)k.w, (unsigned long)k.h,
                                (unsigned long)k.rot, (unsigned long)k.load,
                                (unsigned long)k.store, k.fbOnly);
            }
        }
    }
    for (unsigned i = 0; i < 8; i++) {
        MTLRenderPassColorAttachmentDescriptor *c = d.colorAttachments[i];
        if (c == nil) continue;
        if (c.texture != nil) ann_cb_note_turned_tex(cb, c.texture, c.loadAction == MTLLoadActionLoad);
        if (c.resolveTexture != nil) ann_cb_note_turned_tex(cb, c.resolveTexture, NO);
    }
    if (d.depthAttachment != nil && d.depthAttachment.texture != nil) {
        ann_cb_note_turned_tex(cb, d.depthAttachment.texture, NO);
    }
    if (d.stencilAttachment != nil && d.stencilAttachment.texture != nil) {
        ann_cb_note_turned_tex(cb, d.stencilAttachment.texture, NO);
    }
}

static __attribute__((ns_returns_retained)) id hook_nb_newTexSurf(id self, SEL _cmd, MTLTextureDescriptor *desc, IOSurfaceRef surf, NSUInteger plane) {
    MTLTextureDescriptor *san = ann_sanitize_tex_desc(desc);
    if (surf != NULL && san != nil && plane == 0 && IOSurfaceGetPlaneCount(surf) <= 1 && orig_nb_newTex != NULL) {
        NSUInteger rotation = 0;
        SEL sRot = sel_registerName("rotation");
        if ([san respondsToSelector:sRot]) {
            rotation = ((NSUInteger (*)(id, SEL))objc_msgSend)(san, sRot);
        }
        if (ann_is_backboardd() &&
            (atomic_load(&ann_turned_native) > 0 || atomic_load(&ann_turned_made) > 0)) {
            uint32_t diag_sid = IOSurfaceGetID(surf);
            if (diag_sid == 1u || diag_sid == 2u || diag_sid == 32u || rotation != 0) {
                if (atomic_fetch_add(&ann_rot_diag_surf, 1u) < 20u) {
                    BOOL diagFB = NO;
                    SEL sDiagFB = sel_registerName("framebufferOnly");
                    if ([san respondsToSelector:sDiagFB]) {
                        diagFB = ((BOOL (*)(id, SEL))objc_msgSend)(san, sDiagFB);
                    }
                    ann_console_log("annibale-metal-compat[backboardd]: rot-diag newTexSurf sid=%u desc=%lux%lu surf=%zux%zu bpr=%zu fmt=%lu usage=%#lx rot=%lu fbOnly=%d\n",
                                    diag_sid, (unsigned long)san.width, (unsigned long)san.height,
                                    IOSurfaceGetWidth(surf), IOSurfaceGetHeight(surf),
                                    IOSurfaceGetBytesPerRow(surf),
                                    (unsigned long)san.pixelFormat, (unsigned long)san.usage,
                                    (unsigned long)rotation, diagFB ? 1 : 0);
                }
            }
        }
        if (rotation >= 1 && rotation <= 4) {
            const size_t sw = IOSurfaceGetWidth(surf);
            const size_t sh = IOSurfaceGetHeight(surf);
            const size_t bpr = IOSurfaceGetBytesPerRow(surf);
            BOOL isFBOnly = NO;
            SEL sGetFB = sel_registerName("framebufferOnly");
            if ([san respondsToSelector:sGetFB]) {
                isFBOnly = ((BOOL (*)(id, SEL))objc_msgSend)(san, sGetFB);
            }
            if (isFBOnly && (rotation == 1 || rotation == 3 || rotation == 4) && (bpr % 16 == 0)) {
                const uint64_t nat = atomic_fetch_add(&ann_turned_native, 1) + 1;
                id<MTLTexture> natTex = orig_nb_newTexSurf(self, _cmd, san, surf, plane);
                id<MTLTexture> pTex = nil;
                if (natTex != nil && ann_is_backboardd()) {
                    MTLTextureDescriptor *pd = [san copy];
                    pd.width = sw;
                    pd.height = sh;
                    pd.usage = MTLTextureUsageShaderRead;
                    SEL sSetRot = sel_registerName("setRotation:");
                    if ([pd respondsToSelector:sSetRot]) {
                        ((void (*)(id, SEL, NSUInteger))objc_msgSend)(pd, sSetRot, 0);
                    }
                    SEL sSetFB = sel_registerName("setFramebufferOnly:");
                    if ([pd respondsToSelector:sSetFB]) {
                        ((void (*)(id, SEL, BOOL))objc_msgSend)(pd, sSetFB, NO);
                    }
                    pTex = orig_nb_newTexSurf(self, _cmd, pd, surf, plane);
                    if (pTex != nil) {
                        objc_setAssociatedObject(natTex, &kAnnRotPortraitViewKey, pTex, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                        objc_setAssociatedObject(natTex, &kAnnRotPortraitSidKey, @(IOSurfaceGetID(surf)), OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                    }
                }
                if (nat <= 4) {
                    ann_console_log("annibale-metal-compat[%s]: native rotated surface %u (%zux%zu rot=%lu bpr=%zu fbOnly=1) portraitView=%p (%lux%lu) (#%llu)\n",
                                    getprogname() ?: "?", IOSurfaceGetID(surf), sw, sh,
                                    (unsigned long)rotation, bpr,
                                    (__bridge void *)pTex,
                                    (unsigned long)(pTex ? pTex.width : 0),
                                    (unsigned long)(pTex ? pTex.height : 0),
                                    (unsigned long long)nat);
                }
                return natTex;
            }
            const bool dimsOk = (rotation != 2) ? (san.width == sh && san.height == sw)
                                                : (san.width == sw && san.height == sh);
            if (dimsOk && rotation <= 3) {
                SEL sSetRot = sel_registerName("setRotation:");
                SEL sSetFB = sel_registerName("setFramebufferOnly:");
                id<MTLRenderPipelineState> rps = ann_rot_pipeline_for((id<MTLDevice>)self, san.pixelFormat);
                id<MTLTexture> surfTex = nil;
                if (rps != nil) {
                    MTLTextureDescriptor *sd = [san copy];
                    sd.width = sw;
                    sd.height = sh;
                    if ([sd respondsToSelector:sSetRot]) {
                        ((void (*)(id, SEL, NSUInteger))objc_msgSend)(sd, sSetRot, 0);
                    }
                    sd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                    if ([sd respondsToSelector:sSetFB]) {
                        ((void (*)(id, SEL, BOOL))objc_msgSend)(sd, sSetFB, NO);
                    }
                    surfTex = orig_nb_newTexSurf(self, _cmd, sd, surf, plane);
                }
                const BOOL useGpu = (rps != nil && surfTex != nil);
                MTLTextureDescriptor *u = [san copy];
                if ([u respondsToSelector:sSetRot]) {
                    ((void (*)(id, SEL, NSUInteger))objc_msgSend)(u, sSetRot, 0);
                }
                if (useGpu) {
                    u.storageMode = MTLStorageModePrivate;
                    u.usage = san.usage | MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
                } else {
                    u.storageMode = MTLStorageModeShared;
                }
                if ([u respondsToSelector:sSetFB]) {
                    ((void (*)(id, SEL, BOOL))objc_msgSend)(u, sSetFB, NO);
                }
                id<MTLTexture> t = orig_nb_newTex(self, sel_registerName("newTextureWithDescriptor:"), u);
                if (t != nil) {
                    AnnTurnedSurfBox *box = [[AnnTurnedSurfBox alloc] init];
                    box.surface = (IOSurfaceRef)CFRetain(surf);
                    box.turn = (unsigned)rotation;
                    if (useGpu) {
                        box.surfTex = surfTex;
                        box.rps = rps;
                        box.needsInitLoad = YES;
                    }
                    objc_setAssociatedObject(t, &kAnnTurnedSurfKey, box, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                    if (!useGpu) {
                        ann_turn_copy(t, surf, (unsigned)rotation, false);
                    }
                    const uint64_t made = atomic_fetch_add(&ann_turned_made, 1) + 1;
                    if (made <= 4) {
                        ann_console_log("annibale-metal-compat[%s]: turned surface %u (%zux%zu rot=%lu%s) -> %lux%lu [%s] (#%llu)\n",
                                        getprogname() ?: "?", IOSurfaceGetID(surf), sw, sh,
                                        (unsigned long)rotation, ann_turn_flip() ? " flipped" : "",
                                        (unsigned long)t.width, (unsigned long)t.height,
                                        useGpu ? "gpu-rot" : "cpu-fallback",
                                        (unsigned long long)made);
                    }
                    return t;
                }
            }
        }
    }
    return orig_nb_newTexSurf(self, _cmd, san, surf, plane);
}

static id ann_resolve_rot_sample_tex(id tex, const char *site, NSUInteger idx) {
    if (tex == nil || !ann_is_backboardd()) return tex;
    id cur = tex;
    id<MTLTexture> pTex = nil;
    uint32_t psid = 0;
    for (int hop = 0; hop < 4 && cur != nil; hop++) {
        pTex = objc_getAssociatedObject(cur, &kAnnRotPortraitViewKey);
        if (pTex != nil) {
            NSNumber *sidNum = objc_getAssociatedObject(cur, &kAnnRotPortraitSidKey);
            if (sidNum != nil) psid = [sidNum unsignedIntValue];
            break;
        }
        SEL sPar = sel_registerName("parent");
        SEL sParTex = sel_registerName("parentTexture");
        id next = nil;
        if ([cur respondsToSelector:sPar]) {
            next = ((id (*)(id, SEL))objc_msgSend)(cur, sPar);
        }
        if (next == nil && [cur respondsToSelector:sParTex]) {
            next = ((id (*)(id, SEL))objc_msgSend)(cur, sParTex);
        }
        if (next == cur) break;
        cur = next;
    }
    if (pTex != nil) {
        id<MTLTexture> outTex = pTex;
        if ([tex respondsToSelector:@selector(pixelFormat)]) {
            MTLPixelFormat wantFmt = [(id<MTLTexture>)tex pixelFormat];
            if (wantFmt != pTex.pixelFormat) {
                NSNumber *fkey = @((NSUInteger)wantFmt);
                os_unfair_lock_lock(&ann_turned_lock);
                NSMutableDictionary *fmap = objc_getAssociatedObject(pTex, &kAnnRotPortraitFmtMapKey);
                if (fmap == nil) {
                    fmap = [NSMutableDictionary dictionary];
                    objc_setAssociatedObject(pTex, &kAnnRotPortraitFmtMapKey, fmap, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                }
                id cached = fmap[fkey];
                os_unfair_lock_unlock(&ann_turned_lock);
                if (cached != nil) {
                    outTex = (cached == [NSNull null]) ? pTex : cached;
                } else {
                    id<MTLTexture> vw = [pTex newTextureViewWithPixelFormat:wantFmt];
                    os_unfair_lock_lock(&ann_turned_lock);
                    fmap[fkey] = vw ?: (id)[NSNull null];
                    os_unfair_lock_unlock(&ann_turned_lock);
                    if (vw != nil) outTex = vw;
                }
            }
        }
        if (atomic_fetch_add(&ann_rot_sub_log, 1u) < 24u) {
            ann_console_log("annibale-metal-compat[backboardd]: rot-sample-sub %s idx=%lu %lux%lu -> portrait %lux%lu sid=%u\n",
                            site, (unsigned long)idx,
                            (unsigned long)[(id<MTLTexture>)tex width],
                            (unsigned long)[(id<MTLTexture>)tex height],
                            (unsigned long)outTex.width, (unsigned long)outTex.height, psid);
        }
        return outTex;
    }
    if (atomic_load(&ann_turned_native) > 0) {
        NSUInteger w = [(id<MTLTexture>)tex width];
        NSUInteger h = [(id<MTLTexture>)tex height];
        if (w >= 600 || h >= 600) {
            NSUInteger fmt = (NSUInteger)[(id<MTLTexture>)tex pixelFormat];
            NSUInteger rot = 0;
            SEL sRot = sel_registerName("rotation");
            if ([tex respondsToSelector:sRot]) {
                rot = ((NSUInteger (*)(id, SEL))objc_msgSend)(tex, sRot);
            }
            uint32_t sid = 0;
            SEL sSurf = sel_registerName("iosurface");
            if ([tex respondsToSelector:sSurf]) {
                IOSurfaceRef isf = ((IOSurfaceRef (*)(id, SEL))objc_msgSend)(tex, sSurf);
                if (isf != NULL) sid = IOSurfaceGetID(isf);
            }
            struct ann_rot_frag_key k = { w, h, fmt, rot, sid };
            bool is_new = false;
            os_unfair_lock_lock(&ann_turned_lock);
            bool found = false;
            for (unsigned i = 0; i < ann_rot_frag_seen_n; i++) {
                const struct ann_rot_frag_key *e = &ann_rot_frag_seen[i];
                if (e->w == k.w && e->h == k.h && e->fmt == k.fmt && e->rot == k.rot && e->sid == k.sid) {
                    found = true;
                    break;
                }
            }
            if (!found && ann_rot_frag_seen_n < 24u) {
                ann_rot_frag_seen[ann_rot_frag_seen_n++] = k;
                is_new = true;
            }
            os_unfair_lock_unlock(&ann_turned_lock);
            if (is_new && atomic_fetch_add(&ann_rot_frag_log, 1u) < 24u) {
                ann_console_log("annibale-metal-compat[backboardd]: rot-frag-bind %s idx=%lu sid=%u %lux%lu fmt=%lu rot=%lu\n",
                                site, (unsigned long)idx, k.sid,
                                (unsigned long)k.w, (unsigned long)k.h,
                                (unsigned long)k.fmt, (unsigned long)k.rot);
            }
        }
    }
    return tex;
}

typedef void (*ann_enc_set_tex_fn)(id, SEL, id, NSUInteger);
typedef void (*ann_enc_set_texs_fn)(id, SEL, const id __unsafe_unretained *, NSRange);
typedef void (*ann_enc_set_tex_samp_fn)(id, SEL, id, NSUInteger, id, NSUInteger);

static ann_enc_set_tex_fn orig_nbe_setFragTex = NULL;
static ann_enc_set_texs_fn orig_nbe_setFragTexs = NULL;
static ann_enc_set_tex_samp_fn orig_nbe_setFragTexSamp = NULL;
static ann_enc_set_tex_fn orig_nbe_setVertTex = NULL;

static ann_enc_set_tex_fn orig_nbd_setFragTex = NULL;
static ann_enc_set_texs_fn orig_nbd_setFragTexs = NULL;
static ann_enc_set_tex_samp_fn orig_nbd_setFragTexSamp = NULL;
static ann_enc_set_tex_fn orig_nbd_setVertTex = NULL;

static ann_enc_set_tex_fn orig_nbc_setTex = NULL;
static ann_enc_set_texs_fn orig_nbc_setTexs = NULL;

static void ann_call_set_texs_sub(id self, SEL _cmd, const id __unsafe_unretained *texs, NSRange range,
                                  ann_enc_set_texs_fn orig, const char *site) {
    if (orig == NULL) return;
    if (texs == NULL || range.length == 0 || !ann_is_backboardd()) {
        orig(self, _cmd, texs, range);
        return;
    }
    NSUInteger done = 0;
    while (done < range.length) {
        NSUInteger chunk = range.length - done;
        if (chunk > 32u) chunk = 32u;
        id __unsafe_unretained tmp[32];
        for (NSUInteger i = 0; i < chunk; i++) {
            tmp[i] = ann_resolve_rot_sample_tex(texs[done + i], site, range.location + done + i);
        }
        orig(self, _cmd, tmp, NSMakeRange(range.location + done, chunk));
        done += chunk;
    }
}

static void hook_nbe_setFragTex(id self, SEL _cmd, id t, NSUInteger idx) {
    if (orig_nbe_setFragTex) orig_nbe_setFragTex(self, _cmd, ann_resolve_rot_sample_tex(t, "frag", idx), idx);
}
static void hook_nbe_setFragTexs(id self, SEL _cmd, const id __unsafe_unretained *ts, NSRange r) {
    ann_call_set_texs_sub(self, _cmd, ts, r, orig_nbe_setFragTexs, "frag");
}
static void hook_nbe_setFragTexSamp(id self, SEL _cmd, id t, NSUInteger ti, id s, NSUInteger si) {
    if (orig_nbe_setFragTexSamp) orig_nbe_setFragTexSamp(self, _cmd, ann_resolve_rot_sample_tex(t, "fragS", ti), ti, s, si);
}
static void hook_nbe_setVertTex(id self, SEL _cmd, id t, NSUInteger idx) {
    if (orig_nbe_setVertTex) orig_nbe_setVertTex(self, _cmd, ann_resolve_rot_sample_tex(t, "vert", idx), idx);
}

static void hook_nbd_setFragTex(id self, SEL _cmd, id t, NSUInteger idx) {
    if (orig_nbd_setFragTex) orig_nbd_setFragTex(self, _cmd, ann_resolve_rot_sample_tex(t, "dfrag", idx), idx);
}
static void hook_nbd_setFragTexs(id self, SEL _cmd, const id __unsafe_unretained *ts, NSRange r) {
    ann_call_set_texs_sub(self, _cmd, ts, r, orig_nbd_setFragTexs, "dfrag");
}
static void hook_nbd_setFragTexSamp(id self, SEL _cmd, id t, NSUInteger ti, id s, NSUInteger si) {
    if (orig_nbd_setFragTexSamp) orig_nbd_setFragTexSamp(self, _cmd, ann_resolve_rot_sample_tex(t, "dfragS", ti), ti, s, si);
}
static void hook_nbd_setVertTex(id self, SEL _cmd, id t, NSUInteger idx) {
    if (orig_nbd_setVertTex) orig_nbd_setVertTex(self, _cmd, ann_resolve_rot_sample_tex(t, "dvert", idx), idx);
}

static void hook_nbc_setTex(id self, SEL _cmd, id t, NSUInteger idx) {
    if (orig_nbc_setTex) orig_nbc_setTex(self, _cmd, ann_resolve_rot_sample_tex(t, "comp", idx), idx);
}
static void hook_nbc_setTexs(id self, SEL _cmd, const id __unsafe_unretained *ts, NSRange r) {
    ann_call_set_texs_sub(self, _cmd, ts, r, orig_nbc_setTexs, "comp");
}

static IMP ann_own_method_imp(Class cls, SEL sel, Method *outMethod) {
    if (outMethod) *outMethod = NULL;
    if (cls == Nil) return NULL;
    unsigned int mc = 0;
    Method *ms = class_copyMethodList(cls, &mc);
    IMP imp = NULL;
    if (ms != NULL) {
        for (unsigned int i = 0; i < mc; i++) {
            if (method_getName(ms[i]) == sel) {
                if (outMethod) *outMethod = ms[i];
                imp = method_getImplementation(ms[i]);
                break;
            }
        }
        free(ms);
    }
    return imp;
}

static MTLSizeAndAlign hook_nb_heapTexSize(id self, SEL _cmd, MTLTextureDescriptor *desc) {
    return orig_nb_heapTexSize(self, _cmd, ann_sanitize_tex_desc(desc));
}
static __attribute__((ns_returns_retained)) id hook_nbheap_newTex(id self, SEL _cmd, MTLTextureDescriptor *desc) {
    return orig_nbheap_newTex(self, _cmd, ann_sanitize_tex_desc(desc));
}
static __attribute__((ns_returns_retained)) id hook_nbheap_newTexOff(id self, SEL _cmd, MTLTextureDescriptor *desc, NSUInteger offset) {
    return orig_nbheap_newTexOff(self, _cmd, ann_sanitize_tex_desc(desc), offset);
}
static __attribute__((ns_returns_retained)) id hook_nbbuf_newTex(id self, SEL _cmd, MTLTextureDescriptor *desc, NSUInteger offset, NSUInteger bpr) {
    return orig_nbbuf_newTex(self, _cmd, ann_sanitize_tex_desc(desc), offset, bpr);
}

static __attribute__((ns_returns_retained)) id hook_nb_newRPSOptRefl(
    id self, SEL _cmd, MTLRenderPipelineDescriptor *desc, MTLPipelineOption options, id *reflection, NSError **err)
{
    if (reflection != NULL) {
        *reflection = nil;
    }
    if (options != MTLPipelineOptionNone || reflection != NULL) {
        unsigned n = atomic_fetch_add(&ann_refl_log_count, 1u);
        if (n < 8u) {
            ann_console_log("annibale-metal-compat[%s]: bypass RPS reflection (opts=%#lx)\n",
                            getprogname() ?: "?", (unsigned long)options);
        }
        return orig_nb_newRPSOptRefl(self, _cmd, desc, MTLPipelineOptionNone, NULL, err);
    }
    return orig_nb_newRPSOptRefl(self, _cmd, desc, options, reflection, err);
}

static void hook_nb_newRPSOptCH(
    id self, SEL _cmd, MTLRenderPipelineDescriptor *desc, MTLPipelineOption options,
    void (^handler)(id<MTLRenderPipelineState>, id, NSError *))
{
    (void)options;
    orig_nb_newRPSOptCH(self, _cmd, desc, MTLPipelineOptionNone, handler);
}

/* ---- Hook A: NBBlitEncoder unaligned BufferCopyAlignment staging ---- */

typedef void (*ann_copy_buf_opt_fn)(id, SEL, id<MTLBuffer>, NSUInteger, NSUInteger,
                                      NSUInteger, MTLSize, id<MTLTexture>,
                                      NSUInteger, NSUInteger, MTLOrigin, MTLBlitOption);
typedef void (*ann_copy_buf_fn)(id, SEL, id<MTLBuffer>, NSUInteger, NSUInteger,
                                  NSUInteger, MTLSize, id<MTLTexture>,
                                  NSUInteger, NSUInteger, MTLOrigin);

static ann_copy_buf_opt_fn orig_copyBufToTexOpt = NULL;
static ann_copy_buf_fn orig_copyBufToTex = NULL;
static atomic_uint ann_realign_log_count = 0;

static NSUInteger ann_block_height(MTLPixelFormat fmt) {
    NSUInteger f = (NSUInteger)fmt;
    if (f >= 130 && f <= 153) return 4;
    if (f >= 160 && f <= 167) return 4;
    if (f >= 170 && f <= 183) return 4;
    switch (f) {
        case 186: case 187:
        case 204: case 205:
        case 222: case 223:
            return 4;
        case 188: case 189: case 192: case 195:
        case 206: case 207: case 210: case 213:
        case 224: case 225: case 228: case 231:
            return 5;
        case 190: case 193: case 196:
        case 208: case 211: case 214:
        case 226: case 229: case 232:
            return 6;
        case 194: case 197:
        case 212: case 215:
        case 230: case 233:
            return 8;
        case 198: case 199:
        case 216: case 217:
        case 234: case 235:
            return 10;
        case 200: case 218: case 236:
            return 12;
        default:
            return 1;
    }
}

static id<MTLBuffer> ann_realign_source_buffer(
    id<MTLBuffer> src, NSUInteger srcOff, NSUInteger bpr, NSUInteger bpi,
    MTLSize sz, id<MTLTexture> dst)
{
    if (!src || (srcOff & 15u) == 0 || !dst) return nil;
    NSUInteger bh = ann_block_height(dst.pixelFormat);
    NSUInteger rows = (sz.height + bh - 1) / bh;
    if (rows == 0) rows = 1;
    NSUInteger depth = sz.depth > 0 ? sz.depth : 1;
    NSUInteger copyBytes = (depth > 1 && bpi > 0)
        ? (bpi * (depth - 1) + rows * bpr)
        : (bpi > 0 ? bpi : rows * bpr);
    NSUInteger srcLen = src.length;
    if (srcOff >= srcLen) return nil;
    NSUInteger avail = srcLen - srcOff;
    if (copyBytes == 0 || copyBytes > avail) copyBytes = avail;
    const void *ptr = src.contents;
    if (!ptr) return nil;
    id<MTLBuffer> tmp = [src.device newBufferWithBytes:(const uint8_t *)ptr + srcOff
                                                length:copyBytes
                                               options:MTLResourceStorageModeShared];
    if (tmp && atomic_fetch_add(&ann_realign_log_count, 1) < 6) {
        const char *me = getprogname() ?: "?";
        ann_console_log("annibale-metal-compat[%s]: realigned blit fmt=%lu off=%lu->0 bytes=%lu bpr=%lu\n",
                        me, (unsigned long)dst.pixelFormat, (unsigned long)srcOff,
                        (unsigned long)copyBytes, (unsigned long)bpr);
    }
    return tmp;
}

static void hook_copyBufToTexOpt(
    id self, SEL _cmd, id<MTLBuffer> src, NSUInteger srcOff,
    NSUInteger bpr, NSUInteger bpi, MTLSize sz, id<MTLTexture> dst,
    NSUInteger slice, NSUInteger level, MTLOrigin dstOrigin, MTLBlitOption opt)
{
    if ((srcOff & 15u) != 0) {
        id<MTLBuffer> tmp = ann_realign_source_buffer(src, srcOff, bpr, bpi, sz, dst);
        if (tmp != nil) {
            orig_copyBufToTexOpt(self, _cmd, tmp, 0, bpr, bpi, sz, dst, slice, level, dstOrigin, opt);
            return;
        }
    }
    orig_copyBufToTexOpt(self, _cmd, src, srcOff, bpr, bpi, sz, dst, slice, level, dstOrigin, opt);
}

static void hook_copyBufToTex(
    id self, SEL _cmd, id<MTLBuffer> src, NSUInteger srcOff,
    NSUInteger bpr, NSUInteger bpi, MTLSize sz, id<MTLTexture> dst,
    NSUInteger slice, NSUInteger level, MTLOrigin dstOrigin)
{
    if ((srcOff & 15u) != 0) {
        id<MTLBuffer> tmp = ann_realign_source_buffer(src, srcOff, bpr, bpi, sz, dst);
        if (tmp != nil) {
            orig_copyBufToTex(self, _cmd, tmp, 0, bpr, bpi, sz, dst, slice, level, dstOrigin);
            return;
        }
    }
    orig_copyBufToTex(self, _cmd, src, srcOff, bpr, bpi, sz, dst, slice, level, dstOrigin);
}

/* ---- Hook B: PUIImageOnDiskFormat ATX -> PNG redirect ---- */

static int ann_poster_atx_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        char args[2048] = "";
        size_t len = sizeof(args) - 1;
        cached = (sysctlbyname("kern.bootargs", args, &len, NULL, 0) == 0 && strstr(args, "poster_atx=1") != NULL) ? 1 : 0;
    }
    return cached;
}

static id hook_pui_defaultATX(id self, SEL _cmd) {
    (void)_cmd;
    return ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("png"));
}

static id hook_pui_defaultFormat(id self, SEL _cmd) {
    (void)_cmd;
    return ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("png"));
}

static id hook_pui_atxWithBlockSize(id self, SEL _cmd, NSUInteger bs, BOOL twiddling) {
    (void)_cmd; (void)bs; (void)twiddling;
    return ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("png"));
}

/* ---- Hook C: SplashBoard KTX/ATX -> PNG redirect (prevents ASTC format 204 black frames) ---- */

static NSInteger (*orig_xb_outputFormatForSnapshot)(id, SEL, id);
static id (*orig_xb_dataForImageWithFormat)(id, SEL, id, NSInteger);
static id (*orig_xb_configurePathForFormat)(id, SEL, NSInteger);

static NSInteger hook_xb_outputFormatForSnapshot(id self, SEL _cmd, id snapshot) {
    NSInteger fmt = orig_xb_outputFormatForSnapshot(self, _cmd, snapshot);
    if (fmt == 1 || fmt == 2) { /* 1=ktx, 2=atx -> 0=png */
        return 0;
    }
    return fmt;
}

static id hook_xb_dataForImageWithFormat(id self, SEL _cmd, id img, NSInteger fmt) {
    if (fmt == 1 || fmt == 2) {
        fmt = 0;
    }
    return orig_xb_dataForImageWithFormat(self, _cmd, img, fmt);
}

static id hook_xb_configurePathForFormat(id self, SEL _cmd, NSInteger fmt) {
    if (fmt == 1 || fmt == 2) {
        fmt = 0;
    }
    return orig_xb_configurePathForFormat(self, _cmd, fmt);
}

/* ---- Hook D: Defer NBCommandBuffer enqueue while an encoder is open ---- */

#define ANN_ENQ_SLOTS 64

struct ann_cb_enq_slot {
    void *cb;
    int32_t open_enc;
    uint8_t pending_enq;
    uint8_t retained;
};

struct ann_enc_owner_slot {
    void *enc;
    void *cb;
};

static os_unfair_lock ann_enq_lock = OS_UNFAIR_LOCK_INIT;
static struct ann_cb_enq_slot ann_cb_slots[ANN_ENQ_SLOTS];
static struct ann_enc_owner_slot ann_enc_slots[ANN_ENQ_SLOTS];
static void ann_track_encoder_open(id cb, id enc) {
    if (!cb || !enc) return;
    void *cbp = (__bridge void *)cb;
    void *encp = (__bridge void *)enc;
    os_unfair_lock_lock(&ann_enq_lock);
    int free_enc = -1;
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_enc_slots[i].enc == encp) {
            os_unfair_lock_unlock(&ann_enq_lock);
            return;
        }
        if (free_enc < 0 && ann_enc_slots[i].enc == NULL) {
            free_enc = i;
        }
    }
    int cb_idx = -1, free_cb = -1;
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_cb_slots[i].cb == cbp) {
            cb_idx = i;
            break;
        }
        if (free_cb < 0 && ann_cb_slots[i].cb == NULL) {
            free_cb = i;
        }
    }
    if (free_enc >= 0) {
        if (cb_idx < 0 && free_cb >= 0) {
            cb_idx = free_cb;
            ann_cb_slots[cb_idx].cb = cbp;
            ann_cb_slots[cb_idx].open_enc = 0;
            ann_cb_slots[cb_idx].pending_enq = 0;
            ann_cb_slots[cb_idx].retained = 0;
        }
        if (cb_idx >= 0) {
            ann_enc_slots[free_enc].enc = encp;
            ann_enc_slots[free_enc].cb = cbp;
            ann_cb_slots[cb_idx].open_enc++;
        }
    }
    os_unfair_lock_unlock(&ann_enq_lock);
}

static id ann_track_encoder_close(id enc) {
    if (!enc) return nil;
    void *encp = (__bridge void *)enc;
    id cb_to_enq = nil;
    os_unfair_lock_lock(&ann_enq_lock);
    void *cbp = NULL;
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_enc_slots[i].enc == encp) {
            cbp = ann_enc_slots[i].cb;
            ann_enc_slots[i].enc = NULL;
            ann_enc_slots[i].cb = NULL;
            break;
        }
    }
    if (cbp != NULL) {
        for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
            if (ann_cb_slots[i].cb == cbp) {
                if (ann_cb_slots[i].open_enc > 0) {
                    ann_cb_slots[i].open_enc--;
                }
                if (ann_cb_slots[i].open_enc == 0) {
                    if (ann_cb_slots[i].pending_enq) {
                        if (ann_cb_slots[i].retained) {
                            cb_to_enq = CFBridgingRelease(cbp);
                        } else {
                            cb_to_enq = (__bridge id)cbp;
                        }
                    } else if (ann_cb_slots[i].retained) {
                        CFRelease(cbp);
                    }
                    ann_cb_slots[i].cb = NULL;
                    ann_cb_slots[i].open_enc = 0;
                    ann_cb_slots[i].pending_enq = 0;
                    ann_cb_slots[i].retained = 0;
                }
                break;
            }
        }
    }
    os_unfair_lock_unlock(&ann_enq_lock);
    return cb_to_enq;
}

static bool ann_cb_should_defer_enqueue(id cb) {
    if (!cb) return false;
    void *cbp = (__bridge void *)cb;
    bool defer = false;
    os_unfair_lock_lock(&ann_enq_lock);
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_cb_slots[i].cb == cbp && ann_cb_slots[i].open_enc > 0) {
            if (!ann_cb_slots[i].pending_enq) {
                ann_cb_slots[i].pending_enq = 1;
                CFRetain((__bridge CFTypeRef)cb);
                ann_cb_slots[i].retained = 1;
            }
            defer = true;
            break;
        }
    }
    os_unfair_lock_unlock(&ann_enq_lock);
    return defer;
}

static bool ann_cb_is_pending_enqueue(id cb) {
    if (!cb) return false;
    void *cbp = (__bridge void *)cb;
    bool pending = false;
    os_unfair_lock_lock(&ann_enq_lock);
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_cb_slots[i].cb == cbp) {
            pending = (ann_cb_slots[i].pending_enq != 0);
            break;
        }
    }
    os_unfair_lock_unlock(&ann_enq_lock);
    return pending;
}

static bool ann_cb_take_on_commit(id cb) {
    if (!cb) return false;
    void *cbp = (__bridge void *)cb;
    bool do_enq = false;
    bool need_release = false;
    os_unfair_lock_lock(&ann_enq_lock);
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_enc_slots[i].cb == cbp) {
            ann_enc_slots[i].enc = NULL;
            ann_enc_slots[i].cb = NULL;
        }
    }
    for (int i = 0; i < ANN_ENQ_SLOTS; i++) {
        if (ann_cb_slots[i].cb == cbp) {
            if (ann_cb_slots[i].pending_enq && ann_cb_slots[i].open_enc == 0) {
                do_enq = true;
            }
            need_release = (ann_cb_slots[i].retained != 0);
            ann_cb_slots[i].cb = NULL;
            ann_cb_slots[i].open_enc = 0;
            ann_cb_slots[i].pending_enq = 0;
            ann_cb_slots[i].retained = 0;
            break;
        }
    }
    os_unfair_lock_unlock(&ann_enq_lock);
    if (need_release) {
        CFRelease(cbp);
    }
    return do_enq;
}

typedef id (*ann_cb_enc_noarg_fn)(id, SEL);
typedef id (*ann_cb_enc_uint_fn)(id, SEL, NSUInteger);
typedef void (*ann_cb_void_fn)(id, SEL);
typedef MTLCommandBufferStatus (*ann_cb_status_fn)(id, SEL);

static ann_cb_enc_noarg_fn orig_nb_blitEnc = NULL;
static ann_cb_enc_desc_fn orig_nb_blitEncDesc = NULL;
static ann_cb_enc_noarg_fn orig_nb_computeEnc = NULL;
static ann_cb_enc_uint_fn orig_nb_computeEncType = NULL;
static ann_cb_enc_desc_fn orig_nb_computeEncDesc = NULL;
static ann_cb_enc_desc_fn orig_nb_parallelEnc = NULL;
static ann_cb_void_fn orig_nb_enqueue = NULL;
static ann_cb_status_fn orig_nb_status = NULL;
static ann_cb_void_fn orig_nb_commit = NULL;
static ann_cb_void_fn orig_nb_finish = NULL;
static ann_cb_void_fn orig_nb_fireEarly = NULL;
static ann_cb_void_fn orig_nb_endEncoding = NULL;
static ann_cb_void_fn orig_nb_def_endEncoding = NULL;
static ann_cb_void_fn orig_nb_par_endEncoding = NULL;

static id hook_nb_renderEnc(id self, SEL _cmd, id desc) {
    ann_cb_note_render_pass(self, desc);
    id enc = orig_nb_renderEnc(self, _cmd, desc);
    ann_track_encoder_open(self, enc);
    return enc;
}
static id hook_nb_blitEnc(id self, SEL _cmd) {
    id enc = orig_nb_blitEnc(self, _cmd);
    ann_track_encoder_open(self, enc);
    return enc;
}
static id hook_nb_blitEncDesc(id self, SEL _cmd, id desc) {
    id enc = orig_nb_blitEncDesc(self, _cmd, desc);
    ann_track_encoder_open(self, enc);
    return enc;
}
static id hook_nb_computeEnc(id self, SEL _cmd) {
    id enc = orig_nb_computeEnc(self, _cmd);
    ann_track_encoder_open(self, enc);
    return enc;
}
static id hook_nb_computeEncType(id self, SEL _cmd, NSUInteger dtype) {
    id enc = orig_nb_computeEncType(self, _cmd, dtype);
    ann_track_encoder_open(self, enc);
    return enc;
}
static id hook_nb_computeEncDesc(id self, SEL _cmd, id desc) {
    id enc = orig_nb_computeEncDesc(self, _cmd, desc);
    ann_track_encoder_open(self, enc);
    return enc;
}
static id hook_nb_parallelEnc(id self, SEL _cmd, id desc) {
    ann_cb_note_render_pass(self, desc);
    id enc = orig_nb_parallelEnc(self, _cmd, desc);
    ann_track_encoder_open(self, enc);
    return enc;
}
static void hook_nb_enqueue(id self, SEL _cmd) {
    if (ann_cb_should_defer_enqueue(self)) {
        return;
    }
    if (orig_nb_enqueue) orig_nb_enqueue(self, _cmd);
}
static MTLCommandBufferStatus hook_nb_status(id self, SEL _cmd) {
    MTLCommandBufferStatus st = orig_nb_status(self, _cmd);
    if (st == MTLCommandBufferStatusNotEnqueued && ann_cb_is_pending_enqueue(self)) {
        return MTLCommandBufferStatusEnqueued;
    }
    return st;
}
static void hook_nb_commit(id self, SEL _cmd) {
    bool do_enq = ann_cb_take_on_commit(self);
    if (do_enq && orig_nb_enqueue) {
        orig_nb_enqueue(self, sel_registerName("enqueue"));
    }
    NSMutableSet *gpuSet = nil;
    os_unfair_lock_lock(&ann_turned_lock);
    gpuSet = objc_getAssociatedObject(self, &kAnnTurnedSetKey);
    if (gpuSet != nil) {
        objc_setAssociatedObject(self, &kAnnTurnedSetKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    os_unfair_lock_unlock(&ann_turned_lock);
    if (gpuSet != nil && gpuSet.count > 0) {
        const int flip = ann_turn_flip();
        for (id t in gpuSet) {
            AnnTurnedSurfBox *box = objc_getAssociatedObject(t, &kAnnTurnedSurfKey);
            if (box != nil && box.surfTex != nil && box.rps != nil) {
                unsigned effTurn = box.turn;
                if (flip && effTurn != 2) effTurn = 4 - effTurn;
                ann_gpu_rotate_pass(self, (id<MTLTexture>)t, box.surfTex, effTurn, box.rps);
                const uint64_t n = atomic_fetch_add(&ann_turned_gpu_out, 1) + 1;
                if (n % 600 == 0) {
                    ann_console_log("annibale-metal-compat[%s]: gpu-rot out %llu frames (%lux%lu)\n",
                                    getprogname() ?: "?", (unsigned long long)n,
                                    (unsigned long)((id<MTLTexture>)t).width,
                                    (unsigned long)((id<MTLTexture>)t).height);
                }
            }
        }
    }
    if (orig_nb_commit) orig_nb_commit(self, _cmd);
}
static void hook_nb_fireEarly(id self, SEL _cmd) {
    bool hasCpuTurned = false;
    os_unfair_lock_lock(&ann_turned_lock);
    NSMutableSet *set = objc_getAssociatedObject(self, &kAnnTurnedCpuSetKey);
    hasCpuTurned = (set != nil && set.count > 0);
    os_unfair_lock_unlock(&ann_turned_lock);
    if (hasCpuTurned) return;
    if (orig_nb_fireEarly) orig_nb_fireEarly(self, _cmd);
}
static void hook_nb_finish(id self, SEL _cmd) {
    NSMutableSet *set = nil;
    os_unfair_lock_lock(&ann_turned_lock);
    set = objc_getAssociatedObject(self, &kAnnTurnedCpuSetKey);
    if (set != nil) {
        objc_setAssociatedObject(self, &kAnnTurnedCpuSetKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    os_unfair_lock_unlock(&ann_turned_lock);
    if (set != nil && set.count > 0) {
        BOOL failed = NO;
        SEL sFail = sel_registerName("failedLocally");
        if ([self respondsToSelector:sFail]) {
            failed = ((BOOL (*)(id, SEL))objc_msgSend)(self, sFail);
        }
        if (!failed) {
            for (id t in set) {
                AnnTurnedSurfBox *box = objc_getAssociatedObject(t, &kAnnTurnedSurfKey);
                if (box != nil && box.surface != NULL) {
                    ann_turn_copy((id<MTLTexture>)t, box.surface, box.turn, true);
                }
            }
        }
    }
    if (orig_nb_finish) orig_nb_finish(self, _cmd);
}
static void ann_finish_end_encoding(id self, SEL _cmd, ann_cb_void_fn orig_fn) {
    if (orig_fn) orig_fn(self, _cmd);
    id cb_to_enq = ann_track_encoder_close(self);
    if (cb_to_enq != nil && orig_nb_enqueue) {
        orig_nb_enqueue(cb_to_enq, sel_registerName("enqueue"));
    }
}
static void hook_nb_endEncoding(id self, SEL _cmd) {
    ann_finish_end_encoding(self, _cmd, orig_nb_endEncoding);
}
static void hook_nb_def_endEncoding(id self, SEL _cmd) {
    ann_finish_end_encoding(self, _cmd, orig_nb_def_endEncoding);
}
static void hook_nb_par_endEncoding(id self, SEL _cmd) {
    ann_finish_end_encoding(self, _cmd, orig_nb_par_endEncoding);
}

static os_unfair_lock ann_late_lock = OS_UNFAIR_LOCK_INIT;
static int ann_blit_hooked = 0;
static int ann_nb_cb_hooked = 0;
static int ann_nb_enc_hooked = 0;
static int ann_pui_hooked = 0;
static int ann_xb_hooked = 0;
static int ann_nb_lib_hooked = 0;
static int ann_nb_tex_hooked = 0;
static int ann_nbheap_hooked = 0;
static int ann_nbbuf_hooked = 0;
static int ann_nbtex_view_hooked = 0;

static int ann_hook_device_class_locked(Class devCls, const char **hooked_name) {
    if (devCls == Nil) return 0;
    struct { SEL s; IMP mtl_h; IMP nb_h; IMP *orig_out; } specs[] = {
        { sel_registerName("newLibraryWithFile:error:"), (IMP)hook_newLibFile, (IMP)hook_nb_newLibFile, (IMP *)&orig_nb_newLibFile },
        { sel_registerName("newLibraryWithURL:error:"), (IMP)hook_newLibURL, (IMP)hook_nb_newLibURL, (IMP *)&orig_nb_newLibURL },
        { sel_registerName("newLibraryWithData:error:"), (IMP)hook_newLibData, (IMP)hook_nb_newLibData, (IMP *)&orig_nb_newLibData },
        { sel_registerName("newDefaultLibraryWithBundle:error:"), (IMP)hook_newLibBundle, (IMP)hook_nb_newLibBundle, (IMP *)&orig_nb_newLibBundle },
    };
    int saw = 0;
    int installed = 0;
    for (unsigned i = 0; i < sizeof(specs) / sizeof(specs[0]); i++) {
        Method m = class_getInstanceMethod(devCls, specs[i].s);
        if (m) {
            saw = 1;
            IMP cur = method_getImplementation(m);
            if (cur != specs[i].mtl_h && cur != specs[i].nb_h) {
                *specs[i].orig_out = method_setImplementation(m, specs[i].nb_h);
                installed++;
            }
        }
    }
    if (!ann_nb_tex_hooked) {
        Method mt1 = class_getInstanceMethod(devCls, sel_registerName("newTextureWithDescriptor:"));
        if (mt1 && method_getImplementation(mt1) != (IMP)hook_nb_newTex) {
            orig_nb_newTex = (ann_new_tex_desc_fn)method_setImplementation(mt1, (IMP)hook_nb_newTex); installed++;
        }
        Method mt2 = class_getInstanceMethod(devCls, sel_registerName("newTextureWithDescriptor:iosurface:plane:"));
        if (mt2 && method_getImplementation(mt2) != (IMP)hook_nb_newTexSurf) {
            orig_nb_newTexSurf = (ann_new_tex_surf_fn)method_setImplementation(mt2, (IMP)hook_nb_newTexSurf); installed++;
        }
        Method mt3 = class_getInstanceMethod(devCls, sel_registerName("heapTextureSizeAndAlignWithDescriptor:"));
        if (mt3 && method_getImplementation(mt3) != (IMP)hook_nb_heapTexSize) {
            orig_nb_heapTexSize = (ann_heap_tex_size_fn)method_setImplementation(mt3, (IMP)hook_nb_heapTexSize); installed++;
        }
        Method mr1 = class_getInstanceMethod(devCls, sel_registerName("newRenderPipelineStateWithDescriptor:options:reflection:error:"));
        if (mr1 && method_getImplementation(mr1) != (IMP)hook_nb_newRPSOptRefl) {
            orig_nb_newRPSOptRefl = (ann_new_rps_opt_refl_fn)method_setImplementation(mr1, (IMP)hook_nb_newRPSOptRefl); installed++;
        }
        Method mc1 = class_getInstanceMethod(devCls, sel_registerName("newRenderPipelineStateWithDescriptor:options:completionHandler:"));
        if (mc1 && method_getImplementation(mc1) != (IMP)hook_nb_newRPSOptCH) {
            orig_nb_newRPSOptCH = (ann_new_rps_opt_ch_fn)method_setImplementation(mc1, (IMP)hook_nb_newRPSOptCH); installed++;
        }
        if (mt1 || mr1) ann_nb_tex_hooked = 1;
    }
    if (saw) {
        ann_nb_lib_hooked = 1;
        if (hooked_name) *hooked_name = class_getName(devCls);
    }
    return installed;
}

static void ann_try_install_late_hooks(void) {
    int xb_newly_installed = 0;
    int nb_lib_newly_installed = 0;
    int cb_turned_mask = 0;
    int rot_enc_mask = 0;
    int rot_enc_newly = 0;
    const char *nb_hooked_name = NULL;
    os_unfair_lock_lock(&ann_late_lock);
    if (!ann_nb_lib_hooked) {
        Class nbCls = objc_getClass("NativeBridgeMetalDevice");
        if (nbCls == Nil) nbCls = objc_getClass("NBDevice");
        nb_lib_newly_installed = ann_hook_device_class_locked(nbCls, &nb_hooked_name);
    }
    if (!ann_nbheap_hooked) {
        Class hCls = objc_getClass("NBHeap");
        if (hCls != Nil) {
            Method mh1 = class_getInstanceMethod(hCls, sel_registerName("newTextureWithDescriptor:"));
            if (mh1 && method_getImplementation(mh1) != (IMP)hook_nbheap_newTex) {
                orig_nbheap_newTex = (ann_new_tex_desc_fn)method_setImplementation(mh1, (IMP)hook_nbheap_newTex);
            }
            Method mh2 = class_getInstanceMethod(hCls, sel_registerName("newTextureWithDescriptor:offset:"));
            if (mh2 && method_getImplementation(mh2) != (IMP)hook_nbheap_newTexOff) {
                orig_nbheap_newTexOff = (ann_new_tex_heap_off_fn)method_setImplementation(mh2, (IMP)hook_nbheap_newTexOff);
            }
            if (mh1 || mh2) ann_nbheap_hooked = 1;
        }
    }
    if (!ann_nbbuf_hooked) {
        Class bCls = objc_getClass("NBBuffer");
        if (bCls != Nil) {
            Method mb1 = class_getInstanceMethod(bCls, sel_registerName("newTextureWithDescriptor:offset:bytesPerRow:"));
            if (mb1 && method_getImplementation(mb1) != (IMP)hook_nbbuf_newTex) {
                orig_nbbuf_newTex = (ann_new_tex_buf_fn)method_setImplementation(mb1, (IMP)hook_nbbuf_newTex);
            }
            if (mb1) ann_nbbuf_hooked = 1;
        }
    }
    if (!ann_nbtex_view_hooked) {
        Class tCls = objc_getClass("NBTexture");
        if (tCls != Nil) {
            Method mv1 = class_getInstanceMethod(tCls, sel_registerName("newTextureViewWithPixelFormat:"));
            if (mv1 && method_getImplementation(mv1) != (IMP)hook_nbtex_view1) {
                orig_nbtex_view1 = (ann_new_tex_view1_fn)method_setImplementation(mv1, (IMP)hook_nbtex_view1);
            }
            Method mv2 = class_getInstanceMethod(tCls, sel_registerName("newTextureViewWithPixelFormat:textureType:levels:slices:"));
            if (mv2 && method_getImplementation(mv2) != (IMP)hook_nbtex_view2) {
                orig_nbtex_view2 = (ann_new_tex_view2_fn)method_setImplementation(mv2, (IMP)hook_nbtex_view2);
            }
            Method mv3 = class_getInstanceMethod(tCls, sel_registerName("newTextureViewWithPixelFormat:textureType:levels:slices:swizzle:"));
            if (mv3 && method_getImplementation(mv3) != (IMP)hook_nbtex_view3) {
                orig_nbtex_view3 = (ann_new_tex_view3_fn)method_setImplementation(mv3, (IMP)hook_nbtex_view3);
            }
            if (mv1 || mv2 || mv3) ann_nbtex_view_hooked = 1;
        }
    }
    if (!ann_blit_hooked) {
        Class blitCls = objc_getClass("NBBlitEncoder");
        if (blitCls != Nil) {
            Method mOpt = class_getInstanceMethod(
                blitCls,
                sel_registerName("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:options:"));
            Method mPlain = class_getInstanceMethod(
                blitCls,
                sel_registerName("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:"));
            if (mOpt) {
                orig_copyBufToTexOpt = (ann_copy_buf_opt_fn)method_setImplementation(mOpt, (IMP)hook_copyBufToTexOpt);
            }
            if (mPlain) {
                orig_copyBufToTex = (ann_copy_buf_fn)method_setImplementation(mPlain, (IMP)hook_copyBufToTex);
            }
            if (mOpt || mPlain) {
                ann_blit_hooked = 1;
            }
        }
    }
    if (!ann_pui_hooked) {
        if (ann_poster_atx_enabled()) {
            ann_pui_hooked = 1;
        } else {
            Class puiCls = objc_getClass("PUIImageOnDiskFormat");
            if (puiCls != Nil && class_getClassMethod(puiCls, sel_registerName("png")) != NULL) {
                int pcnt = 0;
                Method mFmt = class_getClassMethod(puiCls, sel_registerName("defaultFormat"));
                Method mDef = class_getClassMethod(puiCls, sel_registerName("defaultATX"));
                Method mBlk = class_getClassMethod(puiCls, sel_registerName("atxWithBlockSize:twiddling:"));
                if (mFmt) {
                    const char *t = method_getTypeEncoding(mFmt);
                    if (t && t[0] == '@') {
                        (void)method_setImplementation(mFmt, (IMP)hook_pui_defaultFormat);
                        pcnt++;
                    }
                }
                if (mDef) { (void)method_setImplementation(mDef, (IMP)hook_pui_defaultATX); pcnt++; }
                if (mBlk) { (void)method_setImplementation(mBlk, (IMP)hook_pui_atxWithBlockSize); pcnt++; }
                if (pcnt > 0) {
                    ann_pui_hooked = 1;
                    const char *prog = getprogname();
                    if (prog && (strcmp(prog, "PosterBoard") == 0 || strcmp(prog, "SpringBoard") == 0 || strcmp(prog, "CollectionsPoster") == 0)) {
                        ann_console_log("annibale-metal-compat[%s]: PUIImageOnDiskFormat PNG hooks (%d)\n", prog, pcnt);
                    }
                }
            }
        }
    }
    if (!ann_xb_hooked) {
        Class xbSnapCls = objc_getClass("XBApplicationSnapshot");
        Class xbManCls = objc_getClass("XBApplicationSnapshotManifestImpl");
        if (xbSnapCls != Nil || xbManCls != Nil) {
            int cnt = 0;
            if (xbManCls != Nil) {
                Method mOut = class_getClassMethod(xbManCls, sel_registerName("_outputFormatForSnapshot:"));
                if (mOut) {
                    orig_xb_outputFormatForSnapshot = (NSInteger (*)(id, SEL, id))method_setImplementation(
                        mOut, (IMP)hook_xb_outputFormatForSnapshot);
                    cnt++;
                }
            }
            if (xbSnapCls != Nil) {
                Method mData = class_getClassMethod(xbSnapCls, sel_registerName("dataForImage:withFormat:"));
                if (mData) {
                    orig_xb_dataForImageWithFormat = (id (*)(id, SEL, id, NSInteger))method_setImplementation(
                        mData, (IMP)hook_xb_dataForImageWithFormat);
                    cnt++;
                }
                Method mPath = class_getInstanceMethod(
                    xbSnapCls, sel_registerName("_configureDefaultPathWithinGroupForFormat:"));
                if (mPath) {
                    orig_xb_configurePathForFormat = (id (*)(id, SEL, NSInteger))method_setImplementation(
                        mPath, (IMP)hook_xb_configurePathForFormat);
                    cnt++;
                }
            }
            if (cnt > 0) {
                ann_xb_hooked = 1;
                xb_newly_installed = cnt;
            }
        }
    }
    if (!ann_nb_cb_hooked) {
        Class cbCls = objc_getClass("NBCommandBuffer");
        if (cbCls != Nil) {
            int ccnt = 0;
            Method m;
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("renderCommandEncoderWithDescriptor:"))) && method_getImplementation(m) != (IMP)hook_nb_renderEnc) {
                orig_nb_renderEnc = (ann_cb_enc_desc_fn)method_setImplementation(m, (IMP)hook_nb_renderEnc); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("blitCommandEncoder"))) && method_getImplementation(m) != (IMP)hook_nb_blitEnc) {
                orig_nb_blitEnc = (ann_cb_enc_noarg_fn)method_setImplementation(m, (IMP)hook_nb_blitEnc); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("blitCommandEncoderWithDescriptor:"))) && method_getImplementation(m) != (IMP)hook_nb_blitEncDesc) {
                orig_nb_blitEncDesc = (ann_cb_enc_desc_fn)method_setImplementation(m, (IMP)hook_nb_blitEncDesc); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("computeCommandEncoder"))) && method_getImplementation(m) != (IMP)hook_nb_computeEnc) {
                orig_nb_computeEnc = (ann_cb_enc_noarg_fn)method_setImplementation(m, (IMP)hook_nb_computeEnc); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("computeCommandEncoderWithDispatchType:"))) && method_getImplementation(m) != (IMP)hook_nb_computeEncType) {
                orig_nb_computeEncType = (ann_cb_enc_uint_fn)method_setImplementation(m, (IMP)hook_nb_computeEncType); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("computeCommandEncoderWithDescriptor:"))) && method_getImplementation(m) != (IMP)hook_nb_computeEncDesc) {
                orig_nb_computeEncDesc = (ann_cb_enc_desc_fn)method_setImplementation(m, (IMP)hook_nb_computeEncDesc); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("parallelRenderCommandEncoderWithDescriptor:"))) && method_getImplementation(m) != (IMP)hook_nb_parallelEnc) {
                orig_nb_parallelEnc = (ann_cb_enc_desc_fn)method_setImplementation(m, (IMP)hook_nb_parallelEnc); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("enqueue"))) && method_getImplementation(m) != (IMP)hook_nb_enqueue) {
                orig_nb_enqueue = (ann_cb_void_fn)method_setImplementation(m, (IMP)hook_nb_enqueue); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("status"))) && method_getImplementation(m) != (IMP)hook_nb_status) {
                orig_nb_status = (ann_cb_status_fn)method_setImplementation(m, (IMP)hook_nb_status); ccnt++;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("commit"))) && method_getImplementation(m) != (IMP)hook_nb_commit) {
                orig_nb_commit = (ann_cb_void_fn)method_setImplementation(m, (IMP)hook_nb_commit); ccnt++;
            }
            int turned_mask = 0;
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("finish"))) && method_getImplementation(m) != (IMP)hook_nb_finish) {
                orig_nb_finish = (ann_cb_void_fn)method_setImplementation(m, (IMP)hook_nb_finish); ccnt++; turned_mask |= 1;
            }
            if ((m = class_getInstanceMethod(cbCls, sel_registerName("fireEarly"))) && method_getImplementation(m) != (IMP)hook_nb_fireEarly) {
                orig_nb_fireEarly = (ann_cb_void_fn)method_setImplementation(m, (IMP)hook_nb_fireEarly); ccnt++; turned_mask |= 2;
            }
            if (ccnt > 0) {
                ann_nb_cb_hooked = 1;
                cb_turned_mask = turned_mask;
            }
        }
    }
    if (!ann_nb_enc_hooked) {
        Class encCls = objc_getClass("NBEncoder");
        if (encCls != Nil) {
            SEL sEnd = sel_registerName("endEncoding");
            Method mBase = class_getInstanceMethod(encCls, sEnd);
            IMP baseImp = mBase ? method_getImplementation(mBase) : NULL;
            if (mBase && baseImp != (IMP)hook_nb_endEncoding) {
                orig_nb_endEncoding = (ann_cb_void_fn)method_setImplementation(mBase, (IMP)hook_nb_endEncoding);
            }
            Class defCls = objc_getClass("NBDeferredRenderEncoder");
            if (defCls != Nil) {
                Method mDef = class_getInstanceMethod(defCls, sEnd);
                IMP defImp = mDef ? method_getImplementation(mDef) : NULL;
                if (mDef && defImp != baseImp && defImp != (IMP)hook_nb_endEncoding && defImp != (IMP)hook_nb_def_endEncoding) {
                    orig_nb_def_endEncoding = (ann_cb_void_fn)method_setImplementation(mDef, (IMP)hook_nb_def_endEncoding);
                }
            }
            Class parCls = objc_getClass("NBParallelRenderEncoder");
            if (parCls != Nil) {
                Method mPar = class_getInstanceMethod(parCls, sEnd);
                IMP parImp = mPar ? method_getImplementation(mPar) : NULL;
                if (mPar && parImp != baseImp && parImp != (IMP)hook_nb_endEncoding && parImp != (IMP)hook_nb_par_endEncoding) {
                    orig_nb_par_endEncoding = (ann_cb_void_fn)method_setImplementation(mPar, (IMP)hook_nb_par_endEncoding);
                }
            }
            if (mBase) {
                ann_nb_enc_hooked = 1;
            }
        }
    }
    if (ann_is_backboardd() && !ann_rot_enc_hooked) {
        Class nbeCls = objc_getClass("NBEncoder");
        Class nbdCls = objc_getClass("NBDeferredRenderEncoder");
        Class nbcCls = objc_getClass("NBComputeEncoder");
        if (nbeCls != Nil || nbdCls != Nil || nbcCls != Nil) {
            SEL sFT = sel_registerName("setFragmentTexture:atIndex:");
            SEL sFTs = sel_registerName("setFragmentTextures:withRange:");
            SEL sFTS = sel_registerName("setFragmentTexture:atTextureIndex:samplerState:atSamplerIndex:");
            SEL sVT = sel_registerName("setVertexTexture:atIndex:");
            SEL sCT = sel_registerName("setTexture:atIndex:");
            SEL sCTs = sel_registerName("setTextures:withRange:");
            Method m = NULL;
            IMP imp = NULL;
            if (nbeCls != Nil) {
                imp = ann_own_method_imp(nbeCls, sFT, &m);
                if (m && imp != (IMP)hook_nbe_setFragTex) { orig_nbe_setFragTex = (ann_enc_set_tex_fn)method_setImplementation(m, (IMP)hook_nbe_setFragTex); rot_enc_mask |= 0x01; }
                imp = ann_own_method_imp(nbeCls, sFTs, &m);
                if (m && imp != (IMP)hook_nbe_setFragTexs) { orig_nbe_setFragTexs = (ann_enc_set_texs_fn)method_setImplementation(m, (IMP)hook_nbe_setFragTexs); rot_enc_mask |= 0x02; }
                imp = ann_own_method_imp(nbeCls, sFTS, &m);
                if (m && imp != (IMP)hook_nbe_setFragTexSamp) { orig_nbe_setFragTexSamp = (ann_enc_set_tex_samp_fn)method_setImplementation(m, (IMP)hook_nbe_setFragTexSamp); rot_enc_mask |= 0x04; }
                imp = ann_own_method_imp(nbeCls, sVT, &m);
                if (m && imp != (IMP)hook_nbe_setVertTex) { orig_nbe_setVertTex = (ann_enc_set_tex_fn)method_setImplementation(m, (IMP)hook_nbe_setVertTex); rot_enc_mask |= 0x08; }
            }
            if (nbdCls != Nil) {
                imp = ann_own_method_imp(nbdCls, sFT, &m);
                if (m && imp != (IMP)hook_nbd_setFragTex) { orig_nbd_setFragTex = (ann_enc_set_tex_fn)method_setImplementation(m, (IMP)hook_nbd_setFragTex); rot_enc_mask |= 0x10; }
                imp = ann_own_method_imp(nbdCls, sFTs, &m);
                if (m && imp != (IMP)hook_nbd_setFragTexs) { orig_nbd_setFragTexs = (ann_enc_set_texs_fn)method_setImplementation(m, (IMP)hook_nbd_setFragTexs); rot_enc_mask |= 0x20; }
                imp = ann_own_method_imp(nbdCls, sFTS, &m);
                if (m && imp != (IMP)hook_nbd_setFragTexSamp) { orig_nbd_setFragTexSamp = (ann_enc_set_tex_samp_fn)method_setImplementation(m, (IMP)hook_nbd_setFragTexSamp); rot_enc_mask |= 0x40; }
                imp = ann_own_method_imp(nbdCls, sVT, &m);
                if (m && imp != (IMP)hook_nbd_setVertTex) { orig_nbd_setVertTex = (ann_enc_set_tex_fn)method_setImplementation(m, (IMP)hook_nbd_setVertTex); rot_enc_mask |= 0x80; }
            }
            if (nbcCls != Nil) {
                imp = ann_own_method_imp(nbcCls, sCT, &m);
                if (m && imp != (IMP)hook_nbc_setTex) { orig_nbc_setTex = (ann_enc_set_tex_fn)method_setImplementation(m, (IMP)hook_nbc_setTex); rot_enc_mask |= 0x100; }
                imp = ann_own_method_imp(nbcCls, sCTs, &m);
                if (m && imp != (IMP)hook_nbc_setTexs) { orig_nbc_setTexs = (ann_enc_set_texs_fn)method_setImplementation(m, (IMP)hook_nbc_setTexs); rot_enc_mask |= 0x200; }
            }
            if (rot_enc_mask != 0) {
                ann_rot_enc_hooked = 1;
                rot_enc_newly = 1;
            }
        }
    }
    if (ann_is_prox_ui() && !ann_hp_avp_hooked) {
        Class avpCls = objc_getClass("AVPlayer");
        if (avpCls != Nil) {
            int acnt = 0;
            Method mp = class_getInstanceMethod(avpCls, sel_registerName("play"));
            if (mp && method_getImplementation(mp) != (IMP)hook_hp_avp_play) {
                orig_hp_avp_play = (ann_hp_avp_play_fn)method_setImplementation(mp, (IMP)hook_hp_avp_play);
                acnt++;
            }
            Method mr = class_getInstanceMethod(avpCls, sel_registerName("setRate:"));
            if (mr && method_getImplementation(mr) != (IMP)hook_hp_avp_setRate) {
                orig_hp_avp_setRate = (ann_hp_avp_setrate_fn)method_setImplementation(mr, (IMP)hook_hp_avp_setRate);
                acnt++;
            }
            Class avqpCls = objc_getClass("AVQueuePlayer");
            if (avqpCls != Nil) {
                Method mi = class_getInstanceMethod(avqpCls, sel_registerName("insertItem:afterItem:"));
                if (mi && method_getImplementation(mi) != (IMP)hook_hp_avqp_insert) {
                    orig_hp_avqp_insert = (ann_hp_avqp_insert_fn)method_setImplementation(mi, (IMP)hook_hp_avqp_insert);
                    acnt++;
                }
            }
            if (acnt > 0) {
                ann_hp_avp_hooked = 1;
            }
        }
    }
    int apply_sb_grabber_root = 0;
    int sb_hg_s_mask = 0;
    int sb_hg_v_mask = 0;
    int sb_hg_v_newly = 0;
    char sb_hg_extra[256];
    sb_hg_extra[0] = '\0';
    if (ann_is_sb() && (!ann_sb_grabber_hooked || !ann_sb_hg_view_hooked)) {
        Class hgCls = objc_getClass("SBFHomeGrabberSettings");
        if (hgCls != Nil) {
            Method mOv = class_getInstanceMethod(hgCls, sel_registerName("autoHideOverride"));
            if (mOv && ann_enc_ret_is_integer(method_getTypeEncoding(mOv)) &&
                method_getImplementation(mOv) != (IMP)hook_sb_grabber_autoHideOverride) {
                (void)method_setImplementation(mOv, (IMP)hook_sb_grabber_autoHideOverride);
                sb_hg_s_mask |= 1;
            }
            Method mSetOv = class_getInstanceMethod(hgCls, sel_registerName("setAutoHideOverride:"));
            if (mSetOv && ann_enc_void_one_int_arg(method_getTypeEncoding(mSetOv)) &&
                method_getImplementation(mSetOv) != (IMP)hook_sb_grabber_setAutoHideOverride) {
                orig_sb_grabber_setAutoHideOverride = (ann_sb_grabber_set_int_fn)method_setImplementation(
                    mSetOv, (IMP)hook_sb_grabber_setAutoHideOverride);
                sb_hg_s_mask |= 2;
            }
            Method mT1 = class_getInstanceMethod(hgCls, sel_registerName("autoHideTime"));
            if (mT1 && ann_enc_ret_is_double(method_getTypeEncoding(mT1)) &&
                method_getImplementation(mT1) != (IMP)hook_sb_grabber_autoHideTime) {
                (void)method_setImplementation(mT1, (IMP)hook_sb_grabber_autoHideTime);
                sb_hg_s_mask |= 4;
            }
            Method mT2 = class_getInstanceMethod(hgCls, sel_registerName("autoHideTimeOnAppRequest"));
            if (mT2 && ann_enc_ret_is_double(method_getTypeEncoding(mT2)) &&
                method_getImplementation(mT2) != (IMP)hook_sb_grabber_autoHideTime) {
                (void)method_setImplementation(mT2, (IMP)hook_sb_grabber_autoHideTime);
                sb_hg_s_mask |= 8;
            }
            Method mRm = class_getInstanceMethod(hgCls, sel_registerName("removeViewOnHide"));
            if (mRm && ann_enc_ret_is_bool(method_getTypeEncoding(mRm)) &&
                method_getImplementation(mRm) != (IMP)hook_sb_grabber_returnNO) {
                (void)method_setImplementation(mRm, (IMP)hook_sb_grabber_returnNO);
                sb_hg_s_mask |= 16;
            }
            Method mDef = class_getInstanceMethod(hgCls, sel_registerName("setDefaultValues"));
            if (mDef && method_getImplementation(mDef) != (IMP)hook_sb_grabber_setDefaults) {
                orig_sb_grabber_setDefaults = (ann_sb_grabber_void_fn)method_setImplementation(
                    mDef, (IMP)hook_sb_grabber_setDefaults);
                sb_hg_s_mask |= 32;
            }
            if (sb_hg_s_mask != 0) {
                ann_sb_grabber_hooked = 1;
                apply_sb_grabber_root = 1;
            }
        }
    }
    if (ann_is_sb() && !ann_sb_hg_view_hooked) {
        Class hvCls = objc_getClass("SBHomeGrabberView");
        if (hvCls != Nil) {
            Method mSetAH = class_getInstanceMethod(hvCls, sel_registerName("setAutoHides:"));
            if (mSetAH && ann_enc_void_one_bool_arg(method_getTypeEncoding(mSetAH)) &&
                method_getImplementation(mSetAH) != (IMP)hook_sb_hgview_setAutoHides) {
                orig_sb_hgview_setAutoHides = (ann_sb_grabber_set_bool_fn)method_setImplementation(
                    mSetAH, (IMP)hook_sb_hgview_setAutoHides);
                sb_hg_v_mask |= 1;
            }
            Method mAH = class_getInstanceMethod(hvCls, sel_registerName("autoHides"));
            if (mAH && ann_enc_ret_is_bool(method_getTypeEncoding(mAH)) &&
                method_getImplementation(mAH) != (IMP)hook_sb_grabber_returnNO) {
                (void)method_setImplementation(mAH, (IMP)hook_sb_grabber_returnNO);
                sb_hg_v_mask |= 2;
            }
            Method mEff = class_getInstanceMethod(hvCls, sel_registerName("_autohideEffectivelyEnabled"));
            if (mEff && ann_enc_ret_is_bool(method_getTypeEncoding(mEff)) &&
                method_getImplementation(mEff) != (IMP)hook_sb_grabber_returnNO) {
                (void)method_setImplementation(mEff, (IMP)hook_sb_grabber_returnNO);
                sb_hg_v_mask |= 4;
            }
            if ((sb_hg_v_mask & 5) != 5) {
                unsigned int mc = 0;
                Method *ml = class_copyMethodList(hvCls, &mc);
                size_t pos = 0;
                for (unsigned int i = 0; i < mc && pos + 2 < sizeof(sb_hg_extra); i++) {
                    const char *sn = sel_getName(method_getName(ml[i]));
                    if (sn && (strcasestr(sn, "autohide") != NULL || strcasestr(sn, "shouldhide") != NULL ||
                               strcasestr(sn, "calculatepresence") != NULL)) {
                        int w = snprintf(sb_hg_extra + pos, sizeof(sb_hg_extra) - pos, "%s%s",
                                         pos ? "," : "", sn);
                        if (w > 0 && (size_t)w < sizeof(sb_hg_extra) - pos) pos += (size_t)w;
                    }
                }
                if (ml) free(ml);
            }
            ann_sb_hg_view_hooked = 1;
            sb_hg_v_newly = 1;
        }
    }
    int sb_cc_mask = 0;
    int sb_cc_newly = 0;
    if (ann_is_sb() && !ann_sb_cc_hooked) {
        Class ccCls = objc_getClass("SBControlCenterController");
        if (ccCls != Nil) {
            Method mW = class_getInstanceMethod(ccCls, sel_registerName("_trailingStatusBarRegionWidth"));
            if (mW && ann_enc_ret_is_double(method_getTypeEncoding(mW)) &&
                method_getImplementation(mW) != (IMP)hook_sb_cc_trailingWidth) {
                (void)method_setImplementation(mW, (IMP)hook_sb_cc_trailingWidth);
                sb_cc_mask |= 1;
            }
            Method mLoc = class_getInstanceMethod(ccCls, sel_registerName("_isLocationXWithinTrailingStatusBarRegion:regionPadding:"));
            if (mLoc && ann_enc_ret_is_bool(method_getTypeEncoding(mLoc)) &&
                method_getImplementation(mLoc) != (IMP)hook_sb_cc_isLocXInTrailing) {
                (void)method_setImplementation(mLoc, (IMP)hook_sb_cc_isLocXInTrailing);
                sb_cc_mask |= 2;
            }
            Method mRecv = class_getInstanceMethod(ccCls, sel_registerName("gestureRecognizer:shouldReceiveTouch:"));
            if (mRecv && ann_enc_ret_is_bool(method_getTypeEncoding(mRecv)) &&
                method_getImplementation(mRecv) != (IMP)hook_sb_cc_shouldReceiveTouch) {
                orig_sb_cc_should_recv = (ann_sb_cc_should_recv_fn)method_setImplementation(
                    mRecv, (IMP)hook_sb_cc_shouldReceiveTouch);
                sb_cc_mask |= 4;
            }
            if (sb_cc_mask != 0) {
                ann_sb_cc_hooked = 1;
                sb_cc_newly = 1;
            }
        }
    }
    os_unfair_lock_unlock(&ann_late_lock);
    if (sb_cc_newly) {
        ann_console_log("annibale-metal-compat[SpringBoard]: SBControlCenterController mask=0x%x\n", sb_cc_mask);
    }
    if (apply_sb_grabber_root) {
        dispatch_async(dispatch_get_main_queue(), ^{
            ann_apply_sb_grabber_root();
        });
        ann_console_log("annibale-metal-compat[SpringBoard]: SBFHomeGrabberSettings mask=0x%x\n", sb_hg_s_mask);
    }
    if (sb_hg_v_newly) {
        ann_console_log("annibale-metal-compat[SpringBoard]: SBHomeGrabberView mask=0x%x extra=[%s]\n",
                        sb_hg_v_mask, sb_hg_extra);
    }
    if (nb_lib_newly_installed > 0) {
        const char *prog = getprogname();
        if (prog && (strcmp(prog, "Aweme") == 0 || strcmp(prog, "bili-universal") == 0 ||
                     strcmp(prog, "mtlb_audit") == 0)) {
            ann_console_log("annibale-metal-compat[%s]: hooked %s (%d)\n",
                            prog, nb_hooked_name ?: "device", nb_lib_newly_installed);
        }
    }
    if (rot_enc_newly) {
        ann_console_log("annibale-metal-compat[backboardd]: rot-enc hooks installed mask=0x%x\n", rot_enc_mask);
    }
    if (cb_turned_mask != 0) {
        const char *prog = getprogname();
        if (prog && (strcmp(prog, "backboardd") == 0 || strcmp(prog, "SpringBoard") == 0)) {
            ann_console_log("annibale-metal-compat[%s]: turned-surface NBCommandBuffer hooks mask=0x%x\n",
                            prog, cb_turned_mask);
        }
    }
    if (xb_newly_installed > 0) {
        const char *prog = getprogname();
        if (prog && (strcmp(prog, "SpringBoard") == 0 || strcmp(prog, "splashboardd") == 0)) {
            ann_console_log("annibale-metal-compat[%s]: Hook C SplashBoard KTX->PNG (%d hooks)\n",
                            prog, xb_newly_installed);
        }
    }
}

static void ann_on_dyld_image_add(const struct mach_header *mh, intptr_t vmaddr_slide) {
    (void)mh; (void)vmaddr_slide;
    if (!ann_nb_lib_hooked || !ann_nb_tex_hooked || !ann_nbheap_hooked || !ann_nbbuf_hooked || !ann_nbtex_view_hooked || !ann_blit_hooked || !ann_nb_cb_hooked || !ann_nb_enc_hooked || !ann_pui_hooked || !ann_xb_hooked || (ann_is_prox_ui() && !ann_hp_avp_hooked) || (ann_is_sb() && !ann_sb_grabber_hooked) || (ann_is_backboardd() && !ann_rot_enc_hooked)) {
        ann_try_install_late_hooks();
    }
}

#define ANN_DYLD_INTERPOSE(_replacement, _replacee) \
    __attribute__((used)) static const struct { \
        const void *replacement; \
        const void *replacee; \
    } _interpose_##_replacee __attribute__((section("__AUTH_CONST,__interpose,interposing"))) = { \
        (const void *)(uintptr_t)&_replacement, \
        (const void *)(uintptr_t)&_replacee \
    };

static void ann_objc_registerClassPair(Class cls) {
    objc_registerClassPair(cls);
    const char *cname = cls ? class_getName(cls) : NULL;
    if (cname && (strcmp(cname, "NativeBridgeMetalDevice") == 0 ||
                  strcmp(cname, "NBDevice") == 0 ||
                  strcmp(cname, "NBHeap") == 0 ||
                  strcmp(cname, "NBBuffer") == 0 ||
                  strcmp(cname, "NBTexture") == 0 ||
                  strcmp(cname, "NBBlitEncoder") == 0 ||
                  strcmp(cname, "NBCommandBuffer") == 0 ||
                  strcmp(cname, "NBEncoder") == 0 ||
                  strcmp(cname, "NBDeferredRenderEncoder") == 0 ||
                  strcmp(cname, "NBParallelRenderEncoder") == 0 || strcmp(cname, "NBComputeEncoder") == 0)) {
        ann_try_install_late_hooks();
    }
}

static __attribute__((ns_returns_retained)) id ann_MTLCreateSystemDefaultDevice(void) {
    id dev = MTLCreateSystemDefaultDevice();
    if (dev != nil && !ann_nb_lib_hooked) {
        const char *cname = NULL;
        os_unfair_lock_lock(&ann_late_lock);
        int cnt = ann_hook_device_class_locked(object_getClass(dev), &cname);
        os_unfair_lock_unlock(&ann_late_lock);
        if (cnt > 0) {
            const char *prog = getprogname();
            if (prog && (strcmp(prog, "Aweme") == 0 || strcmp(prog, "bili-universal") == 0 ||
                         strcmp(prog, "mtlb_audit") == 0)) {
                ann_console_log("annibale-metal-compat[%s]: hooked %s (%d)\n",
                                prog, cname ?: "device", cnt);
            }
        }
    }
    if (!ann_nb_lib_hooked || !ann_blit_hooked) {
        ann_try_install_late_hooks();
    }
    return dev;
}

ANN_DYLD_INTERPOSE(ann_objc_registerClassPair, objc_registerClassPair)
ANN_DYLD_INTERPOSE(ann_MTLCreateSystemDefaultDevice, MTLCreateSystemDefaultDevice)

__attribute__((constructor))
static void ann_metal_compat_init(void) {
    ann_apply_caenv_bootargs();
    const char *init_prog = getprogname();
    if (init_prog && (strncmp(init_prog, "WidgetRenderer", 14) == 0 || strstr(init_prog, "Widget") != NULL)) {
        setenv("NB_SINGLE_SAMPLE", "1", 0);
    }
    if (init_prog && strcmp(init_prog, "backboardd") == 0) {
        setenv("CA_DISPLAY_EDR_HEADROOM", "1", 0);
        setenv("CA_FRAMEBUFFER_EDR_HEADROOM", "1", 0);
        setenv("CA_FP16_MIN_HEADROOM", "1e30", 0);
        setenv("CA_ALLOW_EDR_MIRRORING", "0", 0);
        setenv("CA_USE_IOMFB_EDRFACTOR", "0", 0);
    }
    setenv("MESA_SHADER_CACHE_MAX_SIZE", "1G", 0);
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
        if (m1) orig_newLibFile = (ann_newlib_file_fn)method_setImplementation(m1, (IMP)hook_newLibFile);
        Method m2 = class_getInstanceMethod(devCls, sel_registerName("newLibraryWithURL:error:"));
        if (m2) orig_newLibURL = (ann_newlib_url_fn)method_setImplementation(m2, (IMP)hook_newLibURL);
        Method m3 = class_getInstanceMethod(devCls, sel_registerName("newLibraryWithData:error:"));
        if (m3) orig_newLibData = (ann_newlib_data_fn)method_setImplementation(m3, (IMP)hook_newLibData);
        Method m4 = class_getInstanceMethod(devCls, sel_registerName("newDefaultLibraryWithBundle:error:"));
        if (m4) orig_newLibBundle = (ann_newlib_bundle_fn)method_setImplementation(m4, (IMP)hook_newLibBundle);
    }
    ann_try_install_late_hooks();
    _dyld_register_func_for_add_image(ann_on_dyld_image_add);
    const char *prog = getprogname();
    if (prog && (strcmp(prog, "backboardd") == 0 || strcmp(prog, "SpringBoard") == 0 ||
                 strcmp(prog, "Aweme") == 0 || strcmp(prog, "bili-universal") == 0 ||
                 strcmp(prog, "com.apple.WebKit.GPU") == 0 || strcmp(prog, "WidgetRenderer_Default") == 0 || strcmp(prog, "mtlb_audit") == 0)) {
        ann_console_log("annibale-metal-compat[%s]: init MESA_MAX=%s hooks=%d%d%d%d nb=%d blit=%d pui=%d\n",
                        prog, getenv("MESA_SHADER_CACHE_MAX_SIZE") ?: "",
                        orig_newLibFile != NULL, orig_newLibURL != NULL,
                        orig_newLibData != NULL, orig_newLibBundle != NULL,
                        ann_nb_lib_hooked, ann_blit_hooked, ann_pui_hooked);
    }
}
