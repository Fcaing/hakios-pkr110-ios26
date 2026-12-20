/*
 * libannibale-fp26.dylib -- PKR110 native-APFS FairPlay & RunningBoard shim (iOS 26.6.2 23G90).
 *   1. runningboardd: real kernel-persona fallback via kpersona_find().
 *   2. com.apple.MobileInstallationHelperService, installd, installcoordinationd:
 *      - Ignore NSPOSIXErrorDomain ENOTSUP(45) on /private/var DataProtection (CONFIG_PROTECT=0).
 *      - (installd only) Ignore MIInstallerErrorDomain 120/174 SINF validation errors.
 *      - (installd only) Trigger synchronous /v1/fairplay/decrypt on finalizeInstallationWithError:
 *        (HTTP 127.0.0.1:6969 + .rw_fpdec_req_* kqueue fallback) when .rw_fpdec_armed exists.
 * Note: Native APFS (/private/var on ufs_darwin) requires zero HFSX statfs/clonefile shims.
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <netinet/in.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

extern int kpersona_find(const char *name, uid_t uid, uid_t *id, size_t *idlen);
extern id objc_retainAutorelease(id obj);

#define RW_FP_POSIX_ENOTSUP         45L
#define RW_FP_MI_ERR_SINF_NOT_VALID 120L
#define RW_FP_MI_ERR_SINF_MISSING   174L
#define RW_FP_APPS_ROOT_PRIV        "/private/var/containers/Bundle/Application"
#define RW_FP_APPS_ROOT_VAR         "/var/containers/Bundle/Application"
#define RW_FP_ARMED_MARKER_PATH     "/private/var/containers/Bundle/Application/.rw_fpdec_armed"
#define RW_FP_MH_BUNDLE             8u

static int g_fp_in_add_image_register;
static int g_fp_mi_installd_cached = -1;

static bool
rw_fp_is_rb_prog(const char *progname)
{
	return progname != NULL && strcmp(progname, "runningboardd") == 0;
}

static bool
rw_fp_is_mi_prog(const char *progname)
{
	if (progname == NULL) return false;
	return strcmp(progname, "com.apple.MobileInstallationHelperService") == 0 ||
	    strcmp(progname, "installd") == 0 ||
	    strcmp(progname, "installcoordinationd") == 0;
}

static bool
rw_fp_responds(id obj, SEL sel)
{
	if (obj == nil || sel == NULL) return false;
	return ((BOOL (*)(id, SEL, SEL))objc_msgSend)(obj, sel_registerName("respondsToSelector:"), sel) != NO;
}

static void
rw_fp_append_bytes(char *buf, size_t cap, size_t *pos, const char *src, size_t n)
{
	if (buf == NULL || cap == 0u || pos == NULL || src == NULL || *pos + 1u >= cap) return;
	size_t avail = cap - 1u - *pos;
	if (n > avail) n = avail;
	if (n > 0u) {
		memcpy(buf + *pos, src, n);
		*pos += n;
	}
	buf[*pos] = '\0';
}

static void
rw_fp_append_cstr(char *buf, size_t cap, size_t *pos, const char *s)
{
	if (s == NULL) s = "(null)";
	rw_fp_append_bytes(buf, cap, pos, s, strlen(s));
}

static void
rw_fp_append_dec(char *buf, size_t cap, size_t *pos, int val)
{
	char tmp[24];
	size_t idx = 0u;
	uint64_t u;
	if (val < 0) {
		rw_fp_append_bytes(buf, cap, pos, "-", 1u);
		u = (uint64_t)(-(int64_t)val);
	} else {
		u = (uint64_t)val;
	}
	if (u == 0u) tmp[idx++] = '0';
	else {
		while (u > 0u && idx < sizeof(tmp)) {
			tmp[idx++] = (char)('0' + (u % 10u));
			u /= 10u;
		}
	}
	while (idx > 0u) {
		idx--;
		rw_fp_append_bytes(buf, cap, pos, &tmp[idx], 1u);
	}
}

/* ---- Role 2: runningboardd (RBPersonaManager real kernel-persona fallback) ---- */

