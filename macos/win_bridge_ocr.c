#include "windows_bridge_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Asynchronous OCR worker using a dedicated Win32 thread + SRWLOCK state.
// OCR JSON payload is a flat array matching core/ocr_match.blood and macos/bridge_ocr.m:
// [{"text":"...","x":0.0,"y":0.0,"w":0.0,"h":0.0,"tokens":[...]}]
//
// Execution order (zero network access):
//   1) If compiled with -DSPATTER_ENABLE_WINRT_OCR (static C++/WinRT link), calls directly.
//   2) Otherwise safely loads `SpatterShotOcr.dll` from the executable directory using
//      LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32 (no DLL hijacking),
//      verifies ABI version 1, copies JSON into this module's CRT heap, and frees the DLL
//      buffer inside the DLL's own CRT heap via spatter_winrt_ocr_free().

#ifndef LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
#define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 0x00000100u
#endif
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800u
#endif

#define SPATTER_OCR_DLL_ABI_VERSION 1u

typedef uint32_t (*WinRtOcrVersionFn)(void);
typedef char *(*WinRtOcrRgbaFn)(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h);
typedef void (*WinRtOcrFreeFn)(char *ptr);

typedef struct {
    uint8_t *rgba;
    uint64_t rgba_len;
    uint64_t w;
    uint64_t h;
    uint64_t job_id;
    uint32_t accurate;
} OcrJob;

static SRWLOCK g_ocr_lock = SRWLOCK_INIT;
static uint64_t g_ocr_next_job = 1;
static uint64_t g_ocr_latest_job = 0;
static uint64_t g_ocr_ready_job = 0;
static char *g_ocr_ready_json = NULL;
static HANDLE g_ocr_event = NULL;
static LONG g_ocr_active_workers = 0;

#ifndef SPATTER_ENABLE_WINRT_OCR
static INIT_ONCE g_ocr_dll_once = INIT_ONCE_STATIC_INIT;
static HMODULE g_ocr_dll = NULL;
static WinRtOcrRgbaFn g_ocr_dll_run = NULL;
static WinRtOcrFreeFn g_ocr_dll_free = NULL;

static void ocr_debug_log(const char *msg) {
    char dbg[8];
    DWORD n = GetEnvironmentVariableA("SPATTERSHOT_DEBUG_CONSOLE", dbg, (DWORD)sizeof(dbg));
    if (n > 0 && dbg[0] == '1') {
        fprintf(stderr, "%s\n", msg);
    }
    OutputDebugStringA(msg);
    OutputDebugStringA("\n");
}

static BOOL CALLBACK load_ocr_dll_once(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;

    wchar_t exe_dir[4096];
    DWORD n = GetModuleFileNameW(NULL, exe_dir, ARRAYSIZE(exe_dir));
    if (n == 0 || n >= ARRAYSIZE(exe_dir)) {
        ocr_debug_log("SpatterShot OCR: GetModuleFileNameW failed");
        return TRUE;
    }
    wchar_t *last_sep = wcsrchr(exe_dir, L'\\');
    if (!last_sep) last_sep = wcsrchr(exe_dir, L'/');
    if (!last_sep) return TRUE;
    *last_sep = L'\0';

    const wchar_t *rels[4] = {
        L"SpatterShotOcr.dll",
        L"assets\\SpatterShotOcr.dll",
        L"..\\target\\windows-bridge\\SpatterShotOcr.dll",
        L"..\\..\\target\\windows-bridge\\SpatterShotOcr.dll",
    };

    wchar_t full_path[4096];
    for (int i = 0; i < 4; ++i) {
        if (_snwprintf_s(full_path, ARRAYSIZE(full_path), _TRUNCATE, L"%s\\%s", exe_dir, rels[i]) <= 0) {
            continue;
        }
        DWORD attrs = GetFileAttributesW(full_path);
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            continue;
        }
        HMODULE mod = LoadLibraryExW(
            full_path,
            NULL,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32
        );
        if (!mod) continue;

        WinRtOcrVersionFn ver_fn = (WinRtOcrVersionFn)(void *)GetProcAddress(mod, "spatter_winrt_ocr_version");
        WinRtOcrRgbaFn run_fn = (WinRtOcrRgbaFn)(void *)GetProcAddress(mod, "spatter_winrt_ocr_rgba");
        WinRtOcrFreeFn free_fn = (WinRtOcrFreeFn)(void *)GetProcAddress(mod, "spatter_winrt_ocr_free");
        if (ver_fn && run_fn && free_fn && ver_fn() == SPATTER_OCR_DLL_ABI_VERSION) {
            g_ocr_dll = mod;
            g_ocr_dll_run = run_fn;
            g_ocr_dll_free = free_fn;
            ocr_debug_log("SpatterShot OCR: loaded SpatterShotOcr.dll (ABI v1)");
            return TRUE;
        }
        FreeLibrary(mod);
    }

    ocr_debug_log("SpatterShot OCR: SpatterShotOcr.dll not found; OCR returning empty results.");
    return TRUE;
}
#endif

static char *dup_cstr_local(const char *src) {
    if (!src) return NULL;
    size_t len = strlen(src);
    char *out = (char *)malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, src, len + 1);
    return out;
}

static char *dup_empty_ocr_json(void) {
    return dup_cstr_local("[]");
}

