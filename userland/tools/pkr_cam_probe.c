/*
 * pkr_cam_probe.c -- Live 4-camera hardware verification tool for OnePlus Ace 5 Pro (pkr110).
 * Opens /dev/annibale-camera, installs each RWCTAB03 .tab profile, runs CAMIOC_CAPTURE,
 * reads RAW10 frames, and prints real chip ID, IRQ status, and Bayer pixel statistics.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "annibale_camera.h"

struct cam_entry {
	uint32_t sensor;
	const char *label;
	const char *tab_path;
};

static const struct cam_entry k_cams[] = {
	{ 2u, "Front-IMX471",     "/annibale/etc/camera/camera-front-imx471.tab" },
	{ 1u, "Main-IMX906",      "/annibale/etc/camera/camera-main-imx906.tab" },
	{ 3u, "Ultrawide-IMX355", "/annibale/etc/camera/camera-wide-imx355.tab" },
	{ 0u, "Macro-OV02B10",    "/annibale/etc/camera/camera-macro-ov02b10.tab" },
};

static uint8_t *
read_file_all(const char *path, size_t *out_len)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "open(%s): %s\n", path, strerror(errno));
		return NULL;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 1024 * 1024) {
		close(fd);
		return NULL;
	}
	size_t sz = (size_t)st.st_size;
	uint8_t *buf = malloc(sz);
	if (!buf) {
		close(fd);
		return NULL;
	}
	size_t off = 0;
	while (off < sz) {
		ssize_t n = read(fd, buf + off, sz - off);
		if (n <= 0) {
			free(buf);
			close(fd);
			return NULL;
		}
		off += (size_t)n;
	}
	close(fd);
	*out_len = sz;
	return buf;
}

static void
print_bayer_stats(const uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride)
{
	double sum[4] = {0}, sum2[4] = {0};
	uint32_t mn[4] = {1023, 1023, 1023, 1023}, mx[4] = {0, 0, 0, 0};
	uint64_t cnt[4] = {0};
	uint32_t y_step = (h > 400) ? 4 : 2;
	uint32_t x_step = (w > 400) ? 4 : 2;

	for (uint32_t y = 0; y + 1 < h; y += y_step) {
		const uint8_t *r0 = raw + (size_t)y * stride;
		const uint8_t *r1 = raw + (size_t)(y + 1) * stride;
		for (uint32_t x = 0; x + 3 < w; x += x_step) {
			size_t b = (size_t)(x / 4u) * 5u;
			uint16_t p00 = ((uint16_t)r0[b + 0] << 2) | (r0[b + 4] & 3u);
			uint16_t p01 = ((uint16_t)r0[b + 1] << 2) | ((r0[b + 4] >> 2) & 3u);
			uint16_t p10 = ((uint16_t)r1[b + 0] << 2) | (r1[b + 4] & 3u);
			uint16_t p11 = ((uint16_t)r1[b + 1] << 2) | ((r1[b + 4] >> 2) & 3u);
			uint16_t vals[4] = { p00, p01, p10, p11 };
			for (int k = 0; k < 4; k++) {
				uint16_t v = vals[k];
				if (v < mn[k]) mn[k] = v;
				if (v > mx[k]) mx[k] = v;
				sum[k] += v;
				sum2[k] += (double)v * (double)v;
				cnt[k]++;
			}
		}
	}
	for (int k = 0; k < 4; k++) {
		double mean = cnt[k] ? sum[k] / (double)cnt[k] : 0.0;
		double var = cnt[k] ? (sum2[k] / (double)cnt[k] - mean * mean) : 0.0;
		double sd = var > 0.0 ? sqrt(var) : 0.0;
		printf(" q%d[%u/%.1f/%u sd=%.1f]", k, mn[k], mean, mx[k], sd);
	}
	printf("\n");
}

static int
probe_one(const struct cam_entry *e, int frames, int ae_sweep)
{
	printf("=== PROBE sensor=%u (%s) tab=%s ===\n", e->sensor, e->label, e->tab_path);
	fflush(stdout);

	size_t tab_len = 0;
	uint8_t *tab = read_file_all(e->tab_path, &tab_len);
	if (!tab) {
		printf("FAIL: missing tab %s\n", e->tab_path);
		return 1;
	}

	int fd = open(ANNIBALE_CAMERA_DEVICE, O_RDWR);
	if (fd < 0) {
		printf("FAIL: open %s: %s\n", ANNIBALE_CAMERA_DEVICE, strerror(errno));
		free(tab);
		return 1;
	}

	struct annibale_camera_command cmd = {0};
	cmd.command = ANNIBALE_CAMERA_PROFILE;
	cmd.bytes = (uint32_t)tab_len;
	size_t total = sizeof(cmd) + tab_len;
	uint8_t *wbuf = malloc(total);
	if (!wbuf) {
		close(fd);
		free(tab);
		return 1;
	}
	memcpy(wbuf, &cmd, sizeof(cmd));
	memcpy(wbuf + sizeof(cmd), tab, tab_len);
	free(tab);

	ssize_t wn = write(fd, wbuf, total);
	free(wbuf);
	if (wn != (ssize_t)total) {
		printf("FAIL: write profile rc=%zd errno=%d (%s)\n", wn, errno, strerror(errno));
		close(fd);
		return 1;
	}

	int rc = 0;
	for (int i = 0; i < frames; i++) {
		if (ae_sweep && (i == 2 || i == 6)) {
			struct annibale_camera_command ec = {0};
			ec.command = ANNIBALE_CAMERA_EXPOSURE;
			ec.a = (i == 2) ? 200u : 2000u;
			ec.b = (i == 2) ? 256u : 1024u;
			(void)write(fd, &ec, sizeof(ec));
			printf("  [ae-sweep] set lines=%u gain=%u at frame %d\n", ec.a, ec.b, i);
		}
		struct annibale_camera_capture cap = {0};
		if (ioctl(fd, CAMIOC_CAPTURE, &cap) != 0) {
			printf("  frame %d: ioctl FAIL errno=%d (%s)\n", i, errno, strerror(errno));
			rc = 1;
			break;
		}
		printf("  frame %d: state=%u err=%u flags=%#x buf=%#x top=%#x rx=%#x path=%#x %ux%u stride=%u bytes=%u seq=%llu\n",
		    i, cap.state, cap.error, cap.flags, cap.buf_done, cap.top_irq, cap.rx_irq, cap.path_irq,
		    cap.width, cap.height, cap.stride, cap.bytes, (unsigned long long)cap.sequence);
		fflush(stdout);
		if (cap.error != 0 || cap.bytes == 0) {
			rc = 1;
			break;
		}
		if (i == frames - 1 || (ae_sweep && (i == 0 || i == 5))) {
			size_t rsz = sizeof(struct annibale_camera_frame) + cap.bytes;
			uint8_t *rbuf = malloc(rsz);
			if (rbuf) {
				ssize_t rn = read(fd, rbuf, rsz);
				if (rn >= (ssize_t)sizeof(struct annibale_camera_frame)) {
					struct annibale_camera_frame *hdr = (struct annibale_camera_frame *)rbuf;
					size_t pbytes = (size_t)rn - hdr->header_bytes;
					printf("  READ OK: got=%zu magic=%.8s sensor=%u bayer=%u exp=%u gain=%u pbytes=%zu",
					    (size_t)rn, hdr->magic, hdr->sensor, hdr->bayer,
					    hdr->exposure_lines, hdr->gain, pbytes);
					if (pbytes >= (size_t)hdr->stride * hdr->height) {
						print_bayer_stats(rbuf + hdr->header_bytes, hdr->width, hdr->height, hdr->stride);
					} else {
						printf(" (short)\n");
					}
				} else {
					printf("  READ FAIL: rn=%zd errno=%d (%s)\n", rn, errno, strerror(errno));
					rc = 1;
				}
				free(rbuf);
			}
		}
	}

	struct annibale_camera_info info = {0};
	if (ioctl(fd, CAMIOC_G_INFO, &info) == 0) {
		printf("  INFO: flags=%#x wide=%#06x front=%#06x csid=%#x ife=%#x smmu=%u\n",
		    info.flags, info.wide_chip_id, info.front_chip_id, info.csid_hw_ver, info.ife_hw_ver, info.smmu_slot);
	}
	close(fd);
	printf("=== %s %s ===\n", e->label, rc == 0 ? "PASS" : "FAIL");
	fflush(stdout);
	return rc;
}


static double
measure_center_sharpness(const uint8_t *raw, uint32_t w, uint32_t h, uint32_t stride)
{
	uint32_t x0 = (w / 4u) & ~3u, x1 = ((w * 3u) / 4u) & ~3u;
	uint32_t y0 = (h / 4u) & ~1u, y1 = ((h * 3u) / 4u) & ~1u;
	double sum = 0.0;
	uint64_t cnt = 0;
	for (uint32_t y = y0; y + 2 < y1; y += 2) {
		const uint8_t *r0 = raw + (size_t)y * stride;
		const uint8_t *r2 = raw + (size_t)(y + 2) * stride;
		for (uint32_t x = x0; x + 8 < x1; x += 4) {
			size_t b = (size_t)(x / 4u) * 5u;
			int g0 = (int)(((uint16_t)r0[b + 1] << 2) | ((r0[b + 4] >> 2) & 3u));
			int gx = (int)(((uint16_t)r0[b + 6] << 2) | ((r0[b + 9] >> 2) & 3u));
			int gy = (int)(((uint16_t)r2[b + 1] << 2) | ((r2[b + 4] >> 2) & 3u));
			double dx = (double)(gx - g0), dy = (double)(gy - g0);
			sum += fabs(dx) + fabs(dy);
			cnt++;
		}
	}
	return cnt ? (sum / (double)cnt) : 0.0;
}

static int
probe_af_imx906(void)
{
	const struct cam_entry *e = &k_cams[1]; /* sensor 1: IMX906 */
	size_t tab_len = 0;
	uint8_t *tab = read_file_all(e->tab_path, &tab_len);
	if (!tab) return 1;
	int fd = open(ANNIBALE_CAMERA_DEVICE, O_RDWR);
	if (fd < 0) { free(tab); printf("AF_TEST open FAIL: %s\n", strerror(errno)); return 1; }
	struct annibale_camera_command cmd = { .command = ANNIBALE_CAMERA_PROFILE, .bytes = (uint32_t)tab_len };
	size_t total = sizeof(cmd) + tab_len;
	uint8_t *wbuf = malloc(total);
	if (!wbuf) { close(fd); free(tab); return 1; }
	memcpy(wbuf, &cmd, sizeof(cmd));
	memcpy(wbuf + sizeof(cmd), tab, tab_len);
	free(tab);
	if (write(fd, wbuf, total) != (ssize_t)total) {
		free(wbuf); close(fd); printf("AF_TEST profile write FAIL\n"); return 1;
	}
	free(wbuf);

	static const uint32_t positions[] = { 120u, 380u, 680u, 380u };
	int rc = 0;
	printf("=== AF_TEST %s ===\n", e->label);
	for (size_t p = 0; p < sizeof(positions) / sizeof(positions[0]); p++) {
		struct annibale_camera_command fc = { .command = ANNIBALE_CAMERA_FOCUS, .a = positions[p] };
		if (write(fd, &fc, sizeof(fc)) != (ssize_t)sizeof(fc)) {
			printf("  AF cmd %u write FAIL: %s\n", positions[p], strerror(errno));
			rc = 1;
			break;
		}
		uint32_t got_focus = ANNIBALE_CAMERA_NO_FOCUS;
		double sharp = -1.0;
		for (int k = 0; k < 4; k++) {
			struct annibale_camera_capture cap = {0};
			if (ioctl(fd, CAMIOC_CAPTURE, &cap) != 0 || cap.error != 0 || cap.bytes == 0) {
				printf("  AF pos %u frame %d FAIL\n", positions[p], k);
				rc = 1;
				break;
			}
			if (k == 3) {
				size_t rsz = sizeof(struct annibale_camera_frame) + cap.bytes;
				uint8_t *rbuf = malloc(rsz);
				if (rbuf) {
					ssize_t rn = read(fd, rbuf, rsz);
					if (rn >= (ssize_t)sizeof(struct annibale_camera_frame)) {
						struct annibale_camera_frame *hdr = (struct annibale_camera_frame *)rbuf;
						got_focus = hdr->focus;
						if ((size_t)rn - hdr->header_bytes >= (size_t)hdr->stride * hdr->height) {
							sharp = measure_center_sharpness(rbuf + hdr->header_bytes, hdr->width, hdr->height, hdr->stride);
						}
					}
					free(rbuf);
				}
			}
		}
		printf("  AF target=%u readback=%u sharp=%.3f %s\n",
		    positions[p], got_focus, sharp,
		    got_focus == positions[p] ? "OK" : "MISMATCH");
		if (got_focus != positions[p]) rc = 1;
		fflush(stdout);
	}
	close(fd);
	printf("AF_TEST_%s\n", rc == 0 ? "PASS" : "FAIL");
	return rc;
}

