#include "ocr_tiles.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

// Standard C only: native/c_tests also builds this file.

enum {
    TILE_H = 1200,
    TILE_OVERLAP = 600,
    SINGLE_MAX_W = 2880,
    SINGLE_MAX_H = 1800,
    SPLIT_ABOVE = 150,
    SPLIT_OVERLAP = 120,
    AREA_H = 3200,
    AREA_OVERLAP = 200,
};

// How many parts of `part` pixels cover `length` when neighbours share at least `overlap` pixels.
static uint32_t part_count(uint32_t length, uint32_t part, uint32_t overlap) {
    if (length <= part) return 1;
    // ceil((length - overlap) / step), where the step is the part minus the overlap.
    return (length - overlap - 1) / (part - overlap) + 1;
}

// Where part `i` of `n` starts. The parts are spread evenly, and the last one ends at `length`.
static uint32_t part_start(uint32_t length, uint32_t part, uint32_t n, uint32_t i) {
    return n <= 1 ? 0 : (uint32_t)((uint64_t)i * (length - part) / (n - 1));
}

uint32_t spatter_ocr_tile_count(uint32_t w, uint32_t h) {
    if (w == 0 || h == 0) return 0;
    if (w <= SINGLE_MAX_W && h <= SINGLE_MAX_H) return 1;
    return part_count(h, TILE_H, TILE_OVERLAP);
}

OcrTile spatter_ocr_tile_at(uint32_t w, uint32_t h, uint32_t i) {
    uint32_t n = spatter_ocr_tile_count(w, h);
    if (n <= 1) return (OcrTile){ 0, h };
    return (OcrTile){ part_start(h, TILE_H, n, i), TILE_H };
}

bool spatter_ocr_tile_halves(OcrTile tile, OcrTile *upper, OcrTile *lower) {
    if (tile.height <= SPLIT_ABOVE) return false;
    uint32_t half = (uint32_t)(((uint64_t)tile.height + SPLIT_OVERLAP + 1) / 2);
    *upper = (OcrTile){ tile.top, half };
    *lower = (OcrTile){ tile.top + (tile.height - half), half };
    return true;
}

static uint32_t area_height(uint32_t max_side) {
    return max_side < AREA_H ? max_side : AREA_H;
}

// The overlap of two columns is wider than a long key, so one of them shows it whole.
static uint32_t column_count(uint32_t w, uint32_t max_w) {
    return part_count(w, max_w, (uint32_t)((uint64_t)max_w * 3 / 5));
}

uint32_t spatter_ocr_area_count(uint32_t w, uint32_t h, uint32_t max_side, uint32_t max_w) {
    if (w == 0 || h == 0) return 0;
    if (w <= max_side && h <= max_side) return 1;
    return part_count(h, area_height(max_side), AREA_OVERLAP) * column_count(w, max_w);
}

OcrArea spatter_ocr_area_at(uint32_t w, uint32_t h, uint32_t max_side, uint32_t max_w, uint32_t i) {
    if (spatter_ocr_area_count(w, h, max_side, max_w) <= 1) return (OcrArea){ 0, 0, w, h };
    uint32_t row_h = area_height(max_side);
    uint32_t rows = part_count(h, row_h, AREA_OVERLAP), columns = column_count(w, max_w);
    return (OcrArea){
        part_start(w, max_w, columns, i % columns), part_start(h, row_h, rows, i / columns),
        w < max_w ? w : max_w, h < row_h ? h : row_h,
    };
}

OcrReading spatter_ocr_area_reading(OcrArea area, uint32_t image_w, double x, double y, double w, double h) {
    uint64_t end = (uint64_t)area.left + area.width;
    return (OcrReading){
        .x = x, .y = y, .w = w, .h = h, .tile = { area.top, area.height },
        .cut_left = area.left > 0 && x - area.left < h,
        .cut_right = end < image_w && (double)end - (x + w) < h,
    };
}

// The distances to the edges at which the request cut the image. The edge of the image cuts nothing.
static double above(const OcrReading *l) {
    return l->tile.top > 0 ? l->y - (double)l->tile.top : INFINITY;
}

static double below(const OcrReading *l, uint32_t image_h) {
    uint64_t end = (uint64_t)l->tile.top + l->tile.height;
    return end < image_h ? (double)end - (l->y + l->h) : INFINITY;
}

static double cut_distance(const OcrReading *l, uint32_t image_h) {
    return fmin(above(l), below(l, image_h));
}

static bool is_cut(const OcrReading *l, uint32_t image_h) {
    return l->cut_left || l->cut_right || cut_distance(l, image_h) < l->h / 4;
}

