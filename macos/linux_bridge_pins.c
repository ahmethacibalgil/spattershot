#include "linux_bridge_internal.h"
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- F4: Pinned / Floating Screenshot Manager (up to 8 concurrent pins) ----

#define MAX_PINS 8

typedef struct {
    bool active;
    uint64_t id;
    uint32_t privacy;
    double opacity;
    int win_w;
    int win_h;
    int bar_w;
    int x;
    int y;
    GtkWidget *win;
} PinEntry;

static PinEntry g_pins[MAX_PINS];
static uint64_t g_pin_next_id = 1;
static int g_conceal_depth = 0;

static bool sync_pin_visibility(void) {
    bool hid = false;
    for (int i = 0; i < MAX_PINS; ++i) {
        PinEntry *p = &g_pins[i];
        if (!p->active || !p->win) continue;
        bool want = !(g_conceal_depth > 0 && p->privacy);
        if (want == (gtk_widget_get_visible(p->win) == TRUE)) continue;
        if (want) {
            // Some window managers re-place a remapped window, so put it back where it was.
            gtk_window_move(GTK_WINDOW(p->win), p->x, p->y);
            gtk_widget_show(p->win);
        } else {
            gtk_window_get_position(GTK_WINDOW(p->win), &p->x, &p->y);
            gtk_widget_hide(p->win);
            hid = true;
        }
    }
    spatter_lnx_gtk_pump();
    return hid;
}

bool spatter_lnx_pins_conceal(void) {
    g_conceal_depth++;
    return sync_pin_visibility();
}

void spatter_lnx_pins_reveal(void) {
    if (g_conceal_depth > 0) g_conceal_depth--;
    (void)sync_pin_visibility();
}

static gboolean on_pin_scroll(GtkWidget *w, GdkEventScroll *ev, gpointer data) {
    (void)w;
    PinEntry *p = (PinEntry *)data;
    if (!p || !p->active || !p->win) return FALSE;
    if (ev->direction == GDK_SCROLL_UP) p->opacity += 0.08;
    else if (ev->direction == GDK_SCROLL_DOWN) p->opacity -= 0.08;
    if (p->opacity < 0.25) p->opacity = 0.25;
    if (p->opacity > 1.0) p->opacity = 1.0;
    gtk_widget_set_opacity(p->win, p->opacity);
    return TRUE;
}

static void on_pin_btn_copy(GtkButton *b, gpointer data) {
    (void)b;
    uint64_t id = (uint64_t)(uintptr_t)data;
    spatter_lnx_overlay_emit(SPATTER_OV_PIN_COPY, id);
}

static void on_pin_btn_save(GtkButton *b, gpointer data) {
    (void)b;
    uint64_t id = (uint64_t)(uintptr_t)data;
    spatter_lnx_overlay_emit(SPATTER_OV_PIN_SAVE, id);
}

static void on_pin_btn_edit(GtkButton *b, gpointer data) {
    (void)b;
    uint64_t id = (uint64_t)(uintptr_t)data;
    spatter_lnx_overlay_emit(SPATTER_OV_PIN_EDIT, id);
}

static void on_pin_btn_close(GtkButton *b, gpointer data) {
    (void)b;
    uint64_t id = (uint64_t)(uintptr_t)data;
    spatter_lnx_overlay_emit(SPATTER_OV_PIN_CLOSE, id);
}

static void free_pixels(guchar *pixels, gpointer data) {
    (void)data;
    free(pixels);
}

