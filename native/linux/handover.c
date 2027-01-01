#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "handover.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

// True when `dir` is a real folder of this user that nobody else can enter.
static bool private_dir(const char *dir) {
    struct stat st;
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return false;
    return lstat(dir, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid() && (st.st_mode & 077) == 0;
}

static bool pipe_name(char out[PATH_MAX], const char *dir) {
    int n = snprintf(out, PATH_MAX, "%s/open", dir);
    return n > 0 && n < PATH_MAX;
}

// True when `fd` is a pipe of this user that nobody else can open.
static bool private_pipe(int fd) {
    struct stat st;
    return fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode) && st.st_uid == getuid() && (st.st_mode & 077) == 0;
}

int spatter_handover_open(const char *dir) {
    char name[PATH_MAX];
    if (!private_dir(dir) || !pipe_name(name, dir)) return -1;
    // One that was left behind by a crash. Only the app that holds the lock gets here.
    unlink(name);
    if (mkfifo(name, 0600) != 0) return -1;
    // Open for writing too: otherwise it reports its end each time a second start has closed it.
    int fd = open(name, O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0 && private_pipe(fd)) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

void spatter_handover_close(const char *dir, int fd) {
    char name[PATH_MAX];
    if (fd < 0) return;
    if (pipe_name(name, dir)) unlink(name);
    close(fd);
}

// Writes the full path. Without the file itself the running app says what is wrong with it.
static bool full_path(const char *path, char out[PATH_MAX]) {
    if (realpath(path, out)) return true;
    char here[PATH_MAX];
    int n = path[0] == '/' ? snprintf(out, PATH_MAX, "%s", path)
        : getcwd(here, sizeof(here)) ? snprintf(out, PATH_MAX, "%s/%s", here, path) : -1;
    return n > 0 && n < PATH_MAX;
}

bool spatter_handover_send(const char *dir, const char *path, unsigned limit_ms) {
    enum { TRY_EVERY_MS = 50 };
    char full[PATH_MAX] = "", name[PATH_MAX];
    if (path && path[0] && !full_path(path, full)) return false;
    size_t len = strlen(full) + 1;
    if (len > SPATTER_HANDOVER_MAX || len > PIPE_BUF || !private_dir(dir) || !pipe_name(name, dir)) return false;
    for (unsigned waited = 0;; waited += TRY_EVERY_MS) {
        // Fails at once when nobody has the pipe open, for example while the other app still starts.
        int fd = open(name, O_WRONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            bool sent = private_pipe(fd) && write(fd, full, len) == (ssize_t)len;
            close(fd);
            if (sent) return true;
        }
        if (waited >= limit_ms) return false;
        struct timespec t = { 0, TRY_EVERY_MS * 1000000L };
        nanosleep(&t, NULL);
    }
}

bool spatter_handover_next(SpatterHandover *h, int fd, char **path) {
    *path = NULL;
    for (;;) {
        char *end = memchr(h->bytes, '\0', h->len);
        if (end) {
            size_t n = (size_t)(end - h->bytes);
            bool usable = n == 0 || h->bytes[0] == '/';
            if (n > 0 && usable && !(*path = strdup(h->bytes))) usable = false;
            h->len -= n + 1;
            memmove(h->bytes, end + 1, h->len);
            if (usable) return true;
            continue;
        }
        if (h->len == sizeof(h->bytes)) h->len = 0;  // no message is that long
        ssize_t r = read(fd, h->bytes + h->len, sizeof(h->bytes) - h->len);
        if (r <= 0) return false;
        h->len += (size_t)r;
    }
}
