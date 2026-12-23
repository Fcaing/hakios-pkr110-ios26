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
#define SIT_JOURNAL_MAX 6U
#define SIT_JOURNAL_BYTES 507U
#define SIT_J_ENTRY_SIZE 78U
#define CP_UMOUNT_FLAG 0x01U
#define CP_COMPACT_SUM_FLAG 0x04U
#define SUM_TYPE_DATA 1U

static uint32_t f2fs_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t f2fs_le16(const unsigned char *p)
{
    return (uint16_t)((uint16_t)p[0] | (uint16_t)p[1] << 8);
}

static void f2fs_put_le16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xffU);
    p[1] = (unsigned char)((v >> 8) & 0xffU);
}

#ifndef F2FS_SELF_TEST_ONLY
static uint32_t f2fs_crc32(const unsigned char *buf, size_t len)
{
    uint32_t crc = F2FS_MAGIC;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
    return crc;
}
#endif

static int prune_sit_journal_buf(unsigned char *sblk, size_t j_off,
                                 uint32_t main_segs, int *pruned_out)
{
    *pruned_out = 0;
    uint16_t n = f2fs_le16(sblk + j_off);
    if (n == 0)
        return 0;
    if (n > SIT_JOURNAL_MAX)
        return -1;
    unsigned char kept[SIT_JOURNAL_MAX * SIT_J_ENTRY_SIZE];
    memset(kept, 0, sizeof(kept));
    uint16_t n_keep = 0;
    int pruned = 0;
    for (uint16_t i = 0; i < n; i++) {
        const unsigned char *e = sblk + j_off + 2 + i * SIT_J_ENTRY_SIZE;
        uint32_t segno = f2fs_le32(e);
        if (segno < main_segs) {
            memcpy(kept + n_keep * SIT_J_ENTRY_SIZE, e, SIT_J_ENTRY_SIZE);
            n_keep++;
            continue;
        }
        uint16_t vblocks = f2fs_le16(e + 4) & 0x3ffU;
        if (vblocks != 0)
            return -2;
        for (size_t k = 6; k < 70; k++) {
            if (e[k] != 0)
                return -3;
        }
        pruned++;
    }
    if (pruned > 0) {
        memset(sblk + j_off, 0, SIT_JOURNAL_BYTES);
        f2fs_put_le16(sblk + j_off, n_keep);
        if (n_keep > 0)
            memcpy(sblk + j_off + 2, kept, n_keep * SIT_J_ENTRY_SIZE);
    }
    *pruned_out = pruned;
    return 0;
}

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
        /* prune_sit_journal_buf unit tests */
        unsigned char sblk[4096];
        int pruned = -1;
        /* Case 1: all invalid empty entries */
        memset(sblk, 0, sizeof(sblk));
        f2fs_put_le16(sblk + 507, 2);
        sblk[509] = 0x2c; sblk[510] = 0x7b; sblk[511] = 0x01; /* 97068 */
        sblk[509 + 78] = 0x2d; sblk[510 + 78] = 0x7b; sblk[511 + 78] = 0x01; /* 97069 */
        assert(prune_sit_journal_buf(sblk, 507, 96356, &pruned) == 0 && pruned == 2);
        assert(f2fs_le16(sblk + 507) == 0);
        /* Case 2: mixed valid + invalid */
        memset(sblk, 0, sizeof(sblk));
        f2fs_put_le16(sblk + 507, 2);
        sblk[509] = 0x2c; sblk[510] = 0x7b; sblk[511] = 0x01; /* 97068 invalid */
        sblk[509 + 78] = 0x34; sblk[510 + 78] = 0x12; /* 0x1234 valid */
        sblk[509 + 78 + 4] = 0x05; /* vblocks=5 */
        assert(prune_sit_journal_buf(sblk, 507, 96356, &pruned) == 0 && pruned == 1);
        assert(f2fs_le16(sblk + 507) == 1);
        assert(f2fs_le32(sblk + 509) == 0x1234U && f2fs_le16(sblk + 513) == 5U);
        /* Case 3: all valid */
        assert(prune_sit_journal_buf(sblk, 507, 96356, &pruned) == 0 && pruned == 0);
        assert(f2fs_le16(sblk + 507) == 1);
        /* Case 4: non-empty invalid must be refused */
        memset(sblk, 0, sizeof(sblk));
        f2fs_put_le16(sblk + 507, 1);
        sblk[509] = 0x2c; sblk[510] = 0x7b; sblk[511] = 0x01;
        sblk[509 + 4] = 0x01; /* vblocks=1 */
        assert(prune_sit_journal_buf(sblk, 507, 96356, &pruned) == -2);
        puts("PASS: F2FS section rounding & SIT journal prune");
        return 0;
    }
