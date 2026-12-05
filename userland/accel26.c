#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach/mach_time.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

typedef const void *IOHIDEventRef;
typedef void *IOHIDEventSystemClientRef;
typedef void *IOHIDVirtualServiceClientRef;

typedef IOHIDEventSystemClientRef (*fn_CreateClientWithType)(CFAllocatorRef, int, CFDictionaryRef);
typedef void (*fn_ScheduleClient)(IOHIDEventSystemClientRef, dispatch_queue_t);
typedef IOHIDVirtualServiceClientRef (*fn_CreateVirtual)(IOHIDEventSystemClientRef, CFDictionaryRef, const void *, void *, void *);
typedef Boolean (*fn_DispatchEvent)(IOHIDVirtualServiceClientRef, IOHIDEventRef);
typedef IOHIDEventRef (*fn_CreateAccelEvent)(CFAllocatorRef, uint64_t, double, double, double, uint32_t);
typedef IOHIDEventRef (*fn_CreateOrientEvent)(CFAllocatorRef, uint64_t, uint32_t, double, uint32_t);
typedef void (*fn_EventSetInt)(IOHIDEventRef, uint32_t, CFIndex);

static fn_CreateClientWithType pCreateClientWithType;
static fn_ScheduleClient pScheduleClient;
static fn_CreateVirtual pCreateVirtual;
static fn_DispatchEvent pDispatchEvent;
static fn_CreateAccelEvent pCreateAccelEvent;
static fn_CreateOrientEvent pCreateOrientEvent;
static fn_EventSetInt pEventSetInt;

static int g_ax = 0, g_ay = 0, g_az = 9807;
static int g_opened = 0;

static void cb_notification(void *target __unused, void *refcon __unused, IOHIDVirtualServiceClientRef service, uint32_t type) {
    fprintf(stderr, "accel26: notification service=%p type=%#x\n", service, type);
}

static Boolean cb_set_property(void *target __unused, void *refcon __unused, IOHIDVirtualServiceClientRef service __unused, CFStringRef key, CFTypeRef value) {
    static int prop_logs = 0;
    char kbuf[128] = {0};
    if (key) CFStringGetCString(key, kbuf, sizeof(kbuf), kCFStringEncodingUTF8);
    if (prop_logs < 16) {
        prop_logs++;
        fprintf(stderr, "accel26: setProperty %s\n", kbuf);
    }
    if (strcmp(kbuf, "DeviceOpenedByEventSystem") == 0) {
        g_opened = 1;
        fprintf(stderr, "accel26: DeviceOpenedByEventSystem val=%p\n", value);
    }
    return true;
}

static CFTypeRef cb_copy_property(void *target __unused, void *refcon __unused, IOHIDVirtualServiceClientRef service __unused, CFStringRef key __unused) {
    return NULL;
}

static IOHIDEventRef cb_copy_event(void *target __unused, void *refcon __unused, IOHIDVirtualServiceClientRef service __unused, uint32_t type, IOHIDEventRef matching __unused, uint32_t options __unused) {
    if (type == 13 && pCreateAccelEvent) { /* kIOHIDEventTypeAccelerometer */
        return pCreateAccelEvent(kCFAllocatorDefault, mach_absolute_time(),
            (double)g_ax / 9806.65, (double)g_ay / 9806.65, (double)g_az / 9806.65, 0);
    }
    return NULL;
}

struct virt_callbacks_v2 {
    uint64_t version;
    void *notification;
    void *setProperty;
    void *copyProperty;
    void *copyEvent;
    void *setOutputReport;
    void *getReport;
};

static struct virt_callbacks_v2 g_callbacks = {
    .version = 2,
    .notification = (void *)cb_notification,
    .setProperty = (void *)cb_set_property,
    .copyProperty = (void *)cb_copy_property,
    .copyEvent = (void *)cb_copy_event,
    .setOutputReport = NULL,
    .getReport = NULL,
};

static IOHIDVirtualServiceClientRef make_accel_service(IOHIDEventSystemClientRef client) {
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableDictionaryRef pair = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    int page = 0xff00, usage = 0x0003, zero = 0;
    CFNumberRef cfPage = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page);
    CFNumberRef cfUsage = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &usage);
    CFNumberRef cfZero = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &zero);

    CFDictionarySetValue(pair, CFSTR("DeviceUsagePage"), cfPage);
    CFDictionarySetValue(pair, CFSTR("DeviceUsage"), cfUsage);
    CFTypeRef pairArr[1] = { pair };
    CFArrayRef pairs = CFArrayCreate(kCFAllocatorDefault, pairArr, 1, &kCFTypeArrayCallBacks);

    CFDictionarySetValue(props, CFSTR("PrimaryUsagePage"), cfPage);
    CFDictionarySetValue(props, CFSTR("PrimaryUsage"), cfUsage);
    CFDictionarySetValue(props, CFSTR("DeviceUsagePairs"), pairs);
    CFDictionarySetValue(props, CFSTR("Built-In"), kCFBooleanTrue);
    CFDictionarySetValue(props, CFSTR("Transport"), CFSTR("SPI"));
    CFDictionarySetValue(props, CFSTR("Manufacturer"), CFSTR("annibale"));
    CFDictionarySetValue(props, CFSTR("Product"), CFSTR("Annibale accelerometer"));
    CFDictionarySetValue(props, CFSTR("VendorID"), cfZero);
    CFDictionarySetValue(props, CFSTR("ProductID"), cfZero);

    IOHIDVirtualServiceClientRef svc = pCreateVirtual(client, props, &g_callbacks, NULL, NULL);
    CFRelease(pairs);
    CFRelease(pair);
    CFRelease(cfPage);
    CFRelease(cfUsage);
    CFRelease(cfZero);
    CFRelease(props);
    return svc;
}

