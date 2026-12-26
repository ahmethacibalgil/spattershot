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
#include "macos_bridge.h"

// ---- Straight-alpha unpremultiplication helper ----

static void unpremultiply_rgba8_inplace(uint8_t *buf, uint64_t pixel_count) {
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

static CGColorSpaceRef create_srgb_colorspace(void) {
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (!cs) cs = CGColorSpaceCreateDeviceRGB();
    return cs;
}

// ---- Apple Vision Local OCR (Sync + Async) ----

static void append_json_escaped(NSMutableString *dst, NSString *src) {
    [dst appendString:@"\""];
    NSUInteger len = src.length;
    for (NSUInteger i = 0; i < len; i++) {
        unichar c = [src characterAtIndex:i];
        switch (c) {
            case '"':  [dst appendString:@"\\\""]; break;
            case '\\': [dst appendString:@"\\\\"]; break;
            case '\b': [dst appendString:@"\\b"];  break;
            case '\f': [dst appendString:@"\\f"];  break;
            case '\n': [dst appendString:@"\\n"];  break;
            case '\r': [dst appendString:@"\\r"];  break;
            case '\t': [dst appendString:@"\\t"];  break;
            default:
                if (c < 0x20) {
                    [dst appendFormat:@"\\u%04x", (unsigned int)c];
                } else {
                    [dst appendFormat:@"%C", c];
                }
                break;
        }
    }
    [dst appendString:@"\""];
}

static char *run_vision_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, bool accurate) {
    if (!rgba_ptr || w == 0 || h == 0) return NULL;
    if (w > 16384 || h > 16384) return NULL;
    uint64_t expected = w * h * 4ULL;
    if (rgba_len < expected) return NULL;

    @autoreleasepool {
        CGColorSpaceRef cs = create_srgb_colorspace();
        if (!cs) return NULL;
        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, rgba_ptr, (size_t)expected, NULL);
        if (!provider) {
            CGColorSpaceRelease(cs);
            return NULL;
        }
        CGBitmapInfo bitmapInfo = kCGBitmapByteOrder32Big | kCGImageAlphaLast;
        CGImageRef cgImg = CGImageCreate(
            (size_t)w, (size_t)h, 8, 32, (size_t)(w * 4ULL),
            cs, bitmapInfo, provider, NULL, false, kCGRenderingIntentDefault
        );
        CGDataProviderRelease(provider);
        CGColorSpaceRelease(cs);
        if (!cgImg) return NULL;

        VNRecognizeTextRequest *req = [[VNRecognizeTextRequest alloc] init];
        req.recognitionLevel = accurate
            ? VNRequestTextRecognitionLevelAccurate
            : VNRequestTextRecognitionLevelFast;
        req.usesLanguageCorrection = NO;
        if (@available(macOS 13.0, *)) {
            req.automaticallyDetectsLanguage = YES;
        }
        req.recognitionLanguages = @[@"en-US", @"tr-TR"];

        VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCGImage:cgImg options:@{}];
        NSError *err = nil;
        BOOL ok = [handler performRequests:@[req] error:&err];
        CGImageRelease(cgImg);
        if (!ok || err != nil) return NULL;

        NSMutableString *json = [NSMutableString stringWithString:@"["];
        NSArray<VNRecognizedTextObservation *> *results = req.results;
        BOOL firstLine = YES;

        for (VNRecognizedTextObservation *obs in results) {
            NSArray<VNRecognizedText *> *cands = [obs topCandidates:1];
            if (cands.count == 0) continue;
            VNRecognizedText *cand = cands[0];
            NSString *line = cand.string;
            if (!line || line.length == 0) continue;

            CGRect lbox = obs.boundingBox;
            if (!firstLine) [json appendString:@","];
            firstLine = NO;

            [json appendString:@"{\"text\":"];
            append_json_escaped(json, line);
            [json appendFormat:@",\"x\":%.6f,\"y\":%.6f,\"w\":%.6f,\"h\":%.6f,\"tokens\":[",
                lbox.origin.x, lbox.origin.y, lbox.size.width, lbox.size.height];

            NSUInteger n = line.length;
            NSUInteger pos = 0;
            BOOL firstTok = YES;
            NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
            while (pos < n) {
                while (pos < n && [ws characterIsMember:[line characterAtIndex:pos]]) pos++;
                if (pos >= n) break;
                NSUInteger start = pos;
                while (pos < n && ![ws characterIsMember:[line characterAtIndex:pos]]) pos++;
                NSRange range = NSMakeRange(start, pos - start);
                NSString *tok = [line substringWithRange:range];
                NSError *boxErr = nil;
                VNRectangleObservation *tObs = [cand boundingBoxForRange:range error:&boxErr];
                CGRect tbox = (tObs && !boxErr) ? tObs.boundingBox : lbox;

                if (!firstTok) [json appendString:@","];
                firstTok = NO;
                [json appendString:@"{\"text\":"];
                append_json_escaped(json, tok);
                [json appendFormat:@",\"x\":%.6f,\"y\":%.6f,\"w\":%.6f,\"h\":%.6f}",
                    tbox.origin.x, tbox.origin.y, tbox.size.width, tbox.size.height];
            }
            [json appendString:@"]}"];
        }
        [json appendString:@"]"];

        const char *utf8 = [json UTF8String];
        if (!utf8) return NULL;
        size_t slen = strlen(utf8);
        char *copy = (char *)malloc(slen + 1);
        if (!copy) return NULL;
        memcpy(copy, utf8, slen + 1);
        return copy;
    }
}

const char *spatter_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    return run_vision_ocr_rgba(rgba_ptr, rgba_len, w, h, true);
}

void spatter_ocr_free(const char *ptr) {
    if (ptr) free((void *)ptr);
}

static os_unfair_lock g_ocr_lock = OS_UNFAIR_LOCK_INIT;
static os_unfair_lock g_buf_lock = OS_UNFAIR_LOCK_INIT;
static int g_ocr_pipe[2] = { -1, -1 };
static uint64_t g_ocr_pipe_gen = 0ULL;
static bool g_ocr_destroyed = false;
static uint64_t g_ocr_next_job = 0ULL;
static uint64_t g_ocr_latest_job = 0ULL;
static uint64_t g_ocr_ready_job = 0ULL;
static char *g_ocr_ready_json = NULL;

int32_t spatter_ocr_init_fd(void) {
    os_unfair_lock_lock(&g_ocr_lock);
    if (g_ocr_pipe[0] >= 0) {
        int fd = g_ocr_pipe[0];
        g_ocr_destroyed = false;
        os_unfair_lock_unlock(&g_ocr_lock);
        return fd;
    }
    int fds[2] = { -1, -1 };
    if (pipe(fds) != 0) {
        os_unfair_lock_unlock(&g_ocr_lock);
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    g_ocr_pipe[0] = fds[0];
    g_ocr_pipe[1] = fds[1];
    g_ocr_pipe_gen += 1ULL;
    g_ocr_destroyed = false;
    os_unfair_lock_unlock(&g_ocr_lock);
    return fds[0];
}

uint64_t spatter_ocr_start(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t accurate) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384 || h > 16384) return 0ULL;
    uint64_t expected = w * h * 4ULL;
    if (rgba_len < expected) return 0ULL;

    NSData *owned = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)expected];
    if (!owned) return 0ULL;

    os_unfair_lock_lock(&g_ocr_lock);
    if (g_ocr_destroyed) {
        os_unfair_lock_unlock(&g_ocr_lock);
        return 0ULL;
    }
    uint64_t job_id = ++g_ocr_next_job;
    uint64_t pipe_gen = g_ocr_pipe_gen;
    g_ocr_latest_job = job_id;
    if (g_ocr_ready_json) {
        free(g_ocr_ready_json);
        g_ocr_ready_json = NULL;
    }
    g_ocr_ready_job = 0ULL;
    os_unfair_lock_unlock(&g_ocr_lock);

    bool use_accurate = (accurate != 0u);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        char *res = run_vision_ocr_rgba((const uint8_t *)owned.bytes, (uint64_t)owned.length, w, h, use_accurate);
        if (!res) res = strdup("[]");
        os_unfair_lock_lock(&g_ocr_lock);
        if (!g_ocr_destroyed && g_ocr_pipe_gen == pipe_gen && g_ocr_latest_job == job_id) {
            if (g_ocr_ready_json) free(g_ocr_ready_json);
            g_ocr_ready_json = res;
            g_ocr_ready_job = job_id;
            if (g_ocr_pipe[1] >= 0) {
                uint8_t wake = 1u;
                ssize_t _ignored = write(g_ocr_pipe[1], &wake, 1);
                (void)_ignored;
            }
        } else {
            free(res);
        }
        os_unfair_lock_unlock(&g_ocr_lock);
    });

    return job_id;
}

uint64_t spatter_ocr_poll_result_job(void) {
    os_unfair_lock_lock(&g_ocr_lock);
    int rfd = g_ocr_pipe[0];
    if (rfd >= 0) {
        uint8_t scratch[64];
        while (read(rfd, scratch, sizeof(scratch)) > 0) {}
    }
    uint64_t ready = g_ocr_ready_job;
    os_unfair_lock_unlock(&g_ocr_lock);
    return ready;
}

const char *spatter_ocr_take_result(void) {
    os_unfair_lock_lock(&g_ocr_lock);
    char *res = g_ocr_ready_json;
    g_ocr_ready_json = NULL;
    g_ocr_ready_job = 0ULL;
    os_unfair_lock_unlock(&g_ocr_lock);
    return res;
}

void spatter_ocr_destroy(void) {
    os_unfair_lock_lock(&g_ocr_lock);
    g_ocr_destroyed = true;
    g_ocr_latest_job = 0ULL;
    g_ocr_ready_job = 0ULL;
    if (g_ocr_ready_json) {
        free(g_ocr_ready_json);
        g_ocr_ready_json = NULL;
    }
    int wfd = g_ocr_pipe[1];
    int rfd = g_ocr_pipe[0];
    g_ocr_pipe[1] = -1;
    g_ocr_pipe[0] = -1;
    os_unfair_lock_unlock(&g_ocr_lock);

    if (wfd >= 0) close(wfd);
    if (rfd >= 0) close(rfd);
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

        CGColorSpaceRef cs = create_srgb_colorspace();
        if (!cs) { free(buf); CGImageRelease(img); return 0ULL; }

        CGBitmapInfo bi = kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast;
        CGContextRef ctx = CGBitmapContextCreate(buf, w, h, 8, w * 4, cs, bi);
        CGColorSpaceRelease(cs);
        if (!ctx) { free(buf); CGImageRelease(img); return 0ULL; }

        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        CGContextDrawImage(ctx, CGRectMake(0.0, 0.0, (CGFloat)w, (CGFloat)h), img);
        CGContextRelease(ctx);
        CGImageRelease(img);

        unpremultiply_rgba8_inplace(buf, (uint64_t)w * (uint64_t)h);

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

// ---- High-Quality sRGB CoreGraphics Subrect Resampler ----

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
    if (!src_ptr || !dst_ptr) return 0ULL;
    if (src_w == 0 || src_h == 0 || src_w > 16384 || src_h > 16384) return 0ULL;
    if (crop_w == 0 || crop_h == 0 || crop_x + crop_w > src_w || crop_y + crop_h > src_h) return 0ULL;
    if (dst_w == 0 || dst_h == 0 || dst_w > 16384 || dst_h > 16384) return 0ULL;

    uint64_t src_need = src_w * src_h * 4ULL;
    uint64_t dst_need = dst_w * dst_h * 4ULL;
    if (src_len < src_need || dst_len < dst_need) return 0ULL;

    if (crop_x == 0 && crop_y == 0 && crop_w == src_w && crop_h == src_h && dst_w == src_w && dst_h == src_h) {
        memcpy(dst_ptr, src_ptr, (size_t)dst_need);
        return 1ULL;
    }

    if (crop_w == dst_w && crop_h == dst_h) {
        size_t row_bytes = (size_t)(crop_w * 4ULL);
        for (uint64_t y = 0; y < crop_h; y++) {
            const uint8_t *srow = src_ptr + ((crop_y + y) * src_w + crop_x) * 4ULL;
            uint8_t *drow = dst_ptr + y * dst_w * 4ULL;
            memcpy(drow, srow, row_bytes);
        }
        return 1ULL;
    }

    @autoreleasepool {
        CGColorSpaceRef cs = create_srgb_colorspace();
        if (!cs) return 0ULL;

        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, src_ptr, (size_t)src_need, NULL);
        if (!provider) { CGColorSpaceRelease(cs); return 0ULL; }

        CGImageRef full_img = CGImageCreate(
            (size_t)src_w, (size_t)src_h, 8, 32, (size_t)(src_w * 4ULL),
            cs, kCGBitmapByteOrder32Big | kCGImageAlphaLast, provider, NULL, true, kCGRenderingIntentDefault
        );
        CGDataProviderRelease(provider);
        if (!full_img) { CGColorSpaceRelease(cs); return 0ULL; }

        CGImageRef draw_img = full_img;
        bool need_release_sub = false;
        if (crop_x != 0 || crop_y != 0 || crop_w != src_w || crop_h != src_h) {
            CGRect r = CGRectMake((CGFloat)crop_x, (CGFloat)crop_y, (CGFloat)crop_w, (CGFloat)crop_h);
            draw_img = CGImageCreateWithImageInRect(full_img, r);
            need_release_sub = true;
            if (!draw_img) { CGImageRelease(full_img); CGColorSpaceRelease(cs); return 0ULL; }
        }

        memset(dst_ptr, 0, (size_t)dst_need);
        CGContextRef ctx = CGBitmapContextCreate(
            dst_ptr, (size_t)dst_w, (size_t)dst_h, 8, (size_t)(dst_w * 4ULL),
            cs, kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast
        );
        CGColorSpaceRelease(cs);
        if (!ctx) {
            if (need_release_sub) CGImageRelease(draw_img);
            CGImageRelease(full_img);
            return 0ULL;
        }

        CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
        CGContextDrawImage(ctx, CGRectMake(0.0, 0.0, (CGFloat)dst_w, (CGFloat)dst_h), draw_img);

        CGContextRelease(ctx);
        if (need_release_sub) CGImageRelease(draw_img);
        CGImageRelease(full_img);

        unpremultiply_rgba8_inplace(dst_ptr, dst_w * dst_h);
        return 1ULL;
    }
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

        CGColorSpaceRef cs = create_srgb_colorspace();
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

