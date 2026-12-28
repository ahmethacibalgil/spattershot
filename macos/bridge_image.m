#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <ServiceManagement/ServiceManagement.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <Vision/Vision.h>
#import <os/lock.h>
#include <fcntl.h>
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include "macos_bridge_internal.h"


// ---- Straight-alpha unpremultiplication helper ----

os_unfair_lock g_buf_lock = OS_UNFAIR_LOCK_INIT;

void spatter_unpremultiply_rgba8_inplace(uint8_t *buf, uint64_t pixel_count) {
    for (uint64_t i = 0; i < pixel_count; i++) {
        uint8_t *p = buf + i * 4ULL;
        uint8_t a = p[3];
        if (a == 255u || a == 0u) continue;
        uint32_t half = (uint32_t)a >> 1;
        uint32_t r = ((uint32_t)p[0] * 255u + half) / (uint32_t)a;
        uint32_t g = ((uint32_t)p[1] * 255u + half) / (uint32_t)a;
        uint32_t b = ((uint32_t)p[2] * 255u + half) / (uint32_t)a;
        p[0] = (uint8_t)(r > 255u ? 255u : r);
        p[1] = (uint8_t)(g > 255u ? 255u : g);
        p[2] = (uint8_t)(b > 255u ? 255u : b);
    }
}

CGColorSpaceRef spatter_create_srgb_colorspace(void) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) cs = CGColorSpaceCreateDeviceRGB();
    return cs;
}

// ---- Fast Native ImageIO Decode ----

static uint8_t *g_decode_rgba = NULL;
static uint64_t g_decode_w = 0ULL;
static uint64_t g_decode_h = 0ULL;

void spatter_decode_free(void) {
    os_unfair_lock_lock(&g_buf_lock);
    if (g_decode_rgba) { free(g_decode_rgba); g_decode_rgba = NULL; }
    g_decode_w = 0ULL;
    g_decode_h = 0ULL;
    os_unfair_lock_unlock(&g_buf_lock);
}

uint64_t spatter_decode_begin(const uint8_t *data_ptr, uint64_t data_len) {
    spatter_decode_free();
    if (!data_ptr || data_len == 0ULL) return 0ULL;

    @autoreleasepool {
        CFDataRef cfData = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, data_ptr, (CFIndex)data_len, kCFAllocatorNull);
        if (!cfData) return 0ULL;

        CGImageSourceRef src = CGImageSourceCreateWithData(cfData, NULL);
        CFRelease(cfData);
        if (!src) return 0ULL;

        CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, NULL);
        CFRelease(src);
        if (!img) return 0ULL;

        size_t w = CGImageGetWidth(img);
        size_t h = CGImageGetHeight(img);
        if (w == 0 || h == 0 || w > 16384 || h > 16384) {
            CGImageRelease(img);
            return 0ULL;
        }

        uint64_t byte_len = (uint64_t)w * (uint64_t)h * 4ULL;
        uint8_t *buf = (uint8_t *)calloc(1, (size_t)byte_len);
        if (!buf) { CGImageRelease(img); return 0ULL; }

        CGColorSpaceRef cs = spatter_create_srgb_colorspace();
        if (!cs) { free(buf); CGImageRelease(img); return 0ULL; }

        CGBitmapInfo bi = kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast;
        CGContextRef ctx = CGBitmapContextCreate(buf, w, h, 8, w * 4, cs, bi);
        CGColorSpaceRelease(cs);
        if (!ctx) { free(buf); CGImageRelease(img); return 0ULL; }

        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        CGContextDrawImage(ctx, CGRectMake(0.0, 0.0, (CGFloat)w, (CGFloat)h), img);
        CGContextRelease(ctx);
        CGImageRelease(img);

        spatter_unpremultiply_rgba8_inplace(buf, (uint64_t)w * (uint64_t)h);

        os_unfair_lock_lock(&g_buf_lock);
        if (g_decode_rgba) free(g_decode_rgba);
        g_decode_rgba = buf;
        g_decode_w = (uint64_t)w;
        g_decode_h = (uint64_t)h;
        os_unfair_lock_unlock(&g_buf_lock);
        return 1ULL;
    }
}

uint64_t spatter_decode_w(void) {
    os_unfair_lock_lock(&g_buf_lock);
    uint64_t w = g_decode_w;
    os_unfair_lock_unlock(&g_buf_lock);
    return w;
}

uint64_t spatter_decode_h(void) {
    os_unfair_lock_lock(&g_buf_lock);
    uint64_t h = g_decode_h;
    os_unfair_lock_unlock(&g_buf_lock);
    return h;
}

