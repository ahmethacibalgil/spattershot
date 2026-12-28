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
CGFloat spatter_primary_display_height_cg(void);