// ---- Clean Metadata-Free JPEG Encoder ----

static NSData *g_jpeg_data = nil;

void spatter_encode_jpeg_free(void) {
    os_unfair_lock_lock(&g_buf_lock);
    g_jpeg_data = nil;
    os_unfair_lock_unlock(&g_buf_lock);
}

// Strips EXIF/XMP (APP1 0xE1), IPTC (APP13 0xED), and comment (COM 0xFE) segments that Apple ImageIO
// may emit even when no metadata properties are supplied.
static NSData *strip_jpeg_metadata_segments(NSData *src) {
    if (!src || src.length < 4) return src;
    const uint8_t *b = (const uint8_t *)src.bytes;
    NSUInteger n = src.length;
    if (b[0] != 0xFFu || b[1] != 0xD8u) return src;
    NSMutableData *clean = [NSMutableData dataWithCapacity:n];
    [clean appendBytes:b length:2];
    NSUInteger pos = 2;
    while (pos + 1 < n) {
        if (b[pos] != 0xFFu) {
            [clean appendBytes:(b + pos) length:(n - pos)];
            break;
        }
        uint8_t marker = b[pos + 1];
        if (marker == 0xDAu || marker == 0xD9u) {
            // Start of Scan or End of Image: copy remainder verbatim
            [clean appendBytes:(b + pos) length:(n - pos)];
            break;
        }
        if (marker == 0x00u || marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) {
            [clean appendBytes:(b + pos) length:2];
            pos += 2;
            continue;
        }
        if (pos + 3 >= n) {
            [clean appendBytes:(b + pos) length:(n - pos)];
            break;
        }
        NSUInteger seg_len = ((NSUInteger)b[pos + 2] << 8) | (NSUInteger)b[pos + 3];
        NSUInteger total = 2 + seg_len;
        if (seg_len < 2 || pos + total > n) {
            [clean appendBytes:(b + pos) length:(n - pos)];
            break;
        }
        if (marker == 0xE1u || marker == 0xEDu || marker == 0xFEu) {
            // Drop EXIF/XMP (APP1), IPTC (APP13), and Comment (COM) segments
            pos += total;
            continue;
        }
        [clean appendBytes:(b + pos) length:total];
        pos += total;
    }
    return clean;
}

uint64_t spatter_encode_jpeg_begin(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t quality_pct) {
    g_jpeg_data = nil;
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384 || h > 16384) return 0ULL;
    uint64_t need = w * h * 4ULL;
    if (rgba_len < need) return 0ULL;

    @autoreleasepool {
        CGColorSpaceRef cs = create_srgb_colorspace();
        if (!cs) return 0ULL;
        CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, rgba_ptr, (size_t)need, NULL);
        if (!provider) { CGColorSpaceRelease(cs); return 0ULL; }
        CGImageRef img = CGImageCreate(
            (size_t)w, (size_t)h, 8, 32, (size_t)(w * 4ULL),
            cs, kCGBitmapByteOrder32Big | kCGImageAlphaNoneSkipLast, provider, NULL, false, kCGRenderingIntentDefault
        );
        CGDataProviderRelease(provider);
        CGColorSpaceRelease(cs);
        if (!img) return 0ULL;

        NSMutableData *out = [NSMutableData data];
        CFStringRef jpegType = (__bridge CFStringRef)UTTypeJPEG.identifier;
        CGImageDestinationRef dest = CGImageDestinationCreateWithData((__bridge CFMutableDataRef)out, jpegType, 1, NULL);
        if (!dest) { CGImageRelease(img); return 0ULL; }

        double q = (double)(quality_pct < 40u ? 40u : (quality_pct > 100u ? 100u : quality_pct)) / 100.0;
        // Explicitly zero-metadata properties: no EXIF, GPS, TIFF, or software tags.
        NSDictionary *props = @{ (__bridge id)kCGImageDestinationLossyCompressionQuality: @(q) };
        CGImageDestinationAddImage(dest, img, (__bridge CFDictionaryRef)props);
        bool ok = CGImageDestinationFinalize(dest);
        CFRelease(dest);
        CGImageRelease(img);

        if (!ok || out.length == 0) return 0ULL;
        NSData *stripped = strip_jpeg_metadata_segments(out);
        os_unfair_lock_lock(&g_buf_lock);
        g_jpeg_data = stripped;
        os_unfair_lock_unlock(&g_buf_lock);
        return 1ULL;
    }
}

uint64_t spatter_encode_jpeg_len(void) {
    os_unfair_lock_lock(&g_buf_lock);
    uint64_t n = g_jpeg_data ? (uint64_t)g_jpeg_data.length : 0ULL;
    os_unfair_lock_unlock(&g_buf_lock);
    return n;
}

uint64_t spatter_encode_jpeg_copy(uint8_t *out_ptr, uint64_t out_len) {
    os_unfair_lock_lock(&g_buf_lock);
    if (!g_jpeg_data || !out_ptr) {
        os_unfair_lock_unlock(&g_buf_lock);
        return 0ULL;
    }
    uint64_t n = (uint64_t)g_jpeg_data.length;
    if (out_len < n) {
        os_unfair_lock_unlock(&g_buf_lock);
        return 0ULL;
    }
    memcpy(out_ptr, g_jpeg_data.bytes, (size_t)n);
    os_unfair_lock_unlock(&g_buf_lock);
    return n;
}

// ---- Screen Recording Permission Check & Local Settings Link ----

uint32_t spatter_check_screen_permission(void) {
    if (@available(macOS 10.15, *)) {
        return CGPreflightScreenCaptureAccess() ? 1u : 0u;
    }
    return 1u;
}

void spatter_open_screen_settings(void) {
    @autoreleasepool {
        NSURL *url = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture"];
        if (!url) return;
        void (^work)(void) = ^{
            [[NSWorkspace sharedWorkspace] openURL:url];
        };
        if ([NSThread isMainThread]) work();
        else dispatch_async(dispatch_get_main_queue(), work);
    }
}

// ---- NSStatusItem Menu Bar ----

static int g_tray_pipe[2] = { -1, -1 };
static NSStatusItem *g_status_item = nil;

@interface SpatterTrayTarget : NSObject
- (void)onCaptureArea:(id)sender;
- (void)onCaptureWindow:(id)sender;
- (void)onCaptureFullscreen:(id)sender;
- (void)onCapturePrevArea:(id)sender;
- (void)onTimer3sArea:(id)sender;
- (void)onTimer5sArea:(id)sender;
- (void)onTimer3sFullscreen:(id)sender;
- (void)onScrollCapture:(id)sender;
- (void)onOpenClipboard:(id)sender;
- (void)onOpenFile:(id)sender;
- (void)onShowEditor:(id)sender;
- (void)onQuit:(id)sender;
- (void)onReopenNotification:(NSNotification *)note;
- (void)handleOpenDocumentsEvent:(NSAppleEventDescriptor *)event withReplyEvent:(NSAppleEventDescriptor *)replyEvent;
@end

static os_unfair_lock g_open_file_lock = OS_UNFAIR_LOCK_INIT;
static NSMutableArray<NSString *> *g_open_file_queue = nil;
static NSData *g_polled_file_bytes = nil;
static NSData *g_picked_file_bytes = nil;
static int g_instance_lock_fd = -1;
static BOOL g_open_event_installed = NO;
static BOOL g_cursor_hidden = NO;

static void tray_emit(uint8_t code) {
    if (g_tray_pipe[1] >= 0) {
        ssize_t _ignored = write(g_tray_pipe[1], &code, 1);
        (void)_ignored;
    }
}

@implementation SpatterTrayTarget
- (void)onCaptureArea:(id)sender       { (void)sender; tray_emit(SPATTER_TRAY_CAPTURE_AREA); }
- (void)onCaptureWindow:(id)sender     { (void)sender; tray_emit(SPATTER_TRAY_CAPTURE_WINDOW); }
- (void)onCaptureFullscreen:(id)sender { (void)sender; tray_emit(SPATTER_TRAY_CAPTURE_FULLSCREEN); }
- (void)onCapturePrevArea:(id)sender   { (void)sender; tray_emit(SPATTER_TRAY_CAPTURE_PREV_AREA); }
- (void)onTimer3sArea:(id)sender       { (void)sender; tray_emit(SPATTER_TRAY_TIMER_3S_AREA); }
- (void)onTimer5sArea:(id)sender       { (void)sender; tray_emit(SPATTER_TRAY_TIMER_5S_AREA); }
- (void)onTimer3sFullscreen:(id)sender { (void)sender; tray_emit(SPATTER_TRAY_TIMER_3S_FULLSCREEN); }
- (void)onScrollCapture:(id)sender     { (void)sender; tray_emit(SPATTER_TRAY_SCROLL_CAPTURE); }
- (void)onOpenClipboard:(id)sender     { (void)sender; tray_emit(SPATTER_TRAY_OPEN_CLIPBOARD); }
- (void)onOpenFile:(id)sender      { (void)sender; tray_emit(SPATTER_TRAY_OPEN_FILE); }
- (void)onShowEditor:(id)sender    { (void)sender; tray_emit(SPATTER_TRAY_SHOW_EDITOR); }
- (void)onQuit:(id)sender          { (void)sender; tray_emit(SPATTER_TRAY_QUIT); }
- (void)onReopenNotification:(NSNotification *)note {
    (void)note;
    tray_emit(SPATTER_TRAY_SHOW_EDITOR);
}
- (void)onForceCursorUnhide:(NSNotification *)note {
    (void)note;
    if (g_cursor_hidden) {
        [NSCursor unhide];
        g_cursor_hidden = NO;
    }
}
- (void)handleOpenDocumentsEvent:(NSAppleEventDescriptor *)event withReplyEvent:(NSAppleEventDescriptor *)replyEvent {
    (void)replyEvent;
    NSAppleEventDescriptor *list = [event paramDescriptorForKeyword:keyDirectObject];
    if (!list) return;
    NSInteger count = list.numberOfItems;
    if (count == 0) {
        NSURL *single = list.fileURLValue;
        if (single && single.isFileURL) {
            os_unfair_lock_lock(&g_open_file_lock);
            if (!g_open_file_queue) g_open_file_queue = [NSMutableArray array];
            [g_open_file_queue addObject:single.path];
            os_unfair_lock_unlock(&g_open_file_lock);
            tray_emit(SPATTER_TRAY_OPEN_FILE);
        }
        return;
    }
    BOOL added = NO;
    os_unfair_lock_lock(&g_open_file_lock);
    if (!g_open_file_queue) g_open_file_queue = [NSMutableArray array];
    for (NSInteger i = 1; i <= count; i++) {
        NSAppleEventDescriptor *item = [list descriptorAtIndex:i];
        NSURL *url = item ? item.fileURLValue : nil;
        if (url && url.isFileURL) {
            [g_open_file_queue addObject:url.path];
            added = YES;
        }
    }
    os_unfair_lock_unlock(&g_open_file_lock);
    if (added) tray_emit(SPATTER_TRAY_OPEN_FILE);
}
@end