uint64_t spatter_decode_copy(uint8_t *out_ptr, uint64_t out_len) {
    os_unfair_lock_lock(&g_buf_lock);
    if (!g_decode_rgba || !out_ptr) {
        os_unfair_lock_unlock(&g_buf_lock);
        return 0ULL;
    }
    uint64_t byte_len = g_decode_w * g_decode_h * 4ULL;
    if (out_len < byte_len) {
        os_unfair_lock_unlock(&g_buf_lock);
        return 0ULL;
    }
    memcpy(out_ptr, g_decode_rgba, (size_t)byte_len);
    os_unfair_lock_unlock(&g_buf_lock);
    return byte_len;
}

// ---- Native CoreText SF Pro UTF-8 / Turkish Text Measurement & Rendering ----

static void measure_callout_core(
    NSString *str,
    uint32_t font_px,
    bool with_bg,
    uint32_t *out_w,
    uint32_t *out_h,
    CGFloat *out_ascent,
    CGFloat *out_descent,
    CGFloat *out_pad_x,
    CGFloat *out_pad_y
) {
    CGFloat fsize = (CGFloat)(font_px < 10u ? 10u : (font_px > 140u ? 140u : font_px));
    CTFontRef font = CTFontCreateUIFontForLanguage(kCTFontUIFontEmphasizedSystem, fsize, NULL);
    if (!font) font = CTFontCreateWithName(CFSTR("HelveticaNeue-Bold"), fsize, NULL);

    NSDictionary *attrs = @{ (__bridge id)kCTFontAttributeName: (__bridge id)font };
    NSAttributedString *as = [[NSAttributedString alloc] initWithString:(str.length > 0 ? str : @" ") attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);

    CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
    double typ_w = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
    CFRelease(line);
    CFRelease(font);

    CGFloat px = with_bg ? ceil(fsize * 0.42) : ceil(fsize * 0.18);
    CGFloat py = with_bg ? ceil(fsize * 0.26) : ceil(fsize * 0.14);
    uint32_t bw = (uint32_t)ceil(typ_w + px * 2.0) + 4u;
    uint32_t bh = (uint32_t)ceil(ascent + descent + py * 2.0) + 4u;
    if (bw < 24u) bw = 24u;
    if (bh < 20u) bh = 20u;

    *out_w = bw;
    *out_h = bh;
    if (out_ascent) *out_ascent = ascent;
    if (out_descent) *out_descent = descent;
    if (out_pad_x) *out_pad_x = px;
    if (out_pad_y) *out_pad_y = py;
}

