#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioccom.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define DKIOCGETBLOCKSIZE  _IOR('d', 24, uint32_t)
#define DKIOCGETBLOCKCOUNT _IOR('d', 25, uint64_t)

static int pread_aligned(int fd, uint32_t bs, uint64_t off, uint8_t *dst, size_t len) {
    if (bs == 0) bs = 4096;
    uint64_t aoff = (off / bs) * bs;
    size_t lead = (size_t)(off - aoff);
    size_t alen = ((lead + len + bs - 1) / bs) * bs;
    uint8_t *tmp = malloc(alen);
    if (!tmp) return -1;
    size_t done = 0;
    while (done < alen) {
        ssize_t n = pread(fd, tmp + done, alen - done, (off_t)(aoff + done));
        if (n <= 0) {
            int e = errno;
            free(tmp);
            errno = e ? e : EIO;
            return -1;
        }
        done += (size_t)n;
    }
    memcpy(dst, tmp + lead, len);
    free(tmp);
    return 0;
}

static void lfn_feed(const uint8_t *ent, char lfn[256]) {
    static const uint8_t offs[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    unsigned ord = ent[0] & 0x1fu;
    if (ent[0] & 0x40u) memset(lfn, 0, 256);
    if (ord == 0 || ord > 19) return;
    unsigned base = (ord - 1u) * 13u;
    for (unsigned k = 0; k < 13u && base + k < 255u; k++) {
        uint16_t ch = (uint16_t)(ent[offs[k]] | (ent[offs[k] + 1] << 8));
        if (ch == 0x0000u || ch == 0xffffu) {
            lfn[base + k] = '\0';
            break;
        }
        lfn[base + k] = (ch < 128u) ? (char)ch : '?';
    }
}

static void format_83(const uint8_t *ent, char out[32]) {
    int p = 0;
    for (int i = 0; i < 8 && ent[i] != ' '; i++) out[p++] = (char)tolower(ent[i]);
    int has_ext = 0;
    for (int i = 8; i < 11; i++) if (ent[i] != ' ') has_ext = 1;
    if (has_ext) {
        out[p++] = '.';
        for (int i = 8; i < 11 && ent[i] != ' '; i++) out[p++] = (char)tolower(ent[i]);
    }
    out[p] = '\0';
}

static int ci_ends_with(const char *s, const char *suf) {
    size_t ls = strlen(s), lf = strlen(suf);
    if (ls < lf) return 0;
    return strcasecmp(s + ls - lf, suf) == 0;
}

static int ci_starts_with(const char *s, const char *pre) {
    return strncasecmp(s, pre, strlen(pre)) == 0;
}

static void dump_jsn_file(int fd, uint32_t bs, uint32_t fat_off, uint32_t data_off, uint32_t csize,
                          const char *name, uint16_t start_clus, uint32_t file_sz) {
    uint32_t cap = file_sz < 8192 ? file_sz : 8192;
    uint8_t *buf = malloc(cap + 1);
    if (!buf) return;
    uint32_t got = 0;
    uint16_t cur = start_clus;
    for (unsigned hop = 0; hop < 256 && got < cap && cur >= 2 && cur < 0xfff8; hop++) {
        uint64_t off = data_off + (uint64_t)(cur - 2u) * csize;
        uint32_t ask = cap - got;
        if (ask > csize) ask = csize;
        if (pread_aligned(fd, bs, off, buf + got, ask) != 0) break;
        got += ask;
        uint8_t fe[2];
        if (pread_aligned(fd, bs, fat_off + (uint32_t)cur * 2u, fe, 2) != 0) break;
        cur = (uint16_t)(fe[0] | (fe[1] << 8));
    }
    buf[got] = '\0';
    printf("bb_probe: === JSN %s (%u bytes, shown %u) ===\n", name, file_sz, got);
    /* Print line by line to keep lines short in kernel console/log */
    char *p = (char *)buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        size_t len = strlen(p);
        for (size_t i = 0; i < len; i += 180) {
            printf("bb_probe: jsn: %.180s\n", p + i);
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);
}

static void inspect_modem_fat16(void) {
    int fd = open("/dev/rufs_modem_a", O_RDONLY);
    if (fd < 0) {
        printf("bb_probe: open /dev/rufs_modem_a failed errno=%d (%s)\n", errno, strerror(errno));
        return;
    }
    uint32_t bs = 4096;
    if (ioctl(fd, DKIOCGETBLOCKSIZE, &bs) != 0 || bs == 0) bs = 4096;

    uint8_t bpb[512];
    if (pread_aligned(fd, bs, 0, bpb, sizeof(bpb)) != 0) {
        printf("bb_probe: read modem_a BPB failed errno=%d (%s)\n", errno, strerror(errno));
        close(fd);
        return;
    }
    uint16_t bps = (uint16_t)(bpb[11] | (bpb[12] << 8));
    uint8_t spc = bpb[13];
    uint16_t rsvd = (uint16_t)(bpb[14] | (bpb[15] << 8));
    uint8_t nfats = bpb[16];
    uint16_t root_ents = (uint16_t)(bpb[17] | (bpb[18] << 8));
    uint16_t spf = (uint16_t)(bpb[22] | (bpb[23] << 8));
    printf("bb_probe: modem_a FAT16 bps=%u spc=%u rsvd=%u nfats=%u root_ents=%u spf=%u\n",
           bps, spc, rsvd, nfats, root_ents, spf);
    if ((bps != 512 && bps != 4096) || spc == 0 || nfats == 0 || root_ents == 0 || spf == 0) {
        close(fd);
        return;
    }
    uint32_t fat_off = (uint32_t)rsvd * bps;
    uint32_t root_off = fat_off + (uint32_t)nfats * spf * bps;
    uint32_t root_sz = (uint32_t)root_ents * 32u;
    uint32_t data_off = root_off + ((root_sz + bps - 1u) & ~(bps - 1u));
    uint32_t csize = (uint32_t)spc * bps;

    uint8_t *root_buf = malloc(root_sz);
    if (!root_buf || pread_aligned(fd, bs, root_off, root_buf, root_sz) != 0) {
        printf("bb_probe: read root dir failed\n");
        free(root_buf);
        close(fd);
        return;
    }
    uint16_t image_clus = 0;
    char lfn[256] = {0};
    for (uint32_t e = 0; e < root_sz; e += 32) {
        if (root_buf[e] == 0x00) break;
        if (root_buf[e] == 0xe5) { lfn[0] = '\0'; continue; }
        if (root_buf[e + 11] == 0x0f) { lfn_feed(root_buf + e, lfn); continue; }
        char sname[32];
        format_83(root_buf + e, sname);
        const char *dname = lfn[0] ? lfn : sname;
        if ((root_buf[e + 11] & 0x10) && strcasecmp(dname, "image") == 0) {
            image_clus = (uint16_t)(root_buf[e + 26] | (root_buf[e + 27] << 8));
        }
        lfn[0] = '\0';
    }
    free(root_buf);
    printf("bb_probe: /image dir clus=%u\n", image_clus);
    if (image_clus < 2) {
        close(fd);
        return;
    }

    uint8_t *cbuf = malloc(csize);
    if (!cbuf) { close(fd); return; }
    struct jsn_hit { char name[128]; uint16_t clus; uint32_t sz; } jsns[16];
    int n_jsn = 0;

    uint16_t cur = image_clus;
    memset(lfn, 0, sizeof(lfn));
    for (unsigned hop = 0; hop < 256 && cur >= 2 && cur < 0xfff8; hop++) {
        uint64_t off = data_off + (uint64_t)(cur - 2u) * csize;
        if (pread_aligned(fd, bs, off, cbuf, csize) != 0) break;
        for (uint32_t e = 0; e < csize; e += 32) {
            if (cbuf[e] == 0x00) { cur = 0xffff; break; }
            if (cbuf[e] == 0xe5) { lfn[0] = '\0'; continue; }
            if (cbuf[e + 11] == 0x0f) { lfn_feed(cbuf + e, lfn); continue; }
            if ((cbuf[e + 11] & 0x18) == 0) {
                char sname[32];
                format_83(cbuf + e, sname);
                const char *fname = lfn[0] ? lfn : sname;
                uint16_t fc = (uint16_t)(cbuf[e + 26] | (cbuf[e + 27] << 8));
                uint32_t fz = 0;
                memcpy(&fz, cbuf + e + 28, 4);
                if (ci_starts_with(fname, "ipa_fws") || ci_ends_with(fname, ".jsn") ||
                    ci_starts_with(fname, "modem") || ci_starts_with(fname, "mba")) {
                    printf("bb_probe: /image/%s sz=%u clus=%u\n", fname, fz, fc);
                }
                if (ci_ends_with(fname, ".jsn") && n_jsn < 16) {
                    snprintf(jsns[n_jsn].name, sizeof(jsns[n_jsn].name), "%s", fname);
                    jsns[n_jsn].clus = fc;
                    jsns[n_jsn].sz = fz;
                    n_jsn++;
                }
            }
            lfn[0] = '\0';
        }
        if (cur >= 0xfff8) break;
        uint8_t fe[2];
        if (pread_aligned(fd, bs, fat_off + (uint32_t)cur * 2u, fe, 2) != 0) break;
        cur = (uint16_t)(fe[0] | (fe[1] << 8));
    }
    free(cbuf);

    for (int i = 0; i < n_jsn; i++) {
        dump_jsn_file(fd, bs, fat_off, data_off, csize, jsns[i].name, jsns[i].clus, jsns[i].sz);
    }
    close(fd);
}

int main(void) {
    static const char *const parts[] = {
        "modemst1", "modemst2", "fsg", "fsc",
        "oplusstanvbk_a", "oplusstanvbk_b", "oplusdycnvbk", "mdm1oemnvbktmp", "modem_a"
    };
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/rufs_%s", parts[i]);
        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            printf("bb_probe: part=%s open failed errno=%d (%s)\n", parts[i], errno, strerror(errno));
            continue;
        }
        uint32_t bs = 0;
        uint64_t bc = 0;
        int r1 = ioctl(fd, DKIOCGETBLOCKSIZE, &bs);
        int e1 = errno;
        int r2 = ioctl(fd, DKIOCGETBLOCKCOUNT, &bc);
        int e2 = errno;
        close(fd);
        if (r1 != 0 || r2 != 0) {
            printf("bb_probe: part=%s ioctl failed r1=%d(e=%d) r2=%d(e=%d)\n",
                   parts[i], r1, e1, r2, e2);
        } else {
            uint64_t total = (uint64_t)bs * bc;
            printf("bb_probe: part=%s bs=%u bc=%llu bytes=%llu (%.2f MiB)\n",
                   parts[i], bs, (unsigned long long)bc, (unsigned long long)total,
                   (double)total / 1048576.0);
        }
    }

    inspect_modem_fat16();

    int mfd = open("/dev/annibale-modem", O_RDWR);
    if (mfd < 0) {
        printf("bb_probe: open /dev/annibale-modem failed errno=%d (%s)\n", errno, strerror(errno));
    } else {
        ssize_t wn = write(mfd, "poll\n", 5);
        int we = errno;
        sleep(1);
        char sbuf[512] = {0};
        ssize_t rn = read(mfd, sbuf, sizeof(sbuf) - 1);
        int re = errno;
        close(mfd);
        printf("bb_probe: modem poll write=%zd(e=%d) read=%zd(e=%d) status=%s\n",
               wn, we, rn, re, rn > 0 ? sbuf : "-");
    }

    static const char *const cfg_paths[] = {
        "/etc/com.apple.AppleBasebandManager.plist",
        "/Library/Preferences/com.apple.AppleBasebandManager.plist",
        "/var/root/Library/Preferences/com.apple.AppleBasebandManager.plist",
        "/usr/local/standalone/firmware/Baseband",
        "/annibale/bin/set_inject",
        "/annibale/lib/libannibale-oslog.dylib"
    };
    for (size_t i = 0; i < sizeof(cfg_paths) / sizeof(cfg_paths[0]); i++) {
        struct stat st;
        if (stat(cfg_paths[i], &st) == 0) {
            printf("bb_probe: path=%s exists mode=0%o size=%lld\n",
                   cfg_paths[i], (unsigned)st.st_mode, (long long)st.st_size);
        } else {
            printf("bb_probe: path=%s missing errno=%d (%s)\n",
                   cfg_paths[i], errno, strerror(errno));
        }
    }
    return 0;
}