typedef BOOL (*rw_fp_rb_persona_fn)(id self, SEL _cmd, id identity, id context,
    uint32_t *out_uid, id *out_uniq);
static rw_fp_rb_persona_fn g_orig_rb_persona;

static BOOL
rw_fp_hook_rb_persona(id self, SEL _cmd, id identity, id context,
    uint32_t *out_uid, id *out_uniq)
{
	rw_fp_rb_persona_fn orig = __atomic_load_n(&g_orig_rb_persona, __ATOMIC_ACQUIRE);
	if (orig != NULL && orig(self, _cmd, identity, context, out_uid, out_uniq) != NO) {
		return YES;
	}
	SEL sel_persona_str = sel_registerName("personaString");
	SEL sel_managed_persona = sel_registerName("managedPersona");
	SEL sel_utf8 = sel_registerName("UTF8String");
	id cands[2] = { nil, nil };
	if (identity != nil && rw_fp_responds(identity, sel_persona_str)) {
		cands[0] = ((id (*)(id, SEL))objc_msgSend)(identity, sel_persona_str);
	}
	if (context != nil && rw_fp_responds(context, sel_managed_persona)) {
		cands[1] = ((id (*)(id, SEL))objc_msgSend)(context, sel_managed_persona);
	}
	for (size_t i = 0u; i < 2u; i++) {
		id cand = cands[i];
		if (cand == nil || !rw_fp_responds(cand, sel_utf8)) continue;
		const char *utf8 = ((const char *(*)(id, SEL))objc_msgSend)(cand, sel_utf8);
		if (utf8 == NULL || utf8[0] == '\0') continue;
		uid_t found_uid = (uid_t)-1;
		size_t cnt = 1u;
		if (kpersona_find(utf8, (uid_t)-1, &found_uid, &cnt) == 1 &&
		    cnt == 1u && found_uid != (uid_t)-1) {
			if (out_uid != NULL) *out_uid = (uint32_t)found_uid;
			if (out_uniq != NULL) *out_uniq = objc_retainAutorelease(cand);
			return YES;
		}
	}
	return NO;
}

static void
rw_fp_install_runningboardd_hooks(void)
{
	Class cls = objc_getClass("RBPersonaManager");
	if (cls == Nil) {
		(void)dlopen("/System/Library/PrivateFrameworks/RunningBoard.framework/RunningBoard",
		    RTLD_LAZY | RTLD_LOCAL);
		cls = objc_getClass("RBPersonaManager");
	}
	if (cls == Nil) return;
	Method m = class_getInstanceMethod(cls,
	    sel_registerName("personaForIdentity:context:personaUID:personaUniqueString:"));
	if (m != NULL) {
		IMP prev = method_getImplementation(m);
		if (prev != NULL && prev != (IMP)rw_fp_hook_rb_persona) {
			__atomic_store_n(&g_orig_rb_persona, (rw_fp_rb_persona_fn)prev, __ATOMIC_RELEASE);
			(void)method_setImplementation(m, (IMP)rw_fp_hook_rb_persona);
		}
	}
}

/* ---- Role 5: MobileInstallation non-HFSX subset (DP ENOTSUP + SINF + fpdec sync) ---- */

typedef BOOL (*rw_fp_mi_set_dp_fn)(id self, SEL _cmd, id url, long to_class, id predicate, id *err);
typedef BOOL (*rw_fp_mi_validate_sinf_fn)(id self, SEL _cmd, id *err);
typedef BOOL (*rw_fp_mi_finalize_fn)(id self, SEL _cmd, id *err);

static rw_fp_mi_set_dp_fn g_orig_mi_set_dp;
static rw_fp_mi_validate_sinf_fn g_orig_mi_validate_sinf;
static rw_fp_mi_finalize_fn g_orig_mi_finalize;
static int g_mi_set_dp_hooked;
static int g_mi_validate_sinf_hooked;
static int g_mi_finalize_hooked;
static uint32_t g_mi_fpdec_req_seq;