uint64_t spatter_pin_create(
    const uint8_t *rgba_ptr,
    uint64_t rgba_len,
    uint64_t w,
    uint64_t h,
    uint32_t privacy_shield
) {
    if (!rgba_ptr || w == 0 || h == 0 || rgba_len < w * h * 4ULL) return 0u;
    int slot = -1;
    for (int i = 0; i < MAX_PINS; ++i) {
        if (!g_pins[i].active) { slot = i; break; }
    }
    if (slot < 0) return 0u;

    uint64_t id = g_pin_next_id++;
    // Guarantee minimum window width so the action bar never clips even on narrow tall captures.
    int min_bar_w = 180;
    int win_w = (int)(w < (uint64_t)min_bar_w ? (uint64_t)min_bar_w : (w > 960 ? 960 : w));
    int win_h = (int)(h > 720 ? 720 : h);

    g_pins[slot].active = true;
    g_pins[slot].id = id;
    g_pins[slot].privacy = privacy_shield;
    g_pins[slot].opacity = 1.0;
    g_pins[slot].win_w = win_w;
    g_pins[slot].win_h = win_h;
    g_pins[slot].bar_w = min_bar_w;
    g_pins[slot].win = NULL;

    if (!spatter_lnx_gtk_ensure()) {
        return id;
    }

    GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), "SpatterShot Pin");
    gtk_window_set_decorated(GTK_WINDOW(win), FALSE);
    gtk_window_set_keep_above(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), win_w, win_h + 32);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(win), vbox);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *b_copy = gtk_button_new_with_label("Copy");
    GtkWidget *b_save = gtk_button_new_with_label("Save");
    GtkWidget *b_edit = gtk_button_new_with_label("Edit");
    GtkWidget *b_close = gtk_button_new_with_label("×");
    g_signal_connect(b_copy, "clicked", G_CALLBACK(on_pin_btn_copy), (gpointer)(uintptr_t)id);
    g_signal_connect(b_save, "clicked", G_CALLBACK(on_pin_btn_save), (gpointer)(uintptr_t)id);
    g_signal_connect(b_edit, "clicked", G_CALLBACK(on_pin_btn_edit), (gpointer)(uintptr_t)id);
    g_signal_connect(b_close, "clicked", G_CALLBACK(on_pin_btn_close), (gpointer)(uintptr_t)id);
    gtk_box_pack_start(GTK_BOX(bar), b_copy, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(bar), b_save, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(bar), b_edit, FALSE, FALSE, 2);
    gtk_box_pack_end(GTK_BOX(bar), b_close, FALSE, FALSE, 2);
    gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 2);

    // Copy RGBA into a standalone GdkPixbuf so caller buffer can be freed immediately.
    uint8_t *copy = (uint8_t *)malloc((size_t)(w * h * 4ULL));
    if (copy) {
        memcpy(copy, rgba_ptr, (size_t)(w * h * 4ULL));
        GdkPixbuf *pb = gdk_pixbuf_new_from_data(
            copy, GDK_COLORSPACE_RGB, TRUE, 8, (int)w, (int)h, (int)(w * 4ULL),
            free_pixels, NULL
        );
        if (pb) {
            GdkPixbuf *scaled = gdk_pixbuf_scale_simple(pb, win_w, win_h, GDK_INTERP_BILINEAR);
            GtkWidget *img = gtk_image_new_from_pixbuf(scaled ? scaled : pb);
            if (scaled) g_object_unref(scaled);
            g_object_unref(pb);
            gtk_box_pack_start(GTK_BOX(vbox), img, TRUE, TRUE, 0);
        } else {
            free(copy);
        }
    }

    gtk_widget_add_events(win, GDK_SCROLL_MASK);
    g_signal_connect(win, "scroll-event", G_CALLBACK(on_pin_scroll), &g_pins[slot]);

    g_pins[slot].win = win;
    gtk_widget_show_all(win);
    spatter_lnx_gtk_pump();
    return id;
}

void spatter_pin_close(uint64_t pin_id) {
    for (int i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].active && g_pins[i].id == pin_id) {
            if (g_pins[i].win) {
                gtk_widget_destroy(g_pins[i].win);
                spatter_lnx_gtk_pump();
            }
            memset(&g_pins[i], 0, sizeof(g_pins[i]));
            return;
        }
    }
}

void spatter_pin_close_all(void) {
    bool any = false;
    for (int i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].active) {
            if (g_pins[i].win) {
                gtk_widget_destroy(g_pins[i].win);
                any = true;
            }
            memset(&g_pins[i], 0, sizeof(g_pins[i]));
        }
    }
    if (any) spatter_lnx_gtk_pump();
}

uint32_t spatter_pin_count(void) {
    uint32_t c = 0;
    for (int i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].active) c++;
    }
    return c;
}

void spatter_pins_set_privacy(uint32_t privacy_shield) {
    for (int i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].active) g_pins[i].privacy = privacy_shield;
    }
    (void)sync_pin_visibility();
}

uint32_t spatter_pin_action_bar_fits(uint64_t pin_id) {
    for (int i = 0; i < MAX_PINS; ++i) {
        if (g_pins[i].active && g_pins[i].id == pin_id) {
            return (g_pins[i].win_w >= g_pins[i].bar_w) ? 1u : 0u;
        }
    }
    return 0u;
}
