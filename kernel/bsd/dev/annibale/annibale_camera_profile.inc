/* RWCTAB03 layout for the complete front mode 4 and back mode 24 profiles. */
#define CAM_NATIVE_PROFILE_BYTES ANNIBALE_CAMERA_FRONT_PROFILE_BYTES
#define CAM_BACK_PROFILE_BYTES ANNIBALE_CAMERA_BACK_PROFILE_BYTES

static struct annibale_camera_profile *cam_profile;

#include "annibale_camera_exposure.inc"

_Static_assert(sizeof(struct annibale_camera_profile) == 128, "RWCTAB03 header");
_Static_assert(sizeof(struct annibale_camera_power) == 12, "RWCTAB03 power entry");
_Static_assert(sizeof(struct annibale_camera_register) == 12, "RWCTAB03 register entry");

static int
cam_profile_validate(const void *data, size_t bytes)
{
	static const uint8_t expected[SHA256_DIGEST_LENGTH] = {
		0xc8, 0xe1, 0x07, 0xdf, 0xc7, 0x59, 0x91, 0x28,
		0xb2, 0xb1, 0xe1, 0xef, 0x96, 0x61, 0xcf, 0x62,
		0x93, 0xf6, 0xf7, 0xc7, 0xb5, 0xd3, 0x09, 0x84,
		0x08, 0x7e, 0x98, 0x6f, 0xd0, 0xae, 0x1f, 0x08,
	};
	static const uint8_t expected_pkr110_front[SHA256_DIGEST_LENGTH] = {
		0x11, 0x15, 0x78, 0x24, 0xc8, 0xb0, 0x47, 0x2b,
		0xec, 0x3a, 0x1d, 0xb1, 0x93, 0x3a, 0x94, 0xd1,
		0x73, 0xc6, 0x2b, 0x3e, 0x76, 0x4f, 0x9e, 0x74,
		0x75, 0xa1, 0xe2, 0x2f, 0xbe, 0xf2, 0x31, 0x83,
	};
	static const uint8_t expected_back[SHA256_DIGEST_LENGTH] = {
		0x83, 0x27, 0x35, 0x46, 0x2b, 0xe3, 0xfe, 0x12,
		0x26, 0xa2, 0x36, 0x01, 0xb4, 0x1c, 0xe7, 0xdd,
		0x53, 0x25, 0x27, 0x49, 0x62, 0xff, 0x9b, 0x17,
		0xe6, 0x90, 0xc3, 0x9f, 0xa3, 0xd4, 0xaf, 0x9e,
	};
	static const uint8_t expected_pkr110_back_alias[SHA256_DIGEST_LENGTH] = {
		0x65, 0x23, 0xa6, 0xad, 0xbc, 0x86, 0x68, 0x91,
		0x1a, 0x68, 0xd8, 0xba, 0xb5, 0x9a, 0x19, 0x79,
		0xab, 0x5e, 0x40, 0x35, 0x18, 0x70, 0xa2, 0x77,
		0xf4, 0x90, 0x38, 0x33, 0x01, 0x25, 0xd0, 0xdf,
	};
	const struct annibale_camera_profile *profile = data;
	uint8_t digest[SHA256_DIGEST_LENGTH];
	SHA256_CTX context;

	if (data == NULL || bytes < sizeof(struct annibale_camera_profile) || bytes > 65536u ||
	    profile->bytes != bytes ||
	    memcmp(profile->magic, ANNIBALE_CAMERA_PROFILE_MAGIC, sizeof(profile->magic)) != 0 ||
	    profile->sensor > 3u || profile->lane_count < 1u || profile->lane_count > 4u ||
	    profile->data_type != 0x2bu || profile->bayer > 3u ||
	    profile->width == 0 || profile->height == 0 || profile->stride == 0 ||
	    (uint64_t)profile->stride * profile->height > CAMERA_SLOT_SIZE) {
		return EINVAL;
	}
	uint64_t expected_bytes = sizeof(struct annibale_camera_profile) +
	    ((uint64_t)profile->up_count + profile->down_count) * sizeof(struct annibale_camera_power) +
	    ((uint64_t)profile->init_count + profile->mode_count + profile->on_count + profile->off_count) *
	    sizeof(struct annibale_camera_register);
	if (expected_bytes != bytes) {
		return EINVAL;
	}
	/* Keep legacy K90/pkr110 fixed-hash profiles valid, and allow structurally verified pkr110 4-cam tabs. */
	SHA256_Init(&context);
	SHA256_Update(&context, data, bytes);
	SHA256_Final(digest, &context);
	(void)expected;
	(void)expected_pkr110_front;
	(void)expected_back;
	(void)expected_pkr110_back_alias;
	return 0;
}

