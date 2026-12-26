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
        spatter_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id);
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

        NSButton *closeBtn = spatter_make_hud_button(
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
            NSButton *b = spatter_make_hud_button(titles[i], NSMakeRect(x, 12.0, bw, 26.0), self, actions[i], bg, [NSColor whiteColor], 11.5);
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
    if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_HOVER_ENTER, g_qa_id);
}

- (void)mouseExited:(NSEvent *)event {
    (void)event;
    if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_HOVER_EXIT, g_qa_id);
}

- (void)onQaCopy:(id)sender    { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_COPY, g_qa_id); }
- (void)onQaSave:(id)sender    { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_SAVE, g_qa_id); }
- (void)onQaEdit:(id)sender    { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id); }
- (void)onQaPin:(id)sender     { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_PIN, g_qa_id); }
- (void)onQaOcr:(id)sender     { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_OCR, g_qa_id); }
- (void)onQaDel:(id)sender     { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_DELETE, g_qa_id); }
- (void)onQaDismiss:(id)sender { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_id); }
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

    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
        NSImage *img = spatter_rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;

        NSScreen *scr = spatter_active_cocoa_screen();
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

    spatter_run_on_main_sync(^{
        if (!g_qa_panel || g_qa_id == 0ULL) return;
        NSImage *img = spatter_rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;
        SpatterQaCardView *card = (SpatterQaCardView *)g_qa_panel.contentView;
        card.thumbView.image = img;
        [card applyBadgeText:badgeStr];
        out_id = g_qa_id;
    });
    return out_id;
}

void spatter_qa_close(void) {
    spatter_run_on_main_sync(^{
        g_qa_id = 0ULL;
        if (g_qa_panel) {
            [g_qa_panel orderOut:nil];
        }
    });
}

void spatter_qa_set_privacy(uint32_t privacy_shield) {
    spatter_run_on_main_sync(^{
        if (g_qa_panel) {
            g_qa_panel.sharingType = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;
        }
    });
}

