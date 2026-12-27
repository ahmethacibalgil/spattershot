#include "windows_bridge_internal.h"
#include <objbase.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

SRWLOCK g_win_buf_lock = SRWLOCK_INIT;

static uint8_t *g_dec_buf = NULL;
static uint64_t g_dec_len = 0;
static uint64_t g_dec_w = 0;
static uint64_t g_dec_h = 0;

static uint8_t *g_jpg_buf = NULL;
static uint64_t g_jpg_len = 0;

void spatter_ensure_com_initialized(void) {
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    (void)hr;
}

wchar_t *spatter_utf8_to_wide(const uint8_t *utf8_ptr, uint64_t utf8_len) {
    if (!utf8_ptr || utf8_len == 0) {
        wchar_t *empty = (wchar_t *)calloc(1, sizeof(wchar_t));
        return empty;
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, (const char *)utf8_ptr, (int)utf8_len, NULL, 0);
    if (needed <= 0) return NULL;
    wchar_t *wbuf = (wchar_t *)calloc((size_t)needed + 1, sizeof(wchar_t));
    if (!wbuf) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)utf8_ptr, (int)utf8_len, wbuf, needed);
    wbuf[needed] = L'\0';
    return wbuf;
}

char *spatter_wide_to_utf8(const wchar_t *wstr, uint64_t *out_len) {
    if (out_len) *out_len = 0;
    if (!wstr || wstr[0] == L'\0') {
        char *empty = (char *)calloc(1, 1);
        return empty;
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, NULL, 0, NULL, NULL);
    if (needed <= 1) return NULL;
    char *buf = (char *)calloc((size_t)needed, 1);
    if (!buf) return NULL;
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, buf, needed, NULL, NULL);
    if (out_len) *out_len = (uint64_t)(needed - 1);
    return buf;
}

