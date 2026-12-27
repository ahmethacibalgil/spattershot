#include "linux_bridge_internal.h"
#include <dbus/dbus.h>
#include <errno.h>
#include <fcntl.h>
#include <gtk/gtk.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// ---- Shared Linux Utility Functions ----

char *spatter_lnx_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, s, n + 1);
    return out;
}

char *spatter_lnx_strndup(const char *s, size_t n) {
    if (!s) return NULL;
    char *out = (char *)malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

bool spatter_lnx_is_wayland(void) {
    const char *wd = getenv("WAYLAND_DISPLAY");
    if (wd && wd[0] != '\0') return true;
    const char *st = getenv("XDG_SESSION_TYPE");
    return (st && strcmp(st, "wayland") == 0);
}

bool spatter_lnx_has_x11(void) {
    const char *d = getenv("DISPLAY");
    return (d && d[0] != '\0');
}

bool spatter_lnx_has_cmd(const char *cmd) {
    if (!cmd || cmd[0] == '\0') return false;
    if (strchr(cmd, '/')) return access(cmd, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path || path[0] == '\0') path = "/usr/local/bin:/usr/bin:/bin";
    char *copy = spatter_lnx_strdup(path);
    if (!copy) return false;
    bool found = false;
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char full[PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", dir, cmd);
        if (n > 0 && (size_t)n < sizeof(full) && access(full, X_OK) == 0) {
            found = true;
            break;
        }
    }
    free(copy);
    return found;
}

bool spatter_lnx_cache_dir(char *out_buf, size_t out_size) {
    if (!out_buf || out_size < 16) return false;
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    int n = 0;
    if (xdg && xdg[0] != '\0') {
        n = snprintf(out_buf, out_size, "%s/spattershot", xdg);
    } else if (home && home[0] != '\0') {
        n = snprintf(out_buf, out_size, "%s/.cache/spattershot", home);
    } else {
        n = snprintf(out_buf, out_size, "/tmp/spattershot-%u", (unsigned)getuid());
    }
    if (n <= 0 || (size_t)n >= out_size) return false;
    mkdir(out_buf, 0700);
    chmod(out_buf, 0700);
    return true;
}

int spatter_lnx_make_pipe(int fds[2]) {
    if (pipe(fds) != 0) {
        fds[0] = fds[1] = -1;
        return -1;
    }
    for (int i = 0; i < 2; ++i) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        int fdfl = fcntl(fds[i], F_GETFD, 0);
        if (fdfl >= 0) fcntl(fds[i], F_SETFD, fdfl | FD_CLOEXEC);
    }
    return 0;
}

void spatter_lnx_pipe_write_u8(int fd, uint8_t val) {
    if (fd < 0) return;
    ssize_t r;
    do {
        r = write(fd, &val, 1);
    } while (r < 0 && errno == EINTR);
}