static SpatterTrayTarget *g_tray_target = nil;

static void setup_status_item_on_main(void) {
    if (g_status_item != nil) return;
    g_tray_target = [[SpatterTrayTarget alloc] init];
    g_status_item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];

    NSStatusBarButton *btn = g_status_item.button;
    if (btn) {
        NSImage *sym = [NSImage imageWithSystemSymbolName:@"drop.fill" accessibilityDescription:@"SpatterShot"];
        if (sym) {
            [sym setTemplate:YES];
            btn.image = sym;
        } else {
            btn.title = @"Spatter";
        }
        btn.toolTip = @"SpatterShot (0-Network Auto-Redact Screenshot)";
    }

    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"SpatterShot"];

    NSMenuItem *itemArea = [[NSMenuItem alloc] initWithTitle:@"Capture Area" action:@selector(onCaptureArea:) keyEquivalent:@""];
    itemArea.target = g_tray_target;
    [menu addItem:itemArea];

    NSMenuItem *itemWin = [[NSMenuItem alloc] initWithTitle:@"Capture Window" action:@selector(onCaptureWindow:) keyEquivalent:@""];
    itemWin.target = g_tray_target;
    [menu addItem:itemWin];

    NSMenuItem *itemFull = [[NSMenuItem alloc] initWithTitle:@"Capture Fullscreen" action:@selector(onCaptureFullscreen:) keyEquivalent:@""];
    itemFull.target = g_tray_target;
    [menu addItem:itemFull];

    NSMenuItem *itemPrev = [[NSMenuItem alloc] initWithTitle:@"Capture Previous Area" action:@selector(onCapturePrevArea:) keyEquivalent:@""];
    itemPrev.target = g_tray_target;
    [menu addItem:itemPrev];

    NSMenuItem *itemT3 = [[NSMenuItem alloc] initWithTitle:@"Timer 3s (Area)" action:@selector(onTimer3sArea:) keyEquivalent:@""];
    itemT3.target = g_tray_target;
    [menu addItem:itemT3];

    NSMenuItem *itemT5 = [[NSMenuItem alloc] initWithTitle:@"Timer 5s (Area)" action:@selector(onTimer5sArea:) keyEquivalent:@""];
    itemT5.target = g_tray_target;
    [menu addItem:itemT5];

    NSMenuItem *itemT3F = [[NSMenuItem alloc] initWithTitle:@"Timer 3s (Fullscreen)" action:@selector(onTimer3sFullscreen:) keyEquivalent:@""];
    itemT3F.target = g_tray_target;
    [menu addItem:itemT3F];

    NSMenuItem *itemScroll = [[NSMenuItem alloc] initWithTitle:@"Scrolling Capture" action:@selector(onScrollCapture:) keyEquivalent:@""];
    itemScroll.target = g_tray_target;
    [menu addItem:itemScroll];

    [menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *itemClip = [[NSMenuItem alloc] initWithTitle:@"Open From Clipboard" action:@selector(onOpenClipboard:) keyEquivalent:@""];
    itemClip.target = g_tray_target;
    [menu addItem:itemClip];

    NSMenuItem *itemOpen = [[NSMenuItem alloc] initWithTitle:@"Open Image..." action:@selector(onOpenFile:) keyEquivalent:@"o"];
    itemOpen.target = g_tray_target;
    [menu addItem:itemOpen];

    [menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *itemShow = [[NSMenuItem alloc] initWithTitle:@"Show Editor" action:@selector(onShowEditor:) keyEquivalent:@""];
    itemShow.target = g_tray_target;
    [menu addItem:itemShow];

    [menu addItem:[NSMenuItem separatorItem]];

    NSMenuItem *itemQuit = [[NSMenuItem alloc] initWithTitle:@"Quit SpatterShot" action:@selector(onQuit:) keyEquivalent:@"q"];
    itemQuit.target = g_tray_target;
    [menu addItem:itemQuit];

    g_status_item.menu = menu;
}

int32_t spatter_tray_init(void) {
    if (g_tray_pipe[0] >= 0) return g_tray_pipe[0];
    if (pipe(g_tray_pipe) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(g_tray_pipe[i], F_GETFL, 0);
        if (fl >= 0) fcntl(g_tray_pipe[i], F_SETFL, fl | O_NONBLOCK);
        fcntl(g_tray_pipe[i], F_SETFD, FD_CLOEXEC);
    }
    if ([NSThread isMainThread]) setup_status_item_on_main();
    else dispatch_sync(dispatch_get_main_queue(), ^{ setup_status_item_on_main(); });
    return g_tray_pipe[0];
}

int32_t spatter_tray_poll_fd(void) {
    if (g_tray_pipe[0] < 0) return 0;
    uint8_t code = 0;
    ssize_t n = read(g_tray_pipe[0], &code, 1);
    if (n == 1) return (int32_t)code;
    return 0;
}

void spatter_tray_destroy(void) {
    void (^cleanup)(void) = ^{
        if (g_open_event_installed) {
            [[NSAppleEventManager sharedAppleEventManager]
                removeEventHandlerForEventClass:kCoreEventClass andEventID:kAEOpenDocuments];
            if (g_tray_target != nil) {
                [[NSDistributedNotificationCenter defaultCenter] removeObserver:g_tray_target];
                [[NSNotificationCenter defaultCenter] removeObserver:g_tray_target];
                [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:g_tray_target];
            }
            g_open_event_installed = NO;
        }
        if (g_status_item != nil) {
            [[NSStatusBar systemStatusBar] removeStatusItem:g_status_item];
            g_status_item = nil;
        }
        if (g_cursor_hidden) {
            [NSCursor unhide];
            g_cursor_hidden = NO;
        }
        g_tray_target = nil;
    };
    if ([NSThread isMainThread]) cleanup();
    else dispatch_sync(dispatch_get_main_queue(), cleanup);

    if (g_tray_pipe[0] >= 0) { close(g_tray_pipe[0]); g_tray_pipe[0] = -1; }
    if (g_tray_pipe[1] >= 0) { close(g_tray_pipe[1]); g_tray_pipe[1] = -1; }
}

// ---- NSPasteboard PNG Read/Write ----

static NSData *g_clip_png = nil;

uint64_t spatter_clipboard_write_png_ex(const uint8_t *png_ptr, uint64_t png_len, uint32_t transient) {
    if (!png_ptr || png_len == 0) return 0ULL;
    @autoreleasepool {
        NSData *data = [NSData dataWithBytes:png_ptr length:(NSUInteger)png_len];
        if (!data) return 0ULL;
        __block BOOL ok = NO;
        void (^work)(void) = ^{
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            [pb clearContents];
            ok = [pb setData:data forType:NSPasteboardTypePNG];
            if (ok && transient != 0u) {
                NSData *empty = [NSData data];
                [pb setData:empty forType:@"org.nspasteboard.TransientType"];
                [pb setData:empty forType:@"org.nspasteboard.ConcealedType"];
            }
        };
        if ([NSThread isMainThread]) work();
        else dispatch_sync(dispatch_get_main_queue(), work);
        return ok ? 1ULL : 0ULL;
    }
}

uint64_t spatter_clipboard_write_png(const uint8_t *png_ptr, uint64_t png_len) {
    return spatter_clipboard_write_png_ex(png_ptr, png_len, 0u);
}

uint64_t spatter_clipboard_read_png_len(void) {
    @autoreleasepool {
        __block NSData *found = nil;
        void (^work)(void) = ^{
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            NSData *png = [pb dataForType:NSPasteboardTypePNG];
            if (!png) {
                NSData *tiff = [pb dataForType:NSPasteboardTypeTIFF];
                if (tiff) {
                    NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:tiff];
                    if (rep) png = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
                }
            }
            found = png;
        };
        if ([NSThread isMainThread]) work();
        else dispatch_sync(dispatch_get_main_queue(), work);
        g_clip_png = found;
        return g_clip_png ? (uint64_t)g_clip_png.length : 0ULL;
    }
}

uint64_t spatter_clipboard_read_png_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_clip_png || !out_ptr) return 0ULL;
    uint64_t n = (uint64_t)g_clip_png.length;
    if (out_len < n) return 0ULL;
    memcpy(out_ptr, g_clip_png.bytes, (size_t)n);
    return n;
}

void spatter_clipboard_free(void) {
    g_clip_png = nil;
}

// ---- Single-Instance Lock (Local Advisory Flock + Distributed Wake Notification) ----

uint32_t spatter_single_instance_acquire(void) {
    if (g_instance_lock_fd >= 0) return 1u;
    @autoreleasepool {
        NSString *home = NSHomeDirectory();
        NSString *dir = [home stringByAppendingPathComponent:@".cache/spattershot"];
        mkdir([[home stringByAppendingPathComponent:@".cache"] fileSystemRepresentation], 0700);
        mkdir([dir fileSystemRepresentation], 0700);
        NSString *lockPath = [dir stringByAppendingPathComponent:@"instance.lock"];
        int fd = open([lockPath fileSystemRepresentation], O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (fd < 0) return 1u;
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            close(fd);
            [[NSDistributedNotificationCenter defaultCenter]
                postNotificationName:@"com.spattershot.app.reopen"
                              object:nil
                            userInfo:nil
                  deliverImmediately:YES];
            return 0u;
        }
        g_instance_lock_fd = fd;
        return 1u;
    }
}

void spatter_single_instance_release(void) {
    if (g_instance_lock_fd >= 0) {
        flock(g_instance_lock_fd, LOCK_UN);
        close(g_instance_lock_fd);
        g_instance_lock_fd = -1;
    }
}

// ---- Finder "Open With" / Dock Drop Handler ----

void spatter_install_open_file_handler(void) {
    if (g_open_event_installed) return;
    void (^work)(void) = ^{
        if (!g_tray_target) g_tray_target = [[SpatterTrayTarget alloc] init];
        [[NSAppleEventManager sharedAppleEventManager]
            setEventHandler:g_tray_target
                andSelector:@selector(handleOpenDocumentsEvent:withReplyEvent:)
              forEventClass:kCoreEventClass
                 andEventID:kAEOpenDocuments];
        [[NSDistributedNotificationCenter defaultCenter]
            addObserver:g_tray_target
               selector:@selector(onReopenNotification:)
                   name:@"com.spattershot.app.reopen"
                 object:nil];
        [[NSNotificationCenter defaultCenter]
            addObserver:g_tray_target
               selector:@selector(onForceCursorUnhide:)
                   name:NSApplicationDidResignActiveNotification
                 object:nil];
        [[NSNotificationCenter defaultCenter]
            addObserver:g_tray_target
               selector:@selector(onForceCursorUnhide:)
                   name:NSWindowDidResignKeyNotification
                 object:nil];
        [[[NSWorkspace sharedWorkspace] notificationCenter]
            addObserver:g_tray_target
               selector:@selector(onForceCursorUnhide:)
                   name:NSWorkspaceWillSleepNotification
                 object:nil];
        g_open_event_installed = YES;
    };
    if ([NSThread isMainThread]) work();
    else dispatch_sync(dispatch_get_main_queue(), work);
}

uint64_t spatter_poll_opened_file_len(void) {
    @autoreleasepool {
        NSString *path = nil;
        os_unfair_lock_lock(&g_open_file_lock);
        if (g_open_file_queue && g_open_file_queue.count > 0) {
            path = g_open_file_queue.firstObject;
            [g_open_file_queue removeObjectAtIndex:0];
        }
        os_unfair_lock_unlock(&g_open_file_lock);
        if (!path || path.length == 0) {
            g_polled_file_bytes = nil;
            return 0ULL;
        }
        g_polled_file_bytes = [path dataUsingEncoding:NSUTF8StringEncoding];
        return g_polled_file_bytes ? (uint64_t)g_polled_file_bytes.length : 0ULL;
    }
}

uint64_t spatter_poll_opened_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_polled_file_bytes || !out_ptr) return 0ULL;
    uint64_t n = (uint64_t)g_polled_file_bytes.length;
    if (out_len < n) return 0ULL;
    memcpy(out_ptr, g_polled_file_bytes.bytes, (size_t)n);
    return n;
}

