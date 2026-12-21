/*
 * libannibale-sharing.dylib — Stage 56g/56n-2 (PKR110 / iOS 26.6.2)
 *
 * 1) Interposes _os_feature_enabled_impl in sharingd to disable:
 *      - Sharing/ni_estimator
 *      - Sharing/AirPodsProxNiAsSampleProvider
 *    PKR110 has no Apple Rose UWB hardware, so nearbyd aborts in
 *    ConstructRegulatoryTxPowerTableMap. Returning false makes
 *    SDProximityController use its pure-BLE SFProximityEstimator.
 *
 * 2) Interposes CoreUtils's CFPrefs_GetInt64 for com.apple.Sharing to
 *    relax AirPods proximity RSSI thresholds:
 *      - ppPairRSSI   -> -54 dBm (stock -42 dBm)
 *      - ppStatusRSSI -> -54 dBm (stock -42 dBm)
 *      - ppExitRSSI   -> -68 dBm
 *    PKR110 reads ~6-10 dB lower BLE RSSI than an iPhone, so relaxing
 *    these allows normal 10-20 cm lid-open popup triggering.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <os/log.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern bool _os_feature_enabled_impl(const char *domain, const char *feature);
extern int64_t CFPrefs_GetInt64(CFStringRef inDomain, CFStringRef inKey, int32_t *outErr);

static atomic_uint g_hits = 0;
static atomic_uint g_rssi_hits = 0;

static void log_line(const char *msg)
{
    os_log_error(OS_LOG_DEFAULT, "%{public}s", msg);

    int fd = open("/tmp/annibale_sharing_ff.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        size_t len = strlen(msg);
        (void)write(fd, msg, len);
        (void)write(fd, "\n", 1);
        close(fd);
    }
}

__attribute__((constructor))
static void ann_sharing_ff_init(void)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "annibale-sharing: loaded pid=%d", (int)getpid());
    log_line(buf);
}

static bool my_os_feature_enabled_impl(const char *domain, const char *feature)
{
    if (domain && feature && strcmp(domain, "Sharing") == 0 &&
        (strcmp(feature, "ni_estimator") == 0 ||
         strcmp(feature, "AirPodsProxNiAsSampleProvider") == 0)) {
        unsigned int hit = atomic_fetch_add(&g_hits, 1) + 1;
        if (hit <= 16) {
            char buf[192];
            snprintf(buf, sizeof(buf),
                     "annibale-sharing: override Sharing/%s -> false (hit %u)",
                     feature, hit);
            log_line(buf);
        }
        return false;
    }
    return _os_feature_enabled_impl(domain, feature);
}

static int64_t ann_rssi_override_for_key(CFStringRef key, const char **name_out)
{
    if (!key || CFGetTypeID(key) != CFStringGetTypeID()) return 0;
    if (CFEqual(key, CFSTR("ppPairRSSI"))) {
        if (name_out) *name_out = "ppPairRSSI";
        return -54;
    }
    if (CFEqual(key, CFSTR("ppStatusRSSI"))) {
        if (name_out) *name_out = "ppStatusRSSI";
        return -54;
    }
    if (CFEqual(key, CFSTR("ppExitRSSI"))) {
        if (name_out) *name_out = "ppExitRSSI";
        return -68;
    }
    return 0;
}

static bool ann_is_sharing_app_id(CFStringRef appID)
{
    if (appID == kCFPreferencesCurrentApplication) return true;
    if (appID && CFGetTypeID(appID) == CFStringGetTypeID() &&
        CFEqual(appID, CFSTR("com.apple.Sharing"))) {
        return true;
    }
    return false;
}

static int64_t my_CFPrefs_GetInt64(CFStringRef inDomain, CFStringRef inKey, int32_t *outErr)
{
    int32_t local_err = 0;
    int64_t orig = CFPrefs_GetInt64(inDomain, inKey, &local_err);
    if (local_err == 0 && orig != 0) {
        if (outErr) *outErr = 0;
        return orig;
    }
    if (ann_is_sharing_app_id(inDomain)) {
        const char *kname = NULL;
        int64_t val = ann_rssi_override_for_key(inKey, &kname);
        if (val != 0) {
            unsigned int hit = atomic_fetch_add(&g_rssi_hits, 1) + 1;
            if (hit <= 12) {
                char buf[192];
                snprintf(buf, sizeof(buf),
                         "annibale-sharing: override CFPrefs_GetInt64 %s -> %lld (hit %u)",
                         kname ? kname : "?", (long long)val, hit);
                log_line(buf);
            }
            if (outErr) *outErr = 0;
            return val;
        }
    }
    if (outErr) *outErr = local_err;
    return orig;
}

#define DYLD_INTERPOSE(_replacement, _replacee) \
    __attribute__((used)) static const struct { \
        const void *replacement; \
        const void *replacee; \
    } _interpose_##_replacee __attribute__((section("__AUTH_CONST,__interpose,interposing"))) = { \
        (const void *)(uintptr_t)&_replacement, \
        (const void *)(uintptr_t)&_replacee \
    };

DYLD_INTERPOSE(my_os_feature_enabled_impl, _os_feature_enabled_impl)
DYLD_INTERPOSE(my_CFPrefs_GetInt64, CFPrefs_GetInt64)
