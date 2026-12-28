#include "internal.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// High-accuracy local Linux OCR engine using `tesseract` CLI (0-network, zero cloud).
// Mirrors the battle-tested preprocessing from native/win/winrt_ocr.cpp:
//   - composites straight alpha over opaque white
//   - detects dark-mode UIs (avg luminance < 110) and auto-inverts to dark-on-light
//   - stretches percentile contrast [p2, p98] -> [0, 255] when beneficial
//   - adaptively upscales up to 2x for small UI fonts (capped at max_dim)
//   - splits tall scrolling / 5K images into overlapping tiles (64px overlap) with dedup
//   - prefers `eng+tur` when Turkish traineddata is installed, falls back cleanly to `eng`
//   - parses TSV word-level boxes and outputs Apple Vision bottom-left normalized JSON

typedef struct {
    char *text;
    double x;
    double y;
    double w;
    double h;
} OcrTok;

typedef struct {
    int key_block;
    int key_par;
    int key_line;
    OcrTok *toks;
    size_t tok_count;
    size_t tok_cap;
    double x;
    double y;
    double w;
    double h;
    char *text;
} OcrLine;

typedef struct {
    OcrLine *items;
    size_t count;
    size_t cap;
} OcrLineVec;

static void line_free(OcrLine *l) {
    if (!l) return;
    for (size_t i = 0; i < l->tok_count; ++i) {
        free(l->toks[i].text);
    }
    free(l->toks);
    free(l->text);
    memset(l, 0, sizeof(*l));
}

static void linevec_free(OcrLineVec *v) {
    if (!v) return;
    for (size_t i = 0; i < v->count; ++i) {
        line_free(&v->items[i]);
    }
    free(v->items);
    v->items = NULL;
    v->count = 0;
    v->cap = 0;
}

static bool linevec_push(OcrLineVec *v, OcrLine line) {
    if (v->count == v->cap) {
        size_t ncap = v->cap == 0 ? 16 : v->cap * 2;
        OcrLine *nitems = (OcrLine *)realloc(v->items, ncap * sizeof(OcrLine));
        if (!nitems) return false;
        v->items = nitems;
        v->cap = ncap;
    }
    v->items[v->count++] = line;
    return true;
}

static bool line_push_tok(OcrLine *l, const char *text, double x, double y, double w, double h) {
    if (l->tok_count == l->tok_cap) {
        size_t ncap = l->tok_cap == 0 ? 8 : l->tok_cap * 2;
        OcrTok *ntoks = (OcrTok *)realloc(l->toks, ncap * sizeof(OcrTok));
        if (!ntoks) return false;
        l->toks = ntoks;
        l->tok_cap = ncap;
    }
    char *copy = spatter_lnx_strdup(text);
    if (!copy) return false;
    l->toks[l->tok_count++] = (OcrTok){ copy, x, y, w, h };
    return true;
}

static void line_finalize_bounds_and_text(OcrLine *l) {
    if (l->tok_count == 0) {
        l->text = spatter_lnx_strdup("");
        l->x = l->y = l->w = l->h = 0.0;
        return;
    }
    size_t total_len = 0;
    double lx = l->toks[0].x;
    double ly = l->toks[0].y;
    double rx = lx + l->toks[0].w;
    double ry = ly + l->toks[0].h;
    for (size_t i = 0; i < l->tok_count; ++i) {
        total_len += strlen(l->toks[i].text) + (i > 0 ? 1 : 0);
        if (l->toks[i].x < lx) lx = l->toks[i].x;
        if (l->toks[i].y < ly) ly = l->toks[i].y;
        if (l->toks[i].x + l->toks[i].w > rx) rx = l->toks[i].x + l->toks[i].w;
        if (l->toks[i].y + l->toks[i].h > ry) ry = l->toks[i].y + l->toks[i].h;
    }
    char *joined = (char *)malloc(total_len + 1);
    if (joined) {
        size_t pos = 0;
        for (size_t i = 0; i < l->tok_count; ++i) {
            if (i > 0) joined[pos++] = ' ';
            size_t tlen = strlen(l->toks[i].text);
            memcpy(joined + pos, l->toks[i].text, tlen);
            pos += tlen;
        }
        joined[pos] = '\0';
    }
    l->text = joined;
    l->x = lx;
    l->y = ly;
    l->w = rx - lx;
    l->h = ry - ly;
}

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

