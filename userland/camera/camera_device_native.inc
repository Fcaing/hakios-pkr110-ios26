/* Native profile installation and completed RAW10 frame reads. Included by camera_device.c. */
#include <sys/ioctl.h>
#include <sys/stat.h>

#define CAMERA_MACRO_PROFILE    "/annibale/etc/camera/camera-macro-ov02b10.tab"
#define CAMERA_MAIN_PROFILE     "/annibale/etc/camera/camera-main-imx906.tab"
#define CAMERA_FRONT_PROFILE    "/annibale/etc/camera/camera-front-imx471.tab"
#define CAMERA_WIDE_PROFILE     "/annibale/etc/camera/camera-wide-imx355.tab"
#define CAMERA_FRONT_LEGACY     "/annibale/fw/camera-ov20b-front-mode4.tab"
#define CAMERA_PROFILE_MAX      65536u
#define PKR110_MACRO_FLAG       "/private/var/tmp/pkr110_macro_mode"

static inline uint32_t
camera_effective_sensor(uint32_t requested_sensor)
{
	if (requested_sensor == 3u) {
		const char *env = getenv("PKR110_MACRO");
		if ((env != NULL && env[0] == '1') || access(PKR110_MACRO_FLAG, F_OK) == 0) {
			return 0u;
		}
	}
	return requested_sensor;
}

static const char *
camera_profile_path_for(uint32_t sensor)
{
	switch (sensor) {
	case 0u: return CAMERA_MACRO_PROFILE;
	case 1u: return CAMERA_MAIN_PROFILE;
	case 2u: return CAMERA_FRONT_PROFILE;
	case 3u: return CAMERA_WIDE_PROFILE;
	default: return NULL;
	}
}

/* close() releases the installed profile, so every device session installs it once. */
static int
camera_native_open(uint32_t requested_sensor, struct annibale_camera_profile *profile)
{
	uint32_t sensor = camera_effective_sensor(requested_sensor);
	const char *path = camera_profile_path_for(sensor);
	struct annibale_camera_info info;
	struct stat st;
	int source = -1, device = -1, error;
	uint8_t *packet = NULL;
	size_t offset = 0, profile_bytes = 0, packet_bytes = 0;

	if (path == NULL) {
		errno = ENOTSUP;
		return -1;
	}
	source = open(path, O_RDONLY);
	if (source < 0 && sensor == 2u) {
		source = open(CAMERA_FRONT_LEGACY, O_RDONLY);
	}
	if (source < 0) {
		return -1;
	}
	if (fstat(source, &st) != 0) {
		goto fail;
	}
	if (st.st_size < (off_t)sizeof(struct annibale_camera_profile) || st.st_size > (off_t)CAMERA_PROFILE_MAX) {
		errno = EINVAL;
		goto fail;
	}
	profile_bytes = (size_t)st.st_size;
	packet_bytes = sizeof(struct annibale_camera_command) + profile_bytes;
	packet = calloc(1, packet_bytes);
	if (packet == NULL) {
		errno = ENOMEM;
		goto fail;
	}
	struct annibale_camera_command *cmd = (struct annibale_camera_command *)packet;
	cmd->command = ANNIBALE_CAMERA_PROFILE;
	cmd->bytes = (uint32_t)profile_bytes;
	uint8_t *pbytes = packet + sizeof(*cmd);

	while (offset < profile_bytes) {
		ssize_t n = read(source, pbytes + offset, profile_bytes - offset);

		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			if (n == 0) errno = EIO;
			goto fail;
		}
		offset += (size_t)n;
	}
	close(source);
	source = -1;
	memcpy(profile, pbytes, sizeof(*profile));
	if (memcmp(profile->magic, ANNIBALE_CAMERA_PROFILE_MAGIC, sizeof(profile->magic)) != 0 ||
	    profile->bytes != profile_bytes || profile->sensor != sensor) {
		errno = EINVAL;
		goto fail;
	}
	for (int tries = 0; tries < 20; tries++) {
		device = open(ANNIBALE_CAMERA_DEVICE, O_RDWR);
		if (device >= 0 || errno != EBUSY) {
			break;
		}
		usleep(25000);
	}
	if (device < 0 || ioctl(device, CAMIOC_G_INFO, &info) != 0) {
		goto fail;
	}
	if ((info.flags & ANNIBALE_CAM_INFO_FLAG_TPG_FALLBACK) != 0) {
		errno = ENOTSUP;
		goto fail;
	}
	ssize_t written = write(device, packet, packet_bytes);
	if (written != (ssize_t)packet_bytes) {
		if (written >= 0) errno = EIO;
		goto fail;
	}
	if (ioctl(device, CAMIOC_G_INFO, &info) != 0) {
		goto fail;
	}
	if ((info.flags & ANNIBALE_CAM_INFO_FLAG_NATIVE_PROFILE) == 0) {
		errno = EIO;
		goto fail;
	}
	free(packet);
	return device;

