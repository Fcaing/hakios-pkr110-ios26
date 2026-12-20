#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

struct xnu_rt_metrics {
    uint32_t rmx_locks;
    uint32_t rmx_mtu;
    uint32_t rmx_hopcount;
    int32_t  rmx_expire;
    uint32_t rmx_recvpipe;
    uint32_t rmx_sendpipe;
    uint32_t rmx_ssthresh;
    uint32_t rmx_rtt;
    uint32_t rmx_rttvar;
    uint32_t rmx_pksent;
    uint32_t rmx_filler[4];
};

struct xnu_rt_msghdr {
    uint16_t rtm_msglen;
    uint8_t  rtm_version;
    uint8_t  rtm_type;
    uint16_t rtm_index;
    int      rtm_flags;
    int      rtm_addrs;
    pid_t    rtm_pid;
    int      rtm_seq;
    int      rtm_errno;
    int      rtm_use;
    uint32_t rtm_inits;
    struct xnu_rt_metrics rtm_rmx;
};

#define XNU_RTM_VERSION 5
#define XNU_RTM_ADD     0x1
#define XNU_RTM_DELETE  0x2
#define XNU_RTF_UP      0x1
#define XNU_RTF_GATEWAY 0x2
#define XNU_RTF_STATIC  0x800
#define XNU_RTA_DST     0x1
#define XNU_RTA_GATEWAY 0x2
#define XNU_RTA_NETMASK 0x4

static int add_default_route(const char *gw_str) {
    struct in_addr gw_addr;
    if (inet_aton(gw_str, &gw_addr) == 0) {
        printf("route add default -> invalid gw %s\n", gw_str);
        return -1;
    }

    int s = socket(PF_ROUTE, SOCK_RAW, AF_INET);
    if (s < 0) {
        printf("route socket failed errno=%d (%s)\n", errno, strerror(errno));
        return -1;
    }

    for (int pass = 0; pass < 2; pass++) {
        struct {
            struct xnu_rt_msghdr hdr;
            struct sockaddr_in dst;
            struct sockaddr_in gw;
            struct sockaddr_in mask;
        } msg;

        memset(&msg, 0, sizeof(msg));
        msg.hdr.rtm_msglen = sizeof(msg);
        msg.hdr.rtm_version = XNU_RTM_VERSION;
        msg.hdr.rtm_type = (pass == 0) ? XNU_RTM_DELETE : XNU_RTM_ADD;
        msg.hdr.rtm_flags = XNU_RTF_UP | XNU_RTF_GATEWAY | XNU_RTF_STATIC;
        msg.hdr.rtm_addrs = XNU_RTA_DST | XNU_RTA_GATEWAY | XNU_RTA_NETMASK;
        msg.hdr.rtm_pid = getpid();
        msg.hdr.rtm_seq = pass + 1;

        msg.dst.sin_len = sizeof(msg.dst);
        msg.dst.sin_family = AF_INET;
        msg.gw.sin_len = sizeof(msg.gw);
        msg.gw.sin_family = AF_INET;
        msg.gw.sin_addr = gw_addr;
        msg.mask.sin_len = sizeof(msg.mask);
        msg.mask.sin_family = AF_INET;

        ssize_t w = write(s, &msg, sizeof(msg));
        if (pass == 1) {
            int err = (w < 0) ? errno : 0;
            printf("route add default %s -> rc=%zd errno=%d (%s)\n",
                gw_str, w, err, err ? strerror(err) : "ok");
            close(s);
            return (w < 0 && err != EEXIST) ? -1 : 0;
        }
    }
    close(s);
    return 0;
}

static size_t skip_dns_name(const uint8_t *buf, size_t len, size_t off) {
    while (off < len) {
        uint8_t c = buf[off];
        if (c == 0) {
            return off + 1;
        }
        if ((c & 0xc0u) == 0xc0u) {
            return (off + 2 <= len) ? (off + 2) : len;
        }
        off += 1u + c;
    }
    return len;
}

