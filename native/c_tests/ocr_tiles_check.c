// The shipped source itself, so the test cannot drift from what the app builds.
#include "../ocr_tiles.c"

// Every function returns 0, or the number of the line whose check failed.
#define CHECK(ok) do { if (!(ok)) return __LINE__; } while (0)

enum { IMAGE_H = 1800, MAX_LINES = 16 };
static const OcrTile FIRST = { 0, 1200 }, SECOND = { 600, 1200 }, THIRD = { 1400, 1200 };
static const uint16_t WORDS[] = { 'a', 'p', 'i', ' ', 'k', 'e', 'y' };

static OcrReading reading(uint32_t request, OcrTile tile, double x, double y, double w) {
    return (OcrReading){
        .x = x, .y = y, .w = w, .h = 20, .request = request, .tile = tile,
        .text = WORDS, .text_len = 7, .confidence = 0.5,
    };
}

static OcrReading sized(OcrReading line, double h, double confidence) {
    line.h = h;
    line.confidence = confidence;
    return line;
}

// Whether exactly the `n` lines in `expected` are kept, in this order.
static bool keeps(const OcrReading *lines, size_t count, const size_t *expected, size_t n) {
    size_t keep[MAX_LINES], kept = 0;
    if (count > MAX_LINES || !spatter_ocr_merge(lines, count, IMAGE_H, keep, &kept) || kept != n) return false;
    for (size_t i = 0; i < n; ++i) if (keep[i] != expected[i]) return false;
    return true;
}
#define KEEPS(lines, count, ...) \
    keeps(lines, count, (const size_t[]){ __VA_ARGS__ }, sizeof((size_t[]){ __VA_ARGS__ }) / sizeof(size_t))

// Whether `better` is kept, whichever of the two is read first.
static bool wins(OcrReading better, OcrReading worse) {
    return KEEPS(((OcrReading[]){ better, worse }), 2, 0) && KEEPS(((OcrReading[]){ worse, better }), 2, 1);
}

