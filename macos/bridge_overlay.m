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

/// Reports a quick menu key to Blood. Returns NO for keys that cannot be a shortcut.
static BOOL qa_emit_key(NSEvent *event) {
    if (g_qa_id == 0ULL) return NO;
    if (event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption)) return NO;
    uint32_t key = 0u;
    switch (event.keyCode) {
        case 53: key = 27u; break;            // Escape
        case 51: case 117: key = 127u; break; // Backspace, forward Delete
        case 36: case 76: key = 13u; break;   // Return, keypad Enter
        default: {
            NSString *ch = [event.charactersIgnoringModifiers lowercaseString];
            unichar c = ch.length == 1 ? [ch characterAtIndex:0] : 0;
            if (c < 'a' || c > 'z') return NO;
            key = (uint32_t)c;
        }
    }
    if (!event.isARepeat) spatter_overlay_emit(SPATTER_OV_QA_KEY | key, g_qa_id);
    return YES;
}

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
@property (nonatomic, assign) NSInteger hoveredIndex;
- (void)applyBadgeText:(NSString *)badge;
- (NSInteger)sliceIndexAtPoint:(NSPoint)pt;
- (void)emitSliceIndex:(NSInteger)idx;
@end

static NSBezierPath *radial_wedge_path(CGPoint center, CGFloat rInner, CGFloat rOuter, CGFloat startDeg, CGFloat endDeg) {
    NSBezierPath *p = [NSBezierPath bezierPath];
    [p appendBezierPathWithArcWithCenter:center radius:rOuter startAngle:startDeg endAngle:endDeg clockwise:NO];
    [p appendBezierPathWithArcWithCenter:center radius:rInner startAngle:endDeg endAngle:startDeg clockwise:YES];
    [p closePath];
    return p;
}

@implementation SpatterRadialQaView
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.hoveredIndex = -1;
        CGFloat size = frame.size.width;
        CGFloat cx = size * 0.5;
        CGFloat cy = size * 0.5;

        // Center circular thumbnail preview (98x98) floating cleanly inside the donut hole
        CGFloat thumbSize = 98.0;
        self.thumbView = [[SpatterQaThumbView alloc] initWithFrame:NSMakeRect(cx - thumbSize * 0.5, cy - thumbSize * 0.5, thumbSize, thumbSize)];
        self.thumbView.imageScaling = NSImageScaleProportionallyUpOrDown;
        self.thumbView.wantsLayer = YES;
        self.thumbView.layer.cornerRadius = thumbSize * 0.5;
        self.thumbView.layer.masksToBounds = YES;
        self.thumbView.layer.borderWidth = 2.0;
        self.thumbView.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.32].CGColor;
        self.thumbView.layer.backgroundColor = [NSColor colorWithSRGBRed:0.06 green:0.07 blue:0.10 alpha:1.0].CGColor;
        self.thumbView.toolTip = @"Click or press E to edit";
        [self addSubview:self.thumbView];

        // Compact status badge pill tucked along the bottom rim of the center preview
        self.badgePill = [[NSView alloc] initWithFrame:NSMakeRect(cx - 48.0, cy - thumbSize * 0.5 - 5.0, 96.0, 19.0)];
        self.badgePill.wantsLayer = YES;
        self.badgePill.layer.cornerRadius = 9.5;
        self.badgePill.layer.borderWidth = 1.0;
        self.badgePill.layer.borderColor = [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.18].CGColor;
        self.badgePill.layer.backgroundColor = [NSColor colorWithSRGBRed:0.10 green:0.14 blue:0.20 alpha:0.96].CGColor;
        [self addSubview:self.badgePill];

        self.badgeLabel = [[NSTextField alloc] initWithFrame:NSMakeRect(5.0, 2.0, 86.0, 14.0)];
        self.badgeLabel.bezeled = NO;
        self.badgeLabel.drawsBackground = NO;
        self.badgeLabel.editable = NO;
        self.badgeLabel.selectable = NO;
        self.badgeLabel.alignment = NSTextAlignmentCenter;
        self.badgeLabel.font = [NSFont systemFontOfSize:9.5 weight:NSFontWeightSemibold];
        self.badgeLabel.textColor = [NSColor colorWithSRGBRed:0.86 green:0.92 blue:0.99 alpha:1.0];
        self.badgeLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        [self.badgePill addSubview:self.badgeLabel];
    }
    return self;
}

- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstResponder { return YES; }

// 6 pie slices form the ring directly (CCW degrees):
// 0: Copy [60..120], 1: Save [0..60], 2: OCR [300..360], 3: Edit [240..300], 4: Pin [180..240], 5: Del [120..180]
- (NSInteger)sliceIndexAtPoint:(NSPoint)pt {
    CGFloat cx = self.bounds.size.width * 0.5;
    CGFloat cy = self.bounds.size.height * 0.5;
    CGFloat dx = pt.x - cx;
    CGFloat dy = pt.y - cy;
    CGFloat dist = hypot(dx, dy);
    if (dist < 56.0 || dist > 148.0) return -1;
    double deg = atan2(dy, dx) * 180.0 / M_PI;
    if (deg < 0.0) deg += 360.0;
    if (deg >= 60.0 && deg < 120.0) return 0;  // Copy (top)
    if (deg >= 0.0 && deg < 60.0) return 1;    // Save (top-right)
    if (deg >= 300.0 && deg < 360.0) return 2; // OCR (bottom-right)
    if (deg >= 240.0 && deg < 300.0) return 3; // Edit (bottom)
    if (deg >= 180.0 && deg < 240.0) return 4; // Pin (bottom-left)
    return 5;                                  // Del (top-left, 120..180)
}

