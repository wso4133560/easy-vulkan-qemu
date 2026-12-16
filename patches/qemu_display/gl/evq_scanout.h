/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EVQ_SCANOUT_H
#define EVQ_SCANOUT_H

#include <fcntl.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/uio.h>
#include <unistd.h>
#include "evq_upload.h"

/* Three rotating DWM primaries plus one replacement during a flip.
 * A CLOEXEC reference keeps each live dma-buf identity pinned. Integer
 * fd or virtio resource numbers alone can be recycled immediately. */
#define EVQ_SCAN_SLOTS 4
typedef struct EvqScanSlot {
    dev_t dev;
    ino_t ino;
    int pin;
    GLuint texture;
    uint64_t age;
} EvqScanSlot;

/* The guest explicitly supplies a LINEAR desktop primary. Its dma-buf may
 * be external-only: it cannot be attached as GL_TEXTURE_2D to a read FBO.
 * Bind it only for sampling; the ordinary encoder pair owns every output. */
typedef struct EvqScanout {
    GLuint input, program, vao;
    unsigned w, h, pitch, fourcc;
    bool cached;
    EvqScanCost cost;
    EvqScanSlot slots[EVQ_SCAN_SLOTS];
    uint64_t clock;
    bool enabled;
    uint64_t imports, sampled, errors, usec, max_usec;
} EvqScanout;

static void evq_scan_unselect(EvqScanout *s)
{
    if (s->input && !s->cached) {
        glDeleteTextures(1, &s->input);
    }
    s->input = 0;
    s->cached = false;
}

/* Leave the current texture usable by another FLUSH without a new SET.
 * No cached pin survives a connection, scanout or geometry transition. */
static void evq_scan_trim(EvqScanout *s)
{
    for (unsigned i = 0; i < EVQ_SCAN_SLOTS; i++) {
        EvqScanSlot *e = &s->slots[i];
        if (e->texture) {
            if (e->texture != s->input) {
                glDeleteTextures(1, &e->texture);
            }
            close(e->pin);
            *e = (EvqScanSlot){ 0 };
        }
    }
    s->cost.pins = 0;
    s->cached = false;
}

static void evq_scan_drop(EvqScanout *s)
{
    evq_scan_trim(s);
    evq_scan_unselect(s);
}

/* Non-dma-buf, unknown size or oversized allocations use the original
 * import. Limit retained storage to four <=64 MiB single-plane objects. */
static bool evq_scan_key(int fd, size_t need, struct stat *st)
{
    struct statfs fs;

    return !fstatfs(fd, &fs) && fs.f_type == DMA_BUF_MAGIC &&
           !fstat(fd, st) && st->st_ino && st->st_size > 0 &&
           (uint64_t)st->st_size >= need && st->st_size <= 64 * 1024 * 1024;
}

static void evq_scan_charge(EvqScanCost *c, int64_t start, bool hit)
{
    uint64_t us = g_get_monotonic_time() - start;
    c->lookups++;
    c->hits += hit;
    c->import_us += us;
    c->max_import_us = MAX(c->max_import_us, us);
    if (hit) {
        c->hit_us += us;
    } else {
        c->miss_us += us;
    }
}

static void evq_scan_close(EvqScanout *s)
{
    evq_scan_drop(s);
    if (s->vao) {
        glDeleteVertexArrays(1, &s->vao);
    }
    if (s->program) {
        glDeleteProgram(s->program);
    }
    if (s->imports || s->errors) {
        info_report("EVQ-Scanout imports=%lu sampled=%lu errors=%lu"
                    " gpu_pass_us=%lu max_us=%lu", s->imports, s->sampled,
                    s->errors, s->usec, s->max_usec);
    }
    *s = (EvqScanout){ 0 };
}

