#import <Foundation/Foundation.h>
#import <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef SCDynamicStoreRef (*p_SCDynamicStoreCreate)(CFAllocatorRef, CFStringRef, void *, void *);
typedef CFPropertyListRef (*p_SCDynamicStoreCopyValue)(SCDynamicStoreRef, CFStringRef);
typedef Boolean (*p_SCDynamicStoreSetValue)(SCDynamicStoreRef, CFStringRef, CFPropertyListRef);

static p_SCDynamicStoreCreate    fn_SCDynamicStoreCreate;
static p_SCDynamicStoreCopyValue fn_SCDynamicStoreCopyValue;
static p_SCDynamicStoreSetValue  fn_SCDynamicStoreSetValue;

static void dump_key(SCDynamicStoreRef store, CFStringRef key) {
    CFPropertyListRef val = fn_SCDynamicStoreCopyValue(store, key);
    if (!val) {
        printf("inspect %s -> (null)\n", [(__bridge NSString *)key UTF8String]);
        return;
    }
    NSString *desc = [[NSString stringWithFormat:@"%@", (__bridge id)val] stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
    printf("inspect %s -> %s\n", [(__bridge NSString *)key UTF8String], [desc UTF8String]);
    CFRelease(val);
}

static void set_key(SCDynamicStoreRef store, CFStringRef key, NSDictionary *dict) {
    Boolean ok = fn_SCDynamicStoreSetValue(store, key, (__bridge CFDictionaryRef)dict);
    printf("SCDynamicStoreSetValue(%s) -> %d (err=%s)\n",
        [(__bridge NSString *)key UTF8String], (int)ok, ok ? "none" : SCErrorString(SCError()));
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    @autoreleasepool {
        void *sc = dlopen("/System/Library/Frameworks/SystemConfiguration.framework/SystemConfiguration", RTLD_NOW);
        fn_SCDynamicStoreCreate    = (p_SCDynamicStoreCreate)dlsym(sc, "SCDynamicStoreCreate");
        fn_SCDynamicStoreCopyValue = (p_SCDynamicStoreCopyValue)dlsym(sc, "SCDynamicStoreCopyValue");
        fn_SCDynamicStoreSetValue  = (p_SCDynamicStoreSetValue)dlsym(sc, "SCDynamicStoreSetValue");
        if (!fn_SCDynamicStoreCreate || !fn_SCDynamicStoreCopyValue || !fn_SCDynamicStoreSetValue) {
            printf("dlsym failed: create=%p copy=%p set=%p\n",
                fn_SCDynamicStoreCreate, fn_SCDynamicStoreCopyValue, fn_SCDynamicStoreSetValue);
            return 1;
        }

        NSString *ip   = argc > 1 ? [NSString stringWithUTF8String:argv[1]] : @"10.209.46.1";
        NSString *gw   = argc > 2 ? [NSString stringWithUTF8String:argv[2]] : @"10.209.46.2";
        NSString *dns1 = argc > 3 ? [NSString stringWithUTF8String:argv[3]] : @"202.101.224.69";
        NSString *dns2 = argc > 4 ? [NSString stringWithUTF8String:argv[4]] : @"202.101.226.69";

        SCDynamicStoreRef store = fn_SCDynamicStoreCreate(NULL, CFSTR("annibale-cellular"), NULL, NULL);
        if (!store) {
            printf("SCDynamicStoreCreate failed err=%s\n", SCErrorString(SCError()));
            return 1;
        }

        dump_key(store, CFSTR("State:/Network/Global/IPv4"));
        dump_key(store, CFSTR("State:/Network/Global/DNS"));
        dump_key(store, CFSTR("Setup:/Network/Global/IPv4"));

        set_key(store, CFSTR("State:/Network/Service/annibale-cellular/IPv4"), @{
            @"Addresses": @[ip],
            @"InterfaceName": @"pdp_ip0",
            @"Router": gw,
            @"SubnetMasks": @[@"255.255.255.0"],
        });
        set_key(store, CFSTR("State:/Network/Service/annibale-cellular/DNS"), @{
            @"ServerAddresses": @[dns1, dns2],
        });
        set_key(store, CFSTR("State:/Network/Interface/pdp_ip0/IPv4"), @{
            @"Addresses": @[ip],
            @"SubnetMasks": @[@"255.255.255.0"],
            @"BroadcastAddresses": @[@"10.209.46.255"],
        });
        set_key(store, CFSTR("State:/Network/Interface/pdp_ip0/Link"), @{
            @"Active": @YES,
        });

        CFPropertyListRef cur_g4 = fn_SCDynamicStoreCopyValue(store, CFSTR("State:/Network/Global/IPv4"));
        BOOL set_global = (cur_g4 == NULL);
        if (cur_g4 != NULL) {
            if (CFGetTypeID(cur_g4) == CFDictionaryGetTypeID()) {
                NSString *prim = [(__bridge NSDictionary *)cur_g4 objectForKey:@"PrimaryInterface"];
                if (!prim || [prim isEqualToString:@"pdp_ip0"]) {
                    set_global = YES;
                }
            }
            CFRelease(cur_g4);
        }
        if (set_global) {
            set_key(store, CFSTR("State:/Network/Global/IPv4"), @{
                @"PrimaryInterface": @"pdp_ip0",
                @"PrimaryService": @"annibale-cellular",
                @"Router": gw,
            });
            set_key(store, CFSTR("State:/Network/Global/DNS"), @{
                @"ServerAddresses": @[dns1, dns2],
            });
        } else {
            printf("State:/Network/Global/IPv4 already owned by non-pdp_ip0 interface, leaving intact\n");
        }
        CFRelease(store);

        sleep(1);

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
                if (body.length > 120) {
                    body = [body substringToIndex:120];
                }
                body = [body stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
                printf("NSURLSession status=%ld len=%lu body=%s\n",
                    (long)code, (unsigned long)data.length, [body UTF8String]);
            }
            dispatch_semaphore_signal(sem);
        }] resume];
        dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 10LL * NSEC_PER_SEC));
    }
    return 0;
}
