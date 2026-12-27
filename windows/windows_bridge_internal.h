#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <stdbool.h>
#include <stdint.h>
#include "windows_bridge.h"

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011u
#endif

extern SRWLOCK g_win_buf_lock;

// UTF-8 <-> UTF-16 helpers (safe for Turkish characters and paths with spaces).
wchar_t *spatter_utf8_to_wide(const uint8_t *utf8_ptr, uint64_t utf8_len);
char *spatter_wide_to_utf8(const wchar_t *wstr, uint64_t *out_len);

// Straight RGBA8 -> premultiplied BGRA8 helper for Win32 layered windows.
HBITMAP spatter_rgba_to_dib(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h);

// Local WIC PNG decode/encode helpers (never clobber global spatter_decode_* / spatter_encode_* state).
uint64_t spatter_win_decode_png_local(const uint8_t *data_ptr, uint64_t data_len, uint8_t **out_rgba, uint64_t *out_w, uint64_t *out_h);
uint64_t spatter_win_encode_rgba_to_png_local(const uint8_t *rgba_ptr, uint64_t w, uint64_t h, uint8_t **out_png);

// Per-monitor DPI scale factor helpers (1.0 at 96 DPI).
double spatter_win_dpi_scale_for_point(POINT pt);
double spatter_win_dpi_scale_for_hwnd(HWND hwnd);

// COM initialization helper for calling thread.
void spatter_ensure_com_initialized(void);

// Applies or removes WDA_EXCLUDEFROMCAPTURE on a native HWND.
void spatter_apply_privacy_shield(HWND hwnd, uint32_t privacy_shield);

// Thread-safe overlay event ring queue.
void spatter_overlay_emit(uint32_t kind, uint64_t target_id);

// Non-blocking message pumps for auxiliary native windows (never steals main UI window messages).
void spatter_win_pump_capture_windows(void);
void spatter_win_pump_pin_windows(void);
