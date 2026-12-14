/* Run the same slot/event helpers with real Windows handles. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "../guest/triton/window_flush.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failed line %d\n",__LINE__); return 1; } } while (0)

static DWORD WINAPI signal_after_gate(void *opaque)
{
    HANDLE *events = opaque;
    if (WaitForSingleObject(events[0], 5000) != WAIT_OBJECT_0) return 1;
    return !SetEvent(events[1]);
}

int main(void)
{
    struct evq_flush a = {0}, b = {0};
    CHECK(!evq_flush_arm(&a, 1));
    CHECK(evq_flush_open(&a) && evq_flush_open(&b));
    CHECK(a.event != b.event && !evq_flush_arm(&a, 0));
    HANDLE original = a.event;
    for (UINT i = 1; i <= 2000; ++i) {
        CHECK(evq_flush_open(&a) && a.event == original);
        CHECK(evq_flush_arm(&a, i) && !evq_flush_arm(&a, i+1));
        CHECK(!evq_flush_wait(&a, i, 0));
        CHECK(SetEvent(a.event) && !evq_flush_wait(&a, i+1, 0));
        CHECK(evq_flush_wait(&a, i, 0) && !evq_flush_wait(&a, i, 0));
    }
    CHECK(evq_flush_arm(&a, 2001) && evq_flush_arm(&b, 2001));
    HANDLE gates[2] = {CreateEventW(NULL, TRUE, FALSE, NULL), a.event};
    CHECK(gates[0]);
    HANDLE worker = CreateThread(NULL, 0, signal_after_gate, gates, 0, NULL);
    CHECK(worker && !evq_flush_wait(&a, 2001, 1));
    CHECK(!evq_flush_open(&a));
    evq_flush_close(&a);
    CHECK(a.event == original && a.armed == 2001);
    CHECK(SetEvent(gates[0]) && evq_flush_wait(&a, 2001, 5000));
    CHECK(WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    CloseHandle(worker);
    CloseHandle(gates[0]);
    CHECK(!evq_flush_wait(&b, 2001, 0));
    CHECK(SetEvent(b.event));
    evq_flush_close(&b);
    evq_flush_close(&a);
    CHECK(!a.event && !b.event);
    puts("PASS 2000 generations, early signal, timeout, stale token, late signal and slot isolation");
    return 0;
}
