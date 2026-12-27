#include "windows_bridge_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OV_QUEUE_CAP 128u

typedef struct {
    uint32_t kind;
    uint64_t target_id;
} OvEvent;

static SRWLOCK g_ov_lock = SRWLOCK_INIT;
static OvEvent g_ov_queue[OV_QUEUE_CAP];
static uint32_t g_ov_head = 0;
static uint32_t g_ov_tail = 0;
static uint64_t g_ov_last_id = 0;
static HANDLE g_ov_event = NULL;

static HWND g_qa_hwnd = NULL;
static uint64_t g_qa_seq = 1;
static uint32_t g_qa_style = 1u; // 0 = Corner Card, 1 = Radial pie menu
static uint32_t g_qa_privacy = 0u;
static HBITMAP g_qa_bmp = NULL;
static int g_qa_bmp_w = 0;
static int g_qa_bmp_h = 0;
static wchar_t g_qa_badge[256];
static bool g_qa_class_registered = false;

void spatter_apply_privacy_shield(HWND hwnd, uint32_t privacy_shield) {
    if (!hwnd) return;
    DWORD affinity = privacy_shield ? WDA_EXCLUDEFROMCAPTURE : 0u;
    SetWindowDisplayAffinity(hwnd, affinity);
}

void spatter_overlay_emit(uint32_t kind, uint64_t target_id) {
    AcquireSRWLockExclusive(&g_ov_lock);
    uint32_t next = (g_ov_tail + 1u) % OV_QUEUE_CAP;
    if (next != g_ov_head) {
        g_ov_queue[g_ov_tail].kind = kind;
        g_ov_queue[g_ov_tail].target_id = target_id;
        g_ov_tail = next;
    }
    HANDLE ev = g_ov_event;
    ReleaseSRWLockExclusive(&g_ov_lock);
    if (ev) SetEvent(ev);
}

int32_t spatter_overlay_init_fd(void) {
    AcquireSRWLockExclusive(&g_ov_lock);
    if (!g_ov_event) {
        g_ov_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    }
    HANDLE ev = g_ov_event;
    ReleaseSRWLockExclusive(&g_ov_lock);
    return ev ? 1 : -1;
}

uint32_t spatter_overlay_poll_next(void) {
    AcquireSRWLockExclusive(&g_ov_lock);
    uint32_t kind = 0;
    if (g_ov_head != g_ov_tail) {
        kind = g_ov_queue[g_ov_head].kind;
        g_ov_last_id = g_ov_queue[g_ov_head].target_id;
        g_ov_head = (g_ov_head + 1u) % OV_QUEUE_CAP;
    }
    ReleaseSRWLockExclusive(&g_ov_lock);
    return kind;
}

uint64_t spatter_overlay_last_id(void) {
    AcquireSRWLockShared(&g_ov_lock);
    uint64_t id = g_ov_last_id;
    ReleaseSRWLockShared(&g_ov_lock);
    return id;
}

void spatter_overlay_destroy(void) {
    spatter_qa_close();
    AcquireSRWLockExclusive(&g_ov_lock);
    g_ov_head = g_ov_tail = 0;
    g_ov_last_id = 0;
    if (g_ov_event) {
        CloseHandle(g_ov_event);
        g_ov_event = NULL;
    }
    ReleaseSRWLockExclusive(&g_ov_lock);
}

static const uint32_t kRadialActions[6] = {
    SPATTER_OV_QA_COPY,
    SPATTER_OV_QA_SAVE,
    SPATTER_OV_QA_EDIT,
    SPATTER_OV_QA_PIN,
    SPATTER_OV_QA_OCR,
    SPATTER_OV_QA_DELETE,
};

static const wchar_t *kRadialLabels[6] = {
    L"Copy", L"Save", L"Edit", L"Pin", L"OCR", L"Del"
};

