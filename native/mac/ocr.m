#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreML/CoreML.h>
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
    bool unread_text;  // a tile without lines shows text
    NSMutableArray<NSString *> *unread;  // the JSON of rows that were seen but not read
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

static const uint8_t *tile_pixels(const OcrScan *scan, OcrTile tile) {
    return scan->rgba + (size_t)tile.top * scan->w * 4;
}

// The pixels are not copied, so they must outlive the image. NULL when it cannot be made.
static CGImageRef create_image(const OcrScan *scan, const uint8_t *pixels, size_t w, size_t h) {
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, pixels, h * w * 4, NULL);
    if (!provider) return NULL;
    CGBitmapInfo bitmapInfo = kCGBitmapByteOrder32Big | kCGImageAlphaLast;
    CGImageRef cgImg = CGImageCreate(
        w, h, 8, 32, w * 4,
        scan->colors, bitmapInfo, provider, NULL, false, kCGRenderingIntentDefault
    );
    CGDataProviderRelease(provider);
    return cgImg;
}

// Moves the work of a request to one kind of processor, where the request can run on it.
static void use_device(VNRequest *req, Class kind) {
    if (@available(macOS 14.0, *)) {
        NSDictionary<VNComputeStage, NSArray<id<MLComputeDeviceProtocol>> *> *stages =
            [req supportedComputeStageDevicesAndReturnError:nil];
        for (VNComputeStage stage in stages) {
            for (id<MLComputeDeviceProtocol> device in stages[stage]) {
                if ([device isKindOfClass:kind]) [req setComputeDevice:device forComputeStage:stage];
            }
        }
    }
}

// Vision keeps its compiled models in the caches folder of the app. macOS empties that folder when the
// disk is nearly full, and then every later request of the process fails. So the app remembers the
// files, by their path in that folder, and puts back those that are gone.
static os_unfair_lock g_models_lock = OS_UNFAIR_LOCK_INIT;
static NSMutableDictionary<NSString *, NSData *> *g_models = nil;
static size_t g_models_size = 0;

static NSString *models_folder(void) {
    NSString *caches = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
    NSString *name = NSBundle.mainBundle.bundleIdentifier ?: NSProcessInfo.processInfo.processName;
    return [[caches stringByAppendingPathComponent:name] stringByAppendingPathComponent:@"com.apple.e5rt.e5bundlecache"];
}

static void remember_models(void) {
    enum { MAX_SIZE = 64 << 20 };  // about 15 MB are used
    NSString *folder = models_folder();
    os_unfair_lock_lock(&g_models_lock);
    if (!g_models) g_models = [NSMutableDictionary dictionary];
    NSDirectoryEnumerator<NSString *> *files = [NSFileManager.defaultManager enumeratorAtPath:folder];
    for (NSString *path in files) {
        if (![files.fileAttributes.fileType isEqual:NSFileTypeRegular]) continue;
        if (g_models[path] || [path containsString:@".tmp."]) continue;  // known, or not complete
        if (files.fileAttributes.fileSize > MAX_SIZE - g_models_size) continue;
        NSData *data = [NSData dataWithContentsOfFile:[folder stringByAppendingPathComponent:path]];
        if (!data || data.length > MAX_SIZE - g_models_size) continue;
        g_models[path] = data;
        g_models_size += data.length;
    }
    os_unfair_lock_unlock(&g_models_lock);
}

static void put_back_models(void) {
    NSString *folder = models_folder();
    NSFileManager *manager = NSFileManager.defaultManager;
    os_unfair_lock_lock(&g_models_lock);
    for (NSString *path in g_models) {
        NSString *full = [folder stringByAppendingPathComponent:path];
        if ([manager fileExistsAtPath:full]) continue;
        [manager createDirectoryAtPath:full.stringByDeletingLastPathComponent
           withIntermediateDirectories:YES attributes:nil error:nil];
        [g_models[path] writeToFile:full atomically:YES];
    }
    os_unfair_lock_unlock(&g_models_lock);
}

