/* SPDX-License-Identifier: MIT
 * Diagnostic private UMD build only. No pixels, allocation addresses or handles.
 * Enabling the one private ETW provider is separate from building it. */
#ifndef EVQ_PRESENT_CLOCK_H
#define EVQ_PRESENT_CLOCK_H
#include <windows.h>
#include <evntprov.h>
#include <stdlib.h>

static const GUID evq_present_guid = {
    0x134d7409, 0xd11b, 0x4d50, {0x82,0x40,0x17,0x0b,0xcf,0xac,0xfd,0x10}
};
typedef struct EvqPresentClock {
    LONGLONG entry, gate, flushed, armed, complete, submit, returned;
    LONGLONG fence;
    LONG result;
    DWORD dwm;
} EvqPresentClock;

#ifndef EVQ_PRESENT_READER
static REGHANDLE evq_reg;
static INIT_ONCE evq_once = INIT_ONCE_STATIC_INIT;
static BOOL evq_dwm;
static const EVENT_DESCRIPTOR evq_event = { 1, 0, 0, 4, 0, 0, 1 };

static void evq_unregister(void)
{
    EventUnregister(evq_reg);
}

static BOOL CALLBACK evq_init(PINIT_ONCE once, PVOID arg, PVOID *ctx)
{
    BOOL enabled = FALSE;
    WCHAR file[MAX_PATH];
    DWORD w = GetModuleFileNameW(NULL, file, MAX_PATH);
    if (w && w < MAX_PATH) {
        WCHAR *base = wcsrchr(file, L'\\');
        evq_dwm = !_wcsicmp(base ? base + 1 : file, L"dwm.exe");
        enabled = evq_dwm;
#ifdef EVQ_WINDOW_CHAIN
        enabled |= !_wcsicmp(base ? base + 1 : file, L"msedge.exe");
#endif
    }
    if (enabled && !EventRegister(&evq_present_guid, NULL, NULL, &evq_reg)) {
        if (atexit(evq_unregister)) {
            EventUnregister(evq_reg);
            evq_reg = 0;
        }
    }
    return TRUE;
}

static LONGLONG evq_qpc(void)
{
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

static EvqPresentClock *evq_clock_start(EvqPresentClock *row)
{
    InitOnceExecuteOnce(&evq_once, evq_init, NULL, NULL);
    if (!evq_dwm || !evq_reg || !EventEnabled(evq_reg, &evq_event)) {
        return NULL;
    }
    row->dwm = evq_dwm;
    row->entry = evq_qpc();
    return row;
}

static void evq_clock_finish(EvqPresentClock *row, HRESULT status)
{
    EVENT_DATA_DESCRIPTOR data;
    row->returned = evq_qpc();
    row->result = status;
    EventDataDescCreate(&data, row, sizeof(*row));
    EventWrite(evq_reg, &evq_event, 1, &data);
}
#endif
#endif
