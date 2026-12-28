// Drives the Windows quick menu and the editor with real keyboard and mouse input.
//   smoke_windows menu                    quick menu keys, buttons, and what the focused app sees
//   smoke_windows app SpatterShot.exe     opens an image, then Ctrl+C and Ctrl+wheel
// Moves the pointer and types: run it on CI or on a desktop nobody is using.
// Built and run by scripts/smoke_windows.ps1, which links it with windows/bridge_*.c.
#include "windows_bridge_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t spatter_win_capture_rect_rgba(int32_t x, int32_t y, uint32_t w, uint32_t h, uint8_t *out_rgba, uint64_t out_len);

static int g_fails = 0;
static int g_typed = 0; // keys that reached the focused window

static void check(const char *name, bool ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) g_fails++;
}

static LRESULT CALLBACK focus_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w != VK_CONTROL) g_typed++;
    return DefWindowProcW(h, m, w, l);
}

static void key(WORD vk, bool up) {
    INPUT in;
    ZeroMemory(&in, sizeof(in));
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof(in));
}

static void press(WORD vk) { key(vk, false); Sleep(15); key(vk, true); }

static void click(void) {
    INPUT in[2];
    ZeroMemory(in, sizeof(in));
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(2, in, sizeof(INPUT));
}

// Pumps like the app does and returns the last key or button event.
static uint32_t settle(void) {
    uint32_t last = 0;
    for (int i = 0; i < 25; ++i) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        uint32_t k;
        while ((k = spatter_overlay_poll_next()) != 0) {
            if (k != SPATTER_OV_QA_HOVER_ENTER && k != SPATTER_OV_QA_HOVER_EXIT) last = k;
        }
        Sleep(10);
    }
    return last;
}

static void save_screen(const char *path) {
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    uint64_t n = (uint64_t)w * (uint64_t)h * 4u;
    uint8_t *px = malloc((size_t)n);
    if (px && spatter_win_capture_rect_rgba(0, 0, (uint32_t)w, (uint32_t)h, px, n) == n) {
        FILE *f = fopen(path, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int i = 0; i < w * h; ++i) fwrite(px + (size_t)i * 4u, 1, 3, f);
            fclose(f);
        }
    }
    free(px);
}

static int run_menu(void) {
    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = focus_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"SpatterShotSmokeFocus";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    HWND other = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Other app", WS_POPUP | WS_VISIBLE, 20, 20, 200, 120, NULL, NULL, wc.hInstance, NULL);
    SetCursorPos(60, 60);
    click();
    SetForegroundWindow(other);
    SetFocus(other);
    settle();
    g_typed = 0;
    press('X');
    settle();
    check("the other app has the keyboard", g_typed == 1);

    const int W = 400, H = 200;
    uint8_t *px = malloc((size_t)W * H * 4u);
    for (int i = 0; i < W * H; ++i) { px[i * 4] = 230; px[i * 4 + 1] = (uint8_t)i; px[i * 4 + 2] = 90; px[i * 4 + 3] = 255; }
    spatter_overlay_init_fd();

    static const WORD keys[] = { 'C', 'S', 'O', 'E', 'P', VK_DELETE, VK_BACK, VK_RETURN, VK_ESCAPE };
    static const uint32_t codes[] = { 'c', 's', 'o', 'e', 'p', 127, 127, 13, 27 };
    for (uint32_t style = 0; style < 2; ++style) {
        const char *name = style ? "radial" : "card";
        char label[96];
        POINT start = { GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2 };
        SetCursorPos(start.x, start.y);
        spatter_qa_set_style(style);
        spatter_qa_show(px, (uint64_t)W * H * 4u, W, H, (const uint8_t *)"Clean capture", 13, 0);
        settle();
        RECT rc;
        GetWindowRect(FindWindowW(L"SpatterShotQuickAccess", NULL), &rc);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;

        SetCursorPos(5, 5);
        settle();
        g_typed = 0;
        press('S');
        uint32_t ev = settle();
        snprintf(label, sizeof(label), "%s: typing elsewhere goes to the other app only", name);
        check(label, ev == 0 && g_typed == 1);

        SetCursorPos(rc.left + w / 2, rc.top + h / 3);
        settle();
        for (int i = 0; i < 9; ++i) {
            g_typed = 0;
            press(keys[i]);
            ev = settle();
            snprintf(label, sizeof(label), "%s: key %u is taken, event %u, leaked %d", name, codes[i], ev, g_typed);
            check(label, ev == (SPATTER_OV_QA_KEY | codes[i]) && g_typed == 0);
        }
        g_typed = 0;
        key(VK_CONTROL, false);
        press('C');
        key(VK_CONTROL, true);
        ev = settle();
        snprintf(label, sizeof(label), "%s: Ctrl+C still belongs to the other app", name);
        check(label, ev == 0 && g_typed == 1);

        if (style == 0) {
            static const uint32_t want[6] = { SPATTER_OV_QA_COPY, SPATTER_OV_QA_SAVE, SPATTER_OV_QA_OCR, SPATTER_OV_QA_EDIT, SPATTER_OV_QA_PIN, SPATTER_OV_QA_DELETE };
            for (int i = 0; i < 6; ++i) {
                SetCursorPos(rc.left + w * 12 / 316 + (w * 292 / 316) * (2 * i + 1) / 12, rc.bottom - h * 25 / 224);
                settle();
                click();
                ev = settle();
                snprintf(label, sizeof(label), "card: button %d gives %u", i, ev);
                check(label, ev == want[i]);
            }
        }
        save_screen(style ? "smoke-radial.ppm" : "smoke-card.ppm");
        spatter_qa_close();
        SetCursorPos(5, 5);
        g_typed = 0;
        press('S');
        ev = settle();
        snprintf(label, sizeof(label), "%s: closing it releases the keys", name);
        check(label, ev == 0 && g_typed == 1);
    }

    SetCursorPos(500, 400);
    spatter_qa_show(px, (uint64_t)W * H * 4u, W, H, (const uint8_t *)"Clean capture", 13, 0);
    settle();
    press('C');
    check("radial: keys work as soon as it opens", settle() == (SPATTER_OV_QA_KEY | 'c'));
    spatter_qa_close();
    free(px);
    return g_fails;
}