static char *serialize_lines_json(const OcrLineVec *v) {
    char *out = NULL;
    size_t len = 0, cap = 0;
    if (!strbuf_append(&out, &len, &cap, "[", 1)) return NULL;
    char num[160];
    for (size_t i = 0; i < v->count; ++i) {
        const OcrLine *l = &v->items[i];
        if (!l->text || l->text[0] == '\0') continue;
        if (i > 0) {
            if (!strbuf_append(&out, &len, &cap, ",", 1)) goto oom;
        }
        if (!strbuf_append(&out, &len, &cap, "{\"text\":", 8)) goto oom;
        if (!strbuf_append_json_str(&out, &len, &cap, l->text)) goto oom;
        int n = snprintf(num, sizeof(num), ",\"x\":%.6f,\"y\":%.6f,\"w\":%.6f,\"h\":%.6f,\"tokens\":[",
                         l->x, l->y, l->w, l->h);
        if (n <= 0 || !strbuf_append(&out, &len, &cap, num, (size_t)n)) goto oom;
        for (size_t j = 0; j < l->tok_count; ++j) {
            const OcrTok *t = &l->toks[j];
            if (j > 0 && !strbuf_append(&out, &len, &cap, ",", 1)) goto oom;
            if (!strbuf_append(&out, &len, &cap, "{\"text\":", 8)) goto oom;
            if (!strbuf_append_json_str(&out, &len, &cap, t->text)) goto oom;
            int tn = snprintf(num, sizeof(num), ",\"x\":%.6f,\"y\":%.6f,\"w\":%.6f,\"h\":%.6f}",
                              t->x, t->y, t->w, t->h);
            if (tn <= 0 || !strbuf_append(&out, &len, &cap, num, (size_t)tn)) goto oom;
        }
        if (!strbuf_append(&out, &len, &cap, "]}", 2)) goto oom;
    }
    if (!strbuf_append(&out, &len, &cap, "]", 1)) goto oom;
    return out;
oom:
    free(out);
    return NULL;
}

// Deduplicate lines coming from overlapping tiles (matches native/win/winrt_ocr.cpp).
static void append_dedup_line(OcrLineVec *all, OcrLine cand) {
    if (!cand.text || cand.text[0] == '\0') {
        line_free(&cand);
        return;
    }
    double cy = cand.y + cand.h * 0.5;
    for (size_t i = 0; i < all->count; ++i) {
        const OcrLine *ex = &all->items[i];
        if (ex->text && strcmp(ex->text, cand.text) == 0) {
            double ecy = ex->y + ex->h * 0.5;
            double m = ex->h < cand.h ? ex->h : cand.h;
            double tol = 0.5 * (m > 0.002 ? m : 0.002);
            if (fabs(cy - ecy) <= tol && fabs(ex->x - cand.x) <= 0.05) {
                line_free(&cand);
                return;
            }
        }
    }
    if (!linevec_push(all, cand)) {
        line_free(&cand);
    }
}

