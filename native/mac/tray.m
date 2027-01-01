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


// ---- Screen Recording Permission Check & Local Settings Link ----

uint32_t spatter_check_screen_permission(void) {
    if (@available(macOS 10.15, *)) {
        return CGPreflightScreenCaptureAccess() ? 1u : 0u;
    }
    return 1u;
}

uint32_t spatter_request_screen_permission(void) {
    if (@available(macOS 10.15, *)) {
        return CGRequestScreenCaptureAccess() ? 1u : 0u;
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

uint32_t spatter_prompt_screen_permission_alert(void) {
    __block uint32_t choice = 0u;
    spatter_run_on_main_sync(^{
        spatter_ensure_app_initialized_on_main();
        [NSApp activateIgnoringOtherApps:YES];
        NSAlert *alert = [[NSAlert alloc] init];
        alert.alertStyle = NSAlertStyleWarning;
        alert.messageText = @"Screen Recording Permission Required";
        NSString *bpath = [NSBundle mainBundle].bundlePath ?: @"SpatterShot.app";
        alert.informativeText = [NSString stringWithFormat:
            @"macOS reported Screen Recording permission is not active for this binary:\n%@\n\nIf you already enabled SpatterShot in System Settings, you may have an older copy listed or need to toggle it off/on after rebuilding. You can also try capturing directly.",
            bpath];
        [alert addButtonWithTitle:@"Open System Settings"];
        [alert addButtonWithTitle:@"Try Capture Anyway"];
        [alert addButtonWithTitle:@"Cancel"];
        NSModalResponse resp = [alert runModal];
        if (resp == NSAlertFirstButtonReturn) {
            // Register this exact binary in TCC before opening Settings.
            (void)spatter_request_screen_permission();
            spatter_open_screen_settings();
            choice = 1u;
        } else if (resp == NSAlertSecondButtonReturn) {
            choice = 2u;
        } else {
            choice = 0u;
        }
    });
    return choice;
}

void spatter_relaunch_self(void) {
    @autoreleasepool {
        NSString *bundlePath = [NSBundle mainBundle].bundlePath;
        if (!bundlePath || bundlePath.length == 0) return;
        // Release instance lock BEFORE spawning the replacement process so it starts cleanly.
        spatter_single_instance_release();
        NSString *target = [bundlePath hasSuffix:@".app"] ? bundlePath : [NSBundle mainBundle].executablePath;
        NSTask *task = [[NSTask alloc] init];
        if ([target hasSuffix:@".app"]) {
            task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/open"];
            task.arguments = @[@"-n", target];
        } else {
            task.executableURL = [NSURL fileURLWithPath:target];
            task.arguments = @[];
        }
        NSError *err = nil;
        if ([task launchAndReturnError:&err]) {
            spatter_run_on_main_sync(^{
                [NSApp terminate:nil];
            });
        }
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
            tray_emit(SPATTER_TRAY_FILE_ARRIVED);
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
    if (added) tray_emit(SPATTER_TRAY_FILE_ARRIVED);
}
@end

static SpatterTrayTarget *g_tray_target = nil;

// One target for the menu, the notifications, and the "Open With" event. None of them retains it,
// so replacing it would silently disconnect whatever was registered first.
static void ensure_tray_target(void) {
    if (!g_tray_target) g_tray_target = [[SpatterTrayTarget alloc] init];
}

static void register_open_documents_handler(void) {
    [[NSAppleEventManager sharedAppleEventManager]
        setEventHandler:g_tray_target
            andSelector:@selector(handleOpenDocumentsEvent:withReplyEvent:)
          forEventClass:kCoreEventClass
             andEventID:kAEOpenDocuments];
}

static void setup_status_item_on_main(void) {
    if (g_status_item != nil) return;
    ensure_tray_target();
    // AppKit installs its own "open documents" handler while the app finishes launching, so take it back here.
    if (g_open_event_installed) register_open_documents_handler();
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

uint32_t spatter_tray_visible(void) { return g_status_item != nil ? 1u : 0u; }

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
    if (!out_ptr) return 0ULL;
    os_unfair_lock_lock(&g_buf_lock);
    if (!g_clip_png) { os_unfair_lock_unlock(&g_buf_lock); return 0ULL; }
    uint64_t n = (uint64_t)g_clip_png.length;
    if (out_len < n) { os_unfair_lock_unlock(&g_buf_lock); return 0ULL; }
    memcpy(out_ptr, g_clip_png.bytes, (size_t)n);
    os_unfair_lock_unlock(&g_buf_lock);
    return n;
}

void spatter_clipboard_free(void) {
    os_unfair_lock_lock(&g_buf_lock);
    g_clip_png = nil;
    os_unfair_lock_unlock(&g_buf_lock);
}

// ---- Single-Instance Lock (Local Advisory Flock + Distributed Wake Notification) ----

uint32_t spatter_single_instance_acquire(void) {
    if (g_instance_lock_fd >= 0) return 1u;
    @autoreleasepool {
        NSString *home = NSHomeDirectory();
        NSString *cacheDir = [home stringByAppendingPathComponent:@".cache"];
        NSString *dir = [home stringByAppendingPathComponent:@".cache/spattershot"];
        if (mkdir([cacheDir fileSystemRepresentation], 0700) != 0 && errno != EEXIST) return 1u;
        if (mkdir([dir fileSystemRepresentation], 0700) != 0 && errno != EEXIST) return 1u;
        NSString *lockPath = [dir stringByAppendingPathComponent:@"instance.lock"];
        int fd = open([lockPath fileSystemRepresentation], O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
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

// Finder gives files to the running app itself, and acquire has already asked for the window.
uint32_t spatter_single_instance_hand_over(const uint8_t *path, uint64_t len) {
    (void)path;
    return len == 0 ? 1u : 0u;
}

// ---- Finder "Open With" / Dock Drop Handler ----

void spatter_install_open_file_handler(void) {
    if (g_open_event_installed) return;
    void (^work)(void) = ^{
        ensure_tray_target();
        register_open_documents_handler();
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
    os_unfair_lock_lock(&g_buf_lock);
    g_polled_file_bytes = nil;
    os_unfair_lock_unlock(&g_buf_lock);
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
    os_unfair_lock_lock(&g_buf_lock);
    g_picked_file_bytes = nil;
    os_unfair_lock_unlock(&g_buf_lock);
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


// ---- F5: NSPasteboard UTF-8 Text Write ----

uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient) {
    if (!utf8_ptr || utf8_len == 0ULL) return 0ULL;
    @autoreleasepool {
        NSString *text = [[NSString alloc] initWithBytes:utf8_ptr length:(NSUInteger)utf8_len encoding:NSUTF8StringEncoding];
        if (!text) return 0ULL;
        __block BOOL ok = NO;
        spatter_run_on_main_sync(^{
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
