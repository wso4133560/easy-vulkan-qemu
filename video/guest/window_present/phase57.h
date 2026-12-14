#pragma once
// The phase grid is independent of the one-shot target. Call only on a
// non-stale timer wake, with now >= target >= *grid and period > 0.
static inline LONGLONG PhaseNext(LONGLONG *grid, LONGLONG now,
                                 LONGLONG period100ns, int recovery)
{
    const LONGLONG elapsed = now - *grid;
    *grid += (elapsed / period100ns + 1) * period100ns;
    if (*grid - now < period100ns / 2)
    {
        if (recovery)
        {
            // Defer the next edge just enough to avoid a burst. Keep the
            // original grid so the following edge can recover its phase.
            return now + period100ns / 2;
        }
        *grid += period100ns;
    }
    return *grid;
}
