#include "geometry.h"
#include <math.h>

bool spatter_drag_rect(SpatterPoint a, SpatterPoint b, SpatterPoint origin, SpatterRect *out) {
    enum { MIN_SIDE = 4 };
    double w = fabs(b.x - a.x), h = fabs(b.y - a.y);
    if (w < MIN_SIDE || h < MIN_SIDE) return false;
    *out = (SpatterRect){
        (int)llround(fmin(a.x, b.x) + origin.x), (int)llround(fmin(a.y, b.y) + origin.y), (int)llround(w), (int)llround(h),
    };
    return true;
}

static int64_t outside(int v, int start, int size) {
    if (v < start) return (int64_t)start - v;
    int64_t last = (int64_t)start + size - 1;
    return v > last ? v - last : 0;
}

int spatter_monitor_at(const SpatterRect *monitors, int count, int x, int y) {
    int best = -1;
    int64_t best_d = 0;
    for (int i = 0; i < count; ++i) {
        int64_t dx = outside(x, monitors[i].x, monitors[i].w), dy = outside(y, monitors[i].y, monitors[i].h);
        int64_t d = dx * dx + dy * dy;
        if (best < 0 || d < best_d) { best = i; best_d = d; }
    }
    return best;
}

SpatterRect spatter_desktop_of(const SpatterRect *monitors, int count) {
    if (count <= 0) return (SpatterRect){ 0, 0, 0, 0 };
    int left = monitors[0].x, top = monitors[0].y, right = left + monitors[0].w, bottom = top + monitors[0].h;
    for (int i = 1; i < count; ++i) {
        const SpatterRect *m = &monitors[i];
        if (m->x < left) left = m->x;
        if (m->y < top) top = m->y;
        if (m->x + m->w > right) right = m->x + m->w;
        if (m->y + m->h > bottom) bottom = m->y + m->h;
    }
    return (SpatterRect){ left, top, right - left, bottom - top };
}

static int64_t clamp(int64_t v, int64_t max) { return v < 0 ? 0 : v > max ? max : v; }

bool spatter_rect_in_image(SpatterRect r, SpatterRect desktop, uint64_t image_w, uint64_t image_h, SpatterRect *out) {
    if (desktop.w <= 0 || desktop.h <= 0 || image_w > INT32_MAX || image_h > INT32_MAX) return false;
    double sx = (double)image_w / desktop.w, sy = (double)image_h / desktop.h;
    int64_t x0 = clamp(llround(((double)r.x - desktop.x) * sx), (int64_t)image_w);
    int64_t y0 = clamp(llround(((double)r.y - desktop.y) * sy), (int64_t)image_h);
    int64_t x1 = clamp(llround(((double)r.x - desktop.x + r.w) * sx), (int64_t)image_w);
    int64_t y1 = clamp(llround(((double)r.y - desktop.y + r.h) * sy), (int64_t)image_h);
    if (x1 <= x0 || y1 <= y0) return false;
    *out = (SpatterRect){ (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0) };
    return true;
}

int spatter_to_pixels(int units, int scale) { return units * (scale > 1 ? scale : 1); }

bool spatter_exec_value(const char *path, char *out, size_t size) {
    size_t n = 0;
    // The longest sign becomes four; two quotes and the end come on top.
#define PUT(c) do { if (n + 1 >= size) return false; out[n++] = (c); } while (0)
    if (!path[0]) return false;
    PUT('"');
    for (const char *p = path; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 32 || c == 127) return false;
        if (c == '%') {
            PUT('%');
        } else if (c == '\\') {
            // Once for the quotes, and both of them again for the file itself
            PUT('\\'); PUT('\\'); PUT('\\');
        } else if (c == '"' || c == '`' || c == '$') {
            PUT('\\'); PUT('\\');
        }
        PUT((char)c);
    }
    PUT('"');
#undef PUT
    out[n] = '\0';
    return true;
}
