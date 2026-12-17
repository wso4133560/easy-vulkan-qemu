/* Runs entirely inside WHPX. The guest owns the command stream and validator. */
#define EVQ_GUEST 1
#define put pci_put
#include "probe.c"
#undef put
#include "layout.h"
#include "freestanding.h"
#include "client.c"

static volatile u32 *shared;
static volatile u32 *output;
static u32 seq, tail, wraps;
static u8 direct[256];

static void command(u32 op, u32 *req, u32 bytes, u32 expected)
{
    req[0] = op;
    req[1] = 1; /* VIRTIO_GPU_FLAG_FENCE */
    req[2] = ++seq;
    req[4] = 1;
    u32 n = control(req, bytes);
    if (reply[0] != expected) {
        field("failed_op", op);
        field("response", reply[0]);
        done("control failure");
    }
    CHECK(n == (expected == 0x1106 ? 32 : 24));
    CHECK(reply[1] == 1 && reply[2] == seq && !reply[3] && reply[4] == 1);
}
static void blob(u32 resource, u32 size, u32 offset)
{
    u32 create[14] = { [6]=resource, [7]=2, [8]=1, [12]=size };
    u32 attach[8] = { [6]=resource };
    u32 map[10] = { [6]=resource, [8]=offset };
    command(0x10c, create, sizeof(create), 0x1100);
    command(0x202, attach, sizeof(attach), 0x1100);
    command(0x208, map, sizeof(map), 0x1106);
    CHECK(reply[6] == 1);
}
static void release_blob(u32 id)
{
    u32 req[8] = { [6]=id };
    command(0x209, req, sizeof(req), 0x1100);
    command(0x203, req, sizeof(req), 0x1100);
    command(0x102, req, sizeof(req), 0x1100);
}
static void submit_3d(struct vn_cs_encoder *enc)
{
    u32 req[72] = { [6]=enc->out.used };
    memcpy(req + 8, enc->out.base, enc->out.used);
    command(0x207, req, 32 + enc->out.used, 0x1100);
}
static struct vn_cs_encoder encoder(void)
{
    return (struct vn_cs_encoder){{direct, sizeof(direct), 0}};
}
static void ring_write(const u8 *bytes, u32 n)
{
    u32 pos = tail % RING_SIZE;
    for (u32 i = 0; i < n; ++i)
        ((volatile u8 *)shared)[RING_START + (pos + i) % RING_SIZE] = bytes[i];
    if (pos + n >= RING_SIZE) ++wraps;
    tail += n;
}
static void guest_submit(const u8 *data, size_t bytes, u8 *reply_out, size_t expected)
{
    struct vn_cs_encoder enc = encoder();
    CHECK(bytes + 32 < RING_SIZE && expected <= REPLY_SIZE);
    CHECK(__atomic_load_n(shared + HEAD/4, __ATOMIC_ACQUIRE) == tail);
    if (expected) {
        shared[REPLY_START/4] = ~0u;
        vn_encode_vkSeekReplyCommandStreamMESA(&enc, 0, 0);
        ring_write(direct, enc.out.used);
    }
    ring_write(data, bytes);
    __atomic_store_n(shared + TAIL/4, tail, __ATOMIC_RELEASE);
    enc = encoder();
    vn_encode_vkNotifyRingMESA(&enc, 0, RING_ID, tail, 0);
    submit_3d(&enc);
    CHECK(__atomic_load_n(shared + HEAD/4, __ATOMIC_ACQUIRE) == tail);
    CHECK(shared[STATUS/4] == VK_RING_STATUS_IDLE_BIT_MESA);
    if (expected) {
        CHECK(shared[REPLY_START/4] == *(const u32 *)data);
        memcpy(reply_out, (const void *)((const volatile u8 *)shared + REPLY_START), expected);
    }
}

static bool repeat_submission(void)
{
#if EVQ_SECONDS
    /* Count RTC second transitions without assuming a particular TSC rate. */
    static u32 ticks, last = ~0u;
    u8 now;
    __asm__ volatile("outb %0,$0x70" :: "a"((u8)0));
    __asm__ volatile("inb $0x71,%0" : "=a"(now));
    if (now != last) { ++ticks; last = now; }
    return ticks <= EVQ_SECONDS + 1;
#else
    return false;
#endif
}
static void verify_guest(u32 pattern)
{
    for (u32 i = 0; i < OUTPUT_SIZE / 4; ++i) {
        u32 word = output[i];
        if (word != pattern) {
            field("bad_index", i); field("word", word);
            done("GPU readback mismatch");
        }
    }
    field("guest_words", OUTPUT_SIZE / 4);
    field("guest_pattern", pattern);
}
static void venus_guest(u32 size)
{
    CHECK(size == 160);
    u32 base = read_cfg(0x20) & ~15u;
    CHECK(base && !read_cfg(0x24) && base <= 0xff000000u);
    field("bar4", base);
    blob(1, CTRL_SIZE, 0);
    blob(2, OUTPUT_SIZE, OUTPUT_OFFSET);
    shared = (volatile u32 *)base;
    output = (volatile u32 *)(base + OUTPUT_OFFSET);
    u32 seed;
    __asm__ volatile("rdtsc" : "=a"(seed) :: "edx");
    seed |= 1;
    field("requested_pattern", seed);
    for (u32 i = 0; i < OUTPUT_SIZE / 4; ++i) output[i] = ~seed;
    VkRingCreateInfoMESA info = {
        .sType = VK_STRUCTURE_TYPE_RING_CREATE_INFO_MESA, .resourceId = 1,
        .size = REPLY_START, .headOffset = HEAD, .tailOffset = TAIL, .statusOffset = STATUS,
        .bufferOffset = RING_START, .bufferSize = RING_SIZE,
        .extraOffset = RING_START + RING_SIZE, .extraSize = 4
    };
    struct vn_cs_encoder enc = encoder();
    vn_encode_vkCreateRingMESA(&enc, 0, RING_ID, &info);
    submit_3d(&enc);
    VkCommandStreamDescriptionMESA stream = {1, REPLY_START, REPLY_SIZE};
    static struct vn_ring ring;
    vn_async_vkSetReplyCommandStreamMESA(&ring, &stream);
    run_workload(seed);
    enc = encoder();
    vn_encode_vkDestroyRingMESA(&enc, 0, RING_ID);
    submit_3d(&enc);
    release_blob(2);
    release_blob(1);
    field("ring_bytes", tail);
    field("wraps", wraps);
    field("ctrl_fences", seq);
}
