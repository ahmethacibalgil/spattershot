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
        CGColorSpaceRef cs = spatter_create_srgb_colorspace();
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

