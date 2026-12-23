#!/usr/bin/env python3
"""Exercise the actual EGL pool and timed codec on two threads without QEMU."""
import argparse
from pathlib import Path
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent

HARNESS = r'''
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <pthread.h>
#include <assert.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include "evq_h264.h"
#define error_report(...) fprintf(stderr, __VA_ARGS__)
#define error_report_once(...) fprintf(stderr, __VA_ARGS__)
#define container_of(ptr, type, member) ((type *)(ptr))
static EGLConfig qemu_egl_config;
@TYPES@
typedef struct {
    GLuint framebuffer, texture;
    int width, height;
    bool delete_texture;
} egl_fb;
typedef struct {
    EvqTexture direct;
    egl_fb blit_fb, spare_fb;
    bool rotate;
} egl_dpy;
static void egl_fb_setup_new_tex(egl_fb *f, int w, int h)
{
    f->width = w;
    f->height = h;
    glGenTextures(1, &f->texture);
    glBindTexture(GL_TEXTURE_2D, f->texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &f->framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, f->framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, f->texture, 0);
    f->delete_texture = true;
}
static void egl_fb_destroy(egl_fb *f)
{
    glDeleteFramebuffers(1, &f->framebuffer);
    if (f->delete_texture) {
        glDeleteTextures(1, &f->texture);
    }
    *f = (egl_fb) { 0 };
}
static unsigned slot;
@ROTATE@
@PRODUCTION@
static EvqPool pool;
static pthread_barrier_t barrier;
static void *encode(void *unused)
{
    EvqAvc *session = NULL;
    (void)unused;
    for (int i = 0; i < 181 + DIRECT; ++i) {
        EvqAvcOutput out;
        EvqStages t;
        pthread_barrier_wait(&barrier);
        if (i % 13 == 0) {
            usleep(24000);
        }
        assert(pool.ready(&pool));
        assert(glIsTexture(pool.names[slot]));
        assert(evq_avc_timed(&session, W, H, pool.names[slot], i == 83 || i == 181, &out, &t));
        assert((t.registered != 0) == (i < (DIRECT ? 2 : 3)));
        assert((out.flags != 0) == (i == 0 || i == 83 || i == 181));
        assert(fwrite(out.bytes, 1, out.count, stdout) == out.count);
        pthread_barrier_wait(&barrier);
    }
    pthread_barrier_wait(&barrier);
    evq_avc_close(&session);
    pool.destroy(&pool);
    return NULL;
}
int main(void)
{
@SETUP@
    qemu_egl_config = config;
    egl_dpy d = { .direct = { .w = W, .h = H }, .blit_fb = {
        .framebuffer = fbo, .texture = tex, .width = W, .height = H, .delete_texture = true,
    } };
    pthread_t thread;
    assert(!pthread_barrier_init(&barrier, NULL, 2));
    assert(!pthread_create(&thread, NULL, encode, NULL));
    for (int i = 0; i < 181; i++) {
        if (DIRECT) {
            evq_next_target(&d);
            glBindFramebuffer(GL_FRAMEBUFFER, d.blit_fb.framebuffer);
        }
        glEnable(GL_SCISSOR_TEST);
        for (int j = 0; j < 8; ++j) {
            for (int k = 0; k < 2; ++k) {
                int c = ((i >> j) & 1) ^ k;
                glScissor(j * W / 8, k * H / 2, W / 8, H / 2);
                glClearColor(c, !c, k, 1);
                glClear(GL_COLOR_BUFFER_BIT);
            }
        }
        glDisable(GL_SCISSOR_TEST);
        if (DIRECT) {
            d.direct.name = d.blit_fb.texture;
            assert(evq_pool_handoff(&d.direct, &pool, &slot));
            assert(slot == (unsigned)(i % 2));
            assert(pool.names[slot] == d.blit_fb.texture && !pool.names[2]);
            assert(!d.blit_fb.delete_texture && !d.spare_fb.delete_texture);
        } else {
            slot = i % 3;
            assert(evq_pool_copy(&d.direct, &pool, slot));
        }
        pthread_barrier_wait(&barrier);
        if (DIRECT && i == 180) {
            /* Repeat the final image with a forced IDR and no new draw. */
            unsigned last = slot;
            pthread_barrier_wait(&barrier);
            assert(evq_pool_handoff(&d.direct, &pool, &slot));
            assert(slot == last && pool.names[slot] == d.blit_fb.texture);
            pthread_barrier_wait(&barrier);
        }
        /* A delayed consumer must not see any subsequent drawing. */
        if (DIRECT) {
            evq_next_target(&d);
            evq_next_target(&d);
            assert(d.blit_fb.texture != pool.names[slot]);
            glBindFramebuffer(GL_FRAMEBUFFER, d.blit_fb.framebuffer);
        }
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glFlush();
        pthread_barrier_wait(&barrier);
    }
    egl_fb_destroy(&d.blit_fb);
    if (DIRECT) {
        egl_fb_destroy(&d.spare_fb);
    }
    pthread_barrier_wait(&barrier);
    assert(!pthread_join(thread, NULL));
    pthread_barrier_destroy(&barrier);
    assert(!glIsTexture(tex));
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(display, surface);
    eglDestroyContext(display, ctx);
    eglTerminate(display);
    return 0;
}
'''


