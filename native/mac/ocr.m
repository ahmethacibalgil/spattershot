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
#include "internal.h"
#include "../ocr_tiles.h"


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

// What the requests of one scan have read so far. `json[i]` is the finished JSON of `lines[i]`.
typedef struct {
    const uint8_t *rgba;
    uint32_t w;
    uint32_t h;
    bool accurate;
    bool (^is_current)(void);  // nil when the scan cannot be cancelled
    CGColorSpaceRef colors;
    uint32_t requests;
    OcrReading *lines;
    size_t count;
    size_t cap;
    NSMutableArray<NSString *> *json;
    NSMutableArray<NSData *> *texts;  // own the UTF-16 text that `lines` points to
} OcrScan;

static bool box_is_finite(CGRect b) {
    return isfinite(b.origin.x) && isfinite(b.origin.y) && isfinite(b.size.width) && isfinite(b.size.height);
}

// A box of Vision (fractions of the tile, from the bottom left) in pixels of the image, from the top left.
static CGRect box_in_pixels(const OcrScan *scan, OcrTile tile, CGRect b) {
    return CGRectMake(b.origin.x * scan->w,
                      tile.top + (1 - b.origin.y - b.size.height) * tile.height,
                      b.size.width * scan->w,
                      b.size.height * tile.height);
}

static void append_json_box(NSMutableString *json, const OcrScan *scan, OcrTile tile, CGRect b) {
    // The boxes of an image that is read in one request stay exactly as Vision returned them.
    if (tile.height != scan->h) {
        CGRect px = box_in_pixels(scan, tile, b);
        b = CGRectMake(px.origin.x / scan->w, 1 - (px.origin.y + px.size.height) / scan->h,
                       px.size.width / scan->w, px.size.height / scan->h);
    }
    [json appendFormat:@",\"x\":%.6f,\"y\":%.6f,\"w\":%.6f,\"h\":%.6f",
        b.origin.x, b.origin.y, b.size.width, b.size.height];
}

// The JSON of one line, or nil when a box is not finite.
static NSString *line_json(const OcrScan *scan, OcrTile tile, VNRecognizedText *cand, CGRect lbox) {
    if (!box_is_finite(lbox)) return nil;
    NSString *line = cand.string;
    NSMutableString *json = [NSMutableString stringWithString:@"{\"text\":"];
    append_json_escaped(json, line);
    append_json_box(json, scan, tile, lbox);
    [json appendString:@",\"tokens\":["];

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
        NSError *boxErr = nil;
        VNRectangleObservation *tObs = [cand boundingBoxForRange:range error:&boxErr];
        CGRect tbox = (tObs && !boxErr) ? tObs.boundingBox : lbox;
        if (!box_is_finite(tbox)) return nil;

        if (!firstTok) [json appendString:@","];
        firstTok = NO;
        [json appendString:@"{\"text\":"];
        append_json_escaped(json, [line substringWithRange:range]);
        append_json_box(json, scan, tile, tbox);
        [json appendString:@"}"];
    }
    [json appendString:@"]}"];
    return json;
}

static bool add_line(OcrScan *scan, OcrTile tile, uint32_t request, VNRecognizedText *cand, CGRect lbox) {
    NSString *json = line_json(scan, tile, cand, lbox);
    if (!json) return false;
    if (scan->count == scan->cap) {
        size_t cap = scan->cap ? scan->cap * 2 : 128;
        if (cap > SIZE_MAX / sizeof(OcrReading)) return false;
        OcrReading *lines = realloc(scan->lines, cap * sizeof(OcrReading));
        if (!lines) return false;
        scan->lines = lines;
        scan->cap = cap;
    }
    NSString *line = cand.string;
    NSMutableData *text = [NSMutableData dataWithLength:line.length * sizeof(unichar)];
    if (!text) return false;
    [line getCharacters:text.mutableBytes range:NSMakeRange(0, line.length)];

    CGRect px = box_in_pixels(scan, tile, lbox);
    scan->lines[scan->count++] = (OcrReading){
        .x = px.origin.x, .y = px.origin.y, .w = px.size.width, .h = px.size.height,
        .request = request, .tile = tile,
        .text = text.bytes, .text_len = line.length, .confidence = cand.confidence,
    };
    [scan->json addObject:json];
    [scan->texts addObject:text];
    return true;
}

// Reads one tile with one Vision request. The pixels are not copied.
static bool read_tile(OcrScan *scan, OcrTile tile) {
    size_t stride = (size_t)scan->w * 4;
    CGDataProviderRef provider = CGDataProviderCreateWithData(
        NULL, scan->rgba + (size_t)tile.top * stride, (size_t)tile.height * stride, NULL);
    if (!provider) return false;
    CGBitmapInfo bitmapInfo = kCGBitmapByteOrder32Big | kCGImageAlphaLast;
    CGImageRef cgImg = CGImageCreate(
        scan->w, tile.height, 8, 32, stride,
        scan->colors, bitmapInfo, provider, NULL, false, kCGRenderingIntentDefault
    );
    CGDataProviderRelease(provider);
    if (!cgImg) return false;

    VNRecognizeTextRequest *req = [[VNRecognizeTextRequest alloc] init];
    req.recognitionLevel = scan->accurate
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
    if (!ok || err != nil) return false;

    uint32_t request = scan->requests++;
    for (VNRecognizedTextObservation *obs in req.results) {
        VNRecognizedText *cand = [obs topCandidates:1].firstObject;
        if (cand.string.length == 0) continue;
        if (!add_line(scan, tile, request, cand, obs.boundingBox)) return false;
    }
    return true;
}

