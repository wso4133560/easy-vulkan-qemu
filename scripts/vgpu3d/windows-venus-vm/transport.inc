/* SPDX-License-Identifier: GPL-2.0-or-later
 * Staged into virtio-gpu-rutabaga.c for one diskless test process only.
 * The normal gfxstream command handler is not used for this context. */
#include "layout.h"
#include "venus_hw.h"
static bool evq_enabled;

extern void evq_capset(struct virgl_renderer_capset_venus *c);
extern void evq_dispatch(const uint8_t *data, uint32_t size, void *control, void *pixels);

typedef struct EvqBlob {
    MemoryRegion mr;
    uint8_t *ptr;
    bool attached, mapped, released;
} EvqBlob;

static bool evq_process(VirtIOGPU *g, struct virtio_gpu_ctrl_command *cmd)
{
    static EvqBlob blobs[3];
    static bool context, closed;
    static uint32_t fences;
    VirtIOGPUBase *base = VIRTIO_GPU_BASE(g);
    struct virtio_gpu_ctrl_hdr *h = &cmd->cmd_hdr;
    struct virtio_gpu_resp_capset_info ci = {0};
    struct virtio_gpu_resp_map_info map = {0};
    struct {
        struct virtio_gpu_ctrl_hdr hdr;
        struct virgl_renderer_capset_venus venus;
    } caps = {0};
    uint32_t req[72] = {0};
    size_t len = iov_size(cmd->elem.out_sg, cmd->elem.out_num);
    EvqBlob *b;
    uint32_t id, bytes, offset;
    enum virtio_gpu_ctrl_type result = VIRTIO_GPU_RESP_OK_NODATA;
#define REQUIRE(x) do { if (!(x)) { \
    error_report("EVQ rejected op=0x%x at %d: %s", h->type, __LINE__, #x); \
    result = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER; goto finish; \
} } while (0)
    REQUIRE(!closed && len <= sizeof(req) && len >= sizeof(*h));
    REQUIRE(iov_to_buf(cmd->elem.out_sg, cmd->elem.out_num, 0, req, len) == len);
    switch (h->type) {
    case VIRTIO_GPU_CMD_GET_CAPSET_INFO:
        REQUIRE(len == 32 && !req[6]);
        ci.hdr.type = VIRTIO_GPU_RESP_OK_CAPSET_INFO;
        ci.capset_id = VIRTIO_GPU_CAPSET_VENUS;
        ci.capset_max_size = sizeof(caps.venus);
        virtio_gpu_ctrl_response(g, cmd, &ci.hdr, sizeof(ci));
        return true;
    case VIRTIO_GPU_CMD_GET_CAPSET:
        REQUIRE(len == 32 && req[6] == VIRTIO_GPU_CAPSET_VENUS && !req[7]);
        caps.hdr.type = VIRTIO_GPU_RESP_OK_CAPSET;
        evq_capset(&caps.venus);
        virtio_gpu_ctrl_response(g, cmd, &caps.hdr, sizeof(caps));
        return true;
    case VIRTIO_GPU_CMD_CTX_CREATE:
        REQUIRE(!context && len == 96 && h->ctx_id == 1 && req[7] == VIRTIO_GPU_CAPSET_VENUS);
        context = true;
        fprintf(stderr, "EVQ context=1 capset=4\n");
        goto finish;
    case VIRTIO_GPU_CMD_CTX_DESTROY:
        REQUIRE(context && h->ctx_id == 1 && len == 24 && blobs[1].released && blobs[2].released);
        context = false;
        closed = true;
        fprintf(stderr, "EVQ context destroyed fences=%u\n", fences);
        goto finish;
    default:
        break;
    }
    REQUIRE(context && h->ctx_id == 1 && h->flags == VIRTIO_GPU_FLAG_FENCE &&
            h->fence_id == (uint64_t)fences + 1);
    ++fences;
    if (h->type == VIRTIO_GPU_CMD_SUBMIT_3D) {
        REQUIRE(len >= 40 && req[6] == len - 32 && blobs[1].mapped && blobs[2].mapped);
        evq_dispatch((const uint8_t *)(req + 8), req[6], blobs[1].ptr, blobs[2].ptr);
        goto finish;
    }
    id = req[6];
    REQUIRE(id == 1 || id == 2);
    b = &blobs[id];
    bytes = id == 1 ? CTRL_SIZE : OUTPUT_SIZE;
    offset = id == 1 ? 0 : OUTPUT_OFFSET;
    REQUIRE(!b->released);
    switch (h->type) {
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB:
        REQUIRE(len == 56 && !b->ptr && req[7] == VIRTIO_GPU_BLOB_MEM_HOST3D &&
                req[8] == VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE &&
                !req[9] && !req[10] && !req[11] && req[12] == bytes && !req[13]);
        b->ptr = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        REQUIRE(b->ptr);
        break;
    case VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE:
        REQUIRE(len == 32 && b->ptr && !b->attached);
        b->attached = true;
        break;
    case VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB:
        REQUIRE(len == 40 && b->attached && !b->mapped && req[8] == offset && !req[9] &&
                offset + bytes <= base->conf.hostmem);
        memory_region_init_ram_ptr(&b->mr, OBJECT(g), id == 1 ? "evq-ring" : "evq-result",
                                   bytes, b->ptr);
        memory_region_add_subregion(&base->hostmem, offset, &b->mr);
        b->mapped = true;
        fprintf(stderr, "EVQ mapped blob=%u bytes=%u offset=%u\n", id, bytes, offset);
        map.hdr.type = VIRTIO_GPU_RESP_OK_MAP_INFO;
        map.map_info = VIRTIO_GPU_MAP_CACHE_CACHED;
        virtio_gpu_ctrl_response(g, cmd, &map.hdr, sizeof(map));
        return true;
    case VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB:
        REQUIRE(len == 32 && b->mapped);
        memory_region_del_subregion(&base->hostmem, &b->mr);
        b->mapped = false;
        break;
    case VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE:
        REQUIRE(len == 32 && b->attached && !b->mapped);
        b->attached = false;
        break;
    case VIRTIO_GPU_CMD_RESOURCE_UNREF:
        REQUIRE(len == 32 && b->ptr && !b->attached && !b->mapped);
        /* Keep backing pages alive until process exit for outstanding QEMU RAM references. */
        b->released = true;
        break;
    default:
        result = VIRTIO_GPU_RESP_ERR_UNSPEC;
    }
finish:
    virtio_gpu_ctrl_response_nodata(g, cmd, result);
    return true;
#undef REQUIRE
}
