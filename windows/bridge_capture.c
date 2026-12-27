#include "windows_bridge_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int32_t g_sel_x = 0;
static int32_t g_sel_y = 0;
static uint32_t g_sel_w = 0;
static uint32_t g_sel_h = 0;

static bool g_cursor_hidden = false;

static HWND g_countdown_hwnd = NULL;
static uint32_t g_countdown_sec = 0;
static bool g_countdown_class_reg = false;

static HWND g_scroll_hwnd = NULL;
static uint32_t g_scroll_frames = 0;
static uint32_t g_scroll_total_h = 0;
static uint32_t g_scroll_auto = 0;
static wchar_t g_scroll_status[256];
static bool g_scroll_class_reg = false;

typedef struct {
    bool done;
    bool ok;
    bool dragging;
    POINT start;
    POINT cur;
} PickerState;

static PickerState g_picker;
static bool g_picker_class_reg = false;

uint32_t spatter_check_screen_permission(void) {
    // Windows desktop capture via GDI/DXGI does not require a TCC-style preflight grant.
    return 1u;
}

uint32_t spatter_request_screen_permission(void) {
    return 1u;
}

void spatter_open_screen_settings(void) {
    // No macOS Screen Recording pane on Windows.
}

uint32_t spatter_prompt_screen_permission_alert(void) {
    return 2u; // Proceed with capture.
}

void spatter_set_cursor_hidden(uint32_t hidden) {
    if (hidden && !g_cursor_hidden) {
        while (ShowCursor(FALSE) >= 0) {}
        g_cursor_hidden = true;
    } else if (!hidden && g_cursor_hidden) {
        while (ShowCursor(TRUE) < 0) {}
        g_cursor_hidden = false;
    }
}

void spatter_sleep_ms(uint32_t ms) {
    Sleep((DWORD)ms);
}

typedef struct {
    POINT cursor;
    uint32_t index;
    uint32_t found;
} MonEnumCtx;

static BOOL CALLBACK monitor_enum_proc(HMONITOR hmon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc;
    (void)rc;
    MonEnumCtx *ctx = (MonEnumCtx *)lp;
    ctx->index += 1u;
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hmon, &mi) && PtInRect(&mi.rcMonitor, ctx->cursor)) {
        ctx->found = ctx->index;
        return FALSE;
    }
    return TRUE;
}

uint32_t spatter_display_index_at_cursor(void) {
    MonEnumCtx ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    GetCursorPos(&ctx.cursor);
    EnumDisplayMonitors(NULL, NULL, monitor_enum_proc, (LPARAM)&ctx);
    return ctx.found;
}

