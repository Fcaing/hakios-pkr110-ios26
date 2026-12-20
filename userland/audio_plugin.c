/*
 * AnnibaleAudio.driver: the output device of iOS on this machine.
 *
 * Audio devices reach the audio server's hardware layer (the "HAL" of CoreAudio, inside
 * mediaserverd) in two ways: kernel drivers through IOAudio2 -- that is how an iPhone's own
 * speaker, codec and microphones arrive, and none of it exists here -- and plug-ins in
 * /System/Library/Audio/Plug-Ins/HAL, which is how Bluetooth, AirPlay, CarPlay and USB audio
 * arrive. This is such a plug-in. Its interface is the one macOS documents for user-space
 * audio drivers (AudioServerPlugIn: a CFPlugIn with one COM-style table of functions; the HAL
 * asks for objects and their properties, then runs the I/O); the iOS SDK has no header for it,
 * so what is needed of it is declared below.
 *
 * Above the HAL sits the virtual audio device (/Library/Audio/Plug-Ins/HAL/VirtualAudio.plugin),
 * through which everything in iOS is routed. It knows an iPhone's own devices by their names
 * (their UIDs) and makes a port of each: "Speaker" becomes the speaker port, the route an iPhone
 * with nothing plugged in plays through, with a volume, the volume display and the place in
 * Control Center that go with it. So this presents four devices under those names:
 *
 *   "Speaker"   a stereo output whose samples are written to /dev/annibale-audio, where the
 *               kernel takes them to whatever can play them (see sys/annibale_audio.h), and a
 *               stereo input that is always silent (on an iPhone: what the amplifiers measure)
 *   "Hawking"   one silent input and nothing else. The virtual audio device will not build the
 *               speaker route without a second virtual device of its own (its type 'vhaw', a
 *               mandatory companion of the default one in the iPhone X's routing tables) whose
 *               only port is this input; without it everything stays on the null port.
 *   "Actuator"  one output of two channels: the iPhone's Taptic Engine, on which iOS plays its
 *               haptics as waveforms (through the chain 'd22_actuator_general'); its samples go to
 *               the kernel's motor driver, /dev/annibale-haptic (see actuator_write())
 *   "Codec"     one input of one channel: on an iPhone, the audio codec that the built-in
 *               microphones are on, of which the virtual audio device makes the built-in microphone
 *               port; its samples come from the kernel, /dev/annibale-mic (the phone's main
 *               microphone, boot-arg mic=4), which listens only while this input runs (see codec_read())
 *
 * CoreAudio's own null device ("Null_Device", described in the framework's Info.plist, playing
 * into nowhere) stays as it is: it is the only device the virtual audio device takes while it
 * starts, and ours are taken a moment later, when it says it allows all devices.
 *
 * What is played through the speaker port passes the iPhone X's chain of effects for its own
 * speakers first ('d22_speaker_general', from /Library/Audio/Tunings/D22: equalisers,
 * compressors, speaker protection), at the volume iOS has set.
 *
 * The device has no clock but the system's: it claims to play exactly ANNIBALE_AUDIO_RATE frames
 * a second of mach_absolute_time(), and the HAL's I/O thread paces itself by that.
 *
 * The speaker's output has a volume control, as the iPhone's own speaker has: what is set on it
 * goes to the kernel (ioctl ANNIBALE_AUDIO_SET_VOLUME), which sets the amplifiers' level by it -- on
 * the phone, so far under the loudest it allows. Its scale is 48 dB in a straight line of
 * decibels, 3 dB for each of iOS's sixteen steps; 0 is silence. What iOS does with it (the phone,
 * 15 October): the virtual audio device sets it once, to its top (0 dB), when it takes the
 * device, and leaves it there -- its routing tables keep the iPhone X's speaker in software volume
 * mode, so the volume buttons and Control Center scale the samples themselves, and at 0 what is
 * written is silence (on which the kernel keeps the amplifiers off).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <CoreAudioTypes/CoreAudioTypes.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sys/ioctl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "annibale_audio.h"

/* ---- the AudioServerPlugIn interface (macOS: CoreAudio/AudioServerPlugIn.h, AudioHardwareBase.h) ---- */

typedef UInt32 AudioObjectID;
typedef struct {
	UInt32 mSelector, mScope, mElement;
} AudioObjectPropertyAddress;
typedef struct {
	AudioStreamBasicDescription mFormat;
	AudioValueRange mSampleRateRange;
} AudioStreamRangedDescription;
typedef struct {
	UInt32 mClientID;
	pid_t mProcessID;
	Boolean mIsNativeEndian;
	CFStringRef mBundleID;
} AudioServerPlugInClientInfo;
typedef struct {
	UInt64 mIOCycleCounter;
	UInt32 mNominalIOBufferFrameSize;
	AudioTimeStamp mCurrentTime, mInputTime, mOutputTime;
	Float64 mMasterHostTicksPerFrame, mDeviceHostTicksPerFrame;
} AudioServerPlugInIOCycleInfo;

typedef struct AudioServerPlugInHostInterface AudioServerPlugInHostInterface;
typedef const AudioServerPlugInHostInterface *AudioServerPlugInHostRef;
struct AudioServerPlugInHostInterface {
	OSStatus (*PropertiesChanged)(AudioServerPlugInHostRef, AudioObjectID, UInt32, const AudioObjectPropertyAddress *);
	OSStatus (*CopyFromStorage)(AudioServerPlugInHostRef, CFStringRef, CFPropertyListRef *);
	OSStatus (*WriteToStorage)(AudioServerPlugInHostRef, CFStringRef, CFPropertyListRef);
	OSStatus (*DeleteFromStorage)(AudioServerPlugInHostRef, CFStringRef);
	OSStatus (*RequestDeviceConfigurationChange)(AudioServerPlugInHostRef, AudioObjectID, UInt64, void *);
};

typedef struct AudioServerPlugInDriverInterface AudioServerPlugInDriverInterface;
typedef AudioServerPlugInDriverInterface **AudioServerPlugInDriverRef;
struct AudioServerPlugInDriverInterface {
	void *_reserved;
	HRESULT (*QueryInterface)(void *, REFIID, LPVOID *);
	ULONG (*AddRef)(void *);
	ULONG (*Release)(void *);
	OSStatus (*Initialize)(AudioServerPlugInDriverRef, AudioServerPlugInHostRef);
	OSStatus (*CreateDevice)(AudioServerPlugInDriverRef, CFDictionaryRef, const AudioServerPlugInClientInfo *, AudioObjectID *);
	OSStatus (*DestroyDevice)(AudioServerPlugInDriverRef, AudioObjectID);
	OSStatus (*AddDeviceClient)(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo *);
	OSStatus (*RemoveDeviceClient)(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo *);
	OSStatus (*PerformDeviceConfigurationChange)(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void *);
	OSStatus (*AbortDeviceConfigurationChange)(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void *);
	Boolean (*HasProperty)(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *);
	OSStatus (*IsPropertySettable)(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, Boolean *);
	OSStatus (*GetPropertyDataSize)(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, UInt32,
	    const void *, UInt32 *);
	OSStatus (*GetPropertyData)(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, UInt32,
	    const void *, UInt32, UInt32 *, void *);
	OSStatus (*SetPropertyData)(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress *, UInt32,
	    const void *, UInt32, const void *);
	OSStatus (*StartIO)(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
	OSStatus (*StopIO)(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
	OSStatus (*GetZeroTimeStamp)(AudioServerPlugInDriverRef, AudioObjectID, UInt32, Float64 *, UInt64 *, UInt64 *);
	OSStatus (*WillDoIOOperation)(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, Boolean *, Boolean *);
	OSStatus (*BeginIOOperation)(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32,
	    const AudioServerPlugInIOCycleInfo *);
	OSStatus (*DoIOOperation)(AudioServerPlugInDriverRef, AudioObjectID, AudioObjectID, UInt32, UInt32, UInt32,
	    const AudioServerPlugInIOCycleInfo *, void *, void *);
	OSStatus (*EndIOOperation)(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32,
	    const AudioServerPlugInIOCycleInfo *);
};

#define kAudioServerPlugInTypeUUID CFUUIDGetConstantUUIDWithBytes(NULL, 0x44, 0x3A, 0xBA, 0xB8, 0xE7, 0xB3, 0x49, 0x1A, \
	    0xB9, 0x85, 0xBE, 0xB9, 0x18, 0x70, 0x30, 0xDB)
#define kAudioServerPlugInDriverInterfaceUUID CFUUIDGetConstantUUIDWithBytes(NULL, 0xEE, 0xA5, 0x77, 0x3D, 0xCC, 0x43, \
	    0x49, 0xF1, 0x8E, 0x00, 0x8F, 0x96, 0xE7, 0xD2, 0x3B, 0x17)

