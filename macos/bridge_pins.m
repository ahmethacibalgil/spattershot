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

    NSScreen *scr = s.panel.screen ?: spatter_active_cocoa_screen();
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
        spatter_style_hud_button_title(
            self.btnOpacity,
            [NSString stringWithFormat:@"%d%%", pct],
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92],
            [NSColor whiteColor],
            10.5
        );
    }
}

- (void)onPinCopy:(id)sender { (void)sender; spatter_overlay_emit(SPATTER_OV_PIN_COPY, self.pinId); }
- (void)onPinSave:(id)sender { (void)sender; spatter_overlay_emit(SPATTER_OV_PIN_SAVE, self.pinId); }
- (void)onPinEdit:(id)sender { (void)sender; spatter_overlay_emit(SPATTER_OV_PIN_EDIT, self.pinId); }

- (void)onPinOpacity:(id)sender {
    (void)sender;
    if (self.opacity > 0.90) [self adjustOpacity:0.80];
    else if (self.opacity > 0.70) [self adjustOpacity:0.60];
    else if (self.opacity > 0.45) [self adjustOpacity:0.35];
    else [self adjustOpacity:1.00];
}

- (void)onPinClose:(id)sender {
    (void)sender;
    spatter_overlay_emit(SPATTER_OV_PIN_CLOSE, self.pinId);
}
@end

uint64_t spatter_pin_create(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t privacy_shield) {
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4ULL) return 0ULL;
    NSData *imgCopy = [NSData dataWithBytes:rgba_ptr length:(NSUInteger)(w * h * 4ULL)];
    __block uint64_t created_id = 0ULL;

    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
        if (!g_pin_slots) g_pin_slots = [NSMutableArray arrayWithCapacity:SPATTER_MAX_PINS];
        if (g_pin_slots.count >= SPATTER_MAX_PINS) return;

        NSImage *img = spatter_rgba_to_nsimage((const uint8_t *)imgCopy.bytes, (uint64_t)imgCopy.length, w, h);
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

        NSScreen *scr = spatter_active_cocoa_screen();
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

        NSButton *bCopy = spatter_make_hud_button(@"Copy", NSMakeRect(4.0, 3.0, 42.0, 22.0), slot, @selector(onPinCopy:),
            [NSColor colorWithSRGBRed:0.20 green:0.46 blue:0.94 alpha:0.95], [NSColor whiteColor], 10.5);
        NSButton *bSave = spatter_make_hud_button(@"Save", NSMakeRect(49.0, 3.0, 42.0, 22.0), slot, @selector(onPinSave:),
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92], [NSColor whiteColor], 10.5);
        NSButton *bEdit = spatter_make_hud_button(@"Edit", NSMakeRect(94.0, 3.0, 40.0, 22.0), slot, @selector(onPinEdit:),
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92], [NSColor whiteColor], 10.5);
        NSButton *bOpac = spatter_make_hud_button(@"100%", NSMakeRect(137.0, 3.0, 44.0, 22.0), slot, @selector(onPinOpacity:),
            [NSColor colorWithSRGBRed:0.18 green:0.20 blue:0.26 alpha:0.92], [NSColor whiteColor], 10.5);
        NSButton *bClose = spatter_make_hud_button(@"×", NSMakeRect(184.0, 3.0, 28.0, 22.0), slot, @selector(onPinClose:),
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
    spatter_run_on_main_sync(^{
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
    spatter_run_on_main_sync(^{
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
    spatter_run_on_main_sync(^{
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
    spatter_run_on_main_sync(^{
        count = g_pin_slots ? (uint32_t)g_pin_slots.count : 0u;
    });
    return count;
}

void spatter_pins_set_privacy(uint32_t privacy_shield) {
    spatter_run_on_main_sync(^{
        if (!g_pin_slots) return;
        NSWindowSharingType st = (privacy_shield != 0u) ? NSWindowSharingNone : NSWindowSharingReadOnly;
        for (SpatterPinSlot *s in g_pin_slots) {
            if (s.panel) s.panel.sharingType = st;
        }
    });
}