int spatter_lnx_run_argv_cap(
    char *const argv[],
    const uint8_t *stdin_buf,
    size_t stdin_len,
    uint8_t **stdout_buf,
    size_t *stdout_len,
    size_t max_stdout_bytes
) {
    if (stdout_buf) *stdout_buf = NULL;
    if (stdout_len) *stdout_len = 0;
    if (!argv || !argv[0]) return -1;

    int in_pipe[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    if (stdin_buf && stdin_len > 0) {
        if (pipe(in_pipe) != 0) return -1;
    }
    if (stdout_buf) {
        if (pipe(out_pipe) != 0) {
            if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
            return -1;
        }
    }

    pid_t pid = fork();
    if (pid < 0) {
        if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        return -1;
    }

    if (pid == 0) {
        if (in_pipe[0] >= 0) {
            dup2(in_pipe[0], STDIN_FILENO);
            close(in_pipe[0]);
            close(in_pipe[1]);
        } else {
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) { dup2(dn, STDIN_FILENO); close(dn); }
        }
        if (out_pipe[1] >= 0) {
            dup2(out_pipe[1], STDOUT_FILENO);
            close(out_pipe[0]);
            close(out_pipe[1]);
        } else {
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) { dup2(dn, STDOUT_FILENO); close(dn); }
        }
        int errdn = open("/dev/null", O_WRONLY);
        if (errdn >= 0) { dup2(errdn, STDERR_FILENO); close(errdn); }
        execvp(argv[0], argv);
        _exit(127);
    }

    if (in_pipe[0] >= 0) close(in_pipe[0]);
    if (out_pipe[1] >= 0) close(out_pipe[1]);

    // Write stdin and read stdout concurrently to avoid pipe deadlocks.
    size_t sent = 0;
    size_t cap = 0, rlen = 0;
    uint8_t *rbuf = NULL;
    if (in_pipe[1] >= 0) {
        int fl = fcntl(in_pipe[1], F_GETFL, 0);
        if (fl >= 0) fcntl(in_pipe[1], F_SETFL, fl | O_NONBLOCK);
    }
    if (out_pipe[0] >= 0) {
        int fl = fcntl(out_pipe[0], F_GETFL, 0);
        if (fl >= 0) fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK);
    }

    while (in_pipe[1] >= 0 || out_pipe[0] >= 0) {
        fd_set rfds, wfds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        int maxfd = -1;
        if (out_pipe[0] >= 0) {
            FD_SET(out_pipe[0], &rfds);
            if (out_pipe[0] > maxfd) maxfd = out_pipe[0];
        }
        if (in_pipe[1] >= 0) {
            FD_SET(in_pipe[1], &wfds);
            if (in_pipe[1] > maxfd) maxfd = in_pipe[1];
        }
        struct timeval tv = { 0, 50000 };
        int sel = select(maxfd + 1, out_pipe[0] >= 0 ? &rfds : NULL, in_pipe[1] >= 0 ? &wfds : NULL, NULL, &tv);
        if (sel < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (in_pipe[1] >= 0 && FD_ISSET(in_pipe[1], &wfds)) {
            ssize_t w = write(in_pipe[1], stdin_buf + sent, stdin_len - sent);
            if (w > 0) {
                sent += (size_t)w;
                if (sent >= stdin_len) { close(in_pipe[1]); in_pipe[1] = -1; }
            } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close(in_pipe[1]); in_pipe[1] = -1;
            }
        }
        if (out_pipe[0] >= 0 && FD_ISSET(out_pipe[0], &rfds)) {
            uint8_t tmp[16384];
            ssize_t r = read(out_pipe[0], tmp, sizeof(tmp));
            if (r > 0) {
                if (rlen + (size_t)r > max_stdout_bytes) {
                    close(out_pipe[0]); out_pipe[0] = -1;
                } else {
                    if (rlen + (size_t)r + 1 > cap) {
                        size_t ncap = cap == 0 ? 16384 : cap * 2;
                        while (ncap < rlen + (size_t)r + 1) ncap *= 2;
                        if (ncap > max_stdout_bytes + 1) ncap = max_stdout_bytes + 1;
                        uint8_t *nb = (uint8_t *)realloc(rbuf, ncap);
                        if (!nb) {
                            close(out_pipe[0]); out_pipe[0] = -1;
                        } else {
                            rbuf = nb;
                            cap = ncap;
                        }
                    }
                    if (rbuf) {
                        memcpy(rbuf + rlen, tmp, (size_t)r);
                        rlen += (size_t)r;
                        rbuf[rlen] = '\0';
                    }
                }
            } else if (r == 0) {
                close(out_pipe[0]); out_pipe[0] = -1;
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close(out_pipe[0]); out_pipe[0] = -1;
            }
        }
    }

    if (in_pipe[1] >= 0) close(in_pipe[1]);
    if (out_pipe[0] >= 0) close(out_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (stdout_buf) {
        *stdout_buf = rbuf;
        if (stdout_len) *stdout_len = rlen;
    } else {
        free(rbuf);
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int spatter_lnx_run_argv(
    char *const argv[],
    const uint8_t *stdin_buf,
    size_t stdin_len,
    uint8_t **stdout_buf,
    size_t *stdout_len
) {
    return spatter_lnx_run_argv_cap(argv, stdin_buf, stdin_len, stdout_buf, stdout_len, 64ULL * 1024ULL * 1024ULL);
}

// ---- Permissions, Relaunch & HUD Toast Notification ----

uint32_t spatter_check_screen_permission(void) { return 1u; }
uint32_t spatter_request_screen_permission(void) { return 1u; }
void spatter_open_screen_settings(void) {}
uint32_t spatter_prompt_screen_permission_alert(void) { return 2u; }

void spatter_relaunch_self(void) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) return;
    exe[n] = '\0';
    spatter_single_instance_release();
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        char *argv[] = { exe, NULL };
        execv(exe, argv);
        _exit(127);
    }
    if (pid > 0) _exit(0);
}

