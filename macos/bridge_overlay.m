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

static NSPanel *g_qa_panel = nil;
static NSPanel *g_qa_radial_panel = nil;
static uint32_t g_qa_style = 1u; // 1 = Radial (default), 0 = Corner Card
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

@interface SpatterRadialQaPanel : NSPanel
@end

@implementation SpatterRadialQaPanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

@interface SpatterRadialQaView : NSView
@property (nonatomic, strong) SpatterQaThumbView *thumbView;
@property (nonatomic, strong) NSTextField *badgeLabel;
@property (nonatomic, strong) NSView *badgePill;
@property (nonatomic, strong) NSTrackingArea *hoverArea;
- (void)applyBadgeText:(NSString *)badge;
- (void)onQaCopy:(id)sender;
- (void)onQaSave:(id)sender;
- (void)onQaEdit:(id)sender;
- (void)onQaPin:(id)sender;
- (void)onQaOcr:(id)sender;
- (void)onQaDel:(id)sender;
@end

@implementation SpatterRadialQaView
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        CGFloat size = frame.size.width;
        CGFloat cx = size * 0.5;
        CGFloat cy = size * 0.5;

        // Translucent outer ring backdrop
        NSView *ring = [[NSView alloc] initWithFrame:NSMakeRect(10.0, 10.0, size - 20.0, size - 20.0)];
        ring.wantsLayer = YES;
        ring.layer.cornerRadius = (size - 20.0) * 0.5;
        ring.layer.backgroundColor = [NSColor colorWithSRGBRed:0.06 green:0.07 blue:0.10 alpha:0.86].CGColor;
        ring.layer.borderWidth = 1.2;
        ring.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.16].CGColor;
        [self addSubview:ring];

        // Center circular thumbnail preview (96x96)
        CGFloat thumbSize = 96.0;
        self.thumbView = [[SpatterQaThumbView alloc] initWithFrame:NSMakeRect(cx - thumbSize * 0.5, cy - thumbSize * 0.5 + 8.0, thumbSize, thumbSize)];
        self.thumbView.imageScaling = NSImageScaleProportionallyUpOrDown;
        self.thumbView.wantsLayer = YES;
        self.thumbView.layer.cornerRadius = thumbSize * 0.5;
        self.thumbView.layer.masksToBounds = YES;
        self.thumbView.layer.borderWidth = 2.0;
        self.thumbView.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.28].CGColor;
        self.thumbView.layer.backgroundColor = [NSColor colorWithSRGBRed:0.05 green:0.055 blue:0.075 alpha:1.0].CGColor;
        self.thumbView.toolTip = @"Click or press E to edit";
        [self addSubview:self.thumbView];

        // Compact status badge pill under center thumbnail
        self.badgePill = [[NSView alloc] initWithFrame:NSMakeRect(cx - 54.0, cy - thumbSize * 0.5 - 14.0, 108.0, 20.0)];
        self.badgePill.wantsLayer = YES;
        self.badgePill.layer.cornerRadius = 10.0;
        self.badgePill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.14 green:0.20 blue:0.28 alpha:0.95].CGColor;
        [self addSubview:self.badgePill];

        self.badgeLabel = [[NSTextField alloc] initWithFrame:NSMakeRect(6.0, 2.0, 96.0, 15.0)];
        self.badgeLabel.bezeled = NO;
        self.badgeLabel.drawsBackground = NO;
        self.badgeLabel.editable = NO;
        self.badgeLabel.selectable = NO;
        self.badgeLabel.alignment = NSTextAlignmentCenter;
        self.badgeLabel.font = [NSFont systemFontOfSize:10.0 weight:NSFontWeightSemibold];
        self.badgeLabel.textColor = [NSColor colorWithSRGBRed:0.86 green:0.92 blue:0.99 alpha:1.0];
        self.badgeLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.badgePill addSubview:self.badgeLabel];

        // 6 radial action nodes around center (hexagonal orbit)
        NSArray<NSString *> *titles = @[@"Copy\nC", @"Save\nS", @"OCR\nO", @"Edit\nE", @"Pin\nP", @"Del\n⌫"];
        SEL actions[6] = {
            @selector(onQaCopy:),
            @selector(onQaSave:),
            @selector(onQaOcr:),
            @selector(onQaEdit:),
            @selector(onQaPin:),
            @selector(onQaDel:)
        };
        CGFloat anglesDeg[6] = { 90.0, 30.0, -30.0, -90.0, -150.0, 150.0 };
        CGFloat orbitR = 104.0;
        CGFloat nodeSize = 54.0;

        for (int i = 0; i < 6; i++) {
            double rad = anglesDeg[i] * M_PI / 180.0;
            CGFloat bx = cx + (CGFloat)cos(rad) * orbitR - nodeSize * 0.5;
            CGFloat by = cy + (CGFloat)sin(rad) * orbitR - nodeSize * 0.5;
            NSColor *bg = (i == 0)
                ? [NSColor colorWithSRGBRed:0.20 green:0.46 blue:0.96 alpha:0.96]
                : (i == 5
                    ? [NSColor colorWithSRGBRed:0.62 green:0.16 blue:0.20 alpha:0.92]
                    : [NSColor colorWithSRGBRed:0.16 green:0.18 blue:0.24 alpha:0.94]);

            NSButton *btn = spatter_make_hud_button(titles[i], NSMakeRect(bx, by, nodeSize, nodeSize), self, actions[i], bg, [NSColor whiteColor], 10.5);
            btn.layer.cornerRadius = nodeSize * 0.5;
            btn.layer.borderWidth = 1.0;
            btn.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.20].CGColor;
            [self addSubview:btn];
        }
    }
    return self;
}