static bool tops_are(uint32_t w, uint32_t h, const uint32_t *tops, uint32_t n) {
    if (spatter_ocr_tile_count(w, h) != n) return false;
    for (uint32_t i = 0; i < n; ++i) if (spatter_ocr_tile_at(w, h, i).top != tops[i]) return false;
    return true;
}
#define TOPS(w, h, ...) \
    tops_are(w, h, (const uint32_t[]){ __VA_ARGS__ }, sizeof((uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t))

int32_t ocr_tiles_cover(void) {
    CHECK(spatter_ocr_tile_count(0, 100) == 0 && spatter_ocr_tile_count(100, 0) == 0);
    CHECK(TOPS(2880, 1800, 0));
    CHECK(TOPS(2880, 1801, 0, 300, 601));
    CHECK(TOPS(2881, 1800, 0, 600));
    CHECK(TOPS(5120, 1200, 0));
    CHECK(TOPS(5120, 1201, 0, 1));
    CHECK(spatter_ocr_tile_count(1440, 16384) == 27);

    const uint32_t widths[] = { 1440, 2880, 2881, 16384 };
    for (size_t k = 0; k < sizeof(widths) / sizeof(widths[0]); ++k) {
        uint32_t w = widths[k];
        for (uint32_t h = 1; h <= 16384; ++h) {
            uint32_t n = spatter_ocr_tile_count(w, h);
            bool one = h <= 1200 || (w <= 2880 && h <= 1800);
            CHECK((n == 1) == one && n >= 1);
            uint32_t end = 0;
            for (uint32_t i = 0; i < n; ++i) {
                OcrTile t = spatter_ocr_tile_at(w, h, i);
                CHECK(t.height == (one ? h : 1200));
                CHECK(i == 0 ? t.top == 0 : t.top + 600 <= end);
                CHECK(t.top + t.height > end);
                end = t.top + t.height;
            }
            CHECK(end == h);
        }
    }
    return 0;
}

int32_t ocr_tiles_halve(void) {
    const uint32_t heights[] = { 1200, 660, 390, 255, 188, 154, 137 };
    OcrTile a, b;
    for (int i = 0; i < 6; ++i) {
        CHECK(spatter_ocr_tile_halves((OcrTile){ 50, heights[i] }, &a, &b));
        CHECK(a.height == heights[i + 1] && b.height == heights[i + 1]);
    }
    CHECK(!spatter_ocr_tile_halves((OcrTile){ 50, 137 }, &a, &b));
    CHECK(!spatter_ocr_tile_halves((OcrTile){ 50, 150 }, &a, &b));
    for (uint32_t h = 151; h <= 16384; ++h) {
        CHECK(spatter_ocr_tile_halves((OcrTile){ 50, h }, &a, &b));
        CHECK(a.top == 50 && b.top + b.height == 50 + h);
        CHECK(a.height < h && b.height < h);
        CHECK(b.top + 120 <= a.top + a.height);
    }
    return 0;
}

int32_t ocr_tiles_two_readings(void) {
    // Far from every cut edge, and equal unless a check changes it.
    OcrReading a = reading(0, FIRST, 100, 890, 200), b = reading(1, SECOND, 100, 890, 200);
    CHECK(KEEPS(((OcrReading[]){ a, b }), 2, 0));

    // 1. Not cut. The better one is worse in everything that is compared later.
    OcrReading cut = reading(0, FIRST, 100, 1176, 200), whole = reading(1, SECOND, 100, 1176, 200);
    cut.confidence = 1;
    whole.text_len = 6;
    CHECK(wins(whole, cut));
    cut = reading(1, SECOND, 100, 604, 200);
    whole = reading(0, FIRST, 100, 604, 200);
    cut.confidence = 1;
    CHECK(wins(whole, cut));
    // A line is cut when less than a quarter of its height is left up to the edge: here 6 of 20.
    CHECK(wins(sized(reading(0, FIRST, 100, 1174, 200), 20, 0.9), reading(1, SECOND, 100, 1174, 200)));
    // The edge of the image cuts nothing.
    whole = reading(0, FIRST, 100, 1, 200);
    cut = reading(1, (OcrTile){ 0, 24 }, 100, 1, 200);
    cut.confidence = 1;
    CHECK(wins(whole, cut));
    whole = reading(0, SECOND, 100, IMAGE_H - 21, 200);
    cut = reading(1, (OcrTile){ IMAGE_H - 24, 24 }, 100, IMAGE_H - 21, 200);
    cut.confidence = 1;
    CHECK(wins(whole, cut));

    // 2. Fewer letters outside English and Turkish.
    const uint16_t odd[] = { 'a', 'p', 'i', 0x0416, 'k', 'e', 'y', 's' };
    const uint16_t turkish[] = { 0xE7, 0xC7, 0x11F, 0x11E, 0x131, 0x130, 0xF6, 0xD6, 0x15F, 0x15E, 0xFC, 0xDC };
    OcrReading c = a, d = b;
    c.text = turkish; c.text_len = 12; c.confidence = 0.1;
    d.text = odd; d.text_len = 8; d.confidence = 1;
    CHECK(wins(c, d));

    const uint16_t control[][2] = { { 'a', 31 }, { 'a', 127 } };
    for (int i = 0; i < 2; ++i) {
        d.text = control[i]; d.text_len = 2;
        CHECK(wins(c, d));
    }

    // Also when the better one is near the edge of its tile, unless letters are missing.
    c = reading(0, FIRST, 100, 1176, 200); d = reading(1, SECOND, 100, 1176, 200);
    d.text = odd; d.text_len = 8; d.confidence = 1;
    CHECK(wins(c, d));
    c.text_len = 5;
    CHECK(wins(d, c));

    // A reading without the last two letters does not win, however sure it is.
    c = a; d = b;
    c.w = 218; d.w = 200; d.confidence = 1;
    CHECK(wins(c, d));
    c.w = 210;
    CHECK(wins(d, c));

    // 3. Higher confidence.
    c = a; d = b;
    c.confidence = 0.6; c.text_len = 6;
    CHECK(wins(c, d));

    // 4. Longer text.
    c = reading(0, FIRST, 100, 700, 200); d = reading(1, SECOND, 100, 700, 200);
    d.text_len = 6;
    CHECK(wins(c, d));
    c.text_len = 6; d.text_len = 7;
    CHECK(wins(d, c));

    // 5. Farther from the edge of its tile: 480 against 100 pixels.
    c.text_len = 7;
    CHECK(wins(c, d));
    return 0;
}

int32_t ocr_tiles_whole_line(void) {
    OcrReading whole = reading(1, SECOND, 100, 900, 600);
    whole.confidence = 0.1;
    OcrReading left = reading(0, FIRST, 100, 900, 250), right = reading(0, FIRST, 450, 900, 250);
    CHECK(KEEPS(((OcrReading[]){ left, right, whole }), 3, 2));
    whole.request = 0;
    left.request = right.request = 1;
    CHECK(KEEPS(((OcrReading[]){ whole, left, right }), 3, 0));
    // The ends may differ by the height of a line.
    left.x = 81;
    CHECK(KEEPS(((OcrReading[]){ whole, left, right }), 3, 0));
    return 0;
}

// One box never stands for two pieces that are on different lines.
int32_t ocr_tiles_two_rows(void) {
    OcrReading box = sized(reading(0, FIRST, 100, 900, 400), 36, 0.9);
    OcrReading left = sized(reading(1, SECOND, 100, 900, 180), 19, 0.5), right = sized(reading(1, SECOND, 300, 917, 200), 19, 0.5);
    CHECK(KEEPS(((OcrReading[]){ box, left, right }), 3, 0, 2));
    box.request = 1;
    left.request = right.request = 0;
    box.tile = SECOND;
    left.tile = right.tile = FIRST;
    CHECK(KEEPS(((OcrReading[]){ left, right, box }), 3, 2, 1));
    // In one row they are pieces of the line.
    right.y = 905;
    CHECK(KEEPS(((OcrReading[]){ left, right, box }), 3, 2));
    return 0;
}

int32_t ocr_tiles_neither(void) {
    OcrReading a = reading(0, FIRST, 100, 900, 400), b = reading(1, SECOND, 300, 900, 400);
    OcrReading under = reading(0, FIRST, 100, 930, 400);
    // The second one goes right behind the line that it overlaps.
    CHECK(KEEPS(((OcrReading[]){ a, under, b }), 3, 0, 2, 1));
    CHECK(KEEPS(((OcrReading[]){ b, a }), 2, 0, 1));
    // The ends may differ by the height of the lower line, not of the higher one.
    OcrReading high = sized(reading(0, FIRST, 100, 900, 200), 40, 0.5);
    CHECK(KEEPS(((OcrReading[]){ high, reading(1, SECOND, 75, 905, 30) }), 2, 0, 1));
    return 0;
}

int32_t ocr_tiles_same_text(void) {
    OcrReading rows[] = { reading(0, FIRST, 100, 900, 200), reading(1, SECOND, 100, 930, 200) };
    CHECK(KEEPS(rows, 2, 0, 1));
    // Half of the height is not enough to be the same line.
    rows[1].y = 910;
    CHECK(KEEPS(rows, 2, 0, 1));
    rows[1].y = 909;
    CHECK(KEEPS(rows, 2, 1));
    OcrReading columns[] = { reading(0, FIRST, 100, 900, 200), reading(1, SECOND, 500, 900, 200) };
    CHECK(KEEPS(columns, 2, 0, 1));
    // Lines side by side stay apart even when the gap is smaller than the height.
    OcrReading close[] = { reading(0, FIRST, 100, 900, 200), reading(1, SECOND, 302, 900, 10) };
    CHECK(KEEPS(close, 2, 0, 1));
    // The lower of two lines decides how much must overlap: here 8 of 15 pixels.
    OcrReading uneven[] = { sized(reading(0, FIRST, 100, 900, 200), 28, 0.9), sized(reading(1, SECOND, 100, 920, 200), 15, 0.5) };
    CHECK(KEEPS(uneven, 2, 0));
    // One request never returns a line twice, even when the boxes overlap.
    OcrReading one[] = { reading(0, FIRST, 100, 900, 200), reading(0, FIRST, 100, 902, 200) };
    CHECK(KEEPS(one, 2, 0, 1));
    return 0;
}

int32_t ocr_tiles_order(void) {
    // Three columns that Vision returns one after the other. Each tile reads a line that the other
    // does not, and the last two lines of column 2 are one key that was broken.
    OcrReading lines[] = {
        reading(0, FIRST, 100, 500, 200),  reading(0, FIRST, 100, 900, 200),
        reading(0, FIRST, 700, 500, 200),  reading(0, FIRST, 700, 1170, 200),
        reading(0, FIRST, 1300, 500, 200), reading(0, FIRST, 1300, 900, 200),
        reading(1, SECOND, 100, 900, 200),  reading(1, SECOND, 100, 1300, 200),
        reading(1, SECOND, 700, 1170, 200), reading(1, SECOND, 700, 1200, 200),
        reading(1, SECOND, 1300, 900, 200), reading(1, SECOND, 1300, 1300, 200),
    };
    lines[8].confidence = 0.9;
    CHECK(KEEPS(lines, 12, 0, 6, 7, 2, 8, 9, 4, 10, 11));

    // Without a line before it in its own tile, a new line goes to the end.
    OcrReading late[] = {
        reading(0, FIRST, 700, 500, 200), reading(0, FIRST, 100, 900, 200),
        reading(1, SECOND, 100, 1300, 200), reading(1, SECOND, 100, 1330, 200),
    };
    CHECK(KEEPS(late, 4, 0, 1, 2, 3));

    // A new line follows the line before it in its tile, and the first one of a tile goes to the end.
    OcrReading between[] = {
        reading(0, FIRST, 700, 500, 200), reading(0, FIRST, 100, 900, 200), reading(0, FIRST, 1300, 500, 200),
        sized(reading(1, SECOND, 100, 900, 200), 20, 0.9), reading(1, SECOND, 100, 930, 200),
        reading(2, THIRD, 100, 2300, 200),
    };
    CHECK(KEEPS(between, 6, 0, 3, 4, 2, 5));

    // One tile: the output is the input.
    for (size_t i = 0; i < 12; ++i) lines[i].request = 0;
    CHECK(KEEPS(lines, 12, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11));
    CHECK(KEEPS(lines, 1, 0));
    size_t none, kept = 1;
    CHECK(spatter_ocr_merge(lines, 0, IMAGE_H, &none, &kept) && kept == 0);
    return 0;
}

static int32_t after_a_duplicate(void) {
    // The last line of the list was replaced before a new line is added behind it.
    CHECK(KEEPS(((OcrReading[]){
        reading(0, FIRST, 100, 900, 200), sized(reading(1, SECOND, 100, 900, 200), 20, 0.9),
        reading(2, THIRD, 100, 2000, 200) }), 3, 1, 2));
    // The line before a new line was itself dropped.
    CHECK(KEEPS(((OcrReading[]){
        sized(reading(0, FIRST, 100, 900, 200), 20, 0.9), reading(1, SECOND, 100, 900, 200),
        reading(1, SECOND, 100, 1300, 200) }), 3, 0, 2));
    return 0;
}

int32_t ocr_tiles_loser(void) {
    int32_t failed = after_a_duplicate();
    if (failed) return failed;

    // `line` beats the short one, but the long one contains it.
    OcrReading small = reading(0, FIRST, 100, 900, 100), big = reading(1, SECOND, 60, 909, 500);
    OcrReading line = reading(2, FIRST, 100, 904, 300);
    CHECK(KEEPS(((OcrReading[]){ small, line }), 2, 1));
    big.y = 912;
    CHECK(KEEPS(((OcrReading[]){ small, big }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ small, big, line }), 3, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ big, small, line }), 3, 0, 1));
    // Neither does the next line of the same tile, which replaces a line elsewhere.
    CHECK(KEEPS(((OcrReading[]){
        small, reading(0, FIRST, 100, 1100, 200), big, line,
        sized(reading(2, FIRST, 100, 1100, 200), 20, 0.9) }), 5, 0, 4, 2));
    return 0;
}

