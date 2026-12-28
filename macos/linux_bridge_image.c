#include "linux_bridge_internal.h"
#include <cairo/cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- GdkPixbuf universal decode (PNG/JPEG/TIFF/WebP/BMP/GIF -> straight RGBA8) ----

static uint8_t *g_dec_rgba = NULL;
static uint64_t g_dec_w = 0;
static uint64_t g_dec_h = 0;
static uint64_t g_dec_len = 0;

uint64_t spatter_decode_begin(const uint8_t *data_ptr, uint64_t data_len) {
    spatter_decode_free();
    if (!data_ptr || data_len == 0 || data_len > 256ULL * 1024ULL * 1024ULL) {
        return 0u;
    }

    GError *err = NULL;
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    if (!loader) return 0u;

    if (!gdk_pixbuf_loader_write(loader, data_ptr, (gsize)data_len, &err)) {
        if (err) g_error_free(err);
        g_object_unref(loader);
        return 0u;
    }
    err = NULL;
    if (!gdk_pixbuf_loader_close(loader, &err)) {
        if (err) g_error_free(err);
        g_object_unref(loader);
        return 0u;
    }

    GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(loader);
    if (!pb) {
        g_object_unref(loader);
        return 0u;
    }

    // Apply EXIF orientation automatically and ensure 8-bit RGBA straight alpha.
    GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pb);
    GdkPixbuf *src = oriented ? oriented : g_object_ref(pb);
    g_object_unref(loader);

    GdkPixbuf *rgba = gdk_pixbuf_get_has_alpha(src)
        ? g_object_ref(src)
        : gdk_pixbuf_add_alpha(src, FALSE, 0, 0, 0);
    g_object_unref(src);
    if (!rgba) return 0u;

    int w = gdk_pixbuf_get_width(rgba);
    int h = gdk_pixbuf_get_height(rgba);
    int rowstride = gdk_pixbuf_get_rowstride(rgba);
    int n_ch = gdk_pixbuf_get_n_channels(rgba);
    const guchar *pixels = gdk_pixbuf_read_pixels(rgba);

    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || n_ch != 4 || !pixels) {
        g_object_unref(rgba);
        return 0u;
    }

    uint64_t out_len = (uint64_t)w * (uint64_t)h * 4ULL;
    uint8_t *buf = (uint8_t *)malloc((size_t)out_len);
    if (!buf) {
        g_object_unref(rgba);
        return 0u;
    }
    for (int y = 0; y < h; ++y) {
        memcpy(buf + (size_t)y * (size_t)w * 4u, pixels + (size_t)y * (size_t)rowstride, (size_t)w * 4u);
    }
    g_object_unref(rgba);

    g_dec_rgba = buf;
    g_dec_w = (uint64_t)w;
    g_dec_h = (uint64_t)h;
    g_dec_len = out_len;
    return out_len;
}

uint64_t spatter_decode_w(void) { return g_dec_w; }
uint64_t spatter_decode_h(void) { return g_dec_h; }

uint64_t spatter_decode_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_dec_rgba || !out_ptr || out_len < g_dec_len) return 0u;
    memcpy(out_ptr, g_dec_rgba, (size_t)g_dec_len);
    return g_dec_len;
}

void spatter_decode_free(void) {
    free(g_dec_rgba);
    g_dec_rgba = NULL;
    g_dec_w = 0;
    g_dec_h = 0;
    g_dec_len = 0;
}

// ---- Pango + Cairo UTF-8 / Turkish text measurement & rendering ----

static uint8_t clamp_u8_double(double v) {
    long iv = llround(v);
    if (iv < 0) return 0u;
    if (iv > 255) return 255u;
    return (uint8_t)iv;
}

static void make_pango_font_desc(PangoLayout *layout, uint32_t font_px) {
    if (font_px < 6u) font_px = 6u;
    if (font_px > 400u) font_px = 400u;
    PangoFontDescription *desc = pango_font_description_new();
    pango_font_description_set_family(desc, "Sans");
    pango_font_description_set_weight(desc, PANGO_WEIGHT_SEMIBOLD);
    pango_font_description_set_absolute_size(desc, (double)font_px * PANGO_SCALE);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
}

static void measure_text_internal(const uint8_t *text_ptr, uint64_t text_len, uint32_t font_px, uint32_t with_bg, int *out_w, int *out_h, int *out_pad_x, int *out_pad_y) {
    *out_w = 0; *out_h = 0; *out_pad_x = 0; *out_pad_y = 0;
    if (!text_ptr || text_len == 0) return;

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t *cr = cairo_create(surf);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    make_pango_font_desc(layout, font_px);
    pango_layout_set_text(layout, (const char *)text_ptr, (int)text_len);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    int px = with_bg ? (int)(font_px * 0.42f + 2.0f) : 2;
    int py = with_bg ? (int)(font_px * 0.24f + 2.0f) : 2;
    if (px < 2) px = 2;
    if (py < 2) py = 2;

    *out_pad_x = px;
    *out_pad_y = py;
    *out_w = tw + px * 2;
    *out_h = th + py * 2;
}