static BOOL CALLBACK find_app(HWND h, LPARAM lp) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    RECT rc;
    if (pid == ((DWORD *)lp)[0] && IsWindowVisible(h) && GetWindowRect(h, &rc) && rc.right - rc.left > 500) {
        *(HWND *)((char *)lp + 8) = h;
        return FALSE;
    }
    return TRUE;
}

// Width of the magenta square on screen.
static int marker_width(void) {
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN), lo = w, hi = -1;
    uint64_t n = (uint64_t)w * (uint64_t)h * 4u;
    uint8_t *px = malloc((size_t)n);
    if (px && spatter_win_capture_rect_rgba(0, 0, (uint32_t)w, (uint32_t)h, px, n) == n) {
        for (int i = 0; i < w * h; ++i) {
            if (px[i * 4] > 240 && px[i * 4 + 1] < 20 && px[i * 4 + 2] > 240) {
                int x = i % w;
                if (x < lo) lo = x;
                if (x > hi) hi = x;
            }
        }
    }
    free(px);
    return hi < lo ? 0 : hi - lo + 1;
}

static void drag_area(void) {
    Sleep(500);
    INPUT in;
    ZeroMemory(&in, sizeof(in));
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &in, sizeof(in));
    for (int i = 0; i <= 10; ++i) { SetCursorPos(200 + i * 30, 200 + i * 20); Sleep(30); }
    in.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &in, sizeof(in));
}

// Waits up to `ms` for a visible window to appear or, with `gone`, to disappear.
static HWND wait_window(const wchar_t *cls, const wchar_t *title, int ms, bool gone) {
    HWND h = NULL;
    for (int t = 0; t <= ms; t += 20) {
        h = FindWindowW(cls, title);
        if (h && !IsWindowVisible(h)) h = NULL;
        if ((h == NULL) == gone) break;
        Sleep(20);
    }
    return h;
}

// Ctrl+Alt+3 in the editor: pick an area and return the countdown window.
static HWND start_countdown(void) {
    SetCursorPos(200, 200);
    key(VK_CONTROL, false);
    key(VK_MENU, false);
    press('3');
    key(VK_MENU, true);
    key(VK_CONTROL, true);
    if (!wait_window(L"SpatterShotRegionPicker", NULL, 5000, false)) return NULL;
    drag_area();
    return wait_window(NULL, L"SpatterShot Countdown", 5000, false);
}