def run(ui, headers, dest, w, h, direct):
    setup = (HERE / 'probe.c').read_text().split('int main(void)\n{')[1].split('    for (int i = 0;')[0]
    setup = setup.replace('eglGetPlatformDisplay(', 'eglGetPlatformDisplayEXT(')
    setup = setup.replace('320, 192', 'W, H').replace('REQUIRE(', 'assert(')
    setup = setup.replace('    EvqAvc *session = NULL;', '')
    types = (ui / 'evq_gl.h').read_text()
    egl = (ui / 'evq_egl.inc').read_text()
    code = HARNESS.replace('@SETUP@', setup).replace(
        '@TYPES@', types[types.index('typedef struct EvqTexture'):types.index('bool evq_gl_offer')]).replace(
        '@ROTATE@', egl[egl.index('static void evq_next_target'):egl.index('static void evq_abandon')]).replace(
        '@PRODUCTION@', egl[egl.index('static bool evq_pool_current'):egl.index('static bool evq_offer_composite')])
    src, exe = dest / 'probe.c', dest / 'check'
    src.write_text(code)
    subprocess.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread',
                    '-isystem', headers, '-I', ui, f'-DW={w}', f'-DH={h}', f'-DDIRECT={int(direct)}', src,
                    ui / 'evq_nvenc.c', '-lepoxy', '-ldl', '-o', exe], check=True)
    data = subprocess.check_output([exe], timeout=60)
    rgb = subprocess.check_output(['ffmpeg', '-nostdin', '-v', 'error', '-xerror',
                                   '-f', 'h264', '-i', 'pipe:0', '-vsync', '0', '-vf',
                                   'scale=in_color_matrix=bt709', '-pix_fmt', 'rgb24',
                                   '-f', 'rawvideo', 'pipe:1'], input=data, timeout=60)
    frames = 181 + int(direct)
    assert len(rgb) == frames * w * h * 3
    worst = 0
    for i in range(frames):
        for j in range(8):
            for k in range(2):
                off = 3 * ((i * h + h * (1 + 2*k)//4) * w + w * (2*j+1)//16)
                c = ((min(i, 180) >> j) & 1) ^ k
                worst = max(worst, *(abs(rgb[off+a]-b*255) for a, b in enumerate((c, 1-c, k))))
    assert worst <= 12, worst
    print(f'PASS {w}x{h} direct={direct} 181 unique frames, {frames} outputs, {16*frames} samples, {2 if direct else 3} registrations, max error {worst}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('overlay', type=Path)
    parser.add_argument('--nvcodec-include', required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        for size in [(320, 192), (640, 384)]:
            for direct in (False, True):
                run(args.overlay, args.nvcodec_include, Path(temp), *size, direct)
