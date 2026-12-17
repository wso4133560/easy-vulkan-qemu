/* SPDX-License-Identifier: GPL-2.0-or-later
 * Local Windows Workbench experiment. Included from the staged ui/vnc.h.
 */
#define EVQ_ENCODING_SHM 0x45565131 /* EVQ1 */
#define EVQ_MAP_BYTES (33u * 1024u * 1024u)
#define EVQ_ENCODING_GPU 0x45565132 /* EVQ2 */
void evq_gpu_close(void *);
int evq_gpu_begin(void **, const unsigned char *, unsigned, unsigned, const void *, unsigned);
void evq_gpu_rect(void *, unsigned, unsigned, unsigned, unsigned, const void *, unsigned);
int evq_gpu_end(void *);
typedef struct EvqMapping {
    HANDLE handle;
    uint8_t *base;
    uint8_t id[16];
    uint8_t gpu_id[16];
    void *gpu;
    bool gpu_failed;
} EvqMapping;

static inline void evq_mapping_close(EvqMapping *map)
{
    evq_gpu_close(map->gpu);
    if (map->base) {
        UnmapViewOfFile(map->base);
    }
    if (map->handle) {
        CloseHandle(map->handle);
    }
    *map = (EvqMapping){0};
}