// Whether every pixel equals the next one. Stops at the first that does not.
static bool is_one_color(const OcrScan *scan, OcrTile tile) {
    size_t stride = (size_t)scan->w * 4;
    const uint8_t *px = scan->rgba + (size_t)tile.top * stride;
    return memcmp(px, px + 4, (size_t)tile.height * stride - 4) == 0;
}

// Reads a tile. Vision can return nothing for an image full of text, so a tile without lines is
// halved and read again. False when a request failed or the scan is out of date.
static bool read_tile_or_halves(OcrScan *scan, OcrTile tile) {
    if (scan->is_current && !scan->is_current()) return false;
    size_t before = scan->count;
    @autoreleasepool {
        if (!read_tile(scan, tile)) return false;
    }
    OcrTile upper, lower;
    if (scan->count > before || is_one_color(scan, tile) || !spatter_ocr_tile_halves(tile, &upper, &lower)) return true;
    return read_tile_or_halves(scan, upper) && read_tile_or_halves(scan, lower);
}

// The merged lines as JSON. The caller frees it. NULL when memory runs out.
static char *merged_json(const OcrScan *scan) {
    size_t *keep = calloc(scan->count + 1, sizeof(*keep));
    if (!keep) return NULL;
    size_t kept = 0;
    if (!spatter_ocr_merge(scan->lines, scan->count, scan->h, keep, &kept)) {
        free(keep);
        return NULL;
    }
    NSMutableString *json = [NSMutableString stringWithString:@"["];
    for (size_t i = 0; i < kept; i++) {
        if (i > 0) [json appendString:@","];
        [json appendString:scan->json[keep[i]]];
    }
    [json appendString:@"]"];
    free(keep);
    const char *utf8 = json.UTF8String;
    return utf8 ? strdup(utf8) : NULL;
}

static char *run_vision_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h,
                                 bool accurate, bool (^is_current)(void)) {
    if (!rgba_ptr || w == 0 || h == 0) return NULL;
    if (w > 16384 || h > 16384) return NULL;
    if (rgba_len < w * h * 4ULL) return NULL;

    @autoreleasepool {
        OcrScan scan = {
            .rgba = rgba_ptr, .w = (uint32_t)w, .h = (uint32_t)h,
            .accurate = accurate, .is_current = is_current,
            .colors = spatter_create_srgb_colorspace(),
            .json = [NSMutableArray array], .texts = [NSMutableArray array],
        };
        if (!scan.colors) return NULL;
        uint32_t tiles = spatter_ocr_tile_count(scan.w, scan.h);
        bool ok = true;
        for (uint32_t i = 0; ok && i < tiles; i++) {
            ok = read_tile_or_halves(&scan, spatter_ocr_tile_at(scan.w, scan.h, i));
        }
        // Lines that were read before a failure are dropped, so the scan counts as failed.
        char *json = ok ? merged_json(&scan) : NULL;
        free(scan.lines);
        CGColorSpaceRelease(scan.colors);
        return json;
    }
}

const char *spatter_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    return run_vision_ocr_rgba(rgba_ptr, rgba_len, w, h, true, nil);
}

void spatter_ocr_free(const char *ptr) {
    if (ptr) free((void *)ptr);
}

static os_unfair_lock g_ocr_lock = OS_UNFAIR_LOCK_INIT;
static int g_ocr_pipe[2] = { -1, -1 };
static uint64_t g_ocr_pipe_gen = 0ULL;
static bool g_ocr_destroyed = false;
static uint64_t g_ocr_next_job = 0ULL;
static uint64_t g_ocr_latest_job = 0ULL;
static uint64_t g_ocr_ready_job = 0ULL;
static char *g_ocr_ready_json = NULL;

// Whether the result of a job is still wanted. The caller holds the lock.
static bool ocr_job_is_current(uint64_t job_id, uint64_t pipe_gen) {
    return !g_ocr_destroyed && g_ocr_pipe_gen == pipe_gen && g_ocr_latest_job == job_id;
}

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
        char *res = run_vision_ocr_rgba((const uint8_t *)owned.bytes, (uint64_t)owned.length, w, h, use_accurate, ^bool{
            os_unfair_lock_lock(&g_ocr_lock);
            bool current = ocr_job_is_current(job_id, pipe_gen);
            os_unfair_lock_unlock(&g_ocr_lock);
            return current;
        });
        os_unfair_lock_lock(&g_ocr_lock);
        if (ocr_job_is_current(job_id, pipe_gen)) {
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

