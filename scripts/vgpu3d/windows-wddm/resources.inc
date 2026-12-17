/* SPDX-License-Identifier: GPL-2.0-or-later
 * QEMU owns a bounded pool of RAM regions for the lifetime of this test VM.
 * An unmapped and released slot can be reused only at the same size. */
#define LAB_SLOTS 256
typedef struct LabBlob {
    MemoryRegion mr;
    uint64_t size, offset, memory;
    uint32_t id, ctx;
    bool mapped;
} LabBlob;

static VirtIOGPU *lab_device;
void *lab_reserve(uint32_t ctx, uint64_t memory, uint64_t bytes);
void lab_release(uint32_t ctx, uint64_t memory);
static LabBlob slots[LAB_SLOTS];
static uint64_t pool_bytes;
extern bool lab_context(uint32_t ctx, bool create);
extern void lab_forget(uint32_t id);
extern void lab_reset_all(void);
extern bool lab_share_attach(uint32_t ctx, uint32_t id, bool attach);
extern bool lab_share_drop(uint32_t id);
extern bool lab_export_blob(uint32_t ctx, uint32_t id, uint64_t memory, uint64_t bytes);
extern bool lab_submit(uint32_t ctx, const void *data, size_t bytes);
void *lab_pointer(uint32_t ctx, uint32_t id, uint64_t offset, uint64_t bytes);

static LabBlob *lab_get(uint32_t id)
{
    if (!id) { return NULL; }
    for (int i = 0; i < LAB_SLOTS; ++i) {
        if (slots[i].id == id) { return &slots[i]; }
    }
    return NULL;
}

void *lab_pointer(uint32_t ctx, uint32_t id, uint64_t offset, uint64_t bytes)
{
    LabBlob *b = lab_get(id);
    if (!b || ctx != b->ctx || offset > b->size || bytes > b->size - offset) {
        return NULL;
    }
    return (uint8_t *)memory_region_get_ram_ptr(&b->mr) + offset;
}

static LabBlob *lab_alloc(VirtIOGPU *g, uint32_t ctx, uint64_t size)
{
    LabBlob *b = NULL;
    if (!size || size > (64u << 20)) {
        return NULL;
    }
    size = ROUND_UP(size, 4096);
    for (int i = 0; i < LAB_SLOTS; i++) {
        if (slots[i].id || slots[i].memory) { continue; }
        if (!slots[i].size && !b) { b = slots + i; }
        if (slots[i].size == size) { b = slots + i; break; }
    }
    if (!b) { return NULL; }
    if (!b->size) {
        g_autofree char *name = g_strdup_printf("wddm-blob-%u", (unsigned)(b - slots));
        if (pool_bytes + size > (512u << 20) ||
            !memory_region_init_ram(&b->mr, OBJECT(g), name, size, NULL)) {
            return NULL;
        }
        pool_bytes += size;
        b->size = size;
    }
    memset(memory_region_get_ram_ptr(&b->mr), 0, size);
    b->ctx = ctx;
    return b;
}

void *lab_reserve(uint32_t ctx, uint64_t memory, uint64_t bytes)
{
    LabBlob *b = lab_alloc(lab_device, ctx, bytes);
    if (!b) { return NULL; }
    b->memory = memory;
    return memory_region_get_ram_ptr(&b->mr);
}

void lab_release(uint32_t ctx, uint64_t memory)
{
    for (int i = 0; i < LAB_SLOTS; ++i) {
        if (slots[i].ctx == ctx && (!memory || slots[i].memory == memory)) {
            slots[i].memory = 0;
        }
    }
}

static bool lab_new(VirtIOGPU *g, uint32_t id, uint32_t ctx, uint64_t size, uint64_t memory)
{
    LabBlob *b = NULL;
    if (!size || !id || lab_get(id) || virtio_gpu_find_resource(g, id)) { return false; }
    if (memory) {
        for (int i = 0; i < LAB_SLOTS; ++i) {
            if (slots[i].ctx == ctx && slots[i].memory == memory &&
                !slots[i].id && slots[i].size >= size) {
                b = &slots[i];
                break;
            }
        }
    } else {
        b = lab_alloc(g, ctx, size);
    }
    if (!b) { return false; }
    b->id = id;
    return true;
}
static void lab_unmap(VirtIOGPU *g, LabBlob *b)
{
    if (b->mapped) {
        memory_region_del_subregion(&VIRTIO_GPU_BASE(g)->hostmem, &b->mr);
        b->mapped = false;
    }
}
static void lab_clear(VirtIOGPU *g)
{
    lab_reset_all();
    for (int i = 0; i < LAB_SLOTS; i++) {
        lab_unmap(g, &slots[i]);
        slots[i].id = 0;
    }
}

