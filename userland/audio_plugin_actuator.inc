/*
 * The actuator: the physical haptics output that VirtualAudio.plugin wraps, and /dev/annibale-haptic I/O.
 *
 * The device's UID is "Actuator", the UID of an iPhone's own actuator device. VirtualAudio's
 * DeviceFactory builds Device_Actuator_Aspen from that UID (VirtualAudio 0xe002c); it creates the
 * port of type 'pact' (0x20e88c) that VirtualAudio waits up to 8 s for during its deferred
 * initialization (0x38a3e4, "Beginning loop to wait for actuator port") and puts it behind its own
 * haptics device, the 'vzzz' VAD with UID "VirtualAudioDevice_Actuator" (0x9cdc4). AudioToolbox's
 * HapticServerManager in audiomxd looks that VAD up by UID ('duid'), reads its active ports ('dacp')
 * and starts the Haptic 2.0 engine and com.apple.audio.hapticd once a port has 'ptyp' == 'pact'.
 * The VAD, its ports and their 'ptyp' are VirtualAudio's objects. Its HALDeviceManager skips every
 * physical device whose UID contains "VirtualAudioDevice_" (0xe002c), so a plug-in device carrying the
 * VAD's UID gets no 'pact' port and collides with the VAD that VirtualAudio creates under that UID.
 *
 * Device_Actuator_Aspen reads 'mute' and 'vold' on the output and synchronizes 'ssrc' on the
 * input when the device has them; the HAL asks 'clok', 'cstb', 'siso', 'accs', 'exsm', 'drte'
 * and 'auto' of every device.
 */

enum {
	kAudioDevicePropertyClockAlgorithm                     = 'clok',
	kAudioDevicePropertyClockIsStable                      = 'cstb',
	kAudioDeviceClockAlgorithmRaw                          = 'raww',

	PORT_TYPE_ACTUATOR                                     = 'pact',

	PROP_DEVICE_SISO                                       = 'siso',
	PROP_DEVICE_ACCS                                       = 'accs',
	PROP_DEVICE_EXSM                                       = 'exsm',
	PROP_DEVICE_DRTE                                       = 'drte',
	PROP_DEVICE_AUTO                                       = 'auto',
};

static UInt32 actuator_muted = 0;
static Float32 actuator_volume_db = 0.0f;
static UInt32 actuator_source = PORT_TYPE_ACTUATOR;
static CFArrayRef actuator_empty_array = NULL;

/* called from initialize(): property() also runs outside the lock (has_property), so nothing is created lazily */
static void
actuator_initialize(void)
{
	pthread_mutex_lock(&lock);
	if (actuator_empty_array == NULL) {
		actuator_empty_array = CFArrayCreate(kCFAllocatorDefault, NULL, 0, &kCFTypeArrayCallBacks);
	}
	pthread_mutex_unlock(&lock);
}

static inline bool
actuator_output_scope(UInt32 scope)
{
	return scope == kAudioObjectPropertyScopeOutput || scope == kAudioObjectPropertyScopeGlobal;
}

static bool
actuator_device_property(const AudioObjectPropertyAddress *address, struct value *v)
{
	UInt32 selector = address->mSelector, scope = address->mScope;

	switch (selector) {
	case kAudioDevicePropertyDataSource:
		v->u.words[0] = actuator_source;
		v->size = sizeof(UInt32);
		return true;
	case kAudioDevicePropertyDataSources:
		v->u.words[0] = PORT_TYPE_ACTUATOR;
		v->size = sizeof(UInt32);
		return true;
	case kAudioDevicePropertyMute:
		if (actuator_output_scope(scope)) {
			v->u.words[0] = actuator_muted;
			v->size = sizeof(UInt32);
			return true;
		}
		return false;
	case kAudioDevicePropertyVolumeDecibels:
		if (actuator_output_scope(scope)) {
			v->u.decimal = actuator_volume_db;
			v->size = sizeof(Float32);
			return true;
		}
		return false;
	case kAudioDevicePropertyClockAlgorithm:
		if (scope == kAudioObjectPropertyScopeGlobal) {
			v->u.words[0] = kAudioDeviceClockAlgorithmRaw;
			v->size = sizeof(UInt32);
			return true;
		}
		return false;
	case kAudioDevicePropertyClockIsStable:
		if (scope == kAudioObjectPropertyScopeGlobal) {
			v->u.words[0] = 1;
			v->size = sizeof(UInt32);
			return true;
		}
		return false;
	case PROP_DEVICE_SISO:
	case PROP_DEVICE_EXSM:
	case PROP_DEVICE_DRTE:
	case PROP_DEVICE_AUTO:
		if (scope == kAudioObjectPropertyScopeGlobal) {
			v->u.words[0] = 0;
			v->size = sizeof(UInt32);
			return true;
		}
		return false;
	case PROP_DEVICE_ACCS:
		if (scope == kAudioObjectPropertyScopeGlobal) {
			if (actuator_empty_array != NULL) {
				v->u.cf = actuator_empty_array;
				v->cf = true;
				v->size = sizeof(CFArrayRef);
				return true;
			}
		}
		return false;
	default:
		return false;
	}
}