// Preprocess a tile into a grayscale P5 PGM buffer ready to pipe to `tesseract stdin stdout`.
static uint8_t *preprocess_tile_to_pgm(
    const uint8_t *src_rgba,
    uint64_t full_w,
    uint32_t tx,
    uint32_t ty,
    uint32_t tw,
    uint32_t th,
    uint32_t max_dim,
    uint32_t *out_w,
    uint32_t *out_h,
    size_t *out_pgm_len
) {
    uint64_t src_px = (uint64_t)tw * (uint64_t)th;
    if (src_px == 0) return NULL;
    uint8_t *luma = (uint8_t *)malloc((size_t)src_px);
    if (!luma) return NULL;

    uint64_t hist[256] = {0};
    uint64_t sum_lum = 0;

    for (uint32_t y = 0; y < th; ++y) {
        const uint8_t *row = src_rgba + ((uint64_t)(ty + y) * full_w + tx) * 4ULL;
        size_t dst_row = (size_t)y * tw;
        for (uint32_t x = 0; x < tw; ++x) {
            uint32_t r = row[x * 4u + 0];
            uint32_t g = row[x * 4u + 1];
            uint32_t b = row[x * 4u + 2];
            uint32_t a = row[x * 4u + 3];
            if (a < 255u) {
                r = (r * a + 255u * (255u - a) + 127u) / 255u;
                g = (g * a + 255u * (255u - a) + 127u) / 255u;
                b = (b * a + 255u * (255u - a) + 127u) / 255u;
            }
            uint8_t yv = (uint8_t)((54u * r + 183u * g + 19u * b) >> 8);
            luma[dst_row + x] = yv;
            hist[yv]++;
            sum_lum += yv;
        }
    }

    double avg_lum = (double)sum_lum / (double)src_px;
    bool invert_dark = (avg_lum < 110.0);

    uint64_t eff_hist[256];
    if (invert_dark) {
        for (int i = 0; i < 256; ++i) eff_hist[255 - i] = hist[i];
    } else {
        memcpy(eff_hist, hist, sizeof(eff_hist));
    }

    uint64_t p2_target = (uint64_t)((double)src_px * 0.02);
    uint64_t p98_target = (uint64_t)((double)src_px * 0.98);
    uint64_t acc = 0;
    uint8_t p2 = 0, p98 = 255;
    bool found_lo = false, found_hi = false;
    for (int i = 0; i < 256; ++i) {
        acc += eff_hist[i];
        if (!found_lo && acc >= p2_target) { p2 = (uint8_t)i; found_lo = true; }
        if (!found_hi && acc >= p98_target) { p98 = (uint8_t)i; found_hi = true; }
    }

    bool do_stretch = (p98 > p2 + 23u) && (p2 > 12u || p98 < 243u);
    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) {
        int v = invert_dark ? (255 - i) : i;
        if (do_stretch) {
            if (v <= p2) v = 0;
            else if (v >= p98) v = 255;
            else v = (v - p2) * 255 / (p98 - p2);
        }
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        lut[i] = (uint8_t)v;
    }
    for (size_t i = 0; i < (size_t)src_px; ++i) {
        luma[i] = lut[luma[i]];
    }

    // Adaptive upscale for crisp small UI font recognition (capped at max_dim).
    uint32_t max_side = tw > th ? tw : th;
    uint32_t min_side = tw < th ? tw : th;
    double scale = 1.0;
    if (max_side > max_dim) {
        scale = (double)max_dim / (double)max_side;
    } else if (max_side * 2u <= max_dim && min_side < 1200u) {
        scale = 2.0;
    } else if ((uint32_t)floor((double)max_side * 1.5) <= max_dim && min_side < 1600u) {
        scale = 1.5;
    }

    uint32_t pw = (uint32_t)llround((double)tw * scale);
    uint32_t ph = (uint32_t)llround((double)th * scale);
    if (pw < 1u) pw = 1u;
    if (ph < 1u) ph = 1u;
    if (pw > max_dim) pw = max_dim;
    if (ph > max_dim) ph = max_dim;

    // Add a small 8px white quiet border so edge characters never clip inside Tesseract.
    const uint32_t pad = 8u;
    uint32_t bw = pw + pad * 2u;
    uint32_t bh = ph + pad * 2u;

    char header[64];
    int hlen = snprintf(header, sizeof(header), "P5\n%u %u\n255\n", bw, bh);
    if (hlen <= 0) {
        free(luma);
        return NULL;
    }
    size_t img_bytes = (size_t)bw * (size_t)bh;
    size_t total = (size_t)hlen + img_bytes;
    uint8_t *pgm = (uint8_t *)malloc(total);
    if (!pgm) {
        free(luma);
        return NULL;
    }
    memcpy(pgm, header, (size_t)hlen);
    uint8_t *dst = pgm + hlen;
    memset(dst, 255, img_bytes);

    if (pw == tw && ph == th) {
        for (uint32_t y = 0; y < ph; ++y) {
            memcpy(dst + (size_t)(y + pad) * bw + pad, luma + (size_t)y * tw, tw);
        }
    } else {
        double sx_step = (double)tw / (double)pw;
        double sy_step = (double)th / (double)ph;
        for (uint32_t dy = 0; dy < ph; ++dy) {
            double sy = ((double)dy + 0.5) * sy_step - 0.5;
            if (sy < 0.0) sy = 0.0;
            if (sy > (double)(th - 1u)) sy = (double)(th - 1u);
            uint32_t y0 = (uint32_t)floor(sy);
            uint32_t y1 = y0 + 1u < th ? y0 + 1u : th - 1u;
            double fy = sy - (double)y0;
            const uint8_t *r0 = luma + (size_t)y0 * tw;
            const uint8_t *r1 = luma + (size_t)y1 * tw;
            uint8_t *dr = dst + (size_t)(dy + pad) * bw + pad;
            for (uint32_t dx = 0; dx < pw; ++dx) {
                double sx = ((double)dx + 0.5) * sx_step - 0.5;
                if (sx < 0.0) sx = 0.0;
                if (sx > (double)(tw - 1u)) sx = (double)(tw - 1u);
                uint32_t x0 = (uint32_t)floor(sx);
                uint32_t x1 = x0 + 1u < tw ? x0 + 1u : tw - 1u;
                double fx = sx - (double)x0;
                double v00 = (double)r0[x0], v10 = (double)r0[x1];
                double v01 = (double)r1[x0], v11 = (double)r1[x1];
                double v = (v00 * (1.0 - fx) + v10 * fx) * (1.0 - fy)
                         + (v01 * (1.0 - fx) + v11 * fx) * fy;
                int iv = (int)llround(v);
                if (iv < 0) iv = 0;
                if (iv > 255) iv = 255;
                dr[dx] = (uint8_t)iv;
            }
        }
    }

    free(luma);
    *out_w = pw;
    *out_h = ph;
    *out_pgm_len = total;
    return pgm;
}

