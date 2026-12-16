#!/usr/bin/env python3
"""Run the generated QEMU 2D eligibility and hand-back functions against controlled resources.

Only the caller, resource lookup, allocation, GL context query and restore callback are
test doubles. The tested TRANSFER implementation and validated gather come from the overlay.
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

TEST = r"""
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/uio.h>
#include "evq_upload.h"
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2
#define VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM 1
#define VIRTIO_GPU_RESOURCE_FLAG_Y_0_TOP 1
#define g_free free
#define g_clear_pointer(pp,fn) do { fn(*(pp)); *(pp)=NULL; } while (0)
enum { W=17, H=8, B=W*H*4 };
struct virtio_gpu_transfer_to_host_2d {
    struct { uint32_t x,y,width,height; } r;
    uint32_t resource_id;
    uint64_t offset;
};
typedef struct {
    struct {
        struct { int max_outputs; } conf;
        struct { uint32_t resource_id; EvqUpload *con; } scanout[2];
    } parent_obj;
} VirtIOGPU;
static struct virtio_gpu_virgl_resource {
    bool plain_2d;
    struct {uint32_t width,height,format;} base;
    struct iovec *upload_iov;
    unsigned upload_niov;
} resource;
static struct virgl_renderer_resource_info { uint32_t tex_id,flags; } info;
static bool core,deny,unavailable;
static unsigned returned;
static uint8_t restored[B];
static void restore(EvqUpload *u)
{
    assert(u->pixels);
    memcpy(restored,u->pixels,B);
    free(u->pixels);
    u->pixels=NULL;
    returned++;
}
static EvqUpload *evq_find_upload(EvqUpload *con) { return con; }
static bool epoxy_is_desktop_gl(void) { return true; }
static int epoxy_gl_version(void) { return 46; }
static bool epoxy_has_gl_extension(const char *s) { (void)s; return !core; }
static void *g_try_malloc_n(size_t n, size_t stride) { return deny ? NULL : malloc(n*stride); }
static struct virtio_gpu_virgl_resource *virtio_gpu_virgl_find_resource(VirtIOGPU *g, uint32_t id)
{
    (void)g;
    return id==9 ? &resource : NULL;
}
static int virgl_renderer_resource_get_info(uint32_t id, struct virgl_renderer_resource_info *out)
{
    assert(id==9);
    *out=info;
    return unavailable;
}
@GENERATED@
int main(void)
{
    uint8_t data[B], expected[B];
    struct iovec vec[]={{NULL,0},{data,13},{NULL,0},{data+13,7},{data+20,B-20}};
    EvqUpload u={.w=W,.h=H,.source=33,.available=true,.release=restore};
    VirtIOGPU g={0};
    struct virtio_gpu_transfer_to_host_2d t={{0,0,W,H},9,0};
    g.parent_obj.conf.max_outputs=2;
    g.parent_obj.scanout[0].resource_id=9;
    resource.base.width=W;
    resource.base.height=H;
    resource.base.format=VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    resource.plain_2d=true;
    resource.upload_iov=vec;
    resource.upload_niov=5;
    info.tex_id=33;
    info.flags=VIRTIO_GPU_RESOURCE_FLAG_Y_0_TOP;
    for (int i=0;i<B;i++) data[i]=expected[i]=(uint8_t)i;
#define BYPASS() do { assert(!evq_2d_transfer(&g,&t)); assert(!u.pixels); } while (0)
    BYPASS(); /* no subscriber */
    g.parent_obj.scanout[0].con=&u;
    t.resource_id=2; BYPASS(); t.resource_id=9;
    t.r.height=1; BYPASS(); t.r.height=H;
    u.available=false; BYPASS(); u.available=true;
    u.blocked=true; BYPASS(); u.blocked=false;
    g.parent_obj.scanout[1].resource_id=9; BYPASS(); g.parent_obj.scanout[1].resource_id=0;
    info.tex_id=34; BYPASS(); info.tex_id=33;
    info.flags=0; BYPASS(); info.flags=1;
    unavailable=true; BYPASS(); unavailable=false;
    deny=true; BYPASS(); deny=false;
    resource.base.format=77; BYPASS(); resource.base.format=1;
    resource.base.width=W+1; BYPASS(); resource.base.width=W;
    resource.upload_niov=4; BYPASS(); resource.upload_niov=5;
    assert(!u.sessions && !u.transfers && !returned);
    assert(evq_2d_transfer(&g,&t));
    memset(data,0x69,B); /* guest immediately reuses the backing */
    assert(!memcmp(u.pixels,expected,B));
    t.r.x=5; t.r.y=1; t.r.width=4; t.r.height=3;
    t.offset=3; /* distinct source offset and destination x,y, rows cross vectors */
    assert(evq_2d_transfer(&g,&t));
    for (int i=1;i<=3;i++) memset(expected+(i*W+5)*4,0x69,16);
    assert(!memcmp(u.pixels,expected,B) && u.transfers==2 && u.multi==2);
    t.offset=UINT64_MAX; BYPASS();
    assert(returned==1 && !memcmp(expected,restored,B));
    t=(struct virtio_gpu_transfer_to_host_2d){{0,0,W,H},9,0};
    assert(evq_2d_transfer(&g,&t));
    evq_other_use(&g,4); assert(u.pixels && resource.plain_2d);
    evq_other_use(&g,9); assert(!u.pixels && !resource.plain_2d && returned==2);
    BYPASS(); /* a 3D attachment permanently disqualifies this resource */
    resource.plain_2d=true; /* object re-created with the same id */
    struct iovec single={data,B};
    resource.upload_iov=&single; resource.upload_niov=1;
    BYPASS(); /* no new CPU gather on the contiguous compatibility path */
    core=true;
    memset(data,0xb7,B);
    assert(evq_2d_transfer(&g,&t));
    assert(!memcmp(u.pixels,data,B));
    evq_return_primary(&g,9);
    assert(returned==3 && !memcmp(restored,data,B));
    assert(u.sessions==3 && u.full==3 && u.core==1);
    puts("PASS generated 2D transfer, partial admission, split rows, backing reuse, "
         "single-IOV compatibility, disqualification, restore and new generation");
}
"""


def run(overlay, sanitize=False):
    source = (overlay / "virtio-gpu-virgl.c").read_text()
    start = source.index("static EvqUpload *evq_primary(")
    end = source.index("\n#if VIRGL_RENDERER_CALLBACKS_VERSION", start)
    with tempfile.TemporaryDirectory() as root:
        main = Path(root) / "admission.c"
        main.write_text(TEST.replace("@GENERATED@", source[start:end]))
        binary = Path(root) / "admission"
        flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"] if sanitize else []
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        "-I", overlay, main, "-o", binary], check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("overlay", type=Path)
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    run(args.overlay, args.sanitize)
