// The shipped source itself, so the test cannot drift from what Linux builds.
#ifdef __APPLE__
#include <fcntl.h>
#include <unistd.h>
static int test_pipe2(int fds[2], int flags) {
    if (pipe(fds) != 0) return -1;
    if (flags & O_CLOEXEC) { fcntl(fds[0], F_SETFD, FD_CLOEXEC); fcntl(fds[1], F_SETFD, FD_CLOEXEC); }
    return 0;
}
#define pipe2 test_pipe2
#endif
#include <stdlib.h>
static _Thread_local int g_realloc_fails = 0;  // the test can refuse memory
static void *test_realloc(void *p, size_t n) { return g_realloc_fails ? NULL : realloc(p, n); }
#define realloc test_realloc
#include "../linux/process.c"
#undef realloc

#include <stdio.h>
#include <sys/stat.h>

// Every function returns 0, or the number of the line whose check failed.
#define CHECK(ok) do { if (!(ok)) return __LINE__; } while (0)

// Runs `script` as a program named xclip, as the app runs the real one.
static int run_fake(const char *script, const uint8_t *in, size_t n, uint8_t **out, size_t *len, size_t max, uint32_t ms) {
    char dir[] = "/tmp/spatter-process-XXXXXX", path[64];
    if (!mkdtemp(dir)) return -100;
    snprintf(path, sizeof(path), "%s/xclip", dir);
    FILE *f = fopen(path, "w");
    if (!f) return -100;
    fprintf(f, "#!/bin/sh\n%s\n", script);
    fclose(f);
    chmod(path, 0700);
    char *argv[] = { path, "-o", NULL };
    int rc = spatter_lnx_run(argv, in, n, out, len, max, ms);
    unlink(path);
    rmdir(dir);
    return rc;
}

int32_t process_ends(void) {
    uint8_t *out = NULL;
    size_t len = 0;
    CHECK(run_fake("printf abc", NULL, 0, &out, &len, 100, 20000) == 0);
    CHECK(out && len == 3 && memcmp(out, "abc", 4) == 0);
    free(out);
    CHECK(run_fake("exit 7", NULL, 0, &out, &len, 100, 20000) == 7);
    free(out);
    // More than a pipe holds, in both directions.
    size_t n = 3u << 20;
    uint8_t *big = malloc(n);
    CHECK(big);
    memset(big, 'x', n);
    CHECK(run_fake("cat", big, n, &out, &len, 4u << 20, SPATTER_RUN_NO_LIMIT) == 0);
    CHECK(out && len == n && memcmp(out, big, n) == 0);
    free(out);
    CHECK(run_fake("exit 0", big, n, NULL, NULL, 0, 20000) == 0);
    free(big);
    char *missing[] = { "/nonexistent/xclip", NULL };
    CHECK(spatter_lnx_run(missing, NULL, 0, NULL, NULL, 0, 20000) == 127);
    return 0;
}

// Hangs in every way there is: silent, after some output, with its output closed, without reading, and
// through a program of its own that keeps the output open.
int32_t process_hangs(void) {
    static uint8_t big[1 << 20];
    const char *scripts[] = {
        "sleep 30", "printf abc; sleep 30", "exec <&- >&-; sleep 30", "trap '' TERM; while :; do sleep 1; done", "sleep 30 & exit 0",
    };
    for (size_t i = 0; i < sizeof(scripts) / sizeof(scripts[0]); ++i) {
        uint8_t *out = (uint8_t *)1;
        size_t len = 1;
        int64_t start = now_ms();
        CHECK(run_fake(scripts[i], big, sizeof(big), &out, &len, 100, 400) == SPATTER_RUN_TIMED_OUT);
        CHECK(now_ms() - start >= 390 && now_ms() - start < 5000);
        CHECK(!out && len == 0);
#ifdef ONLY_THESE_CHILDREN  // not in the test run, where other tests have children too
        CHECK(waitpid(-1, NULL, WNOHANG) == -1);
#endif
    }
    return 0;
}

// What the hanging program started is ended too.
int32_t process_group(void) {
    char mark[] = "/tmp/spatter-mark-XXXXXX", script[128];
    int fd = mkstemp(mark);
    CHECK(fd >= 0);
    close(fd);
    snprintf(script, sizeof(script), "(sleep 1; rm -f %s) & sleep 30", mark);
    CHECK(run_fake(script, NULL, 0, NULL, NULL, 0, 200) == SPATTER_RUN_TIMED_OUT);
    sleep_ms(900); sleep_ms(900);
    int left = access(mark, F_OK);
    unlink(mark);
    CHECK(left == 0);
    return 0;
}

// Output that does not fit, or for which there is no memory, is not handed over in part.
int32_t process_no_half_output(void) {
    uint8_t *out = (uint8_t *)1;
    size_t len = 1;
    CHECK(run_fake("printf 12345; sleep 30", NULL, 0, &out, &len, 4, 20000) == SPATTER_RUN_FAILED);
    CHECK(!out && len == 0);
    CHECK(run_fake("printf 1234", NULL, 0, &out, &len, 4, 20000) == 0 && len == 4);
    free(out);
    g_realloc_fails = 1;
    int rc = run_fake("printf abc", NULL, 0, &out, &len, 100, 20000);
    g_realloc_fails = 0;
    CHECK(rc == SPATTER_RUN_FAILED && !out && len == 0);
    return 0;
}