static pthread_once_t g_lang_once = PTHREAD_ONCE_INIT;
static const char *g_tess_lang = "eng";

static void detect_tess_lang(void) {
    if (!spatter_lnx_has_cmd("tesseract")) {
        g_tess_lang = "eng";
        return;
    }
    char *argv[] = { "tesseract", "--list-langs", NULL };
    uint8_t *out = NULL;
    size_t out_len = 0;
    int rc = spatter_lnx_run_argv_cap(argv, NULL, 0, &out, &out_len, 256u * 1024u);
    if (rc == 0 && out) {
        bool has_eng = false;
        bool has_tur = false;
        char *save = NULL;
        for (char *tok = strtok_r((char *)out, "\r\n", &save); tok; tok = strtok_r(NULL, "\r\n", &save)) {
            if (strcmp(tok, "eng") == 0) has_eng = true;
            else if (strcmp(tok, "tur") == 0) has_tur = true;
        }
        if (has_eng && has_tur) g_tess_lang = "eng+tur";
        else if (has_tur) g_tess_lang = "tur";
        else g_tess_lang = "eng";
    }
    free(out);
}

static char *trim_ascii_ws(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

static void parse_tesseract_tsv(
    char *tsv,
    uint32_t tx,
    uint32_t ty,
    uint32_t tw,
    uint32_t th,
    uint32_t proc_w,
    uint32_t proc_h,
    uint32_t full_w,
    uint32_t full_h,
    bool use_tiling,
    OcrLineVec *out_lines
) {
    const double pad = 8.0;
    double sx_to_tile = (double)tw / (double)proc_w;
    double sy_to_tile = (double)th / (double)proc_h;
    double inv_full_w = 1.0 / (double)full_w;
    double inv_full_h = 1.0 / (double)full_h;

    OcrLineVec tile_lines = {0};
    bool first_header = true;
    char *p = tsv;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol) *eol = '\0';
        size_t llen = strlen(p);
        if (llen > 0 && p[llen - 1] == '\r') p[--llen] = '\0';

        if (first_header) {
            first_header = false;
            p = eol ? (eol + 1) : (p + llen);
            continue;
        }
        if (llen == 0) {
            p = eol ? (eol + 1) : (p + llen);
            continue;
        }

        // Tesseract TSV columns (tab-separated, 12 fields):
        // 0:level 1:page_num 2:block_num 3:par_num 4:line_num 5:word_num
        // 6:left 7:top 8:width 9:height 10:conf 11:text
        char *cols[12] = {0};
        int ci = 0;
        char *cur = p;
        cols[ci++] = cur;
        while (ci < 12) {
            char *tab = strchr(cur, '\t');
            if (!tab) break;
            *tab = '\0';
            cur = tab + 1;
            cols[ci++] = cur;
        }
        if (ci == 12 && atoi(cols[0]) == 5) {
            int conf = atoi(cols[10]);
            char *word = trim_ascii_ws(cols[11]);
            if (word[0] != '\0' && conf >= 0) {
                int block_num = atoi(cols[2]);
                int par_num = atoi(cols[3]);
                int line_num = atoi(cols[4]);
                double left = atof(cols[6]) - pad;
                double top = atof(cols[7]) - pad;
                double ww_p = atof(cols[8]);
                double hh_p = atof(cols[9]);
                if (left < 0.0) { ww_p += left; left = 0.0; }
                if (top < 0.0) { hh_p += top; top = 0.0; }
                if (left + ww_p > (double)proc_w) ww_p = (double)proc_w - left;
                if (top + hh_p > (double)proc_h) hh_p = (double)proc_h - top;
                if (ww_p > 0.0 && hh_p > 0.0) {
                    double full_x = (double)tx + left * sx_to_tile;
                    double full_y = (double)ty + top * sy_to_tile;
                    double full_ww = ww_p * sx_to_tile;
                    double full_hh = hh_p * sy_to_tile;

                    double wx = full_x * inv_full_w;
                    // Apple Vision bottom-left origin matching native/mac/ocr.m & native/win/winrt_ocr.cpp
                    double wy = 1.0 - ((full_y + full_hh) * inv_full_h);
                    double ww = full_ww * inv_full_w;
                    double wh = full_hh * inv_full_h;

                    OcrLine *target = NULL;
                    for (size_t i = tile_lines.count; i > 0; --i) {
                        OcrLine *cand = &tile_lines.items[i - 1];
                        if (cand->key_block == block_num &&
                            cand->key_par == par_num &&
                            cand->key_line == line_num) {
                            target = cand;
                            break;
                        }
                    }
                    if (!target) {
                        OcrLine nl;
                        memset(&nl, 0, sizeof(nl));
                        nl.key_block = block_num;
                        nl.key_par = par_num;
                        nl.key_line = line_num;
                        if (linevec_push(&tile_lines, nl)) {
                            target = &tile_lines.items[tile_lines.count - 1];
                        }
                    }
                    if (target) {
                        line_push_tok(target, word, wx, wy, ww, wh);
                    }
                }
            }
        }

        p = eol ? (eol + 1) : (p + llen);
    }

    for (size_t i = 0; i < tile_lines.count; ++i) {
        line_finalize_bounds_and_text(&tile_lines.items[i]);
        if (use_tiling) {
            append_dedup_line(out_lines, tile_lines.items[i]);
            memset(&tile_lines.items[i], 0, sizeof(OcrLine));
        } else {
            if (linevec_push(out_lines, tile_lines.items[i])) {
                memset(&tile_lines.items[i], 0, sizeof(OcrLine));
            }
        }
    }
    linevec_free(&tile_lines);
}