static bool evq_scan_program(EvqScanout *s)
{
    static const char *const source[] = {
        "#version 300 es\n"
        "out highp vec2 uv;\n"
        "void main() { uv=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
        "gl_Position=vec4(uv*2.0-1.0,0.,1.); }",
        "#version 300 es\n"
        "#extension GL_OES_EGL_image_external_essl3 : require\n"
        "precision highp float;\n"
        "uniform highp samplerExternalOES desktop;\n"
        "in highp vec2 uv; out vec4 rgba;\n"
        "void main() { rgba=vec4(texture(desktop,uv).rgb,1.0); }",
    };
    GLuint program = glCreateProgram();
    GLint ok = 0;

    if (!program) {
        return false;
    }
    for (int i = 0; i < 2; i++) {
        GLuint shader = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(shader, 1, &source[i], NULL);
        glCompileShader(shader);
        glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char reason[256] = { 0 };
            glGetShaderInfoLog(shader, sizeof(reason), NULL, reason);
            error_report("EVQ-Scanout shader: %s", reason);
            glDeleteShader(shader);
            glDeleteProgram(program);
            return false;
        }
        glAttachShader(program, shader);
        glDeleteShader(shader);
    }
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(program);
        return false;
    }
    glGenVertexArrays(1, &s->vao);
    s->program = program;
    return s->vao && glGetError() == GL_NO_ERROR;
}

/* Width, height and pitch come from a checked, uncropped, single-plane
 * scanout. An implicit modifier is accepted only by the explicit guest
 * LINEAR contract, never as a guess about arbitrary virtual machines. */
static bool evq_scan_import(EvqScanout *s, int fd, uint32_t w, uint32_t h,
                            uint32_t pitch, uint32_t fourcc)
{
    const EGLint attrs[] = {
        EGL_WIDTH, w, EGL_HEIGHT, h, EGL_LINUX_DRM_FOURCC_EXT, fourcc,
        EGL_DMA_BUF_PLANE0_FD_EXT, fd, EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
        EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
        EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, 0,
        EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, 0, EGL_NONE
    };
    int64_t start = g_get_monotonic_time();
    EvqScanCost *cost = &s->cost;
    struct stat identity;
    EvqScanSlot *slot = NULL;
    EGLDisplay display = eglGetCurrentDisplay();
    EGLImageKHR image;
    GLuint tex = 0;
    GLint binding;
    GLenum err;

    if (fd < 0 || !w || !h || w > 4096 || h > 4096 || pitch < 4 * w ||
        pitch > 65536 || pitch % 4 ||
        (fourcc != GBM_FORMAT_ARGB8888 && fourcc != GBM_FORMAT_XRGB8888) ||
        !display || !epoxy_has_egl_extension(display,
                     "EGL_EXT_image_dma_buf_import_modifiers")) {
        return false;
    }
    if (!s->program && !evq_scan_program(s)) {
        return false;
    }
    if (s->w != w || s->h != h || s->pitch != pitch || s->fourcc != fourcc ||
        (!cost->reuse && cost->pins)) {
        evq_scan_drop(s);
    }
    if (cost->reuse && evq_scan_key(fd, (size_t)pitch * h, &identity)) {
        for (unsigned i = 0; i < EVQ_SCAN_SLOTS; i++) {
            EvqScanSlot *e = &s->slots[i];
            if (e->texture && e->dev == identity.st_dev && e->ino == identity.st_ino) {
                evq_scan_unselect(s);
                s->input = e->texture;
                s->cached = true;
                e->age = ++s->clock;
                evq_scan_charge(cost, start, true);
                return true;
            }
            if (!slot || e->age < slot->age) {
                slot = e;
            }
        }
    }
    image = eglCreateImageKHR(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                              NULL, attrs);
    if (!image) {
        error_report_once("EVQ-Scanout import: EGL %x", eglGetError());
        return false;
    }
    glGetIntegerv(GL_TEXTURE_BINDING_EXTERNAL_OES, &binding);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_EXTERNAL_OES, image);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, binding);
    eglDestroyImageKHR(display, image);
    err = glGetError();
    if (!tex || err != GL_NO_ERROR) {
        error_report_once("EVQ-Scanout bind: GL %x", err);
        glDeleteTextures(1, &tex);
        return false;
    }
    evq_scan_unselect(s);
    s->input = tex;
    s->w = w;
    s->h = h;
    s->pitch = pitch;
    s->fourcc = fourcc;
    if (slot) {
        int pin = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (pin >= 0) {
            if (slot->texture) {
                glDeleteTextures(1, &slot->texture);
                close(slot->pin);
                cost->evictions++;
            } else {
                cost->pins++;
                cost->peak = MAX(cost->peak, cost->pins);
            }
            *slot = (EvqScanSlot){ identity.st_dev, identity.st_ino,
                                   pin, tex, ++s->clock };
            s->cached = true;
        }
    }
    cost->bypass += cost->reuse && !s->cached;
    evq_scan_charge(cost, start, false);
    s->imports++;
    if (s->imports == 1) {
        info_report("EVQ-Scanout active width=%u height=%u stride=%u"
                    " fourcc=%08x external=1", w, h, pitch, fourcc);
    }
    return true;
}

