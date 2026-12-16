/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EVQ_UPLOAD_GL_H
#define EVQ_UPLOAD_GL_H

/* A and B are top-to-bottom in encoder order. Restore the flipped virgl
 * Y_0_TOP texture only when returning ownership, without a CPU flip buffer. */
static bool evq_upload_write(EvqUpload *u, uint32_t texture,
                             EvqArea a, bool restore)
{
    GLint binding, pbo, row, skipx, skipy, alignment;
    uint32_t width = a.x2 - a.x, height = a.y2 - a.y;
    GLenum err;

    if (!texture || !width || !height || !u->pixels ||
        a.x2 > u->w || a.y2 > u->h || a.x >= a.x2 || a.y >= a.y2) {
        return false;
    }
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &skipx);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &skipy);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, u->w);
    if (restore) {
        for (uint32_t y = 0; y < u->h; y++) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, u->h - 1 - y,
                            u->w, 1, GL_BGRA, GL_UNSIGNED_BYTE,
                            u->pixels + 4 * u->w * y);
        }
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, a.x, a.y, width, height,
                        GL_BGRA, GL_UNSIGNED_BYTE,
                        u->pixels + 4 * (u->w * a.y + a.x));
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row);
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, skipx);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, skipy);
    glBindTexture(GL_TEXTURE_2D, binding);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    err = glGetError();
    return err == GL_NO_ERROR;
}

static inline void evq_upload_forget(EvqUpload *u)
{
    g_free(u->pixels);
    u->pixels = NULL;
    u->names[0] = u->names[1] = 0;
    u->need[0] = u->need[1] = (EvqArea){ 0 };
}

static inline void evq_upload_release(EvqUpload *u)
{
    if (u->pixels) {
        EvqArea all = { 0, 0, u->w, u->h };
        if (!evq_upload_write(u, u->source, all, true)) {
            u->errors++;
            u->blocked = true;
            error_report("EVQ-Upload failed to restore scanout");
        }
        u->restores++;
        evq_upload_forget(u);
    }
}

/* No edits on the side held by the worker. Track the actual texture name,
 * including a forced re-encode and repeated updates on the same free side. */
static bool evq_upload_paint(EvqUpload *u, uint32_t target)
{
    unsigned slot = target == u->names[0] || !u->names[0] ? 0 : 1;
    EvqArea a = u->need[slot];

    if (!u->names[slot]) {
        u->names[slot] = target;
        a = (EvqArea){ 0, 0, u->w, u->h };
    }
    if (u->names[slot] != target) {
        return false;
    }
    if (!a.x2) {
        u->skips++;
        return true;
    }
    if (!evq_upload_write(u, target, a, false)) {
        return false;
    }
    u->need[slot] = (EvqArea){ 0 };
    u->uploads++;
    u->uploaded += (uint64_t)(a.x2 - a.x) * (a.y2 - a.y) * 4;
    return true;
}
#endif
