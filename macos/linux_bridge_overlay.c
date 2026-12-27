#include "linux_bridge_internal.h"
#include <cairo/cairo.h>
#include <dlfcn.h>
#include <gtk/gtk.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Runtime-loaded gtk-layer-shell helpers (zero hard link dep; works on Wayland + X11).
static void try_attach_layer_shell(GtkWindow *win) {
    if (!spatter_lnx_is_wayland() || !win) return;
    static bool tried = false;
    static int (*fn_is_supported)(void) = NULL;
    static void (*fn_init)(GtkWindow *) = NULL;
    static void (*fn_set_layer)(GtkWindow *, int) = NULL;
    static void (*fn_set_kbd)(GtkWindow *, int) = NULL;
    if (!tried) {
        tried = true;
        void *h = dlopen("libgtk-layer-shell.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!h) h = dlopen("libgtk-layer-shell.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) {
            fn_is_supported = (int (*)(void))dlsym(h, "gtk_layer_is_supported");
            fn_init = (void (*)(GtkWindow *))dlsym(h, "gtk_layer_init_for_window");
            fn_set_layer = (void (*)(GtkWindow *, int))dlsym(h, "gtk_layer_set_layer");
            fn_set_kbd = (void (*)(GtkWindow *, int))dlsym(h, "gtk_layer_set_keyboard_mode");
        }
    }
    if (fn_is_supported && fn_init && fn_set_layer && fn_set_kbd && fn_is_supported()) {
        fn_init(win);
        fn_set_layer(win, 3); // GTK_LAYER_SHELL_LAYER_OVERLAY
        fn_set_kbd(win, 2);   // GTK_LAYER_SHELL_KEYBOARD_MODE_ON_DEMAND
    }
}

// ---- GTK3 runtime initialization (safe in headless / Xvfb / Wayland / X11) ----

static bool g_gtk_tried = false;
static bool g_gtk_ok = false;

bool spatter_lnx_gtk_ensure(void) {
    if (g_gtk_tried) return g_gtk_ok;
    g_gtk_tried = true;
    if (!spatter_lnx_is_wayland() && !spatter_lnx_has_x11()) {
        g_gtk_ok = false;
        return false;
    }
    int argc = 0;
    char **argv = NULL;
    g_gtk_ok = (gtk_init_check(&argc, &argv) == TRUE);
    return g_gtk_ok;
}

void spatter_lnx_gtk_pump(void) {
    if (!g_gtk_ok) return;
    int guard = 0;
    while (gtk_events_pending() && guard++ < 64) {
        gtk_main_iteration_do(FALSE);
    }
}

// ---- Overlay event pipe (EV_OVERLAY_WAKE = 42) ----

typedef struct {
    uint32_t code;
    uint64_t obj_id;
} OvEvent;

#define OV_QUEUE_CAP 64

static pthread_mutex_t g_ov_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_ov_pipe[2] = { -1, -1 };
static OvEvent g_ov_q[OV_QUEUE_CAP];
static size_t g_ov_head = 0;
static size_t g_ov_tail = 0;
static uint64_t g_ov_last_id = 0;

void spatter_lnx_overlay_emit(uint32_t ev_code, uint64_t obj_id) {
    pthread_mutex_lock(&g_ov_mu);
    size_t next = (g_ov_tail + 1) % OV_QUEUE_CAP;
    if (next != g_ov_head) {
        g_ov_q[g_ov_tail] = (OvEvent){ ev_code, obj_id };
        g_ov_tail = next;
    }
    if (g_ov_pipe[1] >= 0) {
        spatter_lnx_pipe_write_u8(g_ov_pipe[1], 1u);
    }
    pthread_mutex_unlock(&g_ov_mu);
}

int32_t spatter_overlay_init_fd(void) {
    pthread_mutex_lock(&g_ov_mu);
    if (g_ov_pipe[0] < 0) {
        if (spatter_lnx_make_pipe(g_ov_pipe) != 0) {
            pthread_mutex_unlock(&g_ov_mu);
            return -1;
        }
    }
    int rfd = g_ov_pipe[0];
    pthread_mutex_unlock(&g_ov_mu);
    return rfd;
}

