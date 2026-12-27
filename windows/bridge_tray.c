#include "windows_bridge_internal.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WM_SPATTER_TRAY (WM_USER + 101)
#define SPATTER_TRAY_ID 1u

static HANDLE g_single_mutex = NULL;

static SRWLOCK g_tray_lock = SRWLOCK_INIT;
static HWND g_tray_hwnd = NULL;
static NOTIFYICONDATAW g_nid;
static bool g_tray_added = false;
static int32_t g_tray_queue[64];
static uint32_t g_tray_head = 0;
static uint32_t g_tray_tail = 0;

static uint8_t *g_clip_buf = NULL;
static uint64_t g_clip_len = 0;

static char *g_opened_file = NULL;
static uint64_t g_opened_file_len = 0;

static char *g_picked_file = NULL;
static uint64_t g_picked_file_len = 0;

static void tray_push(int32_t code) {
    AcquireSRWLockExclusive(&g_tray_lock);
    uint32_t next = (g_tray_tail + 1u) % 64u;
    if (next != g_tray_head) {
        g_tray_queue[g_tray_tail] = code;
        g_tray_tail = next;
    }
    ReleaseSRWLockExclusive(&g_tray_lock);
}

static void show_tray_context_menu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_CAPTURE_AREA, L"Capture Area");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_CAPTURE_WINDOW, L"Capture Window");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_CAPTURE_FULLSCREEN, L"Capture Fullscreen");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_CAPTURE_PREV_AREA, L"Capture Previous Area");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_SCROLL_CAPTURE, L"Scrolling Capture");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_TIMER_3S_AREA, L"Timer 3s (Area)");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_TIMER_5S_AREA, L"Timer 5s (Area)");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_TIMER_3S_FULLSCREEN, L"Timer 3s (Fullscreen)");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_OPEN_CLIPBOARD, L"Open from Clipboard");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_OPEN_FILE, L"Open Image File...");
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_SHOW_EDITOR, L"Show Editor");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, SPATTER_TRAY_QUIT, L"Quit SpatterShot");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(menu);
    if (cmd != 0) {
        tray_push((int32_t)cmd);
    }
}

static UINT g_wm_taskbar_created = 0;
static HICON g_tray_icon = NULL;

static HICON create_spatter_tray_icon(void) {
    const int S = 32;
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = S;
    bmi.bmiHeader.biHeight = -S;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC hdc = GetDC(NULL);
    HBITMAP color_bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    HBITMAP mask_bmp = CreateBitmap(S, S, 1, 1, NULL);
    ReleaseDC(NULL, hdc);
    if (!color_bmp || !bits || !mask_bmp) {
        if (color_bmp) DeleteObject(color_bmp);
        if (mask_bmp) DeleteObject(mask_bmp);
        return LoadIconW(NULL, IDI_APPLICATION);
    }

    uint8_t *px = (uint8_t *)bits;
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            double dx = (double)x + 0.5 - 16.0;
            double dy = (double)y + 0.5 - 16.0;
            double dist = dx * dx + dy * dy;
            uint8_t *p = px + ((size_t)y * (size_t)S + (size_t)x) * 4u;
            if (dist <= 13.0 * 13.0) {
                // Dark slate squircle/circle with crimson droplet accent
                bool dot = (dx * dx + (dy - 1.0) * (dy - 1.0)) <= 5.5 * 5.5;
                if (dot) {
                    p[0] = 68; p[1] = 68; p[2] = 239; p[3] = 255; // BGRA crimson
                } else {
                    p[0] = 36; p[1] = 24; p[2] = 20; p[3] = 255;  // BGRA dark slate
                }
            } else if (dist <= 14.5 * 14.5) {
                p[0] = 100; p[1] = 100; p[2] = 239; p[3] = 220;
            } else {
                p[0] = p[1] = p[2] = p[3] = 0;
            }
        }
    }

    ICONINFO ii;
    ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmMask = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color_bmp);
    DeleteObject(mask_bmp);
    return icon ? icon : LoadIconW(NULL, IDI_APPLICATION);
}