void spatter_poll_opened_file_free(void) {
    g_polled_file_bytes = nil;
}

// ---- Native NSOpenPanel Image Picker ----

uint64_t spatter_pick_image_file_len(void) {
    @autoreleasepool {
        __block NSString *chosen = nil;
        void (^work)(void) = ^{
            NSOpenPanel *panel = [NSOpenPanel openPanel];
            panel.canChooseFiles = YES;
            panel.canChooseDirectories = NO;
            panel.allowsMultipleSelection = NO;
            panel.prompt = @"Open";
            panel.title = @"Open Image in SpatterShot";
            panel.allowedContentTypes = @[
                UTTypePNG,
                UTTypeJPEG,
                UTTypeTIFF,
                UTTypeWebP,
                UTTypeHEIC
            ];
            if ([panel runModal] == NSModalResponseOK && panel.URL) {
                chosen = panel.URL.path;
            }
        };
        if ([NSThread isMainThread]) work();
        else dispatch_sync(dispatch_get_main_queue(), work);
        if (!chosen || chosen.length == 0) {
            g_picked_file_bytes = nil;
            return 0ULL;
        }
        g_picked_file_bytes = [chosen dataUsingEncoding:NSUTF8StringEncoding];
        return g_picked_file_bytes ? (uint64_t)g_picked_file_bytes.length : 0ULL;
    }
}

uint64_t spatter_pick_image_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_picked_file_bytes || !out_ptr) return 0ULL;
    uint64_t n = (uint64_t)g_picked_file_bytes.length;
    if (out_len < n) return 0ULL;
    memcpy(out_ptr, g_picked_file_bytes.bytes, (size_t)n);
    return n;
}

void spatter_pick_image_file_free(void) {
    g_picked_file_bytes = nil;
}

// ---- macOS 13+ Launch at Login (SMAppService, strictly local) ----

uint32_t spatter_get_launch_at_login(void) {
    if (@available(macOS 13.0, *)) {
        return SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? 1u : 0u;
    }
    return 0u;
}

uint32_t spatter_set_launch_at_login(uint32_t enabled) {
    if (@available(macOS 13.0, *)) {
        NSError *err = nil;
        BOOL ok = NO;
        if (enabled != 0u) {
            ok = [SMAppService.mainAppService registerAndReturnError:&err];
        } else {
            ok = [SMAppService.mainAppService unregisterAndReturnError:&err];
        }
        return ok ? 1u : 0u;
    }
    return 0u;
}

// ---- Reference-count-safe system cursor hide/unhide ----

void spatter_set_cursor_hidden(uint32_t hidden) {
    BOOL want = (hidden != 0u);
    void (^work)(void) = ^{
        if (want && !g_cursor_hidden) {
            [NSCursor hide];
            g_cursor_hidden = YES;
        } else if (!want && g_cursor_hidden) {
            [NSCursor unhide];
            g_cursor_hidden = NO;
        }
    };
    if ([NSThread isMainThread]) work();
    else dispatch_sync(dispatch_get_main_queue(), work);
}

// ---- Shared Helpers for Overlays, Picker & Pins ----

static void run_on_main_sync(void (^block)(void)) {
    if ([NSThread isMainThread]) {
        block();
    } else {
        dispatch_sync(dispatch_get_main_queue(), block);
    }
}

static void ensure_app_initialized_on_main(void) {
    [NSApplication sharedApplication];
}

static NSScreen *active_cocoa_screen(void) {
    NSScreen *mainScr = [NSScreen mainScreen];
    if (mainScr) return mainScr;
    NSArray<NSScreen *> *screens = [NSScreen screens];
    if (screens.count > 0) return screens.firstObject;
    return nil;
}

static CGFloat primary_display_height_cg(void) {
    CGRect b = CGDisplayBounds(CGMainDisplayID());
    if (b.size.height > 0.0) return b.size.height;
    NSArray<NSScreen *> *screens = [NSScreen screens];
    if (screens.count > 0 && screens.firstObject.frame.size.height > 0.0) {
        return screens.firstObject.frame.size.height;
    }
    return 900.0;
}

static NSImage *rgba_to_nsimage(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384 || h > 16384) return nil;
    uint64_t expected = w * h * 4ULL;
    if (rgba_len < expected) return nil;

    NSData *owned = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)expected];
    if (!owned) return nil;

    CGColorSpaceRef cs = create_srgb_colorspace();
    if (!cs) return nil;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)owned);
    if (!provider) {
        CGColorSpaceRelease(cs);
        return nil;
    }
    CGImageRef cgImg = CGImageCreate(
        (size_t)w, (size_t)h, 8, 32, (size_t)(w * 4ULL),
        cs, kCGBitmapByteOrder32Big | kCGImageAlphaLast,
        provider, NULL, true, kCGRenderingIntentDefault
    );
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(cs);
    if (!cgImg) return nil;

    NSImage *img = [[NSImage alloc] initWithCGImage:cgImg size:NSMakeSize((CGFloat)w, (CGFloat)h)];
    CGImageRelease(cgImg);
    return img;
}

static NSButton *make_hud_button(
    NSString *title,
    NSRect frame,
    id target,
    SEL action,
    NSColor *bgColor,
    NSColor *fgColor,
    CGFloat fontSize
) {
    NSButton *btn = [[NSButton alloc] initWithFrame:frame];
    btn.bordered = NO;
    btn.buttonType = NSButtonTypeMomentaryPushIn;
    btn.wantsLayer = YES;
    btn.layer.cornerRadius = 6.0;
    btn.layer.backgroundColor = bgColor.CGColor;
    btn.target = target;
    btn.action = action;

    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:fontSize weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: fgColor,
    };
    btn.attributedTitle = [[NSAttributedString alloc] initWithString:title attributes:attrs];
    return btn;
}

static void style_hud_button_title(NSButton *btn, NSString *title, NSColor *bgColor, NSColor *fgColor, CGFloat fontSize) {
    btn.layer.backgroundColor = bgColor.CGColor;
    NSDictionary *attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:fontSize weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: fgColor,
    };
    btn.attributedTitle = [[NSAttributedString alloc] initWithString:title attributes:attrs];
}

// ---- Overlay Event Pipe ABI (EV_OVERLAY_WAKE = 42) ----

#define SPATTER_OV_QUEUE_CAP 256u

typedef struct {
    uint32_t kind;
    uint64_t target_id;
} SpatterOvEvent;

static os_unfair_lock g_ov_lock = OS_UNFAIR_LOCK_INIT;
static int g_ov_pipe[2] = { -1, -1 };
static bool g_ov_destroyed = false;
static SpatterOvEvent g_ov_queue[SPATTER_OV_QUEUE_CAP];
static uint32_t g_ov_head = 0u;
static uint32_t g_ov_count = 0u;
static uint64_t g_ov_last_id = 0ULL;

static void overlay_emit(uint32_t kind, uint64_t target_id) {
    os_unfair_lock_lock(&g_ov_lock);
    if (!g_ov_destroyed) {
        if (g_ov_count == SPATTER_OV_QUEUE_CAP) {
            g_ov_head = (g_ov_head + 1u) % SPATTER_OV_QUEUE_CAP;
            g_ov_count -= 1u;
        }
        uint32_t tail = (g_ov_head + g_ov_count) % SPATTER_OV_QUEUE_CAP;
        g_ov_queue[tail].kind = kind;
        g_ov_queue[tail].target_id = target_id;
        g_ov_count += 1u;
        if (g_ov_pipe[1] >= 0) {
            uint8_t wake = 1u;
            ssize_t _ignored = write(g_ov_pipe[1], &wake, 1);
            (void)_ignored;
        }
    }
    os_unfair_lock_unlock(&g_ov_lock);
}

int32_t spatter_overlay_init_fd(void) {
    os_unfair_lock_lock(&g_ov_lock);
    if (g_ov_pipe[0] >= 0) {
        int fd = g_ov_pipe[0];
        g_ov_destroyed = false;
        os_unfair_lock_unlock(&g_ov_lock);
        return fd;
    }
    int fds[2] = { -1, -1 };
    if (pipe(fds) != 0) {
        os_unfair_lock_unlock(&g_ov_lock);
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    g_ov_pipe[0] = fds[0];
    g_ov_pipe[1] = fds[1];
    g_ov_head = 0u;
    g_ov_count = 0u;
    g_ov_last_id = 0ULL;
    g_ov_destroyed = false;
    os_unfair_lock_unlock(&g_ov_lock);
    return fds[0];
}

uint32_t spatter_overlay_poll_next(void) {
    os_unfair_lock_lock(&g_ov_lock);
    int rfd = g_ov_pipe[0];
    if (rfd >= 0) {
        uint8_t scratch[64];
        while (read(rfd, scratch, sizeof(scratch)) > 0) {}
    }
    uint32_t kind = 0u;
    if (g_ov_count > 0u) {
        SpatterOvEvent ev = g_ov_queue[g_ov_head];
        g_ov_head = (g_ov_head + 1u) % SPATTER_OV_QUEUE_CAP;
        g_ov_count -= 1u;
        kind = ev.kind;
        g_ov_last_id = ev.target_id;
    } else {
        g_ov_last_id = 0ULL;
    }
    os_unfair_lock_unlock(&g_ov_lock);
    return kind;
}

uint64_t spatter_overlay_last_id(void) {
    os_unfair_lock_lock(&g_ov_lock);
    uint64_t lid = g_ov_last_id;
    os_unfair_lock_unlock(&g_ov_lock);
    return lid;
}

void spatter_overlay_destroy(void) {
    os_unfair_lock_lock(&g_ov_lock);
    g_ov_destroyed = true;
    g_ov_head = 0u;
    g_ov_count = 0u;
    g_ov_last_id = 0ULL;
    int wfd = g_ov_pipe[1];
    int rfd = g_ov_pipe[0];
    g_ov_pipe[1] = -1;
    g_ov_pipe[0] = -1;
    os_unfair_lock_unlock(&g_ov_lock);

    if (wfd >= 0) close(wfd);
    if (rfd >= 0) close(rfd);
}

// ---- F1: Quick Access Overlay ----

static NSPanel *g_qa_panel = nil;
static uint64_t g_qa_id = 0ULL;
static uint64_t g_qa_next_id = 0ULL;

@interface SpatterQaThumbView : NSImageView
@end

@implementation SpatterQaThumbView
- (void)mouseDown:(NSEvent *)event {
    (void)event;
    if (g_qa_id > 0ULL) {
        overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id);
    }
}
@end

@interface SpatterQaCardView : NSView
@property (nonatomic, strong) SpatterQaThumbView *thumbView;
@property (nonatomic, strong) NSTextField *badgeLabel;
@property (nonatomic, strong) NSView *badgePill;
@property (nonatomic, strong) NSTrackingArea *hoverArea;
- (void)onQaCopy:(id)sender;
- (void)onQaSave:(id)sender;
- (void)onQaEdit:(id)sender;
- (void)onQaPin:(id)sender;
- (void)onQaOcr:(id)sender;
- (void)onQaDel:(id)sender;
- (void)onQaDismiss:(id)sender;
- (void)applyBadgeText:(NSString *)badge;
@end