uint32_t spatter_overlay_poll_next(void) {
    spatter_lnx_gtk_pump();
    pthread_mutex_lock(&g_ov_mu);
    if (g_ov_pipe[0] >= 0) {
        uint8_t drain[32];
        while (read(g_ov_pipe[0], drain, sizeof(drain)) > 0) {}
    }
    if (g_ov_head == g_ov_tail) {
        g_ov_last_id = 0;
        pthread_mutex_unlock(&g_ov_mu);
        return 0u;
    }
    OvEvent ev = g_ov_q[g_ov_head];
    g_ov_head = (g_ov_head + 1) % OV_QUEUE_CAP;
    g_ov_last_id = ev.obj_id;
    pthread_mutex_unlock(&g_ov_mu);
    return ev.code;
}

uint64_t spatter_overlay_last_id(void) {
    pthread_mutex_lock(&g_ov_mu);
    uint64_t id = g_ov_last_id;
    pthread_mutex_unlock(&g_ov_mu);
    return id;
}

void spatter_overlay_destroy(void) {
    spatter_qa_close();
    spatter_countdown_close();
    spatter_scroll_hud_close();
    pthread_mutex_lock(&g_ov_mu);
    g_ov_head = g_ov_tail = 0;
    g_ov_last_id = 0;
    if (g_ov_pipe[0] >= 0) { close(g_ov_pipe[0]); g_ov_pipe[0] = -1; }
    if (g_ov_pipe[1] >= 0) { close(g_ov_pipe[1]); g_ov_pipe[1] = -1; }
    pthread_mutex_unlock(&g_ov_mu);
}

// ---- F1: Quick Access Overlay (Radial Donut + Corner Card) ----

static uint64_t g_qa_next_id = 1;
static uint64_t g_qa_cur_id = 0;
static uint32_t g_qa_style = 1u; // 1 = Radial (default), 0 = Corner Card
static uint32_t g_qa_privacy = 1u;
static GtkWidget *g_qa_win = NULL;
static GtkWidget *g_qa_area = NULL;
static cairo_surface_t *g_qa_thumb = NULL;
static char *g_qa_badge = NULL;
static int g_qa_hover_slice = -1;

static const char *QA_LABELS[6] = { "Copy", "Save", "OCR", "Edit", "Pin", "Delete" };
static const uint32_t QA_EVENTS[6] = {
    SPATTER_OV_QA_COPY,
    SPATTER_OV_QA_SAVE,
    SPATTER_OV_QA_OCR,
    SPATTER_OV_QA_EDIT,
    SPATTER_OV_QA_PIN,
    SPATTER_OV_QA_DELETE,
};

static cairo_surface_t *make_cairo_thumb(const uint8_t *rgba, uint64_t w, uint64_t h) {
    if (!rgba || w == 0 || h == 0) return NULL;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)w, (int)h);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return NULL;
    }
    int stride = cairo_image_surface_get_stride(s);
    uint8_t *dst = cairo_image_surface_get_data(s);
    for (uint64_t y = 0; y < h; ++y) {
        const uint8_t *src_row = rgba + y * w * 4ULL;
        uint8_t *dst_row = dst + y * (uint64_t)stride;
        for (uint64_t x = 0; x < w; ++x) {
            uint32_t r = src_row[x * 4u + 0];
            uint32_t g = src_row[x * 4u + 1];
            uint32_t b = src_row[x * 4u + 2];
            uint32_t a = src_row[x * 4u + 3];
            dst_row[x * 4u + 0] = (uint8_t)((b * a + 127u) / 255u);
            dst_row[x * 4u + 1] = (uint8_t)((g * a + 127u) / 255u);
            dst_row[x * 4u + 2] = (uint8_t)((r * a + 127u) / 255u);
            dst_row[x * 4u + 3] = (uint8_t)a;
        }
    }
    cairo_surface_mark_dirty(s);
    return s;
}

static int radial_hit_slice(double x, double y, double w, double h) {
    double cx = w * 0.5, cy = h * 0.5;
    double dx = x - cx, dy = y - cy;
    double dist = sqrt(dx * dx + dy * dy);
    if (dist < 38.0 || dist > 120.0) return -1;
    double ang = atan2(dy, dx) + M_PI * 0.5;
    if (ang < 0.0) ang += 2.0 * M_PI;
    int idx = (int)floor(ang / (2.0 * M_PI / 6.0));
    if (idx < 0) idx = 0;
    if (idx > 5) idx = 5;
    return idx;
}

