#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static int read_all(int fd, char **out, size_t *len) {
    size_t cap = 4096, n = 0; char *b = malloc(cap);
    if (!b) return -1;
    for (;;) {
        if (n + 4096 > cap) { cap *= 2; char *nb = realloc(b, cap); if (!nb) { free(b); return -1; } b = nb; }
        ssize_t r = read(fd, b + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; free(b); return -1; }
        if (r == 0) break;
        n += r;
    }
    *out = b; *len = n; return 0;
}

static int write_file(const char *path, const char *b, size_t n) {
    int fd = open(path, O_WRONLY|O_CREAT|O_TRUNC, 0666);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < n) { ssize_t w = write(fd, b + off, n - off); if (w <= 0) { close(fd); return -1; } off += w; }
    close(fd); return 0;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    char *script = NULL; size_t slen = 0;
    if (read_all(0, &script, &slen) != 0) return 1;
    unlink("/data/local/tmp/q3root.out");
    if (write_file("/data/local/tmp/q3root.sh.tmp", script, slen) != 0) return 1;
    rename("/data/local/tmp/q3root.sh.tmp", "/data/local/tmp/q3root.sh");
    const char *mark = "\n---done---\n";
    for (int i = 0; i < 600; i++) {
        usleep(100000);
        int fd = open("/data/local/tmp/q3root.out", O_RDONLY);
        if (fd < 0) continue;
        char *out = NULL; size_t n = 0;
        if (read_all(fd, &out, &n) == 0) {
            char *p = memmem(out, n, mark, strlen(mark));
            if (p) {
                size_t wl = (size_t)(p - out);
                if (wl) write(1, out, wl);
                if (wl == 0 || out[wl-1] != '\n') write(1, "\n", 1);
                _exit(0);
            }
            free(out);
        }
        close(fd);
    }
    return 1;
}
