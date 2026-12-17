#pragma once
#include "stream.h"
#include "vulkan.h"

typedef uint64_t vkr_object_id;
struct vkr_object {
    union { uint64_t u64; } handle;
    VkObjectType type;
};
#ifdef EVQ_WDDM
#include "lab-objects.h"
#else
static struct vkr_object objects[128];

static void bind_object(uintptr_t id, VkObjectType type, uintptr_t native)
{
    CHECK(id && id < 128 && native && !objects[id].handle.u64);
    objects[id] = (struct vkr_object){{native}, type};
}
#endif

struct vkr_cs_encoder { struct writer out; };
struct vkr_cs_decoder {
    struct reader in;
    size_t offset;
    _Alignas(16) uint8_t pool[4 * MAX_PACKET];
};

static inline bool vkr_cs_encoder_acquire(struct vkr_cs_encoder *e) { return true; }
static inline void vkr_cs_encoder_release(struct vkr_cs_encoder *e) {}
static inline void vkr_cs_encoder_write(struct vkr_cs_encoder *e, size_t n, const void *p, size_t bytes)
{ put(&e->out, n, p, bytes); }
static inline void vkr_cs_decoder_read(struct vkr_cs_decoder *d, size_t n, void *p, size_t bytes)
{ take(&d->in, n, p, bytes); }
static inline void vkr_cs_decoder_peek(const struct vkr_cs_decoder *d, size_t n, void *p, size_t bytes)
{ peek(&d->in, n, p, bytes); }

static inline void vkr_cs_decoder_set_fatal(const struct vkr_cs_decoder *d)
{ CHECK(false); }
static inline bool vkr_cs_decoder_get_fatal(const struct vkr_cs_decoder *d)
{ return false; }
static inline void *vkr_cs_decoder_lookup_object(const struct vkr_cs_decoder *d,
                                                 uint64_t id, VkObjectType type)
{
    if (!id) return NULL;
#ifdef EVQ_WDDM
    return lab_lookup(id, type);
#else
    CHECK(id < 128 && objects[id].type == type && objects[id].handle.u64);
    return &objects[id];
#endif
}

static inline void vkr_cs_decoder_reset_temp_pool(struct vkr_cs_decoder *d)
{ d->offset = 0; }
static inline void *vkr_cs_decoder_alloc_temp(struct vkr_cs_decoder *d, size_t size)
{
    CHECK(size <= sizeof(d->pool) - d->offset);
    void *p = d->pool + d->offset;
    d->offset += (size + 15) & ~(size_t)15;
    return memset(p, 0, size);
}
static inline void *vkr_cs_decoder_alloc_temp_array(struct vkr_cs_decoder *d, size_t size, size_t count)
{
    CHECK(size && count <= sizeof(d->pool) / size);
    return vkr_cs_decoder_alloc_temp(d, size * count);
}
static inline void *vkr_cs_decoder_get_blob_storage(struct vkr_cs_decoder *d, size_t size)
{
    CHECK(size && size <= d->in.left);
    return vkr_cs_decoder_alloc_temp(d, size);
}
static inline void *vkr_cs_encoder_get_blob_storage(struct vkr_cs_encoder *e, size_t offset, size_t size)
{ return NULL; }
static inline bool vkr_cs_handle_indirect_id(VkObjectType type)
{ return false; }
static inline uint64_t vkr_cs_handle_load_id(const void **handle, VkObjectType type)
{ return (uintptr_t)*handle; }
static inline void vkr_cs_handle_store_id(void **handle, uint64_t id, VkObjectType type)
{ *handle = (void *)(uintptr_t)id; }
