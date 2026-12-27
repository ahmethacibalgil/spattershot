#include "linux_bridge_internal.h"
#include <cairo/cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <jpeglib.h>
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

// ---- Straight-alpha high-quality subrect resampler (box/area downscale + bilinear upscale) ----

static uint8_t clamp_u8_double(double v) {
    long iv = llround(v);
    if (iv < 0) return 0u;
    if (iv > 255) return 255u;
    return (uint8_t)iv;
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
    if (!src_ptr || !dst_ptr || src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) return 0u;
    if (crop_w == 0 || crop_h == 0) return 0u;
    if (crop_x + crop_w > src_w || crop_y + crop_h > src_h) return 0u;
    uint64_t need_src = src_w * src_h * 4ULL;
    uint64_t need_dst = dst_w * dst_h * 4ULL;
    if (src_len < need_src || dst_len < need_dst) return 0u;

    // Use premultiplied accumulation so semi-transparent colors never bleed RGB halos.
    bool down_x = (crop_w > dst_w);
    bool down_y = (crop_h > dst_h);

    if (down_x || down_y) {
        double scale_x = (double)crop_w / (double)dst_w;
        double scale_y = (double)crop_h / (double)dst_h;
        for (uint64_t dy = 0; dy < dst_h; ++dy) {
            double sy0 = (double)crop_y + (double)dy * scale_y;
            double sy1 = (double)crop_y + (double)(dy + 1u) * scale_y;
            uint64_t iy0 = (uint64_t)floor(sy0);
            uint64_t iy1 = (uint64_t)ceil(sy1);
            if (iy1 > src_h) iy1 = src_h;
            for (uint64_t dx = 0; dx < dst_w; ++dx) {
                double sx0 = (double)crop_x + (double)dx * scale_x;
                double sx1 = (double)crop_x + (double)(dx + 1u) * scale_x;
                uint64_t ix0 = (uint64_t)floor(sx0);
                uint64_t ix1 = (uint64_t)ceil(sx1);
                if (ix1 > src_w) ix1 = src_w;

                double ar = 0.0, ag = 0.0, ab = 0.0, aa = 0.0, wsum = 0.0;
                for (uint64_t sy = iy0; sy < iy1; ++sy) {
                    double wy = 1.0;
                    if ((double)sy < sy0) wy -= (sy0 - (double)sy);
                    if ((double)(sy + 1u) > sy1) wy -= ((double)(sy + 1u) - sy1);
                    if (wy <= 0.0) continue;
                    const uint8_t *row = src_ptr + (sy * src_w) * 4ULL;
                    for (uint64_t sx = ix0; sx < ix1; ++sx) {
                        double wx = 1.0;
                        if ((double)sx < sx0) wx -= (sx0 - (double)sx);
                        if ((double)(sx + 1u) > sx1) wx -= ((double)(sx + 1u) - sx1);
                        if (wx <= 0.0) continue;
                        double wt = wx * wy;
                        const uint8_t *p = row + sx * 4ULL;
                        double a = (double)p[3] / 255.0;
                        ar += (double)p[0] * a * wt;
                        ag += (double)p[1] * a * wt;
                        ab += (double)p[2] * a * wt;
                        aa += a * wt;
                        wsum += wt;
                    }
                }
                uint8_t *out = dst_ptr + (dy * dst_w + dx) * 4ULL;
                if (wsum > 0.0 && aa > 1e-6) {
                    out[0] = clamp_u8_double(ar / aa);
                    out[1] = clamp_u8_double(ag / aa);
                    out[2] = clamp_u8_double(ab / aa);
                    out[3] = clamp_u8_double((aa / wsum) * 255.0);
                } else {
                    out[0] = out[1] = out[2] = out[3] = 0u;
                }
            }
        }
    } else {
        double scale_x = (double)crop_w / (double)dst_w;
        double scale_y = (double)crop_h / (double)dst_h;
        for (uint64_t dy = 0; dy < dst_h; ++dy) {
            double sy = (double)crop_y + ((double)dy + 0.5) * scale_y - 0.5;
            if (sy < (double)crop_y) sy = (double)crop_y;
            if (sy > (double)(crop_y + crop_h - 1u)) sy = (double)(crop_y + crop_h - 1u);
            uint64_t y0 = (uint64_t)floor(sy);
            uint64_t y1 = y0 + 1u < crop_y + crop_h ? y0 + 1u : crop_y + crop_h - 1u;
            double fy = sy - (double)y0;
            for (uint64_t dx = 0; dx < dst_w; ++dx) {
                double sx = (double)crop_x + ((double)dx + 0.5) * scale_x - 0.5;
                if (sx < (double)crop_x) sx = (double)crop_x;
                if (sx > (double)(crop_x + crop_w - 1u)) sx = (double)(crop_x + crop_w - 1u);
                uint64_t x0 = (uint64_t)floor(sx);
                uint64_t x1 = x0 + 1u < crop_x + crop_w ? x0 + 1u : crop_x + crop_w - 1u;
                double fx = sx - (double)x0;

                const uint8_t *p00 = src_ptr + (y0 * src_w + x0) * 4ULL;
                const uint8_t *p10 = src_ptr + (y0 * src_w + x1) * 4ULL;
                const uint8_t *p01 = src_ptr + (y1 * src_w + x0) * 4ULL;
                const uint8_t *p11 = src_ptr + (y1 * src_w + x1) * 4ULL;

                double w00 = (1.0 - fx) * (1.0 - fy);
                double w10 = fx * (1.0 - fy);
                double w01 = (1.0 - fx) * fy;
                double w11 = fx * fy;

                double a00 = (double)p00[3] / 255.0;
                double a10 = (double)p10[3] / 255.0;
                double a01 = (double)p01[3] / 255.0;
                double a11 = (double)p11[3] / 255.0;

                double aa = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
                uint8_t *out = dst_ptr + (dy * dst_w + dx) * 4ULL;
                if (aa > 1e-6) {
                    double ar = p00[0] * a00 * w00 + p10[0] * a10 * w10 + p01[0] * a01 * w01 + p11[0] * a11 * w11;
                    double ag = p00[1] * a00 * w00 + p10[1] * a10 * w10 + p01[1] * a01 * w01 + p11[1] * a11 * w11;
                    double ab = p00[2] * a00 * w00 + p10[2] * a10 * w10 + p01[2] * a01 * w01 + p11[2] * a11 * w11;
                    out[0] = clamp_u8_double(ar / aa);
                    out[1] = clamp_u8_double(ag / aa);
                    out[2] = clamp_u8_double(ab / aa);
                    out[3] = clamp_u8_double(aa * 255.0);
                } else {
                    out[0] = out[1] = out[2] = out[3] = 0u;
                }
            }
        }
    }
    return need_dst;
}

