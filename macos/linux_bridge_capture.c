#include "linux_bridge_internal.h"
#include <cairo/cairo.h>
#include <dbus/dbus.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gtk/gtk.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if __has_include(<gtk-layer-shell/gtk-layer-shell.h>)
#include <gtk-layer-shell/gtk-layer-shell.h>
#define SPATTER_HAVE_LAYER_SHELL 1
#else
#define SPATTER_HAVE_LAYER_SHELL 0
#endif

// ---- Direct RGBA Capture State ----

static uint8_t *g_cap_rgba = NULL;
static uint64_t g_cap_w = 0;
static uint64_t g_cap_h = 0;
static uint64_t g_cap_len = 0;

static int32_t g_sel_x = 0;
static int32_t g_sel_y = 0;
static uint32_t g_sel_w = 0;
static uint32_t g_sel_h = 0;

static bool store_pixbuf_rgba(GdkPixbuf *pb) {
    if (!pb) return false;
    GdkPixbuf *rgba = gdk_pixbuf_get_has_alpha(pb)
        ? g_object_ref(pb)
        : gdk_pixbuf_add_alpha(pb, FALSE, 0, 0, 0);
    if (!rgba) return false;
    int w = gdk_pixbuf_get_width(rgba);
    int h = gdk_pixbuf_get_height(rgba);
    int stride = gdk_pixbuf_get_rowstride(rgba);
    int n_ch = gdk_pixbuf_get_n_channels(rgba);
    const guchar *px = gdk_pixbuf_read_pixels(rgba);
    if (w <= 0 || h <= 0 || n_ch != 4 || !px) {
        g_object_unref(rgba);
        return false;
    }
    uint64_t len = (uint64_t)w * (uint64_t)h * 4ULL;
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (!buf) {
        g_object_unref(rgba);
        return false;
    }
    for (int y = 0; y < h; ++y) {
        memcpy(buf + (size_t)y * (size_t)w * 4u, px + (size_t)y * (size_t)stride, (size_t)w * 4u);
    }
    g_object_unref(rgba);
    spatter_capture_free();
    g_cap_rgba = buf;
    g_cap_w = (uint64_t)w;
    g_cap_h = (uint64_t)h;
    g_cap_len = len;
    return true;
}

static bool store_png_bytes(const uint8_t *data, size_t len) {
    if (!data || len == 0) return false;
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    if (!loader) return false;
    bool ok = false;
    if (gdk_pixbuf_loader_write(loader, data, len, NULL) &&
        gdk_pixbuf_loader_close(loader, NULL)) {
        GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(loader);
        if (pb) ok = store_pixbuf_rgba(pb);
    }
    g_object_unref(loader);
    return ok;
}

static bool capture_wayland_grim_rect(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    if (!spatter_lnx_has_cmd("grim")) return false;
    char geom[64];
    snprintf(geom, sizeof(geom), "%d,%d %ux%u", x, y, w, h);
    char *argv[] = { "grim", "-g", geom, "-", NULL };
    uint8_t *png = NULL;
    size_t png_len = 0;
    bool ok = false;
    if (spatter_lnx_run_argv(argv, NULL, 0, &png, &png_len) == 0 && png && png_len > 8) {
        ok = store_png_bytes(png, png_len);
    }
    free(png);
    return ok;
}

static bool capture_wayland_grim_full(void) {
    if (!spatter_lnx_has_cmd("grim")) return false;
    char *argv[] = { "grim", "-", NULL };
    uint8_t *png = NULL;
    size_t png_len = 0;
    bool ok = false;
    if (spatter_lnx_run_argv(argv, NULL, 0, &png, &png_len) == 0 && png && png_len > 8) {
        ok = store_png_bytes(png, png_len);
    }
    free(png);
    return ok;
}