// The recognized lines as JSON, or NULL when the text could not be read.
static char *run_tesseract_ocr_rgba(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    bool accurate
) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) {
        return NULL;
    }
    uint64_t needed = w * h * 4ULL;
    if (rgba_len < needed) {
        return NULL;
    }
    if (!spatter_lnx_has_cmd("tesseract")) {
        return NULL;
    }
    pthread_once(&g_lang_once, detect_tess_lang);

    uint32_t full_w = (uint32_t)w;
    uint32_t full_h = (uint32_t)h;
    uint32_t max_dim = 4096u;
    uint32_t tile_cap = 3200u;
    uint32_t overlap = 64u;
    bool use_tiling = (full_w > max_dim || full_h > max_dim);

    uint32_t step_y = use_tiling ? (tile_cap - overlap) : full_h;
    uint32_t step_x = use_tiling ? (tile_cap - overlap) : full_w;
    const char *psm = accurate ? "6" : "3";

    OcrLineVec all = {0};

    for (uint32_t ty = 0; ty < full_h; ty += step_y) {
        uint32_t th = use_tiling ? (full_h - ty < tile_cap ? full_h - ty : tile_cap) : full_h;
        for (uint32_t tx = 0; tx < full_w; tx += step_x) {
            uint32_t tw = use_tiling ? (full_w - tx < tile_cap ? full_w - tx : tile_cap) : full_w;

            uint32_t proc_w = 0, proc_h = 0;
            size_t pgm_len = 0;
            uint8_t *pgm = preprocess_tile_to_pgm(
                rgba_ptr, w, tx, ty, tw, th, max_dim, &proc_w, &proc_h, &pgm_len
            );
            if (!pgm || proc_w == 0 || proc_h == 0) {
                free(pgm);
                linevec_free(&all);
                return NULL;
            }

            char *argv[] = {
                "tesseract", "stdin", "stdout",
                "-l", (char *)g_tess_lang,
                "--psm", (char *)psm,
                "tsv",
                NULL
            };
            uint8_t *tsv_buf = NULL;
            size_t tsv_len = 0;
            int rc = spatter_lnx_run_argv_cap(argv, pgm, pgm_len, &tsv_buf, &tsv_len, 16u * 1024u * 1024u);
            free(pgm);
            if (rc == 0 && tsv_buf && tsv_len > 0) {
                parse_tesseract_tsv(
                    (char *)tsv_buf, tx, ty, tw, th, proc_w, proc_h, full_w, full_h, use_tiling, &all
                );
            }
            free(tsv_buf);
            if (rc != 0) {
                // A part nobody looked at may hold secrets, so the whole scan has failed.
                linevec_free(&all);
                return NULL;
            }
            if (!use_tiling || tx + tw >= full_w) break;
        }
        if (!use_tiling || ty + th >= full_h) break;
    }

    char *json = serialize_lines_json(&all);
    linevec_free(&all);
    return json;
}

