#import <Foundation/Foundation.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

struct xnu_rt_metrics {
    uint32_t rmx_locks, rmx_mtu, rmx_hopcount;
    int32_t  rmx_expire;
    uint32_t rmx_recvpipe, rmx_sendpipe, rmx_ssthresh, rmx_rtt, rmx_rttvar, rmx_pksent, rmx_filler[4];
};
struct xnu_rt_msghdr {
    uint16_t rtm_msglen;
    uint8_t  rtm_version, rtm_type;
    uint16_t rtm_index;
    int      rtm_flags, rtm_addrs;
    pid_t    rtm_pid;
    int      rtm_seq, rtm_errno, rtm_use;
    uint32_t rtm_inits;
    struct xnu_rt_metrics rtm_rmx;
};

#define XNU_RTM_VERSION 5
#define XNU_RTM_ADD     0x1
#define XNU_RTM_DELETE  0x2
#define XNU_RTF_UP      0x1
#define XNU_RTF_GATEWAY 0x2
#define XNU_RTF_STATIC  0x800
#define XNU_RTA_DST     0x1
#define XNU_RTA_GATEWAY 0x2
#define XNU_RTA_NETMASK 0x4

typedef SCDynamicStoreRef (*p_SCDynamicStoreCreate)(CFAllocatorRef, CFStringRef, void *, void *);
typedef CFPropertyListRef (*p_SCDynamicStoreCopyValue)(SCDynamicStoreRef, CFStringRef);
typedef Boolean (*p_SCDynamicStoreSetValue)(SCDynamicStoreRef, CFStringRef, CFPropertyListRef);

static p_SCDynamicStoreCreate    fn_SCDynamicStoreCreate;
static p_SCDynamicStoreCopyValue fn_SCDynamicStoreCopyValue;
static p_SCDynamicStoreSetValue  fn_SCDynamicStoreSetValue;

static void say_line(const char *s) {
    if (s && *s) {
        sysctlbyname("kern.annibale.say", NULL, NULL, (void *)s, strlen(s));
    }
}

static BOOL pdp0_has_ipv4(void) {
    struct ifaddrs *ifap = NULL;
    BOOL found = NO;
    if (getifaddrs(&ifap) != 0 || ifap == NULL) return NO;
    for (struct ifaddrs *p = ifap; p != NULL; p = p->ifa_next) {
        if (p->ifa_name != NULL && strcmp(p->ifa_name, "pdp_ip0") == 0 &&
            p->ifa_addr != NULL && p->ifa_addr->sa_family == AF_INET) {
            const struct sockaddr_in *sin = (const struct sockaddr_in *)(const void *)p->ifa_addr;
            if (sin->sin_addr.s_addr != 0) { found = YES; break; }
        }
    }
    freeifaddrs(ifap);
    return found;
}

