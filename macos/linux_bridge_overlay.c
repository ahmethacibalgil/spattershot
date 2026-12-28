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
    pthread_mutex_lock(&g_ov_mu);
    g_ov_head = g_ov_tail = 0;
    g_ov_last_id = 0;
    if (g_ov_pipe[0] >= 0) { close(g_ov_pipe[0]); g_ov_pipe[0] = -1; }
    if (g_ov_pipe[1] >= 0) { close(g_ov_pipe[1]); g_ov_pipe[1] = -1; }
    pthread_mutex_unlock(&g_ov_mu);
}
