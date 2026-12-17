/* SPDX-License-Identifier: GPL-2.0-or-later
 * Included only in a throwaway test build. The first 2 MiB of the PCI
 * host-visible aperture are exclusively reserved for probe.c. No guest OS. */
#include "qemu/timer.h"
extern int evq_draw_bar(void *pixels, uint32_t seed);
static MemoryRegion test_region;
static uint32_t *test_words;
static QEMUTimer *test_timer;

static void test_poll(void *opaque)
{
    uint32_t seq = __atomic_load_n(&test_words[0], __ATOMIC_ACQUIRE);
    if (seq && seq != test_words[1]) {
        if (!evq_draw_bar((uint8_t *)test_words + (1 << 20), test_words[2])) {
            __atomic_store_n(&test_words[1], UINT32_MAX, __ATOMIC_RELEASE);
            return;
        }
        __atomic_store_n(&test_words[1], seq, __ATOMIC_RELEASE);
    }
    timer_mod(test_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 2);
}

static void test_install(VirtIOGPUBase *g)
{
    g_assert(!test_words && g->conf.hostmem >= (2 << 20));
    test_words = VirtualAlloc(NULL, 2 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    g_assert(test_words);
    memory_region_init_ram_ptr(&test_region, OBJECT(g), "evq-test-only",
                               2 << 20, test_words);
    memory_region_add_subregion(&g->hostmem, 0, &test_region);
    test_timer = timer_new_ms(QEMU_CLOCK_REALTIME, test_poll, NULL);
    timer_mod(test_timer, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + 10);
}
