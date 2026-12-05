#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <objc/message.h>
#include <stdio.h>

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) {
            fprintf(stderr, "usage: openurl URL\n");
            return 2;
        }
        dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_NOW);
        dlopen("/System/Library/Frameworks/MobileCoreServices.framework/MobileCoreServices", RTLD_NOW);
        Class cls = NSClassFromString(@"LSApplicationWorkspace");
        if (!cls) {
            fprintf(stderr, "openurl: LSApplicationWorkspace missing\n");
            return 1;
        }
        id ws = ((id (*)(id, SEL))objc_msgSend)(cls, sel_registerName("defaultWorkspace"));
        NSURL *url = [NSURL URLWithString:[NSString stringWithUTF8String:argv[1]]];
        if (!ws || !url) {
            fprintf(stderr, "openurl: ws=%p url=%p\n", ws, url);
            return 1;
        }
        SEL s1 = sel_registerName("openURL:");
        BOOL ok = NO;
        if ([ws respondsToSelector:s1]) {
            ok = ((BOOL (*)(id, SEL, id))objc_msgSend)(ws, s1, url);
            fprintf(stderr, "openurl: openURL(%s) -> %d\n", argv[1], (int)ok);
        }
        SEL s2 = sel_registerName("openSensitiveURL:withOptions:");
        if (!ok && [ws respondsToSelector:s2]) {
            ok = ((BOOL (*)(id, SEL, id, id))objc_msgSend)(ws, s2, url, nil);
            fprintf(stderr, "openurl: openSensitiveURL(%s) -> %d\n", argv[1], (int)ok);
        }
        return ok ? 0 : 1;
    }
}