static char *run_ocr_sync_impl(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t accurate) {
    (void)accurate;
    if (!rgba_ptr || w == 0 || h == 0 || w > 16384u || h > 16384u || rgba_len < w * h * 4u) {
        return dup_empty_ocr_json();
    }
#ifdef SPATTER_ENABLE_WINRT_OCR
    extern char *spatter_winrt_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h);
    char *res = spatter_winrt_ocr_rgba(rgba_ptr, rgba_len, w, h);
    if (res) return res;
#else
    InitOnceExecuteOnce(&g_ocr_dll_once, load_ocr_dll_once, NULL, NULL);
    if (g_ocr_dll_run && g_ocr_dll_free) {
        char *dll_res = g_ocr_dll_run(rgba_ptr, rgba_len, w, h);
        if (dll_res) {
            // Copy into this module's CRT heap so spatter_ocr_free() is always safe.
            char *local_copy = dup_cstr_local(dll_res);
            g_ocr_dll_free(dll_res);
            if (local_copy) return local_copy;
        }
    }
#endif
    return dup_empty_ocr_json();
}

static DWORD WINAPI ocr_worker_proc(LPVOID param) {
    OcrJob *job = (OcrJob *)param;
    if (!job) return 0;

    char *json = run_ocr_sync_impl(job->rgba, job->rgba_len, job->w, job->h, job->accurate);

    AcquireSRWLockExclusive(&g_ocr_lock);
    // Drop stale out-of-order completions (matching macos/bridge_ocr.m).
    if (job->job_id >= g_ocr_latest_job) {
        if (g_ocr_ready_json) {
            free(g_ocr_ready_json);
        }
        g_ocr_ready_json = json;
        g_ocr_ready_job = job->job_id;
        // Signal WHILE holding lock so destroy() can never CloseHandle a handle in use.
        if (g_ocr_event) SetEvent(g_ocr_event);
    } else {
        free(json);
    }
    ReleaseSRWLockExclusive(&g_ocr_lock);

    free(job->rgba);
    free(job);
    InterlockedDecrement(&g_ocr_active_workers);
    return 0;
}

const char *spatter_ocr_rgba(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h) {
    return run_ocr_sync_impl(rgba_ptr, rgba_len, w, h, 1u);
}

void spatter_ocr_free(const char *ptr) {
    if (ptr) free((void *)ptr);
}

int32_t spatter_ocr_init_fd(void) {
    AcquireSRWLockExclusive(&g_ocr_lock);
    if (!g_ocr_event) {
        g_ocr_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    }
    ReleaseSRWLockExclusive(&g_ocr_lock);
    // Return -1 because Blood's watch_fd expects a POSIX fd / selectable handle;
    // main.blood polls ocr_poll_result_job() unconditionally each tick.
    return -1;
}

uint64_t spatter_ocr_start(const uint8_t *rgba_ptr, uint64_t rgba_len, uint64_t w, uint64_t h, uint32_t accurate) {
    if (!rgba_ptr || w == 0 || h == 0) return 0;
    if (w > 16384u || h > 16384u) return 0;
    uint64_t needed = w * h * 4u;
    if (rgba_len < needed) return 0;

    uint8_t *copy = (uint8_t *)malloc((size_t)needed);
    if (!copy) return 0;
    memcpy(copy, rgba_ptr, (size_t)needed);

    OcrJob *job = (OcrJob *)malloc(sizeof(OcrJob));
    if (!job) {
        free(copy);
        return 0;
    }

    AcquireSRWLockExclusive(&g_ocr_lock);
    uint64_t id = g_ocr_next_job++;
    g_ocr_latest_job = id;
    ReleaseSRWLockExclusive(&g_ocr_lock);

    job->rgba = copy;
    job->rgba_len = needed;
    job->w = w;
    job->h = h;
    job->job_id = id;
    job->accurate = accurate;

    InterlockedIncrement(&g_ocr_active_workers);
    HANDLE th = CreateThread(NULL, 0, ocr_worker_proc, job, 0, NULL);
    if (!th) {
        InterlockedDecrement(&g_ocr_active_workers);
        free(copy);
        free(job);
        return 0;
    }
    CloseHandle(th);
    return id;
}

uint64_t spatter_ocr_poll_result_job(void) {
    AcquireSRWLockShared(&g_ocr_lock);
    uint64_t job = g_ocr_ready_job;
    ReleaseSRWLockShared(&g_ocr_lock);
    return job;
}

const char *spatter_ocr_take_result(void) {
    AcquireSRWLockExclusive(&g_ocr_lock);
    char *json = g_ocr_ready_json;
    g_ocr_ready_json = NULL;
    g_ocr_ready_job = 0;
    ReleaseSRWLockExclusive(&g_ocr_lock);
    return json;
}

void spatter_ocr_destroy(void) {
    // Wait briefly for in-flight workers before closing the event handle.
    for (int i = 0; i < 200 && InterlockedCompareExchange(&g_ocr_active_workers, 0, 0) > 0; ++i) {
        Sleep(10);
    }
    AcquireSRWLockExclusive(&g_ocr_lock);
    if (g_ocr_ready_json) {
        free(g_ocr_ready_json);
        g_ocr_ready_json = NULL;
    }
    g_ocr_ready_job = 0;
    g_ocr_latest_job = 0;
    if (g_ocr_event) {
        CloseHandle(g_ocr_event);
        g_ocr_event = NULL;
    }
    ReleaseSRWLockExclusive(&g_ocr_lock);
}