static LRESULT CALLBACK picker_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            g_picker.dragging = true;
            g_picker.start.x = (short)LOWORD(lp);
            g_picker.start.y = (short)HIWORD(lp);
            g_picker.cur = g_picker.start;
            ClientToScreen(hwnd, &g_picker.start);
            ClientToScreen(hwnd, &g_picker.cur);
            SetCapture(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        case WM_MOUSEMOVE:
            if (g_picker.dragging) {
                g_picker.cur.x = (short)LOWORD(lp);
                g_picker.cur.y = (short)HIWORD(lp);
                ClientToScreen(hwnd, &g_picker.cur);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        case WM_LBUTTONUP:
            if (g_picker.dragging) {
                ReleaseCapture();
                g_picker.dragging = false;
                int x0 = g_picker.start.x < g_picker.cur.x ? g_picker.start.x : g_picker.cur.x;
                int y0 = g_picker.start.y < g_picker.cur.y ? g_picker.start.y : g_picker.cur.y;
                int x1 = g_picker.start.x > g_picker.cur.x ? g_picker.start.x : g_picker.cur.x;
                int y1 = g_picker.start.y > g_picker.cur.y ? g_picker.start.y : g_picker.cur.y;
                if (x1 - x0 >= 8 && y1 - y0 >= 8) {
                    g_sel_x = (int32_t)x0;
                    g_sel_y = (int32_t)y0;
                    g_sel_w = (uint32_t)(x1 - x0);
                    g_sel_h = (uint32_t)(y1 - y0);
                    g_picker.ok = true;
                }
                g_picker.done = true;
            }
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                g_picker.ok = false;
                g_picker.done = true;
                return 0;
            }
            break;
        case WM_RBUTTONUP:
            g_picker.ok = false;
            g_picker.done = true;
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH dim = CreateSolidBrush(RGB(10, 12, 18));
            FillRect(hdc, &rc, dim);
            DeleteObject(dim);
            if (g_picker.dragging) {
                POINT a = g_picker.start;
                POINT b = g_picker.cur;
                ScreenToClient(hwnd, &a);
                ScreenToClient(hwnd, &b);
                RECT sel = {
                    a.x < b.x ? a.x : b.x,
                    a.y < b.y ? a.y : b.y,
                    a.x > b.x ? a.x : b.x,
                    a.y > b.y ? a.y : b.y,
                };
                HPEN pen = CreatePen(PS_SOLID, 2, RGB(239, 68, 68));
                HGDIOBJ old_p = SelectObject(hdc, pen);
                HGDIOBJ old_b = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
                Rectangle(hdc, sel.left, sel.top, sel.right, sel.bottom);
                SelectObject(hdc, old_b);
                SelectObject(hdc, old_p);
                DeleteObject(pen);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint32_t spatter_select_screen_rect(void) {
    if (!g_picker_class_reg) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = picker_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"SpatterShotRegionPicker";
        wc.hCursor = LoadCursorW(NULL, IDC_CROSS);
        RegisterClassW(&wc);
        g_picker_class_reg = true;
    }

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 0 || vh <= 0) return 0u;

    ZeroMemory(&g_picker, sizeof(g_picker));
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        L"SpatterShotRegionPicker", L"Select Region",
        WS_POPUP, vx, vy, vw, vh,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );
    if (!hwnd) return 0u;
    SetLayeredWindowAttributes(hwnd, 0, 96, LWA_ALPHA);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);

    MSG msg;
    while (!g_picker.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(hwnd);
    return g_picker.ok ? 1u : 0u;
}

uint32_t spatter_picker_smoke_test(void) {
    return (GetSystemMetrics(SM_CXVIRTUALSCREEN) > 0 && GetSystemMetrics(SM_CYVIRTUALSCREEN) > 0) ? 1u : 0u;
}

int32_t spatter_selected_x(void) { return g_sel_x; }
int32_t spatter_selected_y(void) { return g_sel_y; }
uint32_t spatter_selected_w(void) { return g_sel_w; }
uint32_t spatter_selected_h(void) { return g_sel_h; }

