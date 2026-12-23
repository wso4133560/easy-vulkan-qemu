#!/usr/bin/env python3
"""Real GL readback test for a detached display with unflushed transfers.

Drive the generated main-loop transition routines with an explicit unmap completion.
No GPU worker is needed for this controlled ordering test.
"""
from pathlib import Path
import subprocess
import argparse
import tempfile
import verify_pool

HERE = Path(verify_pool.__file__).resolve().parent
TEST = r"""
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <stdlib.h>
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/uio.h>
#define g_free free
#define container_of(ptr, type, member) ((type *)(ptr))
#define error_report(...) fprintf(stderr,__VA_ARGS__)
#define W 320
#define H 192
#define SIZE (W*H*4)
@TYPES@
#include "evq_upload.h"
#include "evq_upload_gl.h"
@BINDING@
typedef struct { GLuint framebuffer, texture; int width, height; bool delete_texture; } egl_fb;
#define surface_width(ds) W
#define surface_height(ds) H
typedef struct {
    EvqTexture direct;
    EvqUpload upload;
    EvqEglBinding owner, saved;
    egl_fb blit_fb,spare_fb,guest_fb;
    struct {int con;} dcl;
    void *ds;
    bool switched,rotate,first_gl,published;
} egl_dpy;
@FB@
static int updates;
static bool reserved;
static unsigned char src[SIZE],committed[SIZE],seen[SIZE];
static void egl_fb_setup_for_tex(egl_fb *fb,int w,int h,GLuint tex,bool own)
{
    assert(w==W && h==H && !own && !reserved);
    fb->width=w;
    fb->height=h;
    fb->texture=tex;
    glGenFramebuffers(1,&fb->framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER,fb->framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE);
}
static void egl_fb_read(void *dst,egl_fb *fb)
{
    (void)dst;
    assert(!reserved);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,fb->framebuffer);
    glReadPixels(0,0,W,H,GL_BGRA,GL_UNSIGNED_BYTE,seen);
}
static void qemu_console_update(int con,int x,int y,int w,int h)
{
    assert(!reserved && !con && !x && !y && w==W && h==H);
    updates++;
}
static void evq_compose(egl_dpy *d)
{
    (void)d;
    assert(!"must not sample an unpublished guest texture");
}
@CANCEL@
@TRANSITION@
#ifdef EVQ_TEST_FIRST
static int first_stride = W*4;
#define surface_data(ds) ((uint8_t *)(ds))
#define surface_stride(ds) first_stride
@FIRST@

static void check_first(egl_dpy *d, egl_fb *guest)
{
    GLint value;
    GLuint pbo;
    assert(d->published && !d->blit_fb.framebuffer && !d->spare_fb.framebuffer);
    d->ds = seen;
    first_stride += 4;
    assert(!evq_first_target(d, W, H));
    first_stride = W*4;
    glGenBuffers(1, &pbo);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, 8, NULL, GL_STREAM_DRAW);
    glBindTexture(GL_TEXTURE_2D, guest->texture);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, guest->framebuffer);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, W + 4);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 1);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 2);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 8);

    assert(evq_first_target(d, W, H));
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &value);
    assert(!value);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &value);
    assert(value == guest->framebuffer);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &value);
    assert(value == guest->texture);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &value);
    assert(value == pbo);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &value);
    assert(value == W + 4);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &value);
    assert(value == 1);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &value);
    assert(value == 2);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &value);
    assert(value == 8);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glDeleteBuffers(1, &pbo);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    GLuint id = d->blit_fb.texture;
    assert(id && id != guest->texture && !d->upload.pixels);
    assert(!evq_first_target(d, W-1, H));
    d->blit_fb.delete_texture = false;
    assert(!evq_first_target(d, W, H));
    d->blit_fb.delete_texture = true;
    memset(seen, 0x5a, SIZE);
    assert(evq_first_target(d, W, H));
    assert(id == d->blit_fb.texture);
    egl_fb_read(NULL, &d->blit_fb);
    assert(!memcmp(seen, committed, SIZE));
    evq_cancel_snapshot(d);
    assert(!d->published);
    egl_fb_destroy(&d->blit_fb);
    assert(!glIsTexture(id) && glIsTexture(guest->texture));
}
#endif
int main(void)
{
@SETUP@
    glDeleteFramebuffers(1,&fbo);
    glDeleteTextures(1,&tex);
    for (int pass=0;pass<5;pass++) {
        egl_dpy d={.direct={.w=W,.h=H},.upload={.w=W,.h=H},.rotate=true};
        d.first_gl=true;
        EvqSnapshot job={0};
        egl_fb guest={0};
        egl_fb_setup_new_tex(&guest,W,H);
        egl_fb_setup_new_tex(&d.blit_fb,W,H);
        egl_fb_setup_new_tex(&d.spare_fb,W,H);
        GLuint names[2]={d.blit_fb.texture,d.spare_fb.texture};
        d.blit_fb.delete_texture=false;
        d.spare_fb.delete_texture=false;
        d.owner=evq_binding();
        d.direct.name=names[0];
        d.upload.source=guest.texture;
        d.guest_fb=guest;
        d.upload.pixels=malloc(SIZE);
        struct iovec iov={src,SIZE};
        for(int j=0;j<SIZE;j++)src[j]=committed[j]=(uint8_t)(j+pass);
        assert(evq_gather(&d.upload,&iov,1,0,0,0,W,H));
        assert(evq_upload_paint(&d.upload,names[0]));
        evq_cancel_snapshot(&d);
        assert(!d.upload.unpublished);
        reserved=(pass!=2 && pass!=4);
        if(pass==3) {
#ifdef EVQ_TEST_FIRST
            d.published=true;
#endif
            evq_abandon(&d.direct);
            assert(!d.published);
            assert(d.upload.blocked && !d.upload.pixels);
            glDeleteTextures(2,names);
            egl_fb_destroy(&guest);
            continue;
        }
        if(pass!=4)memset(src,0xec,SIZE);
        assert(evq_gather(&d.upload,&iov,1,0,0,0,W,H));
        assert(d.upload.unpublished);
        /* A complete GL publication without any later pending transfer. */
        if(pass==4)evq_cancel_snapshot(&d);
#ifdef EVQ_TEST_EXTERNAL
        /* The dma-buf source has no unpublished CPU transfer. Simulate a
         * newer guest image by dropping the staging buffer before detach. */
        evq_upload_forget(&d.upload);
        d.upload.unpublished=false;
        d.upload.external=true;
#endif
        if(reserved)d.upload.pending=&job;
        updates=0;
        assert(evq_bind(&d.direct));
        evq_restore(&d.direct,true,reserved);
        assert(!d.upload.pixels);
#ifdef EVQ_TEST_EXTERNAL
        assert(!d.upload.restores);
#else
        assert(d.upload.restores==1);
#endif
        if(reserved) {
            assert(!d.published);
            assert(job.tex && job.finish && updates==0);
            if(pass==1)evq_cancel_snapshot(&d);
            reserved=false;
            if(job.tex)job.finish(&job);
        }
        assert(!job.tex && !d.upload.pending);
        if(pass==1)assert(updates==0);
        else assert(updates==1 && !memcmp(seen,committed,SIZE));
#if defined(EVQ_TEST_FIRST) && defined(EVQ_TEST_EXTERNAL)
        if(pass==1)assert(!d.published);
        else check_first(&d, &guest);
#endif
#ifndef EVQ_TEST_EXTERNAL
#ifdef EVQ_TEST_FIRST
        if(pass==4)check_first(&d,&guest);
        else assert(!d.published);
#else
        assert(!d.published);
#endif
        egl_fb_read(NULL,&guest);
        assert(!memcmp(seen,src,SIZE));
#endif
        glDeleteTextures(2,names);
        egl_fb_destroy(&guest);
        assert(glGetError()==GL_NO_ERROR);
    }
    eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(display,ctx);
    eglDestroySurface(display,surface);
    eglTerminate(display);
    puts("PASS deferred snapshot after unmap, generation cancellation, synchronous safe side, lost context");
}
"""

