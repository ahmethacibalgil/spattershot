#define _POSIX_C_SOURCE 200809L
#include "macos_bridge.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// Minimal POSIX/Linux fallback bridge keeping exact 85-symbol ABI parity with macOS and Windows.
// Compiles with zero network libraries and safe no-op returns until a full X11/Wayland backend is added.

static char *dup_empty_ocr_array(void) {
    char *s = (char *)malloc(3);
    if (!s) return NULL;
    memcpy(s, "[]", 3);
    return s;
}

// OCR (sync + async)
const char *spatter_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h;
    return dup_empty_ocr_array();
}
void spatter_ocr_free(const char *ptr) {
    if (ptr) free((void *)ptr);
}
int32_t spatter_ocr_init_fd(void) { return -1; }
uint64_t spatter_ocr_start(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t accurate) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h; (void)accurate;
    return 0u;
}
uint64_t spatter_ocr_poll_result_job(void) { return 0u; }
const char *spatter_ocr_take_result(void) { return NULL; }
void spatter_ocr_destroy(void) {}

// Image decode
uint64_t spatter_decode_begin(const uint8_t *data_ptr, uint64_t data_len) {
    (void)data_ptr; (void)data_len;
    return 0u;
}
uint64_t spatter_decode_w(void) { return 0u; }
uint64_t spatter_decode_h(void) { return 0u; }
uint64_t spatter_decode_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_decode_free(void) {}

// Resample & text
uint64_t spatter_resample_rgba(
    const uint8_t *src_ptr,
    uint64_t src_len,
    uint64_t src_w,
    uint64_t src_h,
    uint64_t crop_x,
    uint64_t crop_y,
    uint64_t crop_w,
    uint64_t crop_h,
    uint8_t *dst_ptr,
    uint64_t dst_len,
    uint64_t dst_w,
    uint64_t dst_h
) {
    (void)src_ptr; (void)src_len; (void)src_w; (void)src_h;
    (void)crop_x; (void)crop_y; (void)crop_w; (void)crop_h;
    (void)dst_ptr; (void)dst_len; (void)dst_w; (void)dst_h;
    return 0u;
}
uint64_t spatter_measure_text_px(const uint8_t *text_ptr, uint64_t text_len, uint32_t font_px, uint32_t with_bg) {
    (void)text_ptr; (void)text_len; (void)font_px; (void)with_bg;
    return 0u;
}
uint64_t spatter_draw_text_rgba(
    uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    int32_t x,
    int32_t y,
    const uint8_t *text_ptr,
    uint64_t text_len,
    uint32_t font_px,
    uint32_t r,
    uint32_t g,
    uint32_t b,
    uint32_t with_bg
) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h;
    (void)x; (void)y; (void)text_ptr; (void)text_len;
    (void)font_px; (void)r; (void)g; (void)b; (void)with_bg;
    return 0u;
}

// JPEG encode
uint64_t spatter_encode_jpeg_begin(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t quality_pct) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h; (void)quality_pct;
    return 0u;
}
uint64_t spatter_encode_jpeg_len(void) { return 0u; }
uint64_t spatter_encode_jpeg_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_encode_jpeg_free(void) {}

// Permissions / relaunch / toast
uint32_t spatter_check_screen_permission(void) { return 1u; }
uint32_t spatter_request_screen_permission(void) { return 1u; }
void spatter_open_screen_settings(void) {}
uint32_t spatter_prompt_screen_permission_alert(void) { return 2u; }
void spatter_relaunch_self(void) {}
void spatter_hud_toast_show(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t duration_ms) {
    (void)utf8_ptr; (void)utf8_len; (void)duration_ms;
}

// Tray
int32_t spatter_tray_init(void) { return -1; }
int32_t spatter_tray_poll_fd(void) { return 0; }
void spatter_tray_destroy(void) {}

// Clipboard
uint64_t spatter_clipboard_write_png(const uint8_t *png_ptr, uint64_t png_len) {
    (void)png_ptr; (void)png_len;
    return 0u;
}
uint64_t spatter_clipboard_write_png_ex(const uint8_t *png_ptr, uint64_t png_len, uint32_t transient) {
    (void)png_ptr; (void)png_len; (void)transient;
    return 0u;
}
uint64_t spatter_clipboard_read_png_len(void) { return 0u; }
uint64_t spatter_clipboard_read_png_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_clipboard_free(void) {}

// Single instance
uint32_t spatter_single_instance_acquire(void) { return 1u; }
void spatter_single_instance_release(void) {}

// File open / picker
void spatter_install_open_file_handler(void) {}
uint64_t spatter_poll_opened_file_len(void) { return 0u; }
uint64_t spatter_poll_opened_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_poll_opened_file_free(void) {}
uint64_t spatter_pick_image_file_len(void) { return 0u; }
uint64_t spatter_pick_image_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_pick_image_file_free(void) {}