static int dns_query_a(const char *dns_ip, uint32_t *out_ip_be) {
    uint8_t q[64];
    static const char *labels[] = { "captive", "apple", "com" };
    size_t off = 12;

    memset(q, 0, sizeof(q));
    q[0] = 0xab; q[1] = 0xcd; /* ID */
    q[2] = 0x01; q[3] = 0x00; /* RD=1 */
    q[5] = 1;                 /* QDCOUNT=1 */
    for (size_t i = 0; i < 3; i++) {
        size_t l = strlen(labels[i]);
        q[off++] = (uint8_t)l;
        memcpy(q + off, labels[i], l);
        off += l;
    }
    q[off++] = 0;
    q[off++] = 0; q[off++] = 1; /* TYPE A */
    q[off++] = 0; q[off++] = 1; /* CLASS IN */

    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        printf("dns socket failed errno=%d\n", errno);
        return -1;
    }
    struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_len = sizeof(sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    inet_aton(dns_ip, &sa.sin_addr);

    ssize_t sent = sendto(s, q, off, 0, (struct sockaddr *)&sa, sizeof(sa));
    if (sent < 0) {
        printf("dns sendto failed errno=%d (%s)\n", errno, strerror(errno));
        close(s);
        return -1;
    }

    uint8_t rx[512];
    ssize_t r = recvfrom(s, rx, sizeof(rx), 0, NULL, NULL);
    int r_err = errno;
    close(s);
    if (r < 12) {
        printf("dns recvfrom failed rc=%zd errno=%d (%s)\n", r, r_err, strerror(r_err));
        return -1;
    }

    uint16_t qd = (uint16_t)((rx[4] << 8) | rx[5]);
    uint16_t an = (uint16_t)((rx[6] << 8) | rx[7]);
    size_t pos = 12;
    for (uint16_t i = 0; i < qd && pos < (size_t)r; i++) {
        pos = skip_dns_name(rx, (size_t)r, pos) + 4u;
    }
    for (uint16_t i = 0; i < an && pos + 10 <= (size_t)r; i++) {
        pos = skip_dns_name(rx, (size_t)r, pos);
        if (pos + 10 > (size_t)r) break;
        uint16_t rtype = (uint16_t)((rx[pos] << 8) | rx[pos + 1]);
        uint16_t rdlen = (uint16_t)((rx[pos + 8] << 8) | rx[pos + 9]);
        pos += 10u;
        if (pos + rdlen > (size_t)r) break;
        if (rtype == 1u && rdlen == 4u) {
            memcpy(out_ip_be, rx + pos, 4);
            struct in_addr ina = { .s_addr = *out_ip_be };
            printf("DNS captive.apple.com -> %s (rx_bytes=%zd)\n", inet_ntoa(ina), r);
            return 0;
        }
        pos += rdlen;
    }
    printf("DNS no A record in %zd bytes (qd=%u an=%u)\n", r, qd, an);
    return -1;
}

static int http_get(uint32_t ip_be) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        printf("http socket failed errno=%d\n", errno);
        return -1;
    }
    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_len = sizeof(sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(80);
    sa.sin_addr.s_addr = ip_be;

    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        printf("HTTP connect failed errno=%d (%s)\n", errno, strerror(errno));
        close(s);
        return -1;
    }

    static const char req[] =
        "GET /hotspot-detect.html HTTP/1.0\r\n"
        "Host: captive.apple.com\r\n"
        "Connection: close\r\n\r\n";
    if (send(s, req, sizeof(req) - 1u, 0) < 0) {
        printf("HTTP send failed errno=%d (%s)\n", errno, strerror(errno));
        close(s);
        return -1;
    }

    char buf[1024];
    ssize_t total = 0;
    while (total < (ssize_t)sizeof(buf) - 1) {
        ssize_t n = recv(s, buf + total, sizeof(buf) - 1u - (size_t)total, 0);
        if (n <= 0) break;
        total += n;
    }
    buf[total] = '\0';
    close(s);

    if (total > 240) {
        buf[240] = '\0';
    }
    printf("HTTP rx=%zd:\n%s\n", total, buf);
    return (total > 0) ? 0 : -1;
}

static int derive_pdp_gw(char *out, size_t cap) {
    struct ifaddrs *ifas = NULL;
    if (getifaddrs(&ifas) != 0 || !ifas) return -1;
    int rc = -1;
    for (struct ifaddrs *p = ifas; p; p = p->ifa_next) {
        if (!p->ifa_name || strcmp(p->ifa_name, "pdp_ip0") != 0) continue;
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        uint32_t ip = ntohl(((struct sockaddr_in *)p->ifa_addr)->sin_addr.s_addr);
        uint32_t gw_ip = (ip & 0xffffff00u) | 2u;
        struct in_addr a = { .s_addr = htonl(gw_ip) };
        snprintf(out, cap, "%s", inet_ntoa(a));
        rc = 0;
        break;
    }
    freeifaddrs(ifas);
    return rc;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char auto_gw[32];
    const char *gw = "10.209.46.2";
    if (argc > 1) {
        gw = argv[1];
    } else if (derive_pdp_gw(auto_gw, sizeof(auto_gw)) == 0) {
        gw = auto_gw;
        printf("auto gw -> %s\n", gw);
    }
    const char *dns = (argc > 2) ? argv[2] : "223.5.5.5";

    add_default_route(gw);
    uint32_t ip_be = 0;
    if (dns_query_a(dns, &ip_be) == 0) {
        http_get(ip_be);
    }
    return 0;
}
