#include "windows_bridge_internal.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define OV_QUEUE_CAP 128u

typedef struct {
    uint32_t kind;
    uint64_t target_id;
} OvEvent;

static SRWLOCK g_ov_lock = SRWLOCK_INIT;
static OvEvent g_ov_queue[OV_QUEUE_CAP];
static uint32_t g_ov_head = 0;
static uint32_t g_ov_tail = 0;
static uint64_t g_ov_last_id = 0;
static HANDLE g_ov_event = NULL;

void spatter_apply_privacy_shield(HWND hwnd, uint32_t privacy_shield) {
    if (!hwnd) return;
    DWORD affinity = privacy_shield ? WDA_EXCLUDEFROMCAPTURE : 0u;
    SetWindowDisplayAffinity(hwnd, affinity);
}


void spatter_overlay_emit(uint32_t kind, uint64_t target_id) {
    AcquireSRWLockExclusive(&g_ov_lock);
    uint32_t next = (g_ov_tail + 1u) % OV_QUEUE_CAP;
    if (next != g_ov_head) {
        g_ov_queue[g_ov_tail].kind = kind;
        g_ov_queue[g_ov_tail].target_id = target_id;
        g_ov_tail = next;
    }
    if (g_ov_event) SetEvent(g_ov_event);
    ReleaseSRWLockExclusive(&g_ov_lock);
}

int32_t spatter_overlay_init_fd(void) {
    AcquireSRWLockExclusive(&g_ov_lock);
    if (!g_ov_event) {
        g_ov_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    }
    ReleaseSRWLockExclusive(&g_ov_lock);
    // Return -1 so main.blood never calls watch_fd(1, ...) on stdout; overlay_poll_next() runs every tick.
    return -1;
}

uint32_t spatter_overlay_poll_next(void) {
    spatter_win_pump_capture_windows();
    spatter_win_pump_pin_windows();
    AcquireSRWLockExclusive(&g_ov_lock);
    uint32_t kind = 0;
    if (g_ov_head != g_ov_tail) {
        kind = g_ov_queue[g_ov_head].kind;
        g_ov_last_id = g_ov_queue[g_ov_head].target_id;
        g_ov_head = (g_ov_head + 1u) % OV_QUEUE_CAP;
    }
    ReleaseSRWLockExclusive(&g_ov_lock);
    return kind;
}

uint64_t spatter_overlay_last_id(void) {
    AcquireSRWLockShared(&g_ov_lock);
    uint64_t id = g_ov_last_id;
    ReleaseSRWLockShared(&g_ov_lock);
    return id;
}

void spatter_overlay_destroy(void) {
    AcquireSRWLockExclusive(&g_ov_lock);
    g_ov_head = g_ov_tail = 0;
    g_ov_last_id = 0;
    if (g_ov_event) {
        CloseHandle(g_ov_event);
        g_ov_event = NULL;
    }
    ReleaseSRWLockExclusive(&g_ov_lock);
}