int32_t ocr_tiles_slanted(void) {
    // The box of a slanted watermark is hundreds of pixels high and holds whole lines.
    OcrReading low[] = { sized(reading(0, FIRST, 900, 700, 700), 30, 0.5), sized(reading(0, FIRST, 900, 800, 700), 30, 0.5) };
    OcrReading mark = sized(reading(1, SECOND, 480, 620, 2100), 1100, 1);
    CHECK(KEEPS(((OcrReading[]){ low[0], low[1], mark }), 3, 0, 1, 2));
    mark = sized(reading(0, FIRST, 480, 100, 2100), 1090, 1);
    low[0] = sized(reading(1, SECOND, 900, 700, 700), 30, 0.5);
    low[1] = sized(reading(1, SECOND, 900, 1000, 700), 30, 0.5);
    CHECK(KEEPS(((OcrReading[]){ mark, low[0], low[1] }), 3, 0, 1, 2));

    // Twice the height is still the same line, more is not.
    OcrReading line = reading(1, SECOND, 100, 900, 200);
    CHECK(wins(sized(reading(0, FIRST, 100, 900, 200), 40, 0.9), line));
    CHECK(KEEPS(((OcrReading[]){ sized(reading(0, FIRST, 100, 900, 200), 41, 0.9), line }), 2, 0, 1));

    // A line that is low because its tile cut it is not kept beside the whole one.
    OcrReading whole = reading(1, SECOND, 100, 1186, 200), cut = sized(reading(0, FIRST, 100, 1190, 200), 9, 1);
    CHECK(wins(whole, cut));
    // The ends that were not cut may differ by the height of the cut line.
    whole.y = 1181;
    CHECK(wins(whole, cut));
    whole.y = 1180;
    CHECK(KEEPS(((OcrReading[]){ whole, cut }), 2, 0, 1));
    whole = reading(0, FIRST, 100, 594, 200);
    cut = sized(reading(1, SECOND, 100, 601, 200), 9, 1);
    CHECK(wins(whole, cut));
    whole.y = 590;
    CHECK(wins(whole, cut));
    whole.y = 599;
    CHECK(wins(whole, cut));
    whole.y = 600;
    CHECK(KEEPS(((OcrReading[]){ whole, cut }), 2, 0, 1));
    // More than a quarter of the height is left up to the edge: the low line was not cut.
    CHECK(KEEPS(((OcrReading[]){ reading(1, SECOND, 100, 1186, 200), sized(reading(0, FIRST, 100, 1188, 200), 9, 1) }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ reading(0, FIRST, 100, 594, 200), sized(reading(1, SECOND, 100, 603, 200), 9, 1) }), 2, 0, 1));
    // Cut on both sides: there is no end to compare.
    whole = sized(reading(0, FIRST, 100, 885, 200), 40, 0.5);
    cut = sized(reading(1, (OcrTile){ 900, 10 }, 100, 901, 200), 8, 1);
    CHECK(wins(whole, cut));

    // A line under a watermark stays, also when its tile cut it at the bottom or at the top.
    low[0] = sized(reading(0, FIRST, 900, 1174, 700), 25, 0.5);
    mark = sized(reading(1, SECOND, 480, 700, 2100), 1090, 1);
    CHECK(KEEPS(((OcrReading[]){ low[0], mark }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ mark, low[0] }), 2, 0, 1));
    low[0] = sized(reading(1, SECOND, 900, 601, 700), 25, 0.5);
    mark = sized(reading(0, FIRST, 480, 10, 2100), 1090, 1);
    CHECK(KEEPS(((OcrReading[]){ low[0], mark }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ mark, low[0] }), 2, 0, 1));
    // Here the top of the watermark is near the line, but the end that was not cut is the bottom.
    mark = sized(reading(0, FIRST, 480, 590, 2100), 600, 1);
    CHECK(KEEPS(((OcrReading[]){ low[0], mark }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ mark, low[0] }), 2, 0, 1));
    return 0;
}