static LRESULT CALLBACK tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_SPATTER_TRAY) {
        if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            show_tray_context_menu(hwnd);
        } else if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
            tray_push((int32_t)SPATTER_TRAY_SHOW_EDITOR);
        }
        return 0;
    }
    if (msg == (WM_USER + 102)) {
        tray_push((int32_t)SPATTER_TRAY_SHOW_EDITOR);
        return 0;
    }
    if (g_wm_taskbar_created != 0 && msg == g_wm_taskbar_created) {
        g_tray_added = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int32_t spatter_tray_init(void) {
    if (g_tray_hwnd) return 1;
    g_wm_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = tray_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"SpatterShotTrayClass";
    RegisterClassW(&wc);

    // Hidden top-level window (NOT HWND_MESSAGE) so we receive TaskbarCreated broadcasts.
    HWND hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW, wc.lpszClassName, L"SpatterShot Tray",
        WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL
    );
    if (!hwnd) return -1;

    g_tray_icon = create_spatter_tray_icon();

    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = SPATTER_TRAY_ID;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_SPATTER_TRAY;
    g_nid.hIcon = g_tray_icon;
    wcsncpy_s(g_nid.szTip, ARRAYSIZE(g_nid.szTip), L"SpatterShot", _TRUNCATE);

    g_tray_hwnd = hwnd;
    g_tray_added = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
    return g_tray_added ? 1 : -1;
}

int32_t spatter_tray_poll_fd(void) {
    if (g_tray_hwnd) {
        MSG msg;
        while (PeekMessageW(&msg, g_tray_hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    AcquireSRWLockExclusive(&g_tray_lock);
    int32_t code = 0;
    if (g_tray_head != g_tray_tail) {
        code = g_tray_queue[g_tray_head];
        g_tray_head = (g_tray_head + 1u) % 64u;
    }
    ReleaseSRWLockExclusive(&g_tray_lock);
    return code;
}

void spatter_tray_destroy(void) {
    if (g_tray_added) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_tray_added = false;
    }
    if (g_tray_hwnd) {
        DestroyWindow(g_tray_hwnd);
        g_tray_hwnd = NULL;
    }
    if (g_tray_icon) {
        DestroyIcon(g_tray_icon);
        g_tray_icon = NULL;
    }
}

static void mark_clipboard_transient(void) {
    UINT fmt_hist = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    UINT fmt_cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    UINT fmt_excl = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");

    UINT fmts[3] = {fmt_hist, fmt_cloud, fmt_excl};
    for (int i = 0; i < 3; ++i) {
        if (!fmts[i]) continue;
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (!hg) continue;
        DWORD *val = (DWORD *)GlobalLock(hg);
        if (val) {
            *val = 0;
            GlobalUnlock(hg);
            SetClipboardData(fmts[i], hg);
        } else {
            GlobalFree(hg);
        }
    }
}

static void try_write_cf_dib_from_png(const uint8_t *png_ptr, uint64_t png_len) {
    if (!png_ptr || png_len == 0) return;
    if (spatter_decode_begin(png_ptr, png_len) == 0) {
        spatter_decode_free();
        return;
    }
    uint64_t w = spatter_decode_w();
    uint64_t h = spatter_decode_h();
    if (w == 0 || h == 0 || w > 16384u || h > 16384u) {
        spatter_decode_free();
        return;
    }
    uint64_t rgba_len = w * h * 4u;
    uint8_t *rgba = (uint8_t *)malloc((size_t)rgba_len);
    if (!rgba) {
        spatter_decode_free();
        return;
    }
    if (spatter_decode_copy(rgba, rgba_len) == rgba_len) {
        SIZE_T dib_bytes = sizeof(BITMAPINFOHEADER) + (SIZE_T)(w * h * 4u);
        HGLOBAL h_dib = GlobalAlloc(GMEM_MOVEABLE, dib_bytes);
        if (h_dib) {
            uint8_t *dst = (uint8_t *)GlobalLock(h_dib);
            if (dst) {
                BITMAPINFOHEADER bih;
                ZeroMemory(&bih, sizeof(bih));
                bih.biSize = sizeof(BITMAPINFOHEADER);
                bih.biWidth = (LONG)w;
                bih.biHeight = (LONG)h; // bottom-up for maximum CF_DIB compatibility
                bih.biPlanes = 1;
                bih.biBitCount = 32;
                bih.biCompression = BI_RGB;
                memcpy(dst, &bih, sizeof(bih));

                uint8_t *px = dst + sizeof(bih);
                for (uint64_t y = 0; y < h; ++y) {
                    const uint8_t *src_row = rgba + ((h - 1u - y) * w * 4u);
                    uint8_t *dst_row = px + (y * w * 4u);
                    for (uint64_t x = 0; x < w; ++x) {
                        dst_row[x * 4u + 0] = src_row[x * 4u + 2]; // B
                        dst_row[x * 4u + 1] = src_row[x * 4u + 1]; // G
                        dst_row[x * 4u + 2] = src_row[x * 4u + 0]; // R
                        dst_row[x * 4u + 3] = src_row[x * 4u + 3]; // A
                    }
                }
                GlobalUnlock(h_dib);
                if (!SetClipboardData(CF_DIB, h_dib)) {
                    GlobalFree(h_dib);
                }
            } else {
                GlobalFree(h_dib);
            }
        }
    }
    free(rgba);
    spatter_decode_free();
}

uint64_t spatter_clipboard_write_png_ex(const uint8_t *png_ptr, uint64_t png_len, uint32_t transient) {
    if (!png_ptr || png_len == 0) return 0;
    UINT fmt_png = RegisterClipboardFormatW(L"PNG");
    if (!fmt_png) return 0;
    if (!OpenClipboard(NULL)) return 0;
    EmptyClipboard();

    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)png_len);
    if (!hg) {
        CloseClipboard();
        return 0;
    }
    void *dst = GlobalLock(hg);
    if (!dst) {
        GlobalFree(hg);
        CloseClipboard();
        return 0;
    }
    memcpy(dst, png_ptr, (size_t)png_len);
    GlobalUnlock(hg);

    HANDLE ok = SetClipboardData(fmt_png, hg);
    if (!ok) {
        GlobalFree(hg);
        CloseClipboard();
        return 0;
    }
    // Also provide CF_DIB for apps that do not read the registered "PNG" format.
    try_write_cf_dib_from_png(png_ptr, png_len);
    if (transient) {
        mark_clipboard_transient();
    }
    CloseClipboard();
    return 1u;
}