// Performs a request. The first one compiles the models for about half a minute, and macOS can remove
// them again before it ends, so they are remembered meanwhile too. A finished model appears at once
// under its final name.
static bool perform_once(VNRequest *req, CGImageRef image) {
    enum { LOOK_EVERY_MS = 100 };
    dispatch_source_t timer = dispatch_source_create(
        DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (timer) {
        uint64_t every = LOOK_EVERY_MS * NSEC_PER_MSEC;
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)every), every, every / 10);
        dispatch_source_set_event_handler(timer, ^{ @autoreleasepool { remember_models(); } });
        dispatch_resume(timer);
    }
    VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCGImage:image options:@{}];
    NSError *err = nil;
    bool ok = [handler performRequests:@[req] error:&err] && err == nil;
    if (timer) dispatch_source_cancel(timer);
    remember_models();
    return ok;
}

// Performs a request, and tries again when it fails. When the models are gone and were not remembered,
// a request for another processor compiles them again, which can take half a minute; the usual
// requests then work too. Each kind of processor helps only once in a process.
static bool perform(VNRequest *req, CGImageRef image) {
    for (int attempt = 0; attempt < 4; attempt++) {
        if (attempt > 0) put_back_models();
        if (@available(macOS 14.0, *)) {
            if (attempt == 2) use_device(req, [MLCPUComputeDevice class]);
            if (attempt == 3) use_device(req, [MLGPUComputeDevice class]);
        }
        if (perform_once(req, image)) return true;
    }
    return false;
}

// Reads one tile with one Vision request. `pixels` are those of the tile, or a changed copy of them.
static bool read_tile(OcrScan *scan, OcrTile tile, const uint8_t *pixels) {
    CGImageRef cgImg = create_image(scan, pixels, scan->w, tile.height);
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

    bool ok = perform(req, cgImg);
    CGImageRelease(cgImg);
    if (!ok) return false;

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
    const uint8_t *px = tile_pixels(scan, tile);
    return memcmp(px, px + 4, (size_t)tile.height * scan->w * 4 - 4) == 0;
}

// A row of letters that was seen, in pixels of the image from the top left.
typedef struct {
    CGRect box;
    size_t letters;
} TextRow;

// A pattern in a photo can look like one row of up to 12 characters, so that few are no proof of text.
enum { SURELY_TEXT = 16 };

// The rows of six or more characters that the tile shows, as an array of TextRow. This is another
// detector than the one that reads, and it names no text. It sees small text only when it is enlarged.
// nil when it failed.
static NSData *find_rows(const OcrScan *scan, OcrTile tile) {
    size_t w = scan->w, h = tile.height;
    uint32_t *twice = malloc(w * h * 4 * sizeof(uint32_t));
    if (!twice) return nil;
    const uint8_t *px = tile_pixels(scan, tile);
    for (size_t y = 0; y < h; y++) {
        uint32_t *row = twice + y * 4 * w;
        for (size_t x = 0; x < w; x++) {
            uint32_t pixel;
            memcpy(&pixel, px + (y * w + x) * 4, sizeof(pixel));
            row[2 * x] = row[2 * x + 1] = pixel;
        }
        memcpy(row + 2 * w, row, 2 * w * sizeof(uint32_t));
    }
    NSMutableData *rows = nil;
    CGImageRef image = create_image(scan, (const uint8_t *)twice, 2 * w, 2 * h);
    if (image) {
        VNDetectTextRectanglesRequest *req = [[VNDetectTextRectanglesRequest alloc] init];
        req.reportCharacterBoxes = YES;
        if (perform(req, image)) rows = [NSMutableData data];
        CGImageRelease(image);
        for (VNTextObservation *obs in req.results) {
            if (obs.characterBoxes.count < 6 || !box_is_finite(obs.boundingBox)) continue;
            TextRow row = { box_in_pixels(scan, tile, obs.boundingBox), obs.characterBoxes.count };
            [rows appendBytes:&row length:sizeof(row)];
        }
    }
    free(twice);
    return rows;
}