static LRESULT CALLBACK countdown_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(18, 20, 28));
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);

        wchar_t buf[32];
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, L"%u", g_countdown_sec);
        HFONT f = CreateFontW(-56, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ old_f = f ? SelectObject(hdc, f) : NULL;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(239, 68, 68));
        DrawTextW(hdc, buf, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (old_f) SelectObject(hdc, old_f);
        if (f) DeleteObject(f);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_RBUTTONUP || (msg == WM_KEYDOWN && wp == VK_ESCAPE)) {
        spatter_overlay_emit(SPATTER_OV_TIMER_CANCEL, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void spatter_countdown_show(uint32_t seconds, uint32_t privacy_shield) {
    if (!g_countdown_class_reg) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = countdown_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"SpatterShotCountdown";
        RegisterClassW(&wc);
        g_countdown_class_reg = true;
    }
    g_countdown_sec = seconds;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (!g_countdown_hwnd) {
        g_countdown_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"SpatterShotCountdown", L"Countdown",
            WS_POPUP, (sw - 120) / 2, (sh - 120) / 2, 120, 120,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    }
    if (g_countdown_hwnd) {
        spatter_apply_privacy_shield(g_countdown_hwnd, privacy_shield);
        ShowWindow(g_countdown_hwnd, SW_SHOWNOACTIVATE);
        InvalidateRect(g_countdown_hwnd, NULL, TRUE);
    }
}

void spatter_countdown_update(uint32_t seconds) {
    g_countdown_sec = seconds;
    if (g_countdown_hwnd) InvalidateRect(g_countdown_hwnd, NULL, TRUE);
}

void spatter_countdown_close(void) {
    if (g_countdown_hwnd) {
        DestroyWindow(g_countdown_hwnd);
        g_countdown_hwnd = NULL;
    }
}

uint32_t spatter_can_post_scroll(void) {
    return 1u;
}

uint32_t spatter_scroll_send_wheel(int32_t screen_x, int32_t screen_y, int32_t delta_px) {
    SetCursorPos(screen_x, screen_y);
    INPUT inp;
    ZeroMemory(&inp, sizeof(inp));
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = MOUSEEVENTF_WHEEL;
    inp.mi.mouseData = (DWORD)delta_px;
    return SendInput(1, &inp, sizeof(inp)) == 1 ? 1u : 0u;
}

static LRESULT CALLBACK scroll_hud_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(20, 22, 32));
        FillRect(hdc, &rc, bg);
        DeleteObject(bg);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(240, 242, 248));
        wchar_t line[320];
        _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"Frames: %u  H: %upx  %s",
                     g_scroll_frames, g_scroll_total_h, g_scroll_status);
        RECT top = {10, 8, rc.right - 10, 32};
        DrawTextW(hdc, line, -1, &top, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT bot = {10, 36, rc.right - 10, 62};
        DrawTextW(hdc, L"[Finish]   [Snap]   [Auto]   [Cancel]", -1, &bot, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        int x = (int)(short)LOWORD(lp);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left;
        if (w > 0) {
            int col = (x * 4) / w;
            if (col == 0) spatter_overlay_emit(SPATTER_OV_SCROLL_FINISH, 0);
            else if (col == 1) spatter_overlay_emit(SPATTER_OV_SCROLL_SNAP, 0);
            else if (col == 2) spatter_overlay_emit(SPATTER_OV_SCROLL_AUTO_TOGGLE, 0);
            else spatter_overlay_emit(SPATTER_OV_SCROLL_CANCEL, 0);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void spatter_scroll_hud_show(int32_t rx, int32_t ry, uint32_t rw, uint32_t rh, uint32_t auto_scroll, uint32_t privacy_shield) {
    (void)rw;
    if (!g_scroll_class_reg) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = scroll_hud_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"SpatterShotScrollHUD";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        RegisterClassW(&wc);
        g_scroll_class_reg = true;
    }
    g_scroll_auto = auto_scroll;
    g_scroll_frames = 0;
    g_scroll_total_h = 0;
    wcsncpy_s(g_scroll_status, ARRAYSIZE(g_scroll_status), L"Ready", _TRUNCATE);

    int x = rx;
    int y = ry + (int)rh + 8;
    if (!g_scroll_hwnd) {
        g_scroll_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"SpatterShotScrollHUD", L"Scrolling Capture",
            WS_POPUP, x, y, 360, 70,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    }
    if (g_scroll_hwnd) {
        spatter_apply_privacy_shield(g_scroll_hwnd, privacy_shield);
        ShowWindow(g_scroll_hwnd, SW_SHOWNOACTIVATE);
        InvalidateRect(g_scroll_hwnd, NULL, TRUE);
    }
}

void spatter_scroll_hud_update(uint32_t frames, uint32_t total_h, const uint8_t *status_ptr, uint64_t status_len, uint32_t auto_scroll) {
    g_scroll_frames = frames;
    g_scroll_total_h = total_h;
    g_scroll_auto = auto_scroll;
    g_scroll_status[0] = L'\0';
    if (status_ptr && status_len > 0) {
        wchar_t *w = spatter_utf8_to_wide(status_ptr, status_len);
        if (w) {
            wcsncpy_s(g_scroll_status, ARRAYSIZE(g_scroll_status), w, _TRUNCATE);
            free(w);
        }
    }
    if (g_scroll_hwnd) InvalidateRect(g_scroll_hwnd, NULL, TRUE);
}

void spatter_scroll_hud_close(void) {
    if (g_scroll_hwnd) {
        DestroyWindow(g_scroll_hwnd);
        g_scroll_hwnd = NULL;
    }
}

// Windows native screen capture helper (replaces macOS /usr/sbin/screencapture).
// Captures an arbitrary virtual-screen rectangle into caller-allocated straight RGBA8 buffer.
uint64_t spatter_win_capture_rect_rgba(
    int32_t x,
    int32_t y,
    uint32_t w,
    uint32_t h,
    uint8_t *out_rgba,
    uint64_t out_len
) {
    if (!out_rgba || w == 0 || h == 0) return 0;
    uint64_t needed = (uint64_t)w * (uint64_t)h * 4u;
    if (out_len < needed) return 0;

    HDC screen_dc = GetDC(NULL);
    if (!screen_dc) return 0;
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    if (!mem_dc) {
        ReleaseDC(NULL, screen_dc);
        return 0;
    }

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)w;
    bmi.bmiHeader.biHeight = -(LONG)h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP hbmp = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        DeleteDC(mem_dc);
        ReleaseDC(NULL, screen_dc);
        return 0;
    }

    HGDIOBJ old_bmp = SelectObject(mem_dc, hbmp);
    BOOL ok = BitBlt(mem_dc, 0, 0, (int)w, (int)h, screen_dc, x, y, SRCCOPY | CAPTUREBLT);
    uint64_t written = 0;
    if (ok) {
        const uint8_t *src = (const uint8_t *)bits;
        uint64_t count = (uint64_t)w * (uint64_t)h;
        for (uint64_t i = 0; i < count; ++i) {
            out_rgba[i * 4u + 0] = src[i * 4u + 2]; // R
            out_rgba[i * 4u + 1] = src[i * 4u + 1]; // G
            out_rgba[i * 4u + 2] = src[i * 4u + 0]; // B
            out_rgba[i * 4u + 3] = 255u;            // A (opaque)
        }
        written = needed;
    }

    SelectObject(mem_dc, old_bmp);
    DeleteObject(hbmp);
    DeleteDC(mem_dc);
    ReleaseDC(NULL, screen_dc);
    return written;
}

