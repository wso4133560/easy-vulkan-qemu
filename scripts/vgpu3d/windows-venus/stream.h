#pragma once

#ifdef EVQ_GUEST
#include "freestanding.h"
#else
#include <fcntl.h>
#include <io.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(void *) == 8, "Windows x64 only");

#ifndef CHECK
#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d failed: %s\n", __FILE__, __LINE__, #test); \
    exit(1); \
} } while (0)
#endif
#define VK_OK(expr) do { VkResult rc_ = (expr); if (rc_ != VK_SUCCESS) { \
    fprintf(stderr, "%s:%d %s returned %d\n", __FILE__, __LINE__, #expr, rc_); \
    exit(1); \
} } while (0)

#endif
enum { MAX_PACKET = 65536, BUFFER_BYTES = 8 * 1024 * 1024 };

#if !defined(EVQ_GUEST) && !defined(EVQ_VM)
static void binary_stdio(void)
{
    CHECK(_setmode(_fileno(stdin), _O_BINARY) != -1);
    CHECK(_setmode(_fileno(stdout), _O_BINARY) != -1);
}

/* The outer length is local pipe framing. Only the payload is Venus. */
static void send_packet(const void *data, uint32_t n)
{
    CHECK(n <= MAX_PACKET && fwrite(&n, 1, 4, stdout) == 4);
    CHECK(fwrite(data, 1, n, stdout) == n && fflush(stdout) == 0);
}

static uint32_t receive_packet(void *data)
{
    uint32_t n;
    CHECK(fread(&n, 1, 4, stdin) == 4 && n <= MAX_PACKET);
    CHECK(fread(data, 1, n, stdin) == n);
    return n;
}

#endif
struct writer { uint8_t *base; size_t capacity, used; };
struct reader { const uint8_t *cur; size_t left; };

static void put(struct writer *w, size_t n, const void *value, size_t bytes)
{
    CHECK(bytes <= n && n <= w->capacity - w->used);
    if (bytes) memcpy(w->base + w->used, value, bytes);
    if (n > bytes) memset(w->base + w->used + bytes, 0, n - bytes);
    w->used += n;
}

static void peek(const struct reader *r, size_t n, void *value, size_t bytes)
{
    CHECK(bytes <= n && n <= r->left);
    if (bytes) memcpy(value, r->cur, bytes);
}

static void take(struct reader *r, size_t n, void *value, size_t bytes)
{
    peek(r, n, value, bytes);
    r->cur += n;
    r->left -= n;
}