fail:
	error = errno;
	free(packet);
	if (source >= 0) close(source);
	if (device >= 0) close(device);
	errno = error;
	return -1;
}

/* Read cached rear camera EEPROM via paged CAMIOC_G_EEPROM ioctl. Returns bytes copied (0 on unavailable). */
static size_t
camera_native_read_eeprom(int device, uint8_t *out, size_t max_bytes)
{
	if (device < 0 || out == NULL || max_bytes == 0) {
		return 0;
	}
	size_t offset = 0, total = max_bytes;
	while (offset < total) {
		struct annibale_camera_eeprom req;
		memset(&req, 0, sizeof(req));
		req.offset = (uint32_t)offset;
		size_t want = total - offset;
		req.length = (uint32_t)(want > ANNIBALE_CAM_EEPROM_CHUNK ? ANNIBALE_CAM_EEPROM_CHUNK : want);
		if (ioctl(device, CAMIOC_G_EEPROM, &req) != 0) {
			return 0;
		}
		if ((req.flags & ANNIBALE_CAM_EEPROM_FLAG_VALID) == 0 || req.total_bytes == 0) {
			return 0;
		}
		if (req.total_bytes < total) {
			total = req.total_bytes;
		}
		if (req.length == 0 || req.length > ANNIBALE_CAM_EEPROM_CHUNK || offset + req.length > max_bytes) {
			break;
		}
		memcpy(out + offset, req.data, req.length);
		offset += req.length;
	}
	return offset;
}

/* A failed or HELD capture ends the worker; pixels are read only from a frame the kernel says is whole. */
static ssize_t
camera_native_frame(int device, const struct annibale_camera_profile *profile, void *buffer, size_t bytes,
    struct annibale_camera_capture *capture)
{
	memset(capture, 0, sizeof(*capture));
	if (ioctl(device, CAMIOC_CAPTURE, capture) != 0) {
		return -1;
	}
	if (!ANNIBALE_CAM_CAPTURE_HAS_FRAME(capture)) {
		errno = capture->error != 0 ? (int)capture->error : EIO;
		return -1;
	}
	size_t main_total = sizeof(struct annibale_camera_frame) + (size_t)capture->bytes;
	if (capture->width != profile->width || capture->height != profile->height ||
	    capture->stride != profile->stride || capture->bytes != (uint64_t)profile->stride * profile->height ||
	    bytes < main_total) {
		errno = EIO;
		return -1;
	}
	ssize_t n = read(device, buffer, bytes);
	if (n < (ssize_t)main_total) {
		if (n >= 0) errno = EIO;
		return -1;
	}
	const struct annibale_camera_frame *frame = buffer;
	if (memcmp(frame->magic, ANNIBALE_CAMERA_MAGIC, sizeof(frame->magic)) != 0 ||
	    frame->header_bytes != sizeof(*frame) || frame->width != profile->width || frame->height != profile->height ||
	    frame->stride != profile->stride || frame->format != 1 || frame->bayer != profile->bayer ||
	    frame->sensor != profile->sensor || frame->black > 1023 ||
	    frame->sequence != capture->sequence || frame->time != capture->time) {
		errno = EIO;
		return -1;
	}
	size_t expected = main_total;
	if ((frame->pd_flags & ANNIBALE_CAM_PD_VALID) != 0 && frame->pd_bytes > 0) {
		size_t avail = bytes - main_total;
		expected += frame->pd_bytes < avail ? frame->pd_bytes : avail;
	}
	if ((size_t)n != expected) {
		errno = EIO;
		return -1;
	}
	return n;
}