enum {
	kAudioHardwareUnknownPropertyError = 'who?', kAudioHardwareBadPropertySizeError = '!siz',
	kAudioHardwareIllegalOperationError = 'nope', kAudioHardwareBadObjectError = '!obj',
	kAudioHardwareUnspecifiedError = 'what',
	kAudioHardwareUnsupportedOperationError = 'unop', kAudioDeviceUnsupportedFormatError = '!dat',

	kAudioObjectPropertyScopeGlobal = 'glob', kAudioObjectPropertyScopeInput = 'inpt', kAudioObjectPropertyScopeOutput = 'outp',

	kAudioObjectClassID = 'aobj', kAudioPlugInClassID = 'aplg', kAudioDeviceClassID = 'adev', kAudioStreamClassID = 'astr',

	kAudioObjectPropertyBaseClass = 'bcls', kAudioObjectPropertyClass = 'clas', kAudioObjectPropertyOwner = 'stdv',
	kAudioObjectPropertyName = 'lnam', kAudioObjectPropertyManufacturer = 'lmak', kAudioObjectPropertyOwnedObjects = 'ownd',
	kAudioObjectPropertyCustomPropertyInfoList = 'cust',
	kAudioServerPlugInCustomPropertyDataTypeNone = 0,
	kAudioServerPlugInCustomPropertyDataTypeCFPropertyList = 'plst',
	kAudioDevicePropertyMultiChannelCaps = 'MCCs',

	kAudioPlugInPropertyBoxList = 'box#', kAudioPlugInPropertyTranslateUIDToBox = 'uidb',
	kAudioPlugInPropertyDeviceList = 'dev#', kAudioPlugInPropertyTranslateUIDToDevice = 'uidd',
	kAudioPlugInPropertyResourceBundle = 'rsrc',

	kAudioDevicePropertyDeviceUID = 'uid ', kAudioDevicePropertyModelUID = 'muid', kAudioDevicePropertyTransportType = 'tran',
	kAudioDevicePropertyRelatedDevices = 'akin', kAudioDevicePropertyClockDomain = 'clkd',
	kAudioDevicePropertyDeviceIsAlive = 'livn', kAudioDevicePropertyDeviceIsRunning = 'goin',
	kAudioDevicePropertyDeviceCanBeDefaultDevice = 'dflt', kAudioDevicePropertyDeviceCanBeDefaultSystemDevice = 'sflt',
	kAudioDevicePropertyLatency = 'ltnc', kAudioDevicePropertyStreams = 'stm#', kAudioObjectPropertyControlList = 'ctrl',
	kAudioDevicePropertySafetyOffset = 'saft', kAudioDevicePropertyNominalSampleRate = 'nsrt',
	kAudioDevicePropertyAvailableNominalSampleRates = 'nsr#', kAudioDevicePropertyIsHidden = 'hidn',
	kAudioDevicePropertyPreferredChannelsForStereo = 'dch2', kAudioDevicePropertyZeroTimeStampPeriod = 'ring',
	kAudioDevicePropertyVoiceProcessingSupported = 'pvpr',
	kAudioDevicePropertyVolumeScalar = 'volm', kAudioDevicePropertyVolumeDecibels = 'vold',
	kAudioDevicePropertyVolumeRangeDecibels = 'vdb#', kAudioDevicePropertyMute = 'mute',
	kAudioDevicePropertyDataSource = 'ssrc', kAudioDevicePropertyDataSources = 'ssc#',
	kAudioSelectorControlClassID = 'slct', kAudioDataSourceControlClassID = 'dsrc',
	kAudioSelectorControlPropertyCurrentItem = 'scci', kAudioSelectorControlPropertyAvailableItems = 'scai',
	kAudioSelectorControlPropertyItemName = 'scin', kAudioSelectorControlPropertyItemKind = 'clkk',

	kAudioStreamPropertyIsActive = 'sact', kAudioStreamPropertyDirection = 'sdir', kAudioStreamPropertyTerminalType = 'term',
	kAudioStreamPropertyStartingChannel = 'schn', kAudioStreamPropertyLatency = 'ltnc',
	kAudioStreamPropertyTapStream = 'taps',
	kAudioStreamPropertyVirtualFormat = 'sfmt', kAudioStreamPropertyAvailableVirtualFormats = 'sfma',
	kAudioStreamPropertyPhysicalFormat = 'pft ', kAudioStreamPropertyAvailablePhysicalFormats = 'pfta',

	kAudioStreamTerminalTypeSpeaker = 'spkr', kAudioStreamTerminalTypeMicrophone = 'micr',

	kAudioServerPlugInIOOperationReadInput = 'read', kAudioServerPlugInIOOperationWriteMix = 'rite',

	kAudioLevelControlClassID = 'levl', kAudioVolumeControlClassID = 'vlme',
	kAudioControlPropertyScope = 'cscp', kAudioControlPropertyElement = 'celm',
	kAudioLevelControlPropertyScalarValue = 'lcsv', kAudioLevelControlPropertyDecibelValue = 'lcdv',
	kAudioLevelControlPropertyDecibelRange = 'lcdr', kAudioLevelControlPropertyConvertScalarToDecibels = 'lcsd',
	kAudioLevelControlPropertyConvertDecibelsToScalar = 'lcds',
};

/* ---- the devices ---------------------------------------------------------------------------------- */

/*
 * Object numbers are ours to choose. A device's streams follow it: its output (if it has one),
 * then its input.
 */
enum {
	OBJECT_PLUGIN = 1,
	OBJECT_SPEAKER, OBJECT_SPEAKER_OUTPUT, OBJECT_SPEAKER_INPUT, OBJECT_SPEAKER_TAP,
	OBJECT_HAWKING, OBJECT_HAWKING_INPUT,
	OBJECT_ACTUATOR, OBJECT_ACTUATOR_OUTPUT,
	OBJECT_CODEC, OBJECT_CODEC_INPUT,
	OBJECT_SPEAKER_VOLUME,          /* the speaker output's volume control */
	OBJECT_CODEC_SOURCE,            /* the codec input's data source control: its microphones */
	OBJECT_LAST = OBJECT_CODEC_SOURCE
};

#define VOLUME_RANGE_DB         48.0    /* from the loudest the kernel allows down to the quietest step above 0 */

struct device {
	AudioObjectID object;
	CFStringRef uid;                /* the name the virtual audio device knows it by */
	AudioObjectID output, input, tap;       /* its streams; 0 = none */
	UInt32 output_channels, input_channels, tap_channels;
	/* its clock, running while anybody does I/O */
	unsigned running;               /* how many clients have started I/O */
	UInt64 anchor;                  /* mach_absolute_time() when the first of them did */
	UInt64 last_host;               /* mach_absolute_time() corresponding to d->periods */
	Float64 period_ticks_frac;      /* fractional tick remainder across timestamp periods */
	UInt64 periods;                 /* whole timestamp periods since */
	UInt64 seed;                    /* changes whenever StartIO establishes a new time line */
};

#define CODEC_INPUT_CHANNELS    4

