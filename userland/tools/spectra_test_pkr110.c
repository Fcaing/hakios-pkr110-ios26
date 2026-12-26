/*
 * spectra_test_pkr110.c -- Standalone Phase 1 dual-ICP verifier for /dev/redwood-spectra
 * (SM8750 Qualcomm Spectra Titan 980: icp0 IPE680 + icp1 OFE).
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "nx789j_spectra.h"

static void
print_info(const struct spectra_device_info *info)
{
	printf("spectra_info: ver=%u flags=%#x smmu_cb=%u smmu_fsr=%#x last_err=%d\n",
	    info->version, info->flags, info->smmu_cb, info->smmu_fsr, info->last_error);
	for (uint32_t i = 0; i < SPECTRA_CORE_COUNT; i++) {
		printf("  core[%u]: fw_sz=%u fw_ver=%#x api_ver=%#x dev_ver=%#x "
		       "num_hw=%u handles=%u dbg=%u banner='%s'\n",
		    i, info->fw_size[i], info->fw_version[i], info->api_version[i],
		    info->dev_version[i], info->num_icp_hw[i], info->active_handles[i],
		    info->dbg_msgs[i], info->fw_banner[i]);
	}
}

int
main(int argc, char **argv)
{
	bool info_only = false;
	uint32_t core_mask = SPECTRA_CORE_MASK_ALL;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--info") == 0) info_only = true;
		else if (strcmp(argv[i], "--icp0") == 0) core_mask = SPECTRA_CORE_MASK_ICP0;
		else if (strcmp(argv[i], "--icp1") == 0) core_mask = SPECTRA_CORE_MASK_ICP1;
	}

	int fd = open(SPECTRA_DEVICE_PATH, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "FAIL: open(%s): errno=%d (%s)\n",
		    SPECTRA_DEVICE_PATH, errno, strerror(errno));
		return 1;
	}

	struct spectra_device_info info;
	memset(&info, 0, sizeof(info));
	if (ioctl(fd, SPECTRA_IOC_GET_INFO, &info) != 0) {
		fprintf(stderr, "FAIL: SPECTRA_IOC_GET_INFO: errno=%d (%s)\n", errno, strerror(errno));
		close(fd);
		return 2;
	}
	printf("=== Before BOOT ===\n");
	print_info(&info);
	if (info_only) {
		close(fd);
		return 0;
	}

	struct spectra_boot_req breq;
	memset(&breq, 0, sizeof(breq));
	breq.core_mask = core_mask;
	printf("BOOT core_mask=%#x ...\n", core_mask);
	if (ioctl(fd, SPECTRA_IOC_BOOT, &breq) != 0) {
		fprintf(stderr, "FAIL: SPECTRA_IOC_BOOT(%#x): errno=%d (%s)\n",
		    core_mask, errno, strerror(errno));
		close(fd);
		return 3;
	}
	printf("BOOT OK: booted_mask=%#x fw0=%#x fw1=%#x api0=%#x api1=%#x\n",
	    breq.booted_mask, breq.fw_version[0], breq.fw_version[1],
	    breq.api_version[0], breq.api_version[1]);

	int rc = 0;
	for (uint32_t core = 0; core < SPECTRA_CORE_COUNT; core++) {
		if ((core_mask & (1u << core)) == 0) continue;
		struct spectra_ping_req preq;
		memset(&preq, 0, sizeof(preq));
		preq.core_id = core;
		preq.cookie_in = 0x504b523131300000ULL | core;
		if (ioctl(fd, SPECTRA_IOC_PING, &preq) != 0) {
			fprintf(stderr, "FAIL: PING core %u: errno=%d (%s)\n", core, errno, strerror(errno));
			rc = 4;
			break;
		}
		printf("PING core[%u] OK (rtt=%u us cookie=%#llx->%#llx)\n",
		    core, preq.rtt_us,
		    (unsigned long long)preq.cookie_in,
		    (unsigned long long)preq.cookie_out);

		struct spectra_handle_req hreq;
		memset(&hreq, 0, sizeof(hreq));
		hreq.core_id = core;
		hreq.handle_type = (core == SPECTRA_CORE_ICP1) ? SPECTRA_HANDLE_OFE_NON_RT : SPECTRA_HANDLE_IPE_NON_RT;
		if (ioctl(fd, SPECTRA_IOC_CREATE_HANDLE, &hreq) != 0) {
			fprintf(stderr, "FAIL: CREATE_HANDLE core %u: errno=%d (%s) err_type=%#x\n",
			    core, errno, strerror(errno), hreq.err_type);
			rc = 5;
			break;
		}
		printf("HANDLE core[%u] OK: fw_handle=%#x err_type=%#x\n",
		    core, hreq.fw_handle, hreq.err_type);

		if (ioctl(fd, SPECTRA_IOC_DESTROY_HANDLE, &hreq) != 0) {
			fprintf(stderr, "FAIL: DESTROY_HANDLE core %u: errno=%d (%s)\n",
			    core, errno, strerror(errno));
			rc = 6;
			break;
		}
	}

	if (rc == 0) {
		struct spectra_buf_alloc_req areq;
		memset(&areq, 0, sizeof(areq));
		areq.region = SPECTRA_BUF_REGION_IO;
		areq.size = 65536u;
		if (ioctl(fd, SPECTRA_IOC_ALLOC_BUF, &areq) != 0) {
			fprintf(stderr, "FAIL: ALLOC_BUF: errno=%d (%s)\n", errno, strerror(errno));
			rc = 7;
		} else {
			uint8_t pat[256], rb[256];
			memset(rb, 0, sizeof(rb));
			for (size_t i = 0; i < sizeof(pat); i++) pat[i] = (uint8_t)(i ^ 0xa5u);
			struct spectra_buf_rw_req rw;
			memset(&rw, 0, sizeof(rw));
			rw.buf_id = areq.buf_id;
			rw.offset = 0;
			rw.length = sizeof(pat);
			rw.user_ptr = (uint64_t)(uintptr_t)pat;
			if (ioctl(fd, SPECTRA_IOC_BUF_WRITE, &rw) != 0) rc = 8;
			rw.user_ptr = (uint64_t)(uintptr_t)rb;
			if (rc == 0 && ioctl(fd, SPECTRA_IOC_BUF_READ, &rw) != 0) rc = 9;
			if (rc == 0 && memcmp(pat, rb, sizeof(pat)) != 0) rc = 10;
			printf("BUF_IO id=%u iova=%#x mapped=%u rw_check=%s\n",
			    areq.buf_id, areq.iova, areq.mapped_size, rc == 0 ? "PASS" : "FAIL");
			uint32_t bh = areq.buf_id;
			(void)ioctl(fd, SPECTRA_IOC_FREE_BUF, &bh);
		}
	}

	memset(&info, 0, sizeof(info));
	if (ioctl(fd, SPECTRA_IOC_GET_INFO, &info) == 0) {
		printf("=== After Test ===\n");
		print_info(&info);
	}

	uint32_t smask = core_mask;
	(void)ioctl(fd, SPECTRA_IOC_SHUTDOWN, &smask);
	close(fd);
	if (rc == 0) {
		printf("SPECTRA_PHASE1_SELFTEST_PASS\n");
	}
	return rc;
}
