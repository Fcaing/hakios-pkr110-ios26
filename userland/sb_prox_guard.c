#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PROXIMITY_CALLS_SAID 3

static void
pkr_prox_say(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n, fd;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	if ((size_t)n >= sizeof(buf)) {
		n = (int)(sizeof(buf) - 1);
	}
	fd = open("/dev/console", O_WRONLY);
	if (fd >= 0) {
		(void)write(fd, buf, (size_t)n);
		close(fd);
	}
}

static id
pkr_sb_proximity_sensor_manager(id self, __unused SEL selector)
{
	static _Atomic int calls;
	SEL scene_of = sel_registerName("embeddedDisplayWindowScene");
	SEL manager_of = sel_registerName("proximitySensorManager");
	id scene = NULL;
	id manager = NULL;

	if (self && class_respondsToSelector(object_getClass(self), scene_of)) {
		scene = ((id (*)(id, SEL))objc_msgSend)(self, scene_of);
	}
	if (scene && class_respondsToSelector(object_getClass(scene), manager_of)) {
		manager = ((id (*)(id, SEL))objc_msgSend)(scene, manager_of);
	}
	if (atomic_fetch_add_explicit(&calls, 1, memory_order_relaxed) < PROXIMITY_CALLS_SAID) {
		void *frames[8];
		int count = backtrace(frames, 8);
		pkr_prox_say("pkr110: SpringBoard -proximitySensorManager fallback -> %s\n",
		    manager ? object_getClassName(manager) : "nil");
		for (int i = 1; i < count; i++) {
			Dl_info info;
			if (dladdr(frames[i], &info) && info.dli_fname) {
				pkr_prox_say("pkr110: proximity caller %d: %s + %#lx\n", i, info.dli_fname,
				    (unsigned long)((uintptr_t)frames[i] - (uintptr_t)info.dli_fbase));
			}
		}
	}
	return manager;
}

__attribute__((constructor))
static void
pkr_sb_prox_guard_init(void)
{
	Class cls = objc_getClass("SpringBoard");
	SEL sel = sel_registerName("proximitySensorManager");
	if (cls && class_getInstanceMethod(cls, sel) == NULL) {
		BOOL ok = class_addMethod(cls, sel, (IMP)pkr_sb_proximity_sensor_manager, "@16@0:8");
		pkr_prox_say("pkr110: SpringBoard missing -proximitySensorManager: %s\n", ok ? "added" : "failed");
	}
}
