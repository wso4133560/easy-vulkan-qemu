/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EVQ_GL_H
#define EVQ_GL_H
#include "ui/console.h"

/* The display owns both framebuffer objects. In double-buffer mode,
 * the session owns deletion of the two shared texture names. Its worker
 * never retains an EvqTexture, a display or a framebuffer object. */
typedef struct EvqTexture EvqTexture;
typedef struct EvqPool {
    void *display, *context, *sync;
    uint32_t names[3];
    int w, h;
    bool (*ready)(struct EvqPool *pool);
    void (*destroy)(struct EvqPool *pool);
} EvqPool;

struct EvqTexture {
    bool (*copy)(EvqTexture *tex, EvqPool *pool, unsigned slot);
    bool (*handoff)(EvqTexture *tex, EvqPool *pool, unsigned *slot);
    void (*abandon)(EvqTexture *tex);
    int64_t begin, composite;
    bool tracing, flushed;
    bool (*bind)(EvqTexture *tex);
    void (*restore)(EvqTexture *tex, bool snapshot, bool busy);
    uint32_t name;
    int w, h;
};

bool evq_gl_offer(QemuConsole *con, DisplaySurface *ds, EvqTexture *tex);
void evq_gl_detach(EvqTexture *tex);
#endif