double spatter_win_dpi_scale_for_point(POINT pt) {
    HMODULE shcore = GetModuleHandleW(L"shcore.dll");
    if (!shcore) shcore = LoadLibraryW(L"shcore.dll");
    HMONITOR hmon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    if (hmon && shcore) {
        typedef HRESULT (WINAPI *GetDpiForMonFn)(HMONITOR, int, UINT *, UINT *);
        GetDpiForMonFn fn = (GetDpiForMonFn)(void *)GetProcAddress(shcore, "GetDpiForMonitor");
        UINT dx = 96, dy = 96;
        if (fn && SUCCEEDED(fn(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            double s = (double)dx / 96.0;
            if (s < 1.0) s = 1.0;
            if (s > 4.0) s = 4.0;
            return s;
        }
    }
    HDC hdc = GetDC(NULL);
    UINT dpi = hdc ? (UINT)GetDeviceCaps(hdc, LOGPIXELSX) : 96u;
    if (hdc) ReleaseDC(NULL, hdc);
    double s = dpi > 0 ? ((double)dpi / 96.0) : 1.0;
    if (s < 1.0) s = 1.0;
    if (s > 4.0) s = 4.0;
    return s;
}

double spatter_win_dpi_scale_for_hwnd(HWND hwnd) {
    if (hwnd) {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32) {
            typedef UINT (WINAPI *GetDpiForWinFn)(HWND);
            GetDpiForWinFn fn = (GetDpiForWinFn)(void *)GetProcAddress(user32, "GetDpiForWindow");
            if (fn) {
                UINT dpi = fn(hwnd);
                if (dpi > 0) {
                    double s = (double)dpi / 96.0;
                    if (s < 1.0) s = 1.0;
                    if (s > 4.0) s = 4.0;
                    return s;
                }
            }
        }
        RECT rc;
        if (GetWindowRect(hwnd, &rc)) {
            POINT pt = { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
            return spatter_win_dpi_scale_for_point(pt);
        }
    }
    POINT pt = {0, 0};
    GetCursorPos(&pt);
    return spatter_win_dpi_scale_for_point(pt);
}

HBITMAP spatter_rgba_to_dib(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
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

    uint8_t *dst = (uint8_t *)bits;
    uint64_t count = w * h;
    for (uint64_t i = 0; i < count; ++i) {
        const uint8_t *s = rgba_ptr + i * 4u;
        uint8_t *d = dst + i * 4u;
        uint32_t a = s[3];
        // Premultiplied BGRA for UpdateLayeredWindow / AlphaBlend
        d[0] = (uint8_t)((s[2] * a + 127u) / 255u);
        d[1] = (uint8_t)((s[1] * a + 127u) / 255u);
        d[2] = (uint8_t)((s[0] * a + 127u) / 255u);
        d[3] = (uint8_t)a;
    }
    return hbmp;
}

uint64_t spatter_win_decode_png_local(const uint8_t *data_ptr, uint64_t data_len, uint8_t **out_rgba, uint64_t *out_w, uint64_t *out_h) {
    if (out_rgba) *out_rgba = NULL;
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!data_ptr || data_len == 0 || data_len > 256ull * 1024ull * 1024ull || !out_rgba) return 0;

    spatter_ensure_com_initialized();

    IStream *stream = SHCreateMemStream(data_ptr, (UINT)data_len);
    if (!stream) return 0;

    IWICImagingFactory *factory = NULL;
    HRESULT hr = CoCreateInstance(
        &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory
    );
    if (FAILED(hr) || !factory) {
        stream->lpVtbl->Release(stream);
        return 0;
    }

    IWICBitmapDecoder *decoder = NULL;
    hr = factory->lpVtbl->CreateDecoderFromStream(
        factory, stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder
    );
    if (FAILED(hr) || !decoder) {
        factory->lpVtbl->Release(factory);
        stream->lpVtbl->Release(stream);
        return 0;
    }

    IWICBitmapFrameDecode *frame = NULL;
    hr = decoder->lpVtbl->GetFrame(decoder, 0, &frame);
    if (FAILED(hr) || !frame) {
        decoder->lpVtbl->Release(decoder);
        factory->lpVtbl->Release(factory);
        stream->lpVtbl->Release(stream);
        return 0;
    }

    IWICFormatConverter *conv = NULL;
    hr = factory->lpVtbl->CreateFormatConverter(factory, &conv);
    if (SUCCEEDED(hr) && conv) {
        hr = conv->lpVtbl->Initialize(
            conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom
        );
    }

    UINT w = 0, h = 0;
    if (SUCCEEDED(hr) && conv) {
        hr = conv->lpVtbl->GetSize(conv, &w, &h);
    }

    uint64_t total_out = 0;
    if (SUCCEEDED(hr) && w > 0 && h > 0 && w <= 16384u && h <= 16384u) {
        uint64_t stride = (uint64_t)w * 4u;
        uint64_t total = stride * (uint64_t)h;
        uint8_t *buf = (uint8_t *)malloc((size_t)total);
        if (buf) {
            hr = conv->lpVtbl->CopyPixels(conv, NULL, (UINT)stride, (UINT)total, buf);
            if (SUCCEEDED(hr)) {
                *out_rgba = buf;
                if (out_w) *out_w = w;
                if (out_h) *out_h = h;
                total_out = total;
            } else {
                free(buf);
            }
        }
    }

    if (conv) conv->lpVtbl->Release(conv);
    frame->lpVtbl->Release(frame);
    decoder->lpVtbl->Release(decoder);
    factory->lpVtbl->Release(factory);
    stream->lpVtbl->Release(stream);
    return total_out;
}

uint64_t spatter_decode_begin(const uint8_t *data_ptr, uint64_t data_len) {
    spatter_decode_free();
    uint8_t *buf = NULL;
    uint64_t w = 0, h = 0;
    uint64_t total = spatter_win_decode_png_local(data_ptr, data_len, &buf, &w, &h);
    if (total == 0 || !buf) return 0;
    AcquireSRWLockExclusive(&g_win_buf_lock);
    g_dec_buf = buf;
    g_dec_len = total;
    g_dec_w = w;
    g_dec_h = h;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
    return total;
}

uint64_t spatter_decode_w(void) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t w = g_dec_w;
    ReleaseSRWLockShared(&g_win_buf_lock);
    return w;
}

