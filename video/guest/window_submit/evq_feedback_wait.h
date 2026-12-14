#pragma once
#include <stdbool.h>
#include <stdint.h>
static inline uint32_t evq_feedback_delay_us(bool completion, uint32_t iteration, uint32_t original)
{
    if (!completion || iteration < 16 || iteration >= 128) return original;
    const uint32_t limit = iteration < 64 ? 64 : 160;
    return original < limit ? original : limit;
}
