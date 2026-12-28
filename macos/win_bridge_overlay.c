#include "windows_bridge_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define OV_QUEUE_CAP 128u
#define QA_RADIAL_SIZE 316
#define QA_CARD_W 316
#define QA_CARD_H 224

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
static uint64_t g_qa_active_id = 0;
static uint32_t g_qa_style = 1u; // 1 = Radial pie donut (default), 0 = Corner Card
static uint32_t g_qa_privacy = 0u;
static int g_qa_hovered = -1;
static bool g_qa_tracking = false;

static uint8_t *g_qa_rgba = NULL;
static int g_qa_rgba_w = 0;
static int g_qa_rgba_h = 0;
static wchar_t g_qa_badge[256];
static bool g_qa_class_registered = false;

void spatter_apply_privacy_shield(HWND hwnd, uint32_t privacy_shield) {
    if (!hwnd) return;
    DWORD affinity = privacy_shield ? WDA_EXCLUDEFROMCAPTURE : 0u;
    SetWindowDisplayAffinity(hwnd, affinity);
}

static double g_qa_scale = 1.0;

void spatter_overlay_emit(uint32_t kind, uint64_t target_id) {
    AcquireSRWLockExclusive(&g_ov_lock);
    uint32_t next = (g_ov_tail + 1u) % OV_QUEUE_CAP;
    if (next != g_ov_head) {
        g_ov_queue[g_ov_tail].kind = kind;
        g_ov_queue[g_ov_tail].target_id = target_id;
        g_ov_tail = next;
    }
    if (g_ov_event) SetEvent(g_ov_event);
    ReleaseSRWLockExclusive(&g_ov_lock);
}

int32_t spatter_overlay_init_fd(void) {
    AcquireSRWLockExclusive(&g_ov_lock);
    if (!g_ov_event) {
        g_ov_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    }
    ReleaseSRWLockExclusive(&g_ov_lock);
    // Return -1 so main.blood never calls watch_fd(1, ...) on stdout; overlay_poll_next() runs every tick.
    return -1;
}

static void qa_render_layered(void);
static int radial_hit_sector(int x, int y, int w, int h);
static int card_hit_button(int x, int y);
static bool g_qa_inside = false;
static bool g_qa_listening = false;
static POINT g_qa_open_pt; // pointer position when the menu opened

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

#define QA_KEY_COUNT 9
static const UINT kQaKeys[QA_KEY_COUNT] = { VK_ESCAPE, VK_DELETE, VK_BACK, VK_RETURN, 'C', 'S', 'O', 'E', 'P' };
static const uint32_t kQaCodes[QA_KEY_COUNT] = { 27u, 127u, 127u, 13u, 'c', 's', 'o', 'e', 'p' };

// The menu never takes the focus, so its keys are registered as hotkeys while it listens. Windows
// then keeps them from the focused app: Delete must not also delete a file in Explorer. Only the
// bare keys match; Ctrl+C and the like still reach that app.
static void qa_set_listening(bool on) {
    if (!g_qa_hwnd || on == g_qa_listening) return;
    g_qa_listening = on;
    for (int i = 0; i < QA_KEY_COUNT; ++i) {
        if (on) RegisterHotKey(g_qa_hwnd, i + 1, MOD_NOREPEAT, kQaKeys[i]);
        else UnregisterHotKey(g_qa_hwnd, i + 1);
    }
}

