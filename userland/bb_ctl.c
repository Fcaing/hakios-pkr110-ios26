#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int fd = open("/dev/annibale-modem", O_RDWR);
    if (fd < 0) {
        printf("bb_ctl: open /dev/annibale-modem failed errno=%d (%s)\n", errno, strerror(errno));
        return 1;
    }
    if (argc > 1) {
        char cmd[128];
        int n = snprintf(cmd, sizeof(cmd), "%s\n", argv[1]);
        ssize_t w = write(fd, cmd, (size_t)n);
        printf("bb_ctl: write %s -> %zd (e=%d)\n", argv[1], w, errno);
        sleep(1);
    } else {
        ssize_t w1 = write(fd, "online\n", 7);
        printf("bb_ctl: write online -> %zd (e=%d)\n", w1, errno);
        sleep(4);
        ssize_t w2 = write(fd, "uim\n", 4);
        printf("bb_ctl: write uim -> %zd (e=%d)\n", w2, errno);
        sleep(2);
    }
    char buf[512] = {0};
    lseek(fd, 0, SEEK_SET);
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    printf("bb_ctl: read -> %zd (e=%d) %s\n", r, errno, r > 0 ? buf : "-");
    close(fd);
    return 0;
}