// Wayland universal fallback: org.freedesktop.portal.Screenshot via D-Bus (GNOME / KDE / Hyprland / Sway).
static bool capture_wayland_portal(bool interactive) {
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (!conn || dbus_error_is_set(&err)) {
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        return false;
    }
    DBusMessage *msg = dbus_message_new_method_call(
        "org.freedesktop.portal.Desktop",
        "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Screenshot",
        "Screenshot"
    );
    if (!msg) {
        dbus_connection_unref(conn);
        return false;
    }

    char token[64];
    snprintf(token, sizeof(token), "spatter_%u_%lu", (unsigned)getpid(), (unsigned long)time(NULL));
    const char *parent = "";
    dbus_bool_t modal = TRUE;
    dbus_bool_t inter = interactive ? TRUE : FALSE;

    DBusMessageIter iter, arr, entry, var;
    dbus_message_iter_init_append(msg, &iter);
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &parent);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &arr);

    const char *k_tok = "handle_token";
    const char *v_tok = token;
    dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k_tok);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v_tok);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&arr, &entry);

    const char *k_mod = "modal";
    dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k_mod);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &modal);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&arr, &entry);

    const char *k_int = "interactive";
    dbus_message_iter_open_container(&arr, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &k_int);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &inter);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(&arr, &entry);

    dbus_message_iter_close_container(&iter, &arr);

    dbus_bus_add_match(conn, "type='signal',interface='org.freedesktop.portal.Request',member='Response'", NULL);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, 10000, &err);
    dbus_message_unref(msg);
    if (!reply || dbus_error_is_set(&err)) {
        if (reply) dbus_message_unref(reply);
        if (dbus_error_is_set(&err)) dbus_error_free(&err);
        dbus_connection_unref(conn);
        return false;
    }

    const char *handle_path = NULL;
    dbus_message_get_args(reply, NULL, DBUS_TYPE_OBJECT_PATH, &handle_path, DBUS_TYPE_INVALID);
    char expected_path[256] = {0};
    if (handle_path) snprintf(expected_path, sizeof(expected_path), "%s", handle_path);
    dbus_message_unref(reply);

    bool ok = false;
    time_t deadline = time(NULL) + 60;
    while (time(NULL) < deadline) {
        dbus_connection_read_write(conn, 200);
        DBusMessage *sig = dbus_connection_pop_message(conn);
        if (!sig) continue;
        if (dbus_message_is_signal(sig, "org.freedesktop.portal.Request", "Response")) {
            const char *spath = dbus_message_get_path(sig);
            if (expected_path[0] == '\0' || (spath && strcmp(spath, expected_path) == 0)) {
                DBusMessageIter siter, dict, dent, dvar;
                dbus_uint32_t code = 1;
                if (dbus_message_iter_init(sig, &siter) &&
                    dbus_message_iter_get_arg_type(&siter) == DBUS_TYPE_UINT32) {
                    dbus_message_iter_get_basic(&siter, &code);
                    if (code == 0 && dbus_message_iter_next(&siter) &&
                        dbus_message_iter_get_arg_type(&siter) == DBUS_TYPE_ARRAY) {
                        dbus_message_iter_recurse(&siter, &dict);
                        while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
                            dbus_message_iter_recurse(&dict, &dent);
                            const char *key = NULL;
                            dbus_message_iter_get_basic(&dent, &key);
                            if (key && strcmp(key, "uri") == 0 && dbus_message_iter_next(&dent)) {
                                dbus_message_iter_recurse(&dent, &dvar);
                                const char *uri = NULL;
                                if (dbus_message_iter_get_arg_type(&dvar) == DBUS_TYPE_STRING) {
                                    dbus_message_iter_get_basic(&dvar, &uri);
                                    if (uri && strncmp(uri, "file://", 7) == 0) {
                                        gchar *path = g_filename_from_uri(uri, NULL, NULL);
                                        if (path) {
                                            GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, NULL);
                                            if (pb) {
                                                ok = store_pixbuf_rgba(pb);
                                                g_object_unref(pb);
                                            }
                                            unlink(path);
                                            g_free(path);
                                        }
                                    }
                                }
                            }
                            dbus_message_iter_next(&dict);
                        }
                    }
                }
                dbus_message_unref(sig);
                break;
            }
        }
        dbus_message_unref(sig);
    }

    dbus_connection_unref(conn);
    return ok;
}

static bool capture_x11_gdk_rect(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    if (!spatter_lnx_gtk_ensure()) return false;
    GdkWindow *root = gdk_get_default_root_window();
    if (!root) return false;
    GdkPixbuf *pb = gdk_pixbuf_get_from_window(root, x, y, (gint)w, (gint)h);
    if (!pb) return false;
    bool ok = store_pixbuf_rgba(pb);
    g_object_unref(pb);
    return ok;
}

