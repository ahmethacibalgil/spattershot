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
static HWND g_toast_hwnd = NULL;
static bool g_toast_class_reg = false;
static wchar_t g_toast_text[256];
static ULONGLONG g_toast_hide_tick = 0;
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
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (cmd != 0) {
        tray_push((int32_t)cmd);
    }
}

static UINT g_wm_taskbar_created = 0;
static HICON g_tray_icon = NULL;
static HICON g_app_icon_big = NULL;
static HICON g_app_icon_small = NULL;
static bool g_main_icon_applied = false;

static bool resolve_app_icon_path(wchar_t *out_path, size_t out_cap) {
    wchar_t exe_dir[4096];
    DWORD n = GetModuleFileNameW(NULL, exe_dir, ARRAYSIZE(exe_dir));
    if (n == 0 || n >= ARRAYSIZE(exe_dir)) return false;
    wchar_t *last_sep = wcsrchr(exe_dir, L'\\');
    if (!last_sep) last_sep = wcsrchr(exe_dir, L'/');
    if (!last_sep) return false;
    *last_sep = L'\0';

    const wchar_t *rels[4] = {
        L"assets\\AppIcon.ico",
        L"AppIcon.ico",
        L"..\\assets\\AppIcon.ico",
        L"..\\..\\assets\\AppIcon.ico",
    };
    for (int i = 0; i < 4; ++i) {
        if (_snwprintf_s(out_path, out_cap, _TRUNCATE, L"%s\\%s", exe_dir, rels[i]) > 0) {
            DWORD attrs = GetFileAttributesW(out_path);
            if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                return true;
            }
        }
    }
    return false;
}

static HICON create_spatter_fallback_icon(void) {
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
                bool dot = (dx * dx + (dy - 1.0) * (dy - 1.0)) <= 5.5 * 5.5;
                if (dot) {
                    p[0] = 68; p[1] = 68; p[2] = 239; p[3] = 255;
                } else {
                    p[0] = 36; p[1] = 24; p[2] = 20; p[3] = 255;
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

static void ensure_app_icons_loaded(void) {
    if (g_tray_icon && g_app_icon_big && g_app_icon_small) return;
    HINSTANCE inst = GetModuleHandleW(NULL);
    int cx_sm = GetSystemMetrics(SM_CXSMICON);
    int cy_sm = GetSystemMetrics(SM_CYSMICON);
    int cx_lg = GetSystemMetrics(SM_CXICON);
    int cy_lg = GetSystemMetrics(SM_CYICON);

    // 1. Prefer embedded Win32 icon resource #1 (written by Set-PeIconResource / spattershot.rc)
    if (!g_app_icon_big) {
        g_app_icon_big = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, cx_lg, cy_lg, LR_DEFAULTCOLOR);
    }
    if (!g_app_icon_small) {
        g_app_icon_small = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, cx_sm, cy_sm, LR_DEFAULTCOLOR);
    }

    // 2. Otherwise load from assets\AppIcon.ico next to the executable
    if (!g_app_icon_big || !g_app_icon_small) {
        wchar_t ico_path[4096];
        if (resolve_app_icon_path(ico_path, ARRAYSIZE(ico_path))) {
            if (!g_app_icon_big) {
                g_app_icon_big = (HICON)LoadImageW(NULL, ico_path, IMAGE_ICON, cx_lg, cy_lg, LR_LOADFROMFILE);
            }
            if (!g_app_icon_small) {
                g_app_icon_small = (HICON)LoadImageW(NULL, ico_path, IMAGE_ICON, cx_sm, cy_sm, LR_LOADFROMFILE);
            }
        }
    }

    // 3. Final procedural fallback (never blank or generic Windows app icon)
    if (!g_app_icon_small) g_app_icon_small = create_spatter_fallback_icon();
    if (!g_app_icon_big) g_app_icon_big = CopyIcon(g_app_icon_small);
    if (!g_tray_icon) g_tray_icon = CopyIcon(g_app_icon_small);
}

typedef struct {
    DWORD pid;
    bool applied_any;
} IconEnumCtx;

static BOOL CALLBACK apply_icon_enum_proc(HWND hwnd, LPARAM lp) {
    IconEnumCtx *ctx = (IconEnumCtx *)lp;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid != ctx->pid) return TRUE;
    if (hwnd == g_tray_hwnd) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    wchar_t title[64];
    title[0] = L'\0';
    GetWindowTextW(hwnd, title, ARRAYSIZE(title));
    if (title[0] != L'\0') {
        if (g_app_icon_big) SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_app_icon_big);
        if (g_app_icon_small) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_app_icon_small);
        ctx->applied_any = true;
    }
    return TRUE;
}