static gboolean on_qa_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
    (void)data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    if (g_qa_style == 1u) {
        double cx = w * 0.5, cy = h * 0.5;
        double slice_a = 2.0 * M_PI / 6.0;
        for (int i = 0; i < 6; ++i) {
            double a0 = -M_PI * 0.5 + i * slice_a + 0.03;
            double a1 = a0 + slice_a - 0.06;
            double r_in = 42.0;
            double r_out = (i == g_qa_hover_slice) ? 114.0 : 104.0;
            cairo_new_path(cr);
            cairo_arc(cr, cx, cy, r_out, a0, a1);
            cairo_arc_negative(cr, cx, cy, r_in, a1, a0);
            cairo_close_path(cr);
            if (i == g_qa_hover_slice) {
                cairo_set_source_rgba(cr, 0.88, 0.28, 0.28, 0.94);
            } else {
                cairo_set_source_rgba(cr, 0.08, 0.09, 0.12, 0.90);
            }
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.16);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            double mid = (a0 + a1) * 0.5;
            double tx = cx + cos(mid) * 74.0;
            double ty = cy + sin(mid) * 74.0;
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 11.5);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, QA_LABELS[i], &ext);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.96);
            cairo_move_to(cr, tx - ext.width * 0.5, ty + ext.height * 0.4);
            cairo_show_text(cr, QA_LABELS[i]);
        }
        // Center badge
        cairo_arc(cr, cx, cy, 34.0, 0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, 0.05, 0.06, 0.08, 0.94);
        cairo_fill(cr);
        if (g_qa_badge && g_qa_badge[0]) {
            cairo_set_source_rgba(cr, 0.92, 0.94, 0.97, 0.92);
            cairo_set_font_size(cr, 9.5);
            cairo_text_extents_t ext;
            cairo_text_extents(cr, g_qa_badge, &ext);
            cairo_move_to(cr, cx - ext.width * 0.5, h - 10.0);
            cairo_show_text(cr, g_qa_badge);
        }
    } else {
        // Corner Card fallback
        cairo_set_source_rgba(cr, 0.08, 0.09, 0.12, 0.94);
        cairo_rectangle(cr, 0, 0, w, h);
        cairo_fill(cr);
        if (g_qa_thumb) {
            int tw = cairo_image_surface_get_width(g_qa_thumb);
            int th = cairo_image_surface_get_height(g_qa_thumb);
            double s = fmin((double)(w - 20) / fmax(1, tw), (double)(h - 56) / fmax(1, th));
            cairo_save(cr);
            cairo_translate(cr, 10, 10);
            cairo_scale(cr, s, s);
            cairo_set_source_surface(cr, g_qa_thumb, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
        if (g_qa_badge && g_qa_badge[0]) {
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 11.0);
            cairo_set_source_rgba(cr, 0.92, 0.94, 0.97, 0.95);
            cairo_move_to(cr, 12, h - 18);
            cairo_show_text(cr, g_qa_badge);
        }
    }
    return FALSE;
}

static gboolean on_qa_motion(GtkWidget *w, GdkEventMotion *ev, gpointer data) {
    (void)data;
    if (g_qa_style != 1u) return FALSE;
    int idx = radial_hit_slice(ev->x, ev->y, gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
    if (idx != g_qa_hover_slice) {
        g_qa_hover_slice = idx;
        gtk_widget_queue_draw(w);
    }
    return FALSE;
}

static gboolean on_qa_click(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)data;
    if (ev->button != 1) {
        spatter_lnx_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_cur_id);
        return TRUE;
    }
    if (g_qa_style == 1u) {
        int idx = radial_hit_slice(ev->x, ev->y, gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
        if (idx >= 0 && idx < 6) {
            spatter_lnx_overlay_emit(QA_EVENTS[idx], g_qa_cur_id);
        } else {
            spatter_lnx_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_cur_id);
        }
    } else {
        spatter_lnx_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_cur_id);
    }
    return TRUE;
}

static gboolean on_qa_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w; (void)data;
    switch (ev->keyval) {
        case GDK_KEY_c: case GDK_KEY_C: spatter_lnx_overlay_emit(SPATTER_OV_QA_COPY, g_qa_cur_id); return TRUE;
        case GDK_KEY_s: case GDK_KEY_S: spatter_lnx_overlay_emit(SPATTER_OV_QA_SAVE, g_qa_cur_id); return TRUE;
        case GDK_KEY_o: case GDK_KEY_O: spatter_lnx_overlay_emit(SPATTER_OV_QA_OCR, g_qa_cur_id); return TRUE;
        case GDK_KEY_e: case GDK_KEY_E: case GDK_KEY_Return: spatter_lnx_overlay_emit(SPATTER_OV_QA_EDIT, g_qa_cur_id); return TRUE;
        case GDK_KEY_p: case GDK_KEY_P: spatter_lnx_overlay_emit(SPATTER_OV_QA_PIN, g_qa_cur_id); return TRUE;
        case GDK_KEY_Delete: case GDK_KEY_BackSpace: spatter_lnx_overlay_emit(SPATTER_OV_QA_DELETE, g_qa_cur_id); return TRUE;
        case GDK_KEY_Escape: spatter_lnx_overlay_emit(SPATTER_OV_QA_DISMISS, g_qa_cur_id); return TRUE;
        default: return FALSE;
    }
}