int32_t ocr_tiles_indirect(void) {
    // Tile 1 reads two lines as one box. Tile 2 reads both: the first loses to the box, and the
    // second must not replace the box then, because nothing would be left of the first.
    OcrReading box = sized(reading(0, FIRST, 100, 900, 400), 36, 0.5);
    OcrReading first = sized(reading(1, SECOND, 100, 900, 400), 19, 0.1);
    OcrReading second = sized(reading(1, SECOND, 100, 917, 400), 19, 0.9);
    CHECK(KEEPS(((OcrReading[]){ box, first, second }), 3, 0, 2));
    box.h = 45;
    CHECK(KEEPS(((OcrReading[]){ box, first, second }), 3, 0, 1, 2));

    // The same when every line is from another tile, also over several steps.
    OcrReading a = sized(reading(0, FIRST, 100, 900, 200), 20, 0.1), b = sized(reading(1, SECOND, 100, 905, 200), 20, 0.2);
    OcrReading c = sized(reading(2, SECOND, 100, 908, 200), 20, 0.3), d = sized(reading(3, SECOND, 100, 912, 200), 20, 0.4);
    CHECK(KEEPS(((OcrReading[]){ a, b, c }), 3, 2));
    CHECK(KEEPS(((OcrReading[]){ a, b, c, d }), 4, 2, 3));

    // The new line stays right behind the box, not behind the line before it in its tile.
    box.h = 36;
    CHECK(KEEPS(((OcrReading[]){
        box, reading(0, FIRST, 700, 900, 200), first, sized(reading(1, SECOND, 700, 900, 200), 20, 0.1), second }), 5, 0, 4, 1));

    // A box cannot stand for two lines of one tile that lie below each other, whichever comes first.
    second.confidence = 0.1;
    CHECK(KEEPS(((OcrReading[]){ box, first, second }), 3, 0, 2));
    CHECK(KEEPS(((OcrReading[]){ first, second, box }), 3, 2, 1));
    box = sized(box, 40, 0.9);
    first = sized(reading(1, SECOND, 100, 900, 400), 20, 0.5);
    second = sized(reading(1, SECOND, 100, 920, 400), 20, 0.5);
    CHECK(KEEPS(((OcrReading[]){ box, first, second }), 3, 0, 2));
    CHECK(KEEPS(((OcrReading[]){ first, second, box }), 3, 2, 1));
    // Not even when one of them was dropped for a line of a third tile before.
    OcrReading third = sized(reading(2, SECOND, 100, 900, 400), 20, 0.6);
    CHECK(KEEPS(((OcrReading[]){ first, second, third, box }), 4, 3, 1));
    // The box may not take the place of a better reading that already stands for the lower line.
    third = sized(reading(2, SECOND, 100, 920, 400), 20, 0.6);
    CHECK(KEEPS(((OcrReading[]){ first, second, third, box }), 4, 3, 2));
    // The upper line was read before the lower one, but is kept behind it.
    OcrReading seen = sized(reading(0, FIRST, 100, 920, 400), 20, 0.6);
    OcrReading late = sized(reading(2, SECOND, 100, 900, 400), 40, 0.9);
    CHECK(KEEPS(((OcrReading[]){ seen, first, second, late }), 4, 3, 1));
    // Two pieces side by side are one line.
    first.w = 200;
    second = sized(reading(1, SECOND, 300, 900, 200), 20, 0.5);
    CHECK(KEEPS(((OcrReading[]){ box, first, second }), 3, 0));
    CHECK(KEEPS(((OcrReading[]){ first, second, box }), 3, 2));
    return 0;
}