static void qa_poll_hover(void) {
    if (!g_qa_hwnd || !IsWindowVisible(g_qa_hwnd)) return;
    // Live cursor hover tracking (works reliably even on WS_EX_NOACTIVATE layered windows)
    POINT pt;
    if (GetCursorPos(&pt)) {
        // The radial menu opens at the pointer and listens until the pointer leaves it.
        bool unmoved = g_qa_style == 1u && pt.x == g_qa_open_pt.x && pt.y == g_qa_open_pt.y;
        ScreenToClient(g_qa_hwnd, &pt);
        RECT rc;
        GetClientRect(g_qa_hwnd, &rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;
        int idx = -1;
        bool inside = pt.x >= 0 && pt.y >= 0 && pt.x < w && pt.y < h;
        if (inside != g_qa_inside) {
            g_qa_inside = inside;
            spatter_overlay_emit(inside ? SPATTER_OV_QA_HOVER_ENTER : SPATTER_OV_QA_HOVER_EXIT, g_qa_active_id);
        }
        if (inside) {
            idx = (g_qa_style == 1u) ? radial_hit_sector(pt.x, pt.y, w, h) : card_hit_button(pt.x, pt.y);
        }
        if (idx != g_qa_hovered) {
            g_qa_hovered = idx;
            qa_render_layered();
        }
        // The menu can stay open while the user works elsewhere; it must not take keys then.
        qa_set_listening(inside || unmoved);
    }
}

uint32_t spatter_overlay_poll_next(void) {
    if (g_qa_hwnd) {
        MSG msg;
        while (PeekMessageW(&msg, g_qa_hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        qa_poll_hover();
    }
    spatter_win_pump_capture_windows();
    spatter_win_pump_pin_windows();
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

// 6 pie slices matching macos/bridge_overlay.m (CCW mathematical degrees, flipped for Win32 Y-down):
// 0: Copy [60..120] top, 1: Save [0..60] top-right, 2: OCR [300..360] bottom-right,
// 3: Edit [240..300] bottom, 4: Pin [180..240] bottom-left, 5: Del [120..180] top-left.
static const double kStartAngles[6] = { 60.0, 0.0, 300.0, 240.0, 180.0, 120.0 };
static const uint32_t kRadialActions[6] = {
    SPATTER_OV_QA_COPY,
    SPATTER_OV_QA_SAVE,
    SPATTER_OV_QA_OCR,
    SPATTER_OV_QA_EDIT,
    SPATTER_OV_QA_PIN,
    SPATTER_OV_QA_DELETE,
};
static const wchar_t *kRadialLabels[6] = { L"Copy", L"Save", L"OCR", L"Edit", L"Pin", L"Del" };
static const wchar_t *kRadialKeys[6]   = { L"C",    L"S",    L"O",   L"E",    L"P",   L"Del" };

static double clamp01(double v) {
    if (v < 0.0) return 0.0;
    if (v > 1.0) return 1.0;
    return v;
}

static void blend_pixel_straight(uint8_t *bgra, uint8_t r, uint8_t g, uint8_t b, double a) {
    if (a <= 0.0) return;
    double sa = clamp01(a);
    double da = (double)bgra[3] / 255.0;
    double out_a = sa + da * (1.0 - sa);
    if (out_a <= 0.0001) return;
    double dr = (double)bgra[2] / 255.0;
    double dg = (double)bgra[1] / 255.0;
    double db = (double)bgra[0] / 255.0;
    double or_ = ((double)r / 255.0 * sa + dr * da * (1.0 - sa)) / out_a;
    double og_ = ((double)g / 255.0 * sa + dg * da * (1.0 - sa)) / out_a;
    double ob_ = ((double)b / 255.0 * sa + db * da * (1.0 - sa)) / out_a;
    bgra[0] = (uint8_t)(clamp01(ob_) * 255.0 + 0.5);
    bgra[1] = (uint8_t)(clamp01(og_) * 255.0 + 0.5);
    bgra[2] = (uint8_t)(clamp01(or_) * 255.0 + 0.5);
    bgra[3] = (uint8_t)(clamp01(out_a) * 255.0 + 0.5);
}

static int radial_hit_sector(int x, int y, int w, int h) {
    double s = g_qa_scale > 0.0 ? g_qa_scale : 1.0;
    double cx = (double)w * 0.5;
    double cy = (double)h * 0.5;
    double dx = ((double)x - cx) / s;
    double dy = (cy - (double)y) / s; // flip to CCW math coords
    double dist = hypot(dx, dy);
    if (dist < 56.0 || dist > 144.0) return -1;
    double deg = atan2(dy, dx) * 180.0 / M_PI;
    if (deg < 0.0) deg += 360.0;
    if (deg >= 60.0 && deg < 120.0) return 0;  // Copy (top)
    if (deg >= 0.0 && deg < 60.0) return 1;    // Save (top-right)
    if (deg >= 300.0 && deg < 360.0) return 2; // OCR (bottom-right)
    if (deg >= 240.0 && deg < 300.0) return 3; // Edit (bottom)
    if (deg >= 180.0 && deg < 240.0) return 4; // Pin (bottom-left)
    return 5;                                  // Del (top-left)
}

static void slice_colors(int i, bool hovered,
                         uint8_t *fr, uint8_t *fg, uint8_t *fb, double *fa,
                         uint8_t *sr, uint8_t *sg, uint8_t *sb, double *sa) {
    if (i == 0) { // Copy (blue accent)
        if (hovered) { *fr = 59; *fg = 130; *fb = 246; *fa = 0.98; *sr = 148; *sg = 199; *sb = 255; *sa = 0.90; }
        else         { *fr = 38; *fg = 89;  *fb = 179; *fa = 0.92; *sr = 148; *sg = 199; *sb = 255; *sa = 0.42; }
    } else if (i == 5) { // Delete (crimson accent)
        if (hovered) { *fr = 209; *fg = 51; *fb = 66; *fa = 0.98; *sr = 255; *sg = 133; *sb = 143; *sa = 0.90; }
        else         { *fr = 92;  *fg = 28; *fb = 38; *fa = 0.92; *sr = 255; *sg = 133; *sb = 143; *sa = 0.36; }
    } else { // Standard dark glass slice
        if (hovered) { *fr = 51; *fg = 64; *fb = 92; *fa = 0.98; *sr = 166; *sg = 199; *sb = 255; *sa = 0.78; }
        else         { *fr = 23; *fg = 28; *fb = 41; *fa = 0.92; *sr = 255; *sg = 255; *sb = 255; *sa = 0.16; }
    }
}

static void render_text_into_argb(
    uint8_t *dst_bgra,
    int dst_w,
    int dst_h,
    int cx,
    int cy,
    const wchar_t *text,
    int font_px,
    int weight,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    double alpha
) {
    if (!text || !text[0]) return;
    HDC hdc = CreateCompatibleDC(NULL);
    if (!hdc) return;
    HFONT font = CreateFontW(
        -font_px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    HGDIOBJ old_f = font ? SelectObject(hdc, font) : NULL;
    RECT rc = {0, 0, 0, 0};
    DrawTextW(hdc, text, -1, &rc, DT_CALCRECT | DT_NOPREFIX | DT_SINGLELINE);
    int tw = rc.right - rc.left + 4;
    int th = rc.bottom - rc.top + 4;
    if (tw <= 0 || th <= 0) {
        if (old_f) SelectObject(hdc, old_f);
        if (font) DeleteObject(font);
        DeleteDC(hdc);
        return;
    }

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = tw;
    bmi.bmiHeader.biHeight = -th;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (hbmp && bits) {
        HGDIOBJ old_b = SelectObject(hdc, hbmp);
        memset(bits, 0, (size_t)tw * (size_t)th * 4u);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));
        RECT trc = {2, 2, tw, th};
        DrawTextW(hdc, text, -1, &trc, DT_NOPREFIX | DT_SINGLELINE);

        int ox = cx - tw / 2;
        int oy = cy - th / 2;
        const uint8_t *src = (const uint8_t *)bits;
        for (int py = 0; py < th; ++py) {
            int dy = oy + py;
            if (dy < 0 || dy >= dst_h) continue;
            for (int px = 0; px < tw; ++px) {
                int dx = ox + px;
                if (dx < 0 || dx >= dst_w) continue;
                const uint8_t *m = src + ((size_t)py * (size_t)tw + (size_t)px) * 4u;
                double lum = (double)(m[0] + m[1] + m[2]) / (3.0 * 255.0);
                if (lum > 0.01) {
                    blend_pixel_straight(dst_bgra + ((size_t)dy * (size_t)dst_w + (size_t)dx) * 4u, r, g, b, lum * alpha);
                }
            }
        }
        SelectObject(hdc, old_b);
    }
    if (hbmp) DeleteObject(hbmp);
    if (old_f) SelectObject(hdc, old_f);
    if (font) DeleteObject(font);
    DeleteDC(hdc);
}

static void premultiply_bgra_inplace(uint8_t *buf, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i) {
        uint8_t *p = buf + i * 4u;
        uint32_t a = p[3];
        p[0] = (uint8_t)((p[0] * a + 127u) / 255u);
        p[1] = (uint8_t)((p[1] * a + 127u) / 255u);
        p[2] = (uint8_t)((p[2] * a + 127u) / 255u);
    }
}

static void draw_rounded_rect_into_argb(
    uint8_t *dst, int dst_w, int dst_h,
    double x0, double y0, double x1, double y1, double radius,
    uint8_t fr, uint8_t fg, uint8_t fb, double fa,
    uint8_t sr, uint8_t sg, uint8_t sb, double sa, double stroke_w
) {
    int min_x = (int)floor(x0 - 2.0);
    int max_x = (int)ceil(x1 + 2.0);
    int min_y = (int)floor(y0 - 2.0);
    int max_y = (int)ceil(y1 + 2.0);
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= dst_w) max_x = dst_w - 1;
    if (max_y >= dst_h) max_y = dst_h - 1;

    double hw = (x1 - x0) * 0.5;
    double hh = (y1 - y0) * 0.5;
    double rcx = (x0 + x1) * 0.5;
    double rcy = (y0 + y1) * 0.5;

    for (int py = min_y; py <= max_y; ++py) {
        for (int px = min_x; px <= max_x; ++px) {
            double qx = fabs((double)px + 0.5 - rcx) - (hw - radius);
            double qy = fabs((double)py + 0.5 - rcy) - (hh - radius);
            double ox = qx > 0.0 ? qx : 0.0;
            double oy = qy > 0.0 ? qy : 0.0;
            double dist = hypot(ox, oy) + (fmax(qx, qy) < 0.0 ? fmax(qx, qy) : 0.0) - radius;
            uint8_t *p = dst + ((size_t)py * (size_t)dst_w + (size_t)px) * 4u;
            if (dist < 1.0) {
                double cov = clamp01(0.5 - dist);
                if (cov > 0.0) blend_pixel_straight(p, fr, fg, fb, fa * cov);
                double edge = clamp01(1.0 - fabs(dist) / stroke_w);
                if (edge > 0.0 && sa > 0.0) blend_pixel_straight(p, sr, sg, sb, sa * edge);
            }
        }
    }
}

static void qa_render_layered(void) {
    if (!g_qa_hwnd) return;
    double s = g_qa_scale > 0.0 ? g_qa_scale : 1.0;
    int lw = (g_qa_style == 1u) ? QA_RADIAL_SIZE : QA_CARD_W;
    int lh = (g_qa_style == 1u) ? QA_RADIAL_SIZE : QA_CARD_H;
    int W = (int)((double)lw * s + 0.5);
    int H = (int)((double)lh * s + 0.5);
    if (W < 64) W = lw;
    if (H < 64) H = lh;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = W;
    bmi.bmiHeader.biHeight = -H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen_dc = GetDC(NULL);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    void *bits = NULL;
    HBITMAP hbmp = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        DeleteDC(mem_dc);
        ReleaseDC(NULL, screen_dc);
        return;
    }

    uint8_t *buf = (uint8_t *)bits;
    memset(buf, 0, (size_t)W * (size_t)H * 4u);

    if (g_qa_style == 1u) {
        double cx = (double)W * 0.5;
        double cy = (double)H * 0.5;
        const double gap_deg = 1.8;
        const double r_inner = 60.0 * s;

        // Draw anti-aliased radial pie-slice donut ring
        for (int py = 0; py < H; ++py) {
            for (int px = 0; px < W; ++px) {
                double dx = (double)px + 0.5 - cx;
                double dy = cy - ((double)py + 0.5);
                double dist = hypot(dx, dy);
                if (dist < 54.0 * s || dist > 152.0 * s) continue;

                double deg = atan2(dy, dx) * 180.0 / M_PI;
                if (deg < 0.0) deg += 360.0;

                int idx = -1;
                if (deg >= 60.0 && deg < 120.0) idx = 0;
                else if (deg >= 0.0 && deg < 60.0) idx = 1;
                else if (deg >= 300.0 && deg < 360.0) idx = 2;
                else if (deg >= 240.0 && deg < 300.0) idx = 3;
                else if (deg >= 180.0 && deg < 240.0) idx = 4;
                else idx = 5;

                bool hovered = (g_qa_hovered == idx);
                bool any_hovered = (g_qa_hovered >= 0 && g_qa_hovered < 6);
                double r_in_eff = (hovered ? 56.0 : 60.0) * s;
                double r_outer = (hovered ? 148.0 : 132.0) * s;
                double a0 = kStartAngles[idx] + gap_deg;
                double a1 = kStartAngles[idx] + 60.0 - gap_deg;

                double edge_r_in = dist - r_in_eff;
                double edge_r_out = r_outer - dist;
                double edge_a0 = (deg - a0) * (M_PI / 180.0) * dist;
                double edge_a1 = (a1 - deg) * (M_PI / 180.0) * dist;
                double sdf = fmin(fmin(edge_r_in, edge_r_out), fmin(edge_a0, edge_a1));

                uint8_t *p = buf + ((size_t)py * (size_t)W + (size_t)px) * 4u;
                if (sdf < 0.0 && sdf > -12.0 * s) {
                    double sh = clamp01(1.0 + sdf / (12.0 * s));
                    if (hovered) {
                        blend_pixel_straight(p, 110, 175, 255, 0.34 * sh * sh);
                    } else {
                        blend_pixel_straight(p, 0, 0, 0, 0.22 * sh * sh);
                    }
                }

                if (sdf > -1.0) {
                    uint8_t fr, fg, fb, sr, sg, sb;
                    double fa, sa;
                    slice_colors(idx, hovered, &fr, &fg, &fb, &fa, &sr, &sg, &sb, &sa);
                    if (any_hovered && !hovered) fa *= 0.68;
                    double cov = clamp01(sdf + 0.5);
                    if (cov > 0.0) blend_pixel_straight(p, fr, fg, fb, fa * cov);
                    double border = clamp01(1.0 - fabs(sdf) / ((hovered ? 2.2 : 1.0) * s));
                    if (border > 0.0) blend_pixel_straight(p, sr, sg, sb, sa * border);
                }
            }
        }

        // Center circular thumbnail preview (radius 49 logical px inside donut hole, bilinear sampling)
        double thumb_r = 49.0 * s;
        for (int py = (int)(cy - thumb_r - 2); py <= (int)(cy + thumb_r + 2); ++py) {
            if (py < 0 || py >= H) continue;
            for (int px = (int)(cx - thumb_r - 2); px <= (int)(cx + thumb_r + 2); ++px) {
                if (px < 0 || px >= W) continue;
                double dx = (double)px + 0.5 - cx;
                double dy = (double)py + 0.5 - cy;
                double dist = hypot(dx, dy);
                uint8_t *p = buf + ((size_t)py * (size_t)W + (size_t)px) * 4u;
                if (dist <= thumb_r + 1.0) {
                    double cov = clamp01(thumb_r + 0.5 - dist);
                    uint8_t tr = 15, tg = 18, tb = 26;
                    if (g_qa_rgba && g_qa_rgba_w > 0 && g_qa_rgba_h > 0) {
                        double u = clamp01((dx / (thumb_r * 2.0)) + 0.5);
                        double v = clamp01((dy / (thumb_r * 2.0)) + 0.5);
                        double fx = u * (double)(g_qa_rgba_w - 1);
                        double fy = v * (double)(g_qa_rgba_h - 1);
                        int x0 = (int)floor(fx);
                        int y0 = (int)floor(fy);
                        int x1 = (x0 + 1 < g_qa_rgba_w) ? (x0 + 1) : x0;
                        int y1 = (y0 + 1 < g_qa_rgba_h) ? (y0 + 1) : y0;
                        double tx = fx - (double)x0;
                        double ty = fy - (double)y0;
                        const uint8_t *p00 = g_qa_rgba + ((size_t)y0 * (size_t)g_qa_rgba_w + (size_t)x0) * 4u;
                        const uint8_t *p10 = g_qa_rgba + ((size_t)y0 * (size_t)g_qa_rgba_w + (size_t)x1) * 4u;
                        const uint8_t *p01 = g_qa_rgba + ((size_t)y1 * (size_t)g_qa_rgba_w + (size_t)x0) * 4u;
                        const uint8_t *p11 = g_qa_rgba + ((size_t)y1 * (size_t)g_qa_rgba_w + (size_t)x1) * 4u;
                        double rr = (p00[0] * (1.0 - tx) + p10[0] * tx) * (1.0 - ty) + (p01[0] * (1.0 - tx) + p11[0] * tx) * ty;
                        double gg = (p00[1] * (1.0 - tx) + p10[1] * tx) * (1.0 - ty) + (p01[1] * (1.0 - tx) + p11[1] * tx) * ty;
                        double bb = (p00[2] * (1.0 - tx) + p10[2] * tx) * (1.0 - ty) + (p01[2] * (1.0 - tx) + p11[2] * tx) * ty;
                        tr = (uint8_t)(rr + 0.5);
                        tg = (uint8_t)(gg + 0.5);
                        tb = (uint8_t)(bb + 0.5);
                    }
                    if (cov > 0.0) blend_pixel_straight(p, tr, tg, tb, cov);
                    double ring = clamp01(1.0 - fabs(dist - thumb_r) / (1.4 * s));
                    if (ring > 0.0) blend_pixel_straight(p, 255, 255, 255, 0.34 * ring);
                }
            }
        }

        // Labels + keyboard shortcut hints on each slice
        for (int i = 0; i < 6; ++i) {
            bool hovered = (g_qa_hovered == i);
            double mid_rad = (kStartAngles[i] + 30.0) * M_PI / 180.0;
            double label_r = (r_inner + (hovered ? 144.0 : 134.0) * s) * 0.5 + (hovered ? 2.0 * s : 0.0);
            int lx = (int)(cx + cos(mid_rad) * label_r);
            int ly = (int)(cy - sin(mid_rad) * label_r);
            render_text_into_argb(buf, W, H, lx, ly - (int)(7.0 * s), kRadialLabels[i], (int)((hovered ? 14.0 : 13.0) * s), FW_SEMIBOLD, 245, 250, 255, hovered ? 1.0 : 0.92);
            render_text_into_argb(buf, W, H, lx, ly + (int)(10.0 * s), kRadialKeys[i], (int)(11.0 * s), FW_MEDIUM, 199, 219, 250, hovered ? 0.95 : 0.65);
        }

        // Badge pill centered near bottom of donut hole (shows hovered action + shortcut immediately)
        wchar_t hover_badge[64];
        const wchar_t *badge = g_qa_badge[0] ? g_qa_badge : L"Clean";
        uint8_t br = 36, bg = 51, bb = 71, tr = 199, tg = 224, tb = 250;
        if (g_qa_hovered >= 0 && g_qa_hovered < 6) {
            _snwprintf_s(hover_badge, ARRAYSIZE(hover_badge), _TRUNCATE, L"%s  [%s]", kRadialLabels[g_qa_hovered], kRadialKeys[g_qa_hovered]);
            badge = hover_badge;
            if (g_qa_hovered == 5) { br = 128; bg = 30; bb = 42; tr = 255; tg = 215; tb = 220; }
            else if (g_qa_hovered == 0) { br = 32; bg = 82; bb = 168; tr = 225; tg = 240; tb = 255; }
            else { br = 44; bg = 60; bb = 90; tr = 240; tg = 248; tb = 255; }
        } else if (wcsstr(badge, L"Scan") || wcsstr(badge, L"scan")) {
            br = 115; bg = 76; bb = 15; tr = 255; tg = 219; tb = 115;
        } else if (wcsstr(badge, L"Redact") || wcsstr(badge, L"redact") || wcsstr(badge, L"secret") || wcsstr(badge, L"Detected")) {
            br = 20; bg = 89; bb = 51; tr = 148; tg = 245; tb = 184;
        }
        int est_w = (int)wcslen(badge) * 7 + 26;
        if (est_w < 84) est_w = 84;
        if (est_w > 184) est_w = 184;
        double hw = (double)est_w * 0.5 * s;
        draw_rounded_rect_into_argb(buf, W, H, cx - hw, cy + 28.0 * s, cx + hw, cy + 49.0 * s, 10.0 * s, br, bg, bb, 0.95, 255, 255, 255, 0.22, 1.0 * s);
        render_text_into_argb(buf, W, H, (int)cx, (int)(cy + 39.0 * s), badge, (int)(11.0 * s), FW_SEMIBOLD, tr, tg, tb, 1.0);
    } else {
        // Sleek rounded Corner Card (bottom-right of active monitor)
        draw_rounded_rect_into_argb(buf, W, H, 2.0 * s, 2.0 * s, W - 3.0 * s, H - 3.0 * s, 14.0 * s, 18, 21, 30, 0.96, 255, 255, 255, 0.16, 1.0 * s);
        int tx0 = (int)(12.0 * s), ty0 = (int)(12.0 * s), tx1 = W - (int)(12.0 * s), ty1 = H - (int)(72.0 * s);
        double tw = (double)(tx1 - tx0 - 1);
        double th = (double)(ty1 - ty0 - 1);
        for (int py = ty0; py < ty1; ++py) {
            for (int px = tx0; px < tx1; ++px) {
                uint8_t r = 12, g = 14, b = 20;
                if (g_qa_rgba && g_qa_rgba_w > 0 && g_qa_rgba_h > 0) {
                    double u = tw > 0.0 ? clamp01((double)(px - tx0) / tw) : 0.0;
                    double v = th > 0.0 ? clamp01((double)(py - ty0) / th) : 0.0;
                    double fx = u * (double)(g_qa_rgba_w - 1);
                    double fy = v * (double)(g_qa_rgba_h - 1);
                    int x0 = (int)floor(fx);
                    int y0 = (int)floor(fy);
                    int x1 = (x0 + 1 < g_qa_rgba_w) ? (x0 + 1) : x0;
                    int y1 = (y0 + 1 < g_qa_rgba_h) ? (y0 + 1) : y0;
                    double tx = fx - (double)x0;
                    double ty = fy - (double)y0;
                    const uint8_t *p00 = g_qa_rgba + ((size_t)y0 * (size_t)g_qa_rgba_w + (size_t)x0) * 4u;
                    const uint8_t *p10 = g_qa_rgba + ((size_t)y0 * (size_t)g_qa_rgba_w + (size_t)x1) * 4u;
                    const uint8_t *p01 = g_qa_rgba + ((size_t)y1 * (size_t)g_qa_rgba_w + (size_t)x0) * 4u;
                    const uint8_t *p11 = g_qa_rgba + ((size_t)y1 * (size_t)g_qa_rgba_w + (size_t)x1) * 4u;
                    r = (uint8_t)((p00[0] * (1.0 - tx) + p10[0] * tx) * (1.0 - ty) + (p01[0] * (1.0 - tx) + p11[0] * tx) * ty + 0.5);
                    g = (uint8_t)((p00[1] * (1.0 - tx) + p10[1] * tx) * (1.0 - ty) + (p01[1] * (1.0 - tx) + p11[1] * tx) * ty + 0.5);
                    b = (uint8_t)((p00[2] * (1.0 - tx) + p10[2] * tx) * (1.0 - ty) + (p01[2] * (1.0 - tx) + p11[2] * tx) * ty + 0.5);
                }
                blend_pixel_straight(buf + ((size_t)py * (size_t)W + (size_t)px) * 4u, r, g, b, 1.0);
            }
        }
        const wchar_t *badge = g_qa_badge[0] ? g_qa_badge : L"Clean capture";
        render_text_into_argb(buf, W, H, W / 2, H - (int)(54.0 * s), badge, (int)(12.0 * s), FW_MEDIUM, 216, 226, 244, 0.95);
        double pad = 12.0 * s;
        double btn_w = ((double)W - pad * 2.0) / 6.0;
        for (int i = 0; i < 6; ++i) {
            double bx0 = pad + i * btn_w + 2.0 * s;
            double bx1 = bx0 + btn_w - 4.0 * s;
            bool hov = (g_qa_hovered == i);
            uint8_t fr = i == 0 ? 38 : (i == 5 ? 92 : 34);
            uint8_t fg = i == 0 ? 89 : (i == 5 ? 28 : 40);
            uint8_t fb = i == 0 ? 179 : (i == 5 ? 38 : 56);
            if (hov) { fr = (uint8_t)(fr + 28 > 255 ? 255 : fr + 28); fg = (uint8_t)(fg + 28 > 255 ? 255 : fg + 28); fb = (uint8_t)(fb + 28 > 255 ? 255 : fb + 28); }
            draw_rounded_rect_into_argb(buf, W, H, bx0, H - 38.0 * s, bx1, H - 12.0 * s, 6.0 * s, fr, fg, fb, 0.95, 255, 255, 255, hov ? 0.45 : 0.14, 1.0 * s);
            render_text_into_argb(buf, W, H, (int)((bx0 + bx1) * 0.5), H - (int)(30.0 * s), kRadialLabels[i], (int)(11.0 * s), FW_SEMIBOLD, 245, 248, 255, 1.0);
            render_text_into_argb(buf, W, H, (int)((bx0 + bx1) * 0.5), H - (int)(18.5 * s), kRadialKeys[i], (int)(9.0 * s), FW_MEDIUM, 199, 219, 250, hov ? 0.95 : 0.70);
        }
    }

    premultiply_bgra_inplace(buf, (size_t)W * (size_t)H);

    HGDIOBJ old_bmp = SelectObject(mem_dc, hbmp);
    POINT src_pt = {0, 0};
    SIZE sz = {W, H};
    BLENDFUNCTION bf;
    bf.BlendOp = AC_SRC_OVER;
    bf.BlendFlags = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(g_qa_hwnd, screen_dc, NULL, &sz, mem_dc, &src_pt, 0, &bf, ULW_ALPHA);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(hbmp);
    DeleteDC(mem_dc);
    ReleaseDC(NULL, screen_dc);
}

