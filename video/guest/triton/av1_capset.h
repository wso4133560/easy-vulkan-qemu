#ifndef VGPU_AV1_CAPSET_H
#define VGPU_AV1_CAPSET_H

#include <stdint.h>

#define VGPU_AV1_CAPSET_ID 63u
#define VGPU_AV1_CAPSET_VERSION 1u
#define VGPU_AV1_CAPSET_MAGIC UINT32_C(0x31415645) /* EVA1 */
#define VGPU_AV1_CAPSET_NV12 UINT32_C(1)

struct vgpu_av1_capset {
    uint32_t magic;
    uint32_t size;
    uint32_t version;
    uint32_t flags;
};

static inline int vgpu_av1_capset_supports_nv12(const struct vgpu_av1_capset *caps)
{
    return caps->magic == VGPU_AV1_CAPSET_MAGIC &&
           caps->size == sizeof(*caps) &&
           caps->version == VGPU_AV1_CAPSET_VERSION &&
           (caps->flags & VGPU_AV1_CAPSET_NV12) != 0;
}

#endif