int32_t ocr_tiles_not_finite(void) {
    const double bad[] = { NAN, INFINITY, -INFINITY };
    size_t keep[2], kept;
    for (int i = 0; i < 3; ++i) {
        for (int field = 0; field < 4; ++field) {
            OcrReading lines[] = { reading(0, FIRST, 100, 900, 200), reading(0, FIRST, 100, 930, 200) };
            double *box[] = { &lines[1].x, &lines[1].y, &lines[1].w, &lines[1].h };
            *box[field] = bad[i];
            CHECK(!spatter_ocr_merge(lines, 2, IMAGE_H, keep, &kept));
        }
    }
    return 0;
}

static bool area_is(OcrArea a, uint32_t left, uint32_t top, uint32_t width, uint32_t height) {
    return a.left == left && a.top == top && a.width == width && a.height == height;
}

int32_t ocr_tiles_seam_areas(void) {
    CHECK(spatter_ocr_area_count(0, 5000, 4096, 4096) == 0 && spatter_ocr_area_count(5000, 0, 4096, 4096) == 0);
    CHECK(spatter_ocr_area_count(4096, 4096, 4096, 4096) == 1);
    CHECK(area_is(spatter_ocr_area_at(4096, 4096, 4096, 4096, 0), 0, 0, 4096, 4096));
    CHECK(spatter_ocr_area_count(5120, 2880, 4096, 5120) == 1);
    CHECK(area_is(spatter_ocr_area_at(5120, 2880, 4096, 5120, 0), 0, 0, 5120, 2880));

    CHECK(spatter_ocr_area_count(4096, 4097, 4096, 4096) == 2);
    CHECK(area_is(spatter_ocr_area_at(4096, 4097, 4096, 4096, 0), 0, 0, 4096, 3200));
    CHECK(area_is(spatter_ocr_area_at(4096, 4097, 4096, 4096, 1), 0, 897, 4096, 3200));

    const uint32_t tops[] = { 0, 2933, 5866, 8800 };
    CHECK(spatter_ocr_area_count(1440, 12000, 4096, 1440) == 4);
    for (uint32_t i = 0; i < 4; ++i) CHECK(area_is(spatter_ocr_area_at(1440, 12000, 4096, 1440, i), 0, tops[i], 1440, 3200));

    // Two areas that overlap by 200 px reach down to 6200 px.
    CHECK(spatter_ocr_area_count(1440, 6200, 4096, 1440) == 2);
    CHECK(spatter_ocr_area_count(1440, 6201, 4096, 1440) == 3);

    CHECK(spatter_ocr_area_count(5120, 2880, 3200, 3200) == 3);
    for (uint32_t i = 0; i < 3; ++i) CHECK(area_is(spatter_ocr_area_at(5120, 2880, 3200, 3200, i), i * 960, 0, 3200, 2880));
    CHECK(spatter_ocr_area_count(3840, 2160, 2600, 2600) == 3);
    for (uint32_t i = 0; i < 3; ++i) CHECK(area_is(spatter_ocr_area_at(3840, 2160, 2600, 2600, i), i * 620, 0, 2600, 2160));
    CHECK(spatter_ocr_area_count(10400, 200, 10000, 10000) == 2);
    for (uint32_t i = 0; i < 2; ++i) CHECK(area_is(spatter_ocr_area_at(10400, 200, 10000, 10000, i), i * 400, 0, 10000, 200));

    CHECK(spatter_ocr_area_count(16384, 16384, 4096, 16384) == 6);
    CHECK(spatter_ocr_area_count(16384, 16384, 2600, 2600) == 105);
    // From top to bottom, and from left to right in a row.
    CHECK(area_is(spatter_ocr_area_at(16384, 16384, 2600, 2600, 14), 13784, 0, 2600, 2600));
    CHECK(area_is(spatter_ocr_area_at(16384, 16384, 2600, 2600, 15), 0, 2297, 2600, 2600));
    CHECK(area_is(spatter_ocr_area_at(16384, 16384, 2600, 2600, 104), 13784, 13784, 2600, 2600));
    return 0;
}

