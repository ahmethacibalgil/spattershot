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

// Straight RGBA8 <-> premultiplied BGRA8 helpers for Win32 DIB / WIC / D2D.
void spatter_unpremultiply_rgba8_inplace(uint8_t *buf, uint64_t pixel_count);
HBITMAP spatter_rgba_to_dib(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h);

// COM initialization helper for calling thread.
void spatter_ensure_com_initialized(void);

// Applies or removes WDA_EXCLUDEFROMCAPTURE on a native HWND.
void spatter_apply_privacy_shield(HWND hwnd, uint32_t privacy_shield);

// Thread-safe overlay event ring queue.
void spatter_overlay_emit(uint32_t kind, uint64_t target_id);