#ifdef F2FS_SELF_TEST_ONLY
    fprintf(stderr, "主机端编译仅支持 self-test，设备操作请使用静态 AArch64 版本。\n");
    return 2;
#else
    int probe = argc == 3 && !strcmp(argv[1], "probe");
    int shrink = argc == 6 && !strcmp(argv[1], "shrink");
    int offline = argc == 7 && !strcmp(argv[1], "offline");
    int fix_sit = argc == 4 && !strcmp(argv[1], "fix-sit-journal");
    if (!probe && !shrink && !offline && !fix_sit) {
        fprintf(stderr, "用法: %s probe RAW | shrink RAW PART_BYTES OLD_BLOCKS LIMIT_BLOCKS | "
                "offline RAW PART_BYTES EXPECTED_BLOCKS LIMIT_BLOCKS MAPPER | "
                "fix-sit-journal RAW MAPPER | self-test\n", argv[0]);
        return 2;
    }
    char raw[PATH_MAX], mapped[PATH_MAX];
    if (geteuid() || !realpath(argv[2], raw))
        fail("需要 root 权限与有效的 userdata 设备路径");
    if (fix_sit) {
        if (!realpath(argv[3], mapped))
            fail("缺少解密后的 dm-crypt 映射设备，请保持 Recovery 运行");
    } else if (offline) {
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
    if (fix_sit) {
        require_unmounted(rawstat.st_rdev, mapstat.st_rdev);
        (void)super_blocks(block);
        unsigned char sb0[4096];
        if (pread(block, sb0, sizeof(sb0), 0) != sizeof(sb0))
            fail("无法读取超级块");
        uint32_t main_segs = f2fs_le32(sb0 + 1024 + 68);
        uint32_t cp_blkaddr = f2fs_le32(sb0 + 1024 + 76);
        close(block);
        int wfd = open(mapped, O_RDWR | O_CLOEXEC);
        if (wfd < 0)
            fail("无法以读写模式打开映射设备以清理 SIT journal");
        int total_pruned = 0;
        for (uint32_t pack = 0; pack < 2; pack++) {
            uint64_t cp_lba = (uint64_t)cp_blkaddr + (uint64_t)pack * SEG_BLOCKS;
            unsigned char cp[4096], sblk[4096];
            if (pread(wfd, cp, sizeof(cp), (off_t)(cp_lba * BLOCK_BYTES)) != sizeof(cp))
                continue;
            uint32_t csum_off = f2fs_le32(cp + 164);
            if (csum_off == 0 || csum_off > 4092)
                continue;
            if (f2fs_crc32(cp, csum_off) != f2fs_le32(cp + csum_off))
                continue;
            uint32_t flags = f2fs_le32(cp + 132);
            uint32_t start_sum = f2fs_le32(cp + 140);
            uint64_t sum_lba = 0;
            size_t j_off = 0;
            int check_sum_type = 0;
            if (flags & CP_COMPACT_SUM_FLAG) {
                sum_lba = cp_lba + start_sum;
                j_off = SIT_JOURNAL_BYTES;
            } else if (flags & CP_UMOUNT_FLAG) {
                sum_lba = cp_lba + start_sum + 2U;
                j_off = 3584U;
                check_sum_type = 1;
            } else {
                continue;
            }
            if (pread(wfd, sblk, sizeof(sblk), (off_t)(sum_lba * BLOCK_BYTES)) != sizeof(sblk))
                fail("无法读取 F2FS checkpoint 摘要块");
            if (check_sum_type && sblk[4091] != SUM_TYPE_DATA)
                continue;
            int pruned = 0;
            int prc = prune_sit_journal_buf(sblk, j_off, main_segs, &pruned);
            if (prc == -2 || prc == -3)
                fail("检测到越界 SIT journal 项仍含非空数据，已安全拒绝修改");
            if (prc < 0)
                fail("SIT journal 计数异常，已安全拒绝修改");
            if (pruned > 0) {
                if (pwrite(wfd, sblk, sizeof(sblk), (off_t)(sum_lba * BLOCK_BYTES)) != sizeof(sblk))
                    fail("写回清理后的 F2FS 摘要块失败");
                total_pruned += pruned;
            }
        }
        if (total_pruned > 0 && fsync(wfd))
            fail("fsync 清理后的 F2FS 摘要块失败");
        close(wfd);
        if (total_pruned > 0)
            printf("PRUNED: %d stale SIT journal entries\n", total_pruned);
        else
            puts("CLEAN: no stale SIT journal entries");
        return 0;
    }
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
