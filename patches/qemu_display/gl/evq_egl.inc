/* SPDX-License-Identifier: GPL-2.0-or-later */
static EvqEglBinding evq_binding(void)
{
    return (EvqEglBinding) {
        eglGetCurrentDisplay(), eglGetCurrentContext(),
        eglGetCurrentSurface(EGL_DRAW), eglGetCurrentSurface(EGL_READ)
    };
}

static bool evq_bind(EvqTexture *tex)
{
    egl_dpy *d = container_of(tex, egl_dpy, direct);
    EvqEglBinding b = d->owner;

    d->saved = evq_binding();
    d->switched = d->saved.context != b.context;
    return !d->switched || eglMakeCurrent(b.display, b.draw, b.read, b.context);
}

/* Switch only before a real draw. A force on a still desktop must keep
 * naming the last composition. While NVENC owns one side, every new
 * composition overwrites the other until a new job is admitted. */
static void evq_next_target(egl_dpy *d)
{
    if (d->rotate) {
        egl_fb last = d->blit_fb;
        d->blit_fb = d->spare_fb;
        d->spare_fb = last;
        d->rotate = false;
    }
}

static void evq_abandon(EvqTexture *tex)
{
    egl_dpy *d = container_of(tex, egl_dpy, direct);

    if (d->spare_fb.framebuffer) {
        /* The old context could not be bound. Never reuse its FBO names. */
        d->blit_fb = (egl_fb) { 0 };
        d->spare_fb = (egl_fb) { 0 };
        d->rotate = false;
    }
}

static void evq_restore(EvqTexture *tex, bool snapshot, bool busy)
{
    egl_dpy *d = container_of(tex, egl_dpy, direct);
    EvqEglBinding b = d->saved;

    if (snapshot) {
        GLint previous;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previous);
        if (busy && d->rotate) {
            /* The latest frame itself might still be mapped. Recompose on
             * the free side for this transition only. Never wait for NVENC. */
            evq_next_target(d);
            evq_compose(d);
        }
        egl_fb_read(d->ds, &d->blit_fb);
        if (d->spare_fb.framebuffer) {
            if (previous == d->blit_fb.framebuffer ||
                previous == d->spare_fb.framebuffer) {
                previous = 0;
            }
            /* Only FBOs here. The worker unregisters and deletes both
             * textures after unmapping, even on a cancelled generation. */
            egl_fb_destroy(&d->blit_fb);
            egl_fb_destroy(&d->spare_fb);
            d->rotate = false;
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, previous);
    }
    if (d->switched &&
        !eglMakeCurrent(b.display ? b.display : d->owner.display, b.draw, b.read, b.context)) {
        error_report("EVQ-GL could not restore EGL context");
    }
    if (snapshot) {
        qemu_console_update(d->dcl.con, 0, 0, tex->w, tex->h);
    }
}

/* Only the encoder thread binds the shared context. No borrowed FBO
 * crosses threads. A successful wait precedes every NVENC map. */
static bool evq_pool_current(EvqPool *p)
{
    return eglGetCurrentContext() == p->context ||
           (eglBindAPI(EGL_OPENGL_API) &&
            eglMakeCurrent(p->display, EGL_NO_SURFACE, EGL_NO_SURFACE, p->context));
}

static bool evq_pool_ready(EvqPool *p)
{
    if (!evq_pool_current(p) || !p->sync) {
        return false;
    }
    GLenum result = glClientWaitSync(p->sync, 0, 250000000);
    glDeleteSync(p->sync);
    p->sync = NULL;
    if (result != GL_ALREADY_SIGNALED && result != GL_CONDITION_SATISFIED) {
        error_report("EVQ-GL fence wait returned %#x", result);
        return false;
    }
    return true;
}