// The portal always returns the whole desktop, so cut the requested logical rect out of it.
// Fails (instead of returning the full desktop) when the rect cannot be mapped.
static bool crop_capture_to_rect(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    if (!g_cap_rgba || !spatter_lnx_gtk_ensure()) return false;
    GdkDisplay *disp = gdk_display_get_default();
    int n = disp ? gdk_display_get_n_monitors(disp) : 0;
    GdkRectangle desk = {0, 0, 0, 0};
    for (int i = 0; i < n; ++i) {
        GdkRectangle m;
        gdk_monitor_get_geometry(gdk_display_get_monitor(disp, i), &m);
        if (i == 0) desk = m;
        else gdk_rectangle_union(&desk, &m, &desk);
    }
    if (desk.width <= 0 || desk.height <= 0) return false;
    double sx = (double)g_cap_w / desk.width;
    double sy = (double)g_cap_h / desk.height;
    int64_t x0 = llround((x - desk.x) * sx);
    int64_t y0 = llround((y - desk.y) * sy);
    int64_t x1 = llround(((double)x - desk.x + w) * sx);
    int64_t y1 = llround(((double)y - desk.y + h) * sy);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int64_t)g_cap_w) x1 = (int64_t)g_cap_w;
    if (y1 > (int64_t)g_cap_h) y1 = (int64_t)g_cap_h;
    if (x1 <= x0 || y1 <= y0) return false;
    size_t row = (size_t)(x1 - x0) * 4u;
    uint64_t len = (uint64_t)row * (uint64_t)(y1 - y0);
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    if (!buf) return false;
    for (int64_t cy = y0; cy < y1; ++cy) {
        memcpy(buf + (size_t)(cy - y0) * row, g_cap_rgba + ((size_t)cy * g_cap_w + (size_t)x0) * 4u, row);
    }
    free(g_cap_rgba);
    g_cap_rgba = buf;
    g_cap_w = (uint64_t)(x1 - x0);
    g_cap_h = (uint64_t)(y1 - y0);
    g_cap_len = len;
    return true;
}

static uint64_t capture_rect_now(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    if (spatter_lnx_is_wayland()) {
        if (capture_wayland_grim_rect(x, y, w, h)) return g_cap_len;
        if (spatter_lnx_has_x11() && capture_x11_gdk_rect(x, y, w, h)) return g_cap_len;
        if (capture_wayland_portal(false) && crop_capture_to_rect(x, y, w, h)) return g_cap_len;
        spatter_capture_free();
        return 0u;
    }
    if (spatter_lnx_has_x11() && capture_x11_gdk_rect(x, y, w, h)) return g_cap_len;
    return 0u;
}

static uint64_t capture_fullscreen_now(void) {
    if (spatter_lnx_is_wayland()) {
        if (capture_wayland_grim_full()) return g_cap_len;
        if (capture_wayland_portal(false)) return g_cap_len;
    }
    if (spatter_lnx_gtk_ensure()) {
        GdkWindow *root = gdk_get_default_root_window();
        if (root) {
            int rw = gdk_window_get_width(root);
            int rh = gdk_window_get_height(root);
            if (rw > 0 && rh > 0 && capture_x11_gdk_rect(0, 0, (uint32_t)rw, (uint32_t)rh)) {
                return g_cap_len;
            }
        }
    }
    return 0u;
}

// Time for the window manager or compositor to repaint after our windows leave the screen.
#define CONCEAL_SETTLE_MS 60u


uint64_t spatter_capture_rect_begin(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    spatter_capture_free();
    if (w == 0 || h == 0) return 0u;
    bool hid_pins = spatter_lnx_pins_conceal();
    if (hid_pins) spatter_sleep_ms(CONCEAL_SETTLE_MS);
    uint64_t len = capture_rect_now(x, y, w, h);
    spatter_lnx_pins_reveal();
    return len;
}

uint64_t spatter_capture_fullscreen_begin(uint32_t display_idx) {
    (void)display_idx;
    spatter_capture_free();
    if (spatter_lnx_pins_conceal()) spatter_sleep_ms(CONCEAL_SETTLE_MS);
    uint64_t len = capture_fullscreen_now();
    spatter_lnx_pins_reveal();
    return len;
}

uint64_t spatter_capture_w(void) { return g_cap_w; }
uint64_t spatter_capture_h(void) { return g_cap_h; }

uint64_t spatter_capture_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_cap_rgba || !out_ptr || out_len < g_cap_len) return 0u;
    memcpy(out_ptr, g_cap_rgba, (size_t)g_cap_len);
    return g_cap_len;
}

