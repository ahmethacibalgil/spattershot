#include "linux_bridge_internal.h"
#include <gdk/gdk.h>
#ifdef GDK_WINDOWING_X11
#include <gdk/gdkx.h>
#endif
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
static void (*g_layer_set_anchor)(GtkWindow *, int, gboolean) = NULL;
static void (*g_layer_set_margin)(GtkWindow *, int, int) = NULL;
static void (*g_layer_set_monitor)(GtkWindow *, GdkMonitor *) = NULL;
static void (*g_layer_set_kbd)(GtkWindow *, int) = NULL;

static bool try_attach_layer_shell(GtkWindow *win) {
    if (!spatter_lnx_is_wayland() || !win) return false;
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
            g_layer_set_anchor = (void (*)(GtkWindow *, int, gboolean))dlsym(h, "gtk_layer_set_anchor");
            g_layer_set_margin = (void (*)(GtkWindow *, int, int))dlsym(h, "gtk_layer_set_margin");
            g_layer_set_kbd = fn_set_kbd;
            g_layer_set_monitor = (void (*)(GtkWindow *, GdkMonitor *))dlsym(h, "gtk_layer_set_monitor");
        }
    }
    if (fn_is_supported && fn_init && fn_set_layer && fn_set_kbd && fn_is_supported()) {
        fn_init(win);
        fn_set_layer(win, 3); // GTK_LAYER_SHELL_LAYER_OVERLAY
        fn_set_kbd(win, 2);   // GTK_LAYER_SHELL_KEYBOARD_MODE_ON_DEMAND
        return true;
    }
    return false;
}

bool spatter_lnx_layer_place(GtkWindow *win, GdkMonitor *mon, int x, int y) {
    if (!try_attach_layer_shell(win)) return false;
    if (!g_layer_set_anchor || !g_layer_set_margin) return false;
    if (mon && g_layer_set_monitor) g_layer_set_monitor(win, mon);
    g_layer_set_anchor(win, 0, TRUE); // GTK_LAYER_SHELL_EDGE_LEFT
    g_layer_set_anchor(win, 2, TRUE); // GTK_LAYER_SHELL_EDGE_TOP
    g_layer_set_margin(win, 0, x);
    g_layer_set_margin(win, 2, y);
    return true;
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
static GtkWidget *g_qa_win = NULL;
static GtkWidget *g_qa_area = NULL;
static cairo_surface_t *g_qa_thumb = NULL;
static char *g_qa_badge = NULL;
static int g_qa_hover_slice = -1;
static bool g_qa_inside = false;

static const char *QA_LABELS[6] = { "Copy", "Save", "OCR", "Edit", "Pin", "Del" };
static const char *QA_KEYS[6] = { "C", "S", "O", "E", "P", "Del" };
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

#define QA_CARD_PAD 10.0
#define QA_CARD_BTN_H 32.0

static int card_hit_button(double x, double y, double w, double h) {
    if (y < h - QA_CARD_PAD - QA_CARD_BTN_H || y > h - QA_CARD_PAD) return -1;
    if (x < QA_CARD_PAD || x >= w - QA_CARD_PAD) return -1;
    int idx = (int)((x - QA_CARD_PAD) * 6.0 / (w - 2.0 * QA_CARD_PAD));
    return idx > 5 ? 5 : idx;
}

static int qa_hit(GtkWidget *w, double x, double y) {
    double aw = gtk_widget_get_allocated_width(w), ah = gtk_widget_get_allocated_height(w);
    return g_qa_style == 1u ? radial_hit_slice(x, y, aw, ah) : card_hit_button(x, y, aw, ah);
}

static void centered_text(cairo_t *cr, const char *text, double cx, double base_y, double size, double alpha) {
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size(cr, size);
    cairo_text_extents_t ext;
    cairo_text_extents(cr, text, &ext);
    cairo_set_source_rgba(cr, 1, 1, 1, alpha);
    cairo_move_to(cr, cx - ext.width * 0.5 - ext.x_bearing, base_y);
    cairo_show_text(cr, text);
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
            centered_text(cr, QA_LABELS[i], tx, ty + 1.0, 11.5, 0.96);
            centered_text(cr, QA_KEYS[i], tx, ty + 13.0, 9.0, 0.62);
        }
        // Center badge
        cairo_arc(cr, cx, cy, 34.0, 0, 2.0 * M_PI);
        cairo_set_source_rgba(cr, 0.05, 0.06, 0.08, 0.94);
        cairo_fill_preserve(cr);
        if (g_qa_thumb) {
            int tw = cairo_image_surface_get_width(g_qa_thumb);
            int th = cairo_image_surface_get_height(g_qa_thumb);
            double sc = fmin(68.0 / fmax(1, tw), 68.0 / fmax(1, th));
            cairo_save(cr);
            cairo_clip(cr);
            cairo_translate(cr, cx - tw * sc * 0.5, cy - th * sc * 0.5);
            cairo_scale(cr, sc, sc);
            cairo_set_source_surface(cr, g_qa_thumb, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
        cairo_new_path(cr);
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
            double s = fmin((double)(w - 20) / fmax(1, tw), (double)(h - 84) / fmax(1, th));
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
            cairo_move_to(cr, 12, h - QA_CARD_PAD - QA_CARD_BTN_H - 10.0);
            cairo_show_text(cr, g_qa_badge);
        }
        double bw = (w - 2.0 * QA_CARD_PAD) / 6.0;
        double top = h - QA_CARD_PAD - QA_CARD_BTN_H;
        for (int i = 0; i < 6; ++i) {
            double lift = i == g_qa_hover_slice ? 0.10 : 0.0;
            if (i == 0) cairo_set_source_rgb(cr, 0.15 + lift, 0.35 + lift, 0.70 + lift);
            else if (i == 5) cairo_set_source_rgb(cr, 0.36 + lift, 0.11 + lift, 0.15 + lift);
            else cairo_set_source_rgb(cr, 0.15 + lift, 0.17 + lift, 0.23 + lift);
            double bx = QA_CARD_PAD + i * bw;
            cairo_rectangle(cr, bx + 2.0, top, bw - 4.0, QA_CARD_BTN_H);
            cairo_fill(cr);
            centered_text(cr, QA_LABELS[i], bx + bw * 0.5, top + 15.0, 11.0, 0.96);
            centered_text(cr, QA_KEYS[i], bx + bw * 0.5, top + 26.0, 8.5, 0.62);
        }
    }
    return FALSE;
}