// Launch at login & cursor
uint32_t spatter_get_launch_at_login(void) { return 0u; }
uint32_t spatter_set_launch_at_login(uint32_t enabled) {
    (void)enabled;
    return 0u;
}
void spatter_set_cursor_hidden(uint32_t hidden) { (void)hidden; }

// Overlay event loop
int32_t spatter_overlay_init_fd(void) { return -1; }
uint32_t spatter_overlay_poll_next(void) { return 0u; }
uint64_t spatter_overlay_last_id(void) { return 0u; }
void spatter_overlay_destroy(void) {}

// Quick Access Overlay
uint64_t spatter_qa_show(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len,
    uint32_t privacy_shield
) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h;
    (void)badge_ptr; (void)badge_len; (void)privacy_shield;
    return 0u;
}
uint64_t spatter_qa_update(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len
) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h;
    (void)badge_ptr; (void)badge_len;
    return 0u;
}
void spatter_qa_close(void) {}
void spatter_qa_set_privacy(uint32_t privacy_shield) { (void)privacy_shield; }
void spatter_qa_set_style(uint32_t style) { (void)style; }

// Region/window picker, display index, sleep, countdown
uint32_t spatter_select_screen_rect(void) { return 0u; }
uint32_t spatter_select_window_rect(void) { return 0u; }
uint32_t spatter_picker_smoke_test(void) { return 0u; }
int32_t spatter_selected_x(void) { return 0; }
int32_t spatter_selected_y(void) { return 0; }
uint32_t spatter_selected_w(void) { return 0u; }
uint32_t spatter_selected_h(void) { return 0u; }
uint32_t spatter_display_index_at_cursor(void) { return 0u; }
void spatter_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
}
void spatter_countdown_show(uint32_t seconds, uint32_t privacy_shield) {
    (void)seconds; (void)privacy_shield;
}
void spatter_countdown_update(uint32_t seconds) { (void)seconds; }
void spatter_countdown_close(void) {}

// Scrolling capture
uint32_t spatter_can_post_scroll(void) { return 0u; }
uint32_t spatter_scroll_send_wheel(int32_t screen_x, int32_t screen_y, int32_t delta_px) {
    (void)screen_x; (void)screen_y; (void)delta_px;
    return 0u;
}
void spatter_scroll_hud_show(int32_t rx, int32_t ry, uint32_t rw, uint32_t rh, uint32_t auto_scroll, uint32_t privacy_shield) {
    (void)rx; (void)ry; (void)rw; (void)rh; (void)auto_scroll; (void)privacy_shield;
}
void spatter_scroll_hud_update(uint32_t frames, uint32_t total_h, const uint8_t *status_ptr, uint64_t status_len, uint32_t auto_scroll) {
    (void)frames; (void)total_h; (void)status_ptr; (void)status_len; (void)auto_scroll;
}
void spatter_scroll_hud_close(void) {}

// Pinned screenshots
uint64_t spatter_pin_create(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t privacy_shield) {
    (void)rgba_ptr; (void)rgba_len; (void)w; (void)h; (void)privacy_shield;
    return 0u;
}
void spatter_pin_close(uint64_t pin_id) { (void)pin_id; }
void spatter_pin_close_all(void) {}
uint32_t spatter_pin_count(void) { return 0u; }
void spatter_pins_set_privacy(uint32_t privacy_shield) { (void)privacy_shield; }
uint32_t spatter_pin_action_bar_fits(uint64_t pin_id) {
    (void)pin_id;
    return 0u;
}

// Text clipboard & timestamp
uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient) {
    (void)utf8_ptr; (void)utf8_len; (void)transient;
    return 0u;
}
uint64_t spatter_format_local_timestamp(uint8_t *out_ptr, uint64_t out_len) {
    if (!out_ptr || out_len < 20u) return 0u;
    time_t now = time(NULL);
    struct tm tmv;
    if (!localtime_r(&now, &tmv)) return 0u;
    int written = snprintf(
        (char *)out_ptr, (size_t)out_len,
        "%04d-%02d-%02d_%02d-%02d-%02d",
        tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
        tmv.tm_hour, tmv.tm_min, tmv.tm_sec
    );
    return (written > 0 && (uint64_t)written < out_len) ? (uint64_t)written : 0u;
}

// Direct RGBA screen capture stubs
uint64_t spatter_capture_rect_begin(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    (void)x; (void)y; (void)w; (void)h;
    return 0u;
}
uint64_t spatter_capture_fullscreen_begin(uint32_t display_idx) {
    (void)display_idx;
    return 0u;
}
uint64_t spatter_capture_w(void) { return 0u; }
uint64_t spatter_capture_h(void) { return 0u; }
uint64_t spatter_capture_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_capture_free(void) {}
