#include "linux_bridge_internal.h"
#include <gtk/gtk.h>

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