uint64_t spatter_clipboard_write_png(const uint8_t *png_ptr, uint64_t png_len) {
    return spatter_clipboard_write_png_ex(png_ptr, png_len, 0u);
}

uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient) {
    if (!utf8_ptr || utf8_len == 0) return 0;
    wchar_t *wtext = spatter_utf8_to_wide(utf8_ptr, utf8_len);
    if (!wtext) return 0;
    size_t bytes = (wcslen(wtext) + 1) * sizeof(wchar_t);

    if (!OpenClipboard(NULL)) {
        free(wtext);
        return 0;
    }
    EmptyClipboard();
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hg) {
        CloseClipboard();
        free(wtext);
        return 0;
    }
    void *dst = GlobalLock(hg);
    if (!dst) {
        GlobalFree(hg);
        CloseClipboard();
        free(wtext);
        return 0;
    }
    memcpy(dst, wtext, bytes);
    GlobalUnlock(hg);
    free(wtext);

    if (!SetClipboardData(CF_UNICODETEXT, hg)) {
        GlobalFree(hg);
        CloseClipboard();
        return 0;
    }
    if (transient) {
        mark_clipboard_transient();
    }
    CloseClipboard();
    return 1u;
}

uint64_t spatter_clipboard_read_png_len(void) {
    spatter_clipboard_free();
    UINT fmt_png = RegisterClipboardFormatW(L"PNG");
    if (!fmt_png || !IsClipboardFormatAvailable(fmt_png)) return 0;
    if (!OpenClipboard(NULL)) return 0;

    HANDLE h = GetClipboardData(fmt_png);
    uint64_t len = 0;
    if (h) {
        SIZE_T sz = GlobalSize(h);
        const void *src = GlobalLock(h);
        if (src && sz > 0) {
            uint8_t *buf = (uint8_t *)malloc((size_t)sz);
            if (buf) {
                memcpy(buf, src, (size_t)sz);
                AcquireSRWLockExclusive(&g_win_buf_lock);
                g_clip_buf = buf;
                g_clip_len = (uint64_t)sz;
                ReleaseSRWLockExclusive(&g_win_buf_lock);
                len = (uint64_t)sz;
            }
        }
        if (src) GlobalUnlock(h);
    }
    CloseClipboard();
    return len;
}

