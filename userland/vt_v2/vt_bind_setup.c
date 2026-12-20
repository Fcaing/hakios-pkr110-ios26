/*
 * Non-destructive union bindfs overlays for native VideoToolbox discovery
 * (/System/Library/VideoDecoders/H8.videodecoder and
 *  /System/Library/VideoEncoders/HEVCH9.videoencoder -> /annibale/lib/libannibale-vt.dylib).
 * MNT_UNION keeps underlying stock files (e.g. AV1SW.metallib) visible.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

static int
synthetic_dir(const char *path)
{
	int ok = sysctlbyname("kern.apfs_synthetic", NULL, NULL, (void *)path, strlen(path)) == 0;
	if (!ok) {
		printf("vt_bind_setup: synthetic directory %s failed: %s\n", path, strerror(errno));
	}
	return ok;
}

int
main(void)
{
	static const struct {
		const char *from;
		const char *dst;
	} binds[] = {
		{ "/annibale/videodecoders", "/System/Library/VideoDecoders" },
		{ "/annibale/videoencoders", "/System/Library/VideoEncoders" },
	};
	int rc = 0;

	for (unsigned i = 0; i < sizeof(binds) / sizeof(binds[0]); i++) {
		struct stat st, dst_st;
		if (stat(binds[i].from, &st) != 0) {
			printf("vt_bind_setup: skip missing %s\n", binds[i].from);
			continue;
		}
		int existed = (stat(binds[i].dst, &dst_st) == 0);
		if (!existed && !synthetic_dir(binds[i].dst)) {
			rc = 1;
			continue;
		}
		int flags = MNT_RDONLY | (existed ? MNT_UNION : 0);
		if (mount("bindfs", binds[i].dst, flags, (void *)binds[i].from) != 0) {
			printf("vt_bind_setup: bindfs %s -> %s (union=%d) FAIL: %s\n",
			    binds[i].from, binds[i].dst, existed, strerror(errno));
			rc = 1;
		} else {
			printf("vt_bind_setup: %s -> %s (union=%d) OK\n",
			    binds[i].from, binds[i].dst, existed);
		}
	}
	fflush(stdout);
	return rc;
}