uint64_t spatter_decode_h(void) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t h = g_dec_h;
    ReleaseSRWLockShared(&g_win_buf_lock);
    return h;
}

uint64_t spatter_decode_copy(uint8_t *out_ptr, uint64_t out_len) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t copied = 0;
    if (out_ptr && g_dec_buf && out_len >= g_dec_len) {
        memcpy(out_ptr, g_dec_buf, (size_t)g_dec_len);
        copied = g_dec_len;
    }
    ReleaseSRWLockShared(&g_win_buf_lock);
    return copied;
}

void spatter_decode_free(void) {
    AcquireSRWLockExclusive(&g_win_buf_lock);
    if (g_dec_buf) {
        free(g_dec_buf);
        g_dec_buf = NULL;
    }
    g_dec_len = 0;
    g_dec_w = 0;
    g_dec_h = 0;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
}

static bool checked_rgba_bytes(uint64_t w, uint64_t h, uint64_t *out_bytes) {
    if (w == 0 || h == 0 || w > 16384u || h > 16384u) return false;
    uint64_t px = w * h;
    if (px > (UINT64_MAX / 4u)) return false;
    if (out_bytes) *out_bytes = px * 4u;
    return true;
}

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
    uint64_t src_need = 0, dst_need = 0;
    if (!src_ptr || !dst_ptr || !checked_rgba_bytes(src_w, src_h, &src_need) || !checked_rgba_bytes(dst_w, dst_h, &dst_need)) return 0;
    if (crop_w == 0 || crop_h == 0) return 0;
    if (crop_x > src_w || crop_y > src_h || crop_w > src_w - crop_x || crop_h > src_h - crop_y) return 0;
    if (src_len < src_need || dst_len < dst_need) return 0;

    // High-quality bilinear resampling in straight RGBA8 (no external deps, deterministic).
    for (uint64_t dy = 0; dy < dst_h; ++dy) {
        double sy = (double)crop_y + ((double)dy + 0.5) * (double)crop_h / (double)dst_h - 0.5;
        if (sy < (double)crop_y) sy = (double)crop_y;
        if (sy > (double)(crop_y + crop_h - 1u)) sy = (double)(crop_y + crop_h - 1u);
        uint64_t y0 = (uint64_t)floor(sy);
        uint64_t y1 = (y0 + 1u < crop_y + crop_h) ? (y0 + 1u) : y0;
        double fy = sy - (double)y0;

        for (uint64_t dx = 0; dx < dst_w; ++dx) {
            double sx = (double)crop_x + ((double)dx + 0.5) * (double)crop_w / (double)dst_w - 0.5;
            if (sx < (double)crop_x) sx = (double)crop_x;
            if (sx > (double)(crop_x + crop_w - 1u)) sx = (double)(crop_x + crop_w - 1u);
            uint64_t x0 = (uint64_t)floor(sx);
            uint64_t x1 = (x0 + 1u < crop_x + crop_w) ? (x0 + 1u) : x0;
            double fx = sx - (double)x0;

            const uint8_t *p00 = src_ptr + (y0 * src_w + x0) * 4u;
            const uint8_t *p10 = src_ptr + (y0 * src_w + x1) * 4u;
            const uint8_t *p01 = src_ptr + (y1 * src_w + x0) * 4u;
            const uint8_t *p11 = src_ptr + (y1 * src_w + x1) * 4u;
            uint8_t *out = dst_ptr + (dy * dst_w + dx) * 4u;

            for (int c = 0; c < 4; ++c) {
                double top = p00[c] * (1.0 - fx) + p10[c] * fx;
                double bot = p01[c] * (1.0 - fx) + p11[c] * fx;
                double val = top * (1.0 - fy) + bot * fy;
                int iv = (int)(val + 0.5);
                if (iv < 0) iv = 0;
                if (iv > 255) iv = 255;
                out[c] = (uint8_t)iv;
            }
        }
    }
    return dst_w * dst_h * 4u;
}

