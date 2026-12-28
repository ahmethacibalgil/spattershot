// Helpers shared by the macOS bridge files.
#include "macos_bridge_internal.h"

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

CGFloat spatter_primary_display_height_cg(void) {
    CGRect b = CGDisplayBounds(CGMainDisplayID());
    if (b.size.height > 0.0) return b.size.height;
    NSArray<NSScreen *> *screens = [NSScreen screens];
    if (screens.count > 0 && screens.firstObject.frame.size.height > 0.0) {
        return screens.firstObject.frame.size.height;
    }
    return 900.0;
}
