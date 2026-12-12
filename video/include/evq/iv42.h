#ifndef IV42_PROTOCOL_H
#define IV42_PROTOCOL_H
#include <stdint.h>
#define IV_UNIT (1024u * 1024u)
#define IV_BYTES (32u * IV_UNIT)
#define IV_SLOTS 2u
#define IV_STRIDE (16u * IV_UNIT)
#define IV_CTL 4096u
#define IV_INPUT (1u * IV_UNIT)
#define IV_OUTPUT (8u * IV_UNIT)
#define IV_MAGIC "EDGEIV42"
#define IV_ORPHAN 0xffffffffu
enum { IV_OPEN=1, IV_PICTURE=2, IV_CLOSE=3 };
struct iv_map_event { uint32_t pid, origin; uint64_t tick_ms; };
struct iv42_header { char magic[8]; uint32_t version, size, next_session, epoch, maps; struct iv_map_event events[128]; };
struct iv42_ctl {
    uint32_t owner, request, completed, session;
    uint32_t op, width, height, picture_bytes, tile_count, bit_bytes;
    uint32_t status, result_bytes;
};
#endif