static void try_apply_main_window_icon(void) {
    if (g_main_icon_applied) return;
    ensure_app_icons_loaded();
    IconEnumCtx ctx;
    ctx.pid = GetCurrentProcessId();
    ctx.applied_any = false;
    EnumWindows(apply_icon_enum_proc, (LPARAM)&ctx);
    if (ctx.applied_any) {
        g_main_icon_applied = true;
    }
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

static void hide_console_if_needed(void);

int32_t spatter_tray_init(void) {
    hide_console_if_needed();
    if (g_tray_hwnd) return -1;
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

    ensure_app_icons_loaded();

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
    try_apply_main_window_icon();
    // Return -1 so main.blood never calls watch_fd(1, ...) on stdout; tray_poll() runs every tick.
    return -1;
}

int32_t spatter_tray_poll_fd(void) {
    if (!g_main_icon_applied) {
        try_apply_main_window_icon();
    }
    if (g_toast_hwnd) {
        MSG tmsg;
        while (PeekMessageW(&tmsg, g_toast_hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&tmsg);
            DispatchMessageW(&tmsg);
        }
        if (g_toast_hide_tick != 0 && GetTickCount64() >= g_toast_hide_tick) {
            ShowWindow(g_toast_hwnd, SW_HIDE);
            g_toast_hide_tick = 0;
        }
    }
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
    if (g_app_icon_small) {
        DestroyIcon(g_app_icon_small);
        g_app_icon_small = NULL;
    }
    if (g_app_icon_big) {
        DestroyIcon(g_app_icon_big);
        g_app_icon_big = NULL;
    }
    g_main_icon_applied = false;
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
            if (!SetClipboardData(fmts[i], hg)) {
                GlobalFree(hg);
            }
        } else {
            GlobalFree(hg);
        }
    }
}

static HGLOBAL build_cf_dibv5_from_rgba(const uint8_t *rgba, uint64_t w, uint64_t h) {
    if (!rgba || w == 0 || h == 0 || w > 16384u || h > 16384u) return NULL;
    uint64_t px_bytes = w * h * 4u;
    if (px_bytes > 0x3FFFFFFFull) return NULL;
    SIZE_T hdr_sz = sizeof(BITMAPV5HEADER);
    SIZE_T px_sz = (SIZE_T)px_bytes;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, hdr_sz + px_sz);
    if (!hg) return NULL;
    uint8_t *dst = (uint8_t *)GlobalLock(hg);
    if (!dst) {
        GlobalFree(hg);
        return NULL;
    }
    BITMAPV5HEADER b5;
    ZeroMemory(&b5, sizeof(b5));
    b5.bV5Size = (DWORD)sizeof(BITMAPV5HEADER);
    b5.bV5Width = (LONG)w;
    b5.bV5Height = (LONG)h; // bottom-up for broadest Office/WPF/Electron compatibility
    b5.bV5Planes = 1;
    b5.bV5BitCount = 32;
    b5.bV5Compression = BI_BITFIELDS;
    b5.bV5SizeImage = (DWORD)px_sz;
    b5.bV5RedMask   = 0x00FF0000u;
    b5.bV5GreenMask = 0x0000FF00u;
    b5.bV5BlueMask  = 0x000000FFu;
    b5.bV5AlphaMask = 0xFF000000u;
    b5.bV5CSType = LCS_sRGB;
    b5.bV5Intent = LCS_GM_IMAGES;
    memcpy(dst, &b5, hdr_sz);

    uint8_t *px = dst + hdr_sz;
    for (uint64_t y = 0; y < h; ++y) {
        const uint8_t *src_row = rgba + ((h - 1u - y) * w * 4u);
        uint8_t *dst_row = px + (y * w * 4u);
        for (uint64_t x = 0; x < w; ++x) {
            uint32_t r = src_row[x * 4u + 0];
            uint32_t g = src_row[x * 4u + 1];
            uint32_t b = src_row[x * 4u + 2];
            uint32_t a = src_row[x * 4u + 3];
            // Premultiplied BGRA
            dst_row[x * 4u + 0] = (uint8_t)((b * a + 127u) / 255u);
            dst_row[x * 4u + 1] = (uint8_t)((g * a + 127u) / 255u);
            dst_row[x * 4u + 2] = (uint8_t)((r * a + 127u) / 255u);
            dst_row[x * 4u + 3] = (uint8_t)a;
        }
    }
    GlobalUnlock(hg);
    return hg;
}

