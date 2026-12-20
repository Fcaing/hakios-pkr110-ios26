#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <time.h>

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void print_ram(void) {
    uint64_t memsize = 0, physmem = 0, pagesize = 0;
    size_t sz;
    sz = sizeof(memsize); sysctlbyname("hw.memsize", &memsize, &sz, NULL, 0);
    sz = sizeof(physmem); sysctlbyname("hw.physmem", &physmem, &sz, NULL, 0);
    sz = sizeof(pagesize); sysctlbyname("hw.pagesize", &pagesize, &sz, NULL, 0);
    printf("hw.memsize=%llu (%.3f GiB)\n", (unsigned long long)memsize, (double)memsize / 1073741824.0);
    printf("hw.physmem=%llu (%.3f GiB)\n", (unsigned long long)physmem, (double)physmem / 1073741824.0);
    printf("hw.pagesize=%llu\n", (unsigned long long)pagesize);
}

int main(int argc, char **argv) {
    print_ram();
    if (argc >= 2 && strcmp(argv[1], "alloc") == 0 && argc >= 3) {
        size_t mb = (size_t)strtoull(argv[2], NULL, 10);
        size_t total = mb * 1024ULL * 1024ULL;
        size_t step = 256ULL * 1024ULL * 1024ULL;
        unsigned char **chunks = calloc((total / step) + 2, sizeof(unsigned char *));
        size_t got = 0, idx = 0;
        uint64_t t0 = now_ns();
        while (got < total) {
            size_t n = (total - got > step) ? step : (total - got);
            unsigned char *p = malloc(n);
            if (!p) { printf("malloc failed at %zu MiB\n", got / (1024*1024)); break; }
            for (size_t o = 0; o < n; o += 16384) p[o] = (unsigned char)((got + o) >> 14);
            chunks[idx++] = p;
            got += n;
        }
        double secs = (double)(now_ns() - t0) / 1e9;
        printf("ALLOC touched %zu MiB in %.2f s\n", got / (1024*1024), secs);
        for (size_t i = 0; i < idx; i++) free(chunks[i]);
        free(chunks);
        return got == total ? 0 : 1;
    }
    if (argc < 4) return 0;
    const char *mode = argv[1]; /* rx or tx */
    const char *ip = argv[2];
    int port = atoi(argv[3]);
    uint64_t tx_bytes = (argc >= 5) ? strtoull(argv[4], NULL, 10) : (16ULL * 1024ULL * 1024ULL);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, ip, &sa.sin_addr);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) { perror("connect"); close(fd); return 2; }

    static char buf[65536];
    uint64_t total = 0, t0 = now_ns();
    if (strcmp(mode, "rx") == 0) {
        for (;;) {
            ssize_t n = recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            total += (uint64_t)n;
        }
    } else if (strcmp(mode, "tx") == 0) {
        memset(buf, 0x5A, sizeof(buf));
        while (total < tx_bytes) {
            size_t want = (tx_bytes - total > sizeof(buf)) ? sizeof(buf) : (size_t)(tx_bytes - total);
            ssize_t n = send(fd, buf, want, 0);
            if (n <= 0) break;
            total += (uint64_t)n;
        }
    }
    uint64_t dt = now_ns() - t0;
    close(fd);
    double secs = (double)dt / 1e9;
    double mbps = secs > 0 ? ((double)total * 8.0 / 1e6) / secs : 0;
    printf("mode=%s bytes=%llu elapsed=%.3f s speed=%.2f Mbps (%.2f MB/s)\n",
           mode, (unsigned long long)total, secs, mbps, mbps / 8.0);
    return 0;
}
