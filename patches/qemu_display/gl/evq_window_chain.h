/* SPDX-License-Identifier: MIT
 * Opt-in private clock. No pointers, texture handles or pixel data in ETW.
 * Tags are for joining events in one run only. Reject duplicate exports.
 */
#ifndef EVQ_WINDOW_CHAIN_H
#define EVQ_WINDOW_CHAIN_H
#include <windows.h>
typedef struct EvqChainRow {
    LONGLONG start, end;
    ULONGLONG key;
    DWORD kind, width, height, seq;
} EvqChainRow;
enum {
    EVQ_EXPORT = 1, EVQ_OPEN, EVQ_SUBMIT, EVQ_BIND, EVQ_DRAW, EVQ_COPY,
    EVQ_OTHER_BLT, EVQ_HOLD, EVQ_CLOSE
};
#ifndef EVQ_PRESENT_READER
typedef struct EvqBoundImage {
    ULONGLONG key;
    UINT width, height;
} EvqBoundImage;

static inline ULONGLONG evq_chain_key(ULONGLONG ctx, ULONGLONG blob)
{
    if (!blob) return 0;
    ULONGLONG x = blob ^ (ctx * 0x9e3779b97f4a7c15ULL);
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}
static inline LONGLONG evq_tick(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
void evq_chain_event(UINT kind, ULONGLONG key, UINT w, UINT h, UINT seq, LONGLONG start);
void evq_chain_hold(volatile LONG *count, UINT w, UINT h, UINT seq);
#define EVQ_IMAGE_EVENT(k,r,n,t) do { \
    if ((r)->evqKey) evq_chain_event((k),(r)->evqKey,(r)->Width,(r)->Height,(n),(t)); \
} while (0)
#endif
#endif
