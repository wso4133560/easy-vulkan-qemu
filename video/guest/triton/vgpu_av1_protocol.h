#ifndef VGPU_AV1_PROTOCOL_H
#define VGPU_AV1_PROTOCOL_H

#include <stdint.h>

#define VGPU_AV1_MIN_EXTENT 128u
#define VGPU_AV1_MAX_WIDTH 1920u
#define VGPU_AV1_MAX_HEIGHT 1088u
#define VGPU_AV1_LEGACY_WIDTH 1280u
#define VGPU_AV1_LEGACY_HEIGHT 720u
#define VGPU_AV1_TILE_LIMIT 256u

enum vgpu_av1_record {
    VGPU_AV1_STREAM_PICTURE = 3,
    VGPU_AV1_STREAM_OPEN = 4,
};

static inline int vgpu_av1_extent_supported(uint32_t width, uint32_t height)
{
    return width >= VGPU_AV1_MIN_EXTENT && width <= VGPU_AV1_MAX_WIDTH &&
           height >= VGPU_AV1_MIN_EXTENT && height <= VGPU_AV1_MAX_HEIGHT &&
           ((width | height) & 1u) == 0;
}

static inline uint32_t vgpu_av1_nv12_size(uint32_t width, uint32_t height)
{
    return width * height * 3u / 2u;
}

#endif