uint64_t spatter_qa_show(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len,
    uint32_t privacy_shield
) {
    spatter_qa_close();
    g_qa_privacy = privacy_shield;
    g_qa_cur_id = g_qa_next_id++;
    if (badge_ptr && badge_len > 0) {
        g_qa_badge = spatter_lnx_strndup((const char *)badge_ptr, (size_t)badge_len);
    }
    if (rgba_ptr && w > 0 && h > 0 && rgba_len >= w * h * 4ULL) {
        g_qa_thumb = make_cairo_thumb(rgba_ptr, w, h);
    }
    if (!spatter_lnx_gtk_ensure()) {
        return g_qa_cur_id;
    }

    int win_w = (g_qa_style == 1u) ? 260 : 280;
    int win_h = (g_qa_style == 1u) ? 260 : 210;

    g_qa_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_decorated(GTK_WINDOW(g_qa_win), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(g_qa_win), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(g_qa_win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(g_qa_win), win_w, win_h);
    gtk_widget_set_app_paintable(g_qa_win, TRUE);

    GdkScreen *screen = gtk_widget_get_screen(g_qa_win);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) gtk_widget_set_visual(g_qa_win, visual);

    try_attach_layer_shell(GTK_WINDOW(g_qa_win));

    g_qa_area = gtk_drawing_area_new();
    gtk_widget_add_events(g_qa_area, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK);
    gtk_widget_set_can_focus(g_qa_area, TRUE);
    g_signal_connect(g_qa_area, "draw", G_CALLBACK(on_qa_draw), NULL);
    g_signal_connect(g_qa_area, "motion-notify-event", G_CALLBACK(on_qa_motion), NULL);
    g_signal_connect(g_qa_area, "button-press-event", G_CALLBACK(on_qa_click), NULL);
    g_signal_connect(g_qa_win, "key-press-event", G_CALLBACK(on_qa_key), NULL);
    gtk_container_add(GTK_CONTAINER(g_qa_win), g_qa_area);
    gtk_window_set_position(GTK_WINDOW(g_qa_win), g_qa_style == 1u ? GTK_WIN_POS_MOUSE : GTK_WIN_POS_NONE);
    gtk_widget_show_all(g_qa_win);
    spatter_lnx_gtk_pump();
    return g_qa_cur_id;
}

uint64_t spatter_qa_update(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    const uint8_t *badge_ptr,
    uint64_t badge_len
) {
    if (g_qa_cur_id == 0) return 0u;
    free(g_qa_badge);
    g_qa_badge = (badge_ptr && badge_len > 0)
        ? spatter_lnx_strndup((const char *)badge_ptr, (size_t)badge_len)
        : NULL;
    if (rgba_ptr && w > 0 && h > 0 && rgba_len >= w * h * 4ULL) {
        if (g_qa_thumb) cairo_surface_destroy(g_qa_thumb);
        g_qa_thumb = make_cairo_thumb(rgba_ptr, w, h);
    }
    if (g_qa_area) {
        gtk_widget_queue_draw(g_qa_area);
        spatter_lnx_gtk_pump();
    }
    return g_qa_cur_id;
}

void spatter_qa_close(void) {
    if (g_qa_win) {
        gtk_widget_destroy(g_qa_win);
        g_qa_win = NULL;
        g_qa_area = NULL;
        spatter_lnx_gtk_pump();
    }
    if (g_qa_thumb) {
        cairo_surface_destroy(g_qa_thumb);
        g_qa_thumb = NULL;
    }
    free(g_qa_badge);
    g_qa_badge = NULL;
    g_qa_cur_id = 0;
    g_qa_hover_slice = -1;
}

void spatter_qa_set_privacy(uint32_t privacy_shield) { g_qa_privacy = privacy_shield; }
void spatter_qa_set_style(uint32_t style) { g_qa_style = (style == 0u) ? 0u : 1u; }