static gboolean on_qa_motion(GtkWidget *w, GdkEventMotion *ev, gpointer data) {
    (void)data;
    int idx = qa_hit(w, ev->x, ev->y);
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
    int idx = qa_hit(w, ev->x, ev->y);
    uint32_t outside = g_qa_style == 1u ? SPATTER_OV_QA_DISMISS : SPATTER_OV_QA_EDIT;
    spatter_lnx_overlay_emit(idx >= 0 ? QA_EVENTS[idx] : outside, g_qa_cur_id);
    return TRUE;
}

static gboolean on_qa_crossing(GtkWidget *w, GdkEventCrossing *ev, gpointer data) {
    (void)data;
    bool inside = ev->type == GDK_ENTER_NOTIFY;
    if (inside == g_qa_inside) return FALSE;
    g_qa_inside = inside;
    if (!inside && g_qa_hover_slice != -1) {
        g_qa_hover_slice = -1;
        gtk_widget_queue_draw(w);
    }
    // The card opens without taking the keyboard; pointing at it is what asks for it.
    if (inside && g_qa_style != 1u && g_qa_win) gtk_window_present_with_time(GTK_WINDOW(g_qa_win), ev->time);
    spatter_lnx_overlay_emit(inside ? SPATTER_OV_QA_HOVER_ENTER : SPATTER_OV_QA_HOVER_EXIT, g_qa_cur_id);
    return FALSE;
}

static gboolean on_qa_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w; (void)data;
    if (ev->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK)) return FALSE;
    if (g_qa_style != 1u && !g_qa_inside) return FALSE;
    uint32_t key = 0;
    guint v = gdk_keyval_to_lower(ev->keyval);
    if (v == GDK_KEY_Escape) key = 27u;
    else if (v == GDK_KEY_Delete || v == GDK_KEY_BackSpace) key = 127u;
    else if (v == GDK_KEY_Return || v == GDK_KEY_KP_Enter) key = 13u;
    else if (v >= GDK_KEY_a && v <= GDK_KEY_z) key = v;
    if (!key) return FALSE;
    spatter_lnx_overlay_emit(SPATTER_OV_QA_KEY | key, g_qa_cur_id);
    return TRUE;
}

