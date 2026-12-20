/*
 * /dev/annibale-audio: the sound that iOS plays (see sys/annibale_audio.h).
 *
 * What is written goes two ways:
 *
 *   to a sink   a driver that plays it: the virtio sound device under QEMU
 *               (annibale_virtio_sound.c). On the phone there is none yet (annibale_speaker.c
 *               is where it begins).
 *
 *   into a recording, with boot-arg rec_sound=N: the first N seconds of sound are also kept
 *               in one piece of memory that is left in place when the kernel returns to the
 *               loader, which hands it to the host ("xl sound"; under QEMU, the monitor's
 *               pmemsave), where tools/sound.py makes a WAV file of it. Only what is played
 *               takes room, the silence in between does not: every write is stored with the
 *               time it was made.
 *
 *                 struct rec_header, then per write: struct rec_block, frames * 4 bytes
 *
 *               With rec_sound_fed=1 as well, the recording has instead what the speakers' guard
 *               let through (annibale_guard.c, on the phone): what reaches the amplifiers. With
 *               rec_sound_mic=1, what the main microphone hears (mic=3), in both
 *               channels.
 *
 * When the writer has stopped, a line in the log says how long it wrote, at what rate, how much
 * of it was not silence and how loud: the only way to "hear" a machine one cannot listen to.
 * (The audio server writes for as long as its device runs, a second or two beyond the sound.)
 */
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <mach/vm_param.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/annibale_audio.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <vm/vm_kern.h>

extern uint64_t kvtophys(vm_offset_t va);       /* pmap_paddr_t */

#define CHUNK_FRAMES    2048            /* keep 1080-frame HAL writes atomic */
#define QUIET_MS        500             /* no write for this long: the writer has stopped */
#define SILENCE         8               /* samples no larger than this are silence */
#define REC_MAX_SECONDS 1200            /* 220 MB */

struct rec_header {
	char     magic[8];              /* "RWSND001" */
	uint32_t rate, channels;        /* ANNIBALE_AUDIO_RATE, ANNIBALE_AUDIO_CHANNELS; the samples are 16-bit */
	uint32_t blocks;
	uint32_t reserved;
};
struct rec_block {
	uint64_t nanoseconds;           /* when it was written, since the kernel started */
	uint32_t frames;
	uint32_t reserved;
};

/* { physical address, bytes, kernel address } of the recording, for the loader: osfmk/arm64/loader_return.c */
extern uint64_t loader_sound[3];

static LCK_GRP_DECLARE(audio_lck_grp, "annibale-audio");
static LCK_MTX_DECLARE(audio_lock, &audio_lck_grp);

static annibale_audio_sink_t audio_sink;

static uint8_t *rec_base;
static bool rec_fed;                    /* boot-arg rec_sound_fed=1: what the guard let through is recorded, not what was written */
static bool rec_mic;                    /* boot-arg rec_sound_mic=1: what the microphone hears */
static uint64_t rec_size, rec_used;
static uint64_t rec_frames, rec_frames_max;

SYSCTL_DECL(_kern_annibale);

static int
annibale_sound_snapshot(__unused struct sysctl_oid *oidp, __unused void *arg1,
    __unused int arg2, struct sysctl_req *req)
{
	struct rec_header header;
	const uint8_t *data;
	size_t capacity, used;

	lck_mtx_lock(&audio_lock);
	data = rec_base;
	capacity = (size_t)rec_size;
	used = (size_t)rec_used;
	if (data != NULL) {
		memcpy(&header, data, sizeof(header));
	}
	lck_mtx_unlock(&audio_lock);

	/* Size queries report the fixed allocation size; appends only change used. */
	if (req->oldptr == USER_ADDR_NULL) {
		return SYSCTL_OUT(req, NULL, capacity);
	}
	if (data == NULL) {
		return 0;
	}
	/* Blocks below used are immutable; only the header's block count needs a private copy. */
	int error = SYSCTL_OUT(req, &header, sizeof(header));
	return error != 0 ? error : SYSCTL_OUT(req, data + sizeof(header), used - sizeof(header));
}

SYSCTL_PROC(_kern_annibale, OID_AUTO, sound_snapshot, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, annibale_sound_snapshot, "S", "Completed RWSND001 blocks; size queries return recording capacity");

/* the stretch of writing in progress */
static uint64_t stretch_first, stretch_last;    /* mach_absolute_time() of its first and its latest write */
static uint64_t stretch_frames, stretch_latest; /* frames written, and how many of them by the latest write */
static uint64_t stretch_sound, stretch_lost;    /* frames in writes that were not silence; frames the sink did not take */
static uint32_t stretch_peak;                   /* the largest sample, as an absolute value */
static uint32_t stretch_writes, stretch_min_frames, stretch_max_frames;
static uint32_t stretch_max_gap_ms, stretch_gaps_ge25, stretch_sil_drops;
static uint32_t stretch_consec_sil_frames;
static bool     stretch_saw_sound, stretch_in_sil_drop;
static thread_call_t report_call;
static bool report_armed;