static bool
rw_fp_mi_is_installd(void)
{
	int cached = __atomic_load_n(&g_fp_mi_installd_cached, __ATOMIC_ACQUIRE);
	if (cached < 0) {
		const char *prog = getprogname();
		cached = (prog != NULL && strcmp(prog, "installd") == 0) ? 1 : 0;
		__atomic_store_n(&g_fp_mi_installd_cached, cached, __ATOMIC_RELEASE);
	}
	return cached != 0;
}

static bool
rw_fp_mi_is_private_var_path(const char *path)
{
	if (path == NULL || path[0] == '\0') return false;
	return strcmp(path, "/private/var") == 0 || strncmp(path, "/private/var/", 13u) == 0 ||
	    strcmp(path, "/var") == 0 || strncmp(path, "/var/", 5u) == 0;
}

static void
rw_fp_error_domain_and_code(id err_obj, const char **domain_out, long *code_out)
{
	if (domain_out != NULL) *domain_out = NULL;
	if (code_out != NULL) *code_out = 0L;
	if (err_obj == nil) return;
	SEL sel_domain = sel_registerName("domain");
	SEL sel_code = sel_registerName("code");
	SEL sel_utf8 = sel_registerName("UTF8String");
	if (domain_out != NULL && rw_fp_responds(err_obj, sel_domain)) {
		id dom = ((id (*)(id, SEL))objc_msgSend)(err_obj, sel_domain);
		if (dom != nil && rw_fp_responds(dom, sel_utf8)) {
			*domain_out = ((const char *(*)(id, SEL))objc_msgSend)(dom, sel_utf8);
		}
	}
	if (code_out != NULL && rw_fp_responds(err_obj, sel_code)) {
		*code_out = ((long (*)(id, SEL))objc_msgSend)(err_obj, sel_code);
	}
}

static BOOL
rw_fp_hook_mi_set_dp(id self, SEL _cmd, id url, long to_class, id predicate, id *err)
{
	rw_fp_mi_set_dp_fn orig = __atomic_load_n(&g_orig_mi_set_dp, __ATOMIC_ACQUIRE);
	id local_err = nil;
	if (orig == NULL) return NO;
	if (orig(self, _cmd, url, to_class, predicate, &local_err) != NO) {
		if (err != NULL) *err = local_err;
		return YES;
	}
	if (url != nil && local_err != nil) {
		const char *path = NULL, *dom = NULL;
		long code = 0L;
		SEL sel_path = sel_registerName("path");
		SEL sel_utf8 = sel_registerName("UTF8String");
		if (rw_fp_responds(url, sel_path)) {
			id path_obj = ((id (*)(id, SEL))objc_msgSend)(url, sel_path);
			if (path_obj != nil && rw_fp_responds(path_obj, sel_utf8)) {
				path = ((const char *(*)(id, SEL))objc_msgSend)(path_obj, sel_utf8);
			}
		}
		rw_fp_error_domain_and_code(local_err, &dom, &code);
		if (rw_fp_mi_is_private_var_path(path) && dom != NULL &&
		    strcmp(dom, "NSPOSIXErrorDomain") == 0 && code == RW_FP_POSIX_ENOTSUP) {
			if (err != NULL) *err = nil;
			return YES;
		}
	}
	if (err != NULL) *err = local_err;
	return NO;
}

