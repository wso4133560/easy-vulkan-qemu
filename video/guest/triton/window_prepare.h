/* SPDX-License-Identifier: MIT
 * Optional, application-supplied display extent in physical pixels. It is a
 * speculation hint only. Never substitute this for the runtime descriptor. */
#pragma once
#include "window_blt.h"

typedef struct evq_prepare_size {
    uint32_t width, height;
} evq_prepare_size;

static inline bool evq_prepare_extent(const char *text, evq_prepare_size *out)
{
    uint32_t dims[2] = {0, 0};
    if (!out) return false;
    out->width = out->height = 0;
    if (!text) return false;
    for (unsigned i = 0; i < 2; ++i) {
        if (*text < '1' || *text > '9') return false;
        do {
            dims[i] = dims[i] * 10 + (*text++ - '0');
            if (dims[i] > 8192) return false;
        } while (*text >= '0' && *text <= '9');
        if (!i && *text++ != 'x') return false;
    }
    if (*text || !evq_spare_size(dims[0], dims[1])) return false;
    out->width = dims[0];
    out->height = dims[1];
    return true;
}

/* Two single-use video slots and an optional main window. A completed image remains eligible while the
 * other allocation is pending. No wait or replacement in the consumer. */
static inline int evq_prepared_slot(unsigned matches, unsigned ready, unsigned pending)
{
    unsigned available = matches & ready & ~pending;
    return (available & 1u) ? 0 : (available & 2u) ? 1 : (available & 4u) ? 2 : -1;
}

static inline bool evq_prepare_expired(uint64_t start, uint64_t now)
{
    return now - start >= 1000;
}