int32_t ocr_tiles_seam_whole_keys(void) {
    const uint32_t limits[] = { 2600, 3200, 10000 };
    const uint32_t widths[] = { 200, 2601, 3201, 3840, 5120, 10001, 10400, 16384 };
    const uint32_t heights[] = { 200, 2880, 3201, 10001, 16384 };
    for (int k = 0; k < 3 * 8 * 5; ++k) {
        uint32_t limit = limits[k % 3], w = widths[k / 3 % 8], h = heights[k / 24];
        uint32_t n = spatter_ocr_area_count(w, h, limit, limit);
        OcrArea last = spatter_ocr_area_at(w, h, limit, limit, 0);
        CHECK(n >= 1 && last.left == 0 && last.top == 0);
        for (uint32_t i = 1; i < n; ++i) {
            OcrArea a = spatter_ocr_area_at(w, h, limit, limit, i);
            CHECK(a.width <= limit && a.height <= limit && a.left + a.width <= w && a.top + a.height <= h);
            if (a.top == last.top) {
                CHECK(a.left > last.left && a.left + limit * 3 / 5 <= last.left + last.width);
            } else {
                CHECK(last.left + last.width == w && a.left == 0);
                CHECK(a.top > last.top && a.top + 200 <= last.top + last.height);
            }
            last = a;
        }
        CHECK(last.left + last.width == w && last.top + last.height == h);
    }

    // Every place of a 400 px key over x=3168, where a 5120 px image used to be cut.
    for (uint32_t x = 3168 - 399; x <= 3168; ++x) {
        bool whole = false;
        for (uint32_t i = 0; i < spatter_ocr_area_count(5120, 2880, 3200, 3200); ++i) {
            OcrArea a = spatter_ocr_area_at(5120, 2880, 3200, 3200, i);
            whole = whole || (a.left <= x && x + 400 <= a.left + a.width);
        }
        CHECK(whole);
    }
    return 0;
}

// What area `i` of a 5120 px wide image, read in columns of 3200 px, shows of a line from `x` to `end`.
static OcrReading seen_by(uint32_t i, double x, double end) {
    OcrArea area = spatter_ocr_area_at(5120, IMAGE_H, 3200, 3200, i);
    x = fmax(x, area.left);
    end = fmin(end, area.left + area.width);
    OcrReading line = spatter_ocr_area_reading(area, 5120, x, 900, end - x, 20);
    line.request = i;
    line.text = WORDS;
    line.text_len = 7;
    return line;
}