uint64_t spatter_measure_text_px(const uint8_t *text_ptr, uint64_t text_len, uint32_t font_px, uint32_t with_bg) {
    int bw = 0, bh = 0, px = 0, py = 0;
    measure_text_internal(text_ptr, text_len, font_px, with_bg, &bw, &bh, &px, &py);
    if (bw <= 0 || bh <= 0) return 0u;
    return (((uint64_t)(uint32_t)bw) << 32) | (uint64_t)(uint32_t)bh;
}

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    const double pi = 3.14159265358979323846;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -pi * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, pi * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, pi * 0.5, pi);
    cairo_arc(cr, x + r, y + r, r, pi, pi * 1.5);
    cairo_close_path(cr);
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
    if (!rgba_ptr || w == 0 || h == 0) return 0u;
    if (!text_ptr || text_len == 0) return 1u;
    if (rgba_len < w * h * 4ULL) return 0u;

    int bw = 0, bh = 0, px = 0, py = 0;
    measure_text_internal(text_ptr, text_len, font_px, with_bg, &bw, &bh, &px, &py);
    if (bw <= 0 || bh <= 0) return 0u;

    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, bw, bh);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return 0u;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (with_bg) {
        double rad = (double)font_px * 0.28;
        if (rad < 4.0) rad = 4.0;
        draw_rounded_rect(cr, 0.0, 0.0, (double)bw, (double)bh, rad);
        cairo_set_source_rgba(cr, 0.06, 0.07, 0.10, 0.90);
        cairo_fill(cr);
    }

    PangoLayout *layout = pango_cairo_create_layout(cr);
    make_pango_font_desc(layout, font_px);
    pango_layout_set_text(layout, (const char *)text_ptr, (int)text_len);
    cairo_set_source_rgba(cr, (double)(r & 255u) / 255.0, (double)(g & 255u) / 255.0, (double)(b & 255u) / 255.0, 1.0);
    cairo_move_to(cr, (double)px, (double)py);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    cairo_surface_flush(surf);

    int stride = cairo_image_surface_get_stride(surf);
    const uint8_t *src = cairo_image_surface_get_data(surf);

    // Alpha-composite premultiplied Cairo ARGB32 (BGRA on LE) over straight RGBA8 destination.
    for (int sy = 0; sy < bh; ++sy) {
        int dy = y + sy;
        if (dy < 0 || (uint64_t)dy >= h) continue;
        const uint8_t *srow = src + (size_t)sy * (size_t)stride;
        uint8_t *drow = rgba_ptr + (uint64_t)dy * w * 4ULL;
        for (int sx = 0; sx < bw; ++sx) {
            int dx = x + sx;
            if (dx < 0 || (uint64_t)dx >= w) continue;
            // Cairo ARGB32 on little-endian: [B, G, R, A] premultiplied
            uint32_t sb = srow[sx * 4 + 0];
            uint32_t sg = srow[sx * 4 + 1];
            uint32_t sr = srow[sx * 4 + 2];
            uint32_t sa = srow[sx * 4 + 3];
            if (sa == 0u) continue;
            uint8_t *d = drow + (uint64_t)dx * 4ULL;
            if (sa == 255u) {
                d[0] = (uint8_t)sr;
                d[1] = (uint8_t)sg;
                d[2] = (uint8_t)sb;
                d[3] = 255u;
            } else {
                double fa = (double)sa / 255.0;
                double da = (double)d[3] / 255.0;
                double oa = fa + da * (1.0 - fa);
                if (oa > 1e-6) {
                    double dr = (double)d[0] * da;
                    double dg = (double)d[1] * da;
                    double db = (double)d[2] * da;
                    d[0] = clamp_u8_double(((double)sr + dr * (1.0 - fa)) / oa);
                    d[1] = clamp_u8_double(((double)sg + dg * (1.0 - fa)) / oa);
                    d[2] = clamp_u8_double(((double)sb + db * (1.0 - fa)) / oa);
                    d[3] = clamp_u8_double(oa * 255.0);
                }
            }
        }
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return 1u;
}

// ---- Internal helper: straight RGBA8 -> PNG bytes (used for clipboard & pins) ----

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} PngMemBuf;

static void png_mem_write(png_structp png_ptr, png_bytep data, png_size_t length) {
    PngMemBuf *mb = (PngMemBuf *)png_get_io_ptr(png_ptr);
    if (mb->len + length > mb->cap) {
        size_t ncap = mb->cap == 0 ? 4096 : mb->cap * 2;
        while (ncap < mb->len + length) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(mb->data, ncap);
        if (!nb) png_error(png_ptr, "OOM");
        mb->data = nb;
        mb->cap = ncap;
    }
    memcpy(mb->data + mb->len, data, length);
    mb->len += length;
}

static void png_mem_flush(png_structp png_ptr) { (void)png_ptr; }

uint8_t *spatter_lnx_encode_png_rgba(
    const uint8_t *rgba_ptr,
    uint64_t w,
    uint64_t h,
    size_t *out_len
) {
    if (out_len) *out_len = 0;
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) return NULL;
    png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png_ptr) return NULL;
    png_infop info_ptr = png_create_info_struct(png_ptr);
    if (!info_ptr) {
        png_destroy_write_struct(&png_ptr, NULL);
        return NULL;
    }
    PngMemBuf mb = {0};
    if (setjmp(png_jmpbuf(png_ptr))) {
        free(mb.data);
        png_destroy_write_struct(&png_ptr, &info_ptr);
        return NULL;
    }
    png_set_write_fn(png_ptr, &mb, png_mem_write, png_mem_flush);
    png_set_IHDR(
        png_ptr, info_ptr, (png_uint_32)w, (png_uint_32)h, 8,
        PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
        PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT
    );
    png_write_info(png_ptr, info_ptr);
    for (uint64_t y = 0; y < h; ++y) {
        png_bytep row = (png_bytep)(rgba_ptr + y * w * 4ULL);
        png_write_row(png_ptr, row);
    }
    png_write_end(png_ptr, info_ptr);
    png_destroy_write_struct(&png_ptr, &info_ptr);
    if (out_len) *out_len = mb.len;
    return mb.data;
}