// How many characters the tile shows. False in `ok` when nobody knows.
static size_t count_characters(const OcrScan *scan, OcrTile tile, bool *ok) {
    NSData *rows = find_rows(scan, tile);
    *ok = rows != nil;
    size_t found = 0;
    for (size_t i = 0; i < rows.length / sizeof(TextRow); i++) found += ((const TextRow *)rows.bytes)[i].letters;
    return found;
}

static bool read_inverted(OcrScan *scan, OcrTile tile) {
    size_t len = (size_t)tile.height * scan->w * 4;
    uint8_t *inverted = malloc(len);
    if (!inverted) return false;
    const uint8_t *px = tile_pixels(scan, tile);
    for (size_t i = 0; i < len; i++) inverted[i] = i % 4 == 3 ? px[i] : 255 - px[i];
    bool ok = read_tile(scan, tile, inverted);
    free(inverted);
    return ok;
}

// Reads a tile. Vision can return nothing, and no error, for an image full of text, so a tile without
// lines is halved and read again. A low tile is only read again when it shows text: in inverted
// colors, which can be enough, and then in halves. False when a request failed or the scan is out of
// date.
static bool read_tile_or_halves(OcrScan *scan, OcrTile tile) {
    enum { LOW = 300 };
    size_t characters = 0;
    if (scan->is_current && !scan->is_current()) return false;
    if (is_one_color(scan, tile)) return true;  // no text, and a request can take half a minute
    size_t before = scan->count;
    @autoreleasepool {
        if (!read_tile(scan, tile, tile_pixels(scan, tile))) return false;
        if (scan->count > before) return true;
        if (tile.height <= LOW) {
            bool ok;
            characters = count_characters(scan, tile, &ok);
            if (characters == 0) return ok;
            if (!read_inverted(scan, tile)) return false;
            if (scan->count > before) return true;
        }
    }
    OcrTile upper, lower;
    if (!spatter_ocr_tile_halves(tile, &upper, &lower)) {
        if (characters >= SURELY_TEXT) scan->unread_text = true;
        return true;
    }
    return read_tile_or_halves(scan, upper) && read_tile_or_halves(scan, lower);
}

static int by_size(const void *a, const void *b) {
    double d = *(const double *)a - *(const double *)b;
    return d < 0 ? -1 : d > 0;
}

// Reads the whole image at once, after its tiles: it skips more lines, but now and then reads one
// right that no tile does. Lines that run through the letters of slanted text come back in boxes as
// high as that text, which would cover the lines around them, so those are dropped.
static bool read_whole(OcrScan *scan) {
    size_t before = scan->count;
    @autoreleasepool {
        if (!read_tile(scan, (OcrTile){ 0, scan->h }, scan->rgba)) return false;
    }
    size_t n = scan->count - before;
    if (n == 0) return true;
    double *heights = malloc(n * sizeof(double));
    if (!heights) return false;
    for (size_t i = 0; i < n; i++) heights[i] = scan->lines[before + i].h;
    qsort(heights, n, sizeof(double), by_size);
    double limit = 1.5 * heights[n / 2];
    free(heights);
    for (size_t i = scan->count; i-- > before;) {
        if (scan->lines[i].h <= limit) continue;
        memmove(&scan->lines[i], &scan->lines[i + 1], (scan->count - i - 1) * sizeof(OcrReading));
        scan->count--;
        [scan->json removeObjectAtIndex:i];
        [scan->texts removeObjectAtIndex:i];
    }
    return true;
}