static int read_sysctl_i32(const char *name, int *out) {
    size_t sz = sizeof(*out);
    return sysctlbyname(name, out, &sz, NULL, 0);
}

int main(int argc, char **argv) {
    int test_mode = (argc > 1 && strcmp(argv[1], "--test") == 0);
        void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
    if (!iokit) {
        fprintf(stderr, "accel26: dlopen IOKit failed: %s\n", dlerror());
        return 1;
    }
    pCreateClientWithType = (fn_CreateClientWithType)dlsym(iokit, "IOHIDEventSystemClientCreateWithType");
    pScheduleClient = (fn_ScheduleClient)dlsym(iokit, "IOHIDEventSystemClientScheduleWithDispatchQueue");
    pCreateVirtual = (fn_CreateVirtual)dlsym(iokit, "IOHIDVirtualServiceClientCreateWithCallbacks");
    pDispatchEvent = (fn_DispatchEvent)dlsym(iokit, "IOHIDVirtualServiceClientDispatchEvent");
    pCreateAccelEvent = (fn_CreateAccelEvent)dlsym(iokit, "IOHIDEventCreateAccelerometerEvent");
    pCreateOrientEvent = (fn_CreateOrientEvent)dlsym(iokit, "IOHIDEventCreateOrientationEvent");
    pEventSetInt = (fn_EventSetInt)dlsym(iokit, "IOHIDEventSetIntegerValue");

    fprintf(stderr, "accel26: syms client=%p sched=%p virt=%p disp=%p accel=%p orient=%p\n",
        pCreateClientWithType, pScheduleClient, pCreateVirtual, pDispatchEvent, pCreateAccelEvent, pCreateOrientEvent);

    if (!pCreateClientWithType || !pScheduleClient || !pCreateVirtual || !pDispatchEvent || !pCreateAccelEvent) {
        fprintf(stderr, "accel26: missing required IOHID symbols\n");
        return 2;
    }

    dispatch_queue_t q = dispatch_queue_create("com.annibale.accel26", NULL);
    IOHIDEventSystemClientRef client = NULL;
    IOHIDVirtualServiceClientRef svc = NULL;
    int attempt = 0;
    for (; attempt < 90 && !svc; attempt++) {
        client = pCreateClientWithType(kCFAllocatorDefault, 4, NULL);
        if (client) {
            pScheduleClient(client, q);
            svc = make_accel_service(client);
        }
        if (!svc) {
            if (client) {
                CFRelease(client);
                client = NULL;
            }
            sleep(1);
        }
    }
    fprintf(stderr, "accel26: registered virtual accelerometer svc=%p after %d tries\n", svc, attempt);
    if (!svc) {
        return 4;
    }

    dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 0), 50000000ULL, 10000000ULL);
    dispatch_source_set_event_handler(timer, ^{
        static uint32_t logs = 0, last_cnt = 0;
        static int ticks = 0;
        if (test_mode && ++ticks >= 100) { fprintf(stderr, "accel26: --test done (opened=%d)\n", g_opened); exit(0); }
        uint32_t cnt = 0;
        size_t csz = sizeof(cnt);
        if (sysctlbyname("kern.annibale.accel_count", &cnt, &csz, NULL, 0) != 0 || cnt == 0 || cnt == last_cnt) {
            return;
        }
        last_cnt = cnt;
        int ax = 0, ay = 0, az = 0;
        if (read_sysctl_i32("kern.annibale.accel_x", &ax) != 0 ||
            read_sysctl_i32("kern.annibale.accel_y", &ay) != 0 ||
            read_sysctl_i32("kern.annibale.accel_z", &az) != 0) {
            return;
        }
        g_ax = ax; g_ay = ay; g_az = az;
        double gx = (double)ax / 9806.65;
        double gy = (double)ay / 9806.65;
        double gz = (double)az / 9806.65;
        IOHIDEventRef ev = pCreateAccelEvent(kCFAllocatorDefault, mach_absolute_time(), gx, gy, gz, 0);
        if (ev) {
            Boolean ok = pDispatchEvent(svc, ev);
            CFRelease(ev);
            if (logs < 8) {
                logs++;
                fprintf(stderr, "accel26: #cnt=%u g=(%.3f, %.3f, %.3f) dispatch=%d opened=%d\n",
                    cnt, gx, gy, gz, ok, g_opened);
            }
        }
    });
    dispatch_resume(timer);
    dispatch_main();
    return 0;
}
