/*
 * pkr_store_ctl.c -- Board-independent Anisette / App Store / FairPlay / APNs
 * control & diagnostic CLI for OnePlus Ace 5 Pro (PKR110).
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "redwood_anisette_util.h"

#define PKR_SAPD_DIR          "/private/var/hakios_sapd"
#define PKR_STOREFRONT_PATH   "/private/var/hakios_sapd/storefront.txt"
#define PKR_STORE_COMPAT_PATH "/private/var/hakios_sapd/store_compat_all.txt"
#define PKR_APNS_TOKEN_PATH   "/private/var/hakios_sapd/apns_token.txt"
#define PKR_APNS_P12_PATH     "/private/var/hakios_sapd/apns_identity.p12"
#define PKR_APNS_PASS_PATH    "/private/var/hakios_sapd/apns_identity.pass"
#define PKR_APNS_PASS_ALT     "/private/var/hakios_sapd/apns_p12_pass.txt"
#define PKR_FP_CRED_DIR       "/private/var/hakios/fairplay"
#define PKR_FP_ARMED_PATH     "/private/var/containers/Bundle/Application/.rw_fpdec_armed"
#define PKR_FP_DEV_PATH       "/dev/hakios_fp"
#define PKR_MOBILE_UID        ((uid_t)501u)
#define PKR_MOBILE_GID        ((gid_t)501u)
#define PKR_APNS_TOKEN_MIN    64u
#define PKR_APNS_TOKEN_MAX    128u

static bool
parse_http_resp(const uint8_t *buf, size_t len, int *status_out, size_t *body_len_out)
{
	if (status_out != NULL) *status_out = 0;
	if (body_len_out != NULL) *body_len_out = 0u;
	if (buf == NULL || len < 16u) return false;
	if (!(buf[0] == 'H' && buf[1] == 'T' && buf[2] == 'T' && buf[3] == 'P' && buf[4] == '/')) {
		return false;
	}
	size_t sp = 0u;
	while (sp < len && sp < 16u && buf[sp] != ' ') sp++;
	if (sp + 4u > len || buf[sp] != ' ') return false;
	uint8_t d0 = buf[sp + 1u], d1 = buf[sp + 2u], d2 = buf[sp + 3u];
	if (d0 < '0' || d0 > '9' || d1 < '0' || d1 > '9' || d2 < '0' || d2 > '9') return false;
	int code = (int)(d0 - '0') * 100 + (int)(d1 - '0') * 10 + (int)(d2 - '0');
	size_t hdr_end = 0u;
	bool found = false;
	for (size_t i = sp + 4u; i + 3u < len; i++) {
		if (buf[i] == '\r' && buf[i + 1u] == '\n' && buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
			hdr_end = i + 4u;
			found = true;
			break;
		}
	}
	if (!found) return false;
	if (status_out != NULL) *status_out = code;
	if (body_len_out != NULL) *body_len_out = len - hdr_end;
	return true;
}

static int
write_atomic_text(const char *path, const char *text, mode_t mode, bool chown_mobile)
{
	char tmp[256];
	int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
	if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
	if (fd < 0) return -1;
	size_t len = strlen(text);
	size_t off = 0u;
	while (off < len) {
		ssize_t w = write(fd, text + off, len - off);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) {
			close(fd);
			unlink(tmp);
			return -1;
		}
		off += (size_t)w;
	}
	if (fchmod(fd, mode) != 0) {
		close(fd);
		unlink(tmp);
		return -1;
	}
	if (chown_mobile) {
		(void)fchown(fd, PKR_MOBILE_UID, PKR_MOBILE_GID);
	}
	if (fsync(fd) != 0 || close(fd) != 0) {
		unlink(tmp);
		return -1;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

static bool
probe_http_get_body(const char *url, int *http_code_out, char *body_out, size_t body_cap, size_t *body_len_out)
{
	if (http_code_out != NULL) *http_code_out = 0;
	if (body_len_out != NULL) *body_len_out = 0u;
	if (body_out != NULL && body_cap > 0u) body_out[0] = '\0';

	char host[128], path[192], port_s[16];
	uint16_t port = 0u;
	if (!rw_anisette_parse_http_endpoint(url, host, sizeof(host), &port, path, sizeof(path))) {
		return false;
	}
	snprintf(port_s, sizeof(port_s), "%u", (unsigned)port);

	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	if (getaddrinfo(host, port_s, &hints, &res) != 0 || res == NULL) return false;

	int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
	if (sock < 0) { freeaddrinfo(res); return false; }

	bool is_loopback = (strcmp(host, "127.0.0.1") == 0 || strcmp(host, "localhost") == 0);
	struct timeval tv = { .tv_sec = is_loopback ? 16 : 3, .tv_usec = 0 };
	(void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	(void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(sock, res->ai_addr, res->ai_addrlen) != 0) {
		close(sock);
		freeaddrinfo(res);
		return false;
	}
	freeaddrinfo(res);

	char req[512];
	int rlen = snprintf(req, sizeof(req),
	    "GET %s HTTP/1.0\r\nHost: %s:%u\r\nAccept: application/json\r\nConnection: close\r\n\r\n",
	    path, host, (unsigned)port);
	if (rlen <= 0 || (size_t)rlen >= sizeof(req)) { close(sock); return false; }
	size_t sent = 0u;
	while (sent < (size_t)rlen) {
		ssize_t w = send(sock, req + sent, (size_t)rlen - sent, 0);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) { close(sock); return false; }
		sent += (size_t)w;
	}

	uint8_t resp[8192];
	size_t total = 0u;
	while (total < sizeof(resp) - 1u) {
		ssize_t r = recv(sock, resp + total, sizeof(resp) - 1u - total, 0);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break;
		total += (size_t)r;
	}
	close(sock);
	resp[total] = '\0';

	int code = 0;
	size_t blen = 0u;
	if (!parse_http_resp(resp, total, &code, &blen)) return false;
	if (http_code_out != NULL) *http_code_out = code;
	if (code != 200 || blen == 0u || blen > total) return false;

	const char *body = (const char *)(resp + (total - blen));
	if (body_out != NULL && body_cap > 1u) {
		size_t cp = blen < body_cap - 1u ? blen : body_cap - 1u;
		memcpy(body_out, body, cp);
		body_out[cp] = '\0';
		if (body_len_out != NULL) *body_len_out = cp;
	} else if (body_len_out != NULL) {
		*body_len_out = blen;
	}
	return true;
}

static bool
probe_anisette_http(const char *url, int *http_code_out, bool *has_mid_out,
    bool *has_otp_out, bool *has_lu_out, uint64_t *rinfo_out)
{
	char body[4096];
	size_t blen = 0u;
	if (has_mid_out != NULL) *has_mid_out = false;
	if (has_otp_out != NULL) *has_otp_out = false;
	if (has_lu_out != NULL) *has_lu_out = false;
	if (rinfo_out != NULL) *rinfo_out = RW_ANISETTE_DEFAULT_RINFO;
	if (!probe_http_get_body(url, http_code_out, body, sizeof(body), &blen)) return false;
	return rw_anisette_check_json_body(body, blen, has_mid_out, has_otp_out, has_lu_out, rinfo_out);
}

static bool
probe_store_amd_http(const char *base_url, int *http_code_out, bool *has_mid_out, bool *has_otp_out)
{
	char full[384], body[4096];
	size_t blen = strlen(base_url), rlen = 0u;
	if (has_mid_out != NULL) *has_mid_out = false;
	if (has_otp_out != NULL) *has_otp_out = false;
	while (blen > 0u && base_url[blen - 1u] == '/') blen--;
	int n = snprintf(full, sizeof(full), "%.*s/store", (int)blen, base_url);
	if (n <= 0 || (size_t)n >= sizeof(full)) return false;
	if (!probe_http_get_body(full, http_code_out, body, sizeof(body), &rlen)) return false;
	return rw_anisette_check_store_json_body(body, rlen, has_mid_out, has_otp_out);
}

static bool
probe_kbsync_http(const char *base_url, int *http_code_out, bool *has_kb_out, uint64_t *bytes_out)
{
	char full[384], body[4096];
	size_t blen = strlen(base_url), rlen = 0u;
	if (has_kb_out != NULL) *has_kb_out = false;
	if (bytes_out != NULL) *bytes_out = 0ULL;
	while (blen > 0u && base_url[blen - 1u] == '/') blen--;
	int n = snprintf(full, sizeof(full), "%.*s/kbsync?dsid=1", (int)blen, base_url);
	if (n <= 0 || (size_t)n >= sizeof(full)) return false;
	if (!probe_http_get_body(full, http_code_out, body, sizeof(body), &rlen)) return false;
	return rw_anisette_check_kbsync_json_body(body, rlen, has_kb_out, bytes_out);
}

static bool
read_anisette_url(char *clean, size_t cap)
{
	char raw[320] = "";
	int fd = open(RW_ANISETTE_URL_PATH, O_RDONLY);
	if (fd < 0) return false;
	ssize_t n = read(fd, raw, sizeof(raw) - 1u);
	close(fd);
	if (n <= 0) return false;
	raw[n] = '\0';
	return rw_anisette_sanitize_url(raw, clean, cap);
}

static int
cmd_anisette(int argc, char **argv)
{
	if (argc < 3) {
		char clean[320] = "";
		if (read_anisette_url(clean, sizeof(clean))) {
			printf("ANISETTE_RELAY=%s\n", clean);
		} else {
			printf("ANISETTE_RELAY=off\n");
		}
		return 0;
	}
	if (strcmp(argv[2], "off") == 0) {
		unlink(RW_ANISETTE_URL_PATH);
		int sh_http = 0;
		(void)probe_http_get_body("http://127.0.0.1:6969/shutdown", &sh_http, NULL, 0u, NULL);
		printf("ANISETTE_RELAY_SET=off\n");
		return 0;
	}
	if (strcmp(argv[2], "reprovision") == 0) {
		int ahttp = 0;
		bool amid = false, aotp = false, alu = false;
		uint64_t arinfo = 0ULL;
		bool aok = probe_anisette_http("http://127.0.0.1:6969/reprovision",
		    &ahttp, &amid, &aotp, &alu, &arinfo);
		printf("ANISETTE_REPROVISION_%s http=%d mid=%d otp=%d lu=%d rinfo=%llu\n",
		    aok ? "PASS" : "FAIL", ahttp, amid ? 1 : 0, aotp ? 1 : 0, alu ? 1 : 0,
		    (unsigned long long)arinfo);
		return aok ? 0 : 1;
	}
	if (strcmp(argv[2], "reprovision-store") == 0) {
		int shttp = 0;
		bool smid = false, sotp = false;
		char body[4096];
		size_t rlen = 0u;
		bool sok = probe_http_get_body("http://127.0.0.1:6969/store?reprovision=1",
		    &shttp, body, sizeof(body), &rlen) &&
		    rw_anisette_check_store_json_body(body, rlen, &smid, &sotp);
		printf("ANISETTE_REPROVISION_STORE_%s http=%d amd_m=%d amd=%d\n",
		    sok ? "PASS" : "FAIL", shttp, smid ? 1 : 0, sotp ? 1 : 0);
		return sok ? 0 : 1;
	}
	const char *url_arg = (strcmp(argv[2], "local") == 0) ? "http://127.0.0.1:6969" : argv[2];
	char clean[320] = "";
	if (!rw_anisette_sanitize_url(url_arg, clean, sizeof(clean))) {
		printf("Invalid Anisette URL (use local | http://host:port | https://host/path | off | reprovision | reprovision-store)\n");
		return 2;
	}
	(void)mkdir(PKR_SAPD_DIR, 0755);
	char with_nl[324];
	snprintf(with_nl, sizeof(with_nl), "%s\n", clean);
	if (write_atomic_text(RW_ANISETTE_URL_PATH, with_nl, 0644, true) != 0) {
		perror("write anisette_url.txt");
		return 3;
	}
	printf("ANISETTE_RELAY_SET=%s\n", clean);
	return 0;
}

static int
cmd_test_anisette(int argc, char **argv)
{
	char url[320] = "";
	if (argc >= 3) {
		if (!rw_anisette_sanitize_url(argv[2], url, sizeof(url))) {
			printf("ANISETTE_TEST_FAIL invalid_url\n");
			return 2;
		}
	} else if (!read_anisette_url(url, sizeof(url))) {
		printf("ANISETTE_TEST_OFF (run: pkr_store_ctl anisette local)\n");
		return 2;
	}
	if (strncmp(url, "https://", 8u) == 0) {
		printf("ANISETTE_TEST_SKIP_HTTPS url=%s\n", url);
		return 0;
	}
	int hhttp = 0;
	char hbody[1024];
	size_t hlen = 0u;
	bool hok = false;
	{
		char full[384];
		size_t blen = strlen(url);
		while (blen > 0u && url[blen - 1u] == '/') blen--;
		snprintf(full, sizeof(full), "%.*s/health", (int)blen, url);
		hok = probe_http_get_body(full, &hhttp, hbody, sizeof(hbody), &hlen);
		printf("ANISETTE_HEALTH_%s http=%d body=%s\n", hok ? "PASS" : "FAIL", hhttp, hok ? hbody : "(none)");
	}

	int ahttp = 0;
	bool amid = false, aotp = false, alu = false;
	uint64_t arinfo = 0ULL;
	bool aok = probe_anisette_http(url, &ahttp, &amid, &aotp, &alu, &arinfo);
	printf("ANISETTE_TEST_%s url=%s http=%d mid=%d otp=%d lu=%d rinfo=%llu\n",
	    aok ? "PASS" : "FAIL", url, ahttp, amid ? 1 : 0, aotp ? 1 : 0, alu ? 1 : 0,
	    (unsigned long long)arinfo);

	bool all_ok = hok && aok;
	if (rw_anisette_is_loopback_url(url)) {
		int shttp = 0, khttp = 0, fhttp = 0;
		bool smid = false, sotp = false, has_kb = false;
		uint64_t kb_bytes = 0ULL;
		bool sok = probe_store_amd_http(url, &shttp, &smid, &sotp);
		printf("ANISETTE_STORE_TEST_%s http=%d amd_m=%d amd=%d\n",
		    sok ? "PASS" : "FAIL", shttp, smid ? 1 : 0, sotp ? 1 : 0);
		bool kok = probe_kbsync_http(url, &khttp, &has_kb, &kb_bytes);
		printf("ANISETTE_KBSYNC_TEST_%s http=%d bytes=%llu\n",
		    kok ? "PASS" : "FAIL", khttp, (unsigned long long)kb_bytes);

		char fp_url[384], fp_body[2048];
		size_t blen = strlen(url), fp_len = 0u;
		while (blen > 0u && url[blen - 1u] == '/') blen--;
		snprintf(fp_url, sizeof(fp_url), "%.*s/v1/fairplay/status", (int)blen, url);
		bool fok = probe_http_get_body(fp_url, &fhttp, fp_body, sizeof(fp_body), &fp_len);
		printf("FAIRPLAY_HTTP_STATUS_%s http=%d body=%s\n", fok ? "PASS" : "FAIL", fhttp, fok ? fp_body : "(none)");
		all_ok = all_ok && sok && kok && fok;
	}
	return all_ok ? 0 : 1;
}

static int
cmd_storefront(int argc, char **argv)
{
	if (argc < 3) {
		char sf[64] = "143465-19,29 (default)";
		int fd = open(PKR_STOREFRONT_PATH, O_RDONLY);
		if (fd >= 0) {
			ssize_t n = read(fd, sf, sizeof(sf) - 1u);
			close(fd);
			if (n > 0) {
				sf[n] = '\0';
				sf[strcspn(sf, "\r\n \t")] = '\0';
			}
		}
		printf("storefront=%s\n", sf);
		return 0;
	}
	char buf[80];
	size_t l = strlen(argv[2]);
	if (l == 0u || l > 48u) {
		printf("Invalid storefront id\n");
		return 2;
	}
	for (size_t i = 0u; i < l; i++) {
		unsigned char c = (unsigned char)argv[2][i];
		if (!((c >= '0' && c <= '9') || c == '-' || c == ',')) {
			printf("Invalid storefront characters\n");
			return 2;
		}
	}
	(void)mkdir(PKR_SAPD_DIR, 0755);
	snprintf(buf, sizeof(buf), "%s\n", argv[2]);
	if (write_atomic_text(PKR_STOREFRONT_PATH, buf, 0644, true) != 0) {
		perror("write storefront.txt");
		return 1;
	}
	printf("STOREFRONT_SET=%s\n", argv[2]);
	return 0;
}

static int
cmd_store_compat(int argc, char **argv)
{
	const char *sub = (argc >= 3) ? argv[2] : "status";
	if (strcmp(sub, "on") == 0) {
		(void)mkdir(PKR_SAPD_DIR, 0755);
		if (write_atomic_text(PKR_STORE_COMPAT_PATH, "1\n", 0644, false) != 0) {
			perror("write store_compat_all.txt");
			return 1;
		}
		printf("store-compat: on\n");
		return 0;
	}
	if (strcmp(sub, "off") == 0) {
		if (unlink(PKR_STORE_COMPAT_PATH) != 0 && errno != ENOENT) {
			perror("unlink store_compat_all.txt");
			return 1;
		}
		printf("store-compat: off\n");
		return 0;
	}
	if (strcmp(sub, "status") == 0) {
		int on = 0;
		int fd = open(PKR_STORE_COMPAT_PATH, O_RDONLY);
		if (fd >= 0) {
			char buf[16];
			ssize_t n = read(fd, buf, sizeof(buf) - 1u);
			close(fd);
			for (ssize_t i = 0; i < n; i++) {
				if (buf[i] == '1') { on = 1; break; }
			}
		}
		printf("store-compat: %s\n", on ? "on" : "off");
		return 0;
	}
	printf("Usage: pkr_store_ctl store-compat <on|off|status>\n");
	return 2;
}

static bool
apns_normalize_hex(const char *raw, char *out, size_t cap, size_t *len_out)
{
	if (out != NULL && cap > 0u) out[0] = '\0';
	if (len_out != NULL) *len_out = 0u;
	if (raw == NULL || out == NULL || cap <= PKR_APNS_TOKEN_MAX) return false;
	const char *s = raw;
	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
	size_t raw_len = strlen(s);
	while (raw_len > 0u && (s[raw_len - 1u] == ' ' || s[raw_len - 1u] == '\t' ||
	       s[raw_len - 1u] == '\r' || s[raw_len - 1u] == '\n')) {
		raw_len--;
	}
	if (raw_len < PKR_APNS_TOKEN_MIN || raw_len > PKR_APNS_TOKEN_MAX || (raw_len & 1u) != 0u) return false;
	if (raw_len >= cap) return false;
	for (size_t i = 0u; i < raw_len; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c >= '0' && c <= '9') out[i] = (char)c;
		else if (c >= 'a' && c <= 'f') out[i] = (char)c;
		else if (c >= 'A' && c <= 'F') out[i] = (char)(c - 'A' + 'a');
		else { out[0] = '\0'; return false; }
	}
	out[raw_len] = '\0';
	if (len_out != NULL) *len_out = raw_len;
	return true;
}

static int
cmd_apns_token(int argc, char **argv)
{
	const char *sub = (argc >= 3) ? argv[2] : "status";
	if (strcmp(sub, "status") == 0) {
		int fd = open(PKR_APNS_TOKEN_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) {
			printf("APNS_TOKEN=%s path=%s\n", (errno == ENOENT) ? "absent" : "error", PKR_APNS_TOKEN_PATH);
			return (errno == ENOENT) ? 0 : 1;
		}
		char raw[PKR_APNS_TOKEN_MAX + 32u];
		ssize_t n = read(fd, raw, sizeof(raw) - 1u);
		close(fd);
		if (n <= 0) { printf("APNS_TOKEN=invalid path=%s\n", PKR_APNS_TOKEN_PATH); return 1; }
		raw[n] = '\0';
		char norm[PKR_APNS_TOKEN_MAX + 1u];
		size_t tlen = 0u;
		if (!apns_normalize_hex(raw, norm, sizeof(norm), &tlen)) {
			memset(raw, 0, sizeof(raw));
			printf("APNS_TOKEN=invalid path=%s\n", PKR_APNS_TOKEN_PATH);
			return 1;
		}
		printf("APNS_TOKEN=configured len=%zu bytes=%zu preview=%.4s...%.4s\n",
		    tlen, tlen / 2u, norm, norm + tlen - 4u);
		memset(raw, 0, sizeof(raw));
		memset(norm, 0, sizeof(norm));
		return 0;
	}
	if (strcmp(sub, "set") == 0 && argc >= 4) {
		char norm[PKR_APNS_TOKEN_MAX + 4u];
		size_t tlen = 0u;
		if (!apns_normalize_hex(argv[3], norm, sizeof(norm) - 2u, &tlen)) {
			printf("APNS_TOKEN_SET=fail reason=invalid_hex\n");
			return 2;
		}
		norm[tlen] = '\n';
		norm[tlen + 1u] = '\0';
		(void)mkdir(PKR_SAPD_DIR, 0755);
		int rc = write_atomic_text(PKR_APNS_TOKEN_PATH, norm, 0644, true);
		printf("APNS_TOKEN_SET=%s len=%zu preview=%.4s...%.4s\n",
		    rc == 0 ? "ok" : "fail", tlen, norm, norm + tlen - 4u);
		memset(norm, 0, sizeof(norm));
		return rc == 0 ? 0 : 1;
	}
	if (strcmp(sub, "clear") == 0) {
		if (unlink(PKR_APNS_TOKEN_PATH) != 0 && errno != ENOENT) return 1;
		printf("APNS_TOKEN_CLEAR=ok\n");
		return 0;
	}
	printf("Usage: pkr_store_ctl apns-token <status|set <hex>|clear>\n");
	return 2;
}

static void
check_p12_file(const char *label, const char *path, bool *exists_out, bool *perm_ok_out)
{
	struct stat st;
	if (lstat(path, &st) != 0) {
		if (exists_out) *exists_out = false;
		if (perm_ok_out) *perm_ok_out = false;
		printf("%s: absent (%s)\n", label, path);
		return;
	}
	bool is_reg = S_ISREG(st.st_mode);
	bool perm_ok = is_reg && ((st.st_mode & 0077u) == 0u);
	if (exists_out) *exists_out = is_reg;
	if (perm_ok_out) *perm_ok_out = perm_ok;
	printf("%s: present size=%lld mode=%04o perm_0600=%s path=%s\n",
	    label, (long long)st.st_size, (unsigned)(st.st_mode & 0777u),
	    perm_ok ? "OK" : "WARN_TOO_OPEN", path);
}

static int
cmd_apns_status(void)
{
	bool p12_ok = false, p12_perm = false, pass_ok = false, pass_perm = false;
	check_p12_file("apns_p12", PKR_APNS_P12_PATH, &p12_ok, &p12_perm);
	const char *pass_path = (access(PKR_APNS_PASS_PATH, F_OK) == 0) ? PKR_APNS_PASS_PATH : PKR_APNS_PASS_ALT;
	check_p12_file("apns_pass", pass_path, &pass_ok, &pass_perm);
	char *tok_argv[3] = { "pkr_store_ctl", "apns-token", "status" };
	(void)cmd_apns_token(3, tok_argv);
	return (p12_ok && !p12_perm) ? 1 : 0;
}

static size_t
count_cred_files(void)
{
	DIR *d = opendir(PKR_FP_CRED_DIR);
	if (d == NULL) return 0u;
	size_t cnt = 0u;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.') continue;
		const char *ext = strrchr(de->d_name, '.');
		if (ext == NULL) continue;
		if (strcmp(ext, ".bin") == 0 || strcmp(ext, ".hex") == 0 ||
		    strcmp(ext, ".txt") == 0 || strcmp(ext, ".fpsenr1") == 0 ||
		    strcmp(ext, ".fpsenr2") == 0) {
			cnt++;
		}
	}
	closedir(d);
	return cnt;
}

static int
cmd_fp_status(void)
{
	struct stat st;
	bool dev_ok = (lstat(PKR_FP_DEV_PATH, &st) == 0 && S_ISCHR(st.st_mode));
	printf("fp_dev: %s mode=%04o\n", dev_ok ? "LIVE" : "ABSENT", dev_ok ? (unsigned)(st.st_mode & 0777u) : 0u);
#ifdef __APPLE__
	char buf[256] = "";
	size_t len = sizeof(buf) - 1u;
	if (sysctlbyname("hw.hakios_fp_stats", buf, &len, NULL, 0) == 0) {
		buf[len < sizeof(buf) ? len : sizeof(buf) - 1u] = '\0';
		printf("fp_sysctl: %s\n", buf);
	} else {
		printf("fp_sysctl: unavailable (%s)\n", strerror(errno));
	}
#endif
	size_t creds = count_cred_files();
	bool armed = (access(PKR_FP_ARMED_PATH, F_OK) == 0);
	printf("fp_creds: count=%zu dir=%s armed_marker=%s\n",
	    creds, PKR_FP_CRED_DIR, armed ? "present" : "absent");
	return dev_ok ? 0 : 1;
}

static int
cmd_doctor(void)
{
	int warnings = 0;

	bool fp_dev = (access(PKR_FP_DEV_PATH, F_OK) == 0);
	bool fpdec_bin = (access("/annibale/bin/redwood_fpdec", X_OK) == 0);
	bool ani_bin = (access("/annibale/bin/redwood_anisetted", X_OK) == 0);
	bool ani_pl = (access("/System/Library/LaunchDaemons/com.redwood.anisetted.plist", R_OK) == 0);
	printf("kernel_fp_dev: %s (%s)\n", fp_dev ? "PASS" : "MISSING", PKR_FP_DEV_PATH);
	printf("fpdec_bin: %s (/annibale/bin/redwood_fpdec)\n", fpdec_bin ? "PASS" : "MISSING");
	printf("anisetted_ondevice: bin=%s plist=%s\n", ani_bin ? "PASS" : "MISSING", ani_pl ? "PASS" : "MISSING");
	if (!fp_dev || !fpdec_bin || !ani_bin || !ani_pl) warnings++;

	(void)cmd_fp_status();

	bool ic_store = false, ic_fp = false;
	int ifd = open("/annibale/etc/inject.conf", O_RDONLY);
	if (ifd >= 0) {
		char ic[8192];
		ssize_t n = read(ifd, ic, sizeof(ic) - 1u);
		close(ifd);
		if (n > 0) {
			ic[n] = '\0';
			ic_store = (strstr(ic, "libannibale-store26.dylib") != NULL &&
			            strstr(ic, "akd") != NULL &&
			            strstr(ic, "apsd") != NULL &&
			            strstr(ic, "appstored") != NULL);
			ic_fp = (strstr(ic, "libannibale-fp26.dylib") != NULL &&
			         strstr(ic, "installd") != NULL);
		}
	}
	printf("inject_conf: store26=%s fp26=%s\n", ic_store ? "OK" : "MISSING", ic_fp ? "OK" : "MISSING");
	if (!ic_store || !ic_fp) warnings++;

	char url[320] = "";
	if (read_anisette_url(url, sizeof(url))) {
		printf("anisette_relay: %s\n", url);
		if (strncmp(url, "http://", 7u) == 0) {
			char *targv[3] = { "pkr_store_ctl", "test-anisette", url };
			if (cmd_test_anisette(3, targv) != 0) warnings++;
		}
	} else {
		printf("anisette_relay: off (enable via: pkr_store_ctl anisette local)\n");
	}

	(void)cmd_apns_status();
	printf("PKR_STORE_DOCTOR_%s warnings=%d\n", warnings == 0 ? "PASS" : "WARN", warnings);
	return warnings == 0 ? 0 : 1;
}

static void
usage(void)
{
	printf("Usage: pkr_store_ctl <doctor|fp-status|anisette [local|off|<url>|reprovision|reprovision-store]|"
	       "test-anisette [url]|storefront [id]|store-compat <on|off|status>|apns-status|apns-token <status|set <hex>|clear>|reboot-bootloader|reboot-fastboot>\n");
}

int
main(int argc, char **argv)
{
	const char *cmd = argc >= 2 ? argv[1] : "doctor";
	if (strcmp(cmd, "doctor") == 0) return cmd_doctor();
	if (strcmp(cmd, "fp-status") == 0) return cmd_fp_status();
	if (strcmp(cmd, "anisette") == 0) return cmd_anisette(argc, argv);
	if (strcmp(cmd, "test-anisette") == 0) return cmd_test_anisette(argc, argv);
	if (strcmp(cmd, "storefront") == 0) return cmd_storefront(argc, argv);
	if (strcmp(cmd, "store-compat") == 0) return cmd_store_compat(argc, argv);
	if (strcmp(cmd, "apns-status") == 0) return cmd_apns_status();
	if (strcmp(cmd, "apns-token") == 0) return cmd_apns_token(argc, argv);
	if (strcmp(cmd, "reboot-bootloader") == 0 || strcmp(cmd, "reboot-fastboot") == 0) {
#ifdef __APPLE__
		int val = (strcmp(cmd, "reboot-bootloader") == 0) ? 2 : 3;
		printf("%s: requesting kern.annibale.halt=%d...\n", cmd, val);
		fflush(stdout);
		if (sysctlbyname("kern.annibale.halt", NULL, NULL, &val, sizeof(val)) != 0) {
			perror("sysctlbyname(kern.annibale.halt)");
			return 1;
		}
		return 0;
#else
		return 1;
#endif
	}
	usage();
	return 2;
}