- (void)emitSliceIndex:(NSInteger)idx {
    if (g_qa_id == 0ULL) return;
    switch (idx) {
        case 0: spatter_overlay_emit(SPATTER_OV_QA_COPY, g_qa_id); break;
        case 1: spatter_overlay_emit(SPATTER_OV_QA_SAVE, g_qa_id); break;
        case 2: spatter_overlay_emit(SPATTER_OV_QA_OCR, g_qa_id); break;
        case 3: spatter_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_id); break;
        case 4: spatter_overlay_emit(SPATTER_OV_QA_PIN, g_qa_id); break;
        case 5: spatter_overlay_emit(SPATTER_OV_QA_DELETE, g_qa_id); break;
        default: break;
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [[NSColor clearColor] setFill];
    NSRectFillUsingOperation(self.bounds, NSCompositingOperationCopy);

    CGFloat cx = self.bounds.size.width * 0.5;
    CGFloat cy = self.bounds.size.height * 0.5;
    CGPoint center = CGPointMake(cx, cy);

    const CGFloat startAngles[6] = { 60.0, 0.0, 300.0, 240.0, 180.0, 120.0 };
    const CGFloat gapDeg = 1.6;
    NSArray<NSString *> *labels = @[@"Copy", @"Save", @"OCR", @"Edit", @"Pin", @"Del"];
    NSArray<NSString *> *keys = @[@"C", @"S", @"O", @"E", @"P", @"⌫"];

    CGContextRef ctx = [NSGraphicsContext currentContext].CGContext;
    BOOL anyHovered = (self.hoveredIndex >= 0 && self.hoveredIndex < 6);
    for (int i = 0; i < 6; i++) {
        BOOL hovered = (self.hoveredIndex == i);
        CGFloat rInner = hovered ? 56.0 : 60.0;
        CGFloat rOuter = hovered ? 148.0 : 132.0;
        CGFloat a0 = startAngles[i] + gapDeg;
        CGFloat a1 = startAngles[i] + 60.0 - gapDeg;
        NSBezierPath *wedge = radial_wedge_path(center, rInner, rOuter, a0, a1);

        CGFloat dimScale = (anyHovered && !hovered) ? 0.72 : 1.0;
        NSColor *fillCol;
        NSColor *strokeCol;
        if (i == 0) {
            fillCol = hovered
                ? [NSColor colorWithSRGBRed:0.23 green:0.51 blue:0.96 alpha:0.98]
                : [NSColor colorWithSRGBRed:0.15 green:0.35 blue:0.70 alpha:(0.92 * dimScale)];
            strokeCol = [NSColor colorWithSRGBRed:0.58 green:0.78 blue:1.0 alpha:(hovered ? 0.90 : 0.40 * dimScale)];
        } else if (i == 5) {
            fillCol = hovered
                ? [NSColor colorWithSRGBRed:0.82 green:0.20 blue:0.26 alpha:0.98]
                : [NSColor colorWithSRGBRed:0.36 green:0.11 blue:0.15 alpha:(0.92 * dimScale)];
            strokeCol = [NSColor colorWithSRGBRed:1.0 green:0.52 blue:0.56 alpha:(hovered ? 0.90 : 0.35 * dimScale)];
        } else {
            fillCol = hovered
                ? [NSColor colorWithSRGBRed:0.20 green:0.25 blue:0.36 alpha:0.98]
                : [NSColor colorWithSRGBRed:0.09 green:0.11 blue:0.16 alpha:(0.92 * dimScale)];
            strokeCol = hovered
                ? [NSColor colorWithSRGBRed:0.65 green:0.78 blue:1.0 alpha:0.78]
                : [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:(0.16 * dimScale)];
        }

        CGContextSaveGState(ctx);
        if (hovered) {
            NSShadow *sh = [[NSShadow alloc] init];
            sh.shadowBlurRadius = 14.0;
            sh.shadowOffset = NSMakeSize(0, -2.0);
            sh.shadowColor = [NSColor colorWithSRGBRed:0.0 green:0.0 blue:0.0 alpha:0.55];
            [sh set];
        }
        [fillCol setFill];
        [wedge fill];
        CGContextRestoreGState(ctx);

        [strokeCol setStroke];
        wedge.lineWidth = hovered ? 1.8 : 1.0;
        [wedge stroke];

        // Label + key shortcut positioned cleanly along the slice bisector
        double midRad = (double)(startAngles[i] + 30.0) * M_PI / 180.0;
        CGFloat labelR = (rInner + rOuter) * 0.5 + (hovered ? 2.0 : 0.0);
        CGFloat lx = cx + (CGFloat)cos(midRad) * labelR;
        CGFloat ly = cy + (CGFloat)sin(midRad) * labelR;

        NSDictionary *lblAttrs = @{
            NSFontAttributeName: [NSFont systemFontOfSize:(hovered ? 12.5 : 11.5) weight:NSFontWeightSemibold],
            NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.96 green:0.98 blue:1.0 alpha:(hovered ? 1.0 : 0.90 * dimScale)],
        };
        NSDictionary *keyAttrs = @{
            NSFontAttributeName: [NSFont monospacedSystemFontOfSize:9.5 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.78 green:0.86 blue:0.98 alpha:(hovered ? 0.95 : 0.62 * dimScale)],
        };
        NSSize ls = [labels[i] sizeWithAttributes:lblAttrs];
        NSSize ks = [keys[i] sizeWithAttributes:keyAttrs];
        [labels[i] drawAtPoint:NSMakePoint(lx - ls.width * 0.5, ly - 1.0) withAttributes:lblAttrs];
        [keys[i] drawAtPoint:NSMakePoint(lx - ks.width * 0.5, ly - ks.height - 1.0) withAttributes:keyAttrs];
    }
}

- (void)mouseMoved:(NSEvent *)event {
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    NSInteger idx = [self sliceIndexAtPoint:pt];
    if (idx != self.hoveredIndex) {
        self.hoveredIndex = idx;
        [self setNeedsDisplay:YES];
    }
}

- (void)keyDown:(NSEvent *)event {
    if (!qa_emit_key(event)) [super keyDown:event];
}

- (void)mouseDown:(NSEvent *)event {
    if (g_qa_id == 0ULL) return;
    NSPoint pt = [self convertPoint:event.locationInWindow fromView:nil];
    NSInteger idx = [self sliceIndexAtPoint:pt];
    if (idx >= 0) {
        [self emitSliceIndex:idx];
    } else {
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
             options:(NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved | NSTrackingActiveAlways | NSTrackingInVisibleRect)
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
    if (self.hoveredIndex != -1) {
        self.hoveredIndex = -1;
        [self setNeedsDisplay:YES];
    }
    if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_HOVER_EXIT, g_qa_id);
}
@end