@implementation SpatterQaCardView
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.layer.cornerRadius = 12.0;
        self.layer.backgroundColor = [NSColor colorWithSRGBRed:0.085 green:0.095 blue:0.125 alpha:0.95].CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.14].CGColor;

        // Top badge pill + dismiss button
        self.badgePill = [[NSView alloc] initWithFrame:NSMakeRect(12.0, 210.0, 250.0, 22.0)];
        self.badgePill.wantsLayer = YES;
        self.badgePill.layer.cornerRadius = 11.0;
        self.badgePill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.15 green:0.18 blue:0.24 alpha:0.9].CGColor;
        [self addSubview:self.badgePill];

        self.badgeLabel = [[NSTextField alloc] initWithFrame:NSMakeRect(10.0, 3.0, 230.0, 16.0)];
        self.badgeLabel.bezeled = NO;
        self.badgeLabel.drawsBackground = NO;
        self.badgeLabel.editable = NO;
        self.badgeLabel.selectable = NO;
        self.badgeLabel.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold];
        self.badgeLabel.textColor = [NSColor colorWithSRGBRed:0.92 green:0.94 blue:0.98 alpha:1.0];
        self.badgeLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.badgePill addSubview:self.badgeLabel];

        NSButton *closeBtn = make_hud_button(
            @"×", NSMakeRect(284.0, 210.0, 24.0, 22.0), self, @selector(onQaDismiss:),
            [NSColor colorWithSRGBRed:0.20 green:0.22 blue:0.28 alpha:0.85],
            [NSColor colorWithSRGBRed:0.88 green:0.90 blue:0.95 alpha:1.0],
            13.0
        );
        [self addSubview:closeBtn];

        // Thumbnail preview (296 x 156)
        self.thumbView = [[SpatterQaThumbView alloc] initWithFrame:NSMakeRect(12.0, 46.0, 296.0, 156.0)];
        self.thumbView.imageScaling = NSImageScaleProportionallyUpOrDown;
        self.thumbView.wantsLayer = YES;
        self.thumbView.layer.cornerRadius = 8.0;
        self.thumbView.layer.masksToBounds = YES;
        self.thumbView.layer.backgroundColor = [NSColor colorWithSRGBRed:0.05 green:0.055 blue:0.075 alpha:1.0].CGColor;
        self.thumbView.toolTip = @"Click to open in Editor";
        [self addSubview:self.thumbView];

        // 6 compact action buttons: Copy, Save, Edit, Pin, Text, Del
        NSArray<NSString *> *titles = @[@"Copy", @"Save", @"Edit", @"Pin", @"Text", @"Del"];
        SEL actions[6] = {
            @selector(onQaCopy:),
            @selector(onQaSave:),
            @selector(onQaEdit:),
            @selector(onQaPin:),
            @selector(onQaOcr:),
            @selector(onQaDel:)
        };
        CGFloat x = 12.0;
        CGFloat bw = 46.0;
        CGFloat gap = 4.0;
        for (int i = 0; i < 6; i++) {
            NSColor *bg = (i == 0)
                ? [NSColor colorWithSRGBRed:0.22 green:0.48 blue:0.96 alpha:0.95]
                : (i == 5
                    ? [NSColor colorWithSRGBRed:0.55 green:0.16 blue:0.18 alpha:0.85]
                    : [NSColor colorWithSRGBRed:0.19 green:0.21 blue:0.27 alpha:0.95]);
            NSButton *b = make_hud_button(titles[i], NSMakeRect(x, 12.0, bw, 26.0), self, actions[i], bg, [NSColor whiteColor], 11.5);
            [self addSubview:b];
            x += bw + gap;
        }
    }
    return self;
}

- (void)applyBadgeText:(NSString *)badge {
    NSString *txt = (badge && badge.length > 0) ? badge : @"Clean capture";
    self.badgeLabel.stringValue = txt;
    NSString *lower = [txt lowercaseString];
    if ([lower containsString:@"scan"]) {
        self.badgePill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.45 green:0.30 blue:0.06 alpha:0.95].CGColor;
        self.badgeLabel.textColor = [NSColor colorWithSRGBRed:1.0 green:0.86 blue:0.45 alpha:1.0];
    } else if ([lower containsString:@"redact"]) {
        self.badgePill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.08 green:0.35 blue:0.20 alpha:0.95].CGColor;
        self.badgeLabel.textColor = [NSColor colorWithSRGBRed:0.58 green:0.96 blue:0.72 alpha:1.0];
    } else {
        self.badgePill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.14 green:0.20 blue:0.28 alpha:0.95].CGColor;
        self.badgeLabel.textColor = [NSColor colorWithSRGBRed:0.78 green:0.88 blue:0.98 alpha:1.0];
    }
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (self.hoverArea) {
        [self removeTrackingArea:self.hoverArea];
        self.hoverArea = nil;
    }
    self.hoverArea = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect)
               owner:self
            userInfo:nil];
    [self addTrackingArea:self.hoverArea];
}

- (void)mouseEntered:(NSEvent *)event {
    (void)event;
    if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_HOVER_ENTER, g_qa_id);
}

- (void)mouseExited:(NSEvent *)event {
    (void)event;
    if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_HOVER_EXIT, g_qa_id);
}

- (void)onQaCopy:(id)sender    { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_COPY, g_qa_id); }
- (void)onQaSave:(id)sender    { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_SAVE, g_qa_id); }
- (void)onQaEdit:(id)sender    { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id); }
- (void)onQaPin:(id)sender     { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_PIN, g_qa_id); }
- (void)onQaOcr:(id)sender     { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_OCR, g_qa_id); }
- (void)onQaDel:(id)sender     { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_DELETE, g_qa_id); }
- (void)onQaDismiss:(id)sender { (void)sender; if (g_qa_id > 0ULL) overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_id); }
@end

uint64_t spatter_qa_show(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len,
    uint32_t privacy_shield
) {
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4ULL) return 0ULL;
    __block uint64_t out_id = 0ULL;
    NSData *imgCopy = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)(w * h * 4ULL)];
    NSString *badgeStr = (badge_ptr && badge_len > 0)
        ? [[NSString alloc] initWithBytes:badge_ptr length:(NSUInteger)badge_len encoding:NSUTF8StringEncoding]
        : @"Clean capture";

    run_on_main_sync(^{
        ensure_app_initialized_on_main();
        NSImage *img = rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;

        NSScreen *scr = active_cocoa_screen();
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
        NSRect frame = NSMakeRect(vis.origin.x + 20.0, vis.origin.y + 20.0, 320.0, 244.0);

        if (!g_qa_panel) {
            g_qa_panel = [[NSPanel alloc]
                initWithContentRect:frame
                          styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                            backing:NSBackingStoreBuffered
                              defer:NO];
            g_qa_panel.level = NSFloatingWindowLevel;
            g_qa_panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
            g_qa_panel.opaque = NO;
            g_qa_panel.backgroundColor = [NSColor clearColor];
            g_qa_panel.hasShadow = YES;
            g_qa_panel.hidesOnDeactivate = NO;
            g_qa_panel.releasedWhenClosed = NO;
            g_qa_panel.contentView = [[SpatterQaCardView alloc] initWithFrame:NSMakeRect(0.0, 0.0, 320.0, 244.0)];
        } else {
            [g_qa_panel setFrame:frame display:NO];
        }

        g_qa_panel.sharingType = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;
        SpatterQaCardView *card = (SpatterQaCardView *)g_qa_panel.contentView;
        card.thumbView.image = img;
        [card applyBadgeText:badgeStr];
        [g_qa_panel orderFrontRegardless];

        g_qa_id = ++g_qa_next_id;
        out_id = g_qa_id;
    });
    return out_id;
}

uint64_t spatter_qa_update(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len
) {
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4ULL) return 0ULL;
    __block uint64_t out_id = 0ULL;
    NSData *imgCopy = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)(w * h * 4ULL)];
    NSString *badgeStr = (badge_ptr && badge_len > 0)
        ? [[NSString alloc] initWithBytes:badge_ptr length:(NSUInteger)badge_len encoding:NSUTF8StringEncoding]
        : @"Clean capture";

    run_on_main_sync(^{
        if (!g_qa_panel || g_qa_id == 0ULL) return;
        NSImage *img = rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;
        SpatterQaCardView *card = (SpatterQaCardView *)g_qa_panel.contentView;
        card.thumbView.image = img;
        [card applyBadgeText:badgeStr];
        out_id = g_qa_id;
    });
    return out_id;
}

void spatter_qa_close(void) {
    run_on_main_sync(^{
        g_qa_id = 0ULL;
        if (g_qa_panel) {
            [g_qa_panel orderOut:nil];
        }
    });
}

void spatter_qa_set_privacy(uint32_t privacy_shield) {
    run_on_main_sync(^{
        if (g_qa_panel) {
            g_qa_panel.sharingType = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;
        }
    });
}

// ---- F2: Interactive Region Picker, Display Index, Sleep & Countdown HUD ----

static int32_t g_sel_x = 0;
static int32_t g_sel_y = 0;
static uint32_t g_sel_w = 0u;
static uint32_t g_sel_h = 0u;

static BOOL g_picker_dragging = NO;
static BOOL g_picker_done = NO;
static BOOL g_picker_accepted = NO;
static NSPoint g_picker_start_screen = { 0.0, 0.0 };
static NSPoint g_picker_cur_screen = { 0.0, 0.0 };
static NSMutableArray<NSWindow *> *g_picker_windows = nil;

@interface SpatterPickerWindow : NSWindow
@end

@implementation SpatterPickerWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@interface SpatterPickerView : NSView
@end

static NSRect picker_current_cocoa_rect(void) {
    CGFloat x0 = fmin(g_picker_start_screen.x, g_picker_cur_screen.x);
    CGFloat y0 = fmin(g_picker_start_screen.y, g_picker_cur_screen.y);
    CGFloat x1 = fmax(g_picker_start_screen.x, g_picker_cur_screen.x);
    CGFloat y1 = fmax(g_picker_start_screen.y, g_picker_cur_screen.y);
    return NSMakeRect(x0, y0, x1 - x0, y1 - y0);
}

static void picker_redraw_all(void) {
    for (NSWindow *w in g_picker_windows) {
        [w.contentView setNeedsDisplay:YES];
    }
}

@implementation SpatterPickerView
- (BOOL)acceptsFirstResponder { return YES; }

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [[NSColor colorWithSRGBRed:0.02 green:0.03 blue:0.05 alpha:0.32] setFill];
    NSRectFillUsingOperation(self.bounds, NSCompositingOperationSourceOver);

    if (g_picker_dragging) {
        NSRect selScreen = picker_current_cocoa_rect();
        NSRect localSel = [self.window convertRectFromScreen:selScreen];
        localSel = [self convertRect:localSel fromView:nil];
        NSRect clipped = NSIntersectionRect(localSel, self.bounds);
        if (!NSIsEmptyRect(clipped)) {
            [[NSColor clearColor] setFill];
            NSRectFillUsingOperation(clipped, NSCompositingOperationCopy);
        }
        if (selScreen.size.width >= 2.0 && selScreen.size.height >= 2.0 && NSIntersectsRect(localSel, self.bounds)) {
            NSBezierPath *border = [NSBezierPath bezierPathWithRect:NSInsetRect(localSel, 0.5, 0.5)];
            border.lineWidth = 1.5;
            [[NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.95] setStroke];
            [border stroke];

            NSString *dimText = [NSString stringWithFormat:@"%d × %d",
                (int)llround(selScreen.size.width), (int)llround(selScreen.size.height)];
            NSDictionary *attrs = @{
                NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:12.0 weight:NSFontWeightSemibold],
                NSForegroundColorAttributeName: [NSColor whiteColor]
            };
            NSSize ts = [dimText sizeWithAttributes:attrs];
            CGFloat pillW = ts.width + 14.0;
            CGFloat pillH = ts.height + 6.0;
            CGFloat px = localSel.origin.x;
            CGFloat py = localSel.origin.y - pillH - 6.0;
            if (py < 8.0) py = localSel.origin.y + localSel.size.height + 6.0;
            if (px + pillW > self.bounds.size.width - 8.0) px = self.bounds.size.width - pillW - 8.0;
            if (px < 8.0) px = 8.0;

            NSBezierPath *pill = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(px, py, pillW, pillH) xRadius:5.0 yRadius:5.0];
            [[NSColor colorWithSRGBRed:0.06 green:0.07 blue:0.10 alpha:0.88] setFill];
            [pill fill];
            [dimText drawAtPoint:NSMakePoint(px + 7.0, py + 3.0) withAttributes:attrs];
        }
    }
}

- (NSPoint)screenPointForEvent:(NSEvent *)event {
    return [self.window convertPointToScreen:event.locationInWindow];
}

- (void)mouseDown:(NSEvent *)event {
    g_picker_dragging = YES;
    g_picker_start_screen = [self screenPointForEvent:event];
    g_picker_cur_screen = g_picker_start_screen;
    picker_redraw_all();
}

- (void)mouseDragged:(NSEvent *)event {
    if (!g_picker_dragging) return;
    g_picker_cur_screen = [self screenPointForEvent:event];
    picker_redraw_all();
}

- (void)mouseUp:(NSEvent *)event {
    if (!g_picker_dragging) return;
    g_picker_cur_screen = [self screenPointForEvent:event];
    g_picker_dragging = NO;
    NSRect sel = picker_current_cocoa_rect();
    if (sel.size.width >= 4.0 && sel.size.height >= 4.0) {
        CGFloat primaryH = primary_display_height_cg();
        g_sel_x = (int32_t)llround(sel.origin.x);
        g_sel_y = (int32_t)llround(primaryH - (sel.origin.y + sel.size.height));
        g_sel_w = (uint32_t)llround(sel.size.width);
        g_sel_h = (uint32_t)llround(sel.size.height);
        g_picker_accepted = YES;
    } else {
        g_picker_accepted = NO;
    }
    g_picker_done = YES;
}