void spatter_hud_toast_show(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t duration_ms) {
    if (!utf8_ptr || utf8_len == 0) return;
    char *msg = spatter_lnx_strndup((const char *)utf8_ptr, (size_t)utf8_len);
    if (!msg) return;

    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (conn && !dbus_error_is_set(&err)) {
        DBusMessage *m = dbus_message_new_method_call(
            "org.freedesktop.Notifications",
            "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications",
            "Notify"
        );
        if (m) {
            const char *app_name = "SpatterShot";
            dbus_uint32_t replaces_id = 0;
            const char *icon = "spattershot";
            const char *summary = "SpatterShot";
            const char *body = msg;
            dbus_int32_t timeout = (duration_ms > 0 ? (dbus_int32_t)duration_ms : 2200);
            DBusMessageIter iter, arr, dict;
            dbus_message_iter_init_append(m, &iter);
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &app_name);
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_UINT32, &replaces_id);
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &icon);
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &summary);
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &body);
            dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "s", &arr);
            dbus_message_iter_close_container(&iter, &arr);
            dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &dict);
            dbus_message_iter_close_container(&iter, &dict);
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_INT32, &timeout);
            dbus_connection_send(conn, m, NULL);
            dbus_connection_flush(conn);
            dbus_message_unref(m);
        }
        dbus_connection_unref(conn);
    } else if (spatter_lnx_has_cmd("notify-send")) {
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%u", duration_ms > 0 ? duration_ms : 2200u);
        char *argv[] = { "notify-send", "-a", "SpatterShot", "-t", tbuf, "SpatterShot", msg, NULL };
        spatter_lnx_run_argv(argv, NULL, 0, NULL, NULL);
    }
    if (dbus_error_is_set(&err)) dbus_error_free(&err);
    free(msg);
}

// ---- System Tray (pipe ABI) ----

static int g_tray_pipe[2] = { -1, -1 };

void spatter_lnx_tray_emit(uint8_t code) {
    if (g_tray_pipe[1] >= 0) {
        spatter_lnx_pipe_write_u8(g_tray_pipe[1], code);
    }
}

int32_t spatter_tray_init(void) {
    if (g_tray_pipe[0] < 0) {
        if (spatter_lnx_make_pipe(g_tray_pipe) != 0) return -1;
    }
    return g_tray_pipe[0];
}

int32_t spatter_tray_poll_fd(void) {
    if (g_tray_pipe[0] < 0) return 0;
    uint8_t code = 0;
    ssize_t r = read(g_tray_pipe[0], &code, 1);
    return (r == 1) ? (int32_t)code : 0;
}

void spatter_tray_destroy(void) {
    if (g_tray_pipe[0] >= 0) { close(g_tray_pipe[0]); g_tray_pipe[0] = -1; }
    if (g_tray_pipe[1] >= 0) { close(g_tray_pipe[1]); g_tray_pipe[1] = -1; }
}