static BOOL
rw_fp_hook_mi_validate_sinf(id self, SEL _cmd, id *err)
{
	rw_fp_mi_validate_sinf_fn orig = __atomic_load_n(&g_orig_mi_validate_sinf, __ATOMIC_ACQUIRE);
	id local_err = nil;
	if (orig == NULL) return NO;
	if (orig(self, _cmd, &local_err) != NO) {
		if (err != NULL) *err = local_err;
		return YES;
	}
	if (local_err != nil && rw_fp_mi_is_installd()) {
		const char *dom = NULL;
		long code = 0L;
		rw_fp_error_domain_and_code(local_err, &dom, &code);
		if (dom != NULL && strcmp(dom, "MIInstallerErrorDomain") == 0 &&
		    (code == RW_FP_MI_ERR_SINF_NOT_VALID || code == RW_FP_MI_ERR_SINF_MISSING)) {
			if (err != NULL) *err = nil;
			return YES;
		}
	}
	if (err != NULL) *err = local_err;
	return NO;
}

static bool
rw_fp_mi_has_app_suffix(const char *s, size_t len)
{
	if (s == NULL || len < 5u) return false;
	const char *suf = s + len - 4u;
	return suf[0] == '.' && (suf[1] == 'a' || suf[1] == 'A') &&
	    (suf[2] == 'p' || suf[2] == 'P') && (suf[3] == 'p' || suf[3] == 'P');
}

static bool
rw_fp_mi_normalize_app_bundle_path(const char *raw, char *out, size_t cap)
{
	static const char k_priv[] = RW_FP_APPS_ROOT_PRIV "/";
	static const char k_var[]  = RW_FP_APPS_ROOT_VAR "/";
	const char *rel = NULL;
	size_t rlen, rel_len, pos = 0u;
	if (out != NULL && cap > 0u) out[0] = '\0';
	if (raw == NULL || out == NULL || cap < 64u) return false;
	rlen = strlen(raw);
	while (rlen > 1u && raw[rlen - 1u] == '/') rlen--;
	if (rlen >= 1024u) return false;
	for (size_t i = 0u; i < rlen; i++) {
		unsigned char c = (unsigned char)raw[i];
		if (c < 0x20u || c == 0x7fu || c == '\\') return false;
	}
	if (rlen > sizeof(k_priv) - 1u && memcmp(raw, k_priv, sizeof(k_priv) - 1u) == 0) {
		rel = raw + (sizeof(k_priv) - 1u);
		rel_len = rlen - (sizeof(k_priv) - 1u);
	} else if (rlen > sizeof(k_var) - 1u && memcmp(raw, k_var, sizeof(k_var) - 1u) == 0) {
		rel = raw + (sizeof(k_var) - 1u);
		rel_len = rlen - (sizeof(k_var) - 1u);
	} else {
		return false;
	}
	if (rel_len < 5u || !rw_fp_mi_has_app_suffix(rel, rel_len)) return false;
	size_t seg_start = 0u;
	for (size_t i = 0u; i <= rel_len; i++) {
		if (i == rel_len || rel[i] == '/') {
			size_t slen = i - seg_start;
			if (slen == 0u) return false;
			if (slen == 1u && rel[seg_start] == '.') return false;
			if (slen == 2u && rel[seg_start] == '.' && rel[seg_start + 1u] == '.') return false;
			seg_start = i + 1u;
		}
	}
	if ((sizeof(k_priv) - 1u) + rel_len + 1u > cap) return false;
	rw_fp_append_bytes(out, cap, &pos, k_priv, sizeof(k_priv) - 1u);
	rw_fp_append_bytes(out, cap, &pos, rel, rel_len);
	return pos == (sizeof(k_priv) - 1u) + rel_len;
}

static const char *
rw_fp_mi_url_fsrep(id url)
{
	if (url == nil) return NULL;
	SEL sel_fs = sel_registerName("fileSystemRepresentation");
	if (rw_fp_responds(url, sel_fs)) {
		return ((const char *(*)(id, SEL))objc_msgSend)(url, sel_fs);
	}
	SEL sel_path = sel_registerName("path");
	SEL sel_utf8 = sel_registerName("UTF8String");
	if (rw_fp_responds(url, sel_path)) {
		id p = ((id (*)(id, SEL))objc_msgSend)(url, sel_path);
		if (p != nil && rw_fp_responds(p, sel_utf8)) {
			return ((const char *(*)(id, SEL))objc_msgSend)(p, sel_utf8);
		}
	}
	return NULL;
}

