/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* 在线无损缩容 F2FS（调用内核 F2FS_IOC_RESIZE_FS），绝不直接篡改磁盘元数据。 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__linux__) && !defined(F2FS_SELF_TEST_ONLY)
#define F2FS_SELF_TEST_ONLY
#endif

#ifndef F2FS_SELF_TEST_ONLY
#include <dirent.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/fs.h>
#include <mntent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#define F2FS_MAGIC 0xf2f52010U
#define F2FS_IOC_RESIZE_FS _IOW(0xf5, 16, uint64_t)
#define BLOCK_BYTES UINT64_C(4096)
#endif
#define SEG_BLOCKS UINT64_C(512)

static void fail(const char *message)
{
    fprintf(stderr, "STOP: %s (errno=%d: %s); 请勿修改 GPT 或盲目重试\n",
            message, errno, strerror(errno));
    exit(1);
}

static uint64_t request_blocks(uint64_t before, uint64_t limit)
{
    uint64_t remainder = before % SEG_BLOCKS;
    if (limit <= remainder + SEG_BLOCKS)
        fail("目标分区容量过小");
    /* 内核按完整 segment（512 块 = 2 MiB）收缩并保留原始余数。 */
    return (limit - remainder) / SEG_BLOCKS * SEG_BLOCKS;
}

#ifndef F2FS_SELF_TEST_ONLY
static uint64_t number(const char *s)
{
    char *end;
    errno = 0;
    unsigned long long value = strtoull(s, &end, 10);
    if (!*s || *s < '0' || *s > '9' || *end || errno || !value)
        fail("非法的正整数参数");
    return value;
}

static uint32_t le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const unsigned char *p)
{
    return le32(p) | (uint64_t)le32(p + 4) << 32;
}

static uint64_t super_blocks(int fd)
{
    unsigned char copies[2][4096];
    if (pread(fd, copies, sizeof(copies), 0) != sizeof(copies))
        fail("无法读取双份 F2FS 超级块");
    const unsigned char *s = copies[0] + 1024;
    const unsigned char *t = copies[1] + 1024;
    if (memcmp(s, t, 3072) != 0 || le32(s) != F2FS_MAGIC || le32(s + 16) != 12 ||
        le32(s + 20) != 9 || le32(s + 24) != 1 ||
        le32(s + 8) + le32(s + 12) != 12 ||
        le32(s + 8) < 9 || le32(s + 8) > 12)
        fail("不支持的 F2FS 几何结构或双份超级块不一致");
    if (s[2201] || (le32(s + 2180) & 2))
        fail("不支持多设备或 zoned F2FS");
    return le64(s + 36);
}

static int block_open(const char *path, uint64_t *bytes, struct stat *st)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, st) || !S_ISBLK(st->st_mode) || ioctl(fd, BLKGETSIZE64, bytes))
        fail("无法识别块设备");
    return fd;
}

static void directory_device(const char *node, const char *directory, const char *expected)
{
    char path[PATH_MAX];
    if (snprintf(path, sizeof(path), "/sys/class/block/%s/%s", node, directory) >= (int)sizeof(path))
        fail("路径过长");
    DIR *dir = opendir(path);
    if (!dir)
        fail("无法检查 device-mapper 底层设备");
    unsigned count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (entry->d_name[0] == '.')
            continue;
        if (!expected || strcmp(entry->d_name, expected))
            fail("检测到异常的 device-mapper 持有者或底层设备");
        count++;
    }
    closedir(dir);
    if (count != (expected ? 1U : 0U))
        fail("不支持的 device-mapper 拓扑结构");
}

static void backing_device(const char *raw, const char *mapped)
{
    const char *base = strrchr(mapped, '/');
    const char *rawbase = strrchr(raw, '/');
    if (!base || !rawbase)
        fail("不支持的 /data 设备路径");
    if (!strcmp(raw, mapped)) {
        directory_device(rawbase + 1, "holders", NULL);
        return;
    }
    if (strncmp(base + 1, "dm-", 3))
        fail("不支持的 /data 设备类型");
    directory_device(base + 1, "slaves", rawbase + 1);
    directory_device(rawbase + 1, "holders", base + 1);
    directory_device(base + 1, "holders", NULL);
}

static void mounted_device(char *device)
{
    FILE *mounts = setmntent("/proc/mounts", "r");
    if (!mounts)
        fail("无法读取 /proc/mounts");
    struct mntent *entry;
    unsigned count = 0;
    while ((entry = getmntent(mounts))) {
        if (strcmp(entry->mnt_dir, "/data"))
            continue;
        if (strcmp(entry->mnt_type, "f2fs") || !hasmntopt(entry, "rw") ||
            strstr(entry->mnt_opts, "checkpoint=disable") || !realpath(entry->mnt_fsname, device))
            fail("/data 必须在已解密的 TWRP 中以 F2FS 读写模式挂载且未开启 checkpoint=disable");
        count++;
    }
    endmntent(mounts);
    if (count != 1)
        fail("预期恰好存在 1 个 /data 挂载点");
}