uint64_t spatter_measure_text_px(const uint8_t *text_ptr, uint64_t text_len, uint32_t font_px, uint32_t with_bg) {
    @autoreleasepool {
        NSString *s = (text_ptr && text_len > 0)
            ? [[NSString alloc] initWithBytes:text_ptr length:(NSUInteger)text_len encoding:NSUTF8StringEncoding]
            : @"Text";
        if (!s || s.length == 0) s = @"Text";
        uint32_t bw = 0u, bh = 0u;
        measure_callout_core(s, font_px, with_bg != 0u, &bw, &bh, NULL, NULL, NULL, NULL);
        return ((uint64_t)bw << 32) | (uint64_t)bh;
    }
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
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4ULL) return 0ULL;
    @autoreleasepool {
        NSString *s = (text_ptr && text_len > 0)
            ? [[NSString alloc] initWithBytes:text_ptr length:(NSUInteger)text_len encoding:NSUTF8StringEncoding]
            : @"";
        if (!s || s.length == 0) return 1ULL;

        uint32_t bw = 0u, bh = 0u;
        CGFloat ascent = 0.0, descent = 0.0, pad_x = 0.0, pad_y = 0.0;
        measure_callout_core(s, font_px, with_bg != 0u, &bw, &bh, &ascent, &descent, &pad_x, &pad_y);
        if (bw > 8192u || bh > 2048u) return 0ULL;

        size_t local_bytes = (size_t)bw * (size_t)bh * 4u;
        uint8_t *local = (uint8_t *)calloc(1, local_bytes);
        if (!local) return 0ULL;

        CGColorSpaceRef cs = spatter_create_srgb_colorspace();
        if (!cs) { free(local); return 0ULL; }

        CGContextRef ctx = CGBitmapContextCreate(
            local, (size_t)bw, (size_t)bh, 8, (size_t)bw * 4u,
            cs, kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast
        );
        if (!ctx) { CGColorSpaceRelease(cs); free(local); return 0ULL; }

        CGContextSetAllowsAntialiasing(ctx, true);
        CGContextSetShouldAntialias(ctx, true);
        CGContextSetAllowsFontSmoothing(ctx, true);
        CGContextSetShouldSmoothFonts(ctx, true);

        CGFloat rf = (CGFloat)(r & 255u) / 255.0;
        CGFloat gf = (CGFloat)(g & 255u) / 255.0;
        CGFloat bf = (CGFloat)(b & 255u) / 255.0;

        if (with_bg != 0u) {
            CGFloat rad = fmin((CGFloat)bh * 0.28, 12.0);
            CGRect pill = CGRectMake(2.0, 2.0, (CGFloat)bw - 4.0, (CGFloat)bh - 4.0);
            CGPathRef path = CGPathCreateWithRoundedRect(pill, rad, rad, NULL);
            // Dark frosted pill background with colored border
            CGFloat bg_comp[4] = { 0.06, 0.07, 0.11, 0.88 };
            CGColorRef bg_col = CGColorCreate(cs, bg_comp);
            CGContextSetFillColorWithColor(ctx, bg_col);
            CGContextAddPath(ctx, path);
            CGContextFillPath(ctx);
            CGColorRelease(bg_col);

            CGFloat bd_comp[4] = { rf, gf, bf, 0.92 };
            CGColorRef bd_col = CGColorCreate(cs, bd_comp);
            CGContextSetStrokeColorWithColor(ctx, bd_col);
            CGContextSetLineWidth(ctx, fmax(2.0, (CGFloat)font_px * 0.075));
            CGContextAddPath(ctx, path);
            CGContextStrokePath(ctx);
            CGColorRelease(bd_col);
            CGPathRelease(path);
        }

        CGFloat fsize = (CGFloat)(font_px < 10u ? 10u : (font_px > 140u ? 140u : font_px));
        CTFontRef font = CTFontCreateUIFontForLanguage(kCTFontUIFontEmphasizedSystem, fsize, NULL);
        if (!font) font = CTFontCreateWithName(CFSTR("HelveticaNeue-Bold"), fsize, NULL);

        // Inside dark pill, use crisp white for dark Ink text so it stays readable; otherwise use exact selected color
        bool is_dark_ink = (r <= 40u && g <= 40u && b <= 50u);
        CGFloat tr = (with_bg != 0u && is_dark_ink) ? 0.97 : rf;
        CGFloat tg = (with_bg != 0u && is_dark_ink) ? 0.98 : gf;
        CGFloat tb = (with_bg != 0u && is_dark_ink) ? 1.00 : bf;
        CGFloat fg_comp[4] = { tr, tg, tb, 1.0 };
        CGColorRef fg_col = CGColorCreate(cs, fg_comp);

        NSDictionary *attrs = @{
            (__bridge id)kCTFontAttributeName: (__bridge id)font,
            (__bridge id)kCTForegroundColorAttributeName: (__bridge id)fg_col,
        };
        NSAttributedString *as = [[NSAttributedString alloc] initWithString:s attributes:attrs];
        CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as);

        if (with_bg == 0u) {
            CGFloat sh_comp[4] = { 0.0, 0.0, 0.0, 0.72 };
            CGColorRef sh_col = CGColorCreate(cs, sh_comp);
            CGContextSetShadowWithColor(ctx, CGSizeMake(0.0, -1.5), fmax(2.5, fsize * 0.14), sh_col);
            CGColorRelease(sh_col);
        }

        // CoreGraphics origin is bottom-left: baseline sits at pad_y + descent + 2
        CGContextSetTextPosition(ctx, pad_x + 2.0, pad_y + descent + 2.0);
        CTLineDraw(line, ctx);

        CFRelease(line);
        CGColorRelease(fg_col);
        CFRelease(font);
        CGContextRelease(ctx);
        CGColorSpaceRelease(cs);

        // Alpha-over premultiplied local sprite onto straight RGBA8 destination buffer
        for (uint32_t ly = 0u; ly < bh; ly++) {
            int64_t dy = (int64_t)y + (int64_t)ly;
            if (dy < 0 || (uint64_t)dy >= h) continue;
            for (uint32_t lx = 0u; lx < bw; lx++) {
                int64_t dx = (int64_t)x + (int64_t)lx;
                if (dx < 0 || (uint64_t)dx >= w) continue;
                const uint8_t *sp = local + ((uint64_t)ly * (uint64_t)bw + (uint64_t)lx) * 4ULL;
                uint32_t sa = sp[3];
                if (sa == 0u) continue;
                uint8_t *dp = rgba_ptr + ((uint64_t)dy * w + (uint64_t)dx) * 4ULL;
                if (sa == 255u) {
                    dp[0] = sp[0];
                    dp[1] = sp[1];
                    dp[2] = sp[2];
                    dp[3] = 255u;
                } else {
                    uint32_t inv = 255u - sa;
                    uint32_t rr = (uint32_t)sp[0] + ((uint32_t)dp[0] * inv + 127u) / 255u;
                    uint32_t gg = (uint32_t)sp[1] + ((uint32_t)dp[1] * inv + 127u) / 255u;
                    uint32_t bb = (uint32_t)sp[2] + ((uint32_t)dp[2] * inv + 127u) / 255u;
                    dp[0] = (uint8_t)(rr > 255u ? 255u : rr);
                    dp[1] = (uint8_t)(gg > 255u ? 255u : gg);
                    dp[2] = (uint8_t)(bb > 255u ? 255u : bb);
                    dp[3] = 255u;
                }
            }
        }

        free(local);
        return 1ULL;
    }
}
