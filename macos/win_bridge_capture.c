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

static bool g_picker_active = false;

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
            g_picker.cur.x = (short)LOWORD(lp);
            g_picker.cur.y = (short)HIWORD(lp);
            ClientToScreen(hwnd, &g_picker.cur);
            InvalidateRect(hwnd, NULL, FALSE);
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
                if (g_picker.dragging) {
                    ReleaseCapture();
                    g_picker.dragging = false;
                }
                g_picker.ok = false;
                g_picker.done = true;
                return 0;
            }
            break;
        case WM_RBUTTONUP:
            if (g_picker.dragging) {
                ReleaseCapture();
                g_picker.dragging = false;
            }
            g_picker.ok = false;
            g_picker.done = true;
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            HBRUSH dim = CreateSolidBrush(RGB(12, 16, 24));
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
                // Brighter interior tint so selected region clearly stands out.
                HBRUSH inner = CreateSolidBrush(RGB(44, 62, 92));
                FillRect(hdc, &sel, inner);
                DeleteObject(inner);

                HPEN pen = CreatePen(PS_SOLID, 2, RGB(239, 68, 68));
                HGDIOBJ old_p = SelectObject(hdc, pen);
                HGDIOBJ old_b = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
                Rectangle(hdc, sel.left, sel.top, sel.right, sel.bottom);
                SelectObject(hdc, old_b);
                SelectObject(hdc, old_p);
                DeleteObject(pen);

                wchar_t dims[64];
                _snwprintf_s(dims, ARRAYSIZE(dims), _TRUNCATE, L"%d x %d", sel.right - sel.left, sel.bottom - sel.top);
                SetBkMode(hdc, OPAQUE);
                SetBkColor(hdc, RGB(20, 24, 36));
                SetTextColor(hdc, RGB(248, 250, 252));
                int lx = sel.left + 6;
                int ly = sel.top >= 26 ? sel.top - 22 : sel.top + 6;
                RECT trc = {lx, ly, lx + 120, ly + 20};
                DrawTextW(hdc, dims, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
            } else {
                POINT c = g_picker.cur;
                ScreenToClient(hwnd, &c);
                HPEN guide = CreatePen(PS_DOT, 1, RGB(148, 163, 184));
                HGDIOBJ old_p = SelectObject(hdc, guide);
                MoveToEx(hdc, c.x, 0, NULL);
                LineTo(hdc, c.x, rc.bottom);
                MoveToEx(hdc, 0, c.y, NULL);
                LineTo(hdc, rc.right, c.y);
                SelectObject(hdc, old_p);
                DeleteObject(guide);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint32_t spatter_select_screen_rect(void) {
    if (g_picker_active) return 0u;
    g_picker_active = true;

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
    if (vw <= 0 || vh <= 0) {
        g_picker_active = false;
        return 0u;
    }

    ZeroMemory(&g_picker, sizeof(g_picker));
    GetCursorPos(&g_picker.cur);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        L"SpatterShotRegionPicker", L"Select Region",
        WS_POPUP, vx, vy, vw, vh,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );
    if (!hwnd) {
        g_picker_active = false;
        return 0u;
    }
    SetLayeredWindowAttributes(hwnd, 0, 112, LWA_ALPHA);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    bool saw_quit = false;
    int quit_code = 0;
    MSG msg;
    while (!g_picker.done) {
        // Fallback Esc check in case Windows foreground lock prevented keyboard focus.
        if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
            if (g_picker.dragging) {
                ReleaseCapture();
                g_picker.dragging = false;
            }
            g_picker.ok = false;
            g_picker.done = true;
            break;
        }
        BOOL gm = MsgWaitForMultipleObjects(0, NULL, FALSE, 25, QS_ALLINPUT);
        (void)gm;
        while (!g_picker.done && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                saw_quit = true;
                quit_code = (int)msg.wParam;
                g_picker.ok = false;
                g_picker.done = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_picker.dragging) {
        ReleaseCapture();
        g_picker.dragging = false;
    }
    DestroyWindow(hwnd);
    g_picker_active = false;
    if (saw_quit) {
        PostQuitMessage(quit_code);
    }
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

        double scale = spatter_win_dpi_scale_for_hwnd(hwnd);
        wchar_t buf[32];
        _snwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, L"%u", g_countdown_sec);
        HFONT f = CreateFontW(-(int)(56.0 * scale), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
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
    POINT cursor;
    GetCursorPos(&cursor);
    HMONITOR hmon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &mi.rcWork, 0);
    }
    double scale = spatter_win_dpi_scale_for_point(cursor);
    int sz = (int)(120.0 * scale);
    int x = (mi.rcWork.left + mi.rcWork.right - sz) / 2;
    int y = (mi.rcWork.top + mi.rcWork.bottom - sz) / 2;
    if (!g_countdown_hwnd) {
        g_countdown_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"SpatterShotCountdown", L"Countdown",
            WS_POPUP, x, y, sz, sz,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    } else {
        SetWindowPos(g_countdown_hwnd, HWND_TOPMOST, x, y, sz, sz, SWP_NOACTIVATE | SWP_SHOWWINDOW);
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
    // Win32 MOUSEEVENTF_WHEEL expects multiples of WHEEL_DELTA (120 per notch).
    int64_t scaled = (int64_t)delta_px * 120 / 100;
    if (delta_px != 0 && scaled == 0) {
        scaled = delta_px > 0 ? 120 : -120;
    }
    if (scaled > 2400) scaled = 2400;
    if (scaled < -2400) scaled = -2400;

    INPUT inp;
    ZeroMemory(&inp, sizeof(inp));
    inp.type = INPUT_MOUSE;
    inp.mi.dwFlags = MOUSEEVENTF_WHEEL;
    inp.mi.mouseData = (DWORD)(int32_t)scaled;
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

        double scale = spatter_win_dpi_scale_for_hwnd(hwnd);
        HFONT f = CreateFontW(-(int)(13.0 * scale), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ old_f = f ? SelectObject(hdc, f) : NULL;

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(240, 242, 248));
        wchar_t line[320];
        _snwprintf_s(line, ARRAYSIZE(line), _TRUNCATE, L"Frames: %u  H: %upx  %s",
                     g_scroll_frames, g_scroll_total_h, g_scroll_status);
        int pad = (int)(10.0 * scale);
        int mid = (rc.bottom - rc.top) / 2;
        RECT top = {pad, (int)(6.0 * scale), rc.right - pad, mid};
        DrawTextW(hdc, line, -1, &top, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        const wchar_t *labels[4] = {
            g_scroll_auto ? L"Auto: ON" : L"Auto: OFF",
            L"+Snap",
            L"Done",
            L"Cancel",
        };
        int bw = (rc.right - rc.left) / 4;
        for (int i = 0; i < 4; ++i) {
            RECT br = {i * bw + 4, mid + 2, (i + 1) * bw - 4, rc.bottom - 6};
            COLORREF fill = (i == 0 && g_scroll_auto) ? RGB(37, 99, 235) : (i == 2 ? RGB(22, 163, 74) : (i == 3 ? RGB(127, 29, 29) : RGB(45, 55, 72)));
            HBRUSH bb = CreateSolidBrush(fill);
            FillRect(hdc, &br, bb);
            DeleteObject(bb);
            DrawTextW(hdc, labels[i], -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        if (old_f) SelectObject(hdc, old_f);
        if (f) DeleteObject(f);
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
            // Matches macOS order: [Auto] [+Snap] [Done] [Cancel]
            if (col == 0) spatter_overlay_emit(SPATTER_OV_SCROLL_AUTO_TOGGLE, 0);
            else if (col == 1) spatter_overlay_emit(SPATTER_OV_SCROLL_SNAP, 0);
            else if (col == 2) spatter_overlay_emit(SPATTER_OV_SCROLL_FINISH, 0);
            else spatter_overlay_emit(SPATTER_OV_SCROLL_CANCEL, 0);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void spatter_scroll_hud_show(int32_t rx, int32_t ry, uint32_t rw, uint32_t rh, uint32_t auto_scroll, uint32_t privacy_shield) {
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

    POINT anchor = { rx + (int)rw / 2, ry + (int)rh / 2 };
    HMONITOR hmon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &mi.rcWork, 0);
    }
    double scale = spatter_win_dpi_scale_for_point(anchor);
    int hud_w = (int)(380.0 * scale);
    int hud_h = (int)(74.0 * scale);
    int x = rx + ((int)rw - hud_w) / 2;
    int y = ry + (int)rh + (int)(8.0 * scale);
    if (y + hud_h > mi.rcWork.bottom - 8) {
        y = ry - hud_h - (int)(8.0 * scale);
    }
    if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;
    if (y < mi.rcWork.top + 8) y = mi.rcWork.top + 8;
    if (x + hud_w > mi.rcWork.right - 8) x = mi.rcWork.right - hud_w - 8;
    if (y + hud_h > mi.rcWork.bottom - 8) y = mi.rcWork.bottom - hud_h - 8;

    if (!g_scroll_hwnd) {
        g_scroll_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"SpatterShotScrollHUD", L"Scrolling Capture",
            WS_POPUP, x, y, hud_w, hud_h,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    } else {
        SetWindowPos(g_scroll_hwnd, HWND_TOPMOST, x, y, hud_w, hud_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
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
    if (!out_rgba || w == 0 || h == 0 || w > 16384u || h > 16384u) return 0;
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
    if (w == 0 || h == 0 || w > 16384u || h > 16384u) return 0;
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

#include <dwmapi.h>

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

// Interactive window-under-cursor bounds helper (used by Windows Capture Window mode).
// Uses DwmGetWindowAttribute directly (dwmapi.lib is linked) and skips SpatterShot's own PID.
uint32_t spatter_select_window_rect(void) {
    POINT cursor;
    GetCursorPos(&cursor);
    DWORD self_pid = GetCurrentProcessId();
    HWND root = NULL;

    // Walk top-level Z-order to find the topmost visible non-SpatterShot window under the cursor.
    for (HWND cur = GetTopWindow(NULL); cur != NULL; cur = GetWindow(cur, GW_HWNDNEXT)) {
        if (!IsWindowVisible(cur) || IsIconic(cur)) continue;
        DWORD wpid = 0;
        GetWindowThreadProcessId(cur, &wpid);
        if (wpid == self_pid) continue;
        LONG_PTR ex = GetWindowLongPtrW(cur, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW) continue;
        // Suspended store apps and windows on other virtual desktops count as visible but are not drawn.
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(cur, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        RECT rc;
        ZeroMemory(&rc, sizeof(rc));
        HRESULT hr = DwmGetWindowAttribute(cur, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc));
        if (FAILED(hr) && !GetWindowRect(cur, &rc)) continue;
        if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
        if (PtInRect(&rc, cursor)) {
            root = cur;
            g_sel_x = (int32_t)rc.left;
            g_sel_y = (int32_t)rc.top;
            g_sel_w = (uint32_t)(rc.right - rc.left);
            g_sel_h = (uint32_t)(rc.bottom - rc.top);
            break;
        }
    }
    if (!root) {
        return spatter_select_screen_rect();
    }
    return 1u;
}

void spatter_win_pump_capture_windows(void) {
    MSG msg;
    if (g_countdown_hwnd) {
        while (PeekMessageW(&msg, g_countdown_hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_scroll_hwnd) {
        while (PeekMessageW(&msg, g_scroll_hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}
