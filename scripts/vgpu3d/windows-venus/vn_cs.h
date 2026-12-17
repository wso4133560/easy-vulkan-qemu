#pragma once
#include "stream.h"
#include <vulkan/vulkan.h>

struct vn_cs_encoder { struct writer out; };
struct vn_cs_decoder { struct reader in; };

static inline void vn_cs_encoder_write(struct vn_cs_encoder *enc, size_t n, const void *p, size_t bytes)
{ put(&enc->out, n, p, bytes); }
static inline void vn_cs_decoder_peek(const struct vn_cs_decoder *dec, size_t n, void *p, size_t bytes)
{ peek(&dec->in, n, p, bytes); }
static inline void vn_cs_decoder_read(struct vn_cs_decoder *dec, size_t n, void *p, size_t bytes)
{ take(&dec->in, n, p, bytes); }
static inline void vn_cs_decoder_set_fatal(const struct vn_cs_decoder *dec)
{ CHECK(false); }

/* The probe uses opaque 64-bit client IDs instead of Mesa object pointers. */
static inline uint64_t vn_cs_handle_load_id(const void **handle, VkObjectType type)
{ return (uintptr_t)*handle; }
static inline void vn_cs_handle_store_id(void **handle, uint64_t id, VkObjectType type)
{ CHECK((uintptr_t)*handle == id); }
static inline bool vn_cs_renderer_protocol_has_api_version(uint32_t version)
{ return version <= VK_API_VERSION_1_1; }
static inline bool vn_cs_renderer_protocol_has_extension(uint32_t id)
{
#ifdef EVQ_GUEST
    return id == 385; /* VK_MESA_venus_protocol */
#else
    return false;
#endif
}