// ---- Public ABI (sync + async) ----

const char *spatter_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    return run_tesseract_ocr_rgba(rgba_ptr, rgba_len, w, h, true);
}

void spatter_ocr_free(const char *ptr) {
    if (ptr) free((void *)ptr);
}

typedef struct {
    uint8_t *rgba;
    uint64_t rgba_len;
    uint64_t w;
    uint64_t h;
    uint64_t job_id;
    uint64_t gen;
    bool accurate;
} OcrJob;

static pthread_mutex_t g_ocr_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_ocr_pipe[2] = { -1, -1 };
static uint64_t g_ocr_gen = 0;
static uint64_t g_ocr_next_job = 1;
static uint64_t g_ocr_latest_job = 0;
static uint64_t g_ocr_ready_job = 0;
static char *g_ocr_ready_json = NULL;

static void *ocr_worker_thread(void *arg) {
    OcrJob *job = (OcrJob *)arg;
    char *json = run_tesseract_ocr_rgba(job->rgba, job->rgba_len, job->w, job->h, job->accurate);

    pthread_mutex_lock(&g_ocr_mu);
    if (job->gen == g_ocr_gen && job->job_id >= g_ocr_latest_job) {
        free(g_ocr_ready_json);
        g_ocr_ready_json = json;
        g_ocr_ready_job = job->job_id;
        if (g_ocr_pipe[1] >= 0) {
            spatter_lnx_pipe_write_u8(g_ocr_pipe[1], 1u);
        }
    } else {
        free(json);
    }
    pthread_mutex_unlock(&g_ocr_mu);

    free(job->rgba);
    free(job);
    return NULL;
}