static struct device devices[] = {
	{ .object = OBJECT_SPEAKER, .uid = CFSTR("Speaker"), .output = OBJECT_SPEAKER_OUTPUT, .input = OBJECT_SPEAKER_INPUT,
	  .tap = OBJECT_SPEAKER_TAP, .output_channels = ANNIBALE_AUDIO_CHANNELS, .input_channels = 12,
	  .tap_channels = ANNIBALE_AUDIO_CHANNELS },
	{ .object = OBJECT_HAWKING, .uid = CFSTR("Hawking"), .input = OBJECT_HAWKING_INPUT, .input_channels = 1 },
	{ .object = OBJECT_ACTUATOR, .uid = CFSTR("Actuator"), .output = OBJECT_ACTUATOR_OUTPUT, .output_channels = 2 },
	{ .object = OBJECT_CODEC, .uid = CFSTR("Codec"), .input = OBJECT_CODEC_INPUT, .input_channels = CODEC_INPUT_CHANNELS },
};
#define DEVICES                 (sizeof(devices) / sizeof(devices[0]))

#define TRANSPORT_BUILT_IN      'bltn'
/*
 * The codec's input has data sources, one for each microphone, and the virtual audio device will not
 * take a codec without them (VirtualAudio asks for kAudioDevicePropertyDataSources on its input, and
 * keeps those it knows: 'imic', 'smic', 'fmic', 'lmic', 'tmic', 'umic', 'imi1' to 'imi4'). A plug-in
 * has them as a data source control on the input, which the HAL answers those properties from. There
 * is one microphone here, at the bottom: 'imic', the iPhone's internal (bottom) one.
 */
#define MIC_SOURCE              'imic'
#define MIC_SOURCE_EXT          'emic'
#define PROP_VIRTUAL_MASTER_VOL 'vmvc'
#define MANUFACTURER            CFSTR("annibale")
/* how often a device says where its clock is, in frames (40 ms @ 48 kHz) */
#define TIMESTAMP_PERIOD        1920
#define LATENCY_SPK_DEV         3840u   /* 80 ms: 4 x 20 ms DSP in-flight */
#define LATENCY_SPK_STR         960u    /* 20 ms prefill / guard */
#define SAFETY_SPK              480u    /* 10 ms safety offset */
#define LATENCY_MIC_DEV         1920u   /* 40 ms capture ring buffer */
#define LATENCY_MIC_STR         480u    /* 10 ms capture period */
#define SAFETY_MIC              480u    /* 10 ms safety offset */

static AudioServerPlugInHostRef host;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int sink = -1;                   /* /dev/annibale-audio */
static Float64 ticks_per_frame;
static UInt64 written, refused;         /* frames since the speaker's I/O started */
static UInt64 ref_req_frames, ref_got_frames, ref_nonzero_frames;
static UInt32 ref_seen_mask;
static Boolean inactive[OBJECT_LAST + 1];       /* streams the HAL has switched off */
static Float32 volume = 1.0f;           /* the speaker's volume control, 0 to 1 (iOS sets it once it routes there) */
static UInt32 speaker_muted = 0;        /* explicit mute state on OBJECT_SPEAKER */
static UInt32 codec_source = MIC_SOURCE;
static CFDictionaryRef codec_mcc_dict = NULL;

static void
say(const char *format, ...)
{
	char line[256];
	va_list ap;
	int n;

	va_start(ap, format);
	n = vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) {
		n = sizeof(line) - 1;
	}
	write(2, line, (size_t)n);
}

/* The volume control's scale: a straight line of decibels over VOLUME_RANGE_DB. */
static Float32
scalar_to_db(Float32 scalar)
{
	scalar = scalar < 0 ? 0 : scalar > 1 ? 1 : scalar;
	return (Float32)(-VOLUME_RANGE_DB * (1.0 - scalar));
}

static Float32
db_to_scalar(Float32 db)
{
	Float32 scalar = (Float32)(1.0 + db / VOLUME_RANGE_DB);

	return scalar < 0 ? 0 : scalar > 1 ? 1 : scalar;
}

/* The volume, to the kernel. With the lock held. */
static void
volume_to_kernel(void)
{
	struct annibale_audio_volume v = {
		(uint32_t)lround(-scalar_to_db(volume) * 8),
		(speaker_muted != 0 || volume <= 0) ? 1u : 0u
	};

	if (sink < 0 || ioctl(sink, ANNIBALE_AUDIO_SET_VOLUME, &v) < 0) {
		say("annibale: audio: the volume %.3f could not be given to the kernel (%s)\n", volume, strerror(errno));
		return;
	}
	say("annibale: audio: the volume is %.3f: %s%.1f dB under the loudest\n", volume, v.muted ? "silence, " : "",
	    v.below / 8.0);
}

/* The device with this object number, or the one this stream belongs to; NULL = neither. */
static struct device *
device_of(AudioObjectID object)
{
	for (unsigned i = 0; i < DEVICES; i++) {
		if (object == devices[i].object ||
		    (object != 0 && (object == devices[i].output || object == devices[i].input || object == devices[i].tap))) {
			return &devices[i];
		}
	}
	return NULL;
}

/* The one format of a stream: 16-bit samples at ANNIBALE_AUDIO_RATE, so many channels. */
static AudioStreamBasicDescription
format_of(AudioObjectID stream)
{
	const struct device *d = device_of(stream);
	UInt32 channels = stream == d->output ? d->output_channels :
	    (d->tap != 0 && stream == d->tap) ? d->tap_channels : d->input_channels;

	return (AudioStreamBasicDescription) {
		       .mSampleRate = ANNIBALE_AUDIO_RATE, .mFormatID = kAudioFormatLinearPCM,
		       .mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked,
		       .mBytesPerPacket = 2 * channels, .mFramesPerPacket = 1, .mBytesPerFrame = 2 * channels,
		       .mChannelsPerFrame = channels, .mBitsPerChannel = 16,
	};
}

static HRESULT
query_interface(void *driver, REFIID uuid, LPVOID *interface)
{
	CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, uuid);
	Boolean ours = CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID);

	CFRelease(requested);
	if (interface == NULL || !ours) {
		return E_NOINTERFACE;
	}
	*interface = driver;            /* one driver, never freed: no counting */
	return S_OK;
}

static ULONG
add_ref(__unused void *driver)
{
	return 1;
}

static ULONG
release(__unused void *driver)
{
	return 1;
}

static void actuator_initialize(void);

static OSStatus
initialize(__unused AudioServerPlugInDriverRef driver, AudioServerPlugInHostRef the_host)
{
	mach_timebase_info_data_t timebase;

	host = the_host;
	mach_timebase_info(&timebase);
	ticks_per_frame = 1e9 * timebase.denom / timebase.numer / ANNIBALE_AUDIO_RATE;
	sink = open(ANNIBALE_AUDIO_DEVICE, O_RDWR);
	if (sink < 0) {
		sink = open(ANNIBALE_AUDIO_DEVICE, O_WRONLY);
	}
	say("annibale: audio: the speaker is with the HAL (%s: %s)\n", ANNIBALE_AUDIO_DEVICE, sink < 0 ? strerror(errno) : "open");
	if (sink >= 0) {
		pthread_mutex_lock(&lock);
		volume_to_kernel();
		pthread_mutex_unlock(&lock);
	}
	actuator_initialize();
	{
		SInt32 max_ch = CODEC_INPUT_CHANNELS;
		CFStringRef key = CFSTR("MaxInputChannelCount");
		CFNumberRef val = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &max_ch);

		if (val != NULL) {
			CFDictionaryRef d = CFDictionaryCreate(kCFAllocatorDefault,
			    (const void **)&key, (const void **)&val, 1,
			    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
			CFRelease(val);
			pthread_mutex_lock(&lock);
			if (codec_mcc_dict == NULL) {
				codec_mcc_dict = d;
			} else if (d != NULL) {
				CFRelease(d);
			}
			pthread_mutex_unlock(&lock);
		}
	}
	/* Skip VirtualAudio's [vspd] voice-recognition route (AID8021/AID8023 beam_mic_voice_recognition lacks 'fiid'). */
	CFPreferencesSetAppValue(CFSTR("DisableSpeechDetectionRoute"), kCFBooleanTrue, CFSTR("com.apple.coreaudio"));
	CFPreferencesAppSynchronize(CFSTR("com.apple.coreaudio"));
	return 0;
}

