/* One context, one synchronous ring, only for the paired diskless guest. */
#define EVQ_VM 1
#include "layout.h"
#include "renderer.c"
#include "venus_hw.h"

static uint32_t *ctrl;
static uint32_t head, commands, notifications;
static bool active, reply_set;
static FILE *wire;
static struct vkr_cs_decoder ring_dec, transport_dec;
static struct vkr_cs_encoder ring_enc, transport_enc;
static struct vn_dispatch_context work, transport;

void evq_capset(struct virgl_renderer_capset_venus *c)
{
    *c = (struct virgl_renderer_capset_venus){
        .wire_format_version = vn_info_wire_format_version(),
        .vk_xml_version = vn_info_vk_xml_version(),
        .vk_ext_command_serialization_spec_version = 1,
        .vk_mesa_venus_protocol_spec_version = 3,
        .supports_blob_id_0 = 1, .allow_vk_wait_syncs = 1,
        .vk_extension_mask1 = {[0] = 1, [12] = 3}
    };
}
HANDLER(SetReplyCommandStreamMESA)
{
    const VkCommandStreamDescriptionMESA *s = a->pStream;
    CHECK(!reply_set && s && s->resourceId == 1 && s->offset == REPLY_START && s->size == REPLY_SIZE);
    ring_enc.out = (struct writer){(uint8_t *)ctrl + s->offset, s->size, 0};
    reply_set = true;
}
HANDLER(SeekReplyCommandStreamMESA)
{
    CHECK(reply_set && !a->position);
    ring_enc.out.used = 0;
}
HANDLER(CreateRingMESA)
{
    const VkRingCreateInfoMESA *c = a->pCreateInfo;
    CHECK(!active && a->ring == RING_ID && c && c->resourceId == 1 &&
          !c->offset && c->size == REPLY_START && c->headOffset == HEAD &&
          c->tailOffset == TAIL && c->statusOffset == STATUS && c->bufferOffset == RING_START &&
          c->bufferSize == RING_SIZE && !c->flags && !c->pNext);
    active = true;
    __atomic_store_n(ctrl + STATUS/4, VK_RING_STATUS_IDLE_BIT_MESA, __ATOMIC_RELEASE);
}
static void consume(void)
{
    const uint8_t *req = ring_dec.in.cur;
    size_t before = ring_dec.in.left;
    uint32_t op, flags;
    CHECK(before >= 8 && !destroyed);
    memcpy(&op, req, 4);
    memcpy(&flags, req + 4, 4);
    CHECK(op < sizeof(vn_dispatch_table)/sizeof(*vn_dispatch_table) && flags <= 1);
    if (submits < 2 && op != VK_COMMAND_TYPE_vkSeekReplyCommandStreamMESA_EXT)
        fprintf(stderr, "EVQ ring op=%u %s\n", op, vn_dispatch_command_name(op));
    vn_dispatch_command(&work);
    CHECK(ring_dec.in.left < before);
    if (op == VK_COMMAND_TYPE_vkSetReplyCommandStreamMESA_EXT ||
        op == VK_COMMAND_TYPE_vkSeekReplyCommandStreamMESA_EXT) return;
    uint32_t n = before - ring_dec.in.left;
    uint32_t bytes = flags ? ring_enc.out.used : 0;
    CHECK(reply_set && (!flags || bytes));
    CHECK(fwrite(&n, 1, 4, wire) == 4 && fwrite(req, 1, n, wire) == n);
    CHECK(fwrite(&bytes, 1, 4, wire) == 4 && fwrite(ring_enc.out.base, 1, bytes, wire) == bytes);
    ++commands;
}
HANDLER(NotifyRingMESA)
{
    CHECK(active && a->ring == RING_ID && !a->flags);
    uint32_t tail = __atomic_load_n(ctrl + TAIL/4, __ATOMIC_ACQUIRE);
    uint32_t n = tail - head, pos = head % RING_SIZE;
    CHECK(tail == a->seqno && n && n <= RING_SIZE && !(n & 3));
    static uint8_t packet[RING_SIZE];
    uint8_t *base = (uint8_t *)ctrl + RING_START;
    uint32_t first = n < RING_SIZE - pos ? n : RING_SIZE - pos;
    memcpy(packet, base + pos, first);
    memcpy(packet + first, base, n - first);
    ring_dec.in = (struct reader){packet, n};
    while (ring_dec.in.left) consume();
    ++notifications;
    head = tail;
    __atomic_store_n(ctrl + HEAD/4, head, __ATOMIC_RELEASE);
}
HANDLER(DestroyRingMESA)
{
    CHECK(active && a->ring == RING_ID && destroyed && completed && completed == submits &&
          verified == OUTPUT_SIZE / 4 && notifications == commands + 1);
    active = false;
    CHECK(fclose(wire) == 0);
    wire = NULL;
    fprintf(stderr, "EVQ PASS submits=%u pattern=%08x venus_commands=%u verified_words=%u ring_bytes=%u\n",
            submits, pattern, commands, verified, head);
}

void evq_dispatch(const uint8_t *data, uint32_t size, void *control, void *pixels)
{
    if (!ctrl) {
        ctrl = control;
        guest_pages = pixels;
        wire = fopen("wire.bin", "wb");
        CHECK(wire);
        work = make_dispatch(&ring_enc, &ring_dec);
        work.dispatch_vkSetReplyCommandStreamMESA = on_SetReplyCommandStreamMESA;
        work.dispatch_vkSeekReplyCommandStreamMESA = on_SeekReplyCommandStreamMESA;
        transport = (struct vn_dispatch_context){
            .encoder = (struct vn_cs_encoder *)&transport_enc,
            .decoder = (struct vn_cs_decoder *)&transport_dec,
            ON(CreateRingMESA), ON(NotifyRingMESA), ON(DestroyRingMESA)
        };
    }
    CHECK(ctrl == control && guest_pages == pixels && wire && size >= 8 && !(size % 4));
    uint32_t op, flags;
    memcpy(&op, data, 4);
    memcpy(&flags, data + 4, 4);
    CHECK(op < sizeof(vn_dispatch_table)/sizeof(*vn_dispatch_table) && !flags);
    transport_dec.in = (struct reader){data, size};
    vn_dispatch_command(&transport);
    CHECK(!transport_dec.in.left);
}
