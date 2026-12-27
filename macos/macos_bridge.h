#pragma once
#include <stdint.h>

// Tray action byte codes written to the non-blocking pipe fd (read via Window.watch_fd).
#define SPATTER_TRAY_CAPTURE_AREA             1u
#define SPATTER_TRAY_CAPTURE_WINDOW           2u
#define SPATTER_TRAY_OPEN_CLIPBOARD           3u
#define SPATTER_TRAY_SHOW_EDITOR              4u
#define SPATTER_TRAY_OPEN_FILE                5u
#define SPATTER_TRAY_CAPTURE_FULLSCREEN       6u
#define SPATTER_TRAY_CAPTURE_PREV_AREA        7u
#define SPATTER_TRAY_TIMER_3S_AREA            8u
#define SPATTER_TRAY_QUIT                     9u
#define SPATTER_TRAY_TIMER_5S_AREA            10u
#define SPATTER_TRAY_TIMER_3S_FULLSCREEN      11u
#define SPATTER_TRAY_SCROLL_CAPTURE           12u

// Overlay event pipe ABI (EV_OVERLAY_WAKE = 42)
#define SPATTER_OV_QA_COPY           10u
#define SPATTER_OV_QA_SAVE           11u
#define SPATTER_OV_QA_EDIT           12u
#define SPATTER_OV_QA_PIN            13u
#define SPATTER_OV_QA_OCR            14u
#define SPATTER_OV_QA_DELETE         15u
#define SPATTER_OV_QA_DISMISS        16u
#define SPATTER_OV_QA_HOVER_ENTER    17u
#define SPATTER_OV_QA_HOVER_EXIT     18u

#define SPATTER_OV_SCROLL_FINISH     20u
#define SPATTER_OV_SCROLL_CANCEL     21u
#define SPATTER_OV_SCROLL_AUTO_TOGGLE 22u
#define SPATTER_OV_SCROLL_SNAP       23u

#define SPATTER_OV_TIMER_CANCEL      25u

#define SPATTER_OV_PIN_COPY          30u
#define SPATTER_OV_PIN_EDIT          31u
#define SPATTER_OV_PIN_CLOSE         32u
#define SPATTER_OV_PIN_SAVE          33u

// Synchronous + asynchronous local Apple Vision OCR
const char *spatter_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h);
void spatter_ocr_free(const char *ptr);
int32_t spatter_ocr_init_fd(void);
uint64_t spatter_ocr_start(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t accurate);
uint64_t spatter_ocr_poll_result_job(void);
const char *spatter_ocr_take_result(void);
void spatter_ocr_destroy(void);

// Fast native ImageIO decode (PNG/JPEG/TIFF/HEIC/WebP -> straight RGBA8 sRGB).
uint64_t spatter_decode_begin(const uint8_t *data_ptr, uint64_t data_len);
uint64_t spatter_decode_w(void);
uint64_t spatter_decode_h(void);
uint64_t spatter_decode_copy(uint8_t *out_ptr, uint64_t out_len);
void spatter_decode_free(void);

// High-quality sRGB CoreGraphics subrect resampler (Lanczos/Bicubic downscale + zoom crop).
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
);

// Native CoreText SF Pro UTF-8/Turkish text measurement & anti-aliased RGBA8 compositing.
// `spatter_measure_text_px` returns packed `(w << 32) | h`.
uint64_t spatter_measure_text_px(const uint8_t *text_ptr, uint64_t text_len, uint32_t font_px, uint32_t with_bg);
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
);

// Clean metadata-free JPEG encoder via ImageIO (0 EXIF/GPS/software chunks).
uint64_t spatter_encode_jpeg_begin(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t quality_pct);
uint64_t spatter_encode_jpeg_len(void);
uint64_t spatter_encode_jpeg_copy(uint8_t *out_ptr, uint64_t out_len);
void spatter_encode_jpeg_free(void);

// macOS Screen Recording permission preflight & System Settings deep-link (local only).
uint32_t spatter_check_screen_permission(void);
// Calls CGRequestScreenCaptureAccess() so macOS TCC records this exact binary; returns 1 if granted.
uint32_t spatter_request_screen_permission(void);
void spatter_open_screen_settings(void);
// Shows a native NSAlert: returns 1 = Open System Settings, 2 = Try Capture Anyway, 0 = Cancel.
uint32_t spatter_prompt_screen_permission_alert(void);
void spatter_relaunch_self(void);
// Non-activating click-through floating HUD toast pill (visible even when editor window is hidden).
void spatter_hud_toast_show(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t duration_ms);

// NSStatusItem menu bar
int32_t spatter_tray_init(void);
int32_t spatter_tray_poll_fd(void);
void spatter_tray_destroy(void);