static OSStatus
create_device(__unused AudioServerPlugInDriverRef driver, __unused CFDictionaryRef description,
    __unused const AudioServerPlugInClientInfo *client, __unused AudioObjectID *object)
{
	return kAudioHardwareUnsupportedOperationError;
}

static OSStatus
destroy_device(__unused AudioServerPlugInDriverRef driver, __unused AudioObjectID object)
{
	return kAudioHardwareUnsupportedOperationError;
}

static OSStatus
device_client(__unused AudioServerPlugInDriverRef driver, __unused AudioObjectID object,
    __unused const AudioServerPlugInClientInfo *client)
{
	return 0;
}

static OSStatus
configuration_change(__unused AudioServerPlugInDriverRef driver, __unused AudioObjectID object, __unused UInt64 action,
    __unused void *info)
{
	return 0;
}

/* A property's value: `size` bytes of it, or a list with nothing in it, or (neither) no such property. */
struct value {
	UInt32 size;
	bool empty;
	bool cf;                        /* a CF object: whoever is given it gets a reference of their own */
	union {
		UInt32 words[8];
		Float64 number;
		Float32 decimal;
		CFTypeRef cf;
		AudioValueRange range;
		AudioStreamBasicDescription format;
		AudioStreamRangedDescription ranged;
	} u;
};

static inline bool
speaker_output_scope(UInt32 scope)
{
	return scope == kAudioObjectPropertyScopeOutput || scope == kAudioObjectPropertyScopeGlobal;
}

#include "audio_plugin_actuator.inc"