typedef struct {
    uint32_t target_idx; // 1-based; 0 = primary monitor
    uint32_t cur_idx;
    RECT rc;
    bool found;
} CapMonCtx;

static BOOL CALLBACK cap_mon_enum_proc(HMONITOR hmon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc;
    (void)rc;
    CapMonCtx *ctx = (CapMonCtx *)lp;
    ctx->cur_idx += 1u;
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) return TRUE;
    if (ctx->target_idx == 0u && (mi.dwFlags & MONITORINFOF_PRIMARY)) {
        ctx->rc = mi.rcMonitor;
        ctx->found = true;
        return FALSE;
    }
    if (ctx->target_idx > 0u && ctx->cur_idx == ctx->target_idx) {
        ctx->rc = mi.rcMonitor;
        ctx->found = true;
        return FALSE;
    }
    return TRUE;
}

uint64_t spatter_win_capture_fullscreen_bounds(uint32_t display_idx, int32_t *out_x, int32_t *out_y, uint32_t *out_w, uint32_t *out_h) {
    CapMonCtx ctx;
    ZeroMemory(&ctx, sizeof(ctx));
    ctx.target_idx = display_idx;
    EnumDisplayMonitors(NULL, NULL, cap_mon_enum_proc, (LPARAM)&ctx);
    if (!ctx.found) {
        ctx.rc.left = 0;
        ctx.rc.top = 0;
        ctx.rc.right = GetSystemMetrics(SM_CXSCREEN);
        ctx.rc.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    if (ctx.rc.right <= ctx.rc.left || ctx.rc.bottom <= ctx.rc.top) return 0;
    if (out_x) *out_x = (int32_t)ctx.rc.left;
    if (out_y) *out_y = (int32_t)ctx.rc.top;
    if (out_w) *out_w = (uint32_t)(ctx.rc.right - ctx.rc.left);
    if (out_h) *out_h = (uint32_t)(ctx.rc.bottom - ctx.rc.top);
    return 1u;
}

static uint8_t *g_cap_buf = NULL;
static uint64_t g_cap_len = 0;
static uint64_t g_cap_w = 0;
static uint64_t g_cap_h = 0;

void spatter_capture_free(void) {
    if (g_cap_buf) {
        free(g_cap_buf);
        g_cap_buf = NULL;
    }
    g_cap_len = 0;
    g_cap_w = 0;
    g_cap_h = 0;
}

uint64_t spatter_capture_rect_begin(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    spatter_capture_free();
    if (w == 0 || h == 0) return 0;
    uint64_t need = (uint64_t)w * (uint64_t)h * 4u;
    uint8_t *buf = (uint8_t *)malloc((size_t)need);
    if (!buf) return 0;
    uint64_t got = spatter_win_capture_rect_rgba(x, y, w, h, buf, need);
    if (got != need) {
        free(buf);
        return 0;
    }
    g_cap_buf = buf;
    g_cap_len = need;
    g_cap_w = (uint64_t)w;
    g_cap_h = (uint64_t)h;
    return 1u;
}

uint64_t spatter_capture_fullscreen_begin(uint32_t display_idx) {
    int32_t x = 0, y = 0;
    uint32_t w = 0, h = 0;
    if (!spatter_win_capture_fullscreen_bounds(display_idx, &x, &y, &w, &h)) return 0;
    return spatter_capture_rect_begin(x, y, w, h);
}

uint64_t spatter_capture_w(void) { return g_cap_w; }
uint64_t spatter_capture_h(void) { return g_cap_h; }

uint64_t spatter_capture_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_cap_buf || !out_ptr || out_len < g_cap_len) return 0;
    memcpy(out_ptr, g_cap_buf, (size_t)g_cap_len);
    return g_cap_len;
}

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif

