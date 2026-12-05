#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>

static int read_inject(char *buf, size_t sz) {
	size_t n = sz - 1;
	if (sysctlbyname("kern.exec_inject", buf, &n, NULL, 0) != 0) {
		fprintf(stderr, "sysctl read kern.exec_inject: %s\n", strerror(errno));
		return -1;
	}
	buf[n] = '\0';
	return 0;
}

static int write_inject(const char *buf) {
	if (sysctlbyname("kern.exec_inject", NULL, NULL, (void *)buf, strlen(buf) + 1) != 0) {
		fprintf(stderr, "sysctl write kern.exec_inject: %s\n", strerror(errno));
		return 1;
	}
	printf("kern.exec_inject = %s\n", buf);
	return 0;
}

int main(int argc, char **argv) {
	char cur[4096], out[4096];
	if (argc == 1) {
		if (read_inject(cur, sizeof(cur)) != 0) return 1;
		printf("kern.exec_inject = %s\n", cur);
		return 0;
	}
	if (strcmp(argv[1], "append") == 0 && argc >= 4) {
		char grp[1024] = "";
		if (read_inject(cur, sizeof(cur)) != 0) return 1;
		for (int i = 2; i < argc; i++) {
			if (i > 2) strlcat(grp, " ", sizeof(grp));
			strlcat(grp, argv[i], sizeof(grp));
		}
		if (strstr(cur, grp) != NULL) {
			printf("kern.exec_inject unchanged = %s\n", cur);
			return 0;
		}
		snprintf(out, sizeof(out), "%s%s%s", cur, cur[0] ? ";" : "", grp);
		return write_inject(out);
	}
	if (strcmp(argv[1], "strip") == 0 && argc == 3) {
		size_t llen = strlen(argv[2]);
		if (read_inject(cur, sizeof(cur)) != 0) return 1;
		out[0] = '\0';
		char *p = cur;
		while (*p) {
			char *semi = strchr(p, ';');
			if (semi) *semi = '\0';
			while (*p == ' ') p++;
			if (*p && !(strncmp(p, argv[2], llen) == 0 && (p[llen] == '\0' || p[llen] == ' '))) {
				if (out[0]) strlcat(out, ";", sizeof(out));
				strlcat(out, p, sizeof(out));
			}
			if (!semi) break;
			p = semi + 1;
		}
		return write_inject(out);
	}
	fprintf(stderr, "usage: set_inject [append LIB PROC...|strip LIB]\n");
	return 2;
}