static bool
rw_fp_mi_find_app_in_container_dir(const char *container_path, char *out, size_t cap)
{
	if (container_path == NULL || container_path[0] != '/') return false;
	int dfd = open(container_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dfd < 0) return false;
	DIR *d = fdopendir(dfd);
	if (d == NULL) { close(dfd); return false; }
	struct dirent *de;
	bool found = false;
	while ((de = readdir(d)) != NULL) {
		size_t nl = strlen(de->d_name);
		if (de->d_name[0] == '.' || !rw_fp_mi_has_app_suffix(de->d_name, nl)) continue;
		char cand[1024];
		int n = snprintf(cand, sizeof(cand), "%s/%s", container_path, de->d_name);
		if (n > 0 && (size_t)n < sizeof(cand) &&
		    rw_fp_mi_normalize_app_bundle_path(cand, out, cap)) {
			found = true;
			break;
		}
	}
	closedir(d);
	return found;
}

static bool
rw_fp_mi_resolve_live_bundle_path(id installable, char *out, size_t cap)
{
	SEL sel_bc = sel_registerName("bundleContainer");
	SEL sel_bun = sel_registerName("bundle");
	SEL sel_burl = sel_registerName("bundleURL");
	SEL sel_curl = sel_registerName("containerURL");
	SEL sel_je = sel_registerName("journalEntry");

	id bc = rw_fp_responds(installable, sel_bc)
	    ? ((id (*)(id, SEL))objc_msgSend)(installable, sel_bc) : nil;
	if (bc != nil && rw_fp_responds(bc, sel_bun)) {
		id b = ((id (*)(id, SEL))objc_msgSend)(bc, sel_bun);
		if (b != nil && rw_fp_responds(b, sel_burl)) {
			const char *p = rw_fp_mi_url_fsrep(((id (*)(id, SEL))objc_msgSend)(b, sel_burl));
			if (p != NULL && rw_fp_mi_normalize_app_bundle_path(p, out, cap)) return true;
		}
	}
	if (rw_fp_responds(installable, sel_bun)) {
		id b = ((id (*)(id, SEL))objc_msgSend)(installable, sel_bun);
		if (b != nil && rw_fp_responds(b, sel_burl)) {
			const char *p = rw_fp_mi_url_fsrep(((id (*)(id, SEL))objc_msgSend)(b, sel_burl));
			if (p != NULL && rw_fp_mi_normalize_app_bundle_path(p, out, cap)) return true;
		}
	}
	if (bc != nil && rw_fp_responds(bc, sel_curl)) {
		const char *cp = rw_fp_mi_url_fsrep(((id (*)(id, SEL))objc_msgSend)(bc, sel_curl));
		if (rw_fp_mi_find_app_in_container_dir(cp, out, cap)) return true;
	}
	if (rw_fp_responds(installable, sel_je)) {
		id je = ((id (*)(id, SEL))objc_msgSend)(installable, sel_je);
		if (je != nil && rw_fp_responds(je, sel_bc)) {
			id jbc = ((id (*)(id, SEL))objc_msgSend)(je, sel_bc);
			if (jbc != nil && rw_fp_responds(jbc, sel_curl)) {
				const char *cp = rw_fp_mi_url_fsrep(((id (*)(id, SEL))objc_msgSend)(jbc, sel_curl));
				if (rw_fp_mi_find_app_in_container_dir(cp, out, cap)) return true;
			}
		}
	}
	return false;
}

