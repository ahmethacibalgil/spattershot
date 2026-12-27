#include "windows_bridge_internal.h"
#include <stdlib.h>

#define MAX_PINS 8u

typedef struct {
    uint64_t id;
    HWND hwnd;
    HBITMAP bmp;
    int w;
    int h;
} PinEntry;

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
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_NCHITTEST: {
            LRESULT hit = DefWindowProcW(hwnd, msg, wp, lp);
            if (hit == HTCLIENT) return HTCAPTION;
            return hit;
        }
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
                    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
                    DestroyMenu(menu);
                    if (cmd == 1) spatter_overlay_emit(SPATTER_OV_PIN_COPY, g_pins[idx].id);
                    else if (cmd == 2) spatter_overlay_emit(SPATTER_OV_PIN_SAVE, g_pins[idx].id);
                    else if (cmd == 3) spatter_overlay_emit(SPATTER_OV_PIN_EDIT, g_pins[idx].id);
                    else if (cmd == 4) spatter_overlay_emit(SPATTER_OV_PIN_CLOSE, g_pins[idx].id);
                }
            }
            return 0;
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

    HBITMAP bmp = spatter_rgba_to_dib(rgba_ptr, rgba_len, w, h);
    if (!bmp) return 0;

    int win_w = (int)w;
    int win_h = (int)h;
    int max_dim = 640;
    if (win_w > max_dim || win_h > max_dim) {
        double s = (double)max_dim / (double)(win_w > win_h ? win_w : win_h);
        win_w = (int)(win_w * s);
        win_h = (int)(win_h * s);
    }
    if (win_w < 220) win_w = 220;
    if (win_h < 60) win_h = 60;

    int x = 60 + slot * 28;
    int y = 60 + slot * 28;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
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
    return (rc.right - rc.left) >= 220 ? 1u : 0u;
}
