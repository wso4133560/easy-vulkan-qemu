/* SPDX-License-Identifier: MIT
 * Included only in the diagnostic tritonDxgi translation unit.
 * evq_init and evq_reg are shared with the DWM present clock.
 */
static const EVENT_DESCRIPTOR evq_chain_id = { 2, 0, 0, 4, 0, 0, 1 };
static BOOL evq_chain_on(void)
{
    InitOnceExecuteOnce(&evq_once, evq_init, NULL, NULL);
    return evq_reg && EventEnabled(evq_reg, &evq_chain_id);
}
void evq_chain_event(UINT kind, ULONGLONG key, UINT w, UINT h, UINT seq, LONGLONG start)
{
    if (!evq_chain_on()) return;
    EvqChainRow r = {0};
    r.end = evq_tick();
    r.start = start ? start : r.end;
    r.key = key;
    r.kind = kind;
    r.width = w;
    r.height = h;
    r.seq = seq;
    EVENT_DATA_DESCRIPTOR desc;
    EventDataDescCreate(&desc, &r, sizeof(r));
    EventWrite(evq_reg, &evq_chain_id, 1, &desc);
}

/* A one-shot positive control for the fixed lab page. Never built into a
 * normal UMD. No worker/slot lock held. Do not delay a compositor request. */
void evq_chain_hold(volatile LONG *count, UINT w, UINT h, UINT seq)
{
    if (w != 1024 || h != 736 || !seq || !evq_chain_on() || evq_dwm) return;
    LONG n = InterlockedIncrement(count);
    char value[4];
    if (n > 2 || GetEnvironmentVariableA("EVQ_CHAIN_HOLD",value,sizeof(value)) != 1 ||
        value[0] != '0' + n) return;
    LONGLONG t = evq_tick();
    Sleep(32);
    evq_chain_event(EVQ_HOLD, 0, w, h, seq, t);
}