// ---- Clipboard (wl-copy/wl-paste on Wayland, xclip on X11, GTK3 fallback) ----

static uint8_t *g_clip_buf = NULL;
static uint64_t g_clip_len = 0;

uint64_t spatter_clipboard_write_png_ex(const uint8_t *png_ptr, uint64_t png_len, uint32_t transient) {
    if (!png_ptr || png_len == 0) return 0u;
    if (spatter_lnx_is_wayland() && spatter_lnx_has_cmd("wl-copy")) {
        char *argv_norm[] = { "wl-copy", "--type", "image/png", NULL };
        char *argv_priv[] = { "wl-copy", "--sensitive", "--type", "image/png", NULL };
        int rc = spatter_lnx_run_argv(transient ? argv_priv : argv_norm, png_ptr, (size_t)png_len, NULL, NULL);
        if (rc == 0) return 1u;
        if (transient) {
            rc = spatter_lnx_run_argv(argv_norm, png_ptr, (size_t)png_len, NULL, NULL);
            if (rc == 0) return 1u;
        }
    }
    if (spatter_lnx_has_x11() && spatter_lnx_has_cmd("xclip")) {
        char *argv[] = { "xclip", "-selection", "clipboard", "-t", "image/png", "-i", NULL };
        if (spatter_lnx_run_argv(argv, png_ptr, (size_t)png_len, NULL, NULL) == 0) return 1u;
    }
    if (spatter_lnx_gtk_ensure()) {
        GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
        if (loader && gdk_pixbuf_loader_write(loader, png_ptr, (gsize)png_len, NULL) &&
            gdk_pixbuf_loader_close(loader, NULL)) {
            GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(loader);
            if (pb) {
                GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
                gtk_clipboard_set_image(cb, pb);
                gtk_clipboard_store(cb);
                spatter_lnx_gtk_pump();
                g_object_unref(loader);
                return 1u;
            }
        }
        if (loader) g_object_unref(loader);
    }
    return 0u;
}

uint64_t spatter_clipboard_write_png(const uint8_t *png_ptr, uint64_t png_len) {
    return spatter_clipboard_write_png_ex(png_ptr, png_len, 0u);
}

uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient) {
    if (!utf8_ptr || utf8_len == 0) return 0u;
    if (spatter_lnx_is_wayland() && spatter_lnx_has_cmd("wl-copy")) {
        char *argv_norm[] = { "wl-copy", "--type", "text/plain;charset=utf-8", NULL };
        char *argv_priv[] = { "wl-copy", "--sensitive", "--type", "text/plain;charset=utf-8", NULL };
        int rc = spatter_lnx_run_argv(transient ? argv_priv : argv_norm, utf8_ptr, (size_t)utf8_len, NULL, NULL);
        if (rc == 0) return 1u;
        if (transient) {
            rc = spatter_lnx_run_argv(argv_norm, utf8_ptr, (size_t)utf8_len, NULL, NULL);
            if (rc == 0) return 1u;
        }
    }
    if (spatter_lnx_has_x11() && spatter_lnx_has_cmd("xclip")) {
        char *argv[] = { "xclip", "-selection", "clipboard", "-t", "UTF8_STRING", "-i", NULL };
        if (spatter_lnx_run_argv(argv, utf8_ptr, (size_t)utf8_len, NULL, NULL) == 0) return 1u;
    }
    if (spatter_lnx_gtk_ensure()) {
        GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
        gtk_clipboard_set_text(cb, (const gchar *)utf8_ptr, (gint)utf8_len);
        gtk_clipboard_store(cb);
        spatter_lnx_gtk_pump();
        return 1u;
    }
    return 0u;
}