// The rows of the whole image. nil when the detector failed or the scan is out of date.
static NSData *find_all_rows(const OcrScan *scan) {
    enum { OVERLAP = 60 };
    const uint32_t STRIP = scan->w > 6000 ? 400 : 1200;  // the enlarged copy takes 16 bytes per pixel
    NSMutableData *all = [NSMutableData data];
    for (uint32_t top = 0;; top += STRIP - OVERLAP) {
        if (scan->is_current && !scan->is_current()) return nil;
        OcrTile strip = { top, scan->h - top < STRIP ? scan->h - top : STRIP };
        @autoreleasepool {
            if (!is_one_color(scan, strip)) {
                NSData *rows = find_rows(scan, strip);
                if (!rows) return nil;
                [all appendData:rows];
            }
        }
        if (strip.top + strip.height >= scan->h) return all;
    }
}

// Whether lines that were read cover the row, so that no word is missing at an end.
static bool is_read(const OcrScan *scan, const TextRow *row) {
    enum { PARTS = 32 };
    bool covered[PARTS] = { false };
    CGRect r = row->box;
    for (size_t i = 0; i < scan->count; i++) {
        const OcrReading *l = &scan->lines[i];
        if (l->h > 3 * r.size.height) continue;  // slanted text, whose box holds other lines
        if (fmin(l->y + l->h, CGRectGetMaxY(r)) - fmax(l->y, r.origin.y) < r.size.height / 2) continue;
        for (int k = 0; k < PARTS; k++) {
            double x = r.origin.x + (k + 0.5) * r.size.width / PARTS;
            if (x >= l->x && x <= l->x + l->w) covered[k] = true;
        }
    }
    int n = 0;
    for (int k = 0; k < PARTS; k++) n += covered[k];
    return n >= PARTS * 9 / 10;
}

static int by_top(const void *a, const void *b) {
    double d = ((const TextRow *)a)->box.origin.y - ((const TextRow *)b)->box.origin.y;
    return d < 0 ? -1 : d > 0;
}

// Reads the strips that hold the rows again. Rows share a strip of up to `max_height` pixels, and rows
// beside each other always do. Returns the rows that are still not read; nil when a request failed.
static NSData *read_rows(OcrScan *scan, NSData *data, double max_height, bool inverted) {
    enum { MAX_STRIPS = 40, MIN_HEIGHT = 150 };
    const TextRow *rows = data.bytes;
    size_t n = data.length / sizeof(TextRow);
    size_t i = 0;
    for (int strips = 0; i < n && strips < MAX_STRIPS; strips++) {
        if (scan->is_current && !scan->is_current()) return nil;
        double top = rows[i].box.origin.y, bottom = CGRectGetMaxY(rows[i].box), pad = rows[i].box.size.height;
        for (i++; i < n; i++) {
            CGRect next = rows[i].box;
            if (CGRectGetMaxY(next) > top + max_height && CGRectGetMidY(next) > bottom) break;
            bottom = fmax(bottom, CGRectGetMaxY(next));
            pad = fmax(pad, next.size.height);
        }
        pad = fmax(pad, (MIN_HEIGHT - (bottom - top)) / 2);
        uint32_t from = (uint32_t)fmax(0, floor(top - pad)), to = (uint32_t)fmin(scan->h, ceil(bottom + pad));
        OcrTile strip = { from, to - from };
        @autoreleasepool {
            if (!(inverted ? read_inverted(scan, strip) : read_tile(scan, strip, tile_pixels(scan, strip)))) return nil;
        }
    }
    NSMutableData *left = [NSMutableData data];
    for (size_t k = 0; k < n; k++) if (!is_read(scan, &rows[k])) [left appendBytes:&rows[k] length:sizeof(rows[k])];
    return left;
}