static int run_ifconfig(const char *ip, const char *gw) {
    char *const argv[] = {
        "/sbin/ifconfig", "pdp_ip0", "inet", (char *)(uintptr_t)ip, (char *)(uintptr_t)gw,
        "netmask", "255.255.255.0", "up", NULL
    };
    pid_t pid = 0;
    int rc = posix_spawn(&pid, "/sbin/ifconfig", NULL, NULL, argv, environ);
    if (rc != 0) {
        return -rc;
    }
    int status = 0;
    (void)waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int ensure_default_route_if_missing(const char *gw_str, int *added_out) {
    if (added_out) *added_out = 0;
    struct in_addr gw_addr;
    if (inet_aton(gw_str, &gw_addr) == 0) {
        return -1;
    }
    int s = socket(PF_ROUTE, SOCK_RAW, AF_INET);
    if (s < 0) {
        return -1;
    }
    struct {
        struct xnu_rt_msghdr hdr;
        struct sockaddr_in dst, gw, mask;
    } msg;
    memset(&msg, 0, sizeof(msg));
    msg.hdr.rtm_msglen = sizeof(msg);
    msg.hdr.rtm_version = XNU_RTM_VERSION;
    msg.hdr.rtm_type = XNU_RTM_ADD;
    msg.hdr.rtm_flags = XNU_RTF_UP | XNU_RTF_GATEWAY | XNU_RTF_STATIC;
    msg.hdr.rtm_addrs = XNU_RTA_DST | XNU_RTA_GATEWAY | XNU_RTA_NETMASK;
    msg.hdr.rtm_pid = getpid();
    msg.hdr.rtm_seq = 1;
    msg.dst.sin_len = sizeof(msg.dst); msg.dst.sin_family = AF_INET;
    msg.gw.sin_len  = sizeof(msg.gw);  msg.gw.sin_family  = AF_INET; msg.gw.sin_addr = gw_addr;
    msg.mask.sin_len = sizeof(msg.mask); msg.mask.sin_family = AF_INET;
    ssize_t w = write(s, &msg, sizeof(msg));
    int err = (w < 0) ? errno : 0;
    close(s);
    if (w >= 0) {
        if (added_out) *added_out = 1;
        return 0;
    }
    return (err == EEXIST) ? 0 : -1;
}

static int add_default_route(const char *gw_str) {
    int added = 0;
    return ensure_default_route_if_missing(gw_str, &added);
}

static BOOL is_pdp_primary_or_empty(SCDynamicStoreRef store) {
    CFPropertyListRef cur = fn_SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv4"));
    if (!cur) {
        return YES;
    }
    BOOL ok = NO;
    if (CFGetTypeID(cur) == CFDictionaryGetTypeID()) {
        NSString *prim = [(__bridge NSDictionary *)cur objectForKey:@"PrimaryInterface"];
        if (!prim || [prim isEqualToString:@"pdp_ip0"]) {
            ok = YES;
        }
    }
    CFRelease(cur);
    return ok;
}

static int run_readonly_test(void) {
    @autoreleasepool {
        void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_NOW);
        fn_SCDynamicStoreCreate    = (p_SCDynamicStoreCreate)dlsym(sc, "SCDynamicStoreCreate");
        fn_SCDynamicStoreCopyValue = (p_SCDynamicStoreCopyValue)dlsym(sc, "SCDynamicStoreCopyValue");
        if (fn_SCDynamicStoreCreate && fn_SCDynamicStoreCopyValue) {
            SCDynamicStoreRef store = fn_SCDynamicStoreCreate(NULL, CFSTR("cell26-test"), NULL, NULL);
            if (store) {
                CFPropertyListRef g4 = fn_SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv4"));
                CFPropertyListRef gd = fn_SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/DNS"));
                printf("SC Global/IPv4 = %s\n", g4 ? [[[NSString stringWithFormat:@"%@", (__bridge id)g4] stringByReplacingOccurrencesOfString:@"\n" withString:@" "] UTF8String] : "(null)");
                printf("SC Global/DNS  = %s\n", gd ? [[[NSString stringWithFormat:@"%@", (__bridge id)gd] stringByReplacingOccurrencesOfString:@"\n" withString:@" "] UTF8String] : "(null)");
                if (g4) CFRelease(g4);
                if (gd) CFRelease(gd);
                CFRelease(store);
            }
        }

        struct addrinfo hints = { 0 }, *res = NULL;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        int gai = getaddrinfo("captive.apple.com", "80", &hints, &res);
        if (gai == 0 && res != NULL) {
            struct sockaddr_in *sin = (struct sockaddr_in *)res->ai_addr;
            printf("getaddrinfo(captive.apple.com) -> %s\n", inet_ntoa(sin->sin_addr));
            freeaddrinfo(res);
        } else {
            printf("getaddrinfo(captive.apple.com) failed gai=%d (%s)\n", gai, gai_strerror(gai));
        }

        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = 8.0;
        cfg.timeoutIntervalForResource = 8.0;
        NSURLSession *sess = [NSURLSession sessionWithConfiguration:cfg];
        NSURL *url = [NSURL URLWithString:@"https://captive.apple.com/hotspot-detect.html"];
        [[sess dataTaskWithURL:url completionHandler:^(NSData *data, NSURLResponse *resp, NSError *err) {
            NSInteger code = [resp isKindOfClass:[NSHTTPURLResponse class]] ? ((NSHTTPURLResponse *)resp).statusCode : -1;
            if (err != nil) {
                printf("NSURLSession status=%ld err=%s\n", (long)code, [err.localizedDescription UTF8String]);
            } else {
                NSString *body = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] ?: @"<non-utf8>";
                if (body.length > 120) body = [body substringToIndex:120];
                body = [body stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
                printf("NSURLSession status=%ld len=%lu body=%s\n", (long)code, (unsigned long)data.length, [body UTF8String]);
            }
            dispatch_semaphore_signal(sem);
        }] resume];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC));
    }
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && strcmp(argv[1], "--test") == 0) {
        return run_readonly_test();
    }

    void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_NOW);
    fn_SCDynamicStoreCreate    = (p_SCDynamicStoreCreate)dlsym(sc, "SCDynamicStoreCreate");
    fn_SCDynamicStoreCopyValue = (p_SCDynamicStoreCopyValue)dlsym(sc, "SCDynamicStoreCopyValue");
    fn_SCDynamicStoreSetValue  = (p_SCDynamicStoreSetValue)dlsym(sc, "SCDynamicStoreSetValue");
    if (!fn_SCDynamicStoreCreate || !fn_SCDynamicStoreCopyValue || !fn_SCDynamicStoreSetValue) {
        say_line("cell26: SCDynamicStore dlsym failed");
        return 1;
    }

    say_line("cell26: service started");
    char last_ip[64] = {0};

    for (;;) {
        @autoreleasepool {
            /* Non-destructive watchdog: restore missing global default route when SC names Wi-Fi/non-pdp primary. */
            SCDynamicStoreRef wstore = fn_SCDynamicStoreCreate(NULL, CFSTR("annibale-route-watch"), NULL, NULL);
            if (wstore != NULL) {
                CFPropertyListRef wg4 = fn_SCDynamicStoreCopyValue(wstore, CFSTR("State:/Network/Global/IPv4"));
                if (wg4 != NULL && CFGetTypeID(wg4) == CFDictionaryGetTypeID()) {
                    NSDictionary *d = (__bridge NSDictionary *)wg4;
                    NSString *prim = d[@"PrimaryInterface"];
                    NSString *router = d[@"Router"];
                    if ([prim isKindOfClass:[NSString class]] && prim.length > 0 &&
                        ![prim isEqualToString:@"pdp_ip0"] &&
                        [router isKindOfClass:[NSString class]] && router.length > 0) {
                        int added = 0;
                        int rrc = ensure_default_route_if_missing([router UTF8String], &added);
                        if (added) {
                            char rmsg[160];
                            snprintf(rmsg, sizeof(rmsg),
                                "cell26: restored default route via %s gw=%s rc=%d",
                                [prim UTF8String], [router UTF8String], rrc);
                            say_line(rmsg);
                        }
                    }
                }
                if (wg4 != NULL) CFRelease(wg4);
                CFRelease(wstore);
            }

            char ip_buf[64] = {0}, dns_buf[128] = {0};
            size_t ip_len = sizeof(ip_buf) - 1, dns_len = sizeof(dns_buf) - 1;
            if (sysctlbyname("kern.annibale.cellular_ipv4", ip_buf, &ip_len, NULL, 0) == 0 &&
                ip_buf[0] != '\0' && strcmp(ip_buf, "0.0.0.0") != 0) {
                struct in_addr ina;
                if (inet_aton(ip_buf, &ina) != 0) {
                    SCDynamicStoreRef store = fn_SCDynamicStoreCreate(NULL, CFSTR("annibale-cellular"), NULL, NULL);
                    if (store != NULL) {
                        CFPropertyListRef cur_g4 = fn_SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv4"));
                        BOOL need_sc = (strcmp(ip_buf, last_ip) != 0) || (cur_g4 == NULL);
                        if (cur_g4 != NULL) {
                            CFRelease(cur_g4);
                        }
                        if (need_sc) {
                            uint32_t h = ntohl(ina.s_addr);
                            uint8_t a = (uint8_t)((h >> 24) & 0xffu);
                            uint8_t b = (uint8_t)((h >> 16) & 0xffu);
                            uint8_t c = (uint8_t)((h >> 8) & 0xffu);
                            uint8_t d = (uint8_t)(h & 0xffu);
                            uint8_t gw_d = (d == 2u) ? 3u : 2u;
                            char gw_buf[32], bcast_buf[32];
                            snprintf(gw_buf, sizeof(gw_buf), "%u.%u.%u.%u", a, b, c, gw_d);
                            snprintf(bcast_buf, sizeof(bcast_buf), "%u.%u.%u.255", a, b, c);

                            int if_rc = 0;
                            if (strcmp(ip_buf, last_ip) != 0 && !pdp0_has_ipv4()) {
                                if_rc = run_ifconfig(ip_buf, gw_buf);
                            }

                            (void)sysctlbyname("kern.annibale.cellular_dns", dns_buf, &dns_len, NULL, 0);
                            NSString *dnsStr = [NSString stringWithUTF8String:dns_buf];
                            NSMutableArray<NSString *> *dnsArr = [NSMutableArray array];
                            for (NSString *tok in [dnsStr componentsSeparatedByString:@","]) {
                                NSString *t = [tok stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
                                struct in_addr da;
                                if (t.length > 0 && ![t isEqualToString:@"0.0.0.0"] && inet_aton([t UTF8String], &da) != 0) {
                                    [dnsArr addObject:t];
                                }
                            }
                            if (dnsArr.count == 0) {
                                [dnsArr addObject:@"223.5.5.5"];
                                [dnsArr addObject:@"114.114.114.114"];
                            }

                            NSString *nsIp = [NSString stringWithUTF8String:ip_buf];
                            NSString *nsGw = [NSString stringWithUTF8String:gw_buf];
                            NSString *nsBcast = [NSString stringWithUTF8String:bcast_buf];

                            fn_SCDynamicStoreSetValue(store, CFSTR("State:/Network/Service/annibale-cellular/IPv4"),
                                (__bridge CFDictionaryRef)@{
                                    @"Addresses": @[nsIp],
                                    @"InterfaceName": @"pdp_ip0",
                                    @"Router": nsGw,
                                    @"SubnetMasks": @[@"255.255.255.0"],
                                });
                            fn_SCDynamicStoreSetValue(store, CFSTR("State:/Network/Service/annibale-cellular/DNS"),
                                (__bridge CFDictionaryRef)@{
                                    @"ServerAddresses": dnsArr,
                                });
                            fn_SCDynamicStoreSetValue(store, CFSTR("State:/Network/Interface/pdp_ip0/IPv4"),
                                (__bridge CFDictionaryRef)@{
                                    @"Addresses": @[nsIp],
                                    @"SubnetMasks": @[@"255.255.255.0"],
                                    @"BroadcastAddresses": @[nsBcast],
                                });
                            fn_SCDynamicStoreSetValue(store, CFSTR("State:/Network/Interface/pdp_ip0/Link"),
                                (__bridge CFDictionaryRef)@{ @"Active": @YES });

                            int rt_rc = 0;
                            if (is_pdp_primary_or_empty(store)) {
                                rt_rc = add_default_route(gw_buf);
                                fn_SCDynamicStoreSetValue(store, CFSTR("State:/Network/Global/IPv4"),
                                    (__bridge CFDictionaryRef)@{
                                        @"PrimaryInterface": @"pdp_ip0",
                                        @"PrimaryService": @"annibale-cellular",
                                        @"Router": nsGw,
                                    });
                                fn_SCDynamicStoreSetValue(store, CFSTR("State:/Network/Global/DNS"),
                                    (__bridge CFDictionaryRef)@{
                                        @"ServerAddresses": dnsArr,
                                    });
                            }
                            snprintf(last_ip, sizeof(last_ip), "%s", ip_buf);

                            char msg[256];
                            snprintf(msg, sizeof(msg),
                                "cell26: configured pdp_ip0 ip=%s gw=%s dns=%s if_rc=%d rt_rc=%d",
                                ip_buf, gw_buf, [[dnsArr componentsJoinedByString:@","] UTF8String], if_rc, rt_rc);
                            say_line(msg);
                        }
                        CFRelease(store);
                    }
                }
            }
        }
        sleep(2);
    }
    return 0;
}
