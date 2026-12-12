#pragma once
#include "cache.h"
#include <string.h>

enum { MAX_PENDING = 32 };
typedef struct {
    uint32_t width, height, limit;
    DWORD delay_ms, ttl_ms;
    uint64_t bytes;
    int learn;
} Plan;

static int decimal(const char **cursor, uint32_t *out) {
    const char *p = *cursor;
    if (*p < '0' || *p > '9') return 0;
    uint32_t n = 0;
    do {
        const unsigned next = *p++ - '0';
        if (n > (UINT32_MAX - next) / 10) return 0;
        n = 10 * n + next;
    } while (*p >= '0' && *p <= '9');
    *cursor = p;
    *out = n;
    return 1;
}

static int setting(const char *name, unsigned fallback, unsigned min, unsigned max, uint32_t *out) {
    char text[32] = {0};
    const DWORD len = GetEnvironmentVariableA(name, text, sizeof(text));
    if (!len) { *out = fallback; return 1; }
    const char *p = text;
    return len < sizeof(text) && decimal(&p, out) && !*p && *out >= min && *out <= max;
}

static int valid_extent(uint32_t w, uint32_t h) {
    return w && h && w <= 16384 && h <= 16384 && !((w | h) & 1);
}

// A plan is opt-in per process. No device ID, decoder size or Vulkan memory
// type is assumed. An invalid setting leaves every call on the regular path.
static int read_plan(Plan *out) {
    char mode[48] = {0};
    DWORD n = GetEnvironmentVariableA("EVQ_VIDEO_NV12", mode, sizeof(mode));
    if (!n || n >= sizeof(mode)) return 0;
    Plan plan = {0};
    if (!strcmp(mode, "auto")) plan.learn = 1;
    else {
        const char *p = mode;
        if (!decimal(&p, &plan.width) || *p++ != 'x' || !decimal(&p, &plan.height) ||
            *p || !valid_extent(plan.width, plan.height)) return 0;
    }
    uint32_t budget, delay, ttl;
    if (!setting("EVQ_VIDEO_BUDGET_MIB", 21, 1, 256, &budget) ||
        !setting("EVQ_VIDEO_COUNT", 14, 1, MAX_PENDING, &plan.limit) ||
        !setting("EVQ_VIDEO_DELAY_MS", 1200, 0, 60000, &delay) ||
        !setting("EVQ_VIDEO_TTL_MS", 90000, 100, 600000, &ttl)) return 0;
    plan.delay_ms = delay;
    plan.ttl_ms = ttl;
    plan.bytes = (uint64_t)budget << 20;
    *out = plan;
    return 1;
}