void spatter_capture_free(void) {
    free(g_cap_rgba);
    g_cap_rgba = NULL;
    g_cap_w = 0;
    g_cap_h = 0;
    g_cap_len = 0;
}

// ---- Interactive Region Picker (slurp on Wayland, GTK3 fullscreen overlay on X11) ----

typedef struct {
    bool window_mode;
    bool dragging;
    bool accepted;
    bool done;
    double x0, y0;
    double x1, y1;
} PickerState;

static PickerState g_pick = {0};

#define MAX_WINDOW_RECTS 256
static GdkRectangle g_win_rects[MAX_WINDOW_RECTS]; // topmost first
static int g_win_rect_count = 0;
static int g_win_hover = -1;

// Visible top-level windows of other apps, from the window manager's stacking list (X11).
static void collect_x11_windows(void) {
    g_win_rect_count = 0;
    g_win_hover = -1;
    GdkScreen *screen = gdk_screen_get_default();
    GList *stack = screen ? gdk_screen_get_window_stack(screen) : NULL;
    for (GList *it = g_list_last(stack); it; it = it->prev) {
        GdkWindow *gw = GDK_WINDOW(it->data);
        if (g_win_rect_count >= MAX_WINDOW_RECTS) break;
        if (gdk_window_get_window_type(gw) != GDK_WINDOW_FOREIGN) continue; // our own pins and HUDs
        if (!gdk_window_is_viewable(gw)) continue;
        GdkWindowTypeHint hint = gdk_window_get_type_hint(gw);
        if (hint == GDK_WINDOW_TYPE_HINT_DESKTOP || hint == GDK_WINDOW_TYPE_HINT_DOCK) continue;
        GdkRectangle r;
        gdk_window_get_frame_extents(gw, &r);
        if (r.width >= 8 && r.height >= 8) g_win_rects[g_win_rect_count++] = r;
    }
    g_list_free_full(stack, g_object_unref);
}

static int window_at(double x, double y) {
    for (int i = 0; i < g_win_rect_count; ++i) {
        const GdkRectangle *r = &g_win_rects[i];
        if (x >= r->x && y >= r->y && x < r->x + r->width && y < r->y + r->height) return i;
    }
    return -1;
}

static void hover_window(double x, double y) {
    g_win_hover = window_at(x, y);
    g_pick.dragging = g_win_hover >= 0;
    if (g_win_hover < 0) return;
    const GdkRectangle *r = &g_win_rects[g_win_hover];
    g_pick.x0 = r->x;
    g_pick.y0 = r->y;
    g_pick.x1 = r->x + r->width;
    g_pick.y1 = r->y + r->height;
}

static gboolean on_pick_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
    (void)data;
    int w = gtk_widget_get_allocated_width(widget);
    int h = gtk_widget_get_allocated_height(widget);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0.02, 0.03, 0.05, 0.34);
    cairo_paint(cr);
    if (g_pick.dragging) {
        double rx = fmin(g_pick.x0, g_pick.x1);
        double ry = fmin(g_pick.y0, g_pick.y1);
        double rw = fabs(g_pick.x1 - g_pick.x0);
        double rh = fabs(g_pick.y1 - g_pick.y0);
        cairo_set_source_rgba(cr, 0, 0, 0, 0);
        cairo_rectangle(cr, rx, ry, rw, rh);
        cairo_fill(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
        cairo_set_line_width(cr, 1.5);
        cairo_rectangle(cr, rx + 0.5, ry + 0.5, fmax(1.0, rw - 1.0), fmax(1.0, rh - 1.0));
        cairo_stroke(cr);

        char dim[64];
        snprintf(dim, sizeof(dim), "%d x %d", (int)llround(rw), (int)llround(rh));
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
        cairo_set_font_size(cr, 12.0);
        double py = ry - 26.0;
        if (py < 8.0) py = ry + rh + 8.0;
        cairo_set_source_rgba(cr, 0.06, 0.07, 0.10, 0.90);
        cairo_rectangle(cr, rx, py, 96.0, 22.0);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.98);
        cairo_move_to(cr, rx + 8.0, py + 15.0);
        cairo_show_text(cr, dim);
    }
    (void)w; (void)h;
    return FALSE;
}