static int radial_hit_sector(int x, int y, int w, int h) {
    double cx = (double)w * 0.5;
    double cy = (double)h * 0.5;
    double dx = (double)x - cx;
    double dy = (double)y - cy;
    double dist = sqrt(dx * dx + dy * dy);
    if (dist < 28.0) return -2; // inner dismiss
    if (dist > 110.0) return -1;
    double angle = atan2(dy, dx);
    if (angle < 0.0) angle += 6.283185307179586;
    int idx = (int)(angle / (6.283185307179586 / 6.0));
    if (idx < 0) idx = 0;
    if (idx > 5) idx = 5;
    return idx;
}

static LRESULT CALLBACK qa_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;

            HBRUSH bg = CreateSolidBrush(RGB(22, 24, 34));
            FillRect(hdc, &rc, bg);
            DeleteObject(bg);

            SetBkMode(hdc, TRANSPARENT);
            if (g_qa_style == 1u) {
                // Radial pie-slice donut menu
                int cx = w / 2;
                int cy = h / 2;
                HFONT f = CreateFontW(-13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
                HGDIOBJ old_f = f ? SelectObject(hdc, f) : NULL;
                HPEN ring_pen = CreatePen(PS_SOLID, 2, RGB(239, 68, 68));
                HGDIOBJ old_p = SelectObject(hdc, ring_pen);
                HGDIOBJ old_b = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
                Ellipse(hdc, cx - 104, cy - 104, cx + 104, cy + 104);
                Ellipse(hdc, cx - 28, cy - 28, cx + 28, cy + 28);
                SelectObject(hdc, old_b);
                SelectObject(hdc, old_p);
                DeleteObject(ring_pen);

                SetTextColor(hdc, RGB(240, 242, 248));
                for (int i = 0; i < 6; ++i) {
                    double a = ((double)i + 0.5) * (6.283185307179586 / 6.0);
                    int tx = cx + (int)(cos(a) * 66.0) - 20;
                    int ty = cy + (int)(sin(a) * 66.0) - 9;
                    RECT trc = {tx, ty, tx + 40, ty + 18};
                    DrawTextW(hdc, kRadialLabels[i], -1, &trc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                }
                RECT close_rc = {cx - 16, cy - 12, cx + 16, cy + 12};
                DrawTextW(hdc, L"X", -1, &close_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                if (old_f) SelectObject(hdc, old_f);
                if (f) DeleteObject(f);
            } else {
                // Corner card preview
                if (g_qa_bmp && g_qa_bmp_w > 0 && g_qa_bmp_h > 0) {
                    HDC mem = CreateCompatibleDC(hdc);
                    HGDIOBJ old = SelectObject(mem, g_qa_bmp);
                    StretchBlt(hdc, 10, 10, w - 20, h - 68, mem, 0, 0, g_qa_bmp_w, g_qa_bmp_h, SRCCOPY);
                    SelectObject(mem, old);
                    DeleteDC(mem);
                }
                SetTextColor(hdc, RGB(220, 224, 236));
                RECT brc = {10, h - 52, w - 10, h - 32};
                DrawTextW(hdc, g_qa_badge, -1, &brc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                RECT hint_rc = {10, h - 28, w - 10, h - 8};
                DrawTextW(hdc, L"[Copy]  [Save]  [Edit]  [Pin]  [OCR]  [Del]", -1, &hint_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }

            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_LBUTTONUP: {
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            RECT rc;
            GetClientRect(hwnd, &rc);
            int w = rc.right - rc.left;
            int h = rc.bottom - rc.top;
            if (g_qa_style == 1u) {
                int sec = radial_hit_sector(x, y, w, h);
                if (sec == -2) {
                    spatter_overlay_emit(SPATTER_OV_QA_DISMISS, 0);
                } else if (sec >= 0 && sec < 6) {
                    spatter_overlay_emit(kRadialActions[sec], 0);
                }
            } else if (y >= h - 34 && w > 0) {
                int col = (x * 6) / w;
                if (col < 0) col = 0;
                if (col > 5) col = 5;
                spatter_overlay_emit(kRadialActions[col], 0);
            } else {
                spatter_overlay_emit(SPATTER_OV_QA_EDIT, 0);
            }
            return 0;
        }
        case WM_RBUTTONUP:
            spatter_overlay_emit(SPATTER_OV_QA_DISMISS, 0);
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void qa_set_bitmap(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    if (g_qa_bmp) {
        DeleteObject(g_qa_bmp);
        g_qa_bmp = NULL;
    }
    g_qa_bmp_w = 0;
    g_qa_bmp_h = 0;
    if (rgba_ptr && w > 0 && h > 0) {
        g_qa_bmp = spatter_rgba_to_dib(rgba_ptr, rgba_len, w, h);
        if (g_qa_bmp) {
            g_qa_bmp_w = (int)w;
            g_qa_bmp_h = (int)h;
        }
    }
}

static void qa_set_badge(const uint8_t *badge_ptr, uint64_t badge_len) {
    g_qa_badge[0] = L'\0';
    if (!badge_ptr || badge_len == 0) return;
    wchar_t *w = spatter_utf8_to_wide(badge_ptr, badge_len);
    if (w) {
        wcsncpy_s(g_qa_badge, ARRAYSIZE(g_qa_badge), w, _TRUNCATE);
        free(w);
    }
}

uint64_t spatter_qa_show(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len,
    uint32_t privacy_shield
) {
    if (!g_qa_class_registered) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = qa_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"SpatterShotQuickAccess";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        RegisterClassW(&wc);
        g_qa_class_registered = true;
    }

    g_qa_privacy = privacy_shield;
    qa_set_bitmap(rgba_ptr, rgba_len, w, h);
    qa_set_badge(badge_ptr, badge_len);

    int win_w = (g_qa_style == 1u) ? 228 : 300;
    int win_h = (g_qa_style == 1u) ? 228 : 210;

    int pos_x = 40;
    int pos_y = 40;
    if (g_qa_style == 1u) {
        POINT pt;
        GetCursorPos(&pt);
        pos_x = pt.x - win_w / 2;
        pos_y = pt.y - win_h / 2;
    } else {
        RECT work;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        pos_x = work.right - win_w - 20;
        pos_y = work.bottom - win_h - 20;
    }

    if (!g_qa_hwnd) {
        g_qa_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"SpatterShotQuickAccess", L"Quick Access",
            WS_POPUP, pos_x, pos_y, win_w, win_h,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    } else {
        SetWindowPos(g_qa_hwnd, HWND_TOPMOST, pos_x, pos_y, win_w, win_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    if (g_qa_hwnd) {
        spatter_apply_privacy_shield(g_qa_hwnd, privacy_shield);
        ShowWindow(g_qa_hwnd, SW_SHOWNOACTIVATE);
        InvalidateRect(g_qa_hwnd, NULL, TRUE);
    }
    return g_qa_seq++;
}

uint64_t spatter_qa_update(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len
) {
    qa_set_bitmap(rgba_ptr, rgba_len, w, h);
    qa_set_badge(badge_ptr, badge_len);
    if (g_qa_hwnd) {
        InvalidateRect(g_qa_hwnd, NULL, TRUE);
    }
    return g_qa_seq;
}

void spatter_qa_close(void) {
    if (g_qa_hwnd) {
        DestroyWindow(g_qa_hwnd);
        g_qa_hwnd = NULL;
    }
    if (g_qa_bmp) {
        DeleteObject(g_qa_bmp);
        g_qa_bmp = NULL;
    }
    g_qa_bmp_w = g_qa_bmp_h = 0;
}

void spatter_qa_set_privacy(uint32_t privacy_shield) {
    g_qa_privacy = privacy_shield;
    if (g_qa_hwnd) {
        spatter_apply_privacy_shield(g_qa_hwnd, privacy_shield);
    }
}

void spatter_qa_set_style(uint32_t style) {
    g_qa_style = (style == 0u) ? 0u : 1u;
    if (g_qa_hwnd) {
        InvalidateRect(g_qa_hwnd, NULL, TRUE);
    }
}