int
main(int argc, char **argv)
{
	int target = -1; /* -1 = all */
	int frames = 3;
	int ae_sweep = 0;
	int af_test = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--sensor") == 0 && i + 1 < argc) {
			const char *v = argv[++i];
			if (strcmp(v, "all") == 0) target = -1;
			else target = atoi(v);
		} else if (strcmp(argv[i], "--ae-sweep") == 0) {
			ae_sweep = 1;
			if (frames < 10) frames = 10;
		} else if (strcmp(argv[i], "--af-test") == 0) {
			af_test = 1;
		} else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
			frames = atoi(argv[++i]);
			if (frames < 1) frames = 1;
			if (frames > 20) frames = 20;
		}
	}
	int fail = 0;
	for (size_t i = 0; i < sizeof(k_cams) / sizeof(k_cams[0]); i++) {
		if (target >= 0 && (int)k_cams[i].sensor != target) {
			continue;
		}
		if (probe_one(&k_cams[i], frames, ae_sweep) != 0) {
			fail++;
		}
	}
	if (af_test) {
		if (probe_af_imx906() != 0) fail++;
	}
	printf("PKR_CAM_PROBE_%s fail=%d\n", fail == 0 ? "ALL_PASS" : "PARTIAL", fail);
	return fail == 0 ? 0 : 1;
}
