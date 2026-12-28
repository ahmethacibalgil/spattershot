#pragma once
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "macos_bridge.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <gtk/gtk.h>

// Runtime display-server helpers (0-network, env-based only).
bool spatter_lnx_is_wayland(void);
bool spatter_lnx_has_x11(void);
bool spatter_lnx_has_cmd(const char *cmd);

// Private 0700 cache directory helper (~/.cache/spattershot).
// Writes null-terminated path to out_buf and returns true on success.
bool spatter_lnx_cache_dir(char *out_buf, size_t out_size);

// Safe fork/execvp subprocess execution (no shell invocation, zero injection).
// Optionally feeds stdin_buf (stdin_len bytes) and captures stdout into a malloc'd buffer.
// Returns exit code (0 on success), or -1 on spawn/exec error.
int spatter_lnx_run_argv(
    char *const argv[],
    const uint8_t *stdin_buf,
    size_t stdin_len,
    uint8_t **stdout_buf,
    size_t *stdout_len
);

// Same as above, but also sets stdout capture cap (default 64 MiB).
int spatter_lnx_run_argv_cap(
    char *const argv[],
    const uint8_t *stdin_buf,
    size_t stdin_len,
    uint8_t **stdout_buf,
    size_t *stdout_len,
    size_t max_stdout_bytes
);

// Non-blocking pipe helpers (O_NONBLOCK | O_CLOEXEC).
int spatter_lnx_make_pipe(int fds[2]);
void spatter_lnx_pipe_write_u8(int fd, uint8_t val);

// Overlay event pipe sender (defined in linux_bridge_overlay.c).
void spatter_lnx_overlay_emit(uint32_t ev_code, uint64_t obj_id);

// Hides Privacy Shield pins while SpatterShot itself captures the screen. Calls nest.
// X11 and Wayland offer no per-window exclusion from other apps' capture or screen sharing.
// Returns true when a window was actually taken off screen by this call.
bool spatter_lnx_pins_conceal(void);
void spatter_lnx_pins_reveal(void);

// Tray event pipe sender (defined in linux_bridge_tray.c).
void spatter_lnx_tray_emit(uint8_t code);

// GTK main-loop initialization helper (defined in linux_bridge_overlay.c).
// Safe to call repeatedly; returns true when a display connection is available.
bool spatter_lnx_gtk_ensure(void);
void spatter_lnx_gtk_pump(void);

// Places a not-yet-shown window at a monitor-relative position through gtk-layer-shell
// (defined in linux_bridge_overlay.c). Returns false when layer-shell is unavailable.
bool spatter_lnx_layer_place(GtkWindow *win, GdkMonitor *mon, int x, int y);

// PNG encoding helper used by clipboard (defined in linux_bridge_image.c).
uint8_t *spatter_lnx_encode_png_rgba(
    const uint8_t *rgba_ptr,
    uint64_t w,
    uint64_t h,
    size_t *out_len
);

// Safe strdup / string helpers.
char *spatter_lnx_strdup(const char *s);
char *spatter_lnx_strndup(const char *s, size_t n);