// The card sits in the bottom-right corner of the pointer's monitor, as on macOS and Windows.
// The radial menu opens at the pointer; Wayland does not reveal it, so there it opens centred.
static void place_qa(GtkWindow *win, int w, int h) {
    GdkDisplay *disp = gtk_widget_get_display(GTK_WIDGET(win));
    if (g_qa_style == 1u) {
        gtk_window_set_position(win, GTK_WIN_POS_MOUSE);
        if (try_attach_layer_shell(win)) g_layer_set_kbd(win, 1); // EXCLUSIVE: its keys work right away
        return;
    }
    GdkMonitor *mon = NULL;
    GdkSeat *seat = gdk_display_get_default_seat(disp);
    GdkDevice *ptr = seat ? gdk_seat_get_pointer(seat) : NULL;
    if (ptr && !spatter_lnx_is_wayland()) {
        int px = 0, py = 0;
        gdk_device_get_position(ptr, NULL, &px, &py);
        mon = gdk_display_get_monitor_at_point(disp, px, py);
    }
    if (!mon) mon = gdk_display_get_primary_monitor(disp);
    if (!mon) mon = gdk_display_get_monitor(disp, 0);
    if (!mon) return;
    GdkRectangle full, work;
    gdk_monitor_get_geometry(mon, &full);
    gdk_monitor_get_workarea(mon, &work);
    int x = work.x + work.width - w - 20;
    int y = work.y + work.height - h - 20;
    if (!spatter_lnx_layer_place(win, mon, x - full.x, y - full.y)) gtk_window_move(win, x, y);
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
    (void)privacy_shield; // closed before every capture; Linux cannot hide it from other apps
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

    int win_w = (g_qa_style == 1u) ? 260 : 300;
    int win_h = (g_qa_style == 1u) ? 260 : 244;

    g_qa_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_decorated(GTK_WINDOW(g_qa_win), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(g_qa_win), TRUE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(g_qa_win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(g_qa_win), win_w, win_h);
    gtk_widget_set_app_paintable(g_qa_win, TRUE);

    GdkScreen *screen = gtk_widget_get_screen(g_qa_win);
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) gtk_widget_set_visual(g_qa_win, visual);

    place_qa(GTK_WINDOW(g_qa_win), win_w, win_h);

    g_qa_area = gtk_drawing_area_new();
    // A layer-shell window takes its size from its content and never draws an area without one.
    gtk_widget_set_size_request(g_qa_area, win_w, win_h);
    gtk_widget_add_events(g_qa_area, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK
        | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
    gtk_window_set_focus_on_map(GTK_WINDOW(g_qa_win), g_qa_style == 1u);
    gtk_widget_set_can_focus(g_qa_area, TRUE);
    g_signal_connect(g_qa_area, "draw", G_CALLBACK(on_qa_draw), NULL);
    g_signal_connect(g_qa_area, "motion-notify-event", G_CALLBACK(on_qa_motion), NULL);
    g_signal_connect(g_qa_area, "button-press-event", G_CALLBACK(on_qa_click), NULL);
    g_signal_connect(g_qa_area, "enter-notify-event", G_CALLBACK(on_qa_crossing), NULL);
    g_signal_connect(g_qa_area, "leave-notify-event", G_CALLBACK(on_qa_crossing), NULL);
    g_signal_connect(g_qa_win, "key-press-event", G_CALLBACK(on_qa_key), NULL);
    gtk_container_add(GTK_CONTAINER(g_qa_win), g_qa_area);
    gtk_widget_show_all(g_qa_win);
#ifdef GDK_WINDOWING_X11
    // Window managers refuse focus to a window without a fresh user timestamp.
    GdkWindow *gw = gtk_widget_get_window(g_qa_win);
    if (g_qa_style == 1u && gw && GDK_IS_X11_WINDOW(gw)) {
        gtk_window_present_with_time(GTK_WINDOW(g_qa_win), gdk_x11_get_server_time(gw));
    }
#endif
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
    g_qa_inside = false;
}

void spatter_qa_set_privacy(uint32_t privacy_shield) { (void)privacy_shield; }
void spatter_qa_set_style(uint32_t style) { g_qa_style = (style == 0u) ? 0u : 1u; }