static int run_app(const char *exe) {
    const uint32_t W = 1600, H = 1000;
    uint8_t *px = malloc((size_t)W * H * 4u);
    for (uint32_t i = 0; i < W * H; ++i) {
        uint32_t x = i % W, y = i / W;
        bool in = x >= 760 && x < 840 && y >= 460 && y < 540;
        px[i * 4] = 255; px[i * 4 + 1] = in ? 0 : 255; px[i * 4 + 2] = 255; px[i * 4 + 3] = 255;
    }
    uint8_t *png = NULL;
    uint64_t len = spatter_win_encode_rgba_to_png_local(px, W, H, &png);
    char img[MAX_PATH], cmd[2 * MAX_PATH + 8];
    GetFullPathNameA("smoke-input.png", sizeof(img), img, NULL);
    FILE *f = fopen(img, "wb");
    if (!f || !len) { check("write test image", false); return g_fails; }
    fwrite(png, 1, (size_t)len, f);
    fclose(f);

    if (OpenClipboard(NULL)) { EmptyClipboard(); CloseClipboard(); }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", exe, img);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { check("start the app", false); return g_fails; }

    struct { DWORD pid; DWORD pad; HWND hwnd; } found = { pi.dwProcessId, 0, NULL };
    int before = 0;
    for (int i = 0; i < 60 && before == 0; ++i) {
        Sleep(500);
        EnumWindows(find_app, (LPARAM)&found);
        if (found.hwnd) before = marker_width();
    }
    check("the editor shows the image", before > 10);
    if (found.hwnd) {
        RECT rc;
        GetWindowRect(found.hwnd, &rc);
        SetForegroundWindow(found.hwnd);
        SetCursorPos((rc.left + rc.right) / 2, rc.top + 8);
        click();
        Sleep(700);
        SetCursorPos((rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2);
        Sleep(300);
        key(VK_CONTROL, false);
        press('C');
        key(VK_CONTROL, true);
        bool copied = false;
        UINT fmt = RegisterClipboardFormatW(L"PNG");
        for (int i = 0; i < 40 && !copied; ++i) { Sleep(100); copied = IsClipboardFormatAvailable(fmt) != 0; }
        check("Ctrl+C copies the image", copied);
        save_screen("smoke-editor.ppm");
        key(VK_CONTROL, false);
        for (int i = 0; i < 4; ++i) {
            INPUT in;
            ZeroMemory(&in, sizeof(in));
            in.type = INPUT_MOUSE;
            in.mi.dwFlags = MOUSEEVENTF_WHEEL;
            in.mi.mouseData = WHEEL_DELTA;
            SendInput(1, &in, sizeof(in));
            Sleep(60);
        }
        key(VK_CONTROL, true);
        Sleep(1500);
        int after = marker_width();
        printf("marker %d px -> %d px\n", before, after);
        check("Ctrl+wheel zooms in", after > before * 3 / 2);
        save_screen("smoke-zoom.ppm");
        key(VK_CONTROL, false);
        press('0');
        key(VK_CONTROL, true);
        Sleep(1000);
        int fit = marker_width();
        printf("marker %d px after Ctrl+0\n", fit);
        check("Ctrl+0 fits the image again", fit > 10 && fit < before * 5 / 4);

        // Timed capture: cancel the first one, let the second one finish.
        HWND cd = start_countdown();
        check("Ctrl+Alt+3 shows the countdown", cd != NULL);
        if (cd) {
            Sleep(500);
            RECT r;
            GetWindowRect(cd, &r);
            printf("countdown at %ld,%ld size %ldx%ld\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
            check("the countdown does not take the keyboard", GetForegroundWindow() != cd);
            save_screen("smoke-countdown.ppm");
            SetCursorPos(r.left + (r.right - r.left) * 96 / 140, (r.top + r.bottom) / 2);
            Sleep(200);
            click();
            check("Cancel closes the countdown", wait_window(NULL, L"SpatterShot Countdown", 1000, true) == NULL);
            Sleep(1000);
            check("the editor returns after Cancel", IsWindowVisible(found.hwnd) != 0);
            SetForegroundWindow(found.hwnd);
            Sleep(300);
            cd = start_countdown();
            DWORD t0 = GetTickCount();
            check("a second countdown opens", cd != NULL);
            HWND qa = wait_window(L"SpatterShotQuickAccess", NULL, 8000, false);
            printf("captured after %lu ms\n", GetTickCount() - t0);
            check("the capture follows the countdown", qa != NULL && GetTickCount() - t0 > 2000);
            check("the countdown is gone after the capture", wait_window(NULL, L"SpatterShot Countdown", 0, true) == NULL);
            Sleep(500);
            press(VK_ESCAPE);
            check("Esc closes that quick menu", wait_window(L"SpatterShotQuickAccess", NULL, 3000, true) == NULL);
        }

        // A save shows a message that goes away by itself.
        SetForegroundWindow(found.hwnd);
        Sleep(500);
        key(VK_CONTROL, false);
        press('S');
        key(VK_CONTROL, true);
        HWND toast = wait_window(NULL, L"SpatterShot Notification", 5000, false);
        check("Ctrl+S shows a message", toast != NULL);
        if (toast) {
            RECT r;
            GetWindowRect(toast, &r);
            printf("message at %ld,%ld size %ldx%ld\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
            check("the message does not take the keyboard", GetForegroundWindow() != toast);
            check("the message goes away", wait_window(NULL, L"SpatterShot Notification", 5000, true) == NULL);
        }

        // Scrolling capture: its controls sit next to the area; Cancel brings the editor back.
        SetForegroundWindow(found.hwnd);
        Sleep(500);
        SetCursorPos(200, 200);
        key(VK_CONTROL, false);
        key(VK_SHIFT, false);
        press('L');
        key(VK_SHIFT, true);
        key(VK_CONTROL, true);
        bool area = wait_window(L"SpatterShotRegionPicker", NULL, 5000, false) != NULL;
        if (area) drag_area();
        HWND hud = area ? wait_window(NULL, L"SpatterShot Scrolling Capture", 5000, false) : NULL;
        check("Ctrl+Shift+L shows the scrolling controls", hud != NULL);
        if (hud) {
            Sleep(600);
            RECT r;
            GetWindowRect(hud, &r);
            printf("scrolling controls at %ld,%ld size %ldx%ld\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
            check("the scrolling controls sit below the area", r.top >= 400);
            check("the scrolling controls do not take the keyboard", GetForegroundWindow() != hud);
            SetCursorPos(r.left + (r.right - r.left) * 316 / 368, r.top + (r.bottom - r.top) * 54 / 82);
            POINT put, now;
            GetCursorPos(&put);
            Sleep(900); // several automatic scroll steps
            GetCursorPos(&now);
            printf("pointer %ld,%ld -> %ld,%ld\n", put.x, put.y, now.x, now.y);
            check("automatic scrolling leaves the pointer where it was", put.x == now.x && put.y == now.y);
            click();
            check("Cancel closes the scrolling controls", wait_window(NULL, L"SpatterShot Scrolling Capture", 2000, true) == NULL);
            Sleep(800);
            check("the editor returns after the scrolling capture", IsWindowVisible(found.hwnd) != 0);
        }

        // The default shortcut, an area selection, and the quick menu that follows.
        SetCursorPos(200, 200);
        key(VK_CONTROL, false);
        key(VK_SHIFT, false);
        press('4');
        key(VK_SHIFT, true);
        key(VK_CONTROL, true);
        bool picker = false;
        for (int i = 0; i < 50 && !picker; ++i) { Sleep(100); picker = FindWindowW(L"SpatterShotRegionPicker", NULL) != NULL; }
        check("Ctrl+Shift+4 starts an area capture", picker);
        if (picker) {
            drag_area();
            HWND menu = NULL;
            for (int i = 0; i < 80 && !menu; ++i) { Sleep(100); menu = FindWindowW(L"SpatterShotQuickAccess", NULL); }
            check("the quick menu opens after the capture", menu != NULL);
            Sleep(700);
            save_screen("smoke-capture.ppm");
            press(VK_ESCAPE);
            for (int i = 0; i < 30 && menu; ++i) { Sleep(100); menu = FindWindowW(L"SpatterShotQuickAccess", NULL); }
            check("Esc closes the quick menu", menu == NULL);
        }
    }
    TerminateProcess(pi.hProcess, 0);
    return g_fails;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc >= 3 && strcmp(argv[1], "app") == 0) return run_app(argv[2]);
    return run_menu();
}