static gboolean on_pick_press(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)data;
    if (ev->button != 1) { g_pick.done = true; g_pick.accepted = false; gtk_main_quit(); return TRUE; }
    if (g_pick.window_mode) { hover_window(ev->x_root, ev->y_root); return TRUE; }
    g_pick.dragging = true;
    g_pick.x0 = g_pick.x1 = ev->x;
    g_pick.y0 = g_pick.y1 = ev->y;
    return TRUE;
}

static gboolean on_pick_motion(GtkWidget *w, GdkEventMotion *ev, gpointer data) {
    (void)data;
    if (g_pick.window_mode) {
        int before = g_win_hover;
        hover_window(ev->x_root, ev->y_root);
        if (g_win_hover != before) gtk_widget_queue_draw(w);
        return TRUE;
    }
    if (!g_pick.dragging) return FALSE;
    g_pick.x1 = ev->x;
    g_pick.y1 = ev->y;
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_pick_release(GtkWidget *w, GdkEventButton *ev, gpointer data) {
    (void)w; (void)data;
    if (!g_pick.dragging) return FALSE;
    if (!g_pick.window_mode) {
        g_pick.x1 = ev->x;
        g_pick.y1 = ev->y;
    }
    double rw = fabs(g_pick.x1 - g_pick.x0);
    double rh = fabs(g_pick.y1 - g_pick.y0);
    if (rw >= 4.0 && rh >= 4.0) {
        g_sel_x = (int32_t)llround(fmin(g_pick.x0, g_pick.x1));
        g_sel_y = (int32_t)llround(fmin(g_pick.y0, g_pick.y1));
        g_sel_w = (uint32_t)llround(rw);
        g_sel_h = (uint32_t)llround(rh);
        g_pick.accepted = true;
    }
    g_pick.done = true;
    gtk_main_quit();
    return TRUE;
}

static gboolean on_pick_key(GtkWidget *w, GdkEventKey *ev, gpointer data) {
    (void)w; (void)data;
    if (ev->keyval == GDK_KEY_Escape) {
        g_pick.accepted = false;
        g_pick.done = true;
        gtk_main_quit();
        return TRUE;
    }
    return FALSE;
}

static uint32_t run_gtk_picker(bool window_mode);

uint32_t spatter_select_screen_rect(void) {
    g_sel_x = g_sel_y = 0;
    g_sel_w = g_sel_h = 0;

    if (spatter_lnx_is_wayland() && spatter_lnx_has_cmd("slurp")) {
        char *argv[] = { "slurp", "-f", "%x %y %w %h", NULL };
        uint8_t *out = NULL;
        size_t out_len = 0;
        int rc = spatter_lnx_run_argv_cap(argv, NULL, 0, &out, &out_len, 256);
        int x = 0, y = 0;
        unsigned w = 0, h = 0;
        bool ok = (rc == 0 && out && sscanf((char *)out, "%d %d %u %u", &x, &y, &w, &h) == 4 && w > 0 && h > 0);
        free(out);
        if (ok) {
            g_sel_x = (int32_t)x;
            g_sel_y = (int32_t)y;
            g_sel_w = (uint32_t)w;
            g_sel_h = (uint32_t)h;
            return 1u;
        }
        return 0u;
    }

    return run_gtk_picker(false);
}

static uint32_t run_gtk_picker(bool window_mode) {
    if (!spatter_lnx_gtk_ensure()) return 0u;
    memset(&g_pick, 0, sizeof(g_pick));
    g_pick.window_mode = window_mode;
    GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(win), TRUE);
    gtk_window_fullscreen(GTK_WINDOW(win));
    gtk_widget_set_app_paintable(win, TRUE);
    GdkVisual *vis = gdk_screen_get_rgba_visual(gtk_widget_get_screen(win));
    if (vis) gtk_widget_set_visual(win, vis);

    GtkWidget *area = gtk_drawing_area_new();
    gtk_widget_add_events(area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK);
    g_signal_connect(area, "draw", G_CALLBACK(on_pick_draw), NULL);
    g_signal_connect(area, "button-press-event", G_CALLBACK(on_pick_press), NULL);
    g_signal_connect(area, "button-release-event", G_CALLBACK(on_pick_release), NULL);
    g_signal_connect(area, "motion-notify-event", G_CALLBACK(on_pick_motion), NULL);
    g_signal_connect(win, "key-press-event", G_CALLBACK(on_pick_key), NULL);
    gtk_container_add(GTK_CONTAINER(win), area);
    gtk_widget_show_all(win);

    GdkCursor *cur = gdk_cursor_new_for_display(gtk_widget_get_display(win), GDK_CROSSHAIR);
    if (cur && gtk_widget_get_window(win)) {
        gdk_window_set_cursor(gtk_widget_get_window(win), cur);
        g_object_unref(cur);
    }

    gtk_main();
    gtk_widget_destroy(win);
    spatter_lnx_gtk_pump();
    return g_pick.accepted ? 1u : 0u;
}

