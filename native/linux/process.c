#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "process.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { LOOK_EVERY_MS = 10, KILL_WAIT_MS = 1000, FIRST_SIZE = 16384 };

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void close_fd(int *fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

static void use_as(int fd, int target) {
    if (fd < 0) fd = open("/dev/null", target == STDIN_FILENO ? O_RDONLY : O_WRONLY);
    if (fd >= 0) dup2(fd, target);
}

static void sleep_ms(long ms) {
    struct timespec t = { 0, ms * 1000000L };
    nanosleep(&t, NULL);
}

// Waits for the end of `pid` until `deadline` (0: for ever). False when it still runs.
static bool reap(pid_t pid, int64_t deadline, int *status) {
    for (;;) {
        pid_t r = waitpid(pid, status, deadline ? WNOHANG : 0);
        if (r == pid) return true;
        if (r < 0 && errno != EINTR) { *status = -1; return true; }
        if (deadline && now_ms() >= deadline) return false;
        if (r == 0) sleep_ms(LOOK_EVERY_MS);
    }
}

typedef struct { uint8_t *data; size_t len, cap, max; } Output;

// False when the output is too long or there is no memory for it.
static bool keep(Output *o, const uint8_t *bytes, size_t n) {
    if (n > o->max - o->len) return false;
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : FIRST_SIZE;
        while (cap < o->len + n + 1) cap *= 2;
        uint8_t *bigger = (uint8_t *)realloc(o->data, cap);
        if (!bigger) return false;
        o->data = bigger;
        o->cap = cap;
    }
    memcpy(o->data + o->len, bytes, n);
    o->len += n;
    o->data[o->len] = '\0';
    return true;
}

// Writes `in` and reads the output side by side, so that neither side waits for the other for ever.
// Returns 0, or why the program must be stopped.
static int exchange(int *to, int *from, const uint8_t *in, size_t in_len, Output *o, int64_t deadline) {
    size_t sent = 0;
    while (*to >= 0 || *from >= 0) {
        int wait = -1;
        if (deadline) {
            int64_t left = deadline - now_ms();
            if (left <= 0) return SPATTER_RUN_TIMED_OUT;
            wait = (int)left;
        }
        struct pollfd fds[2] = { { *to, POLLOUT, 0 }, { *from, POLLIN, 0 } };  // poll skips -1
        int n = poll(fds, 2, wait);
        if (n < 0 && errno != EINTR) return SPATTER_RUN_FAILED;
        if (n <= 0) continue;
        if (fds[0].revents) {
            ssize_t w = write(*to, in + sent, in_len - sent);
            if (w > 0) sent += (size_t)w;
            // A program may end without reading all of its input; its exit code says how it went.
            if (sent == in_len || (w < 0 && errno != EAGAIN && errno != EINTR)) close_fd(to);
        }
        if (fds[1].revents) {
            uint8_t part[FIRST_SIZE];
            ssize_t r = read(*from, part, sizeof(part));
            if (r > 0 && !keep(o, part, (size_t)r)) return SPATTER_RUN_FAILED;
            if (r == 0) close_fd(from);
            if (r < 0 && errno != EAGAIN && errno != EINTR) return SPATTER_RUN_FAILED;
        }
    }
    return 0;
}

int spatter_lnx_run(
    char *const argv[], const uint8_t *in, size_t in_len,
    uint8_t **out, size_t *out_len, size_t max_out, uint32_t limit_ms
) {
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!argv || !argv[0]) return SPATTER_RUN_FAILED;
    int64_t deadline = limit_ms ? now_ms() + limit_ms : 0;

    // Close-on-exec from the start: a child started by another thread would otherwise inherit our
    // write end, and two OCR runs would each wait forever for the other's end of input.
    int input[2] = { -1, -1 }, output[2] = { -1, -1 };
    if (in && in_len > 0 && pipe2(input, O_CLOEXEC) != 0) return SPATTER_RUN_FAILED;
    if (out && pipe2(output, O_CLOEXEC) != 0) {
        close_fd(&input[0]); close_fd(&input[1]);
        return SPATTER_RUN_FAILED;
    }

    // A program that ends without reading its input must not end this app.
    struct sigaction pipe_act;
    if (sigaction(SIGPIPE, NULL, &pipe_act) == 0 && pipe_act.sa_handler == SIG_DFL) signal(SIGPIPE, SIG_IGN);

    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);  // a group of its own, so that the programs it starts can be killed with it
        use_as(input[0], STDIN_FILENO);
        use_as(output[1], STDOUT_FILENO);
        use_as(-1, STDERR_FILENO);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }
    close_fd(&input[0]);
    close_fd(&output[1]);
    if (pid < 0) {
        close_fd(&input[1]); close_fd(&output[0]);
        return SPATTER_RUN_FAILED;
    }
    setpgid(pid, pid);  // here too: the child may not have got that far yet
    if (input[1] >= 0) fcntl(input[1], F_SETFL, O_NONBLOCK);
    if (output[0] >= 0) fcntl(output[0], F_SETFL, O_NONBLOCK);

    Output o = { .max = max_out };
    int status = 0;
    int result = exchange(&input[1], &output[0], in, in_len, &o, deadline);
    close_fd(&input[1]);
    close_fd(&output[0]);
    if (result == 0 && !reap(pid, deadline, &status)) result = SPATTER_RUN_TIMED_OUT;
    if (result != 0) {
        // Not reaped yet, so the number cannot belong to another program.
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        (void)reap(pid, now_ms() + KILL_WAIT_MS, &status);
    } else {
        result = WIFEXITED(status) ? WEXITSTATUS(status) : SPATTER_RUN_FAILED;
    }
    // Half an image or half a text must not pass for the whole.
    if (result < 0 || !out) {
        free(o.data);
        return result;
    }
    *out = o.data;
    if (out_len) *out_len = o.len;
    return result;
}