static bool
rw_fp_mi_try_http_decrypt(const char *bundle_path)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) return false;
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(6969);
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	int rc = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
	if (rc < 0 && errno != EINPROGRESS) { close(fd); return false; }
	if (rc < 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLOUT, .revents = 0 };
		int soerr = 0;
		socklen_t slen = sizeof(soerr);
		if (poll(&pfd, 1, 1500) <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0 || soerr != 0) {
			close(fd);
			return false;
		}
	}
	if (fl >= 0) (void)fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
	struct timeval stv = { 5, 0 }, rtv = { 45, 0 };
	(void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));

	size_t blen = strlen(bundle_path);
	char req[1408];
	int rlen = snprintf(req, sizeof(req),
	    "POST /v1/fairplay/decrypt HTTP/1.1\r\n"
	    "Host: 127.0.0.1:6969\r\n"
	    "Content-Type: text/plain\r\n"
	    "Content-Length: %zu\r\n"
	    "Connection: close\r\n\r\n%s", blen, bundle_path);
	if (rlen <= 0 || (size_t)rlen >= sizeof(req)) { close(fd); return false; }
	size_t off = 0u;
	while (off < (size_t)rlen) {
		ssize_t nw = send(fd, req + off, (size_t)rlen - off, 0);
		if (nw < 0 && errno == EINTR) continue;
		if (nw <= 0) { close(fd); return false; }
		off += (size_t)nw;
	}
	char resp[512];
	size_t got = 0u;
	for (;;) {
		ssize_t nr = recv(fd, resp + got, sizeof(resp) - 1u - got, 0);
		if (nr < 0 && errno == EINTR) continue;
		if (nr <= 0) break;
		got += (size_t)nr;
		if (got >= sizeof(resp) - 1u) {
			char drain[256];
			while (recv(fd, drain, sizeof(drain), 0) > 0) {}
			break;
		}
	}
	close(fd);
	resp[got] = '\0';
	return got >= 12u && strncmp(resp, "HTTP/1.", 7u) == 0 && strstr(resp, " 200 ") != NULL;
}

static void
rw_fp_mi_sync_decrypt_bundle(const char *bundle_path)
{
	if (bundle_path == NULL || bundle_path[0] == '\0') return;
	if (rw_fp_mi_try_http_decrypt(bundle_path)) return;
	char tmp_path[192], req_path[192];
	uint32_t seq = __atomic_fetch_add(&g_mi_fpdec_req_seq, 1u, __ATOMIC_RELAXED) + 1u;
	size_t p1 = 0u, p2 = 0u;
	tmp_path[0] = '\0';
	req_path[0] = '\0';
	rw_fp_append_cstr(tmp_path, sizeof(tmp_path), &p1, RW_FP_APPS_ROOT_PRIV "/.rw_fpdec_tmp_");
	rw_fp_append_dec(tmp_path, sizeof(tmp_path), &p1, (int)getpid());
	rw_fp_append_cstr(tmp_path, sizeof(tmp_path), &p1, "_");
	rw_fp_append_dec(tmp_path, sizeof(tmp_path), &p1, (int)(seq & 0x7fffffffu));

	rw_fp_append_cstr(req_path, sizeof(req_path), &p2, RW_FP_APPS_ROOT_PRIV "/.rw_fpdec_req_");
	rw_fp_append_dec(req_path, sizeof(req_path), &p2, (int)getpid());
	rw_fp_append_cstr(req_path, sizeof(req_path), &p2, "_");
	rw_fp_append_dec(req_path, sizeof(req_path), &p2, (int)(seq & 0x7fffffffu));

	int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) return;
	size_t blen = strlen(bundle_path);
	bool wr_ok = true;
	size_t off = 0u;
	while (off < blen) {
		ssize_t nw = write(fd, bundle_path + off, blen - off);
		if (nw < 0 && errno == EINTR) continue;
		if (nw <= 0) { wr_ok = false; break; }
		off += (size_t)nw;
	}
	if (wr_ok && write(fd, "\n", 1u) != 1) wr_ok = false;
	(void)fchmod(fd, 0644);
	if (close(fd) != 0) wr_ok = false;
	if (!wr_ok || rename(tmp_path, req_path) != 0) {
		(void)unlink(tmp_path);
		return;
	}
	for (unsigned step = 0u; step < 900u; step++) {
		if (access(req_path, F_OK) != 0) return;
		(void)usleep(50000u);
	}
	(void)unlink(req_path);
}

