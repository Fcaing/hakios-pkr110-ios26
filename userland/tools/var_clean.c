#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct entry { char path[PATH_MAX]; unsigned long long bytes; };
static int cmp_desc(const void *a, const void *b) {
    unsigned long long x = ((const struct entry *)a)->bytes, y = ((const struct entry *)b)->bytes;
    return (x < y) - (x > y);
}

static unsigned long long walk_sz(const char *p, dev_t dev, int depth) {
    struct stat st;
    if (depth > 32 || lstat(p, &st) != 0 || st.st_dev != dev) return 0;
    if (!S_ISDIR(st.st_mode)) return (unsigned long long)st.st_blocks * 512ULL;
    DIR *d = opendir(p);
    if (!d) return 0;
    unsigned long long sum = 0;
    struct dirent *de;
    char buf[PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (snprintf(buf, sizeof(buf), "%s/%s", p, de->d_name) >= (int)sizeof(buf)) continue;
        sum += walk_sz(buf, dev, depth + 1);
    }
    closedir(d);
    return sum;
}

static unsigned long long walk_rm(const char *p, dev_t dev, int keep_self, int depth) {
    struct stat st;
    if (depth > 32 || lstat(p, &st) != 0 || st.st_dev != dev) return 0;
    if (!S_ISDIR(st.st_mode)) {
        unsigned long long b = (unsigned long long)st.st_blocks * 512ULL;
        return (unlink(p) == 0) ? b : 0;
    }
    DIR *d = opendir(p);
    if (!d) return 0;
    unsigned long long freed = 0;
    struct dirent *de;
    char buf[PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (snprintf(buf, sizeof(buf), "%s/%s", p, de->d_name) >= (int)sizeof(buf)) continue;
        freed += walk_rm(buf, dev, 0, depth + 1);
    }
    closedir(d);
    if (!keep_self) rmdir(p);
    return freed;
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: var_clean du|rm <path>\n"); return 2; }
    const char *cmd = argv[1], *root = argv[2];
    struct stat rst;
    if (lstat(root, &rst) != 0) { perror(root); return 1; }
    if (strcmp(cmd, "du") == 0) {
        DIR *d = opendir(root);
        if (!d) { perror(root); return 1; }
        struct entry *list = NULL;
        size_t n = 0, cap = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            if (n == cap) { cap = cap ? cap * 2 : 64; list = realloc(list, cap * sizeof(*list)); }
            snprintf(list[n].path, PATH_MAX, "%s/%s", root, de->d_name);
            list[n].bytes = walk_sz(list[n].path, rst.st_dev, 0);
            n++;
        }
        closedir(d);
        qsort(list, n, sizeof(*list), cmp_desc);
        for (size_t i = 0; i < n; i++)
            printf("%8.2f MiB %12llu %s\n", (double)list[i].bytes / 1048576.0, list[i].bytes, list[i].path);
        return 0;
    }
    if (strcmp(cmd, "rm") == 0) {
        if (strncmp(root, "/private/var/", 13) != 0 || strlen(root) <= 13 || strstr(root, "..")) {
            fprintf(stderr, "refusing path: %s\n", root);
            return 3;
        }
        unsigned long long freed = walk_rm(root, rst.st_dev, S_ISDIR(rst.st_mode), 0);
        printf("freed %.2f MiB (%llu B) under %s\n", (double)freed / 1048576.0, freed, root);
        return 0;
    }
    return 2;
}