// Interactive window-under-cursor bounds helper (used by Windows Capture Window mode).
uint32_t spatter_win_select_window_rect(void) {
    POINT cursor;
    GetCursorPos(&cursor);
    HWND hit = WindowFromPoint(cursor);
    if (!hit) return spatter_select_screen_rect();
    HWND root = GetAncestor(hit, GA_ROOT);
    if (!root) root = hit;

    RECT rc;
    ZeroMemory(&rc, sizeof(rc));
    typedef HRESULT (WINAPI *DwmGetAttrFn)(HWND, DWORD, PVOID, DWORD);
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    bool got_dwm = false;
    if (dwm) {
        DwmGetAttrFn fn = (DwmGetAttrFn)(void *)GetProcAddress(dwm, "DwmGetWindowAttribute");
        if (fn && SUCCEEDED(fn(root, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
            got_dwm = true;
        }
        FreeLibrary(dwm);
    }
    if (!got_dwm && !GetWindowRect(root, &rc)) {
        return spatter_select_screen_rect();
    }
    if (rc.right <= rc.left || rc.bottom <= rc.top) {
        return spatter_select_screen_rect();
    }
    g_sel_x = (int32_t)rc.left;
    g_sel_y = (int32_t)rc.top;
    g_sel_w = (uint32_t)(rc.right - rc.left);
    g_sel_h = (uint32_t)(rc.bottom - rc.top);
    return 1u;
}