uint64_t spatter_clipboard_read_png_copy(uint8_t *out_ptr, uint64_t out_len) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t copied = 0;
    if (out_ptr && g_clip_buf && out_len >= g_clip_len) {
        memcpy(out_ptr, g_clip_buf, (size_t)g_clip_len);
        copied = g_clip_len;
    }
    ReleaseSRWLockShared(&g_win_buf_lock);
    return copied;
}

void spatter_clipboard_free(void) {
    AcquireSRWLockExclusive(&g_win_buf_lock);
    if (g_clip_buf) {
        free(g_clip_buf);
        g_clip_buf = NULL;
    }
    g_clip_len = 0;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
}

#define WM_SPATTER_ACTIVATE (WM_USER + 102)

static void enable_dpi_awareness_once(void) {
    static bool s_done = false;
    if (s_done) return;
    s_done = true;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    typedef BOOL (WINAPI *SetCtxFn)(HANDLE);
    SetCtxFn fn = (SetCtxFn)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (fn) {
        // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
        fn((HANDLE)(intptr_t)-4);
    } else {
        SetProcessDPIAware();
    }
}

static void hide_console_if_needed(void) {
    char dbg[8];
    DWORD n = GetEnvironmentVariableA("SPATTERSHOT_DEBUG_CONSOLE", dbg, (DWORD)sizeof(dbg));
    if (n > 0 && dbg[0] == '1') return;
    HWND con = GetConsoleWindow();
    if (con) {
        ShowWindow(con, SW_HIDE);
        FreeConsole();
    }
}

uint32_t spatter_single_instance_acquire(void) {
    enable_dpi_awareness_once();
    hide_console_if_needed();
    if (g_single_mutex) return 1u;
    HANDLE m = CreateMutexW(NULL, TRUE, L"Local\\SpatterShotSingleInstance");
    if (!m) return 0u;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"SpatterShotTrayClass", NULL);
        if (existing) {
            PostMessageW(existing, WM_SPATTER_ACTIVATE, 0, 0);
        }
        CloseHandle(m);
        return 0u;
    }
    g_single_mutex = m;
    return 1u;
}

void spatter_single_instance_release(void) {
    if (g_single_mutex) {
        ReleaseMutex(g_single_mutex);
        CloseHandle(g_single_mutex);
        g_single_mutex = NULL;
    }
}

void spatter_install_open_file_handler(void) {
    // Capture first command-line argument if it points to an existing file (supports spaces and Unicode).
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    if (argc >= 2 && argv[1][0] != L'-') {
        DWORD attrs = GetFileAttributesW(argv[1]);
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            uint64_t len = 0;
            char *utf8 = spatter_wide_to_utf8(argv[1], &len);
            if (utf8) {
                AcquireSRWLockExclusive(&g_win_buf_lock);
                free(g_opened_file);
                g_opened_file = utf8;
                g_opened_file_len = len;
                ReleaseSRWLockExclusive(&g_win_buf_lock);
            }
        }
    }
    LocalFree(argv);
}

uint64_t spatter_poll_opened_file_len(void) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t len = g_opened_file_len;
    ReleaseSRWLockShared(&g_win_buf_lock);
    return len;
}

uint64_t spatter_poll_opened_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t copied = 0;
    if (out_ptr && g_opened_file && out_len >= g_opened_file_len) {
        memcpy(out_ptr, g_opened_file, (size_t)g_opened_file_len);
        copied = g_opened_file_len;
    }
    ReleaseSRWLockShared(&g_win_buf_lock);
    return copied;
}

void spatter_poll_opened_file_free(void) {
    AcquireSRWLockExclusive(&g_win_buf_lock);
    free(g_opened_file);
    g_opened_file = NULL;
    g_opened_file_len = 0;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
}

uint64_t spatter_pick_image_file_len(void) {
    spatter_pick_image_file_free();
    wchar_t path_buf[4096];
    ZeroMemory(path_buf, sizeof(path_buf));

    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = L"Images (*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.tif;*.tiff)\0*.png;*.jpg;*.jpeg;*.webp;*.bmp;*.tif;*.tiff\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = path_buf;
    ofn.nMaxFile = ARRAYSIZE(path_buf);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;

    if (!GetOpenFileNameW(&ofn)) return 0;

    uint64_t len = 0;
    char *utf8 = spatter_wide_to_utf8(path_buf, &len);
    if (!utf8) return 0;
    AcquireSRWLockExclusive(&g_win_buf_lock);
    g_picked_file = utf8;
    g_picked_file_len = len;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
    return len;
}