static int card_hit_button(int x, int y) {
    double s = g_qa_scale > 0.0 ? g_qa_scale : 1.0;
    double lx = (double)x / s;
    double ly = (double)y / s;
    if (ly >= QA_CARD_H - 40.0 && ly <= QA_CARD_H - 8.0 && lx >= 12.0 && lx < QA_CARD_W - 12.0) {
        int idx = (int)((lx - 12.0) * 6.0 / (QA_CARD_W - 24.0));
        if (idx < 0) idx = 0;
        if (idx > 5) idx = 5;
        return idx;
    }
    return -1;
}

static LRESULT CALLBACK qa_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_MOUSEMOVE: {
            if (!g_qa_tracking) {
                TRACKMOUSEEVENT tme;
                ZeroMemory(&tme, sizeof(tme));
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                g_qa_tracking = true;
            }
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            int idx = -1;
            if (g_qa_style == 1u) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                idx = radial_hit_sector(x, y, rc.right - rc.left, rc.bottom - rc.top);
            } else {
                idx = card_hit_button(x, y);
            }
            if (idx != g_qa_hovered) {
                g_qa_hovered = idx;
                qa_render_layered();
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            g_qa_tracking = false;
            if (g_qa_hovered != -1) {
                g_qa_hovered = -1;
                qa_render_layered();
            }
            return 0;
        case WM_LBUTTONUP: {
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            if (g_qa_style == 1u) {
                RECT rc;
                GetClientRect(hwnd, &rc);
                int sec = radial_hit_sector(x, y, rc.right - rc.left, rc.bottom - rc.top);
                if (sec >= 0 && sec < 6) spatter_overlay_emit(kRadialActions[sec], g_qa_active_id);
                else spatter_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_active_id);
            } else {
                int col = card_hit_button(x, y);
                if (col >= 0 && col < 6) {
                    spatter_overlay_emit(kRadialActions[col], g_qa_active_id);
                } else {
                    spatter_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_active_id);
                }
            }
            return 0;
        }
        case WM_HOTKEY:
            if (g_qa_listening && wp >= 1 && wp <= QA_KEY_COUNT) {
                spatter_overlay_emit(SPATTER_OV_QA_KEY | kQaCodes[wp - 1], g_qa_active_id);
            }
            return 0;
        case WM_RBUTTONUP:
            spatter_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_active_id);
            return 0;
        case WM_SETCURSOR:
            if (g_qa_hovered >= 0 && g_qa_hovered < 6) {
                SetCursor(LoadCursorW(NULL, IDC_HAND));
                return TRUE;
            }
            SetCursor(LoadCursorW(NULL, IDC_ARROW));
            return TRUE;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void qa_set_bitmap(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    free(g_qa_rgba);
    g_qa_rgba = NULL;
    g_qa_rgba_w = g_qa_rgba_h = 0;
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) return;
    uint64_t px = w * h;
    if (px > (UINT64_MAX / 4u)) return;
    uint64_t needed = px * 4u;
    if (rgba_len < needed) return;
    uint8_t *copy = (uint8_t *)malloc((size_t)needed);
    if (!copy) return;
    memcpy(copy, rgba_ptr, (size_t)needed);
    g_qa_rgba = copy;
    g_qa_rgba_w = (int)w;
    g_qa_rgba_h = (int)h;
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
    g_qa_hovered = -1;
    qa_set_listening(false);
    g_qa_inside = false;
    qa_set_bitmap(rgba_ptr, rgba_len, w, h);
    qa_set_badge(badge_ptr, badge_len);

    POINT cursor;
    GetCursorPos(&cursor);
    g_qa_open_pt = cursor;
    g_qa_scale = spatter_win_dpi_scale_for_point(cursor);

    int lw = (g_qa_style == 1u) ? QA_RADIAL_SIZE : QA_CARD_W;
    int lh = (g_qa_style == 1u) ? QA_RADIAL_SIZE : QA_CARD_H;
    int win_w = (int)((double)lw * g_qa_scale + 0.5);
    int win_h = (int)((double)lh * g_qa_scale + 0.5);

    HMONITOR hmon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &mi.rcWork, 0);
    }

    int pos_x, pos_y;
    if (g_qa_style == 1u) {
        pos_x = cursor.x - win_w / 2;
        pos_y = cursor.y - win_h / 2;
        if (pos_x < mi.rcWork.left + 8) pos_x = mi.rcWork.left + 8;
        if (pos_y < mi.rcWork.top + 8) pos_y = mi.rcWork.top + 8;
        if (pos_x + win_w > mi.rcWork.right - 8) pos_x = mi.rcWork.right - win_w - 8;
        if (pos_y + win_h > mi.rcWork.bottom - 8) pos_y = mi.rcWork.bottom - win_h - 8;
    } else {
        int margin = (int)(20.0 * g_qa_scale + 0.5);
        pos_x = mi.rcWork.right - win_w - margin;
        pos_y = mi.rcWork.bottom - win_h - margin;
    }

    if (!g_qa_hwnd) {
        g_qa_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
            L"SpatterShotQuickAccess", L"Quick Access",
            WS_POPUP, pos_x, pos_y, win_w, win_h,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    } else {
        SetWindowPos(g_qa_hwnd, HWND_TOPMOST, pos_x, pos_y, win_w, win_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    if (g_qa_hwnd) {
        spatter_apply_privacy_shield(g_qa_hwnd, privacy_shield);
        qa_render_layered();
        ShowWindow(g_qa_hwnd, SW_SHOWNOACTIVATE);
    }
    uint64_t id = g_qa_seq++;
    g_qa_active_id = id;
    return id;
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
    if (g_qa_hwnd) qa_render_layered();
    return g_qa_active_id;
}

void spatter_qa_close(void) {
    if (g_qa_hwnd) {
        qa_set_listening(false);
        DestroyWindow(g_qa_hwnd);
        g_qa_hwnd = NULL;
    }
    g_qa_tracking = false;
    g_qa_hovered = -1;
    free(g_qa_rgba);
    g_qa_rgba = NULL;
    g_qa_rgba_w = g_qa_rgba_h = 0;
}

void spatter_qa_set_privacy(uint32_t privacy_shield) {
    g_qa_privacy = privacy_shield;
    if (g_qa_hwnd) spatter_apply_privacy_shield(g_qa_hwnd, privacy_shield);
}

void spatter_qa_set_style(uint32_t style) {
    g_qa_style = (style == 0u) ? 0u : 1u;
    g_qa_hovered = -1;
    if (g_qa_hwnd) {
        RECT cur;
        GetWindowRect(g_qa_hwnd, &cur);
        POINT center = { (cur.left + cur.right) / 2, (cur.top + cur.bottom) / 2 };
        g_qa_scale = spatter_win_dpi_scale_for_point(center);

        int lw = (g_qa_style == 1u) ? QA_RADIAL_SIZE : QA_CARD_W;
        int lh = (g_qa_style == 1u) ? QA_RADIAL_SIZE : QA_CARD_H;
        int win_w = (int)((double)lw * g_qa_scale + 0.5);
        int win_h = (int)((double)lh * g_qa_scale + 0.5);

        HMONITOR hmon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi;
        ZeroMemory(&mi, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(hmon, &mi)) {
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &mi.rcWork, 0);
        }
        int pos_x, pos_y;
        if (g_qa_style == 1u) {
            pos_x = center.x - win_w / 2;
            pos_y = center.y - win_h / 2;
            if (pos_x < mi.rcWork.left + 8) pos_x = mi.rcWork.left + 8;
            if (pos_y < mi.rcWork.top + 8) pos_y = mi.rcWork.top + 8;
            if (pos_x + win_w > mi.rcWork.right - 8) pos_x = mi.rcWork.right - win_w - 8;
            if (pos_y + win_h > mi.rcWork.bottom - 8) pos_y = mi.rcWork.bottom - win_h - 8;
        } else {
            int margin = (int)(20.0 * g_qa_scale + 0.5);
            pos_x = mi.rcWork.right - win_w - margin;
            pos_y = mi.rcWork.bottom - win_h - margin;
        }
        SetWindowPos(g_qa_hwnd, NULL, pos_x, pos_y, win_w, win_h, SWP_NOZORDER | SWP_NOACTIVATE);
        qa_render_layered();
    }
}
