#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Cap the logical NV12 payload, not driver-internal padding. This is one
 * sampled array per decoder output resource, not the decode DPB itself. */
static inline bool evq_pack_planes(uint32_t width, uint32_t height, uint32_t layers)
{
    const uint64_t pixels = (uint64_t)width * height;
    return width && height && !((width | height) & 1u) && layers > 1 &&
           pixels <= (24u * 1024u * 1024u / 3u * 2u) / layers;
}