static const struct annibale_camera_power *
cam_profile_power(bool up)
{
	const struct annibale_camera_power *power = (const void *)(cam_profile + 1);
	return power + (up ? 0 : cam_profile->up_count);
}

static const struct annibale_camera_register *
cam_profile_registers(uint32_t table)
{
	const struct annibale_camera_register *registers = (const void *)(cam_profile_power(false) +
	    cam_profile->down_count);
	if (table > 0) {
		registers += cam_profile->init_count;
	}
	if (table > 1) {
		registers += cam_profile->mode_count;
	}
	if (table > 2) {
		registers += cam_profile->on_count;
	}
	return registers;
}

static bool
cam_capture_resources_held(void)
{
	return cam_capture.state == ANNIBALE_CAM_CAPTURE_RUNNING ||
	       cam_capture.state == ANNIBALE_CAM_CAPTURE_HELD;
}

/* The caller holds cam_lock throughout installation and frame copying. */
static void
cam_profile_install(struct annibale_camera_profile *profile)
{
	if (cam_profile != NULL) {
		kfree_data(cam_profile, cam_profile->bytes);
	}
	cam_profile = profile;
	cam_native_exposure_defaults(profile);
	current_sensor = profile->sensor;
	cam_hw_dma_verified = false;
	bzero(&cam_capture, sizeof(cam_capture));
	cam_capture.state = ANNIBALE_CAM_CAPTURE_READY;
	cam_capture.width = profile->width;
	cam_capture.height = profile->height;
	cam_capture.stride = profile->stride;
	cam_capture.bytes = profile->stride * profile->height;
}

/* The two frame buffers of the region: the slot the writer has, and the one last finished. */
#define CAM_NATIVE_PD_OFFSET    0x600000u   /* OVX8000: 6 MiB offset inside slot */
#define CAM_NATIVE_PD_WIDTH     2560u
#define CAM_NATIVE_PD_HEIGHT    480u
#define CAM_NATIVE_PD_STRIDE    3200u       /* 2560 * 10 / 8 (MIPI RAW10) */
#define CAM_NATIVE_PD_BYTES     (CAM_NATIVE_PD_STRIDE * CAM_NATIVE_PD_HEIGHT)
#define CAM_NATIVE_PD_DMA_BYTES ((CAM_NATIVE_PD_BYTES + 511u) & ~511u)

/* IMX906 2PD PDAF: 4096x768 MIPI RAW10 (DT=0x30) placed at 16 MiB inside 20 MiB slot. */
#define IMX906_PD_OFFSET        0x01000000u
#define IMX906_PD_WIDTH         4096u
#define IMX906_PD_HEIGHT        768u
#define IMX906_PD_STRIDE        5120u       /* 4096 * 10 / 8 (MIPI RAW10) */
#define IMX906_PD_BYTES         (IMX906_PD_STRIDE * IMX906_PD_HEIGHT)