- (BOOL)acceptsFirstResponder { return YES; }

- (void)keyDown:(NSEvent *)event {
    if (g_qa_id == 0ULL) return;
    unsigned short keyCode = event.keyCode;
    if (keyCode == 53u) { // Esc
        spatter_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_id);
        return;
    }
    if (keyCode == 51u || keyCode == 117u) { // Backspace / Forward Delete
        spatter_overlay_emit(SPATTER_OV_QA_DELETE, g_qa_id);
        return;
    }
    NSString *ch = [event.charactersIgnoringModifiers lowercaseString];
    if ([ch isEqualToString:@"c"]) spatter_overlay_emit(SPATTER_OV_QA_COPY, g_qa_id);
    else if ([ch isEqualToString:@"s"]) spatter_overlay_emit(SPATTER_OV_QA_SAVE, g_qa_id);
    else if ([ch isEqualToString:@"o"]) spatter_overlay_emit(SPATTER_OV_QA_OCR, g_qa_id);
    else if ([ch isEqualToString:@"e"]) spatter_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id);
    else if ([ch isEqualToString:@"p"]) spatter_overlay_emit(SPATTER_OV_QA_PIN, g_qa_id);
    else [super keyDown:event];
}

- (void)mouseDown:(NSEvent *)event {
    (void)event;
    if (g_qa_id > 0ULL) {
        spatter_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_id);
    }
}