int32_t spatter_ocr_init_fd(void) {
    pthread_mutex_lock(&g_ocr_mu);
    if (g_ocr_pipe[0] < 0) {
        if (spatter_lnx_make_pipe(g_ocr_pipe) != 0) {
            pthread_mutex_unlock(&g_ocr_mu);
            return -1;
        }
    }
    int rfd = g_ocr_pipe[0];
    pthread_mutex_unlock(&g_ocr_mu);
    return rfd;
}

uint64_t spatter_ocr_start(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    uint32_t accurate
) {
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u) return 0u;
    uint64_t needed = w * h * 4ULL;
    if (rgba_len < needed) return 0u;

    uint8_t *copy = (uint8_t *)malloc((size_t)needed);
    if (!copy) return 0u;
    memcpy(copy, rgba_ptr, (size_t)needed);

    OcrJob *job = (OcrJob *)malloc(sizeof(OcrJob));
    if (!job) {
        free(copy);
        return 0u;
    }

    pthread_mutex_lock(&g_ocr_mu);
    uint64_t id = g_ocr_next_job++;
    g_ocr_latest_job = id;
    uint64_t gen = g_ocr_gen;
    pthread_mutex_unlock(&g_ocr_mu);

    job->rgba = copy;
    job->rgba_len = needed;
    job->w = w;
    job->h = h;
    job->job_id = id;
    job->gen = gen;
    job->accurate = (accurate != 0u);

    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&th, &attr, ocr_worker_thread, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(copy);
        free(job);
        return 0u;
    }
    return id;
}

uint64_t spatter_ocr_poll_result_job(void) {
    pthread_mutex_lock(&g_ocr_mu);
    if (g_ocr_pipe[0] >= 0) {
        uint8_t drain[32];
        while (read(g_ocr_pipe[0], drain, sizeof(drain)) > 0) {}
    }
    uint64_t job = g_ocr_ready_job;
    pthread_mutex_unlock(&g_ocr_mu);
    return job;
}

const char *spatter_ocr_take_result(void) {
    pthread_mutex_lock(&g_ocr_mu);
    char *res = g_ocr_ready_json;
    g_ocr_ready_json = NULL;
    g_ocr_ready_job = 0;
    pthread_mutex_unlock(&g_ocr_mu);
    return res;
}

void spatter_ocr_destroy(void) {
    pthread_mutex_lock(&g_ocr_mu);
    g_ocr_gen++;
    free(g_ocr_ready_json);
    g_ocr_ready_json = NULL;
    g_ocr_ready_job = 0;
    if (g_ocr_pipe[0] >= 0) { close(g_ocr_pipe[0]); g_ocr_pipe[0] = -1; }
    if (g_ocr_pipe[1] >= 0) { close(g_ocr_pipe[1]); g_ocr_pipe[1] = -1; }
    pthread_mutex_unlock(&g_ocr_mu);
}