static uint32_t measure_text_internal(const wchar_t *wtext, uint32_t font_px, uint32_t with_bg, uint32_t *out_w, uint32_t *out_h) {
    uint32_t px = font_px < 8u ? 8u : (font_px > 256u ? 256u : font_px);
    HDC hdc = CreateCompatibleDC(NULL);
    if (!hdc) {
        if (out_w) *out_w = 0;
        if (out_h) *out_h = 0;
        return 0;
    }

    HFONT font = CreateFontW(
        -(int)px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    HGDIOBJ old_font = font ? SelectObject(hdc, font) : NULL;

    RECT rc = {0, 0, 0, 0};
    if (wtext && wtext[0] != L'\0') {
        DrawTextW(hdc, wtext, -1, &rc, DT_CALCRECT | DT_NOPREFIX | DT_LEFT | DT_TOP | DT_NOCLIP);
    }

    if (old_font) SelectObject(hdc, old_font);
    if (font) DeleteObject(font);
    DeleteDC(hdc);

    int pad_x = with_bg ? (int)(px * 0.45) : 4;
    int pad_y = with_bg ? (int)(px * 0.25) : 4;
    uint32_t w = (uint32_t)((rc.right - rc.left) + pad_x * 2);
    uint32_t h = (uint32_t)((rc.bottom - rc.top) + pad_y * 2);
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return 1u;
}

uint64_t spatter_measure_text_px(const uint8_t *text_ptr, uint64_t text_len, uint32_t font_px, uint32_t with_bg) {
    wchar_t *wtext = spatter_utf8_to_wide(text_ptr, text_len);
    if (!wtext) return 0;
    uint32_t w = 0, h = 0;
    measure_text_internal(wtext, font_px, with_bg, &w, &h);
    free(wtext);
    return ((uint64_t)w << 32) | (uint64_t)h;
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
    uint64_t need = 0;
    if (!rgba_ptr || !checked_rgba_bytes(w, h, &need) || rgba_len < need) return 0;
    if (!text_ptr || text_len == 0) return 1u;
    wchar_t *wtext = spatter_utf8_to_wide(text_ptr, text_len);
    if (!wtext) return 0;
    if (wtext[0] == L'\0') {
        free(wtext);
        return 1u;
    }

    uint32_t tw = 0, th = 0;
    measure_text_internal(wtext, font_px, with_bg, &tw, &th);
    if (tw == 0 || th == 0 || tw > 8192u || th > 8192u) {
        free(wtext);
        return 0;
    }

    uint32_t px = font_px < 8u ? 8u : (font_px > 256u ? 256u : font_px);
    int pad_x = with_bg ? (int)(px * 0.45) : 4;
    int pad_y = with_bg ? (int)(px * 0.25) : 4;

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = (LONG)tw;
    bmi.bmiHeader.biHeight = -(LONG)th;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC hdc = CreateCompatibleDC(NULL);
    HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hdc || !hbmp || !bits) {
        if (hbmp) DeleteObject(hbmp);
        if (hdc) DeleteDC(hdc);
        free(wtext);
        return 0;
    }

    HGDIOBJ old_bmp = SelectObject(hdc, hbmp);
    memset(bits, 0, (size_t)tw * (size_t)th * 4u);

    HFONT font = CreateFontW(
        -(int)px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    HGDIOBJ old_font = font ? SelectObject(hdc, font) : NULL;
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT trc = {pad_x, pad_y, (LONG)tw, (LONG)th};
    DrawTextW(hdc, wtext, -1, &trc, DT_NOPREFIX | DT_LEFT | DT_TOP | DT_NOCLIP);

    // Optional rounded dark background pill
    if (with_bg) {
        double rad = fmin(8.0, fmin((double)tw, (double)th) * 0.35);
        double hwf = (double)tw * 0.5;
        double hhf = (double)th * 0.5;
        for (int32_t py = 0; py < (int32_t)th; ++py) {
            int32_t dy = y + py;
            if (dy < 0 || dy >= (int32_t)h) continue;
            for (int32_t pxx = 0; pxx < (int32_t)tw; ++pxx) {
                int32_t dx = x + pxx;
                if (dx < 0 || dx >= (int32_t)w) continue;
                double qx = fabs((double)pxx + 0.5 - hwf) - (hwf - rad);
                double qy = fabs((double)py + 0.5 - hhf) - (hhf - rad);
                double d = hypot(qx > 0.0 ? qx : 0.0, qy > 0.0 ? qy : 0.0) + (fmax(qx, qy) < 0.0 ? fmax(qx, qy) : 0.0) - rad;
                if (d > 0.5) continue;
                double cov = d < -0.5 ? 1.0 : (0.5 - d);
                double a = 0.82 * cov;
                uint8_t *dst = rgba_ptr + ((uint64_t)dy * w + (uint64_t)dx) * 4u;
                double da = (double)dst[3] / 255.0;
                double oa = a + da * (1.0 - a);
                if (oa > 0.0001) {
                    dst[0] = (uint8_t)((16.0 * a + (double)dst[0] * da * (1.0 - a)) / oa);
                    dst[1] = (uint8_t)((18.0 * a + (double)dst[1] * da * (1.0 - a)) / oa);
                    dst[2] = (uint8_t)((24.0 * a + (double)dst[2] * da * (1.0 - a)) / oa);
                    dst[3] = (uint8_t)(oa * 255.0 + 0.5);
                }
            }
        }
    }

    const uint8_t *mask = (const uint8_t *)bits;
    for (int32_t py = 0; py < (int32_t)th; ++py) {
        int32_t dy = y + py;
        if (dy < 0 || dy >= (int32_t)h) continue;
        for (int32_t pxx = 0; pxx < (int32_t)tw; ++pxx) {
            int32_t dx = x + pxx;
            if (dx < 0 || dx >= (int32_t)w) continue;
            const uint8_t *m = mask + ((uint64_t)py * tw + (uint64_t)pxx) * 4u;
            uint32_t lum = (m[0] + m[1] + m[2]) / 3u;
            if (lum == 0) continue;
            double a = (double)lum / 255.0;
            uint8_t *dst = rgba_ptr + ((uint64_t)dy * w + (uint64_t)dx) * 4u;
            double da = (double)dst[3] / 255.0;
            double oa = a + da * (1.0 - a);
            if (oa > 0.0001) {
                dst[0] = (uint8_t)(((double)r * a + (double)dst[0] * da * (1.0 - a)) / oa);
                dst[1] = (uint8_t)(((double)g * a + (double)dst[1] * da * (1.0 - a)) / oa);
                dst[2] = (uint8_t)(((double)b * a + (double)dst[2] * da * (1.0 - a)) / oa);
                dst[3] = (uint8_t)(oa * 255.0 + 0.5);
            }
        }
    }

    if (old_font) SelectObject(hdc, old_font);
    if (font) DeleteObject(font);
    SelectObject(hdc, old_bmp);
    DeleteObject(hbmp);
    DeleteDC(hdc);
    free(wtext);
    return 1u;
}

uint64_t spatter_encode_jpeg_begin(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t quality_pct) {
    spatter_encode_jpeg_free();
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) return 0;
    if (rgba_len < w * h * 4u) return 0;

    spatter_ensure_com_initialized();

    double q = (double)(quality_pct > 100u ? 100u : (quality_pct < 10u ? 10u : quality_pct)) / 100.0;

    IWICImagingFactory *factory = NULL;
    HRESULT hr = CoCreateInstance(
        &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory
    );
    if (FAILED(hr) || !factory) return 0;

    IStream *stream = SHCreateMemStream(NULL, 0);
    if (!stream) {
        factory->lpVtbl->Release(factory);
        return 0;
    }

    IWICBitmapEncoder *encoder = NULL;
    hr = factory->lpVtbl->CreateEncoder(factory, &GUID_ContainerFormatJpeg, NULL, &encoder);
    if (SUCCEEDED(hr) && encoder) {
        hr = encoder->lpVtbl->Initialize(encoder, stream, WICBitmapEncoderNoCache);
    }

    IWICBitmapFrameEncode *frame = NULL;
    IPropertyBag2 *props = NULL;
    if (SUCCEEDED(hr) && encoder) {
        hr = encoder->lpVtbl->CreateNewFrame(encoder, &frame, &props);
    }

    if (SUCCEEDED(hr) && props) {
        PROPBAG2 opt;
        ZeroMemory(&opt, sizeof(opt));
        opt.pstrName = L"ImageQuality";
        VARIANT val;
        VariantInit(&val);
        val.vt = VT_R4;
        val.fltVal = (FLOAT)q;
        props->lpVtbl->Write(props, 1, &opt, &val);
        VariantClear(&val);
    }

    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->Initialize(frame, props);
    }
    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->SetSize(frame, (UINT)w, (UINT)h);
    }
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->SetPixelFormat(frame, &pf);
        if (SUCCEEDED(hr) && !IsEqualGUID(&pf, &GUID_WICPixelFormat24bppBGR)) {
            hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
        }
    }

    uint64_t bgr_stride = w * 3u;
    uint8_t *bgr = NULL;
    if (SUCCEEDED(hr)) {
        bgr = (uint8_t *)malloc((size_t)(bgr_stride * h));
        if (!bgr) hr = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(hr) && bgr) {
        uint64_t count = w * h;
        for (uint64_t i = 0; i < count; ++i) {
            const uint8_t *s = rgba_ptr + i * 4u;
            uint32_t r = s[0], g = s[1], b = s[2], a = s[3];
            if (a < 255u) {
                r = (r * a + 255u * (255u - a) + 127u) / 255u;
                g = (g * a + 255u * (255u - a) + 127u) / 255u;
                b = (b * a + 255u * (255u - a) + 127u) / 255u;
            }
            uint8_t *d = bgr + i * 3u;
            d[0] = (uint8_t)b;
            d[1] = (uint8_t)g;
            d[2] = (uint8_t)r;
        }
        hr = frame->lpVtbl->WritePixels(frame, (UINT)h, (UINT)bgr_stride, (UINT)(bgr_stride * h), bgr);
    }
    free(bgr);

    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->Commit(frame);
    }
    if (SUCCEEDED(hr) && encoder) {
        hr = encoder->lpVtbl->Commit(encoder);
    }

    uint64_t out_len = 0;
    if (SUCCEEDED(hr)) {
        STATSTG st;
        ZeroMemory(&st, sizeof(st));
        if (SUCCEEDED(stream->lpVtbl->Stat(stream, &st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0) {
            uint64_t sz = (uint64_t)st.cbSize.QuadPart;
            LARGE_INTEGER zero;
            zero.QuadPart = 0;
            stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, NULL);
            uint8_t *buf = (uint8_t *)malloc((size_t)sz);
            if (buf) {
                ULONG read_bytes = 0;
                if (SUCCEEDED(stream->lpVtbl->Read(stream, buf, (ULONG)sz, &read_bytes)) && read_bytes == (ULONG)sz) {
                    AcquireSRWLockExclusive(&g_win_buf_lock);
                    g_jpg_buf = buf;
                    g_jpg_len = sz;
                    ReleaseSRWLockExclusive(&g_win_buf_lock);
                    out_len = sz;
                } else {
                    free(buf);
                }
            }
        }
    }

    if (props) props->lpVtbl->Release(props);
    if (frame) frame->lpVtbl->Release(frame);
    if (encoder) encoder->lpVtbl->Release(encoder);
    stream->lpVtbl->Release(stream);
    factory->lpVtbl->Release(factory);
    return out_len;
}