uint64_t spatter_pick_image_file_copy(uint8_t *out_ptr, uint64_t out_len) {
    AcquireSRWLockShared(&g_win_buf_lock);
    uint64_t copied = 0;
    if (out_ptr && g_picked_file && out_len >= g_picked_file_len) {
        memcpy(out_ptr, g_picked_file, (size_t)g_picked_file_len);
        copied = g_picked_file_len;
    }
    ReleaseSRWLockShared(&g_win_buf_lock);
    return copied;
}

void spatter_pick_image_file_free(void) {
    AcquireSRWLockExclusive(&g_win_buf_lock);
    free(g_picked_file);
    g_picked_file = NULL;
    g_picked_file_len = 0;
    ReleaseSRWLockExclusive(&g_win_buf_lock);
}

static const wchar_t *kRunKeyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t *kRunValueName = L"SpatterShot";

uint32_t spatter_get_launch_at_login(void) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return 0u;
    }
    DWORD type = 0;
    DWORD sz = 0;
    LONG rc = RegQueryValueExW(key, kRunValueName, NULL, &type, NULL, &sz);
    RegCloseKey(key);
    return (rc == ERROR_SUCCESS && type == REG_SZ && sz > sizeof(wchar_t)) ? 1u : 0u;
}

uint32_t spatter_set_launch_at_login(uint32_t enabled) {
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) != ERROR_SUCCESS) {
        return 0u;
    }
    LONG rc;
    if (enabled) {
        wchar_t exe_path[4096];
        DWORD n = GetModuleFileNameW(NULL, exe_path, ARRAYSIZE(exe_path));
        if (n == 0 || n >= ARRAYSIZE(exe_path)) {
            RegCloseKey(key);
            return 0u;
        }
        wchar_t quoted[4100];
        _snwprintf_s(quoted, ARRAYSIZE(quoted), _TRUNCATE, L"\"%s\"", exe_path);
        DWORD bytes = (DWORD)((wcslen(quoted) + 1) * sizeof(wchar_t));
        rc = RegSetValueExW(key, kRunValueName, 0, REG_SZ, (const BYTE *)quoted, bytes);
    } else {
        rc = RegDeleteValueW(key, kRunValueName);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 1u : 0u;
}

void spatter_relaunch_self(void) {
    wchar_t exe_path[4096];
    DWORD n = GetModuleFileNameW(NULL, exe_path, ARRAYSIZE(exe_path));
    if (n == 0 || n >= ARRAYSIZE(exe_path)) return;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    ZeroMemory(&pi, sizeof(pi));
    si.cb = sizeof(si);
    if (CreateProcessW(exe_path, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        ExitProcess(0);
    }
}

void spatter_hud_toast_show(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t duration_ms) {
    (void)duration_ms;
    if (!utf8_ptr || utf8_len == 0) return;
    if (g_tray_added) {
        wchar_t *msg = spatter_utf8_to_wide(utf8_ptr, utf8_len);
        if (msg) {
            g_nid.uFlags = NIF_INFO;
            wcsncpy_s(g_nid.szInfoTitle, ARRAYSIZE(g_nid.szInfoTitle), L"SpatterShot", _TRUNCATE);
            wcsncpy_s(g_nid.szInfo, ARRAYSIZE(g_nid.szInfo), msg, _TRUNCATE);
            g_nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
            Shell_NotifyIconW(NIM_MODIFY, &g_nid);
            free(msg);
        }
    }
}

uint64_t spatter_format_local_timestamp(uint8_t *out_ptr, uint64_t out_len) {
    if (!out_ptr || out_len < 19u) return 0;
    time_t now = time(NULL);
    struct tm tmv;
    if (localtime_s(&tmv, &now) != 0) return 0;
    int written = snprintf(
        (char *)out_ptr, (size_t)out_len,
        "%04d-%02d-%02d_%02d-%02d-%02d",
        tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
        tmv.tm_hour, tmv.tm_min, tmv.tm_sec
    );
    return (written > 0 && (uint64_t)written < out_len) ? (uint64_t)written : 0;
}