static bool lab_command(VirtIOGPU *g, struct virtio_gpu_ctrl_command *cmd,
                        const uint32_t *req, size_t len)
{
    struct virtio_gpu_ctrl_hdr *h = &cmd->cmd_hdr;
    VirtIOGPUBase *base = VIRTIO_GPU_BASE(g);
    struct virtio_gpu_resp_map_info map = {0};
    uint32_t id = req[6], ctx = h->ctx_id;
    LabBlob *b = lab_get(id);
    uint64_t offset;
    g_autofree uint8_t *packet = NULL;
    bool ok = false;

    switch (h->type) {
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_3D: {
        /* KMD also creates simple, guest-backed BGRA display surfaces using
         * the 3D command. Only translate the single-level 2D subset. */
        if (len < sizeof(struct virtio_gpu_resource_create_3d) || ctx || b || !id ||
            req[7] != 2 || (req[8] != 1 && req[8] != 2) || !req[10] || !req[11] ||
            req[12] != 1 || req[13] != 1 || req[14] || req[15] > 1 || req[16] > 1) {
            fprintf(stderr, "WDDM 3D shape target=%u format=%u size=%ux%u depth=%u array=%u level=%u samples=%u flags=%u\n",
                    req[7], req[8], req[10], req[11], req[12], req[13], req[14], req[15], req[16]);
            break;
        }
        struct virtio_gpu_resource_create_2d image = {
            .hdr = *h, .resource_id = id, .format = req[8], .width = req[10], .height = req[11]
        };
        struct iovec data = { .iov_base = &image, .iov_len = sizeof(image) };
        struct virtio_gpu_ctrl_command local = *cmd;
        local.elem.out_sg = &data;
        local.elem.out_num = 1;
        virtio_gpu_resource_create_2d(g, &local);
        ok = !local.error;
        break;
    }
    case VIRTIO_GPU_CMD_CTX_CREATE:
        ok = len >= 32 && (req[7] & 255) == 4 && lab_context(ctx, true);
        break;
    case VIRTIO_GPU_CMD_CTX_DESTROY:
        ok = lab_context(ctx, false);
        break;
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB:
        if (len >= 56 && req[7] == 2 && !req[9] && (req[8] & 2) && !b && !virtio_gpu_find_resource(g,id)) {
            ok = lab_export_blob(ctx,id,req[10] | (uint64_t)req[11]<<32,req[12] | (uint64_t)req[13]<<32);
            if (ok) { break; }
        }
        ok = len >= 56 && req[7] == 2 && !req[9] &&
             lab_new(g, id, ctx, req[12] | (uint64_t)req[13] << 32,
                     req[10] | (uint64_t)req[11] << 32);
        break;
    case VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB:
        offset = req[8] | (uint64_t)req[9] << 32;
        if (!b || len < 40 || b->mapped || offset % 4096 ||
            offset > base->conf.hostmem || b->size > base->conf.hostmem - offset) { break; }
        for (int i = 0; i < LAB_SLOTS; i++) {
            LabBlob *other = &slots[i];
            if (other->mapped && offset < other->offset + other->size &&
                other->offset < offset + b->size) { goto finish; }
        }
        memory_region_add_subregion(&base->hostmem, offset, &b->mr);
        b->mapped = true;
        b->offset = offset;
        map.hdr.type = VIRTIO_GPU_RESP_OK_MAP_INFO;
        map.map_info = VIRTIO_GPU_MAP_CACHE_CACHED;
        virtio_gpu_ctrl_response(g, cmd, &map.hdr, sizeof(map));
        return true;
    case VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB:
        if (b) { lab_unmap(g, b); ok = true; }
        else if (virtio_gpu_find_resource(g,id)) { ok = true; } /* Never BAR-mapped. */
        break;
    case VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE:
    case VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE:
        ok = b ? b->ctx == ctx : (virtio_gpu_find_resource(g,id) != NULL ||
             lab_share_attach(ctx,id,h->type == VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE));
        break;
    case VIRTIO_GPU_CMD_RESOURCE_UNREF:
        if (!b) {
            if (!lab_share_drop(id)) { return false; }
            ok = true;
            break;
        }
        lab_forget(id);
        lab_unmap(g, b);
        b->id = 0;
        ok = true;
        break;
    case VIRTIO_GPU_CMD_SUBMIT_3D:
        if (len < 32 || id > (1 << 20) || (id & 3)) { break; }
        packet = g_malloc0(id);
        if (iov_to_buf(cmd->elem.out_sg, cmd->elem.out_num, 32, packet, id) != id) { break; }
        ok = lab_submit(ctx, packet, id);
        if (ok && (h->flags & VIRTIO_GPU_FLAG_FENCE)) ok = lab_finish_frame(true);
        break;
    default:
        return false;
    }
finish:
    if (!ok) {
        fprintf(stderr, "WDDM unsupported op=%x ctx=%u id=%u\n", h->type, ctx, id);
    }
    virtio_gpu_ctrl_response_nodata(g, cmd, ok ? VIRTIO_GPU_RESP_OK_NODATA :
                                    VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER);
    return true;
}