- (void)rightMouseDown:(NSEvent *)event {
    (void)event;
    g_picker_dragging = NO;
    g_picker_accepted = NO;
    g_picker_done = YES;
}

- (void)keyDown:(NSEvent *)event {
    if (event.keyCode == 53) {
        g_picker_dragging = NO;
        g_picker_accepted = NO;
        g_picker_done = YES;
    }
}
@end

void spatter_sleep_ms(uint32_t ms) {
    if (ms == 0u) return;
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}

static SpatterPickerWindow *picker_make_window_for_rect(NSRect frame) {
    SpatterPickerWindow *win = [[SpatterPickerWindow alloc]
        initWithContentRect:frame
                  styleMask:NSWindowStyleMaskBorderless
                    backing:NSBackingStoreBuffered
                      defer:NO];
    win.releasedWhenClosed = NO;
    win.animationBehavior = NSWindowAnimationBehaviorNone;
    win.level = NSScreenSaverWindowLevel;
    win.opaque = NO;
    win.backgroundColor = [NSColor clearColor];
    win.hasShadow = NO;
    win.ignoresMouseEvents = NO;
    win.acceptsMouseMovedEvents = YES;
    win.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
    win.sharingType = NSWindowSharingNone;

    SpatterPickerView *view = [[SpatterPickerView alloc] initWithFrame:NSMakeRect(0.0, 0.0, frame.size.width, frame.size.height)];
    win.contentView = view;
    return win;
}

static void picker_teardown_windows_on_main(void) {
    for (NSWindow *win in g_picker_windows) {
        win.releasedWhenClosed = NO;
        win.animationBehavior = NSWindowAnimationBehaviorNone;
        [win orderOut:nil];
        [win close];
    }
    [g_picker_windows removeAllObjects];
    g_picker_windows = nil;

    Class catCls = NSClassFromString(@"CATransaction");
    if (catCls && [catCls respondsToSelector:@selector(flush)]) {
        [catCls performSelector:@selector(flush)];
    }
}

uint32_t spatter_picker_smoke_test(void) {
    __block uint32_t ok = 0u;
    run_on_main_sync(^{
        ensure_app_initialized_on_main();
        NSArray<NSScreen *> *screens = [NSScreen screens];
        g_picker_windows = [NSMutableArray arrayWithCapacity:(screens.count > 0 ? screens.count : 1)];
        if (screens.count > 0) {
            for (NSScreen *scr in screens) {
                SpatterPickerWindow *win = picker_make_window_for_rect(scr.frame);
                if (!win || win.releasedWhenClosed) {
                    picker_teardown_windows_on_main();
                    return;
                }
                [win orderFrontRegardless];
                [g_picker_windows addObject:win];
            }
        } else {
            SpatterPickerWindow *win = picker_make_window_for_rect(NSMakeRect(0.0, 0.0, 320.0, 200.0));
            if (!win || win.releasedWhenClosed) {
                picker_teardown_windows_on_main();
                return;
            }
            [g_picker_windows addObject:win];
        }
        picker_teardown_windows_on_main();
        ok = (g_picker_windows == nil) ? 1u : 0u;
    });
    return ok;
}

uint32_t spatter_select_screen_rect(void) {
    __block uint32_t ok = 0u;
    run_on_main_sync(^{
        ensure_app_initialized_on_main();
        NSArray<NSScreen *> *screens = [NSScreen screens];
        if (screens.count == 0) return;

        g_picker_dragging = NO;
        g_picker_done = NO;
        g_picker_accepted = NO;
        g_picker_windows = [NSMutableArray arrayWithCapacity:screens.count];

        for (NSScreen *scr in screens) {
            SpatterPickerWindow *win = picker_make_window_for_rect(scr.frame);
            [win makeKeyAndOrderFront:nil];
            [win makeFirstResponder:win.contentView];
            [g_picker_windows addObject:win];
        }

        [NSApp activateIgnoringOtherApps:YES];
        [[NSCursor crosshairCursor] push];

        id keyMon = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent *(NSEvent *ev) {
            if (ev.keyCode == 53) {
                g_picker_dragging = NO;
                g_picker_accepted = NO;
                g_picker_done = YES;
                return nil;
            }
            return ev;
        }];

        while (!g_picker_done) {
            @autoreleasepool {
                NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                 untilDate:[NSDate dateWithTimeIntervalSinceNow:0.25]
                                                    inMode:NSDefaultRunLoopMode
                                                   dequeue:YES];
                if (ev) {
                    [NSApp sendEvent:ev];
                }
            }
        }

        if (keyMon) [NSEvent removeMonitor:keyMon];
        [NSCursor pop];

        picker_teardown_windows_on_main();
        spatter_sleep_ms(50u);
        ok = g_picker_accepted ? 1u : 0u;
    });
    return ok;
}

int32_t spatter_selected_x(void) { return g_sel_x; }
int32_t spatter_selected_y(void) { return g_sel_y; }
uint32_t spatter_selected_w(void) { return g_sel_w; }
uint32_t spatter_selected_h(void) { return g_sel_h; }

uint32_t spatter_display_index_at_cursor(void) {
    CGEventRef ev = CGEventCreate(NULL);
    CGPoint pt = CGPointZero;
    if (ev) {
        pt = CGEventGetLocation(ev);
        CFRelease(ev);
    }
    CGDirectDisplayID displays[32];
    uint32_t count = 0u;
    if (CGGetActiveDisplayList(32u, displays, &count) != kCGErrorSuccess || count == 0u) {
        return 1u;
    }
    for (uint32_t i = 0u; i < count; i++) {
        if (CGRectContainsPoint(CGDisplayBounds(displays[i]), pt)) {
            return i + 1u;
        }
    }
    return 1u;
}

static NSPanel *g_cd_panel = nil;
static NSTextField *g_cd_label = nil;

@interface SpatterCountdownTarget : NSObject
- (void)onCancel:(id)sender;
@end

@implementation SpatterCountdownTarget
- (void)onCancel:(id)sender {
    (void)sender;
    overlay_emit(SPATTER_OV_TIMER_CANCEL, 0ULL);
}
@end

static SpatterCountdownTarget *g_cd_target = nil;

void spatter_countdown_show(uint32_t seconds, uint32_t privacy_shield) {
    (void)privacy_shield;
    run_on_main_sync(^{
        ensure_app_initialized_on_main();
        if (!g_cd_target) g_cd_target = [[SpatterCountdownTarget alloc] init];
        NSScreen *scr = active_cocoa_screen();
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
        CGFloat pw = 140.0, ph = 56.0;
        NSRect frame = NSMakeRect(
            vis.origin.x + (vis.size.width - pw) * 0.5,
            vis.origin.y + vis.size.height - ph - 20.0,
            pw, ph
        );

        if (!g_cd_panel) {
            g_cd_panel = [[NSPanel alloc]
                initWithContentRect:frame
                          styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                            backing:NSBackingStoreBuffered
                              defer:NO];
            g_cd_panel.level = NSScreenSaverWindowLevel;
            g_cd_panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
            g_cd_panel.opaque = NO;
            g_cd_panel.backgroundColor = [NSColor clearColor];
            g_cd_panel.hasShadow = YES;
            g_cd_panel.hidesOnDeactivate = NO;
            g_cd_panel.releasedWhenClosed = NO;

            NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, pw, ph)];
            root.wantsLayer = YES;
            root.layer.cornerRadius = 14.0;
            root.layer.backgroundColor = [NSColor colorWithSRGBRed:0.08 green:0.09 blue:0.13 alpha:0.94].CGColor;
            root.layer.borderWidth = 1.0;
            root.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.18].CGColor;

            g_cd_label = [[NSTextField alloc] initWithFrame:NSMakeRect(14.0, 12.0, 44.0, 32.0)];
            g_cd_label.bezeled = NO;
            g_cd_label.drawsBackground = NO;
            g_cd_label.editable = NO;
            g_cd_label.selectable = NO;
            g_cd_label.alignment = NSTextAlignmentCenter;
            g_cd_label.font = [NSFont monospacedDigitSystemFontOfSize:24.0 weight:NSFontWeightBold];
            g_cd_label.textColor = [NSColor whiteColor];
            [root addSubview:g_cd_label];

            NSButton *cancelBtn = make_hud_button(
                @"Cancel", NSMakeRect(64.0, 14.0, 64.0, 28.0), g_cd_target, @selector(onCancel:),
                [NSColor colorWithSRGBRed:0.55 green:0.16 blue:0.18 alpha:0.90],
                [NSColor whiteColor], 12.0
            );
            [root addSubview:cancelBtn];
            g_cd_panel.contentView = root;
        } else {
            [g_cd_panel setFrame:frame display:NO];
        }

        // Countdown pill is always excluded from screen capture so it never leaks into timer shots.
        g_cd_panel.sharingType = NSWindowSharingNone;
        g_cd_label.stringValue = [NSString stringWithFormat:@"%u", seconds];
        [g_cd_panel orderFrontRegardless];
    });
}

void spatter_countdown_update(uint32_t seconds) {
    run_on_main_sync(^{
        if (g_cd_label) {
            g_cd_label.stringValue = [NSString stringWithFormat:@"%u", seconds];
        }
    });
}

void spatter_countdown_close(void) {
    run_on_main_sync(^{
        if (g_cd_panel) {
            [g_cd_panel orderOut:nil];
        }
    });
}

// ---- F3: Scrolling Capture Control & HUD ----

uint32_t spatter_can_post_scroll(void) {
    return CGPreflightPostEventAccess() ? 1u : 0u;
}

uint32_t spatter_scroll_send_wheel(int32_t screen_x, int32_t screen_y, int32_t delta_px) {
    CGEventRef ev = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 1, delta_px);
    if (!ev) return 0u;
    CGEventSetLocation(ev, CGPointMake((CGFloat)screen_x, (CGFloat)screen_y));
    CGEventPost(kCGHIDEventTap, ev);
    CFRelease(ev);
    return 1u;
}

static NSPanel *g_scroll_panel = nil;
static NSTextField *g_scroll_info_label = nil;
static NSTextField *g_scroll_status_label = nil;
static NSButton *g_scroll_auto_btn = nil;

@interface SpatterScrollHudTarget : NSObject
- (void)onAutoToggle:(id)sender;
- (void)onSnap:(id)sender;
- (void)onDone:(id)sender;
- (void)onCancel:(id)sender;
@end

@implementation SpatterScrollHudTarget
- (void)onAutoToggle:(id)sender { (void)sender; overlay_emit(SPATTER_OV_SCROLL_AUTO_TOGGLE, 0ULL); }
- (void)onSnap:(id)sender       { (void)sender; overlay_emit(SPATTER_OV_SCROLL_SNAP, 0ULL); }
- (void)onDone:(id)sender       { (void)sender; overlay_emit(SPATTER_OV_SCROLL_FINISH, 0ULL); }
- (void)onCancel:(id)sender     { (void)sender; overlay_emit(SPATTER_OV_SCROLL_CANCEL, 0ULL); }
@end

static SpatterScrollHudTarget *g_scroll_target = nil;