static void
audio_report(__unused thread_call_param_t p0, __unused thread_call_param_t p1)
{
	uint64_t frames, latest, sound, lost, deadline, since = 0, lasted = 0;
	uint32_t loudest, writes, min_f, max_f, max_gap, gaps25, sil_drops;

	lck_mtx_lock(&audio_lock);
	absolutetime_to_nanoseconds(mach_absolute_time() - stretch_last, &since);
	if (since < QUIET_MS * NSEC_PER_MSEC) {
		/* still writing: look again later */
		clock_interval_to_deadline(2 * QUIET_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(report_call, deadline);
		lck_mtx_unlock(&audio_lock);
		return;
	}
	absolutetime_to_nanoseconds(stretch_last - stretch_first, &lasted);
	frames = stretch_frames;
	latest = stretch_latest;
	sound = stretch_sound;
	lost = stretch_lost;
	loudest = stretch_peak;
	writes = stretch_writes;
	min_f = stretch_min_frames;
	max_f = stretch_max_frames;
	max_gap = stretch_max_gap_ms;
	gaps25 = stretch_gaps_ge25;
	sil_drops = stretch_sil_drops;
	stretch_frames = stretch_sound = stretch_lost = 0;
	stretch_peak = 0;
	stretch_writes = stretch_min_frames = stretch_max_frames = 0;
	stretch_max_gap_ms = stretch_gaps_ge25 = stretch_sil_drops = 0;
	stretch_consec_sil_frames = 0;
	stretch_saw_sound = stretch_in_sil_drop = false;
	report_armed = false;
	lck_mtx_unlock(&audio_lock);

	printf("annibale-audio: %llu.%02llu s written", frames / ANNIBALE_AUDIO_RATE,
	    frames % ANNIBALE_AUDIO_RATE * 100 / ANNIBALE_AUDIO_RATE);
	if (lasted >= NSEC_PER_SEC) {
		/* what was written before the latest write took the time between the first and the latest */
		printf(" at %llu frames a second", (frames - latest) * NSEC_PER_SEC / lasted);
	}
	printf(", %llu.%02llu s of it sound, peak %u%% of full scale", sound / ANNIBALE_AUDIO_RATE,
	    sound % ANNIBALE_AUDIO_RATE * 100 / ANNIBALE_AUDIO_RATE, loudest * 100 / 32768);
	if (lost) {
		printf(", %llu ms lost (the sink was full)", lost * 1000 / ANNIBALE_AUDIO_RATE);
	}
	printf(", writes=%u f=%u..%u max_gap=%ums gaps25=%u sil_drops=%u\n",
	    writes, min_f, max_f, max_gap, gaps25, sil_drops);
}

/* With audio_lock held. */
static void
audio_record(const int16_t *frames, uint32_t count)
{
	struct rec_header *header = (struct rec_header *)(void *)rec_base;
	struct rec_block *block;
	uint64_t bytes = (uint64_t)count * ANNIBALE_AUDIO_FRAME;

	if (rec_base == NULL || rec_frames >= rec_frames_max || rec_used + sizeof(*block) + bytes > rec_size) {
		return;
	}
	block = (struct rec_block *)(void *)(rec_base + rec_used);
	absolutetime_to_nanoseconds(mach_absolute_time(), &block->nanoseconds);
	block->frames = count;
	block->reserved = 0;
	memcpy(block + 1, frames, bytes);
	rec_used += sizeof(*block) + bytes;
	rec_frames += count;
	header->blocks++;
	loader_sound[1] = rec_used;
	if (rec_frames >= rec_frames_max) {
		printf("annibale-audio: recording finished: %llu s in %u writes\n", rec_frames / ANNIBALE_AUDIO_RATE, header->blocks);
	}
}

bool
annibale_audio_recording_fed(void)
{
	return rec_fed && rec_base != NULL && rec_frames < rec_frames_max;
}

bool
annibale_audio_recording_mic(void)
{
	return rec_mic && rec_base != NULL && rec_frames < rec_frames_max;
}

/* From the speakers' feeder: what the guard let through, into the recording (rec_sound_fed=1). */
void
annibale_audio_record_fed(const int16_t *frames, uint32_t count)
{
	lck_mtx_lock(&audio_lock);
	audio_record(frames, count);
	lck_mtx_unlock(&audio_lock);
}

static void
audio_play(const int16_t *frames, uint32_t count)
{
	uint32_t loudest = 0, taken = 0;
	uint64_t deadline;

	for (uint32_t i = 0; i < count * ANNIBALE_AUDIO_CHANNELS; i++) {
		uint32_t level = frames[i] < 0 ? -(int32_t)frames[i] : frames[i];

		if (level > loudest) {
			loudest = level;
		}
	}
	lck_mtx_lock(&audio_lock);
	if (!rec_fed && !rec_mic) {
		audio_record(frames, count);
	}
	if (audio_sink != NULL) {
		taken = audio_sink(frames, count);
		stretch_lost += count - taken;
	}
	uint64_t now_abs = mach_absolute_time();
	if (stretch_frames == 0) {
		stretch_first = now_abs;
		stretch_min_frames = count;
		stretch_max_frames = count;
	} else {
		uint64_t gap_ns = 0;
		if (now_abs > stretch_last) {
			absolutetime_to_nanoseconds(now_abs - stretch_last, &gap_ns);
			uint32_t gap_ms = (uint32_t)(gap_ns / NSEC_PER_MSEC);
			if (gap_ms > stretch_max_gap_ms) {
				stretch_max_gap_ms = gap_ms;
			}
			if (gap_ms >= 25u) {
				stretch_gaps_ge25++;
			}
		}
		if (count < stretch_min_frames) stretch_min_frames = count;
		if (count > stretch_max_frames) stretch_max_frames = count;
	}
	stretch_last = now_abs;
	stretch_writes++;
	stretch_frames += count;
	stretch_latest = count;
	if (loudest > SILENCE) {
		stretch_sound += count;
		stretch_saw_sound = true;
		stretch_consec_sil_frames = 0;
		stretch_in_sil_drop = false;
	} else if (stretch_saw_sound) {
		stretch_consec_sil_frames += count;
		if (stretch_consec_sil_frames >= 1920u && !stretch_in_sil_drop) {
			stretch_in_sil_drop = true;
			stretch_sil_drops++;
		}
	}
	if (loudest > stretch_peak) {
		stretch_peak = loudest;
	}
	if (!report_armed && report_call != NULL) {
		report_armed = true;
		clock_interval_to_deadline(2 * QUIET_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(report_call, deadline);
	}
	lck_mtx_unlock(&audio_lock);
}

void
annibale_audio_set_sink(const char *name, annibale_audio_sink_t sink)
{
	lck_mtx_lock(&audio_lock);
	audio_sink = sink;
	lck_mtx_unlock(&audio_lock);
	printf("annibale-audio: sound goes to %s\n", name);
}

static int
audio_open(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
audio_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

static int
audio_write(__unused dev_t dev, struct uio *uio, __unused int ioflag)
{
	int16_t frames[CHUNK_FRAMES * ANNIBALE_AUDIO_CHANNELS];
	int error = 0;

	while (uio_resid(uio) >= ANNIBALE_AUDIO_FRAME) {
		user_ssize_t bytes = uio_resid(uio);

		if (bytes > (user_ssize_t)sizeof(frames)) {
			bytes = sizeof(frames);
		}
		bytes -= bytes % ANNIBALE_AUDIO_FRAME;
		error = uiomove((caddr_t)frames, (int)bytes, uio);
		if (error) {
			break;
		}
		audio_play(frames, (uint32_t)(bytes / ANNIBALE_AUDIO_FRAME));
	}
	return error;
}

/* the speakers' volume, as iOS sets it (sys/annibale_audio.h): kept for the sink's driver to look at */
static uint32_t volume_below, volume_generation;
static bool volume_muted;

static int
audio_ioctl(__unused dev_t dev, u_long command, caddr_t data, __unused int flags, __unused struct proc *p)
{
	if (command == ANNIBALE_AUDIO_READ_REF) {
		struct annibale_audio_ref *ref = (struct annibale_audio_ref *)(void *)data;
		uint32_t want = ref->frames > 2048u ? 2048u : ref->frames;
		uint32_t done = 0;

		if (want == 0 || ref->buf == 0) {
			ref->frames = 0;
			return 0;
		}
		while (done < want) {
			int16_t tmp[512 * ANNIBALE_AUDIO_CHANNELS];
			uint32_t chunk = want - done;
			if (chunk > 512u) {
				chunk = 512u;
			}
			uint32_t got = annibale_audio_reach_read_ref(tmp, chunk);
			if (got == 0) {
				break;
			}
			if (copyout(tmp, (user_addr_t)(ref->buf + (uint64_t)done * ANNIBALE_AUDIO_FRAME),
			    (size_t)got * ANNIBALE_AUDIO_FRAME) != 0) {
				ref->frames = done;
				return EFAULT;
			}
			done += got;
			if (got < chunk) {
				break;
			}
		}
		ref->frames = done;
		return 0;
	}
	const struct annibale_audio_volume *volume = (const struct annibale_audio_volume *)(const void *)data;

	if (command != ANNIBALE_AUDIO_SET_VOLUME) {
		return ENOTTY;
	}
	lck_mtx_lock(&audio_lock);
	volume_below = volume->below;
	volume_muted = volume->muted != 0;
	volume_generation++;
	lck_mtx_unlock(&audio_lock);
	printf("annibale-audio: the volume: %s%u.%03u dB under the loudest\n", volume->muted ? "muted; " : "", volume->below / 8,
	    volume->below % 8 * 125);
	return 0;
}

bool
annibale_audio_volume(uint32_t *below, bool *muted, uint32_t *generation)
{
	lck_mtx_lock(&audio_lock);
	*below = volume_below;
	*muted = volume_muted;
	*generation = volume_generation;
	lck_mtx_unlock(&audio_lock);
	return *generation != 0;
}

extern int annibale_mic_read(struct uio *uio, int ioflag);

static int
audio_read(__unused dev_t dev, struct uio *uio, int ioflag)
{
	return annibale_mic_read(uio, ioflag);
}

static const struct cdevsw audio_cdevsw = {
	.d_open = audio_open, .d_close = audio_close, .d_read = audio_read, .d_write = audio_write,
	.d_ioctl = audio_ioctl, .d_stop = eno_stop, .d_reset = eno_reset, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_type = 0
};

static void
audio_recording_init(void)
{
	struct rec_header *header;
	uint32_t seconds = 0, fed = 0;
	vm_offset_t memory = 0;
	uint64_t size;

	if (!PE_parse_boot_argn("rec_sound", &seconds, sizeof(seconds)) || seconds == 0) {
		return;
	}
	if (seconds > REC_MAX_SECONDS) {
		seconds = REC_MAX_SECONDS;
	}
	/* the samples, and a block header for every write of ten milliseconds or more */
	size = sizeof(*header) + (uint64_t)seconds * (ANNIBALE_AUDIO_RATE * ANNIBALE_AUDIO_FRAME + 100 * sizeof(struct rec_block));
	size = round_page(size);
	/* one piece of physical memory: the loader will send it over USB as it lies */
	if (kmem_alloc_contig(kernel_map, &memory, size, PAGE_MASK, 0, 0, KMA_KOBJECT | KMA_ZERO | KMA_DATA,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("annibale-audio: no memory for a recording of %u s (%llu MB)\n", seconds, size >> 20);
		return;
	}
	header = (struct rec_header *)memory;
	memcpy(header->magic, "RWSND001", 8);
	header->rate = ANNIBALE_AUDIO_RATE;
	header->channels = ANNIBALE_AUDIO_CHANNELS;
	rec_size = size;
	rec_used = sizeof(*header);
	rec_frames_max = (uint64_t)seconds * ANNIBALE_AUDIO_RATE;
	rec_base = (uint8_t *)memory;
	loader_sound[0] = kvtophys(memory);
	loader_sound[1] = rec_used;
	loader_sound[2] = (uint64_t)memory;
	PE_parse_boot_argn("rec_sound_fed", &fed, sizeof(fed));
	rec_fed = fed != 0;
	fed = 0;
	PE_parse_boot_argn("rec_sound_mic", &fed, sizeof(fed));
	rec_mic = fed != 0;
	printf("annibale-audio: recording the first %u s of sound%s, into %llu MB at %#llx\n", seconds,
	    rec_fed ? " as the speakers' guard lets it through" : rec_mic ? " the microphone hears (in both channels)" : "", size >> 20,
	    loader_sound[0]);
}

void
annibale_audio_init(void)
{
	annibale_reboot_probe();
	annibale_pon_log();
	int major = cdevsw_add(-1, &audio_cdevsw);

	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "annibale-audio") == NULL) {
		printf("annibale-audio: cannot create the device\n");
		return;
	}
	report_call = thread_call_allocate(audio_report, NULL);
	audio_recording_init();
	annibale_virtio_sound_init();
	annibale_haptic_init();
	annibale_buttons_init();
	annibale_battery_init();
	annibale_torch_init();
	extern void annibale_adsp_init(void);
	extern void annibale_audio_reach_init(void);
	extern void annibale_mic_init(void);
	extern void annibale_camera_init(void);
	extern void annibale_iris_init(void);
	annibale_adsp_init();
	annibale_audio_reach_init();
	annibale_mic_init();
	annibale_camera_init();
	annibale_iris_init();
	mhi_pcie_init();
	adreno8_init();                   /* boot-arg adreno8=N: the Adreno 830's stepper, on this phone (bsd/dev/adreno8.c) */
	annibale_outbox_init();            /* boot-arg outbox_mb=N: memory in one piece for kern.annibale.outbox (annibale_threads.c) */
}