// Whether `low` can be what a cut left of `high`: it is cut, and an end that is not cut lines up.
static bool is_rest_of(const OcrReading *low, const OcrReading *high, uint32_t image_h) {
    bool top_cut = above(low) < low->h / 4, bottom_cut = below(low, image_h) < low->h / 4;
    if (top_cut && bottom_cut) return true;
    if (bottom_cut) return fabs(low->y - high->y) <= low->h;
    return top_cut && fabs(low->y + low->h - (high->y + high->h)) <= low->h;
}

// Letters outside English and Turkish, the two languages that are asked for, are usually misread.
static size_t odd_letters(const OcrReading *l) {
    size_t n = 0;
    for (size_t i = 0; i < l->text_len; ++i) {
        switch (l->text[i]) {
            case 0x00E7: case 0x00C7: case 0x011F: case 0x011E: case 0x0131: case 0x0130:
            case 0x00F6: case 0x00D6: case 0x015F: case 0x015E: case 0x00FC: case 0x00DC:
                break;
            default:
                if (l->text[i] < 32 || l->text[i] > 126) n++;
                break;
        }
    }
    return n;
}

// Whether `b`, which was read later, is the better reading of the line that `a` shows too.
static bool later_is_better(const OcrReading *a, const OcrReading *b, uint32_t image_h) {
    bool a_is_cut = is_cut(a, image_h);
    size_t a_odd = odd_letters(a), b_odd = odd_letters(b);
    // A line near the edge of its tile can be read well. Then it has as many letters as the other one.
    if (a_odd != b_odd && a->text_len <= b->text_len + 2 && b->text_len <= a->text_len + 2) return b_odd < a_odd;
    if (a_is_cut != is_cut(b, image_h)) return a_is_cut;
    if (a_odd != b_odd) return b_odd < a_odd;
    // One or two letters are missing at the ends of the narrower one.
    if (fabs(a->w - b->w) > fmin(a->h, b->h) / 2) return b->w > a->w;
    if (a->confidence != b->confidence) return b->confidence > a->confidence;
    if (a->text_len != b->text_len) return b->text_len > a->text_len;
    return cut_distance(b, image_h) > cut_distance(a, image_h);
}

static bool share_columns(const OcrReading *a, const OcrReading *b) {
    return a->x < b->x + b->w && b->x < a->x + a->w;
}

// Whether two lines lie beside each other in one row.
static bool share_row(const OcrReading *a, const OcrReading *b) {
    return fmin(a->y + a->h, b->y + b->h) - fmax(a->y, b->y) > fmin(a->h, b->h) / 2;
}

// Whether two requests may have read the same line, judged by the boxes only.
static bool may_be_same(const OcrReading *a, const OcrReading *b, uint32_t image_h) {
    if (a->request == b->request) return false;
    const OcrReading *low = a->h < b->h ? a : b, *high = low == a ? b : a;
    // The box of a slanted watermark is high enough to hold whole lines. Those are other lines.
    if (high->h > 2 * low->h && !is_rest_of(low, high, image_h)) return false;
    if (!share_columns(a, b)) return false;
    double top = a->y > b->y ? a->y : b->y;
    double bottom = a->y + a->h < b->y + b->h ? a->y + a->h : b->y + b->h;
    return bottom - top > low->h / 2;
}

// The ends may differ by the height of a line, but not where `a` is cut: a letter may be missing there.
static bool contains(const OcrReading *a, const OcrReading *b) {
    double slack = a->h < b->h ? a->h : b->h;
    return a->x <= b->x + (a->cut_left ? 0 : slack) && b->x + b->w <= a->x + a->w + (a->cut_right ? 0 : slack);
}

// Whether `old` stays when a later request read `line` at the same place.
static bool old_is_kept(const OcrReading *old, const OcrReading *line, uint32_t image_h) {
    return contains(old, line) && (!contains(line, old) || !later_is_better(old, line, image_h));
}

#define NONE SIZE_MAX

// The kept lines are a linked list in reading order. `now` leads from a dropped line to the kept
// line that stands for it.
typedef struct {
    size_t next;
    size_t now;
} Slot;

static size_t kept_now(const Slot *slots, size_t i) {
    while (slots[i].now != i) i = slots[i].now;
    return i;
}

