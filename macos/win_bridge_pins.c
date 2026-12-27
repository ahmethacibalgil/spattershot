#include "windows_bridge_internal.h"
#include <stdlib.h>

#define MAX_PINS 8u

typedef struct {
    uint64_t id;
    HWND hwnd;
    HBITMAP bmp;
    int w;
    int h;
    int hover_btn; // -1 none, 0 copy, 1 save, 2 close
    bool bar_hover;
    bool tracking;
    BYTE opacity;  // 90..255 (default 255)
} PinEntry;

static RECT pin_btn_rect(const RECT *client_rc, int btn_idx) {
    // Top-right mini bar: [0: Copy 'C'] [1: Save 'S'] [2: Close 'X']
    int sz = 24;
    int gap = 4;
    int pad = 8;
    int from_right = (2 - btn_idx) * (sz + gap);
    RECT r;
    r.right = client_rc->right - pad - from_right;
    r.left = r.right - sz;
    r.top = pad;
    r.bottom = r.top + sz;
    return r;
}

static int pin_hit_btn(const RECT *client_rc, POINT pt) {
    for (int i = 0; i < 3; ++i) {
        RECT r = pin_btn_rect(client_rc, i);
        if (PtInRect(&r, pt)) return i;
    }
    return -1;
}

static PinEntry g_pins[MAX_PINS];
static uint64_t g_next_pin_id = 1;
static bool g_pin_class_reg = false;

static int find_pin_index_by_id(uint64_t id) {
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].id == id && g_pins[i].hwnd) return (int)i;
    }
    return -1;
}

static int find_pin_index_by_hwnd(HWND hwnd) {
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].hwnd == hwnd) return (int)i;
    }
    return -1;
}

static HBITMAP make_pin_opaque_dib(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) return NULL;
    if (rgba_len < w * h * 4u) return NULL;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)w;
    bmi.bmiHeader.biHeight = -(LONG)h; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, hdc);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        return NULL;
    }

    // Composite straight RGBA over dark slate RGB(22, 26, 36) so StretchBlt(SRCCOPY) is always clean.
    uint8_t *dst = (uint8_t *)bits;
    uint64_t count = w * h;
    for (uint64_t i = 0; i < count; ++i) {
        const uint8_t *s = rgba_ptr + i * 4u;
        uint8_t *d = dst + i * 4u;
        uint32_t a = s[3];
        uint32_t r = (s[0] * a + 22u * (255u - a) + 127u) / 255u;
        uint32_t g = (s[1] * a + 26u * (255u - a) + 127u) / 255u;
        uint32_t b = (s[2] * a + 36u * (255u - a) + 127u) / 255u;
        d[0] = (uint8_t)b;
        d[1] = (uint8_t)g;
        d[2] = (uint8_t)r;
        d[3] = 255u;
    }
    return hbmp;
}

