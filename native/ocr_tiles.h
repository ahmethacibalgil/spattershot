#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Large images are read in overlapping parts. macOS reads strips over the full width, because Vision
// can return nothing for a whole image; Linux and Windows read areas, because their engines have a
// size limit. These functions choose the parts and merge what was read.

// A strip of the image, in pixels from the top.
typedef struct {
    uint32_t top;
    uint32_t height;
} OcrTile;

// The strips that cover an image: 1 when it is read in one request, 0 when it is empty.
uint32_t spatter_ocr_tile_count(uint32_t w, uint32_t h);

// Strip `i`, counted from the top. `i` must be below the count.
OcrTile spatter_ocr_tile_at(uint32_t w, uint32_t h, uint32_t i);

// Splits a strip into two that overlap. False when it is too low to split.
bool spatter_ocr_tile_halves(OcrTile tile, OcrTile *upper, OcrTile *lower);

// A part of the image that is read in one request, in pixels from the top left.
typedef struct {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} OcrArea;

// The areas that cover an image, 0 when it is empty. `max_side`: an image with no longer side is read
// in one request. `max_w`: the widest part that can be read. Both must be at least 512.
uint32_t spatter_ocr_area_count(uint32_t w, uint32_t h, uint32_t max_side, uint32_t max_w);

// Area `i`, from top to bottom and from left to right in a row. `i` must be below the count.
OcrArea spatter_ocr_area_at(uint32_t w, uint32_t h, uint32_t max_side, uint32_t max_w, uint32_t i);

// One line as it was read in one request. The box is in pixels of the whole image, from the top left.
typedef struct {
    double x;
    double y;
    double w;
    double h;
    uint32_t request;      // lines with the same number are never merged
    OcrTile tile;          // what the request read
    const uint16_t *text;  // UTF-16, not terminated
    size_t text_len;
    double confidence;
    bool cut_left;         // the line may go on beyond the side of the area
    bool cut_right;
} OcrReading;

// A reading whose box is given in pixels of the whole image. Sets the tile and the cut ends.
OcrReading spatter_ocr_area_reading(OcrArea area, uint32_t image_w, double x, double y, double w, double h);

// Writes the indices of the lines to keep to `keep`, in reading order. `keep` has room for `count`
// numbers. Lines are compared by position, never by text. False when a box is not finite or memory
// runs out; nothing may be used then.
bool spatter_ocr_merge(const OcrReading *lines, size_t count, uint32_t image_h, size_t *keep, size_t *kept);

// Puts back the dropped lines, after the others, whose text is not in a kept line that covers them.
// `lines`, `count`, `keep`, and `kept` are those of a successful spatter_ocr_merge. For engines whose
// readings have no confidence: the merge may have kept the wrong one of two texts. False when memory
// runs out; nothing may be used then.
bool spatter_ocr_keep_other_texts(const OcrReading *lines, size_t count, size_t *keep, size_t *kept);

#ifdef __cplusplus
}
#endif
