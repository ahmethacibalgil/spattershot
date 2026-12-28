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
        CGFloat primaryH = spatter_primary_display_height_cg();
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
    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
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
    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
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

// Only Linux has work to do here: it keeps shielded pins hidden while it takes frames.
void spatter_scroll_session(uint32_t active) { (void)active; }

float spatter_primary_screen_height(void) { return (float)spatter_primary_display_height_cg(); }

uint32_t spatter_pointer_position(float *xy_out, uint64_t cap) {
    CGEventRef ev = CGEventCreate(NULL);
    if (!ev || !xy_out || cap < 2u) {
        if (ev) CFRelease(ev);
        return 0u;
    }
    CGPoint pt = CGEventGetLocation(ev);
    CFRelease(ev);
    xy_out[0] = (float)pt.x;
    xy_out[1] = (float)pt.y;
    return 1u;
}

// Direct RGBA screen capture stubs on macOS (app falls back to /usr/sbin/screencapture).
uint64_t spatter_capture_rect_begin(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    (void)x; (void)y; (void)w; (void)h;
    return 0u;
}
uint64_t spatter_capture_fullscreen_begin(uint32_t display_idx) {
    (void)display_idx;
    return 0u;
}
uint64_t spatter_capture_w(void) { return 0u; }
uint64_t spatter_capture_h(void) { return 0u; }
uint64_t spatter_capture_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_capture_free(void) {}
uint32_t spatter_select_window_rect(void) {
    return spatter_select_screen_rect();
}