uint64_t spatter_clipboard_read_png_len(void) {
    spatter_clipboard_free();
    uint8_t *out = NULL;
    size_t out_len = 0;
    if (spatter_lnx_is_wayland() && spatter_lnx_has_cmd("wl-paste")) {
        char *argv[] = { "wl-paste", "--type", "image/png", NULL };
        if (spatter_lnx_run_argv(argv, NULL, 0, &out, &out_len) == 0 && out && out_len > 8) {
            g_clip_buf = out;
            g_clip_len = (uint64_t)out_len;
            return g_clip_len;
        }
        free(out);
        out = NULL;
        out_len = 0;
    }
    if (spatter_lnx_has_x11() && spatter_lnx_has_cmd("xclip")) {
        char *argv[] = { "xclip", "-selection", "clipboard", "-t", "image/png", "-o", NULL };
        if (spatter_lnx_run_argv(argv, NULL, 0, &out, &out_len) == 0 && out && out_len > 8) {
            g_clip_buf = out;
            g_clip_len = (uint64_t)out_len;
            return g_clip_len;
        }
        free(out);
    }
    return 0u;
}

uint64_t spatter_clipboard_read_png_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_clip_buf || !out_ptr || out_len < g_clip_len) return 0u;
    memcpy(out_ptr, g_clip_buf, (size_t)g_clip_len);
    return g_clip_len;
}

void spatter_clipboard_free(void) {
    free(g_clip_buf);
    g_clip_buf = NULL;
    g_clip_len = 0;
}

// ---- Single-Instance flock() ----

static int g_lock_fd = -1;

uint32_t spatter_single_instance_acquire(void) {
    if (g_lock_fd >= 0) return 1u;
    char dir[PATH_MAX];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0] != '\0') {
        snprintf(dir, sizeof(dir), "%s/spattershot.lock", rt);
    } else if (spatter_lnx_cache_dir(dir, sizeof(dir))) {
        size_t len = strlen(dir);
        snprintf(dir + len, sizeof(dir) - len, "/instance.lock");
    } else {
        return 1u;
    }
    int fd = open(dir, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return 1u;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return 0u;
    }
    g_lock_fd = fd;
    return 1u;
}

void spatter_single_instance_release(void) {
    if (g_lock_fd >= 0) {
        flock(g_lock_fd, LOCK_UN);
        close(g_lock_fd);
        g_lock_fd = -1;
    }
}

// ---- File Open & Native Picker ----

static char *g_picked_path = NULL;
static uint64_t g_picked_len = 0;

void spatter_install_open_file_handler(void) {}
uint64_t spatter_poll_opened_file_len(void) { return 0u; }
uint64_t spatter_poll_opened_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    (void)out_ptr; (void)out_len;
    return 0u;
}
void spatter_poll_opened_file_free(void) {}

uint64_t spatter_pick_image_file_len(void) {
    spatter_pick_image_file_free();
    uint8_t *out = NULL;
    size_t out_len = 0;
    if (spatter_lnx_has_cmd("zenity")) {
        char *argv[] = {
            "zenity", "--file-selection", "--title=Open Image",
            "--file-filter=Images | *.png *.jpg *.jpeg *.webp *.tif *.tiff *.bmp",
            NULL
        };
        if (spatter_lnx_run_argv_cap(argv, NULL, 0, &out, &out_len, PATH_MAX + 16) == 0 && out && out_len > 0) {
            while (out_len > 0 && (out[out_len - 1] == '\n' || out[out_len - 1] == '\r')) out[--out_len] = '\0';
            if (out_len > 0) {
                g_picked_path = (char *)out;
                g_picked_len = (uint64_t)out_len;
                return g_picked_len;
            }
        }
        free(out);
        return 0u;
    }
    if (spatter_lnx_has_cmd("kdialog")) {
        char *argv[] = { "kdialog", "--getopenfilename", ".", "*.png *.jpg *.jpeg *.webp *.tif *.tiff", NULL };
        if (spatter_lnx_run_argv_cap(argv, NULL, 0, &out, &out_len, PATH_MAX + 16) == 0 && out && out_len > 0) {
            while (out_len > 0 && (out[out_len - 1] == '\n' || out[out_len - 1] == '\r')) out[--out_len] = '\0';
            if (out_len > 0) {
                g_picked_path = (char *)out;
                g_picked_len = (uint64_t)out_len;
                return g_picked_len;
            }
        }
        free(out);
        return 0u;
    }
    if (spatter_lnx_gtk_ensure()) {
        GtkWidget *dlg = gtk_file_chooser_dialog_new(
            "Open Image", NULL, GTK_FILE_CHOOSER_ACTION_OPEN,
            "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL
        );
        GtkFileFilter *flt = gtk_file_filter_new();
        gtk_file_filter_set_name(flt, "Images");
        gtk_file_filter_add_pixbuf_formats(flt);
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), flt);
        if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            char *fname = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
            if (fname && fname[0] != '\0') {
                g_picked_path = spatter_lnx_strdup(fname);
                g_picked_len = g_picked_path ? (uint64_t)strlen(g_picked_path) : 0u;
            }
            g_free(fname);
        }
        gtk_widget_destroy(dlg);
        spatter_lnx_gtk_pump();
        return g_picked_len;
    }
    return 0u;
}

