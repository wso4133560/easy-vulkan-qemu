/* SPDX-License-Identifier: GPL-2.0-or-later
 * Dedicated, opt-in Windows driver experiment. Standard 2D stays in QEMU. */
#include "venus_hw.h"
#include "qemu/timer.h"

extern void lab_capset(struct virgl_renderer_capset_venus *c);
extern bool lab_finish_frame(bool wait);
#include "resources.inc"
static uint32_t lab_count;
extern void lab_poll(void);
extern void lab_scanout(uint32_t width, uint32_t height);
static QEMUTimer *lab_timer;

static void wddm_tick(void *opaque)
{
    struct virtio_gpu_scanout *screen = &lab_device->parent_obj.scanout[0];
    lab_scanout(screen->width, screen->height);
    lab_poll();
    timer_mod(lab_timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 2);
}

static void wddm_init(VirtIOGPU *g)
{
    VirtIOGPUBase *b = VIRTIO_GPU_BASE(g);
    if (g_strcmp0(g_getenv("EVQ_WDDM_LAB"), "1") || !b->conf.hostmem || lab_device) {
        return;
    }
    lab_device = g;
    lab_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, wddm_tick, NULL);
    wddm_tick(NULL);
    b->conf.flags |= (1 << VIRTIO_GPU_FLAG_RUTABAGA_ENABLED) |
                     (1 << VIRTIO_GPU_FLAG_BLOB_ENABLED) |
                     (1 << VIRTIO_GPU_FLAG_CONTEXT_INIT_ENABLED);
    b->virtio_config.num_capsets = 1;
    fprintf(stderr, "WDDM lab: hostmem=%" PRIu64 "\n", (uint64_t)b->conf.hostmem);
}

static void wddm_reset(VirtIOGPU *g)
{
    if (g == lab_device) {
        lab_clear(g);
        lab_count = 0;
        fprintf(stderr, "WDDM reset\n");
    }
}

static bool wddm_process(VirtIOGPU *g, struct virtio_gpu_ctrl_command *cmd)
{
    struct virtio_gpu_ctrl_hdr *h = &cmd->cmd_hdr;
    struct virtio_gpu_resp_capset_info ci = {0};
    struct {
        struct virtio_gpu_ctrl_hdr hdr;
        struct virgl_renderer_capset_venus venus;
    } caps = {0};
    uint32_t req[24] = {0};
    size_t len;
    uint32_t rc = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;

    if (g != lab_device) {
        return false;
    }
    if (!lab_finish_frame(h->type!=VIRTIO_GPU_CMD_SUBMIT_3D)) {
        virtio_gpu_ctrl_response_nodata(g, cmd, VIRTIO_GPU_RESP_ERR_UNSPEC);
        return true;
    }
    len = iov_to_buf(cmd->elem.out_sg, cmd->elem.out_num, 0, req, sizeof(req));
    if (g_getenv("EVQ_LAB_DESKTOP_GATE") && h->type==VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D && len>=56) {
        static unsigned transfers;
        struct virtio_gpu_simple_resource *fb=virtio_gpu_find_resource(g,req[12]);
        if (transfers++<24 && fb) {
            fprintf(stderr,"OUTPUT id=%u size=%ux%u backing=%u\n",req[12],req[8],req[9],fb->iov_cnt);
        }
    }
    if (g_getenv("EVQ_LAB_DESKTOP_GATE") && (h->type==VIRTIO_GPU_CMD_SET_SCANOUT ||
        h->type==VIRTIO_GPU_CMD_SET_SCANOUT_BLOB) && req[11]) {
        static unsigned scanouts;
        if (scanouts++<12) fprintf(stderr,"DISPLAY op=%x id=%u size=%ux%u\n",
                                  h->type,req[11],req[8],req[9]);
    }
    if (++lab_count < 120 || (h->type >= 0x200 && lab_count < 500)) {
        fprintf(stderr, "WDDM op=%x ctx=%u flags=%x ring=%u bytes=%zu args=%x,%x,%x,%x,%x,%x,%x,%x\n",
                h->type, h->ctx_id, h->flags, h->ring_idx, len,
                req[6], req[7], req[8], req[9], req[10], req[11], req[12], req[13]);
    }
    switch (h->type) {
    case VIRTIO_GPU_CMD_GET_CAPSET_INFO:
        if (len < 32 || req[6]) { break; }
        ci.hdr.type = VIRTIO_GPU_RESP_OK_CAPSET_INFO;
        ci.capset_id = VIRTIO_GPU_CAPSET_VENUS;
        ci.capset_max_size = sizeof(caps.venus);
        virtio_gpu_ctrl_response(g, cmd, &ci.hdr, sizeof(ci));
        return true;
    case VIRTIO_GPU_CMD_GET_CAPSET:
        if (len < 32 || req[6] != VIRTIO_GPU_CAPSET_VENUS || req[7]) { break; }
        caps.hdr.type = VIRTIO_GPU_RESP_OK_CAPSET;
        lab_capset(&caps.venus);
        virtio_gpu_ctrl_response(g, cmd, &caps.hdr, sizeof(caps));
        return true;
    default:
        return lab_command(g, cmd, req, len);
    }
    virtio_gpu_ctrl_response_nodata(g, cmd, rc);
    return true;
}