int32_t ocr_tiles_seam_pieces(void) {
    // The columns start at 0, 960, and 1920. Only the second one shows the whole line.
    OcrReading left = seen_by(0, 1800, 3400), whole = seen_by(1, 1800, 3400), right = seen_by(2, 1800, 3400);
    CHECK(left.tile.top == 0 && left.tile.height == IMAGE_H);
    CHECK(!left.cut_left && left.cut_right && !whole.cut_left && !whole.cut_right && right.cut_left && !right.cut_right);
    CHECK(KEEPS(((OcrReading[]){ left, whole, right }), 3, 1));
    CHECK(KEEPS(((OcrReading[]){ left, right, whole }), 3, 2));
    CHECK(KEEPS(((OcrReading[]){ whole, left, right }), 3, 0));
    CHECK(KEEPS(((OcrReading[]){ whole, right, left }), 3, 0));
    CHECK(KEEPS(((OcrReading[]){ right, left, whole }), 3, 2));
    CHECK(KEEPS(((OcrReading[]){ right, whole, left }), 3, 1));

    // The edges of the image cut nothing, and neither does an area that is a line height away.
    CHECK(!seen_by(0, 0, 100).cut_left && !seen_by(2, 5000, 5120).cut_right);
    CHECK(seen_by(0, 100, 3181).cut_right && !seen_by(0, 100, 3180).cut_right);
    CHECK(seen_by(1, 979, 2000).cut_left && !seen_by(1, 980, 2000).cut_left);

    // When each contains the other, the one that is not cut stays, although it is shorter.
    OcrReading cut = seen_by(0, 2000, 3190), other = seen_by(1, 2000, 3190);
    other.text_len = 6;
    CHECK(wins(other, cut));
    cut = seen_by(1, 970, 2000);
    other = seen_by(0, 970, 2000);
    other.text_len = 6;
    CHECK(wins(other, cut));

    // The second area of a tall image starts at 2933 and shows only the lower half of this line.
    OcrReading full = spatter_ocr_area_reading(spatter_ocr_area_at(1440, 12000, 4096, 1440, 0), 1440, 100, 2920, 200, 20);
    OcrReading half = spatter_ocr_area_reading(spatter_ocr_area_at(1440, 12000, 4096, 1440, 1), 1440, 100, 2933, 200, 11);
    half.request = 1;
    full.text = half.text = WORDS;
    full.text_len = 2;
    half.text_len = 3;
    size_t keep[2], kept = 0;
    CHECK(spatter_ocr_merge((OcrReading[]){ full, half }, 2, 12000, keep, &kept) && kept == 1 && keep[0] == 0);
    CHECK(spatter_ocr_merge((OcrReading[]){ half, full }, 2, 12000, keep, &kept) && kept == 1 && keep[0] == 1);
    return 0;
}

int32_t ocr_tiles_seam_last_letter(void) {
    // The cut reading is longer at the other end, but the last letter is only in the second one.
    OcrReading cut = seen_by(0, 2000, 3195), rest = seen_by(1, 2030, 3205);
    CHECK(KEEPS(((OcrReading[]){ cut, rest }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ rest, cut }), 2, 0, 1));
    cut = seen_by(1, 965, 2030);
    rest = seen_by(0, 955, 2000);
    CHECK(KEEPS(((OcrReading[]){ cut, rest }), 2, 0, 1));
    CHECK(KEEPS(((OcrReading[]){ rest, cut }), 2, 0, 1));
    return 0;
}

// The same line with another text, a u"" literal.
#define SAYS(line, literal) says(line, literal, sizeof(literal) / sizeof(uint16_t) - 1)
static OcrReading says(OcrReading line, const uint16_t *text, size_t text_len) {
    line.text = text;
    line.text_len = text_len;
    return line;
}

// Whether the merge keeps the first `merged` lines in `expected`, and the others are then put back.
static bool puts_back(const OcrReading *lines, size_t count, size_t merged, const size_t *expected, size_t n) {
    size_t keep[MAX_LINES + 1], kept = 0;
    keep[count] = NONE;  // one past the room that the function may use
    if (!spatter_ocr_merge(lines, count, IMAGE_H, keep, &kept) || kept != merged) return false;
    if (!spatter_ocr_keep_other_texts(lines, count, keep, &kept) || kept != n || keep[count] != NONE) return false;
    for (size_t i = 0; i < n; ++i) if (keep[i] != expected[i]) return false;
    return true;
}
#define PUTS_BACK(lines, count, merged, ...) \
    puts_back(lines, count, merged, (const size_t[]){ __VA_ARGS__ }, sizeof((size_t[]){ __VA_ARGS__ }) / sizeof(size_t))