// Whether `kept` may stand for `gone` and for all that `gone` stands for: each of them may be the
// same line, and `kept` does not stand for a line above or below it in the same request already.
static bool can_stand_for(const OcrReading *lines, const Slot *slots, size_t count, uint32_t image_h,
                          size_t kept, size_t gone) {
    for (size_t j = 0; j < count; ++j) {
        if (kept_now(slots, j) != gone) continue;
        if (!may_be_same(&lines[j], &lines[kept], image_h)) return false;
        for (size_t k = 0; k < count; ++k) {
            if (lines[k].request == lines[j].request && kept_now(slots, k) == kept
                && (share_columns(&lines[k], &lines[j]) || !share_row(&lines[k], &lines[j]))) return false;
        }
    }
    return true;
}

bool spatter_ocr_merge(const OcrReading *lines, size_t count, uint32_t image_h, size_t *keep, size_t *kept) {
    *kept = 0;
    for (size_t i = 0; i < count; ++i) {
        const OcrReading *l = &lines[i];
        if (!isfinite(l->x) || !isfinite(l->y) || !isfinite(l->w) || !isfinite(l->h)) return false;
    }
    if (count == 0) return true;
    Slot *slots = calloc(count, sizeof(*slots));
    if (!slots) return false;

    size_t head = NONE, tail = NONE;
    for (size_t i = 0; i < count; ++i) {
        const OcrReading *line = &lines[i];
        slots[i] = (Slot){ NONE, i };

        // A line that loses to one kept line replaces none of the others.
        size_t winner = head;
        while (winner != NONE
               && !(may_be_same(&lines[winner], line, image_h) && old_is_kept(&lines[winner], line, image_h)
                    && can_stand_for(lines, slots, i + 1, image_h, winner, i))) winner = slots[winner].next;
        if (winner != NONE) {
            slots[i].now = winner;
            continue;
        }

        // It takes the place of the first line that it replaces; the others are unlinked.
        size_t before = NONE, beside = NONE;
        bool placed = false;
        for (size_t k = head, next; k != NONE; k = next) {
            const OcrReading *old = &lines[k];
            next = slots[k].next;
            bool same = may_be_same(old, line, image_h);
            if (!same || !contains(line, old) || old_is_kept(old, line, image_h)
                || !can_stand_for(lines, slots, i + 1, image_h, i, k)) {
                if (same) beside = k;
                before = k;
                continue;
            }
            slots[k].now = i;
            size_t link = placed ? next : i;
            if (before == NONE) head = link; else slots[before].next = link;
            if (!placed) {
                slots[i].next = next;
                before = i;
                placed = true;
            }
            if (next == NONE) tail = before;
        }
        if (placed) continue;

        size_t after = beside;
        if (after == NONE && i > 0 && lines[i - 1].request == line->request) after = kept_now(slots, i - 1);
        if (after == NONE) after = tail;
        if (after == NONE) {
            head = i;
        } else {
            slots[i].next = slots[after].next;
            slots[after].next = i;
        }
        if (slots[i].next == NONE) tail = i;
    }

    size_t n = 0;
    for (size_t k = head; k != NONE; k = slots[k].next) keep[n++] = k;
    *kept = n;
    free(slots);
    return true;
}

// Boxes that only overlap are not enough: in dense text, the next line overlaps and may say the same.
static bool covers(const OcrReading *kept, const OcrReading *gone) {
    double slack = fmin(kept->h, gone->h) / 8;
    return kept->y <= gone->y + slack && gone->y + gone->h <= kept->y + kept->h + slack && contains(kept, gone);
}

static bool text_contains(const OcrReading *whole, const OcrReading *part) {
    if (part->text_len == 0) return true;
    for (size_t i = 0; i < whole->text_len && part->text_len <= whole->text_len - i; ++i) {
        if (memcmp(whole->text + i, part->text, part->text_len * sizeof(*part->text)) == 0) return true;
    }
    return false;
}

bool spatter_ocr_keep_other_texts(const OcrReading *lines, size_t count, size_t *keep, size_t *kept) {
    if (*kept >= count) return true;  // nothing was dropped
    bool *was_kept = calloc(count, sizeof(*was_kept));
    if (!was_kept) return false;
    for (size_t i = 0; i < *kept; ++i) was_kept[keep[i]] = true;
    size_t n = *kept;
    for (size_t i = 0; i < count; ++i) {
        if (was_kept[i]) continue;
        size_t k = 0;
        // The boxes come first: they are cheap to compare, and few of them match.
        while (k < n && !(covers(&lines[keep[k]], &lines[i]) && text_contains(&lines[keep[k]], &lines[i]))) ++k;
        if (k == n) keep[n++] = i;
    }
    *kept = n;
    free(was_kept);
    return true;
}