uint64_t spatter_encode_jpeg_len(void) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t len = g_jpg_len;
    ReleaseSRWLockShared(&g_win_buf_lock);
    return len;
}

uint64_t spatter_encode_jpeg_copy(uint8_t *out_ptr, uint64_t out_len) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t copied = 0;
    if (out_ptr && g_jpg_buf && out_len >= g_jpg_len) {
        memcpy(out_ptr, g_jpg_buf, (size_t)g_jpg_len);
        copied = g_jpg_len;
    }
    ReleaseSRWLockShared(&g_win_buf_lock);
    return copied;
}

void spatter_encode_jpeg_free(void) {
    AcquireSRWLockExclusive(&g_win_buf_lock);
    if (g_jpg_buf) {
        free(g_jpg_buf);
        g_jpg_buf = NULL;
    }
    g_jpg_len = 0;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
}

uint64_t spatter_win_encode_rgba_to_png_local(const uint8_t *rgba_ptr, uint64_t w, uint64_t h, uint8_t **out_png) {
    if (out_png) *out_png = NULL;
    uint64_t rgba_need = 0;
    if (!rgba_ptr || !out_png || !checked_rgba_bytes(w, h, &rgba_need)) return 0;

    spatter_ensure_com_initialized();

    IWICImagingFactory *factory = NULL;
    HRESULT hr = CoCreateInstance(
        &CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
        &IID_IWICImagingFactory, (void **)&factory
    );
    if (FAILED(hr) || !factory) return 0;

    IStream *stream = SHCreateMemStream(NULL, 0);
    if (!stream) {
        factory->lpVtbl->Release(factory);
        return 0;
    }

    IWICBitmapEncoder *encoder = NULL;
    hr = factory->lpVtbl->CreateEncoder(factory, &GUID_ContainerFormatPng, NULL, &encoder);
    if (SUCCEEDED(hr) && encoder) {
        hr = encoder->lpVtbl->Initialize(encoder, stream, WICBitmapEncoderNoCache);
    }

    IWICBitmapFrameEncode *frame = NULL;
    if (SUCCEEDED(hr) && encoder) {
        hr = encoder->lpVtbl->CreateNewFrame(encoder, &frame, NULL);
    }
    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->Initialize(frame, NULL);
    }
    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->SetSize(frame, (UINT)w, (UINT)h);
    }

    // PNG encoder natively accepts 32bppBGRA on Windows.
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr) && frame) {
        hr = frame->lpVtbl->SetPixelFormat(frame, &pf);
        if (SUCCEEDED(hr) && !IsEqualGUID(&pf, &GUID_WICPixelFormat32bppBGRA)) {
            hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
        }
    }

    uint8_t *bgra = NULL;
    if (SUCCEEDED(hr)) {
        bgra = (uint8_t *)malloc((size_t)rgba_need);
        if (!bgra) hr = E_OUTOFMEMORY;
    }
    if (SUCCEEDED(hr) && bgra) {
        uint64_t count = w * h;
        for (uint64_t i = 0; i < count; ++i) {
            const uint8_t *s = rgba_ptr + i * 4u;
            uint8_t *d = bgra + i * 4u;
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
            d[3] = s[3];
        }
        hr = frame->lpVtbl->WritePixels(frame, (UINT)h, (UINT)(w * 4u), (UINT)rgba_need, bgra);
    }
    free(bgra);

    if (SUCCEEDED(hr) && frame) hr = frame->lpVtbl->Commit(frame);
    if (SUCCEEDED(hr) && encoder) hr = encoder->lpVtbl->Commit(encoder);

    uint64_t out_len = 0;
    if (SUCCEEDED(hr)) {
        STATSTG st;
        ZeroMemory(&st, sizeof(st));
        if (SUCCEEDED(stream->lpVtbl->Stat(stream, &st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0) {
            uint64_t sz = (uint64_t)st.cbSize.QuadPart;
            LARGE_INTEGER zero;
            zero.QuadPart = 0;
            stream->lpVtbl->Seek(stream, zero, STREAM_SEEK_SET, NULL);
            uint8_t *buf = (uint8_t *)malloc((size_t)sz);
            if (buf) {
                ULONG read_bytes = 0;
                if (SUCCEEDED(stream->lpVtbl->Read(stream, buf, (ULONG)sz, &read_bytes)) && read_bytes == (ULONG)sz) {
                    *out_png = buf;
                    out_len = sz;
                } else {
                    free(buf);
                }
            }
        }
    }

    if (frame) frame->lpVtbl->Release(frame);
    if (encoder) encoder->lpVtbl->Release(encoder);
    stream->lpVtbl->Release(stream);
    factory->lpVtbl->Release(factory);
    return out_len;
}
