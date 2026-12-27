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

void spatter_unpremultiply_rgba8_inplace(uint8_t *buf, uint64_t pixel_count) {
    if (!buf) return;
    for (uint64_t i = 0; i < pixel_count; ++i) {
        uint8_t *p = buf + i * 4u;
        uint8_t a = p[3];
        if (a == 0) {
            p[0] = p[1] = p[2] = 0;
        } else if (a < 255) {
            uint32_t r = ((uint32_t)p[0] * 255u + (a / 2u)) / a;
            uint32_t g = ((uint32_t)p[1] * 255u + (a / 2u)) / a;
            uint32_t b = ((uint32_t)p[2] * 255u + (a / 2u)) / a;
            p[0] = (uint8_t)(r > 255u ? 255u : r);
            p[1] = (uint8_t)(g > 255u ? 255u : g);
            p[2] = (uint8_t)(b > 255u ? 255u : b);
        }
    }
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

uint64_t spatter_decode_begin(const uint8_t *data_ptr, uint64_t data_len) {
    spatter_decode_free();
    if (!data_ptr || data_len == 0 || data_len > 256ull * 1024ull * 1024ull) return 0;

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

    uint64_t out_len = 0;
    if (SUCCEEDED(hr) && w > 0 && h > 0 && w <= 16384u && h <= 16384u) {
        uint64_t stride = (uint64_t)w * 4u;
        uint64_t total = stride * (uint64_t)h;
        uint8_t *buf = (uint8_t *)malloc((size_t)total);
        if (buf) {
            hr = conv->lpVtbl->CopyPixels(conv, NULL, (UINT)stride, (UINT)total, buf);
            if (SUCCEEDED(hr)) {
                AcquireSRWLockExclusive(&g_win_buf_lock);
                g_dec_buf = buf;
                g_dec_len = total;
                g_dec_w = w;
                g_dec_h = h;
                ReleaseSRWLockExclusive(&g_win_buf_lock);
                out_len = total;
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
    return out_len;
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
    if (!src_ptr || !dst_ptr || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) return 0;
    if (crop_w == 0 || crop_h == 0) return 0;
    if (crop_x + crop_w > src_w || crop_y + crop_h > src_h) return 0;
    if (src_len < src_w * src_h * 4u || dst_len < dst_w * dst_h * 4u) return 0;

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
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
    );
    HGDIOBJ old_font = font ? SelectObject(hdc, font) : NULL;

    RECT rc = {0, 0, 0, 0};
    if (wtext && wtext[0] != L'\0') {
        DrawTextW(hdc, wtext, -1, &rc, DT_CALCRECT | DT_NOPREFIX | DT_LEFT | DT_TOP);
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
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4u) return 0;
    if (!text_ptr || text_len == 0) return 1u;
    wchar_t *wtext = spatter_utf8_to_wide(text_ptr, text_len);
    if (!wtext) return 0;
    if (wtext[0] == L'\0') {
        free(wtext);
        return 1u;
    }

    uint32_t tw = 0, th = 0;
    measure_text_internal(wtext, font_px, with_bg, &tw, &th);
    if (tw == 0 || th == 0) {
        free(wtext);
        return 0;
    }

    uint32_t px = font_px < 8u ? 8u : (font_px > 256u ? 256u : font_px);
    int pad_x = with_bg ? (int)(px * 0.45) : 4;
    int pad_y = with_bg ? (int)(px * 0.25) : 4;

    // Render white glyph mask onto a black 32-bit DIB and composite cleanly into RGBA8.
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
    DrawTextW(hdc, wtext, -1, &trc, DT_NOPREFIX | DT_LEFT | DT_TOP);

    // Optional rounded dark background pill
    if (with_bg) {
        for (int32_t py = 0; py < (int32_t)th; ++py) {
            int32_t dy = y + py;
            if (dy < 0 || dy >= (int32_t)h) continue;
            for (int32_t pxx = 0; pxx < (int32_t)tw; ++pxx) {
                int32_t dx = x + pxx;
                if (dx < 0 || dx >= (int32_t)w) continue;
                uint8_t *dst = rgba_ptr + ((uint64_t)dy * w + (uint64_t)dx) * 4u;
                double a = 0.82;
                dst[0] = (uint8_t)(16.0 * a + dst[0] * (1.0 - a));
                dst[1] = (uint8_t)(18.0 * a + dst[1] * (1.0 - a));
                dst[2] = (uint8_t)(24.0 * a + dst[2] * (1.0 - a));
                dst[3] = 255u;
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
            dst[0] = (uint8_t)((double)r * a + (double)dst[0] * (1.0 - a));
            dst[1] = (uint8_t)((double)g * a + (double)dst[1] * (1.0 - a));
            dst[2] = (uint8_t)((double)b * a + (double)dst[2] * (1.0 - a));
            dst[3] = 255u;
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
            uint8_t *d = bgr + i * 3u;
            d[0] = s[2];
            d[1] = s[1];
            d[2] = s[0];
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