static LRESULT CALLBACK pin_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    int idx = find_pin_index_by_hwnd(hwnd);
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (idx >= 0 && g_pins[idx].bmp) {
                HDC mem = CreateCompatibleDC(hdc);
                HGDIOBJ old = SelectObject(mem, g_pins[idx].bmp);
                SetStretchBltMode(hdc, HALFTONE);
                SetBrushOrgEx(hdc, 0, 0, NULL);
                StretchBlt(hdc, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                           mem, 0, 0, g_pins[idx].w, g_pins[idx].h, SRCCOPY);
                SelectObject(mem, old);
                DeleteDC(mem);
            }
            HPEN border = CreatePen(PS_SOLID, 1, RGB(239, 68, 68));
            HGDIOBJ old_p = SelectObject(hdc, border);
            HGDIOBJ old_b = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
            Rectangle(hdc, 0, 0, rc.right, rc.bottom);
            SelectObject(hdc, old_b);
            SelectObject(hdc, old_p);
            DeleteObject(border);

            // Top-right mini bar: always show Close (X); reveal Copy (C) + Save (S) on hover
            int active_hov = (idx >= 0) ? g_pins[idx].hover_btn : -1;
            bool show_all = (idx >= 0 && g_pins[idx].bar_hover);
            for (int b = (show_all ? 0 : 2); b <= 2; ++b) {
                bool hov = (active_hov == b);
                RECT cb = pin_btn_rect(&rc, b);
                COLORREF bg_col = (b == 2)
                    ? (hov ? RGB(220, 38, 56) : RGB(24, 28, 38))
                    : (b == 0 ? (hov ? RGB(37, 99, 235) : RGB(24, 28, 38))
                              : (hov ? RGB(22, 163, 74) : RGB(24, 28, 38)));
                COLORREF bd_col = hov ? RGB(230, 238, 255) : RGB(110, 120, 145);
                HBRUSH cb_bg = CreateSolidBrush(bg_col);
                HPEN cb_pen = CreatePen(PS_SOLID, 1, bd_col);
                HGDIOBJ old_cb_b = SelectObject(hdc, cb_bg);
                HGDIOBJ old_cb_p = SelectObject(hdc, cb_pen);
                Ellipse(hdc, cb.left, cb.top, cb.right, cb.bottom);
                SelectObject(hdc, old_cb_p);
                SelectObject(hdc, old_cb_b);
                DeleteObject(cb_pen);
                DeleteObject(cb_bg);

                if (b == 2) {
                    HPEN x_pen = CreatePen(PS_SOLID, 2, RGB(248, 250, 252));
                    HGDIOBJ old_xp = SelectObject(hdc, x_pen);
                    int m = 7;
                    MoveToEx(hdc, cb.left + m, cb.top + m, NULL);
                    LineTo(hdc, cb.right - m, cb.bottom - m);
                    MoveToEx(hdc, cb.right - m, cb.top + m, NULL);
                    LineTo(hdc, cb.left + m, cb.bottom - m);
                    SelectObject(hdc, old_xp);
                    DeleteObject(x_pen);
                } else {
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, RGB(248, 250, 252));
                    DrawTextW(hdc, (b == 0) ? L"C" : L"S", 1, &cb, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
            }

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCHITTEST: {
            POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (pin_hit_btn(&rc, pt) >= 0) return HTCLIENT;
            LRESULT hit = DefWindowProcW(hwnd, msg, wp, lp);
            if (hit == HTCLIENT) return HTCAPTION;
            return hit;
        }
        case WM_MOUSEWHEEL: {
            if (idx >= 0) {
                short delta = GET_WHEEL_DELTA_WPARAM(wp);
                int op = (int)g_pins[idx].opacity + (delta > 0 ? 18 : -18);
                if (op < 90) op = 90;
                if (op > 255) op = 255;
                g_pins[idx].opacity = (BYTE)op;
                SetLayeredWindowAttributes(hwnd, 0, g_pins[idx].opacity, LWA_ALPHA);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (idx >= 0) {
                if (!g_pins[idx].tracking) {
                    TRACKMOUSEEVENT tme;
                    ZeroMemory(&tme, sizeof(tme));
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    TrackMouseEvent(&tme);
                    g_pins[idx].tracking = true;
                }
                POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
                RECT rc;
                GetClientRect(hwnd, &rc);
                int hb = pin_hit_btn(&rc, pt);
                bool changed = (!g_pins[idx].bar_hover) || (hb != g_pins[idx].hover_btn);
                g_pins[idx].bar_hover = true;
                g_pins[idx].hover_btn = hb;
                if (changed) InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (idx >= 0) {
                g_pins[idx].tracking = false;
                if (g_pins[idx].bar_hover || g_pins[idx].hover_btn != -1) {
                    g_pins[idx].bar_hover = false;
                    g_pins[idx].hover_btn = -1;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        case WM_SETCURSOR:
            if (idx >= 0 && g_pins[idx].hover_btn >= 0) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_LBUTTONUP:
            if (idx >= 0) {
                POINT pt = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
                RECT rc;
                GetClientRect(hwnd, &rc);
                int hb = pin_hit_btn(&rc, pt);
                if (hb == 0) { spatter_overlay_emit(SPATTER_OV_PIN_COPY, g_pins[idx].id); return 0; }
                if (hb == 1) { spatter_overlay_emit(SPATTER_OV_PIN_SAVE, g_pins[idx].id); return 0; }
                if (hb == 2) { spatter_overlay_emit(SPATTER_OV_PIN_CLOSE, g_pins[idx].id); return 0; }
            }
            break;
        case WM_NCRBUTTONUP:
        case WM_RBUTTONUP:
            if (idx >= 0) {
                HMENU menu = CreatePopupMenu();
                if (menu) {
                    AppendMenuW(menu, MF_STRING, 1, L"Copy PNG");
                    AppendMenuW(menu, MF_STRING, 2, L"Save");
                    AppendMenuW(menu, MF_STRING, 3, L"Edit in SpatterShot");
                    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
                    AppendMenuW(menu, MF_STRING, 4, L"Close Pin");
                    POINT pt;
                    GetCursorPos(&pt);
                    SetForegroundWindow(hwnd);
                    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
                    PostMessageW(hwnd, WM_NULL, 0, 0);
                    DestroyMenu(menu);
                    if (cmd == 1) spatter_overlay_emit(SPATTER_OV_PIN_COPY, g_pins[idx].id);
                    else if (cmd == 2) spatter_overlay_emit(SPATTER_OV_PIN_SAVE, g_pins[idx].id);
                    else if (cmd == 3) spatter_overlay_emit(SPATTER_OV_PIN_EDIT, g_pins[idx].id);
                    else if (cmd == 4) spatter_overlay_emit(SPATTER_OV_PIN_CLOSE, g_pins[idx].id);
                }
            }
            return 0;
        case WM_NCLBUTTONDBLCLK:
            if (wp == HTCAPTION && idx >= 0) {
                spatter_overlay_emit(SPATTER_OV_PIN_EDIT, g_pins[idx].id);
                return 0;
            }
            break;
        case WM_LBUTTONDBLCLK:
            if (idx >= 0) {
                spatter_overlay_emit(SPATTER_OV_PIN_EDIT, g_pins[idx].id);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint64_t spatter_pin_create(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t privacy_shield) {
    if (!rgba_ptr || w == 0 || h == 0) return 0;

    int slot = -1;
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (!g_pins[i].hwnd) {
            slot = (int)i;
            break;
        }
    }
    if (slot < 0) return 0;

    if (!g_pin_class_reg) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = pin_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"SpatterShotPinWindow";
        wc.hCursor = LoadCursorW(NULL, IDC_SIZEALL);
        wc.style = CS_DBLCLKS;
        RegisterClassW(&wc);
        g_pin_class_reg = true;
    }

    HBITMAP bmp = make_pin_opaque_dib(rgba_ptr, rgba_len, w, h);
    if (!bmp) return 0;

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

    int work_w = mi.rcWork.right - mi.rcWork.left;
    int work_h = mi.rcWork.bottom - mi.rcWork.top;
    int max_dim = (int)(640.0 * scale);
    if (work_w > 120 && max_dim > work_w - 80) max_dim = work_w - 80;
    if (work_h > 120 && max_dim > work_h - 80) max_dim = work_h - 80;

    int min_w = (int)(220.0 * scale);
    int min_h = (int)(60.0 * scale);

    double fw = (double)w;
    double fh = (double)h;
    if (fw > max_dim || fh > max_dim) {
        double s = (double)max_dim / (fw > fh ? fw : fh);
        fw *= s;
        fh *= s;
    }
    if (fw < min_w) {
        double s = (double)min_w / fw;
        fw *= s;
        fh *= s;
        if (fh > max_dim) {
            fh = (double)max_dim;
        }
    }
    if (fh < min_h) {
        double s = (double)min_h / fh;
        fw *= s;
        fh *= s;
        if (fw > max_dim) {
            fw = (double)max_dim;
        }
    }
    int win_w = (int)(fw + 0.5);
    int win_h = (int)(fh + 0.5);
    if (win_w < 1) win_w = 1;
    if (win_h < 1) win_h = 1;

    int step = (int)(28.0 * scale);
    int x = mi.rcWork.left + (int)(48.0 * scale) + slot * step;
    int y = mi.rcWork.top + (int)(48.0 * scale) + slot * step;
    if (x + win_w > mi.rcWork.right - 8) x = mi.rcWork.right - win_w - 8;
    if (y + win_h > mi.rcWork.bottom - 8) y = mi.rcWork.bottom - win_h - 8;
    if (x < mi.rcWork.left + 8) x = mi.rcWork.left + 8;
    if (y < mi.rcWork.top + 8) y = mi.rcWork.top + 8;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        L"SpatterShotPinWindow", L"Pinned Screenshot",
        WS_POPUP, x, y, win_w, win_h,
        NULL, NULL, GetModuleHandleW(NULL), NULL
    );
    if (!hwnd) {
        DeleteObject(bmp);
        return 0;
    }

    uint64_t id = g_next_pin_id++;
    g_pins[slot].id = id;
    g_pins[slot].hwnd = hwnd;
    g_pins[slot].bmp = bmp;
    g_pins[slot].w = (int)w;
    g_pins[slot].h = (int)h;
    g_pins[slot].hover_btn = -1;
    g_pins[slot].bar_hover = false;
    g_pins[slot].tracking = false;
    g_pins[slot].opacity = 255;
    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);

    spatter_apply_privacy_shield(hwnd, privacy_shield);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return id;
}

void spatter_pin_close(uint64_t pin_id) {
    int idx = find_pin_index_by_id(pin_id);
    if (idx < 0) return;
    DestroyWindow(g_pins[idx].hwnd);
    if (g_pins[idx].bmp) DeleteObject(g_pins[idx].bmp);
    ZeroMemory(&g_pins[idx], sizeof(PinEntry));
}

void spatter_pin_close_all(void) {
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].hwnd) {
            DestroyWindow(g_pins[i].hwnd);
            if (g_pins[i].bmp) DeleteObject(g_pins[i].bmp);
            ZeroMemory(&g_pins[i], sizeof(PinEntry));
        }
    }
}

uint32_t spatter_pin_count(void) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].hwnd) c++;
    }
    return c;
}

void spatter_pins_set_privacy(uint32_t privacy_shield) {
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].hwnd) {
            spatter_apply_privacy_shield(g_pins[i].hwnd, privacy_shield);
        }
    }
}

uint32_t spatter_pin_action_bar_fits(uint64_t pin_id) {
    int idx = find_pin_index_by_id(pin_id);
    if (idx < 0) return 0u;
    RECT rc;
    if (!GetClientRect(g_pins[idx].hwnd, &rc)) return 0u;
    double scale = spatter_win_dpi_scale_for_hwnd(g_pins[idx].hwnd);
    return (rc.right - rc.left) >= (int)(220.0 * scale) ? 1u : 0u;
}

void spatter_win_pump_pin_windows(void) {
    MSG msg;
    for (uint32_t i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].hwnd) {
            while (PeekMessageW(&msg, g_pins[i].hwnd, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }
}
