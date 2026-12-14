/* One ticket stream per coherent source. The present lock serializes reserve,
 * release and teardown. Only the worker writes the receipt before signalling. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint64_t issued;
    uint64_t published;
    bool pending;
    uint32_t owner, index;
} evq_window_stream;

typedef struct {
    uint64_t generation;
    uint32_t stream;
    uint32_t index;
} evq_window_ticket;

static inline evq_window_ticket evq_window_begin(evq_window_stream *s, uint32_t id, uint32_t index)
{
    evq_window_ticket ticket = {0, id, index};
    if (!id || s->pending || s->issued >= UINT64_MAX - 1) return ticket;
    if (s->owner && (s->owner != id || s->index != index)) return ticket;
    s->owner = id;
    s->index = index;
    s->pending = true;
    ticket.generation = ++s->issued;
    return ticket;
}

static inline bool evq_window_match(evq_window_ticket a, evq_window_ticket b)
{
    return a.stream && a.stream == b.stream && a.index == b.index &&
           a.generation && a.generation != UINT64_MAX && a.generation == b.generation;
}

/* 'written' is the CPU receipt after a successful Map of the just-submitted
 * source, row copy and Unmap. A GPU fence alone cannot publish these pixels.
 * On cancellation the caller drains that slot's producer before retrying. */
static inline bool evq_window_finish(evq_window_stream *s, evq_window_ticket expected,
                                     evq_window_ticket written, bool unlocked)
{
    if (!s->pending || s->issued != expected.generation ||
        s->owner != expected.stream || s->index != expected.index) return false;
    s->pending = false;
    if (!unlocked || !evq_window_match(expected, written) ||
        expected.generation <= s->published) return false;
    s->published = expected.generation;
    return true;
}