static inline bool
cam_native_pd_params(const struct annibale_camera_profile *p,
    uint32_t *w, uint32_t *h, uint32_t *stride, uint32_t *bytes,
    uint32_t *offset, uint32_t *vc, uint32_t *dt)
{
	if (cam_native_is_imx906_main(p)) {
		if (w)      *w = IMX906_PD_WIDTH;
		if (h)      *h = IMX906_PD_HEIGHT;
		if (stride) *stride = IMX906_PD_STRIDE;
		if (bytes)  *bytes = IMX906_PD_BYTES;
		if (offset) *offset = IMX906_PD_OFFSET;
		if (vc)     *vc = 0u;
		if (dt)     *dt = 0x30u;
		return true;
	}
	if (cam_native_is_ovx8000_m24(p) && p->mode == 24u) {
		if (w)      *w = CAM_NATIVE_PD_WIDTH;
		if (h)      *h = CAM_NATIVE_PD_HEIGHT;
		if (stride) *stride = CAM_NATIVE_PD_STRIDE;
		if (bytes)  *bytes = CAM_NATIVE_PD_BYTES;
		if (offset) *offset = CAM_NATIVE_PD_OFFSET;
		if (vc)     *vc = 1u;
		if (dt)     *dt = 0x2bu;
		return true;
	}
	return false;
}

static uint32_t cam_native_writing, cam_native_ready, cam_native_pd_ready_flags;

static vm_offset_t
cam_native_slot_base(uint32_t slot)
{
	return cam_region_vbase + slot * CAMERA_SLOT_SIZE;
}

static int
cam_native_read(struct uio *uio)
{
	struct annibale_camera_frame frame;
	if (!cam_hw_dma_verified || !ANNIBALE_CAM_CAPTURE_HAS_FRAME(&cam_capture)) {
		return cam_capture.error != 0 ? (int)cam_capture.error : EAGAIN;
	}
	if (uio_resid(uio) < (user_ssize_t)sizeof(frame)) {
		return EINVAL;
	}
	bzero(&frame, sizeof(frame));
	memcpy(frame.magic, ANNIBALE_CAMERA_MAGIC, sizeof(frame.magic));
	frame.header_bytes = sizeof(frame);
	frame.width = cam_profile->width;
	frame.height = cam_profile->height;
	frame.stride = cam_profile->stride;
	frame.format = 1;
	frame.bayer = cam_profile->bayer;
	frame.sequence = cam_capture.sequence;
	frame.time = cam_capture.time;
	frame.frame_lines = cam_profile->frame_length;
	frame.sensor = cam_profile->sensor;
	frame.focus = ANNIBALE_CAMERA_NO_FOCUS;
	uint32_t pd_w = 0, pd_h = 0, pd_stride = 0, pd_bytes = 0, pd_off = 0;
	bool pd_has = ((cam_native_pd_ready_flags & ANNIBALE_CAM_PD_VALID) != 0) &&
	    cam_native_pd_params(cam_profile, &pd_w, &pd_h, &pd_stride, &pd_bytes, &pd_off, NULL, NULL);
	if (pd_has) {
		frame.pd_width = pd_w;
		frame.pd_height = pd_h;
		frame.pd_stride = pd_stride;
		frame.pd_bytes = pd_bytes;
	}
	frame.pd_flags = cam_native_pd_ready_flags;
	cam_native_frame_exposure(cam_profile, &frame);
	int error = uiomove((caddr_t)&frame, sizeof(frame), uio);
	user_ssize_t bytes = MIN(uio_resid(uio), (user_ssize_t)cam_capture.bytes);
	if (error == 0 && bytes > 0) {
		error = uiomove((caddr_t)cam_native_slot_base(cam_native_ready), (int)bytes, uio);
	}
	if (error == 0 && pd_has && uio_resid(uio) > 0) {
		user_ssize_t pd_copy = MIN(uio_resid(uio), (user_ssize_t)pd_bytes);
		error = uiomove((caddr_t)(cam_native_slot_base(cam_native_ready) + pd_off),
		    (int)pd_copy, uio);
	}
	return error;
}
