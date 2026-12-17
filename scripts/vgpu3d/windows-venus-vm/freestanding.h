#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define CHECK(x) do { if (!(x)) { field("line", __LINE__); done(#x); } } while (0)
#define VK_OK(expr) do { int rc_ = (expr); if (rc_) { field("vk_result", rc_); done(#expr); } } while (0)
#define assert(x) CHECK(x)

void *memcpy(void *to, const void *from, size_t bytes)
{
    u8 *dst = to;
    const u8 *src = from;
    for (size_t i = 0; i < bytes; ++i) dst[i] = src[i];
    return to;
}
void *memset(void *to, int value, size_t bytes)
{
    u8 *dst = to;
    for (size_t i = 0; i < bytes; ++i) dst[i] = value;
    return to;
}
size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (u8)*a - (u8)*b;
}
static const char *strstr(const char *s, const char *part)
{
    for (; *s; ++s) {
        size_t i = 0;
        while (part[i] && s[i] == part[i]) ++i;
        if (!part[i]) return s;
    }
    return NULL;
}
/* Mesa's generated helpers only allocate a temporary for requests >256 B. */
static u8 scratch[4096];
static bool busy;
static void *malloc(size_t n)
{
    CHECK(!busy && n <= sizeof(scratch));
    busy = true;
    return scratch;
}
static void free(void *ptr)
{
    CHECK(busy && ptr == scratch);
    busy = false;
}
void *bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));
static void guest_submit(const u8 *, size_t, u8 *, size_t);
static bool repeat_submission(void);
static void verify_guest(u32 pattern);