// ---- Pango + Cairo UTF-8 / Turkish text measurement & rendering ----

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

// ---- Clean metadata-free JPEG encoder via libjpeg (0 EXIF/GPS/COM/APP1 chunks) ----

static uint8_t *g_jpg_buf = NULL;
static uint64_t g_jpg_len = 0;

uint64_t spatter_encode_jpeg_begin(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t quality_pct) {
    spatter_encode_jpeg_free();
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) return 0u;
    if (rgba_len < w * h * 4ULL) return 0u;

    int q = (int)quality_pct;
    if (q < 10) q = 10;
    if (q > 100) q = 100;

    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);

    unsigned char *out_mem = NULL;
    unsigned long out_size = 0;
    jpeg_mem_dest(&cinfo, &out_mem, &out_size);

    cinfo.image_width = (JDIMENSION)w;
    cinfo.image_height = (JDIMENSION)h;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    // Keep JPEG completely clean of extra metadata markers.
    cinfo.write_JFIF_header = TRUE;
    cinfo.write_Adobe_marker = FALSE;
    jpeg_set_quality(&cinfo, q, TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    uint8_t *row_rgb = (uint8_t *)malloc((size_t)w * 3u);
    if (!row_rgb) {
        jpeg_destroy_compress(&cinfo);
        free(out_mem);
        return 0u;
    }

    while (cinfo.next_scanline < cinfo.image_height) {
        const uint8_t *src = rgba_ptr + (uint64_t)cinfo.next_scanline * w * 4ULL;
        for (uint64_t x = 0; x < w; ++x) {
            uint32_t r = src[x * 4u + 0];
            uint32_t g = src[x * 4u + 1];
            uint32_t b = src[x * 4u + 2];
            uint32_t a = src[x * 4u + 3];
            if (a < 255u) {
                r = (r * a + 255u * (255u - a) + 127u) / 255u;
                g = (g * a + 255u * (255u - a) + 127u) / 255u;
                b = (b * a + 255u * (255u - a) + 127u) / 255u;
            }
            row_rgb[x * 3u + 0] = (uint8_t)r;
            row_rgb[x * 3u + 1] = (uint8_t)g;
            row_rgb[x * 3u + 2] = (uint8_t)b;
        }
        JSAMPROW row_ptr[1] = { row_rgb };
        jpeg_write_scanlines(&cinfo, row_ptr, 1);
    }

    free(row_rgb);
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);

    if (!out_mem || out_size == 0) {
        free(out_mem);
        return 0u;
    }
    g_jpg_buf = (uint8_t *)out_mem;
    g_jpg_len = (uint64_t)out_size;
    return g_jpg_len;
}

uint64_t spatter_encode_jpeg_len(void) { return g_jpg_len; }

uint64_t spatter_encode_jpeg_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_jpg_buf || !out_ptr || out_len < g_jpg_len) return 0u;
    memcpy(out_ptr, g_jpg_buf, (size_t)g_jpg_len);
    return g_jpg_len;
}

void spatter_encode_jpeg_free(void) {
    free(g_jpg_buf);
    g_jpg_buf = NULL;
    g_jpg_len = 0;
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
