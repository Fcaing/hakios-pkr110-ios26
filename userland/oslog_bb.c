#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

extern void os_log_set_hook(uint8_t level, void (^hook)(uint8_t type, void *msg));
extern char *os_log_copy_decorated_message(uint8_t type, void *msg);

static int g_fd = -1;
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_reenter_key;
static atomic_int g_file_lines = 0;

static void say_line(const char *s) {
    if (!s || !*s) return;
    sysctlbyname("kern.annibale.say", NULL, NULL, (void *)s, strlen(s));
}

static int has_any(const char *hay, const char *const *needles) {
    for (int i = 0; needles[i]; i++) {
        if (strstr(hay, needles[i]) != NULL) return 1;
    }
    return 0;
}

static void write_masked(int fd, const char *hdr, size_t hlen, const char *txt) {
    char stack_buf[2048];
    size_t len = strlen(txt);
    char *buf = (len < sizeof(stack_buf)) ? stack_buf : (char *)malloc(len + 1);
    if (!buf) return;

    size_t i = 0;
    size_t o = 0;
    while (i < len) {
        if (txt[i] >= '0' && txt[i] <= '9') {
            size_t j = i;
            while (j < len && txt[j] >= '0' && txt[j] <= '9') {
                j++;
            }
            if (j - i >= 9) {
                buf[o++] = '*';
                buf[o++] = '*';
                buf[o++] = '*';
            } else {
                memcpy(buf + o, txt + i, j - i);
                o += (j - i);
            }
            i = j;
        } else {
            buf[o++] = txt[i++];
        }
    }

    pthread_mutex_lock(&g_mtx);
    if (hlen > 0) (void)write(fd, hdr, hlen);
    if (o > 0) (void)write(fd, buf, o);
    (void)write(fd, "\n", 1);
    pthread_mutex_unlock(&g_mtx);

    if (buf != stack_buf) {
        free(buf);
    }
}

__attribute__((constructor))
static void oslog_bb_init(void) {
    const char *prog = getprogname();
    if (!prog) prog = "?";
    if (strcmp(prog, "CommCenter") != 0 && strcmp(prog, "abm-helper") != 0) {
        return;
    }

    pthread_key_create(&g_reenter_key, NULL);

    const char *chosen = "/tmp/bb_oslog.txt";
    int fd = open(chosen, O_WRONLY | O_CREAT | O_APPEND, 0666);
    int err1 = errno;
    if (fd >= 0) {
        fchmod(fd, 0666);
    } else {
        chosen = "/var/wireless/Library/Logs/bb_oslog.txt";
        fd = open(chosen, O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (fd >= 0) fchmod(fd, 0666);
    }
    g_fd = fd;

    char init_msg[256];
    if (fd >= 0) {
        snprintf(init_msg, sizeof(init_msg), "oslog_bb[%d %s]: opened %s", (int)getpid(), prog, chosen);
    } else {
        snprintf(init_msg, sizeof(init_msg), "oslog_bb[%d %s]: open failed e1=%d e2=%d", (int)getpid(), prog, err1, errno);
    }
    say_line(init_msg);

    os_log_set_hook(0x00, ^(uint8_t type, void *msg) {
        if (!msg || pthread_getspecific(g_reenter_key) != NULL) return;
        pthread_setspecific(g_reenter_key, (void *)(uintptr_t)1);

        char *txt = os_log_copy_decorated_message(type, msg);
        if (txt) {
            static const char *const want[] = {
                "telephony.abm", "telephony.bb", "telephony.sim", "telephony.reg",
                "telephony.data", "telephony.uim", "AppleBaseband", "ApplePDP",
                "IOABP", "BBUpdater", "QMUX", "BHI", "0xe0000", "Baseband",
                "bb.ctr", "reset", "Reset", "timeout", "Timeout", "boot", "Boot",
                "performBootup", "fail", "Fail", "error", "Error", "SIM", "UIM",
                "NAS", "kRat", "reg.mdl", "reg.ctr", "5G", "Standalone", "IMS", "sig.", NULL
            };
            static const char *const skips[] = {
                "ipc.svc.qmi", "compression", "basebandtracing", "libtu", ":util]", NULL
            };
            if (has_any(txt, want) && !has_any(txt, skips)) {
                int fl = atomic_fetch_add(&g_file_lines, 1);
                if (g_fd >= 0 && fl < 25000) {
                    char hdr[96];
                    int hlen = snprintf(hdr, sizeof(hdr), "[pid=%d proc=%s t=%u] ", (int)getpid(), prog, (unsigned)type);
                    write_masked(g_fd, hdr, hlen > 0 ? (size_t)hlen : 0, txt);
                }
            }
            free(txt);
        }
        pthread_setspecific(g_reenter_key, NULL);
    });
}