static bool evq_scan_draw(EvqScanout *s, GLuint target, unsigned w, unsigned h)
{
    GLint active, binding, draw, program, vao, sampler, viewport[4];
    GLboolean blend, scissor, srgb, depth, mask[4];
    GLenum err;
    int64_t started = g_get_monotonic_time();
    EvqScanCost *cost = &s->cost;
    GLsync fence = NULL;
    int64_t wait_start;
    uint64_t wait_us;

    if (!target || !s->input || s->w != w || s->h != h) {
        return false;
    }
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_EXTERNAL_OES, &binding);
    glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
    blend = glIsEnabled(GL_BLEND);
    scissor = glIsEnabled(GL_SCISSOR_TEST);
    srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
    depth = glIsEnabled(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_FRAMEBUFFER_SRGB);
    glDisable(GL_DEPTH_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
    glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->input);
    glUseProgram(s->program);
    glBindVertexArray(s->vao);
    glViewport(0, 0, w, h);
    err = glGetError();
    if (err != GL_NO_ERROR) {
        error_report_once("EVQ-Scanout draw setup: GL %x vao=%d fbo=%d program=%d",
                          err, glIsVertexArray(s->vao), glIsFramebuffer(target),
                          glIsProgram(s->program));
    } else {
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    /* The next guest flip may recycle the source. Finish only this GL
     * context's snapshot before returning the FLUSH. Never wait on NVENC. */
    wait_start = g_get_monotonic_time();
    if (cost->fence && !err) {
        fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
    if (fence) {
        glFlush();
    } else {
        cost->fallback += cost->fence;
        glFinish();
    }
    wait_us = g_get_monotonic_time() - wait_start;
    glBindVertexArray(vao);
    glUseProgram(program);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, binding);
    glBindSampler(0, sampler);
    glActiveTexture(active);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
    if (depth) {
        glEnable(GL_DEPTH_TEST);
    }
    if (srgb) {
        glEnable(GL_FRAMEBUFFER_SRGB);
    }
    if (scissor) {
        glEnable(GL_SCISSOR_TEST);
    }
    if (blend) {
        glEnable(GL_BLEND);
    }
    if (fence) {
        /* Submit first, restore GL state while the GPU samples, then
         * wait only for the last source read. Never hand a live primary
         * back on timeout or failed sync. The NVENC fence stays separate. */
        wait_start = g_get_monotonic_time();
        GLenum status = glClientWaitSync(fence, 0, 16000000);
        cost->waits++;
        cost->ready += status == GL_ALREADY_SIGNALED;
        if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED) {
            cost->fallback++;
            glFinish();
        }
        glDeleteSync(fence);
        wait_us += g_get_monotonic_time() - wait_start;
    }
    cost->wait_us += wait_us;
    cost->max_wait_us = MAX(cost->max_wait_us, wait_us);
    cost->draws++;
    if (!err) {
        err = glGetError();
    }
    if (err != GL_NO_ERROR) {
        error_report_once("EVQ-Scanout draw: GL %x", err);
        return false;
    }
    uint64_t elapsed = g_get_monotonic_time() - started;
    s->usec += elapsed;
    s->max_usec = MAX(s->max_usec, elapsed);
    s->sampled++;
    return true;
}
#endif