static struct value
property(AudioObjectID object, const AudioObjectPropertyAddress *address, UInt32 qualifier_size, const void *qualifier)
{
	UInt32 selector = address->mSelector, scope = address->mScope;
	const struct device *d = device_of(object);
	struct value v;

	memset(&v, 0, sizeof(v));
#define WORD(x)         (v.u.words[0] = (x), v.size = sizeof(UInt32))
#define LIST(x)         (v.u.words[v.size / sizeof(UInt32)] = (x), v.size += sizeof(UInt32))
#define STRING(x)       (v.u.cf = (x), v.cf = true, v.size = sizeof(CFStringRef))
#define FLOAT(x)        (v.u.decimal = (x), v.size = sizeof(Float32))
	if (object == OBJECT_SPEAKER_VOLUME) {
		switch (selector) {
		case kAudioObjectPropertyBaseClass:
			WORD(kAudioLevelControlClassID);
			break;
		case kAudioObjectPropertyClass:
			WORD(kAudioVolumeControlClassID);
			break;
		case kAudioObjectPropertyOwner:
			WORD(OBJECT_SPEAKER);
			break;
		case kAudioObjectPropertyOwnedObjects:
			v.empty = true;
			break;
		case kAudioControlPropertyScope:
			WORD(kAudioObjectPropertyScopeOutput);
			break;
		case kAudioControlPropertyElement:
			WORD(0);
			break;
		case kAudioLevelControlPropertyScalarValue:
			FLOAT(volume);
			break;
		case kAudioLevelControlPropertyDecibelValue:
			FLOAT(scalar_to_db(volume));
			break;
		case kAudioLevelControlPropertyDecibelRange:
			v.u.range.mMinimum = -VOLUME_RANGE_DB;
			v.u.range.mMaximum = 0;
			v.size = sizeof(AudioValueRange);
			break;
		case kAudioLevelControlPropertyConvertScalarToDecibels:
		case kAudioLevelControlPropertyConvertDecibelsToScalar:
			FLOAT(0);       /* (converts what it is given: get_property_data()) */
			break;
		}
		return v;
	}
	if (object == OBJECT_CODEC_SOURCE) {
		switch (selector) {
		case kAudioObjectPropertyBaseClass:
			WORD(kAudioSelectorControlClassID);
			break;
		case kAudioObjectPropertyClass:
			WORD(kAudioDataSourceControlClassID);
			break;
		case kAudioObjectPropertyOwner:
			WORD(OBJECT_CODEC);
			break;
		case kAudioObjectPropertyOwnedObjects:
			v.empty = true;
			break;
		case kAudioControlPropertyScope:
			WORD(kAudioObjectPropertyScopeInput);
			break;
		case kAudioControlPropertyElement:
			WORD(0);
			break;
		case kAudioSelectorControlPropertyCurrentItem:
			WORD(codec_source);
			break;
		case kAudioSelectorControlPropertyAvailableItems:
			LIST(MIC_SOURCE);
			LIST(MIC_SOURCE_EXT);
			break;
		case kAudioSelectorControlPropertyItemName:
			if (qualifier_size == sizeof(UInt32) && qualifier != NULL && *(const UInt32 *)qualifier == MIC_SOURCE) {
				STRING(CFSTR("Bottom"));
			} else if (qualifier_size == sizeof(UInt32) && qualifier != NULL &&
			    *(const UInt32 *)qualifier == MIC_SOURCE_EXT) {
				STRING(CFSTR("MicrophoneBuiltIn"));
			} else {
				STRING(CFSTR(""));
			}
			break;
		}
		return v;
	}
	if (object != OBJECT_PLUGIN && d == NULL) {
		return v;
	}
	switch (selector) {
	case kAudioObjectPropertyBaseClass:
		WORD(kAudioObjectClassID);
		return v;
	case kAudioObjectPropertyClass:
		WORD(object == OBJECT_PLUGIN ? kAudioPlugInClassID : object == d->object ? kAudioDeviceClassID : kAudioStreamClassID);
		return v;
	case kAudioObjectPropertyOwner:
		WORD(object == OBJECT_PLUGIN ? 0 : object == d->object ? OBJECT_PLUGIN : d->object);
		return v;
	}
	if (object == OBJECT_PLUGIN) {
		switch (selector) {
		case kAudioObjectPropertyManufacturer:
			STRING(MANUFACTURER);
			break;
		case kAudioObjectPropertyOwnedObjects:
		case kAudioPlugInPropertyDeviceList:
			for (unsigned i = 0; i < DEVICES; i++) {
				LIST(devices[i].object);
			}
			break;
		case kAudioPlugInPropertyBoxList:
			v.empty = true;
			break;
		case kAudioPlugInPropertyTranslateUIDToBox:
			WORD(0);
			break;
		case kAudioPlugInPropertyTranslateUIDToDevice:
			WORD(0);
			for (unsigned i = 0; i < DEVICES; i++) {
				if (qualifier_size == sizeof(CFStringRef) && qualifier != NULL && *(const CFStringRef *)qualifier != NULL &&
				    CFEqual(*(const CFStringRef *)qualifier, devices[i].uid)) {
					WORD(devices[i].object);
				}
			}
			break;
		case kAudioPlugInPropertyResourceBundle:
			STRING(CFSTR(""));
			break;
		}
	} else if (object == d->object) {
		switch (selector) {
		case kAudioObjectPropertyManufacturer:
			STRING(MANUFACTURER);
			break;
		case kAudioObjectPropertyName:
		case kAudioDevicePropertyDeviceUID:
		case kAudioDevicePropertyModelUID:
			STRING(d->uid);
			break;
		case kAudioDevicePropertyTransportType:
			WORD(TRANSPORT_BUILT_IN);
			break;
		case kAudioDevicePropertyRelatedDevices:
			WORD(d->object);
			break;
		case kAudioDevicePropertyClockDomain:
		case kAudioDevicePropertyIsHidden:
			WORD(0);
			break;
		case kAudioDevicePropertyLatency:
			if (d->object == OBJECT_SPEAKER && scope != kAudioObjectPropertyScopeInput) {
				WORD(LATENCY_SPK_DEV);
			} else if (d->object == OBJECT_CODEC && scope != kAudioObjectPropertyScopeOutput) {
				WORD(LATENCY_MIC_DEV);
			} else {
				WORD(0);
			}
			break;
		case kAudioDevicePropertySafetyOffset:
			if (d->object == OBJECT_SPEAKER && scope != kAudioObjectPropertyScopeInput) {
				WORD(SAFETY_SPK);
			} else if (d->object == OBJECT_CODEC && scope != kAudioObjectPropertyScopeOutput) {
				WORD(SAFETY_MIC);
			} else {
				WORD(0);
			}
			break;
		case kAudioDevicePropertyVoiceProcessingSupported:
			if (d->object == OBJECT_SPEAKER || d->object == OBJECT_CODEC) {
				WORD(1);
			}
			break;
		case kAudioDevicePropertyDeviceIsAlive:
			WORD(1);
			break;
		case kAudioDevicePropertyDeviceCanBeDefaultDevice:
		case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
			WORD(scope == kAudioObjectPropertyScopeInput ? d->input != 0 : d->output != 0);
			break;
		case kAudioDevicePropertyVolumeScalar:
		case PROP_VIRTUAL_MASTER_VOL:
			if (d->object == OBJECT_SPEAKER && speaker_output_scope(scope)) {
				FLOAT(volume);
			}
			break;
		case kAudioDevicePropertyVolumeDecibels:
			if (d->object == OBJECT_SPEAKER && speaker_output_scope(scope)) {
				FLOAT(scalar_to_db(volume));
			}
			break;
		case kAudioDevicePropertyVolumeRangeDecibels:
			if (d->object == OBJECT_SPEAKER && speaker_output_scope(scope)) {
				v.u.range.mMinimum = -VOLUME_RANGE_DB;
				v.u.range.mMaximum = 0;
				v.size = sizeof(AudioValueRange);
			}
			break;
		case kAudioDevicePropertyMute:
			if (d->object == OBJECT_SPEAKER && speaker_output_scope(scope)) {
				WORD(speaker_muted);
			}
			break;
		case kAudioDevicePropertyDataSource:
			if (d->object == OBJECT_CODEC) {
				WORD(codec_source);
			}
			break;
		case kAudioDevicePropertyDataSources:
			if (d->object == OBJECT_CODEC) {
				LIST(MIC_SOURCE);
				LIST(MIC_SOURCE_EXT);
			}
			break;
		case kAudioObjectPropertyCustomPropertyInfoList:
			if (d->object == OBJECT_CODEC && scope == kAudioObjectPropertyScopeGlobal) {
				LIST(kAudioDevicePropertyMultiChannelCaps);
				LIST(kAudioServerPlugInCustomPropertyDataTypeCFPropertyList);
				LIST(kAudioServerPlugInCustomPropertyDataTypeNone);
			}
			break;
		case kAudioDevicePropertyMultiChannelCaps:
			if (d->object == OBJECT_CODEC && scope == kAudioObjectPropertyScopeGlobal && codec_mcc_dict != NULL) {
				v.u.cf = codec_mcc_dict;
				v.cf = true;
				v.size = sizeof(CFDictionaryRef);
			}
			break;
		case kAudioDevicePropertyDeviceIsRunning:
			WORD(d->running != 0);
			break;
		case kAudioObjectPropertyOwnedObjects:
		case kAudioDevicePropertyStreams:
			/* the streams of one direction, or of both (and the speaker's volume control, which it owns) */
			if (scope != kAudioObjectPropertyScopeInput && d->output != 0) {
				LIST(d->output);
			}
			if (scope != kAudioObjectPropertyScopeOutput && d->input != 0) {
				LIST(d->input);
			}
			if (scope != kAudioObjectPropertyScopeOutput && d->tap != 0) {
				LIST(d->tap);
			}
			if (selector == kAudioObjectPropertyOwnedObjects && d->object == OBJECT_SPEAKER) {
				LIST(OBJECT_SPEAKER_VOLUME);
			}
			if (selector == kAudioObjectPropertyOwnedObjects && d->object == OBJECT_CODEC && scope != kAudioObjectPropertyScopeOutput) {
				LIST(OBJECT_CODEC_SOURCE);
			}
			v.empty = v.size == 0;
			break;
		case kAudioObjectPropertyControlList:
			if (d->object == OBJECT_SPEAKER) {
				LIST(OBJECT_SPEAKER_VOLUME);
			}
			if (d->object == OBJECT_CODEC) {
				LIST(OBJECT_CODEC_SOURCE);
			}
			v.empty = v.size == 0;
			break;
		case kAudioDevicePropertyNominalSampleRate:
			v.u.number = ANNIBALE_AUDIO_RATE;
			v.size = sizeof(Float64);
			break;
		case kAudioDevicePropertyAvailableNominalSampleRates:
			v.u.range.mMinimum = v.u.range.mMaximum = ANNIBALE_AUDIO_RATE;
			v.size = sizeof(AudioValueRange);
			break;
		case kAudioDevicePropertyPreferredChannelsForStereo:
			v.u.words[0] = 1;
			v.u.words[1] = 2;
			v.size = 2 * sizeof(UInt32);
			break;
		case kAudioDevicePropertyZeroTimeStampPeriod:
			WORD(TIMESTAMP_PERIOD);
			break;
		case kAudioDevicePropertyClockIsStable:
			WORD(1);
			break;
		case kAudioDevicePropertyClockAlgorithm:
			WORD(kAudioDeviceClockAlgorithmRaw);
			break;
		}
		if (v.size == 0 && !v.empty && d->object == OBJECT_ACTUATOR) {
			(void)actuator_device_property(address, &v);
		}
	} else {
		bool is_input = (object == d->input || (d->tap != 0 && object == d->tap));

		switch (selector) {
		case kAudioStreamPropertyIsActive:
			WORD(!inactive[object]);
			break;
		case kAudioStreamPropertyDirection:
			WORD(is_input);
			break;
		case kAudioStreamPropertyTerminalType:
			WORD(is_input ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeSpeaker);
			break;
		case kAudioStreamPropertyStartingChannel:
			WORD((d->tap != 0 && object == d->tap) ? (1 + d->input_channels) : 1);
			break;
		case kAudioStreamPropertyTapStream:
			if (scope == kAudioObjectPropertyScopeGlobal && d->object == OBJECT_SPEAKER && is_input) {
				WORD(object == d->tap ? 1u : 0u);
			}
			break;
		case kAudioStreamPropertyLatency:
			WORD(object == OBJECT_SPEAKER_OUTPUT ? LATENCY_SPK_STR :
			    object == OBJECT_CODEC_INPUT ? LATENCY_MIC_STR : 0);
			break;
		case kAudioStreamPropertyVirtualFormat:
		case kAudioStreamPropertyPhysicalFormat:
			v.u.format = format_of(object);
			v.size = sizeof(AudioStreamBasicDescription);
			break;
		case kAudioStreamPropertyAvailableVirtualFormats:
		case kAudioStreamPropertyAvailablePhysicalFormats:
			v.u.ranged.mFormat = format_of(object);
			v.u.ranged.mSampleRateRange.mMinimum = v.u.ranged.mSampleRateRange.mMaximum = ANNIBALE_AUDIO_RATE;
			v.size = sizeof(AudioStreamRangedDescription);
			break;
		}
	}
#undef WORD
#undef LIST
#undef STRING
#undef FLOAT
	return v;
}

/*
 * What the HAL (or the virtual audio device through it) asks of an object that it does not have,
 * the first times for each object, selector and scope: what a device it will not take may lack.
 */
#define UNKNOWN_TOLD            64
static UInt32 unknown_told[UNKNOWN_TOLD][3];
static unsigned unknown_count;

static void
unknown(AudioObjectID object, const AudioObjectPropertyAddress *address)
{
	UInt32 s = address->mSelector, c = address->mScope;

	for (unsigned i = 0; i < unknown_count; i++) {
		if (unknown_told[i][0] == object && unknown_told[i][1] == s && unknown_told[i][2] == c) {
			return;
		}
	}
	if (unknown_count >= UNKNOWN_TOLD) {
		return;
	}
	unknown_told[unknown_count][0] = object;
	unknown_told[unknown_count][1] = s;
	unknown_told[unknown_count][2] = c;
	unknown_count++;
	say("annibale: audio: asked of object %u (%s) what it does not have: '%c%c%c%c' (%#x), scope '%c%c%c%c', element %u\n",
	    (unsigned)object, device_of(object) ? CFStringGetCStringPtr(device_of(object)->uid, kCFStringEncodingUTF8) : "-",
	    (int)(s >> 24 & 0xff), (int)(s >> 16 & 0xff), (int)(s >> 8 & 0xff), (int)(s & 0xff), (unsigned)s,
	    (int)(c >> 24 & 0xff), (int)(c >> 16 & 0xff), (int)(c >> 8 & 0xff), (int)(c & 0xff), (unsigned)address->mElement);
}