static HGLOBAL build_cf_dib24_from_rgba(const uint8_t *rgba, uint64_t w, uint64_t h) {
    if (!rgba || w == 0 || h == 0 || w > 16384u || h > 16384u) return NULL;
    uint64_t row_bytes64 = (w * 3u + 3u) & ~3ull;
    uint64_t px_bytes = row_bytes64 * h;
    if (px_bytes > 0x3FFFFFFFull) return NULL;
    SIZE_T row_bytes = (SIZE_T)row_bytes64;
    SIZE_T hdr_sz = sizeof(BITMAPINFOHEADER);
    SIZE_T px_sz = (SIZE_T)px_bytes;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, hdr_sz + px_sz);
    if (!hg) return NULL;
    uint8_t *dst = (uint8_t *)GlobalLock(hg);
    if (!dst) {
        GlobalFree(hg);
        return NULL;
    }
    BITMAPINFOHEADER bih;
    ZeroMemory(&bih, sizeof(bih));
    bih.biSize = (DWORD)sizeof(BITMAPINFOHEADER);
    bih.biWidth = (LONG)w;
    bih.biHeight = (LONG)h; // bottom-up 24-bit BI_RGB for universal app compatibility
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = (DWORD)px_sz;
    memcpy(dst, &bih, hdr_sz);

    uint8_t *px = dst + hdr_sz;
    memset(px, 0, px_sz);
    for (uint64_t y = 0; y < h; ++y) {
        const uint8_t *src_row = rgba + ((h - 1u - y) * w * 4u);
        uint8_t *dst_row = px + (y * row_bytes);
        for (uint64_t x = 0; x < w; ++x) {
            uint32_t r = src_row[x * 4u + 0];
            uint32_t g = src_row[x * 4u + 1];
            uint32_t b = src_row[x * 4u + 2];
            uint32_t a = src_row[x * 4u + 3];
            // Alpha-composite over white for 24-bit opaque DIB
            if (a < 255u) {
                r = (r * a + 255u * (255u - a) + 127u) / 255u;
                g = (g * a + 255u * (255u - a) + 127u) / 255u;
                b = (b * a + 255u * (255u - a) + 127u) / 255u;
            }
            dst_row[x * 3u + 0] = (uint8_t)b;
            dst_row[x * 3u + 1] = (uint8_t)g;
            dst_row[x * 3u + 2] = (uint8_t)r;
        }
    }
    GlobalUnlock(hg);
    return hg;
}

static bool open_clipboard_with_retry(void) {
    HWND owner = g_tray_hwnd ? g_tray_hwnd : GetActiveWindow();
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (OpenClipboard(owner)) return true;
        Sleep(15);
    }
    return false;
}

uint64_t spatter_clipboard_write_png_ex(const uint8_t *png_ptr, uint64_t png_len, uint32_t transient) {
    if (!png_ptr || png_len == 0) return 0;

    // Decode RGBA and prepare all clipboard buffers BEFORE opening the clipboard.
    HGLOBAL h_png = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)png_len);
    if (!h_png) return 0;
    void *png_dst = GlobalLock(h_png);
    if (!png_dst) {
        GlobalFree(h_png);
        return 0;
    }
    memcpy(png_dst, png_ptr, (size_t)png_len);
    GlobalUnlock(h_png);

    HGLOBAL h_dibv5 = NULL;
    HGLOBAL h_dib24 = NULL;
    uint8_t *rgba = NULL;
    uint64_t dw = 0, dh = 0;
    uint64_t rgba_len = spatter_win_decode_png_local(png_ptr, png_len, &rgba, &dw, &dh);
    if (rgba_len > 0 && rgba && dw > 0 && dh > 0 && dw <= 16384u && dh <= 16384u) {
        h_dibv5 = build_cf_dibv5_from_rgba(rgba, dw, dh);
        h_dib24 = build_cf_dib24_from_rgba(rgba, dw, dh);
    }
    free(rgba);

    UINT fmt_png = RegisterClipboardFormatW(L"PNG");
    if (!open_clipboard_with_retry()) {
        GlobalFree(h_png);
        if (h_dibv5) GlobalFree(h_dibv5);
        if (h_dib24) GlobalFree(h_dib24);
        return 0;
    }
    EmptyClipboard();

    bool wrote_any = false;
    if (fmt_png) {
        if (SetClipboardData(fmt_png, h_png)) {
            wrote_any = true;
            h_png = NULL;
        }
    }
    if (h_dibv5) {
        if (SetClipboardData(CF_DIBV5, h_dibv5)) {
            wrote_any = true;
            h_dibv5 = NULL;
        }
    }
    if (h_dib24) {
        if (SetClipboardData(CF_DIB, h_dib24)) {
            wrote_any = true;
            h_dib24 = NULL;
        }
    }

    if (transient && wrote_any) {
        mark_clipboard_transient();
    }
    CloseClipboard();

    if (h_png) GlobalFree(h_png);
    if (h_dibv5) GlobalFree(h_dibv5);
    if (h_dib24) GlobalFree(h_dib24);
    return wrote_any ? 1u : 0u;
}

