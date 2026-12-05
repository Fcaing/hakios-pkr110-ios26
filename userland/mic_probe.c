#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    int fd = open("/dev/annibale-mic", O_RDONLY);
    if (fd < 0) {
        printf("mic_probe: open /dev/annibale-mic failed errno=%d (%s)\n", errno, strerror(errno));
        return 1;
    }
    int16_t buf[960];
    long long total_bytes = 0, nz = 0;
    int minv = 32767, maxv = -32768;
    double sq = 0.0;
    for (int i = 0; i < 50; i++) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) {
            printf("mic_probe: read %d returned %zd errno=%d (%s)\n", i, n, errno, strerror(errno));
            break;
        }
        total_bytes += n;
        int ns = (int)(n / 2);
        for (int j = 0; j < ns; j++) {
            int v = buf[j];
            if (v != 0) nz++;
            if (v < minv) minv = v;
            if (v > maxv) maxv = v;
            sq += (double)v * (double)v;
        }
    }
    close(fd);
    long long samples = total_bytes / 2;
    double rms = samples > 0 ? sqrt(sq / (double)samples) : 0.0;
    printf("mic_probe: bytes=%lld samples=%lld nz=%lld min=%d max=%d rms=%.2f\n",
           total_bytes, samples, nz, samples ? minv : 0, samples ? maxv : 0, rms);
    return 0;
}