static Boolean
has_property(__unused AudioServerPlugInDriverRef driver, AudioObjectID object, __unused pid_t client,
    const AudioObjectPropertyAddress *address)
{
	struct value v;

	if (address == NULL) {
		return false;
	}
	v = property(object, address, 0, NULL);
	if (v.size == 0 && !v.empty) {
		unknown(object, address);
	}
	return v.size != 0 || v.empty;
}

static OSStatus
is_property_settable(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client,
    const AudioObjectPropertyAddress *address, Boolean *settable)
{
	const struct device *d = device_of(object);

	if (address == NULL || settable == NULL || !has_property(driver, object, client, address)) {
		return kAudioHardwareUnknownPropertyError;
	}
	/* the rate and the formats can be "set", to the ones there are; the volume can be set */
	if (object == OBJECT_SPEAKER_VOLUME) {
		*settable = address->mSelector == kAudioLevelControlPropertyScalarValue ||
		    address->mSelector == kAudioLevelControlPropertyDecibelValue;
	} else if (object == OBJECT_CODEC_SOURCE) {
		*settable = address->mSelector == kAudioSelectorControlPropertyCurrentItem;
	} else if (object == OBJECT_PLUGIN) {
		*settable = false;
	} else if (object == d->object) {
		if (!actuator_is_property_settable(object, address, settable)) {
			*settable = address->mSelector == kAudioDevicePropertyNominalSampleRate ||
			    (d->object == OBJECT_SPEAKER && speaker_output_scope(address->mScope) &&
			    (address->mSelector == kAudioDevicePropertyVolumeScalar ||
			    address->mSelector == PROP_VIRTUAL_MASTER_VOL ||
			    address->mSelector == kAudioDevicePropertyVolumeDecibels ||
			    address->mSelector == kAudioDevicePropertyMute)) ||
			    (d->object == OBJECT_CODEC && address->mSelector == kAudioDevicePropertyDataSource);
		}
	} else {
		*settable = address->mSelector == kAudioStreamPropertyIsActive ||
		    address->mSelector == kAudioStreamPropertyVirtualFormat || address->mSelector == kAudioStreamPropertyPhysicalFormat;
	}
	return 0;
}

static OSStatus
get_property_data_size(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client,
    const AudioObjectPropertyAddress *address, UInt32 qualifier_size, const void *qualifier, UInt32 *size)
{
	if (address == NULL || size == NULL || !has_property(driver, object, client, address)) {
		return object < OBJECT_PLUGIN || object > OBJECT_LAST ? kAudioHardwareBadObjectError : kAudioHardwareUnknownPropertyError;
	}
	*size = property(object, address, qualifier_size, qualifier).size;
	return 0;
}