static bool
actuator_is_property_settable(AudioObjectID object, const AudioObjectPropertyAddress *address, Boolean *settable)
{
	if (object != OBJECT_ACTUATOR) {
		return false;
	}
	if (address->mSelector == kAudioDevicePropertyDataSource ||
	    (actuator_output_scope(address->mScope) &&
	    (address->mSelector == kAudioDevicePropertyMute ||
	    address->mSelector == kAudioDevicePropertyVolumeDecibels))) {
		*settable = true;
		return true;
	}
	return false;
}

static OSStatus
actuator_set_property_data(AudioObjectID object, const AudioObjectPropertyAddress *address, UInt32 size, const void *data,
    bool *handled)
{
	*handled = false;
	if (object != OBJECT_ACTUATOR) {
		return 0;
	}
	if (address->mSelector == kAudioDevicePropertyDataSource) {
		*handled = true;
		if (size != sizeof(UInt32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		UInt32 src = *(const UInt32 *)data;
		if (src != PORT_TYPE_ACTUATOR) {
			return kAudioHardwareIllegalOperationError;
		}
		pthread_mutex_lock(&lock);
		actuator_source = src;
		pthread_mutex_unlock(&lock);
		return 0;
	}
	if (address->mSelector == kAudioDevicePropertyMute && actuator_output_scope(address->mScope)) {
		*handled = true;
		if (size != sizeof(UInt32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		pthread_mutex_lock(&lock);
		actuator_muted = *(const UInt32 *)data != 0 ? 1u : 0u;
		pthread_mutex_unlock(&lock);
		return 0;
	}
	if (address->mSelector == kAudioDevicePropertyVolumeDecibels && actuator_output_scope(address->mScope)) {
		*handled = true;
		if (size != sizeof(Float32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		pthread_mutex_lock(&lock);
		actuator_volume_db = *(const Float32 *)data;
		pthread_mutex_unlock(&lock);
		return 0;
	}
	return 0;
}

/*
 * What iOS plays on the actuator -- the haptics: the system's feedbacks and the ringer's vibration,
 * CoreHaptics' patterns, UIKit's feedbacks, rendered by VirtualAudio's actuator_general chain into
 * the drive waveform of an iPhone's Taptic Engine -- goes to the kernel's motor driver
 * (/dev/annibale-haptic, bsd/dev/annibale/annibale_haptic.c, hv_haptic=4), which streams it into the
 * haptics FIFO as the motor's drive. The kernel takes one channel of 48 kHz 16-bit samples; the
 * stream has two (ActuatorSettingsFactory_Aspen of iPhone18,3 asks for them), of which each buffer
 * gives its louder one. Muted, nothing is written; the device's volume ('vold') scales the samples.
 * Said the first times, with each channel's peak. (iOS plays on this device at all only because the
 * device tree says the phone's haptics are "closed-loop": see mkidentity.py.)
 */
#define ACTUATOR_MONO_FRAMES    4096
static int haptic = -1;          /* the motor driver; -2: not there (the kernel runs without hv_haptic=4) */
static unsigned haptic_said;
static int16_t actuator_mono[ACTUATOR_MONO_FRAMES];     /* the I/O thread's only */

static void
actuator_write(const int16_t *samples, UInt32 frames)
{
	int peak[2] = { 0, 0 };
	UInt32 channel;
	Float32 gain = actuator_volume_db < 0.0f ? powf(10.0f, actuator_volume_db / 20.0f) : 1.0f;

	for (UInt32 i = 0; i < frames * 2; i++) {
		int v = samples[i] < 0 ? -samples[i] : samples[i];

		peak[i % 2] = v > peak[i % 2] ? v : peak[i % 2];
	}
	channel = peak[1] > peak[0] ? 1 : 0;
	if (haptic == -1) {
		int fd = open("/dev/annibale-haptic", O_WRONLY | O_NONBLOCK);
		haptic = fd >= 0 ? fd : (errno == ENOENT ? -2 : -1);
	}
	for (UInt32 done = 0; haptic >= 0 && !actuator_muted && done < frames;) {
		UInt32 n = frames - done < ACTUATOR_MONO_FRAMES ? frames - done : ACTUATOR_MONO_FRAMES;

		for (UInt32 i = 0; i < n; i++) {
			actuator_mono[i] = (int16_t)lrintf((Float32)samples[2 * (done + i) + channel] * gain);
		}
		(void)write(haptic, actuator_mono, (size_t)n * 2);
		done += n;
	}
	if ((peak[0] > 0 || peak[1] > 0) && haptic_said < 12) {
		haptic_said++;
		say("annibale: audio: the actuator plays: %u frames, peaks %d and %d of 32768 (channel %u taken)%s\n",
		    (unsigned)frames, peak[0], peak[1], (unsigned)channel,
		    haptic < 0 ? " (no /dev/annibale-haptic: not felt)" : actuator_muted ? " (muted: not felt)" : "");
	}
}
