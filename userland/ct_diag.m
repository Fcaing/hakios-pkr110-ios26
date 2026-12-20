#import <Foundation/Foundation.h>
#import <CoreTelephony/CTCarrier.h>
#import <CoreTelephony/CTTelephonyNetworkInfo.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>

static NSString *mask_digits(NSString *s) {
    if (!s) return @"(null)";
    NSMutableString *out = [s mutableCopy];
    NSUInteger len = out.length;
    NSUInteger i = 0;
    while (i < len) {
        unichar c = [out characterAtIndex:i];
        if (c >= '0' && c <= '9') {
            NSUInteger j = i;
            while (j < len) {
                unichar d = [out characterAtIndex:j];
                if (d < '0' || d > '9') break;
                j++;
            }
            if (j - i >= 9) {
                [out replaceCharactersInRange:NSMakeRange(i, j - i) withString:@"***"];
                len = out.length;
                i += 3;
                continue;
            }
            i = j;
        } else {
            i++;
        }
    }
    return out;
}

static NSString *one_line(id obj) {
    if (!obj) return @"(null)";
    NSString *s = [[NSString stringWithFormat:@"%@", obj] stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
    s = [s stringByReplacingOccurrencesOfString:@"\r" withString:@" "];
    return mask_digits(s);
}

static id call_obj_err(id target, const char *selName, id arg, NSError **errOut) {
    SEL sel = sel_registerName(selName);
    if (!target || ![target respondsToSelector:sel]) {
        return nil;
    }
    if (arg == nil) {
        return ((id (*)(id, SEL, NSError **))objc_msgSend)(target, sel, errOut);
    }
    return ((id (*)(id, SEL, id, NSError **))objc_msgSend)(target, sel, arg, errOut);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    @autoreleasepool {
        dlopen("/System/Library/Frameworks/CoreTelephony.framework/CoreTelephony", RTLD_NOW);

        CTTelephonyNetworkInfo *tni = [[CTTelephonyNetworkInfo alloc] init];
        printf("TNI dataServiceIdentifier=%s\n", [one_line(tni.dataServiceIdentifier) UTF8String]);
        printf("TNI serviceCurrentRAT=%s\n", [one_line(tni.serviceCurrentRadioAccessTechnology) UTF8String]);
        NSDictionary<NSString *, CTCarrier *> *provs = tni.serviceSubscriberCellularProviders;
        printf("TNI providers count=%lu\n", (unsigned long)provs.count);
        [provs enumerateKeysAndObjectsUsingBlock:^(NSString *k, CTCarrier *c, BOOL *stop) {
            (void)stop;
            printf("  provider[%s]: name=%s mcc=%s mnc=%s iso=%s voip=%d\n",
                [k UTF8String],
                c.carrierName ? [c.carrierName UTF8String] : "(null)",
                c.mobileCountryCode ? [c.mobileCountryCode UTF8String] : "(null)",
                c.mobileNetworkCode ? [c.mobileNetworkCode UTF8String] : "(null)",
                c.isoCountryCode ? [c.isoCountryCode UTF8String] : "(null)",
                c.allowsVOIP ? 1 : 0);
        }];

        Class clientCls = NSClassFromString(@"CoreTelephonyClient");
        id client = clientCls ? [[clientCls alloc] init] : nil;
        printf("CoreTelephonyClient=%p\n", (__bridge void *)client);
        if (!client) {
            return 0;
        }

        NSError *err = nil;
        @try {
            SEL activeSel = sel_registerName("getActiveContexts:");
            if ([client respondsToSelector:activeSel]) {
                id activeCtx = ((id (*)(id, SEL, NSError **))objc_msgSend)(client, activeSel, &err);
                if (err) {
                    printf("getActiveContexts: err=%s\n", [one_line(err) UTF8String]);
                } else {
                    printf("getActiveContexts: -> %s\n", [one_line(activeCtx) UTF8String]);
                }
            } else {
                printf("getActiveContexts: -> (unimplemented)\n");
            }
        } @catch (NSException *ex) {
            printf("getActiveContexts: -> EXCEPTION %s\n", [one_line(ex) UTF8String]);
        }

        err = nil;
        @try {
            SEL prefSel = sel_registerName("getPreferredDataSubscriptionContextSync:");
            if ([client respondsToSelector:prefSel]) {
                id prefCtx = ((id (*)(id, SEL, NSError **))objc_msgSend)(client, prefSel, &err);
                if (err) {
                    printf("getPreferredDataSubscriptionContextSync: err=%s\n", [one_line(err) UTF8String]);
                } else {
                    printf("getPreferredDataSubscriptionContextSync: -> %s\n", [one_line(prefCtx) UTF8String]);
                }
            } else {
                printf("getPreferredDataSubscriptionContextSync: -> (unimplemented)\n");
            }
        } @catch (NSException *ex) {
            printf("getPreferredDataSubscriptionContextSync: -> EXCEPTION %s\n", [one_line(ex) UTF8String]);
        }

        err = nil;
        id subInfo = call_obj_err(client, "getSubscriptionInfoWithError:", nil, &err);
        if (err) {
            printf("getSubscriptionInfo err=%s\n", [one_line(err) UTF8String]);
        }
        SEL subsSel = sel_registerName("subscriptions");
        NSArray *subs = (subInfo && [subInfo respondsToSelector:subsSel])
            ? ((id (*)(id, SEL))objc_msgSend)(subInfo, subsSel)
            : nil;
        printf("subscriptions count=%lu\n", (unsigned long)subs.count);

        for (id ctx in subs) {
            NSInteger slotID = [ctx respondsToSelector:@selector(slotID)]
                ? ((NSInteger (*)(id, SEL))objc_msgSend)(ctx, @selector(slotID)) : -1;
            id labelID = [ctx respondsToSelector:sel_registerName("labelID")]
                ? ((id (*)(id, SEL))objc_msgSend)(ctx, sel_registerName("labelID")) : nil;
            id uuid = [ctx respondsToSelector:sel_registerName("uuid")]
                ? ((id (*)(id, SEL))objc_msgSend)(ctx, sel_registerName("uuid")) : nil;
            BOOL dataPref = [ctx respondsToSelector:sel_registerName("userDataPreferred")]
                ? ((BOOL (*)(id, SEL))objc_msgSend)(ctx, sel_registerName("userDataPreferred")) : NO;
            BOOL voiceDef = [ctx respondsToSelector:sel_registerName("userDefaultVoice")]
                ? ((BOOL (*)(id, SEL))objc_msgSend)(ctx, sel_registerName("userDefaultVoice")) : NO;
            printf("CTX slot=%ld labelID=%s uuid=%s dataPref=%d voiceDef=%d\n",
                (long)slotID, [one_line(labelID) UTF8String], [one_line(uuid) UTF8String],
                dataPref ? 1 : 0, voiceDef ? 1 : 0);

            const char *queries[] = {
                "getSIMStatus:error:",
                "copyRegistrationStatus:error:",
                "copyRegistrationDisplayStatus:error:",
                "getSignalStrengthInfo:error:",
                "getSignalStrengthMeasurements:error:",
                "getDataStatus:error:",
                "getIMSRegistrationStatus:error:",
                "copyOperatorName:error:",
                "copyMobileCountryCode:error:",
                "copyMobileNetworkCode:error:",
                "getSimHardwareInfo:error:",
                "getOperatorName:error:",
                NULL
            };
            for (int i = 0; queries[i] != NULL; i++) {
                err = nil;
                SEL s = sel_registerName(queries[i]);
                if (![client respondsToSelector:s]) {
                    printf("  %s -> (unimplemented)\n", queries[i]);
                    continue;
                }
                @try {
                    id res = ((id (*)(id, SEL, id, NSError **))objc_msgSend)(client, s, ctx, &err);
                    if (err) {
                        printf("  %s -> err=%s\n", queries[i], [one_line(err) UTF8String]);
                    } else {
                        printf("  %s -> %s\n", queries[i], [one_line(res) UTF8String]);
                    }
                } @catch (NSException *ex) {
                    printf("  %s -> EXCEPTION %s\n", queries[i], [one_line(ex) UTF8String]);
                }
            }
        }
    }
    return 0;
}