def run(ui):
    setup = (HERE / 'probe.c').read_text().split('int main(void)\n{')[1].split('    for (int i = 0;')[0]
    setup = setup.replace('eglGetPlatformDisplay(', 'eglGetPlatformDisplayEXT(').replace('REQUIRE(', 'assert(')
    setup = setup.replace('    EvqAvc *session = NULL;', '')
    types = (ui / 'evq_gl.h').read_text()
    egl = (ui / 'evq_egl.inc').read_text()
    display = (ui / 'egl-headless.c').read_text()
    fb = verify_pool.HARNESS
    main = TEST.replace('@TYPES@', types[types.index('typedef struct EvqTexture'):types.index('bool evq_gl_offer')])
    main = main.replace('@BINDING@', display[display.index('typedef struct EvqEglBinding'):display.index('typedef struct egl_dpy')])
    main = main.replace('@CANCEL@', display[display.index('static void evq_cancel_snapshot'):display.index('static void egl_refresh')])
    main = main.replace('@TRANSITION@', egl[:egl.index('static bool evq_pool_current')])
    first = 'static bool evq_first_target' in egl
    helpers = ''
    if first:
        helpers = (egl[egl.index('static bool evq_new_target'):egl.index('static bool evq_pool_handoff')]
                   + egl[egl.index('static bool evq_first_target'):egl.index('static void evq_offer_first')])
        main = '#define EVQ_TEST_FIRST\n' + main
    main = main.replace('@FIRST@', helpers)
    main = main.replace('@FB@', fb[fb.index('static void egl_fb_setup_new_tex'):fb.index('static unsigned slot;')])
    with tempfile.TemporaryDirectory() as root:
        src = Path(root) / 'test.c'
        binary = Path(root) / 'snapshot'
        src.write_text(main.replace('@SETUP@', setup))
        subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror','-Wno-sign-compare','-I',ui,src,'-lepoxy','-o',binary],check=True)
        subprocess.run([binary],check=True,timeout=20)
        if (ui / "evq_scanout.h").exists():
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-sign-compare', '-DEVQ_TEST_EXTERNAL', '-I', ui, src,
                            '-lepoxy', '-o', binary], check=True)
            subprocess.run([binary], check=True, timeout=20)
            print("PASS external desktop pending unmap with no CPU staging")
            if first:
                print("PASS first frame on GL and external, pixel identity, reuse, cancellation and GL state")

if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('overlay',type=Path)
    run(p.parse_args().overlay)