void spatter_scroll_hud_show(int32_t rx, int32_t ry, uint32_t rw, uint32_t rh, uint32_t auto_scroll, uint32_t privacy_shield) {
    (void)privacy_shield;
    run_on_main_sync(^{
        ensure_app_initialized_on_main();
        if (!g_scroll_target) g_scroll_target = [[SpatterScrollHudTarget alloc] init];

        NSScreen *scr = active_cocoa_screen();
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
        CGFloat hudW = 368.0, hudH = 82.0;

        // Place outside capture region when space allows (preferring just below, else above, clamped to visibleFrame)
        CGFloat primaryH = primary_display_height_cg();
        CGFloat cocoaRectBottom = primaryH - ((CGFloat)ry + (CGFloat)rh);
        CGFloat cocoaRectTop = primaryH - (CGFloat)ry;
        CGFloat hx = (CGFloat)rx + ((CGFloat)rw - hudW) * 0.5;
        CGFloat hy = cocoaRectBottom - hudH - 14.0;
        if (hy < vis.origin.y + 12.0) {
            hy = cocoaRectTop + 14.0;
        }
        if (hy + hudH > vis.origin.y + vis.size.height - 12.0) {
            hy = vis.origin.y + 20.0;
        }
        if (hx < vis.origin.x + 12.0) hx = vis.origin.x + 12.0;
        if (hx + hudW > vis.origin.x + vis.size.width - 12.0) {
            hx = vis.origin.x + vis.size.width - hudW - 12.0;
        }
        NSRect frame = NSMakeRect(hx, hy, hudW, hudH);

        if (!g_scroll_panel) {
            g_scroll_panel = [[NSPanel alloc]
                initWithContentRect:frame
                          styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                            backing:NSBackingStoreBuffered
                              defer:NO];
            g_scroll_panel.level = NSScreenSaverWindowLevel;
            g_scroll_panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
            g_scroll_panel.opaque = NO;
            g_scroll_panel.backgroundColor = [NSColor clearColor];
            g_scroll_panel.hasShadow = YES;
            g_scroll_panel.hidesOnDeactivate = NO;
            g_scroll_panel.releasedWhenClosed = NO;

            NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, hudW, hudH)];
            root.wantsLayer = YES;
            root.layer.cornerRadius = 12.0;
            root.layer.backgroundColor = [NSColor colorWithSRGBRed:0.08 green:0.09 blue:0.13 alpha:0.95].CGColor;
            root.layer.borderWidth = 1.0;
            root.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.16].CGColor;

            g_scroll_info_label = [[NSTextField alloc] initWithFrame:NSMakeRect(12.0, 52.0, 180.0, 18.0)];
            g_scroll_info_label.bezeled = NO;
            g_scroll_info_label.drawsBackground = NO;
            g_scroll_info_label.editable = NO;
            g_scroll_info_label.selectable = NO;
            g_scroll_info_label.font = [NSFont monospacedDigitSystemFontOfSize:12.0 weight:NSFontWeightBold];
            g_scroll_info_label.textColor = [NSColor whiteColor];
            [root addSubview:g_scroll_info_label];

            g_scroll_status_label = [[NSTextField alloc] initWithFrame:NSMakeRect(194.0, 52.0, 162.0, 18.0)];
            g_scroll_status_label.bezeled = NO;
            g_scroll_status_label.drawsBackground = NO;
            g_scroll_status_label.editable = NO;
            g_scroll_status_label.selectable = NO;
            g_scroll_status_label.alignment = NSTextAlignmentRight;
            g_scroll_status_label.font = [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium];
            g_scroll_status_label.textColor = [NSColor colorWithSRGBRed:0.72 green:0.84 blue:0.98 alpha:1.0];
            g_scroll_status_label.lineBreakMode = NSLineBreakByTruncatingTail;
            [root addSubview:g_scroll_status_label];

            g_scroll_auto_btn = make_hud_button(
                @"Auto", NSMakeRect(12.0, 12.0, 82.0, 28.0), g_scroll_target, @selector(onAutoToggle:),
                [NSColor colorWithSRGBRed:0.18 green:0.32 blue:0.55 alpha:0.95],
                [NSColor whiteColor], 12.0
            );
            [root addSubview:g_scroll_auto_btn];

            NSButton *snapBtn = make_hud_button(
                @"+Snap", NSMakeRect(102.0, 12.0, 76.0, 28.0), g_scroll_target, @selector(onSnap:),
                [NSColor colorWithSRGBRed:0.20 green:0.22 blue:0.28 alpha:0.95],
                [NSColor whiteColor], 12.0
            );
            [root addSubview:snapBtn];

            NSButton *doneBtn = make_hud_button(
                @"Done", NSMakeRect(186.0, 12.0, 84.0, 28.0), g_scroll_target, @selector(onDone:),
                [NSColor colorWithSRGBRed:0.15 green:0.58 blue:0.34 alpha:0.95],
                [NSColor whiteColor], 12.0
            );
            [root addSubview:doneBtn];

            NSButton *cancelBtn = make_hud_button(
                @"Cancel", NSMakeRect(278.0, 12.0, 78.0, 28.0), g_scroll_target, @selector(onCancel:),
                [NSColor colorWithSRGBRed:0.55 green:0.16 blue:0.18 alpha:0.90],
                [NSColor whiteColor], 12.0
            );
            [root addSubview:cancelBtn];

            g_scroll_panel.contentView = root;
        } else {
            [g_scroll_panel setFrame:frame display:NO];
        }

        // Scroll HUD is ALWAYS NSWindowSharingNone so it never appears in stitched captures.
        g_scroll_panel.sharingType = NSWindowSharingNone;
        g_scroll_info_label.stringValue = [NSString stringWithFormat:@"1 frame • %u px", rh];
        g_scroll_status_label.stringValue = (auto_scroll != 0u) ? @"Auto-scrolling..." : @"Scroll manually";
        style_hud_button_title(
            g_scroll_auto_btn,
            (auto_scroll != 0u) ? @"Auto" : @"Manual",
            (auto_scroll != 0u)
                ? [NSColor colorWithSRGBRed:0.18 green:0.42 blue:0.80 alpha:0.95]
                : [NSColor colorWithSRGBRed:0.22 green:0.24 blue:0.30 alpha:0.95],
            [NSColor whiteColor],
            12.0
        );
        [g_scroll_panel orderFrontRegardless];
    });
}

void spatter_scroll_hud_update(uint32_t frames, uint32_t total_h, const uint8_t *status_ptr, uint64_t status_len, uint32_t auto_scroll) {
    NSString *status = (status_ptr && status_len > 0)
        ? [[NSString alloc] initWithBytes:status_ptr length:(NSUInteger)status_len encoding:NSUTF8StringEncoding]
        : @"";
    run_on_main_sync(^{
        if (!g_scroll_panel) return;
        g_scroll_info_label.stringValue = [NSString stringWithFormat:@"%u %@ • %u px",
            frames, (frames == 1u ? @"frame" : @"frames"), total_h];
        if (status.length > 0) {
            g_scroll_status_label.stringValue = status;
        }
        style_hud_button_title(
            g_scroll_auto_btn,
            (auto_scroll != 0u) ? @"Auto" : @"Manual",
            (auto_scroll != 0u)
                ? [NSColor colorWithSRGBRed:0.18 green:0.42 blue:0.80 alpha:0.95]
                : [NSColor colorWithSRGBRed:0.22 green:0.24 blue:0.30 alpha:0.95],
            [NSColor whiteColor],
            12.0
        );
    });
}

void spatter_scroll_hud_close(void) {
    run_on_main_sync(^{
        if (g_scroll_panel) {
            [g_scroll_panel orderOut:nil];
        }
    });
}

// ---- F4: Pinned / Floating Screenshot Manager (up to 8 concurrent pins) ----

#define SPATTER_MAX_PINS 8

@class SpatterPinSlot;

@interface SpatterPinResizeHandle : NSView
@property (nonatomic, weak) SpatterPinSlot *slot;
@property (nonatomic, assign) NSPoint downMouseScreen;
@property (nonatomic, assign) NSRect downFrame;
@end

@interface SpatterPinContentView : NSView
@property (nonatomic, weak) SpatterPinSlot *slot;
@property (nonatomic, strong) NSTrackingArea *hoverArea;
@end

@interface SpatterPinSlot : NSObject
@property (nonatomic, assign) uint64_t pinId;
@property (nonatomic, strong) NSPanel *panel;
@property (nonatomic, strong) NSImageView *imageView;
@property (nonatomic, strong) NSView *actionBar;
@property (nonatomic, strong) NSButton *btnCopy;
@property (nonatomic, strong) NSButton *btnSave;
@property (nonatomic, strong) NSButton *btnEdit;
@property (nonatomic, strong) NSButton *btnOpacity;
@property (nonatomic, strong) NSButton *btnClose;
@property (nonatomic, strong) SpatterPinResizeHandle *resizeHandle;
@property (nonatomic, assign) CGFloat aspect;
@property (nonatomic, assign) CGFloat opacity;
- (void)layoutForSize:(NSSize)sz;
- (void)onPinCopy:(id)sender;
- (void)onPinSave:(id)sender;
- (void)onPinEdit:(id)sender;
- (void)onPinOpacity:(id)sender;
- (void)onPinClose:(id)sender;
- (void)adjustOpacity:(CGFloat)newVal;
@end

static NSMutableArray<SpatterPinSlot *> *g_pin_slots = nil;
static uint64_t g_pin_next_id = 0ULL;

@implementation SpatterPinResizeHandle
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [[NSColor colorWithSRGBRed:0.08 green:0.09 blue:0.13 alpha:0.85] setFill];
    NSBezierPath *bg = [NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:4.0 yRadius:4.0];
    [bg fill];
    [[NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.75] setStroke];
    NSBezierPath *lines = [NSBezierPath bezierPath];
    lines.lineWidth = 1.4;
    [lines moveToPoint:NSMakePoint(5.0, 4.0)];
    [lines lineToPoint:NSMakePoint(14.0, 13.0)];
    [lines moveToPoint:NSMakePoint(9.0, 4.0)];
    [lines lineToPoint:NSMakePoint(14.0, 9.0)];
    [lines stroke];
}

- (void)mouseDown:(NSEvent *)event {
    (void)event;
    if (!self.slot || !self.slot.panel) return;
    self.downMouseScreen = [NSEvent mouseLocation];
    self.downFrame = self.slot.panel.frame;
}

- (void)mouseDragged:(NSEvent *)event {
    (void)event;
    SpatterPinSlot *s = self.slot;
    if (!s || !s.panel) return;
    NSPoint cur = [NSEvent mouseLocation];
    CGFloat dx = cur.x - self.downMouseScreen.x;
    CGFloat dy = self.downMouseScreen.y - cur.y;
    CGFloat delta = (fabs(dx) >= fabs(dy)) ? dx : (dy * s.aspect);

    NSScreen *scr = s.panel.screen ?: active_cocoa_screen();
    NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
    CGFloat maxW = vis.size.width * 0.90;
    CGFloat maxH = vis.size.height * 0.90;

    CGFloat newW = self.downFrame.size.width + delta;
    if (newW < 120.0) newW = 120.0;
    if (newW > maxW) newW = maxW;
    CGFloat newH = newW / fmax(s.aspect, 0.1);
    if (newH < 80.0) {
        newH = 80.0;
        newW = newH * s.aspect;
    }
    if (newH > maxH) {
        newH = maxH;
        newW = newH * s.aspect;
    }

    CGFloat topY = self.downFrame.origin.y + self.downFrame.size.height;
    NSRect nextFrame = NSMakeRect(self.downFrame.origin.x, topY - newH, newW, newH);
    [s.panel setFrame:nextFrame display:YES];
    [s layoutForSize:NSMakeSize(newW, newH)];
}
@end

@implementation SpatterPinContentView
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (self.hoverArea) {
        [self removeTrackingArea:self.hoverArea];
        self.hoverArea = nil;
    }
    self.hoverArea = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect)
               owner:self
            userInfo:nil];
    [self addTrackingArea:self.hoverArea];
}

- (void)mouseEntered:(NSEvent *)event {
    (void)event;
    if (self.slot) {
        self.slot.actionBar.hidden = NO;
        self.slot.resizeHandle.hidden = NO;
    }
}

- (void)mouseExited:(NSEvent *)event {
    (void)event;
    if (self.slot) {
        self.slot.actionBar.hidden = YES;
        self.slot.resizeHandle.hidden = YES;
    }
}

- (void)scrollWheel:(NSEvent *)event {
    if (!self.slot) return;
    CGFloat dy = event.scrollingDeltaY;
    if (fabs(dy) < 0.01) return;
    CGFloat step = event.hasPreciseScrollingDeltas ? (dy * 0.005) : (dy * 0.05);
    [self.slot adjustOpacity:(self.slot.opacity + step)];
}
@end