uint64_t spatter_clipboard_write_png(const uint8_t *png_ptr, uint64_t png_len) {
    return spatter_clipboard_write_png_ex(png_ptr, png_len, 0u);
}

uint64_t spatter_clipboard_write_text_ex(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t transient) {
    if (!utf8_ptr || utf8_len == 0) return 0;
    wchar_t *wtext = spatter_utf8_to_wide(utf8_ptr, utf8_len);
    if (!wtext) return 0;
    size_t bytes = (wcslen(wtext) + 1) * sizeof(wchar_t);

    if (!open_clipboard_with_retry()) {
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

static uint64_t dib_to_rgba_alloc(const uint8_t *dib, SIZE_T sz, uint8_t **out_rgba, uint64_t *out_w, uint64_t *out_h) {
    if (!dib || sz < sizeof(BITMAPINFOHEADER) || !out_rgba || !out_w || !out_h) return 0;
    *out_rgba = NULL;
    *out_w = *out_h = 0;

    const BITMAPINFOHEADER *bih = (const BITMAPINFOHEADER *)dib;
    if (bih->biSize < sizeof(BITMAPINFOHEADER) || bih->biSize > sz) return 0;
    if (bih->biWidth <= 0 || bih->biHeight == 0) return 0;
    bool top_down = bih->biHeight < 0;
    uint64_t w = (uint64_t)bih->biWidth;
    int64_t raw_h = (int64_t)bih->biHeight;
    uint64_t h = (uint64_t)(raw_h < 0 ? -raw_h : raw_h);
    if (w == 0 || h == 0 || w > 16384u || h > 16384u) return 0;
    uint16_t bpp = bih->biBitCount;
    if (bpp != 24u && bpp != 32u) return 0;

    // Account for optional BI_BITFIELDS 3-DWORD color masks after BITMAPINFOHEADER (v1).
    SIZE_T hdr_off = (SIZE_T)bih->biSize;
    if (bih->biCompression == BI_BITFIELDS && bih->biSize == sizeof(BITMAPINFOHEADER)) {
        if (hdr_off + 12u > sz) return 0;
        hdr_off += 12u;
    }
    if (bih->biClrUsed > 0 && bpp <= 8u) return 0;

    uint64_t src_row_bytes = ((w * (uint64_t)bpp + 31u) / 32u) * 4u;
    uint64_t src_total = src_row_bytes * h;
    if (hdr_off + src_total > sz) return 0;

    const uint8_t *src = dib + hdr_off;
    uint64_t out_bytes = w * h * 4u;
    uint8_t *rgba = (uint8_t *)malloc((size_t)out_bytes);
    if (!rgba) return 0;

    bool has_alpha_mask = false;
    if (bpp == 32u && bih->biSize >= sizeof(BITMAPV4HEADER)) {
        const BITMAPV4HEADER *b4 = (const BITMAPV4HEADER *)dib;
        has_alpha_mask = (b4->bV4AlphaMask == 0xFF000000u);
    }

    for (uint64_t y = 0; y < h; ++y) {
        uint64_t sy = top_down ? y : (h - 1u - y);
        const uint8_t *srow = src + sy * src_row_bytes;
        uint8_t *drow = rgba + y * w * 4u;
        for (uint64_t x = 0; x < w; ++x) {
            if (bpp == 32u) {
                uint8_t b = srow[x * 4u + 0];
                uint8_t g = srow[x * 4u + 1];
                uint8_t r = srow[x * 4u + 2];
                uint8_t a = has_alpha_mask ? srow[x * 4u + 3] : 255u;
                drow[x * 4u + 0] = r;
                drow[x * 4u + 1] = g;
                drow[x * 4u + 2] = b;
                drow[x * 4u + 3] = a;
            } else {
                uint8_t b = srow[x * 3u + 0];
                uint8_t g = srow[x * 3u + 1];
                uint8_t r = srow[x * 3u + 2];
                drow[x * 4u + 0] = r;
                drow[x * 4u + 1] = g;
                drow[x * 4u + 2] = b;
                drow[x * 4u + 3] = 255u;
            }
        }
    }

    *out_rgba = rgba;
    *out_w = w;
    *out_h = h;
    return out_bytes;
}

uint64_t spatter_clipboard_read_png_len(void) {
    spatter_clipboard_free();
    UINT fmt_png = RegisterClipboardFormatW(L"PNG");
    bool has_png = (fmt_png != 0) && IsClipboardFormatAvailable(fmt_png);
    bool has_dibv5 = IsClipboardFormatAvailable(CF_DIBV5);
    bool has_dib = IsClipboardFormatAvailable(CF_DIB);
    if (!has_png && !has_dibv5 && !has_dib) return 0;
    if (!open_clipboard_with_retry()) return 0;

    uint64_t len = 0;
    if (has_png) {
        HANDLE h = GetClipboardData(fmt_png);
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
    }

    // Copy DIB bytes out BEFORE closing clipboard, then encode to PNG outside the clipboard lock.
    uint8_t *dib_copy = NULL;
    SIZE_T dib_sz = 0;
    if (len == 0 && (has_dibv5 || has_dib)) {
        UINT dib_fmt = has_dibv5 ? CF_DIBV5 : CF_DIB;
        HANDLE h = GetClipboardData(dib_fmt);
        if (h) {
            SIZE_T sz = GlobalSize(h);
            const void *src = GlobalLock(h);
            if (src && sz >= sizeof(BITMAPINFOHEADER)) {
                dib_copy = (uint8_t *)malloc((size_t)sz);
                if (dib_copy) {
                    memcpy(dib_copy, src, (size_t)sz);
                    dib_sz = sz;
                }
            }
            if (src) GlobalUnlock(h);
        }
    }
    CloseClipboard();

    if (len == 0 && dib_copy && dib_sz > 0) {
        uint8_t *rgba = NULL;
        uint64_t w = 0, h = 0;
        if (dib_to_rgba_alloc(dib_copy, dib_sz, &rgba, &w, &h) > 0 && rgba) {
            uint8_t *png_buf = NULL;
            uint64_t png_len = spatter_win_encode_rgba_to_png_local(rgba, w, h, &png_buf);
            if (png_len > 0 && png_buf) {
                AcquireSRWLockExclusive(&g_win_buf_lock);
                g_clip_buf = png_buf;
                g_clip_len = png_len;
                ReleaseSRWLockExclusive(&g_win_buf_lock);
                len = png_len;
            }
            free(rgba);
        }
        free(dib_copy);
    }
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
    // Release single-instance mutex BEFORE launching child so child does not immediately exit.
    spatter_single_instance_release();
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
    // If CreateProcess failed, re-acquire mutex so current instance stays primary.
    (void)spatter_single_instance_acquire();
}

static LRESULT CALLBACK toast_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER && wp == 1) {
        KillTimer(hwnd, 1);
        ShowWindow(hwnd, SW_HIDE);
        g_toast_hide_tick = 0;
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        bool is_saved = (wcsstr(g_toast_text, L"Saved") != NULL);
        bool is_err = (wcsstr(g_toast_text, L"failed") != NULL || wcsstr(g_toast_text, L"Failed") != NULL);
        COLORREF accent = is_err ? RGB(239, 68, 68) : (is_saved ? RGB(34, 197, 94) : RGB(59, 130, 246));
        HBRUSH bg = CreateSolidBrush(RGB(18, 22, 32));
        HPEN pen = CreatePen(PS_SOLID, 2, accent);
        HGDIOBJ old_b = SelectObject(hdc, bg);
        HGDIOBJ old_p = SelectObject(hdc, pen);
        RoundRect(hdc, 1, 1, rc.right - 1, rc.bottom - 1, 14, 14);
        SelectObject(hdc, old_p);
        SelectObject(hdc, old_b);
        DeleteObject(pen);
        DeleteObject(bg);

        HFONT font = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HGDIOBJ old_f = font ? SelectObject(hdc, font) : NULL;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(241, 245, 249));
        if (is_saved) {
            RECT top_rc = { 16, 6, rc.right - 16, 28 };
            DrawTextW(hdc, g_toast_text, -1, &top_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            HFONT sub_f = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            if (sub_f) SelectObject(hdc, sub_f);
            SetTextColor(hdc, RGB(148, 163, 184));
            RECT bot_rc = { 16, 26, rc.right - 16, 44 };
            DrawTextW(hdc, L"Click to open folder", -1, &bot_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (sub_f) {
                if (font) SelectObject(hdc, font);
                DeleteObject(sub_f);
            }
        } else {
            RECT trc = { 16, 0, rc.right - 16, rc.bottom };
            DrawTextW(hdc, g_toast_text, -1, &trc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        }
        if (old_f) SelectObject(hdc, old_f);
        if (font) DeleteObject(font);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        KillTimer(hwnd, 1);
        ShowWindow(hwnd, SW_HIDE);
        g_toast_hide_tick = 0;
        const wchar_t *sub = NULL;
        if (wcsstr(g_toast_text, L"Downloads")) sub = L"\\Downloads";
        else if (wcsstr(g_toast_text, L"Desktop")) sub = L"\\Desktop";
        else if (wcsstr(g_toast_text, L"Pictures")) sub = L"\\Pictures";
        if (sub) {
            wchar_t prof[1024];
            DWORD pn = GetEnvironmentVariableW(L"USERPROFILE", prof, ARRAYSIZE(prof));
            if (pn > 0 && pn < ARRAYSIZE(prof) - 32) {
                wcscat_s(prof, ARRAYSIZE(prof), sub);
                ShellExecuteW(NULL, L"open", L"explorer.exe", prof, NULL, SW_SHOWNORMAL);
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void spatter_hud_toast_show(const uint8_t *utf8_ptr, uint64_t utf8_len, uint32_t duration_ms) {
    if (!utf8_ptr || utf8_len == 0) return;
    wchar_t *msg = spatter_utf8_to_wide(utf8_ptr, utf8_len);
    if (!msg) return;

    wcsncpy_s(g_toast_text, ARRAYSIZE(g_toast_text), msg, _TRUNCATE);
    free(msg);

    if (!g_toast_class_reg) {
        WNDCLASSW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.lpfnWndProc = toast_wnd_proc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"SpatterShotToastPill";
        wc.hCursor = LoadCursorW(NULL, IDC_HAND);
        RegisterClassW(&wc);
        g_toast_class_reg = true;
    }

    POINT cursor;
    GetCursorPos(&cursor);
    HMONITOR hmon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    ZeroMemory(&mi, sizeof(mi));
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &mi.rcWork, 0);
    }

    bool is_saved = (wcsstr(g_toast_text, L"Saved") != NULL);
    int tw = (int)wcslen(g_toast_text) * 8 + 44;
    if (tw < 280) tw = 280;
    if (tw > 520) tw = 520;
    int th = is_saved ? 52 : 40;
    int px = mi.rcWork.right - tw - 24;
    int py = mi.rcWork.bottom - th - 24;

    if (!g_toast_hwnd) {
        g_toast_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"SpatterShotToastPill", L"SpatterShot Notification",
            WS_POPUP, px, py, tw, th,
            NULL, NULL, GetModuleHandleW(NULL), NULL
        );
    } else {
        SetWindowPos(g_toast_hwnd, HWND_TOPMOST, px, py, tw, th, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    if (g_toast_hwnd) {
        HRGN rgn = CreateRoundRectRgn(0, 0, tw + 1, th + 1, 14, 14);
        SetWindowRgn(g_toast_hwnd, rgn, TRUE);
        ShowWindow(g_toast_hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(g_toast_hwnd, HWND_TOPMOST, px, py, tw, th, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        RedrawWindow(g_toast_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
        DWORD dur = (duration_ms < 2000u) ? 3200u : duration_ms;
        SetTimer(g_toast_hwnd, 1, dur, NULL);
        g_toast_hide_tick = GetTickCount64() + dur;
    }
}

uint64_t spatter_format_local_timestamp(uint8_t *out_ptr, uint64_t out_len) {
    // 19 ASCII characters + NUL terminator = 20 bytes minimum.
    if (!out_ptr || out_len < 20u) return 0;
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