static OSStatus
get_property_data(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client,
    const AudioObjectPropertyAddress *address, UInt32 qualifier_size, const void *qualifier, UInt32 room, UInt32 *size,
    void *data)
{
	struct value v;

	if (address == NULL || size == NULL || data == NULL || !has_property(driver, object, client, address)) {
		return object < OBJECT_PLUGIN || object > OBJECT_LAST ? kAudioHardwareBadObjectError : kAudioHardwareUnknownPropertyError;
	}
	if (object == OBJECT_SPEAKER_VOLUME && (address->mSelector == kAudioLevelControlPropertyConvertScalarToDecibels ||
	    address->mSelector == kAudioLevelControlPropertyConvertDecibelsToScalar)) {
		/* what is in the buffer, converted where it is */
		if (room < sizeof(Float32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		*(Float32 *)data = address->mSelector == kAudioLevelControlPropertyConvertScalarToDecibels ?
		    scalar_to_db(*(Float32 *)data) : db_to_scalar(*(Float32 *)data);
		*size = sizeof(Float32);
		return 0;
	}
	pthread_mutex_lock(&lock);
	v = property(object, address, qualifier_size, qualifier);
	if (v.size > room) {
		/* a list may be asked for in part; anything else must fit */
		if (address->mSelector != kAudioObjectPropertyOwnedObjects && address->mSelector != kAudioDevicePropertyStreams &&
		    address->mSelector != kAudioPlugInPropertyDeviceList) {
			pthread_mutex_unlock(&lock);
			return kAudioHardwareBadPropertySizeError;
		}
		v.size = room - room % sizeof(UInt32);
	}
	memcpy(data, &v.u, v.size);
	if (v.cf) {
		CFRetain(v.u.cf);
	}
	pthread_mutex_unlock(&lock);
	*size = v.size;
	return 0;
}

static OSStatus
set_property_data(AudioServerPlugInDriverRef driver, AudioObjectID object, pid_t client,
    const AudioObjectPropertyAddress *address, __unused UInt32 qualifier_size, __unused const void *qualifier, UInt32 size,
    const void *data)
{
	Boolean settable = false;
	bool actuator_handled = false;

	if (address == NULL || data == NULL || is_property_settable(driver, object, client, address, &settable) != 0) {
		return kAudioHardwareUnknownPropertyError;
	}
	if (!settable) {
		return kAudioHardwareIllegalOperationError;
	}
	{
		OSStatus actuator_status = actuator_set_property_data(object, address, size, data, &actuator_handled);
		if (actuator_handled) {
			return actuator_status;
		}
	}
	if (object == OBJECT_SPEAKER_VOLUME ||
	    (object == OBJECT_SPEAKER && (address->mSelector == kAudioDevicePropertyVolumeScalar ||
	    address->mSelector == PROP_VIRTUAL_MASTER_VOL ||
	    address->mSelector == kAudioDevicePropertyVolumeDecibels))) {
		AudioObjectPropertyAddress changed[2] = {
			{ kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, 0 },
			{ kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, 0 },
		};
		Float32 wanted;

		if (size != sizeof(Float32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		wanted = *(const Float32 *)data;
		wanted = (address->mSelector == kAudioLevelControlPropertyDecibelValue ||
		    address->mSelector == kAudioDevicePropertyVolumeDecibels) ? db_to_scalar(wanted) :
		    wanted < 0 ? 0 : wanted > 1 ? 1 : wanted;
		pthread_mutex_lock(&lock);
		volume = wanted;
		volume_to_kernel();
		pthread_mutex_unlock(&lock);
		if (host != NULL) {
			AudioObjectPropertyAddress dev_changed[3] = {
				{ kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 0 },
				{ PROP_VIRTUAL_MASTER_VOL, kAudioObjectPropertyScopeOutput, 0 },
				{ kAudioDevicePropertyVolumeDecibels, kAudioObjectPropertyScopeOutput, 0 },
			};
			host->PropertiesChanged(host, OBJECT_SPEAKER_VOLUME, 2, changed);
			host->PropertiesChanged(host, OBJECT_SPEAKER, 3, dev_changed);
		}
		return 0;
	}
	if (object == OBJECT_SPEAKER && address->mSelector == kAudioDevicePropertyMute) {
		AudioObjectPropertyAddress mute_changed = {
			kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0
		};

		if (size != sizeof(UInt32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		pthread_mutex_lock(&lock);
		speaker_muted = *(const UInt32 *)data != 0 ? 1u : 0u;
		volume_to_kernel();
		pthread_mutex_unlock(&lock);
		if (host != NULL) {
			host->PropertiesChanged(host, OBJECT_SPEAKER, 1, &mute_changed);
		}
		return 0;
	}
	if (object == OBJECT_CODEC_SOURCE ||
	    (object == OBJECT_CODEC && address->mSelector == kAudioDevicePropertyDataSource)) {
		if (size != sizeof(UInt32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		UInt32 src = *(const UInt32 *)data;
		if (src != MIC_SOURCE && src != MIC_SOURCE_EXT) {
			return kAudioHardwareIllegalOperationError;
		}
		pthread_mutex_lock(&lock);
		codec_source = src;
		pthread_mutex_unlock(&lock);
		return 0;
	}
	if (address->mSelector == kAudioStreamPropertyIsActive) {
		if (size != sizeof(UInt32)) {
			return kAudioHardwareBadPropertySizeError;
		}
		pthread_mutex_lock(&lock);
		inactive[object] = *(const UInt32 *)data == 0;
		pthread_mutex_unlock(&lock);
		return 0;
	}
	if (address->mSelector == kAudioDevicePropertyNominalSampleRate) {
		return size == sizeof(Float64) && *(const Float64 *)data == ANNIBALE_AUDIO_RATE ? 0 : kAudioDeviceUnsupportedFormatError;
	}
	/* a format: the one we have, or nothing */
	if (size != sizeof(AudioStreamBasicDescription)) {
		return kAudioHardwareBadPropertySizeError;
	} else {
		const AudioStreamBasicDescription *wanted = data, format = format_of(object);

		return wanted->mSampleRate == format.mSampleRate && wanted->mFormatID == format.mFormatID &&
		       wanted->mChannelsPerFrame == format.mChannelsPerFrame && wanted->mBitsPerChannel == format.mBitsPerChannel &&
		       (wanted->mFormatFlags & kAudioFormatFlagIsSignedInteger) ? 0 : kAudioDeviceUnsupportedFormatError;
	}
}

/*
 * The microphone (the device "Codec"): /dev/annibale-mic is open while the input runs, and the kernel
 * listens only while it is open. A read gives what has come and never waits; what it does not
 * give is silence. Said when it starts and stops, with how much came.
 */
static int mic = -1;
static pthread_mutex_t mic_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mic_drain_cond = PTHREAD_COND_INITIALIZER;
static int mic_active_readers = 0;
static int mic_closing = 0;
static UInt64 mic_frames, mic_heard, mic_short;
static int mic_peak;

static void
codec_open(void)
{
	const char *dev_path = "/dev/annibale-mic";
	int new_fd = open(dev_path, O_RDONLY | O_NONBLOCK);
	if (new_fd < 0) {
		dev_path = ANNIBALE_AUDIO_DEVICE;
		new_fd = open(dev_path, O_RDONLY | O_NONBLOCK);
	}
	pthread_mutex_lock(&mic_lock);
	mic_closing = 0;
	mic = new_fd;
	mic_frames = mic_heard = mic_short = 0;
	mic_peak = 0;
	pthread_mutex_unlock(&mic_lock);
	say("annibale: audio: the microphone is listened to (%s: %s)\n", dev_path, new_fd < 0 ? strerror(errno) : "open");
}

static void
codec_close(void)
{
	int old_mic;
	UInt64 mf, mh, ms;
	int mp;

	pthread_mutex_lock(&mic_lock);
	mic_closing = 1;
	while (mic_active_readers > 0) {
		pthread_cond_wait(&mic_drain_cond, &mic_lock);
	}
	old_mic = mic;
	mic = -1;
	mic_closing = 0;
	mf = mic_frames;
	mh = mic_heard;
	ms = mic_short;
	mp = mic_peak;
	pthread_mutex_unlock(&mic_lock);
	say("annibale: audio: the microphone stops: %llu.%02llu s asked for, %llu.%02llu s of it from the kernel (peak %d of 32768), "
	    "%llu reads short\n", mf / ANNIBALE_AUDIO_RATE, mf % ANNIBALE_AUDIO_RATE * 100 / ANNIBALE_AUDIO_RATE,
	    mh / ANNIBALE_AUDIO_RATE, mh % ANNIBALE_AUDIO_RATE * 100 / ANNIBALE_AUDIO_RATE, mp, ms);
	if (old_mic >= 0) {
		close(old_mic);
	}
}

static void
codec_read(int16_t *samples, UInt32 frames)
{
	int fd = -1;
	UInt32 have = 0;
	int local_peak = 0;

	memset(samples, 0, (size_t)frames * 2 * CODEC_INPUT_CHANNELS);
	pthread_mutex_lock(&mic_lock);
	if (mic >= 0 && !mic_closing) {
		fd = mic;
		mic_active_readers++;
	}
	pthread_mutex_unlock(&mic_lock);

	while (fd >= 0 && have < frames) {
		int16_t mono[512];
		UInt32 want = frames - have;
		ssize_t got;

		if (want > 512) {
			want = 512;
		}
		got = read(fd, mono, (size_t)want * 2);
		if (got <= 0) {
			break;
		}
		UInt32 n = (UInt32)got / 2;
		for (UInt32 i = 0; i < n; i++) {
			int v = mono[i] < 0 ? -mono[i] : mono[i];
			UInt32 base = (have + i) * CODEC_INPUT_CHANNELS;

			samples[base + 0] = mono[i];
			samples[base + 1] = mono[i];
			samples[base + 2] = mono[i];
			samples[base + 3] = mono[i];
			local_peak = v > local_peak ? v : local_peak;
		}
		have += n;
		if (n < want) {
			break;
		}
	}

	if (fd >= 0) {
		pthread_mutex_lock(&mic_lock);
		if (--mic_active_readers == 0 && mic_closing) {
			pthread_cond_broadcast(&mic_drain_cond);
		}
		if (have > 0 && mic_heard == 0) {
			say("annibale: audio: the microphone's first samples, %llu.%02llu s after the input started\n",
			    mic_frames / ANNIBALE_AUDIO_RATE, mic_frames % ANNIBALE_AUDIO_RATE * 100 / ANNIBALE_AUDIO_RATE);
		}
		if (local_peak > mic_peak) {
			mic_peak = local_peak;
		}
		if (have < frames) {
			mic_short += mic_heard > 0;
		}
		mic_frames += frames;
		mic_heard += have;
		pthread_mutex_unlock(&mic_lock);
	}
}

static OSStatus
start_io(__unused AudioServerPlugInDriverRef driver, AudioObjectID object, __unused UInt32 client)
{
	struct device *d = device_of(object);

	if (d == NULL || object != d->object) {
		return kAudioHardwareBadObjectError;
	}
	pthread_mutex_lock(&lock);
	if (d->running++ == 0) {
		UInt64 now = mach_absolute_time();
		d->anchor = now;
		d->last_host = now;
		d->period_ticks_frac = 0.0;
		d->periods = 0;
		d->seed++;
		if (d->object == OBJECT_SPEAKER) {
			written = refused = 0;
			__atomic_store_n(&ref_req_frames, 0ULL, __ATOMIC_RELAXED);
			__atomic_store_n(&ref_got_frames, 0ULL, __ATOMIC_RELAXED);
			__atomic_store_n(&ref_nonzero_frames, 0ULL, __ATOMIC_RELAXED);
			say("annibale: audio: playing\n");
		}
		if (d->object == OBJECT_CODEC) {
			codec_open();
		}
	}
	pthread_mutex_unlock(&lock);
	return 0;
}

static OSStatus
stop_io(__unused AudioServerPlugInDriverRef driver, AudioObjectID object, __unused UInt32 client)
{
	struct device *d = device_of(object);

	if (d == NULL || object != d->object) {
		return kAudioHardwareBadObjectError;
	}
	pthread_mutex_lock(&lock);
	if (d->running != 0 && --d->running == 0) {
		if (d->object == OBJECT_CODEC) {
			codec_close();
		} else if (d->object == OBJECT_SPEAKER) {
			UInt64 r_req = __atomic_load_n(&ref_req_frames, __ATOMIC_RELAXED);
			UInt64 r_got = __atomic_load_n(&ref_got_frames, __ATOMIC_RELAXED);
			UInt64 r_nz = __atomic_load_n(&ref_nonzero_frames, __ATOMIC_RELAXED);
			say("annibale: audio: stopped after %llu.%02llu s (%llu frames not taken by %s)\n", written / ANNIBALE_AUDIO_RATE,
			    written % ANNIBALE_AUDIO_RATE * 100 / ANNIBALE_AUDIO_RATE, refused, ANNIBALE_AUDIO_DEVICE);
			if (r_req > 0) {
				say("annibale: audio: speaker ref stats: req=%llu got=%llu nonzero=%llu\n", r_req, r_got, r_nz);
			}
		}
	}
	pthread_mutex_unlock(&lock);
	return 0;
}

/* Where the device's clock was last at a multiple of TIMESTAMP_PERIOD frames, and when. */
static OSStatus
get_zero_time_stamp(__unused AudioServerPlugInDriverRef driver, AudioObjectID object, __unused UInt32 client,
    Float64 *sample_time, UInt64 *host_time, UInt64 *seed)
{
	Float64 ticks_per_period = ticks_per_frame * TIMESTAMP_PERIOD;
	UInt64 now = mach_absolute_time();
	struct device *d = device_of(object);

	if (d == NULL) {
		return kAudioHardwareBadObjectError;
	}
	pthread_mutex_lock(&lock);
	if (d->anchor == 0) {
		d->anchor = now;
		d->last_host = now;
		d->period_ticks_frac = 0.0;
		d->periods = 0;
		if (d->seed == 0) {
			d->seed = 1;
		}
	} else if (now > d->last_host && ticks_per_period > 0.0) {
		UInt64 dt = now - d->last_host;
		if ((Float64)dt >= ticks_per_period) {
			UInt64 steps = (UInt64)((Float64)dt / ticks_per_period);
			if (steps > 8) {
				Float64 adv = (Float64)steps * ticks_per_period + d->period_ticks_frac;
				UInt64 adv_i = (UInt64)adv;
				if (adv_i > dt) {
					adv_i = dt;
					d->period_ticks_frac = 0.0;
				} else {
					Float64 nf = adv - (Float64)adv_i;
					d->period_ticks_frac = (nf >= 0.0 && nf < 1.0) ? nf : 0.0;
				}
				d->last_host += adv_i;
				d->periods += steps;
			} else {
				for (UInt64 k = 0; k < steps; k++) {
					Float64 adv = ticks_per_period + d->period_ticks_frac;
					UInt64 adv_i = (UInt64)adv;
					UInt64 rem = (now > d->last_host) ? (now - d->last_host) : 0ULL;
					if (adv_i > rem) {
						adv_i = rem;
						d->period_ticks_frac = 0.0;
					} else {
						Float64 nf = adv - (Float64)adv_i;
						d->period_ticks_frac = (nf >= 0.0 && nf < 1.0) ? nf : 0.0;
					}
					d->last_host += adv_i;
					d->periods++;
				}
			}
		}
	}
	*sample_time = (Float64)d->periods * TIMESTAMP_PERIOD;
	*host_time = d->last_host;
	*seed = d->seed ? d->seed : 1;
	pthread_mutex_unlock(&lock);
	return 0;
}

static OSStatus
will_do_io_operation(__unused AudioServerPlugInDriverRef driver, __unused AudioObjectID object, __unused UInt32 client,
    UInt32 operation, Boolean *will_do, Boolean *in_place)
{
	*will_do = operation == kAudioServerPlugInIOOperationReadInput || operation == kAudioServerPlugInIOOperationWriteMix;
	*in_place = true;
	return 0;
}

static OSStatus
begin_end_io_operation(__unused AudioServerPlugInDriverRef driver, __unused AudioObjectID object, __unused UInt32 client,
    __unused UInt32 operation, __unused UInt32 frames, __unused const AudioServerPlugInIOCycleInfo *cycle)
{
	return 0;
}

static void
speaker_ref_read(AudioObjectID stream, int16_t *dst, UInt32 frames, UInt32 ch)
{
	UInt32 bit = (stream == OBJECT_SPEAKER_TAP) ? 1u : 2u;
	if ((__atomic_fetch_or(&ref_seen_mask, bit, __ATOMIC_RELAXED) & bit) == 0u) {
		say("annibale: audio: speaker ref read active on stream %u (%u ch, %u frames)\n",
		    (unsigned)stream, (unsigned)ch, (unsigned)frames);
	}
	memset(dst, 0, (size_t)frames * 2 * ch);
	__atomic_add_fetch(&ref_req_frames, (UInt64)frames, __ATOMIC_RELAXED);
	int fd = __atomic_load_n(&sink, __ATOMIC_RELAXED);
	if (fd < 0 || frames == 0 || ch == 0) {
		return;
	}
	UInt32 done = 0;
	UInt64 nz = 0;
	while (done < frames) {
		int16_t stereo[512 * ANNIBALE_AUDIO_CHANNELS];
		UInt32 chunk = frames - done;
		if (chunk > 512u) {
			chunk = 512u;
		}
		struct annibale_audio_ref req = { .buf = (uint64_t)(uintptr_t)stereo, .frames = chunk, .pad = 0 };
		if (ioctl(fd, ANNIBALE_AUDIO_READ_REF, &req) < 0 || req.frames == 0) {
			break;
		}
		UInt32 got = req.frames > chunk ? chunk : req.frames;
		for (UInt32 i = 0; i < got; i++) {
			int16_t l = stereo[2 * i];
			int16_t r = stereo[2 * i + 1];
			dst[(done + i) * ch + 0] = l;
			if (ch >= 2) {
				dst[(done + i) * ch + 1] = r;
			}
			if (l > 8 || l < -8 || r > 8 || r < -8) {
				nz++;
			}
		}
		done += got;
		if (got < chunk) {
			break;
		}
	}
	if (done > 0) {
		__atomic_add_fetch(&ref_got_frames, (UInt64)done, __ATOMIC_RELAXED);
	}
	if (nz > 0) {
		__atomic_add_fetch(&ref_nonzero_frames, nz, __ATOMIC_RELAXED);
	}
}

static OSStatus
do_io_operation(__unused AudioServerPlugInDriverRef driver, __unused AudioObjectID object, AudioObjectID stream,
    __unused UInt32 client, UInt32 operation, UInt32 frames, __unused const AudioServerPlugInIOCycleInfo *cycle, void *buffer,
    __unused void *secondary)
{
	const struct device *d = device_of(stream);

	if (d == NULL) {
		return kAudioHardwareBadObjectError;
	}
	if (operation == kAudioServerPlugInIOOperationReadInput && stream == OBJECT_CODEC_INPUT) {
		codec_read(buffer, frames);
	} else if (operation == kAudioServerPlugInIOOperationReadInput) {
		UInt32 ch = (d->tap != 0 && stream == d->tap) ? d->tap_channels : d->input_channels;
		if (stream == OBJECT_SPEAKER_TAP || stream == OBJECT_SPEAKER_INPUT) {
			speaker_ref_read(stream, (int16_t *)buffer, frames, ch);
		} else {
			/* Hawking's input: silence */
			memset(buffer, 0, (size_t)frames * 2 * ch);
		}
	} else if (operation == kAudioServerPlugInIOOperationWriteMix && stream == OBJECT_ACTUATOR_OUTPUT) {
		actuator_write(buffer, frames);
	} else if (operation == kAudioServerPlugInIOOperationWriteMix && stream == d->output) {
		/* Report incomplete writes to the HAL without retrying on its real-time thread. */
		size_t wanted = (size_t)frames * ANNIBALE_AUDIO_FRAME;
		ssize_t bytes = sink < 0 ? -1 : write(sink, buffer, wanted);

		written += frames;
		if (bytes < 0 || (size_t)bytes != wanted) {
			refused += frames - (bytes > 0 ? (UInt64)bytes / ANNIBALE_AUDIO_FRAME : 0);
			return kAudioHardwareUnspecifiedError;
		}
	}
	return 0;
}

static AudioServerPlugInDriverInterface interface = {
	NULL, query_interface, add_ref, release, initialize, create_device, destroy_device, device_client, device_client,
	configuration_change, configuration_change, has_property, is_property_settable, get_property_data_size,
	get_property_data, set_property_data, start_io, stop_io, get_zero_time_stamp, will_do_io_operation,
	begin_end_io_operation, do_io_operation, begin_end_io_operation,
};
static AudioServerPlugInDriverInterface *driver = &interface;

/* The factory named in the bundle's Info.plist. */
void *
AnnibaleAudio_Create(__unused CFAllocatorRef allocator, CFUUIDRef type)
{
	return CFEqual(type, kAudioServerPlugInTypeUUID) ? &driver : NULL;
}
