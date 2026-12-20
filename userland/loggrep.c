#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_masked(const char *s) {
    char out[2048];
    size_t len = strlen(s);
    char *buf = (len < sizeof(out)) ? out : (char *)malloc(len + 1);
    if (!buf) return;

    size_t i = 0, o = 0;
    while (i < len) {
        if (s[i] >= '0' && s[i] <= '9') {
            size_t j = i;
            while (j < len && s[j] >= '0' && s[j] <= '9') j++;
            if (j - i >= 9) {
                buf[o++] = '*';
                buf[o++] = '*';
                buf[o++] = '*';
            } else {
                memcpy(buf + o, s + i, j - i);
                o += (j - i);
            }
            i = j;
        } else {
            buf[o++] = s[i++];
        }
    }
    buf[o] = '\0';
    fputs(buf, stdout);
    if (o == 0 || buf[o - 1] != '\n') putchar('\n');
    if (buf != out) free(buf);
}

static int skip_line(const char *s) {
    static const char *const skips[] = {
        "DATA.QMIContext", "helper.main] Server is idle",
        "libsqlite3", "nfcd", "Personal Wallet", "roam.user", NULL
    };
    for (int i = 0; skips[i]; i++) {
        if (strstr(s, skips[i]) != NULL) return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: loggrep <file> <max_lines> <substr1> [substr2 ...]\n");
        return 2;
    }
    const char *path = argv[1];
    long max_lines = strtol(argv[2], NULL, 10);
    bool tail_mode = (max_lines < 0);
    long cap = tail_mode ? -max_lines : (max_lines == 0 ? 180 : max_lines);
    if (tail_mode && cap > 256) cap = 256;

    FILE *fp = fopen(path, "r");
    if (!fp) { perror(path); return 1; }

    char **ring = tail_mode ? (char **)calloc((size_t)cap, sizeof(char *)) : NULL;
    long *ring_ln = tail_mode ? (long *)calloc((size_t)cap, sizeof(long)) : NULL;
    char line[4096];
    long total = 0, matches = 0, printed = 0;
    while (fgets(line, sizeof(line), fp)) {
        total++;
        if (line[0] == '\n' || line[0] == '\0' || skip_line(line)) continue;
        int hit = 0;
        for (int i = 3; i < argc; i++) {
            if (strstr(line, argv[i]) != NULL) { hit = 1; break; }
        }
        if (!hit) continue;
        matches++;
        if (tail_mode && ring && ring_ln) {
            long idx = (matches - 1) % cap;
            free(ring[idx]);
            ring[idx] = strdup(line);
            ring_ln[idx] = total;
        } else if (!tail_mode && printed < cap) {
            printf("L%ld: ", total);
            print_masked(line);
            printed++;
        }
    }
    fclose(fp);
    if (tail_mode && ring && ring_ln) {
        long count = (matches < cap) ? matches : cap;
        long start = (matches < cap) ? 0 : (matches % cap);
        for (long k = 0; k < count; k++) {
            long idx = (start + k) % cap;
            if (ring[idx]) {
                printf("L%ld: ", ring_ln[idx]);
                print_masked(ring[idx]);
                free(ring[idx]);
                printed++;
            }
        }
    }
    free(ring);
    free(ring_ln);
    printf("--- loggrep done: total=%ld matches=%ld printed=%ld ---\n", total, matches, printed);
    return 0;
}
