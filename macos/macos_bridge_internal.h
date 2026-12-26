#pragma once
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <os/lock.h>
#include <stdbool.h>
#include <stdint.h>
#include "macos_bridge.h"

extern os_unfair_lock g_buf_lock;

void spatter_unpremultiply_rgba8_inplace(uint8_t *buf, uint64_t pixel_count);
CGColorSpaceRef spatter_create_srgb_colorspace(void);

void spatter_run_on_main_sync(void (^block)(void));
void spatter_ensure_app_initialized_on_main(void);
NSScreen *spatter_active_cocoa_screen(void);
CGFloat spatter_primary_display_height_cg(void);
NSImage *spatter_rgba_to_nsimage(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h);
NSButton *spatter_make_hud_button(
    NSString *title,
    NSRect frame,
    id target,
    SEL action,
    NSColor *bgColor,
    NSColor *fgColor,
    CGFloat fontSize
);
void spatter_style_hud_button_title(NSButton *btn, NSString *title, NSColor *bgColor, NSColor *fgColor, CGFloat fontSize);
void spatter_overlay_emit(uint32_t kind, uint64_t target_id);