static void evq_pool_destroy(EvqPool *p)
{
    if (evq_pool_current(p)) {
        if (p->sync) {
            glDeleteSync(p->sync);
        }
        glDeleteTextures(3, p->names);
        eglMakeCurrent(p->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    } else {
        error_report("EVQ-GL shared context lost during retirement");
    }
    eglDestroyContext(p->display, p->context);
    eglReleaseThread();
}

static bool evq_pool_prepare(EvqTexture *tex, EvqPool *p)
{
    GLenum err;

    assert(!p->sync);
    if (!p->context) {
        if (eglQueryAPI() != EGL_OPENGL_API || epoxy_gl_version() < 32) {
            error_report("EVQ-GL requires desktop OpenGL 3.2");
            return false;
        }
        p->display = eglGetCurrentDisplay();
        p->context = eglCreateContext(p->display, qemu_egl_config,
                                      eglGetCurrentContext(), NULL);
        if (!p->context) {
            error_report("EVQ-GL share failed EGL=%#x", eglGetError());
            return false;
        }
        p->ready = evq_pool_ready;
        p->destroy = evq_pool_destroy;
        p->w = tex->w;
        p->h = tex->h;
    }
    if (p->w != tex->w || p->h != tex->h) {
        return false;
    }
    /* A prior GL user may have left an error on this borrowed context.
     * Separate that error from our copy. Never drain indefinitely on loss. */
    err = glGetError();
    if (err != GL_NO_ERROR) {
        if (tex->tracing) {
            error_report_once("EVQ-GL pre-copy GL=%#x", err);
        }
        if (err == GL_CONTEXT_LOST || err == GL_OUT_OF_MEMORY ||
            glGetError() != GL_NO_ERROR) {
            return false;
        }
    }
    return true;
}

static bool evq_pool_fence(EvqPool *p)
{
    GLenum err;

    p->sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glFlush();
    err = glGetError();
    if (!p->sync || err != GL_NO_ERROR) {
        error_report("EVQ-GL handoff failed GL=%#x sync=%d", err, !!p->sync);
        return false;
    }
    return true;
}

static bool evq_pool_copy(EvqTexture *tex, EvqPool *p, unsigned slot)
{
    egl_dpy *d = container_of(tex, egl_dpy, direct);
    GLint read, binding, unpack;

    assert(slot < 3);
    if (!evq_pool_prepare(tex, p)) {
        return false;
    }
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
    if (!p->names[slot]) {
        glGenTextures(1, &p->names[slot]);
        glBindTexture(GL_TEXTURE_2D, p->names[slot]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, p->w, p->h, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack);
    } else {
        glBindTexture(GL_TEXTURE_2D, p->names[slot]);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, d->blit_fb.framebuffer);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, p->w, p->h);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindTexture(GL_TEXTURE_2D, binding);
    return evq_pool_fence(p);
}

/* Adopt the completed blit target, then allocate exactly one peer on
 * first use. Neither GL FBO name is ever used by the encoder context. */
static bool evq_pool_handoff(EvqTexture *tex, EvqPool *p, unsigned *slot)
{
    egl_dpy *d = container_of(tex, egl_dpy, direct);

    if (!evq_pool_prepare(tex, p) || !tex->name ||
        tex->name != d->blit_fb.texture) {
        return false;
    }
    if (!p->names[0]) {
        GLint read, draw, binding, unpack;
        bool complete;

        if (d->spare_fb.framebuffer || !d->blit_fb.delete_texture) {
            return false;
        }
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        egl_fb_setup_new_tex(&d->spare_fb, p->w, p->h);
        complete = d->spare_fb.texture && d->spare_fb.framebuffer &&
                   glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack);
        glBindTexture(GL_TEXTURE_2D, binding);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
        if (!complete || glGetError() != GL_NO_ERROR) {
            egl_fb_destroy(&d->spare_fb);
            return false;
        }
        p->names[0] = tex->name;
        p->names[1] = d->spare_fb.texture;
        d->blit_fb.delete_texture = d->spare_fb.delete_texture = false;
    }
    *slot = tex->name == p->names[0] ? 0 : 1;
    if (tex->name != p->names[*slot] ||
        d->spare_fb.texture != p->names[1 - *slot] ||
        !evq_pool_fence(p)) {
        return false;
    }
    d->rotate = true;
    tex->flushed = true;
    return true;
}

static bool evq_offer_composite(egl_dpy *d)
{
    EvqEglBinding current = evq_binding();
    egl_fb *fb = &d->blit_fb;

    if (d->owner.context && d->owner.context != current.context) {
        evq_gl_detach(&d->direct);
    }
    if (!current.context || !fb->texture || fb->width != surface_width(d->ds) ||
        fb->height != surface_height(d->ds)) {
        evq_gl_detach(&d->direct);
        return false;
    }
    d->owner = current;
    d->direct = (EvqTexture) {
        .begin = d->direct.begin,
        .composite = d->direct.begin ? g_get_monotonic_time() : 0,
        .copy = evq_pool_copy, .handoff = evq_pool_handoff,
        .abandon = evq_abandon,
        .bind = evq_bind, .restore = evq_restore,
        .name = fb->texture, .w = fb->width, .h = fb->height,
    };
    if (evq_gl_offer(d->dcl.con, d->ds, &d->direct)) {
        if (!d->direct.flushed) {
            glFlush();
        }
        return true;
    }
    return false;
}