// Wayland has no common window list. Sway and Hyprland are handled in app/linux_windows.blood;
// other compositors fall back to picking an area.
uint32_t spatter_select_window_rect(void) {
    if (spatter_lnx_is_wayland() || !spatter_lnx_gtk_ensure()) return spatter_select_screen_rect();
    g_sel_x = g_sel_y = 0;
    g_sel_w = g_sel_h = 0;
    spatter_sleep_ms(CONCEAL_SETTLE_MS); // let our own editor window finish hiding
    collect_x11_windows();
    if (g_win_rect_count == 0) return spatter_select_screen_rect();
    return run_gtk_picker(true);
}

uint32_t spatter_picker_smoke_test(void) {
    return 1u;
}

int32_t spatter_selected_x(void) { return g_sel_x; }
int32_t spatter_selected_y(void) { return g_sel_y; }
uint32_t spatter_selected_w(void) { return g_sel_w; }
uint32_t spatter_selected_h(void) { return g_sel_h; }

uint32_t spatter_display_index_at_cursor(void) {
    return 1u;
}

void spatter_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    nanosleep(&ts, NULL);
}

// ---- Scrolling capture ----

// Automatic scrolling is X11 only: xdotool cannot reach native Wayland windows and Wayland
// has no common way to inject wheel events, so there the user scrolls and the HUD stitches.
uint32_t spatter_can_post_scroll(void) {
    return (!spatter_lnx_is_wayland() && spatter_lnx_has_x11() && spatter_lnx_has_cmd("xdotool")) ? 1u : 0u;
}

// Negative delta scrolls the page down, as on macOS and Windows. The pointer goes back where it was,
// so that the user can still reach the controls while the page scrolls.
uint32_t spatter_scroll_send_wheel(int32_t screen_x, int32_t screen_y, int32_t delta_px) {
    if (delta_px == 0 || !spatter_can_post_scroll()) return 0u;
    char xs[16], ys[16], reps[16];
    int32_t notches = (abs(delta_px) + 50) / 100;
    if (notches < 1) notches = 1;
    if (notches > 5) notches = 5;
    snprintf(xs, sizeof(xs), "%d", screen_x);
    snprintf(ys, sizeof(ys), "%d", screen_y);
    snprintf(reps, sizeof(reps), "%d", notches);
    char *argv[] = {
        "xdotool", "mousemove", xs, ys,
        "click", "--repeat", reps, "--delay", "10", delta_px < 0 ? "5" : "4",
        "mousemove", "restore", NULL
    };
    return spatter_lnx_run_argv(argv, NULL, 0, NULL, NULL) == 0 ? 1u : 0u;
}

static bool g_scroll_pins_hidden = false;

// Keeps shielded pins off screen for the whole session instead of blinking on every frame.
void spatter_scroll_session(uint32_t active) {
    if (active && !g_scroll_pins_hidden) {
        (void)spatter_lnx_pins_conceal();
        g_scroll_pins_hidden = true;
    } else if (!active && g_scroll_pins_hidden) {
        g_scroll_pins_hidden = false;
        spatter_lnx_pins_reveal();
    }
}

float spatter_primary_screen_height(void) { return 0.0f; }

uint32_t spatter_pointer_position(float *xy_out, uint64_t cap) {
    if (!xy_out || cap < 2u || spatter_lnx_is_wayland() || !spatter_lnx_gtk_ensure()) return 0u;
    GdkSeat *seat = gdk_display_get_default_seat(gdk_display_get_default());
    GdkDevice *ptr = seat ? gdk_seat_get_pointer(seat) : NULL;
    if (!ptr) return 0u;
    int x = 0, y = 0;
    gdk_device_get_position(ptr, NULL, &x, &y);
    xy_out[0] = (float)x;
    xy_out[1] = (float)y;
    return 1u;
}