int32_t ocr_tiles_seam_other_texts(void) {
    // Two columns read the same line, and only one reads it right. Nothing tells which one.
    OcrReading right = SAYS(seen_by(0, 1000, 1271), u"user=ops-team@example.net logged in");
    OcrReading wrong = SAYS(seen_by(1, 1000, 1271), u"usersops-teamGexample.net logged in");
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong }), 2, 1, 0, 1));
    CHECK(PUTS_BACK(((OcrReading[]){ wrong, right }), 2, 1, 0, 1));
    right.text_len -= 1;
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong }), 2, 1, 1, 0));
    right.text_len += 1;

    // It goes to the end: the lines that were next to each other still are.
    OcrReading under = SAYS(seen_by(0, 1000, 1271), u"under it");
    under.y = 930;
    CHECK(PUTS_BACK(((OcrReading[]){ right, under, wrong }), 3, 2, 0, 1, 2));

    // The same text is not put back twice, and not at all when a line there was kept with it.
    OcrReading again = wrong;
    again.request = 2;
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong, again }), 3, 1, 0, 1));
    again = right;
    again.request = 2;
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong, again }), 3, 1, 0, 1));
    CHECK(PUTS_BACK(((OcrReading[]){ right, again }), 2, 1, 0));

    // Several are put back in the order in which they were read.
    again = SAYS(again, u"user-ops-team@exarnple.net logged in");
    again.text_len = right.text_len;
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong, again }), 3, 1, 0, 1, 2));

    // A piece stays dropped when its text is a part of the whole line: its start, middle, or end.
    OcrReading piece = seen_by(1, 1050, 1150);
    OcrReading pieces[] = { SAYS(piece, u"user=ops"), SAYS(piece, u"team@example"), SAYS(piece, u"logged in") };
    for (int i = 0; i < 3; ++i) {
        piece = pieces[i];
        CHECK(PUTS_BACK(((OcrReading[]){ right, piece }), 2, 1, 0));
        CHECK(PUTS_BACK(((OcrReading[]){ piece, right }), 2, 1, 1));
    }
    // Only the start of the piece is there, at the end of the line.
    CHECK(PUTS_BACK(((OcrReading[]){ right, SAYS(piece, u"logged in!") }), 2, 1, 0, 1));

    // The text of a line at another place does not count, neither below nor beside.
    under = SAYS(under, u"usersops-teamGexample.net logged in");
    CHECK(PUTS_BACK(((OcrReading[]){ right, under, wrong }), 3, 2, 0, 1, 2));
    under.y = right.y;
    under.x = 1300;
    CHECK(PUTS_BACK(((OcrReading[]){ right, under, wrong }), 3, 2, 0, 1, 2));

    // Nor does it when that line covers only a part of the dropped one.
    under.x = 1200;
    CHECK(PUTS_BACK(((OcrReading[]){ right, under, wrong }), 3, 2, 0, 1, 2));

    // Nor when it is the next line, above or below, although the boxes overlap: by 1 of 20 px, or by
    // most of their height in dense text.
    under.x = right.x;
    const double gaps[] = { -30, 30, -19, 19 };
    for (int i = 0; i < 4; ++i) {
        under.y = right.y + gaps[i];
        CHECK(PUTS_BACK(((OcrReading[]){ right, under, wrong }), 3, 2, 0, 1, 2));
    }
    OcrReading high = sized(right, 69, 0), next = sized(under, 69, 0), other = sized(wrong, 69, 0);
    for (int side = -1; side <= 1; side += 2) {
        next.y = high.y + side * 17;
        CHECK(PUTS_BACK(((OcrReading[]){ high, next, other }), 3, 2, 0, 1, 2));
    }

    // Two requests may place one line an eighth of the lower box apart, here 2.5 px, and no more.
    again = right;
    again.request = 1;
    for (int side = -1; side <= 1; side += 2) {
        again.y = right.y + side * 2;
        CHECK(PUTS_BACK(((OcrReading[]){ right, again }), 2, 1, 0));
        again.y = right.y + side * 3;
        CHECK(PUTS_BACK(((OcrReading[]){ right, again }), 2, 1, 0, 1));
    }
    again.y = right.y - 3;
    CHECK(PUTS_BACK(((OcrReading[]){ sized(right, 30, 0.5), again }), 2, 1, 0, 1));

    // Texts that differ only in the last letter are two texts.
    wrong = SAYS(wrong, u"user=ops-team@example.net logged im");
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong }), 2, 1, 0, 1));
    CHECK(PUTS_BACK(((OcrReading[]){ wrong, right }), 2, 1, 0, 1));

    // A line whose box is empty is kept by the merge and is not written a second time.
    OcrReading empty = SAYS(reading(2, SECOND, 0, 0, 0), u"no words");
    empty.h = 0;
    CHECK(PUTS_BACK(((OcrReading[]){ right, wrong, empty }), 3, 2, 0, 2, 1));

    size_t none = NONE, kept = 0;
    CHECK(spatter_ocr_keep_other_texts(&right, 0, &none, &kept) && kept == 0 && none == NONE);
    return 0;
}