static BOOL
rw_fp_hook_mi_finalize_install(id self, SEL _cmd, id *err)
{
	rw_fp_mi_finalize_fn orig = __atomic_load_n(&g_orig_mi_finalize, __ATOMIC_ACQUIRE);
	if (orig == NULL) return NO;
	if (orig(self, _cmd, err) == NO || self == nil) return NO;
	SEL sel_ph = sel_registerName("isPlaceholderInstall");
	if (rw_fp_responds(self, sel_ph) && ((BOOL (*)(id, SEL))objc_msgSend)(self, sel_ph) != NO) {
		return YES;
	}
	if (access(RW_FP_ARMED_MARKER_PATH, F_OK) != 0) return YES;
	char bundle_path[1024];
	if (!rw_fp_mi_resolve_live_bundle_path(self, bundle_path, sizeof(bundle_path))) return YES;
	char sc_dir[1056];
	int sn = snprintf(sc_dir, sizeof(sc_dir), "%s/SC_Info", bundle_path);
	struct stat scst;
	if (sn <= 0 || (size_t)sn >= sizeof(sc_dir) || stat(sc_dir, &scst) != 0 || !S_ISDIR(scst.st_mode)) {
		return YES;
	}
	rw_fp_mi_sync_decrypt_bundle(bundle_path);
	return YES;
}

static bool
rw_fp_mi_all_hooked(void)
{
	if (__atomic_load_n(&g_mi_set_dp_hooked, __ATOMIC_ACQUIRE) == 0) return false;
	if (rw_fp_mi_is_installd()) {
		return __atomic_load_n(&g_mi_validate_sinf_hooked, __ATOMIC_ACQUIRE) != 0 &&
		    __atomic_load_n(&g_mi_finalize_hooked, __ATOMIC_ACQUIRE) != 0;
	}
	return true;
}