uint64_t spatter_pick_image_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    if (!g_picked_path || !out_ptr || out_len < g_picked_len) return 0u;
    memcpy(out_ptr, g_picked_path, (size_t)g_picked_len);
    return g_picked_len;
}

void spatter_pick_image_file_free(void) {
    free(g_picked_path);
    g_picked_path = NULL;
    g_picked_len = 0;
}

// ---- XDG Autostart (~/.config/autostart/spattershot.desktop) ----

static bool autostart_path(char *out, size_t out_sz) {
    const char *cfg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n = 0;
    if (cfg && cfg[0] != '\0') {
        n = snprintf(out, out_sz, "%s/autostart/spattershot.desktop", cfg);
    } else if (home && home[0] != '\0') {
        n = snprintf(out, out_sz, "%s/.config/autostart/spattershot.desktop", home);
    } else {
        return false;
    }
    return (n > 0 && (size_t)n < out_sz);
}

uint32_t spatter_get_launch_at_login(void) {
    char p[PATH_MAX];
    if (!autostart_path(p, sizeof(p))) return 0u;
    return access(p, F_OK) == 0 ? 1u : 0u;
}

uint32_t spatter_set_launch_at_login(uint32_t enabled) {
    char p[PATH_MAX];
    if (!autostart_path(p, sizeof(p))) return 0u;
    if (!enabled) {
        unlink(p);
        return 1u;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", p);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        mkdir(dir, 0755);
    }
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0) strcpy(exe, "spattershot");
    else exe[n] = '\0';

    FILE *f = fopen(p, "w");
    if (!f) return 0u;
    fprintf(f,
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=SpatterShot\n"
        "Comment=0-Network GPU auto-redact screenshot studio\n"
        "Exec=%s\n"
        "Icon=spattershot\n"
        "Terminal=false\n"
        "Categories=Graphics;Utility;\n"
        "X-GNOME-Autostart-enabled=true\n",
        exe
    );
    fclose(f);
    return 1u;
}

void spatter_set_cursor_hidden(uint32_t hidden) { (void)hidden; }

uint64_t spatter_format_local_timestamp(uint8_t *out_ptr, uint64_t out_len) {
    if (!out_ptr || out_len < 20u) return 0u;
    time_t now = time(NULL);
    struct tm tmv;
    if (!localtime_r(&now, &tmv)) return 0u;
    int written = snprintf(
        (char *)out_ptr, (size_t)out_len,
        "%04d-%02d-%02d_%02d-%02d-%02d",
        tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
        tmv.tm_hour, tmv.tm_min, tmv.tm_sec
    );
    return (written > 0 && (uint64_t)written < out_len) ? (uint64_t)written : 0u;
}