// NSPasteboard PNG Read/Write (optional TransientType / ConcealedType privacy flags)
uint64_t spatter_clipboard_write_png(const uint8_t *png_ptr, uint64_t png_len);
uint64_t spatter_clipboard_write_png_ex(const uint8_t *png_ptr, uint64_t png_len, uint32_t transient);
uint64_t spatter_clipboard_read_png_len(void);
uint64_t spatter_clipboard_read_png_copy(uint8_t *out_ptr, uint64_t out_len);
void spatter_clipboard_free(void);

// Single-instance lock (returns 1 if primary instance acquired, 0 if another instance is already running).
uint32_t spatter_single_instance_acquire(void);
void spatter_single_instance_release(void);

// Finder "Open With" / Dock drop AppleEvent handler (delivers UTF-8 file paths into a local queue).
void spatter_install_open_file_handler(void);
uint64_t spatter_poll_opened_file_len(void);
uint64_t spatter_poll_opened_file_copy(uint8_t *out_ptr, uint64_t out_len);
void spatter_poll_opened_file_free(void);

// Native NSOpenPanel image picker (PNG/JPEG/TIFF/WebP/HEIC).
uint64_t spatter_pick_image_file_len(void);
uint64_t spatter_pick_image_file_copy(uint8_t *out_ptr, uint64_t out_len);
void spatter_pick_image_file_free(void);

// macOS 13+ Launch at Login via SMAppService (local only).
uint32_t spatter_get_launch_at_login(void);
uint32_t spatter_set_launch_at_login(uint32_t enabled);

// Reference-count-safe system cursor visibility toggle for custom canvas reticles.
void spatter_set_cursor_hidden(uint32_t hidden);

// Overlay event pipe ABI (EV_OVERLAY_WAKE = 42)
int32_t spatter_overlay_init_fd(void);
uint32_t spatter_overlay_poll_next(void);
uint64_t spatter_overlay_last_id(void);
void spatter_overlay_destroy(void);

// F1: Quick Access Overlay
uint64_t spatter_qa_show(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len,
    uint32_t privacy_shield
);
uint64_t spatter_qa_update(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len
);
void spatter_qa_close(void);
void spatter_qa_set_privacy(uint32_t privacy_shield);
// 0 = Corner Card, 1 = Radial menu centered at cursor (default)
void spatter_qa_set_style(uint32_t style);

// F2: Interactive Region Picker, Display Index, Sleep, and Countdown Timer HUD
uint32_t spatter_select_screen_rect(void);
uint32_t spatter_picker_smoke_test(void);
int32_t spatter_selected_x(void);
int32_t spatter_selected_y(void);
uint32_t spatter_selected_w(void);
uint32_t spatter_selected_h(void);
uint32_t spatter_display_index_at_cursor(void);
void spatter_sleep_ms(uint32_t ms);
void spatter_countdown_show(uint32_t seconds, uint32_t privacy_shield);
void spatter_countdown_update(uint32_t seconds);
void spatter_countdown_close(void);

// F3: Scrolling Capture Control & HUD
uint32_t spatter_can_post_scroll(void);
uint32_t spatter_scroll_send_wheel(int32_t screen_x, int32_t screen_y, int32_t delta_px);
void spatter_scroll_hud_show(int32_t rx, int32_t ry, uint32_t rw, uint32_t rh, uint32_t auto_scroll, uint32_t privacy_shield);
void spatter_scroll_hud_update(uint32_t frames, uint32_t total_h, const uint8_t *status_ptr, uint64_t status_len, uint32_t auto_scroll);
void spatter_scroll_hud_close(void);

// F4: Pinned / Floating Screenshot Manager (up to 8 concurrent pins)
uint64_t spatter_pin_create(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t privacy_shield);
void spatter_pin_close(uint64_t pin_id);
void spatter_pin_close_all(void);
uint32_t spatter_pin_count(void);
void spatter_pins_set_privacy(uint32_t privacy_shield);
uint32_t spatter_pin_action_bar_fits(uint64_t pin_id);

// F5: NSPasteboard UTF-8 Text Write (with optional TransientType / ConcealedType privacy flags)
uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient);

// Wall-clock local timestamp formatted as `YYYY-MM-DD_HH-MM-SS` (UTF-8, returns bytes written).
uint64_t spatter_format_local_timestamp(uint8_t *out_ptr, uint64_t out_len);

// Direct native screen capture (used on Windows; returns 0 on macOS where screencapture CLI is used).
uint64_t spatter_capture_rect_begin(int32_t x, int32_t y, uint32_t w, uint32_t h);
uint64_t spatter_capture_fullscreen_begin(uint32_t display_idx);
uint64_t spatter_capture_w(void);
uint64_t spatter_capture_h(void);
uint64_t spatter_capture_copy(uint8_t *out_ptr, uint64_t out_len);
void spatter_capture_free(void);

// Interactive window-under-cursor bounds selection (Windows DWM bounds; falls back to region picker on macOS).
uint32_t spatter_select_window_rect(void);