static bool
rw_fp_mi_try_install(void)
{
	Class fm = objc_getClass("MIFileManager");
	if (fm != Nil && __atomic_load_n(&g_mi_set_dp_hooked, __ATOMIC_ACQUIRE) == 0) {
		Method m = class_getInstanceMethod(fm,
		    sel_registerName("setDataProtectionClassOfItemAtURL:toClass:ifPredicate:error:"));
		if (m != NULL) {
			int expect = 0;
			if (__atomic_compare_exchange_n(&g_mi_set_dp_hooked, &expect, 1, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
				IMP prev = method_getImplementation(m);
				__atomic_store_n(&g_orig_mi_set_dp, (rw_fp_mi_set_dp_fn)prev, __ATOMIC_RELEASE);
				(void)method_setImplementation(m, (IMP)rw_fp_hook_mi_set_dp);
			}
		}
	}
	if (rw_fp_mi_is_installd() && __atomic_load_n(&g_mi_validate_sinf_hooked, __ATOMIC_ACQUIRE) == 0) {
		Class eb = objc_getClass("MIExecutableBundle");
		Method m = (eb != Nil) ? class_getInstanceMethod(eb, sel_registerName("validateSinfWithError:")) : NULL;
		if (m != NULL) {
			int expect = 0;
			if (__atomic_compare_exchange_n(&g_mi_validate_sinf_hooked, &expect, 1, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
				IMP prev = method_getImplementation(m);
				__atomic_store_n(&g_orig_mi_validate_sinf, (rw_fp_mi_validate_sinf_fn)prev, __ATOMIC_RELEASE);
				(void)method_setImplementation(m, (IMP)rw_fp_hook_mi_validate_sinf);
			}
		}
	}
	if (rw_fp_mi_is_installd() && __atomic_load_n(&g_mi_finalize_hooked, __ATOMIC_ACQUIRE) == 0) {
		Class ib = objc_getClass("MIInstallableBundle");
		Method m = (ib != Nil) ? class_getInstanceMethod(ib, sel_registerName("finalizeInstallationWithError:")) : NULL;
		if (m != NULL) {
			int expect = 0;
			if (__atomic_compare_exchange_n(&g_mi_finalize_hooked, &expect, 1, false,
			    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
				IMP prev = method_getImplementation(m);
				__atomic_store_n(&g_orig_mi_finalize, (rw_fp_mi_finalize_fn)prev, __ATOMIC_RELEASE);
				(void)method_setImplementation(m, (IMP)rw_fp_hook_mi_finalize_install);
			}
		}
	}
	return rw_fp_mi_all_hooked();
}

static void
rw_fp_image_inspect(const struct mach_header *mh, uint32_t *filetype_out, const char **base_out)
{
	*filetype_out = 0u;
	*base_out = NULL;
	if (mh == NULL || mh->magic != MH_MAGIC_64) return;
	const struct mach_header_64 *mh64 = (const struct mach_header_64 *)mh;
	*filetype_out = mh64->filetype;
	if (mh64->ncmds == 0u || mh64->ncmds > 4096u || mh64->sizeofcmds > (4u * 1024u * 1024u)) return;
	const uint8_t *cur = (const uint8_t *)(mh64 + 1);
	const uint8_t *cmd_end = cur + mh64->sizeofcmds;
	for (uint32_t i = 0u; i < mh64->ncmds; i++) {
		if ((size_t)(cmd_end - cur) < sizeof(struct load_command)) return;
		const struct load_command *lc = (const struct load_command *)cur;
		if (lc->cmdsize < sizeof(struct load_command) || (size_t)(cmd_end - cur) < (size_t)lc->cmdsize) return;
		if (lc->cmd == LC_ID_DYLIB && lc->cmdsize >= sizeof(struct dylib_command)) {
			const struct dylib_command *dc = (const struct dylib_command *)cur;
			uint32_t off = dc->dylib.name.offset;
			if (off >= sizeof(struct dylib_command) && off < lc->cmdsize) {
				const char *name = (const char *)(cur + off);
				if (memchr(name, '\0', (size_t)(lc->cmdsize - off)) != NULL) {
					const char *slash = strrchr(name, '/');
					*base_out = (slash != NULL && slash[1] != '\0') ? (slash + 1) : name;
				}
			}
			return;
		}
		cur += lc->cmdsize;
	}
}

static void
rw_fp_mi_add_image(const struct mach_header *mh, intptr_t slide)
{
	(void)slide;
	if (__atomic_load_n(&g_fp_in_add_image_register, __ATOMIC_ACQUIRE) != 0 || rw_fp_mi_all_hooked()) {
		return;
	}
	uint32_t ftype = 0u;
	const char *base = NULL;
	rw_fp_image_inspect(mh, &ftype, &base);
	if (ftype != RW_FP_MH_BUNDLE && (base == NULL ||
	    (strstr(base, "InstalledContent") == NULL &&
	     strstr(base, "MobileInstallation") == NULL &&
	     strcmp(base, "AppInstallCoordinator") != 0))) {
		return;
	}
	(void)rw_fp_mi_try_install();
}

static void
rw_fp_install_mi_hooks(void)
{
	if (rw_fp_mi_try_install()) return;
	__atomic_store_n(&g_fp_in_add_image_register, 1, __ATOMIC_RELEASE);
	_dyld_register_func_for_add_image(rw_fp_mi_add_image);
	__atomic_store_n(&g_fp_in_add_image_register, 0, __ATOMIC_RELEASE);
	(void)rw_fp_mi_try_install();
}

__attribute__((constructor))
static void
rw_fp26_init(void)
{
	const char *prog = getprogname();
	if (rw_fp_is_rb_prog(prog)) {
		rw_fp_install_runningboardd_hooks();
	} else if (rw_fp_is_mi_prog(prog)) {
		rw_fp_install_mi_hooks();
	}
}
