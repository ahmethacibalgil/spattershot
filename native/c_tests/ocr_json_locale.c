// The shipped source itself, so the test cannot drift from what Linux builds.
#include "../linux/ocr_json.c"

#include <locale.h>
#include <stdint.h>
#include <xlocale.h>

static char *json_with_x(double x) {
    char first[] = "api", second[] = "key", text[] = "api key";
    OcrTok toks[] = {
        { first, x, 0.25, 0.2, 0.0625 },
        { second, 0.4, 0.25, 0.225, 0.0625 },
    };
    OcrLine line = {
        .toks = toks, .tok_count = 2, .tok_cap = 2,
        .x = x, .y = 0.25, .w = 0.5, .h = 0.0625, .text = text,
    };
    OcrLineVec lines = { &line, 1, 1 };
    return spatter_lnx_lines_json(&lines);
}

// Writes the JSON of one fixed line with `x` in the locale `name`. Returns its length, 0 when the
// serializer refuses, -1 when the locale is not installed, -2 when it does not use `separator`.
// At most `cap` bytes are written; a length above `cap` means that the output was cut.
int64_t ocr_json_in_locale(const char *name, uint32_t separator, double x, uint8_t *out, size_t cap) {
    locale_t loc = newlocale(LC_ALL_MASK, name, (locale_t)0);
    if (!loc) return -1;
    // Only this thread changes its locale, so tests that run at the same time are not affected.
    locale_t old = uselocale(loc);
    if (!old) {
        freelocale(loc);
        return -1;
    }

    int64_t result = -2;
    char probe[16];
    int n = snprintf(probe, sizeof(probe), "%.1f", 0.5);
    if (n == 3 && (unsigned char)probe[1] == separator) {
        char *json = json_with_x(x);
        size_t len = json ? strlen(json) : 0;
        if (len > 0) memcpy(out, json, len < cap ? len : cap);
        free(json);
        result = (int64_t)len;
    }

    uselocale(old);
    freelocale(loc);
    return result;
}