- (void)applyBadgeText:(NSString *)badge {
    NSString *txt = (badge && badge.length > 0) ? badge : @"Clean";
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

- (void)onQaCopy:(id)sender { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_COPY, g_qa_id); }
- (void)onQaSave:(id)sender { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_SAVE, g_qa_id); }
- (void)onQaEdit:(id)sender { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id); }
- (void)onQaPin:(id)sender  { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_PIN, g_qa_id); }
- (void)onQaOcr:(id)sender  { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_OCR, g_qa_id); }
- (void)onQaDel:(id)sender  { (void)sender; if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_DELETE, g_qa_id); }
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
        : @"Clean";

    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
        NSImage *img = spatter_rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;

        NSWindowSharingType sharing = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;

        if (g_qa_style == 1u) {
            // Radial menu centered at current mouse location, clamped inside active screen's visibleFrame.
            if (g_qa_panel) [g_qa_panel orderOut:nil];
            const CGFloat dim = 300.0;
            NSPoint mouse = [NSEvent mouseLocation];
            NSScreen *targetScr = spatter_active_cocoa_screen();
            for (NSScreen *s in [NSScreen screens]) {
                if (NSPointInRect(mouse, s.frame)) { targetScr = s; break; }
            }
            NSRect vis = targetScr ? targetScr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
            CGFloat fx = mouse.x - dim * 0.5;
            CGFloat fy = mouse.y - dim * 0.5;
            if (fx < vis.origin.x + 8.0) fx = vis.origin.x + 8.0;
            if (fx + dim > vis.origin.x + vis.size.width - 8.0) fx = vis.origin.x + vis.size.width - dim - 8.0;
            if (fy < vis.origin.y + 8.0) fy = vis.origin.y + 8.0;
            if (fy + dim > vis.origin.y + vis.size.height - 8.0) fy = vis.origin.y + vis.size.height - dim - 8.0;
            NSRect frame = NSMakeRect(fx, fy, dim, dim);

            if (!g_qa_radial_panel) {
                g_qa_radial_panel = [[SpatterRadialQaPanel alloc]
                    initWithContentRect:frame
                              styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                                backing:NSBackingStoreBuffered
                                  defer:NO];
                g_qa_radial_panel.level = NSFloatingWindowLevel;
                g_qa_radial_panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
                g_qa_radial_panel.opaque = NO;
                g_qa_radial_panel.backgroundColor = [NSColor clearColor];
                g_qa_radial_panel.hasShadow = YES;
                g_qa_radial_panel.hidesOnDeactivate = NO;
                g_qa_radial_panel.releasedWhenClosed = NO;
                g_qa_radial_panel.contentView = [[SpatterRadialQaView alloc] initWithFrame:NSMakeRect(0.0, 0.0, dim, dim)];
            } else {
                [g_qa_radial_panel setFrame:frame display:NO];
            }

            g_qa_radial_panel.sharingType = sharing;
            SpatterRadialQaView *rv = (SpatterRadialQaView *)g_qa_radial_panel.contentView;
            rv.thumbView.image = img;
            [rv applyBadgeText:badgeStr];
            [g_qa_radial_panel makeKeyAndOrderFront:nil];
            [g_qa_radial_panel makeFirstResponder:rv];
        } else {
            if (g_qa_radial_panel) [g_qa_radial_panel orderOut:nil];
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

            g_qa_panel.sharingType = sharing;
            SpatterQaCardView *card = (SpatterQaCardView *)g_qa_panel.contentView;
            card.thumbView.image = img;
            [card applyBadgeText:badgeStr];
            [g_qa_panel orderFrontRegardless];
        }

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
        : @"Clean";

    spatter_run_on_main_sync(^{
        if (g_qa_id == 0ULL) return;
        NSImage *img = spatter_rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
        if (!img) return;
        if (g_qa_radial_panel && g_qa_radial_panel.isVisible) {
            SpatterRadialQaView *rv = (SpatterRadialQaView *)g_qa_radial_panel.contentView;
            rv.thumbView.image = img;
            [rv applyBadgeText:badgeStr];
            out_id = g_qa_id;
        } else if (g_qa_panel && g_qa_panel.isVisible) {
            SpatterQaCardView *card = (SpatterQaCardView *)g_qa_panel.contentView;
            card.thumbView.image = img;
            [card applyBadgeText:badgeStr];
            out_id = g_qa_id;
        }
    });
    return out_id;
}

void spatter_qa_close(void) {
    spatter_run_on_main_sync(^{
        g_qa_id = 0ULL;
        if (g_qa_panel) {
            [g_qa_panel orderOut:nil];
        }
        if (g_qa_radial_panel) {
            [g_qa_radial_panel orderOut:nil];
        }
    });
}

void spatter_qa_set_privacy(uint32_t privacy_shield) {
    spatter_run_on_main_sync(^{
        NSWindowSharingType sharing = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;
        if (g_qa_panel) {
            g_qa_panel.sharingType = sharing;
        }
        if (g_qa_radial_panel) {
            g_qa_radial_panel.sharingType = sharing;
        }
    });
}