@interface SpatterQaCardView : NSView
@property (nonatomic, assign) BOOL pointerInside;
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
- (BOOL)acceptsFirstResponder { return YES; }

- (void)keyDown:(NSEvent *)event {
    if (!self.pointerInside || !qa_emit_key(event)) [super keyDown:event];
}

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
        NSArray<NSString *> *titles = @[@"Copy", @"Save", @"Edit", @"Pin", @"OCR", @"Del"];
        NSArray<NSString *> *keys = @[@"C", @"S", @"E", @"P", @"O", @"⌫"];
        NSArray<NSString *> *tips = @[@"Copy the image", @"Save to a file", @"Open in the editor", @"Pin on screen", @"Copy the text in the image", @"Delete this capture"];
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
            NSButton *b = spatter_make_hud_button(titles[i], NSMakeRect(x, 12.0, bw, 26.0), self, actions[i], bg, [NSColor whiteColor], 11.0);
            NSMutableAttributedString *t = [b.attributedTitle mutableCopy];
            [t appendAttributedString:[[NSAttributedString alloc] initWithString:[@" " stringByAppendingString:keys[i]] attributes:@{
                NSFontAttributeName: [NSFont systemFontOfSize:9.0 weight:NSFontWeightMedium],
                NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:0.78 green:0.86 blue:0.98 alpha:0.75],
            }]];
            b.attributedTitle = t;
            b.toolTip = tips[i];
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
    // The card waits in a corner while the user keeps working, so it takes keys only under the pointer.
    self.pointerInside = YES;
    [self.window makeKeyWindow];
    [self.window makeFirstResponder:self];
    if (g_qa_id > 0ULL) spatter_overlay_emit(SPATTER_OV_QA_HOVER_ENTER, g_qa_id);
}

- (void)mouseExited:(NSEvent *)event {
    (void)event;
    self.pointerInside = NO;
    if (self.window.isKeyWindow) {
        // Reordering hands the keyboard back to the window that had it before.
        [self.window orderOut:nil];
        [self.window orderFrontRegardless];
    }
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
            const CGFloat dim = 304.0;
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
                g_qa_radial_panel.acceptsMouseMovedEvents = YES;
                g_qa_radial_panel.hidesOnDeactivate = NO;
                g_qa_radial_panel.releasedWhenClosed = NO;
                g_qa_radial_panel.contentView = [[SpatterRadialQaView alloc] initWithFrame:NSMakeRect(0.0, 0.0, dim, dim)];
            } else {
                [g_qa_radial_panel setFrame:frame display:NO];
            }

            g_qa_radial_panel.sharingType = sharing;
            SpatterRadialQaView *rv = (SpatterRadialQaView *)g_qa_radial_panel.contentView;
            rv.thumbView.image = img;
            rv.hoveredIndex = -1;
            [rv setNeedsDisplay:YES];
            [rv applyBadgeText:badgeStr];
            [g_qa_radial_panel makeKeyAndOrderFront:nil];
            [g_qa_radial_panel makeFirstResponder:rv];
        } else {
            if (g_qa_radial_panel) [g_qa_radial_panel orderOut:nil];
            NSScreen *scr = spatter_active_cocoa_screen();
            NSRect vis = scr ? scr.visibleFrame : NSMakeRect(0.0, 0.0, 1440.0, 900.0);
            NSRect frame = NSMakeRect(vis.origin.x + 20.0, vis.origin.y + 20.0, 320.0, 244.0);

            if (!g_qa_panel) {
                g_qa_panel = [[SpatterRadialQaPanel alloc]
                    initWithContentRect:frame
                              styleMask:(NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel)
                                backing:NSBackingStoreBuffered
                                  defer:NO];
                g_qa_panel.level = NSFloatingWindowLevel;
                g_qa_panel.animationBehavior = NSWindowAnimationBehaviorNone;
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
            card.pointerInside = NO;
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
            rv.hoveredIndex = -1;
            [rv setNeedsDisplay:YES];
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

