#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <unistd.h>

int main(void) {
	CFStringRef domain = CFSTR("com.apple.coreaudio");
	CFStringRef key = CFSTR("DisableSpeechDetectionRoute");

	CFPreferencesSetValue(key, kCFBooleanTrue, domain, CFSTR("mobile"), kCFPreferencesAnyHost);
	CFPreferencesSynchronize(domain, CFSTR("mobile"), kCFPreferencesAnyHost);
	CFPreferencesSetValue(key, kCFBooleanTrue, domain, kCFPreferencesAnyUser, kCFPreferencesCurrentHost);
	CFPreferencesSynchronize(domain, kCFPreferencesAnyUser, kCFPreferencesCurrentHost);

	setgid(501);
	setuid(501);
	CFPreferencesSetAppValue(key, kCFBooleanTrue, domain);
	Boolean sync_ok = CFPreferencesAppSynchronize(domain);
	Boolean exists = false;
	Boolean val = CFPreferencesGetAppBooleanValue(key, domain, &exists);
	printf("set_pref uid=%d sync=%d exists=%d val=%d\n", (int)getuid(), (int)sync_ok, (int)exists, (int)val);
	return (exists && val) ? 0 : 1;
}