void spatter_qa_set_style(uint32_t style) {
    spatter_run_on_main_sync(^{
        g_qa_style = (style == 0u) ? 0u : 1u;
    });
}

// ---- Non-activating Floating HUD Toast Pill (visible when editor window is hidden) ----

static NSPanel *g_toast_panel = nil;
static NSTextField *g_toast_label = nil;
static uint64_t g_toast_seq = 0ULL;

void spatter_hud_toast_show(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t duration_ms) {
    if (!utf8_ptr || utf8_len == 0ULL) return;
    NSString *msg = [[NSString alloc] initWithBytes:utf8_ptr length:(NSUInteger)utf8_len encoding:NSUTF8StringEncoding];
    if (!msg || msg.length == 0) return;
    uint32_t dur = (duration_ms < 600u) ? 2400u : (duration_ms > 8000u ? 8000u : duration_ms);

    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
        NSDictionary *attrs = @{
            NSFontAttributeName: [NSFont systemFontOfSize:13.0 weight:NSFontWeightSemibold],
            NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.95 green:0.97 blue:1.0 alpha:1.0],
        };
        NSSize ts = [msg sizeWithAttributes:attrs];
        CGFloat pw = fmin(fmax(ts.width + 36.0, 160.0), 540.0);
        CGFloat ph = 38.0;

        NSScreen *scr = spatter_active_cocoa_screen();
        NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
        CGFloat fx = vis.origin.x + (vis.size.width - pw) * 0.5;
        CGFloat fy = vis.origin.y + vis.size.height - ph - 26.0;
        NSRect frame = NSMakeRect(fx, fy, pw, ph);

        if (!g_toast_panel) {
            g_toast_panel = [[NSPanel alloc]
                initWithContentRect:frame
                          styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                            backing:NSBackingStoreBuffered
                              defer:NO];
            g_toast_panel.level = NSStatusWindowLevel;
            g_toast_panel.collectionBehavior = (NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary);
            g_toast_panel.opaque = NO;
            g_toast_panel.backgroundColor = [NSColor clearColor];
            g_toast_panel.hasShadow = YES;
            g_toast_panel.ignoresMouseEvents = YES;
            g_toast_panel.hidesOnDeactivate = NO;
            g_toast_panel.releasedWhenClosed = NO;

            NSView *bg = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, pw, ph)];
            bg.wantsLayer = YES;
            bg.layer.cornerRadius = 19.0;
            bg.layer.backgroundColor = [NSColor colorWithSRGBRed:0.07 green:0.08 blue:0.12 alpha:0.92].CGColor;
            bg.layer.borderWidth = 1.0;
            bg.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.18].CGColor;
            g_toast_panel.contentView = bg;

            g_toast_label = [[NSTextField alloc] initWithFrame:NSMakeRect(18.0, 10.0, pw - 36.0, 18.0)];
            g_toast_label.bezeled = NO;
            g_toast_label.drawsBackground = NO;
            g_toast_label.editable = NO;
            g_toast_label.selectable = NO;
            g_toast_label.alignment = NSTextAlignmentCenter;
            g_toast_label.lineBreakMode = NSLineBreakByTruncatingTail;
            [bg addSubview:g_toast_label];
        } else {
            [g_toast_panel setFrame:frame display:YES];
            g_toast_panel.contentView.frame = NSMakeRect(0.0, 0.0, pw, ph);
            g_toast_label.frame = NSMakeRect(18.0, 10.0, pw - 36.0, 18.0);
        }

        g_toast_label.attributedStringValue = [[NSAttributedString alloc] initWithString:msg attributes:attrs];
        [g_toast_panel orderFrontRegardless];

        uint64_t mySeq = ++g_toast_seq;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)dur * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            if (g_toast_seq == mySeq && g_toast_panel) {
                [g_toast_panel orderOut:nil];
            }
        });
    });
}