@implementation SpatterPinSlot
- (void)layoutForSize:(NSSize)sz {
    CGFloat w = sz.width;
    CGFloat h = sz.height;
    self.imageView.frame = NSMakeRect(0.0, 0.0, w, h);
    self.resizeHandle.frame = NSMakeRect(fmax(2.0, w - 20.0), 2.0, 18.0, 18.0);

    if (w >= 226.0) {
        CGFloat barW = 218.0;
        CGFloat barH = 28.0;
        self.actionBar.frame = NSMakeRect(fmax(4.0, w - barW - 4.0), fmax(4.0, h - barH - 4.0), barW, barH);
        self.btnCopy.frame    = NSMakeRect(4.0,   3.0, 42.0, 22.0);
        self.btnSave.frame    = NSMakeRect(49.0,  3.0, 42.0, 22.0);
        self.btnEdit.frame    = NSMakeRect(94.0,  3.0, 40.0, 22.0);
        self.btnOpacity.frame = NSMakeRect(137.0, 3.0, 44.0, 22.0);
        self.btnClose.frame   = NSMakeRect(184.0, 3.0, 28.0, 22.0);
    } else {
        // Compact 2-row floating bar so all 5 controls stay unclipped down to 120pt min width
        CGFloat barW = fmax(112.0, fmin(156.0, w - 8.0));
        CGFloat barH = 52.0;
        self.actionBar.frame = NSMakeRect(fmax(4.0, w - barW - 4.0), fmax(4.0, h - barH - 4.0), barW, barH);
        CGFloat closeW = 22.0;
        CGFloat gap = 3.0;
        CGFloat pad = 4.0;
        CGFloat row1BtnW = floor((barW - pad * 2.0 - gap * 2.0 - closeW) * 0.5);
        self.btnCopy.frame    = NSMakeRect(pad, 27.0, row1BtnW, 21.0);
        self.btnSave.frame    = NSMakeRect(pad + row1BtnW + gap, 27.0, row1BtnW, 21.0);
        self.btnClose.frame   = NSMakeRect(barW - pad - closeW, 27.0, closeW, 21.0);

        CGFloat row2BtnW = floor((barW - pad * 2.0 - gap) * 0.5);
        self.btnEdit.frame    = NSMakeRect(pad, 3.0, row2BtnW, 21.0);
        self.btnOpacity.frame = NSMakeRect(barW - pad - row2BtnW, 3.0, row2BtnW, 21.0);
    }
}

- (void)adjustOpacity:(CGFloat)newVal {
    CGFloat clamped = fmax(0.25, fmin(1.0, newVal));
    self.opacity = clamped;
    if (self.panel) self.panel.alphaValue = clamped;
    if (self.btnOpacity) {
        int pct = (int)llround(clamped * 100.0);
        style_hud_button_title(
            self.btnOpacity,
            [NSString stringWithFormat:@"%d%%", pct],
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92],
            [NSColor whiteColor],
            10.5
        );
    }
}

- (void)onPinCopy:(id)sender { (void)sender; overlay_emit(SPATTER_OV_PIN_COPY, self.pinId); }
- (void)onPinSave:(id)sender { (void)sender; overlay_emit(SPATTER_OV_PIN_SAVE, self.pinId); }
- (void)onPinEdit:(id)sender { (void)sender; overlay_emit(SPATTER_OV_PIN_EDIT, self.pinId); }

- (void)onPinOpacity:(id)sender {
    (void)sender;
    if (self.opacity > 0.90) [self adjustOpacity:0.80];
    else if (self.opacity > 0.70) [self adjustOpacity:0.60];
    else if (self.opacity > 0.45) [self adjustOpacity:0.35];
    else [self adjustOpacity:1.00];
}

- (void)onPinClose:(id)sender {
    (void)sender;
    overlay_emit(SPATTER_OV_PIN_CLOSE, self.pinId);
}
@end

uint64_t spatter_pin_create(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t privacy_shield) {
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4ULL) return 0ULL;
    NSData *imgCopy = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)(w * h * 4ULL)];
    __block uint64_t created_id = 0ULL;

    run_on_main_sync(^{
        ensure_app_initialized_on_main();
        if (!g_pin_slots) g_pin_slots = [NSMutableArray arrayWithCapacity:SPATTER_MAX_PINS];
        if (g_pin_slots.count >= SPATTER_MAX_PINS) return;

        NSImage *img = rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;

        CGFloat aspect = (CGFloat)w / (CGFloat)h;
        CGFloat initW = (CGFloat)w;
        CGFloat initH = (CGFloat)h;
        if (initW > 520.0) {
            initW = 520.0;
            initH = initW / aspect;
        }
        if (initH > 420.0) {
            initH = 420.0;
            initW = initH * aspect;
        }
        if (initW < 232.0 && initH < 120.0) {
            // Keep enough room for hover bar when tiny thumbnails are pinned
            if (aspect >= 1.0) {
                initW = 240.0;
                initH = fmax(90.0, initW / aspect);
            } else {
                initH = 140.0;
                initW = fmax(140.0, initH * aspect);
            }
        }
        if (initW < 140.0) initW = 140.0;
        if (initH < 90.0) initH = 90.0;

        NSScreen *scr = active_cocoa_screen();
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
        CGFloat stagger = (CGFloat)g_pin_slots.count * 24.0;
        CGFloat px = vis.origin.x + fmax(20.0, (vis.size.width - initW) * 0.5) + stagger;
        CGFloat py = vis.origin.y + fmax(20.0, (vis.size.height - initH) * 0.5) - stagger;
        if (px + initW > vis.origin.x + vis.size.width - 12.0) px = vis.origin.x + 24.0;
        if (py < vis.origin.y + 12.0) py = vis.origin.y + vis.size.height - initH - 24.0;
        NSRect frame = NSMakeRect(px, py, initW, initH);

        SpatterPinSlot *slot = [[SpatterPinSlot alloc] init];
        slot.pinId = ++g_pin_next_id;
        slot.aspect = initW / initH;
        slot.opacity = 1.0;

        NSPanel *panel = [[NSPanel alloc]
            initWithContentRect:frame
                      styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                        backing:NSBackingStoreBuffered
                          defer:NO];
        panel.level = NSFloatingWindowLevel;
        panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
        panel.movableByWindowBackground = YES;
        panel.opaque = NO;
        panel.backgroundColor = [NSColor clearColor];
        panel.hasShadow = YES;
        panel.hidesOnDeactivate = NO;
        panel.releasedWhenClosed = NO;
        panel.sharingType = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;

        SpatterPinContentView *root = [[SpatterPinContentView alloc] initWithFrame:NSMakeRect(0.0, 0.0, initW, initH)];
        root.slot = slot;
        root.wantsLayer = YES;
        root.layer.cornerRadius = 8.0;
        root.layer.masksToBounds = YES;
        root.layer.borderWidth = 1.0;
        root.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.22].CGColor;

        NSImageView *iv = [[NSImageView alloc] initWithFrame:NSMakeRect(0.0, 0.0, initW, initH)];
        iv.image = img;
        iv.imageScaling = NSImageScaleAxesIndependently;
        [root addSubview:iv];

        NSView *bar = [[NSView alloc] initWithFrame:NSMakeRect(fmax(4.0, initW - 224.0), initH - 34.0, 218.0, 28.0)];
        bar.wantsLayer = YES;
        bar.layer.cornerRadius = 7.0;
        bar.layer.backgroundColor = [NSColor colorWithSRGBRed:0.07 green:0.08 blue:0.12 alpha:0.86].CGColor;
        bar.hidden = YES;

        NSButton *bCopy = make_hud_button(@"Copy", NSMakeRect(4.0, 3.0, 42.0, 22.0), slot, @selector(onPinCopy:),
            [NSColor colorWithSRGBRed:0.20 green:0.46 blue:0.94 alpha:0.95], [NSColor whiteColor], 10.5);
        NSButton *bSave = make_hud_button(@"Save", NSMakeRect(49.0, 3.0, 42.0, 22.0), slot, @selector(onPinSave:),
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92], [NSColor whiteColor], 10.5);
        NSButton *bEdit = make_hud_button(@"Edit", NSMakeRect(94.0, 3.0, 40.0, 22.0), slot, @selector(onPinEdit:),
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92], [NSColor whiteColor], 10.5);
        NSButton *bOpac = make_hud_button(@"100%", NSMakeRect(137.0, 3.0, 44.0, 22.0), slot, @selector(onPinOpacity:),
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92], [NSColor whiteColor], 10.5);
        NSButton *bClose = make_hud_button(@"×", NSMakeRect(184.0, 3.0, 28.0, 22.0), slot, @selector(onPinClose:),
            [NSColor colorWithSRGBRed:0.55 green:0.16 blue:0.18 alpha:0.90], [NSColor whiteColor], 12.0);
        [bar addSubview:bCopy];
        [bar addSubview:bSave];
        [bar addSubview:bEdit];
        [bar addSubview:bOpac];
        [bar addSubview:bClose];
        [root addSubview:bar];

        SpatterPinResizeHandle *rh = [[SpatterPinResizeHandle alloc] initWithFrame:NSMakeRect(initW - 20.0, 2.0, 18.0, 18.0)];
        rh.slot = slot;
        rh.hidden = YES;
        [root addSubview:rh];

        panel.contentView = root;
        slot.panel = panel;
        slot.imageView = iv;
        slot.actionBar = bar;
        slot.btnCopy = bCopy;
        slot.btnSave = bSave;
        slot.btnEdit = bEdit;
        slot.btnOpacity = bOpac;
        slot.btnClose = bClose;
        slot.resizeHandle = rh;
        [slot layoutForSize:NSMakeSize(initW, initH)];

        [g_pin_slots addObject:slot];
        [panel orderFrontRegardless];
        created_id = slot.pinId;
    });
    return created_id;
}

uint32_t spatter_pin_action_bar_fits(uint64_t pin_id) {
    if (pin_id == 0ULL) return 0u;
    __block uint32_t fits = 0u;
    run_on_main_sync(^{
        if (!g_pin_slots) return;
        for (SpatterPinSlot *s in g_pin_slots) {
            if (s.pinId == pin_id && s.panel && s.panel.contentView && s.actionBar) {
                NSRect rootB = s.panel.contentView.bounds;
                NSRect barF = s.actionBar.frame;
                NSRect barB = s.actionBar.bounds;
                BOOL ok = NSContainsRect(rootB, barF)
                    && NSContainsRect(barB, s.btnCopy.frame)
                    && NSContainsRect(barB, s.btnSave.frame)
                    && NSContainsRect(barB, s.btnEdit.frame)
                    && NSContainsRect(barB, s.btnOpacity.frame)
                    && NSContainsRect(barB, s.btnClose.frame);
                fits = ok ? 1u : 0u;
                break;
            }
        }
    });
    return fits;
}

void spatter_pin_close(uint64_t pin_id) {
    if (pin_id == 0ULL) return;
    run_on_main_sync(^{
        if (!g_pin_slots) return;
        for (NSInteger i = (NSInteger)g_pin_slots.count - 1; i >= 0; i--) {
            SpatterPinSlot *s = g_pin_slots[(NSUInteger)i];
            if (s.pinId == pin_id) {
                [s.panel orderOut:nil];
                [s.panel close];
                s.panel = nil;
                [g_pin_slots removeObjectAtIndex:(NSUInteger)i];
                break;
            }
        }
    });
}

void spatter_pin_close_all(void) {
    run_on_main_sync(^{
        if (!g_pin_slots) return;
        for (SpatterPinSlot *s in g_pin_slots) {
            [s.panel orderOut:nil];
            [s.panel close];
            s.panel = nil;
        }
        [g_pin_slots removeAllObjects];
    });
}

uint32_t spatter_pin_count(void) {
    __block uint32_t count = 0u;
    run_on_main_sync(^{
        count = g_pin_slots ? (uint32_t)g_pin_slots.count : 0u;
    });
    return count;
}

void spatter_pins_set_privacy(uint32_t privacy_shield) {
    run_on_main_sync(^{
        if (!g_pin_slots) return;
        NSWindowSharingType st = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;
        for (SpatterPinSlot *s in g_pin_slots) {
            if (s.panel) s.panel.sharingType = st;
        }
    });
}

// ---- F5: NSPasteboard UTF-8 Text Write ----

uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient) {
    if (!utf8_ptr || utf8_len == 0ULL) return 0ULL;
    @autoreleasepool {
        NSString *text = [[NSString alloc] initWithBytes:utf8_ptr length:(NSUInteger)utf8_len encoding:NSUTF8StringEncoding];
        if (!text) return 0ULL;
        __block BOOL ok = NO;
        run_on_main_sync(^{
            NSPasteboard *pb = [NSPasteboard generalPasteboard];
            [pb clearContents];
            ok = [pb setString:text forType:NSPasteboardTypeString];
            if (ok && transient != 0u) {
                NSData *empty = [NSData data];
                [pb setData:empty forType:@"org.nspasteboard.TransientType"];
                [pb setData:empty forType:@"org.nspasteboard.ConcealedType"];
            }
        });
        return ok ? 1ULL : 0ULL;
    }
}

uint64_t spatter_format_local_timestamp(uint8_t *out_ptr, uint64_t out_len) {
    if (!out_ptr || out_len < 20ULL) return 0ULL;
    time_t now = time(NULL);
    struct tm tm_buf;
    if (!localtime_r(&now, &tm_buf)) return 0ULL;
    size_t n = strftime((char *)out_ptr, (size_t)out_len, "%Y-%m-%d_%H-%M-%S", &tm_buf);
    return (uint64_t)n;
}
