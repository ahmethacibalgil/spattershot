#include "ocr_json.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Standard C only: native/c_tests also builds this file on macOS.

static bool strbuf_append(char **buf, size_t *len, size_t *cap, const char *s, size_t slen) {
    if (*len + slen + 1 > *cap) {
        size_t ncap = *cap == 0 ? 512 : *cap * 2;
        while (ncap < *len + slen + 1) ncap *= 2;
        char *nb = (char *)realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, s, slen);
    *len += slen;
    (*buf)[*len] = '\0';
    return true;
}

static bool strbuf_append_json_str(char **buf, size_t *len, size_t *cap, const char *s) {
    if (!strbuf_append(buf, len, cap, "\"", 1)) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        unsigned char c = *p;
        switch (c) {
            case '"':  if (!strbuf_append(buf, len, cap, "\\\"", 2)) return false; break;
            case '\\': if (!strbuf_append(buf, len, cap, "\\\\", 2)) return false; break;
            case '\b': if (!strbuf_append(buf, len, cap, "\\b", 2)) return false; break;
            case '\f': if (!strbuf_append(buf, len, cap, "\\f", 2)) return false; break;
            case '\n': if (!strbuf_append(buf, len, cap, "\\n", 2)) return false; break;
            case '\r': if (!strbuf_append(buf, len, cap, "\\r", 2)) return false; break;
            case '\t': if (!strbuf_append(buf, len, cap, "\\t", 2)) return false; break;
            default:
                if (c < 0x20u) {
                    char esc[8];
                    int n = snprintf(esc, sizeof(esc), "\\u%04x", (unsigned int)c);
                    if (n <= 0 || !strbuf_append(buf, len, cap, esc, (size_t)n)) return false;
                } else {
                    char ch = (char)c;
                    if (!strbuf_append(buf, len, cap, &ch, 1)) return false;
                }
                break;
        }
    }
    return strbuf_append(buf, len, cap, "\"", 1);
}

// Appends `v` with six decimals. printf would take the decimal separator from the user's locale,
// and "0,125000" is not JSON, so the digits come from an integer. NaN and huge values are refused.
static bool strbuf_append_coord(char **buf, size_t *len, size_t *cap, double v) {
    if (!(v > -1e6 && v < 1e6)) return false;
    unsigned long long millionths = (unsigned long long)llround(fabs(v) * 1e6);
    const char *sign = (v < 0.0 && millionths > 0) ? "-" : "";
    char num[32];
    int n = snprintf(num, sizeof(num), "%s%llu.%06llu",
                     sign, millionths / 1000000u, millionths % 1000000u);
    return n > 0 && (size_t)n < sizeof(num) && strbuf_append(buf, len, cap, num, (size_t)n);
}

static bool strbuf_append_box(char **buf, size_t *len, size_t *cap, double x, double y, double w, double h) {
    return strbuf_append(buf, len, cap, ",\"x\":", 5) && strbuf_append_coord(buf, len, cap, x)
        && strbuf_append(buf, len, cap, ",\"y\":", 5) && strbuf_append_coord(buf, len, cap, y)
        && strbuf_append(buf, len, cap, ",\"w\":", 5) && strbuf_append_coord(buf, len, cap, w)
        && strbuf_append(buf, len, cap, ",\"h\":", 5) && strbuf_append_coord(buf, len, cap, h);
}

char *spatter_lnx_lines_json(const OcrLineVec *v) {
    char *out = NULL;
    size_t len = 0, cap = 0;
    if (!strbuf_append(&out, &len, &cap, "[", 1)) return NULL;
    for (size_t i = 0; i < v->count; ++i) {
        const OcrLine *l = &v->items[i];
        if (!l->text || l->text[0] == '\0') continue;
        if (i > 0) {
            if (!strbuf_append(&out, &len, &cap, ",", 1)) goto fail;
        }
        if (!strbuf_append(&out, &len, &cap, "{\"text\":", 8)) goto fail;
        if (!strbuf_append_json_str(&out, &len, &cap, l->text)) goto fail;
        if (!strbuf_append_box(&out, &len, &cap, l->x, l->y, l->w, l->h)) goto fail;
        if (!strbuf_append(&out, &len, &cap, ",\"tokens\":[", 11)) goto fail;
        for (size_t j = 0; j < l->tok_count; ++j) {
            const OcrTok *t = &l->toks[j];
            if (j > 0 && !strbuf_append(&out, &len, &cap, ",", 1)) goto fail;
            if (!strbuf_append(&out, &len, &cap, "{\"text\":", 8)) goto fail;
            if (!strbuf_append_json_str(&out, &len, &cap, t->text)) goto fail;
            if (!strbuf_append_box(&out, &len, &cap, t->x, t->y, t->w, t->h)) goto fail;
            if (!strbuf_append(&out, &len, &cap, "}", 1)) goto fail;
        }
        if (!strbuf_append(&out, &len, &cap, "]}", 2)) goto fail;
    }
    if (!strbuf_append(&out, &len, &cap, "]", 1)) goto fail;
    return out;
fail:
    free(out);
    return NULL;
}