static void require_unmounted(dev_t raw, dev_t mapped)
{
    FILE *mounts = setmntent("/proc/mounts", "r");
    if (!mounts)
        fail("无法读取 /proc/mounts");
    struct mntent *entry;
    while ((entry = getmntent(mounts))) {
        struct stat st;
        if (stat(entry->mnt_dir, &st))
            fail("无法检查挂载点");
        if (st.st_dev == raw || st.st_dev == mapped)
            fail("userdata 或其 bind mount 仍处于挂载状态，请先关闭 MTP 并干净卸载 /data");
    }
    endmntent(mounts);
}
#endif

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "self-test")) {
        assert(request_blocks(57685263, 40907796) == 40907264);
        assert(57685263 - (57685263 - request_blocks(57685263, 40907796)) / 512 * 512 == 40907535);
        for (uint64_t remainder = 0; remainder < 512; remainder++) {
            uint64_t before = 20000 * 512 + remainder;
            uint64_t request = request_blocks(before, 9000 * 512 + 101);
            assert(request % 512 == 0);
            assert(before - (before - request) / 512 * 512 <= 9000 * 512 + 101);
        }
        puts("PASS: F2FS section rounding");
        return 0;
    }
#ifdef F2FS_SELF_TEST_ONLY
    fprintf(stderr, "主机端编译仅支持 self-test，设备操作请使用静态 AArch64 版本。\n");
    return 2;
#else
    int probe = argc == 3 && !strcmp(argv[1], "probe");
    int shrink = argc == 6 && !strcmp(argv[1], "shrink");
    int offline = argc == 7 && !strcmp(argv[1], "offline");
    if (!probe && !shrink && !offline) {
        fprintf(stderr, "用法: %s probe RAW | shrink RAW PART_BYTES OLD_BLOCKS LIMIT_BLOCKS | "
                "offline RAW PART_BYTES EXPECTED_BLOCKS LIMIT_BLOCKS MAPPER | self-test\n", argv[0]);
        return 2;
    }
    char raw[PATH_MAX], mapped[PATH_MAX];
    if (geteuid() || !realpath(argv[2], raw))
        fail("需要 root 权限与有效的 userdata 设备路径");
    if (offline) {
        if (!realpath(argv[6], mapped))
            fail("缺少解密后的 dm-crypt 映射设备，请保持 Recovery 运行");
    } else {
        mounted_device(mapped);
    }
    backing_device(raw, mapped);
    uint64_t rawbytes, mapbytes;
    struct stat rawstat, mapstat;
    int rawfd = block_open(raw, &rawbytes, &rawstat);
    int block = block_open(mapped, &mapbytes, &mapstat);
    close(rawfd);
    if (mapbytes != rawbytes || rawbytes % BLOCK_BYTES)
        fail("映射设备长度与 userdata 不一致，不支持 footer 加密或偏移映射");
    uint64_t before = super_blocks(block);
    if (!before || before > rawbytes / BLOCK_BYTES)
        fail("文件系统大于当前 userdata 分区");
    uint64_t limit = probe ? before : number(argv[5]);
    if (!probe && (rawbytes != number(argv[3]) || before != number(argv[4]) || limit > rawbytes / BLOCK_BYTES))
        fail("规划之后设备或文件系统已发生变化");
    if (offline) {
        require_unmounted(rawstat.st_rdev, mapstat.st_rdev);
        if (before > limit)
            fail("离线检查失败：文件系统仍超出目标分区边界");
        puts("VERIFIED: 离线双份 F2FS 超级块已完全落入目标 userdata 分区边界内");
        close(block);
        return 0;
    }
    int fs = open("/data", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    struct statfs info;
    if (fs < 0 || fstat(fs, &st) || st.st_dev != mapstat.st_rdev || fstatfs(fs, &info) ||
        (unsigned long)info.f_type != F2FS_MAGIC || info.f_bsize != BLOCK_BYTES)
        fail("挂载点身份或 F2FS 魔数/块大小校验失败");
    if (probe) {
        printf("{\"blocks\":%" PRIu64 ",\"available_blocks\":%" PRIu64
               ",\"partition_bytes\":%" PRIu64 ",\"mapped\":\"%s\"}\n",
               before, (uint64_t)info.f_bavail, rawbytes, mapped);
    } else if (before > limit) {
        uint64_t request = request_blocks(before, limit);
        uint64_t expected = before - (before - request) / SEG_BLOCKS * SEG_BLOCKS;
        if (before - request >= (uint64_t)info.f_bavail)
            fail("可用空间不足（内核还需预留安全搬移空间）");
        puts("正在调用内核 F2FS_IOC_RESIZE_FS 在线无损缩容，请保持供电且勿操作 TWRP 界面...");
        fflush(stdout);
        if (syncfs(fs) || ioctl(fs, F2FS_IOC_RESIZE_FS, &request) || syncfs(fs))
            fail("F2FS 在线缩容失败，请保持原 GPT 并检查 Recovery dmesg 日志");
        if (super_blocks(block) != expected || expected > limit)
            fail("缩容后超级块大小与预期不符");
        puts("VERIFIED: 双份 F2FS 超级块已无损缩容至目标边界内（安卓数据已保留）");
    } else {
        puts("VERIFIED: F2FS 已符合目标大小，无需缩容");
    }
    close(fs);
    close(block);
    return 0;
#endif
}
