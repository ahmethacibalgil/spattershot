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


// ---- Shared Helpers for Overlays, Picker & Pins ----

void spatter_run_on_main_sync(void (^block)(void)) {
    if ([NSThread isMainThread]) {
        block();
    } else {
        dispatch_sync(dispatch_get_main_queue(), block);
    }
}

void spatter_ensure_app_initialized_on_main(void) {
    [NSApplication sharedApplication];
}

NSScreen *spatter_active_cocoa_screen(void) {
    NSScreen *mainScr = [NSScreen mainScreen];
    if (mainScr) return mainScr;
    NSArray<NSScreen *> *screens = [NSScreen screens];
    if (screens.count > 0) return screens.firstObject;
    return nil;
}

CGFloat spatter_primary_display_height_cg(void) {
    CGRect b = CGDisplayBounds(CGMainDisplayID());
    if (b.size.height > 0.0) return b.size.height;
    NSArray<NSScreen *> *screens = [NSScreen screens];
    if (screens.count > 0 && screens.firstObject.frame.size.height > 0.0) {
        return screens.firstObject.frame.size.height;
    }
    return 900.0;
}

NSImage *spatter_rgba_to_nsimage(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384 || h > 16384) return nil;
    uint64_t expected = w * h * 4ULL;
    if (rgba_len < expected) return nil;

    NSData *owned = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)expected];
    if (!owned) return nil;

    CGColorSpaceRef cs = spatter_create_srgb_colorspace();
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

NSButton *spatter_make_hud_button(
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

void spatter_style_hud_button_title(NSButton *btn, NSString *title, NSColor *bgColor, NSColor *fgColor, CGFloat fontSize) {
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

void spatter_overlay_emit(uint32_t kind, uint64_t target_id) {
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

// ---- F1: Quick Access Overlay (Radial default + Corner Card option) ----