// Vision can also skip lines of an image and return the others. So the rows that were seen but not
// read are read again: a few at a time, then each alone, then in inverted colors. What is still unread
// then is reported, when it is surely text. False when a request failed.
static bool read_missed_rows(OcrScan *scan, NSData *all) {
    NSMutableData *missed = [NSMutableData data];
    const TextRow *rows = all.bytes;
    for (size_t i = 0; i < all.length / sizeof(TextRow); i++) {
        if (!is_read(scan, &rows[i])) [missed appendBytes:&rows[i] length:sizeof(rows[i])];
    }
    if (missed.length == 0) return true;
    qsort(missed.mutableBytes, missed.length / sizeof(TextRow), sizeof(TextRow), by_top);
    NSData *left = read_rows(scan, missed, 300, false);
    if (left.length > 0) left = read_rows(scan, left, 0, false);
    if (left.length > 0) left = read_rows(scan, left, 0, true);
    if (!left) return false;
    rows = left.bytes;
    for (size_t i = 0; i < left.length / sizeof(TextRow); i++) {
        if (rows[i].letters < SURELY_TEXT) continue;
        CGRect r = rows[i].box;
        [scan->unread addObject:[NSString stringWithFormat:
            @"{\"unread\":true,\"text\":\"\",\"x\":%.6f,\"y\":%.6f,\"w\":%.6f,\"h\":%.6f,\"tokens\":[]}",
            r.origin.x / scan->w, 1 - CGRectGetMaxY(r) / scan->h, r.size.width / scan->w, r.size.height / scan->h]];
    }
    return true;
}

// Adds line `i`. When there was more than one request, it says which one read the line.
static void append_line(NSMutableString *json, const OcrScan *scan, size_t i, bool other) {
    if (json.length > 1) [json appendString:@","];
    if (scan->requests < 2) {
        [json appendString:scan->json[i]];
        return;
    }
    [json appendFormat:@"{\"part\":%u,\"nr\":%zu,\"other\":%s,", scan->lines[i].request, i, other ? "true" : "false"];
    [json appendString:[scan->json[i] substringFromIndex:1]];
}

// The merged lines as JSON, then the other readings of them. The caller frees it. NULL when memory runs out.
static char *merged_json(const OcrScan *scan) {
    size_t *keep = calloc(scan->count + 1, sizeof(*keep));
    if (!keep) return NULL;
    size_t kept = 0;
    if (!spatter_ocr_merge(scan->lines, scan->count, scan->h, keep, &kept)) {
        free(keep);
        return NULL;
    }
    NSMutableString *json = [NSMutableString stringWithString:@"["];
    NSMutableIndexSet *others = [NSMutableIndexSet indexSetWithIndexesInRange:NSMakeRange(0, scan->count)];
    for (size_t i = 0; i < kept; i++) {
        append_line(json, scan, keep[i], false);
        [others removeIndex:keep[i]];
    }
    free(keep);
    for (NSUInteger i = others.firstIndex; i != NSNotFound; i = [others indexGreaterThanIndex:i]) {
        append_line(json, scan, i, true);
    }
    for (NSString *row in scan->unread) {
        if (json.length > 1) [json appendString:@","];
        [json appendString:row];
    }
    [json appendString:@"]"];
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
            .json = [NSMutableArray array], .texts = [NSMutableArray array], .unread = [NSMutableArray array],
        };
        if (!scan.colors) return NULL;
        uint32_t tiles = spatter_ocr_tile_count(scan.w, scan.h);
        bool ok = true;
        // The rows are looked for meanwhile, so that takes almost no extra time.
        __block NSData *rows = nil;
        const OcrScan seen = scan;
        dispatch_group_t looking = dispatch_group_create();
        dispatch_group_async(looking, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            @autoreleasepool { rows = find_all_rows(&seen); }
        });
        for (uint32_t i = 0; ok && i < tiles; i++) {
            ok = read_tile_or_halves(&scan, spatter_ocr_tile_at(scan.w, scan.h, i));
        }
        if (ok && tiles > 1) ok = (!is_current || is_current()) && read_whole(&scan);
        dispatch_group_wait(looking, DISPATCH_TIME_FOREVER);
        ok = ok && rows && read_missed_rows(&scan, rows);
        // No lines at all, but text in the image: the scan failed, the image is not clean.
        if (scan.count == 0 && (scan.unread_text || scan.unread.count > 0)) ok = false;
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

