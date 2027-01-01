// Runs helper programs such as xclip and tesseract. Needs no GTK.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum {
    SPATTER_RUN_FAILED = -1,     // not started, ended by a signal, or its output could not be kept
    SPATTER_RUN_TIMED_OUT = -2,  // stopped because it took too long
    SPATTER_RUN_NO_LIMIT = 0,    // for programs that wait for the user
    SPATTER_RUN_MAX_OUTPUT = 64 * 1024 * 1024,
};

// Runs argv[0] from PATH without a shell, and waits for it for at most `limit_ms`. Then it is killed
// together with the programs it started. `in` is its standard input. `out` takes its standard output:
// a buffer for free() that ends with a zero byte, or NULL. Returns the exit code or a SPATTER_RUN_ value.
// Output is kept only when the program ended by itself and all of it fit in `max_out`.
int spatter_lnx_run(
    char *const argv[], const uint8_t *in, size_t in_len,
    uint8_t **out, size_t *out_len, size_t max_out, uint32_t limit_ms
);
