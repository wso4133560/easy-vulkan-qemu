/* SPDX-License-Identifier: GPL-2.0-or-later */
#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "evq_h264.h"

/* A failed assertion may still own a live GL encoder. Do not enter
 * driver shutdown handlers on that path. Normal exit still tests close. */
#define REQUIRE(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s failed at %d\n", #x, __LINE__); \
        fflush(stderr); \
        _Exit(2); \
    } \
} while (0)

#ifdef EVQ_PROBE_REFRESH
#define PROBE_W 640
#define PROBE_H 512
#define PROBE_FRAMES 1500
#else
#define PROBE_W 320
#define PROBE_H 192
#ifdef EVQ_PROBE_SOURCE_QP
#define PROBE_FRAMES 600
#else
#define PROBE_FRAMES 181
#endif
#endif

int main(void)
{
    const EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                            EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
    const EGLint pbuf[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLDeviceEXT devs[16];
    EGLint n, configs;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config;
    GLuint tex, fbo;
    EvqAvc *session = NULL;
    PFNEGLQUERYDEVICESEXTPROC query = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress("eglQueryDevicesEXT");
    REQUIRE(query && query(16, devs, &n));
    for (int j = 0; j < n; ++j) {
        EGLDisplay candidate = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, devs[j], NULL);
        if (eglInitialize(candidate, NULL, NULL)) {
            if (strstr(eglQueryString(candidate, EGL_VENDOR), "NVIDIA")) {
                display = candidate;
                break;
            }
            eglTerminate(candidate);
        }
    }
    REQUIRE(display != EGL_NO_DISPLAY && eglBindAPI(EGL_OPENGL_API));
    REQUIRE(eglChooseConfig(display, attrs, &config, 1, &configs) && configs == 1);
    EGLSurface surface = eglCreatePbufferSurface(display, config, pbuf);
    EGLContext ctx = eglCreateContext(display, config, EGL_NO_CONTEXT, NULL);
    REQUIRE(ctx && eglMakeCurrent(display, surface, surface, ctx));
    fprintf(stderr, "EGL %s GL %s\n", eglQueryString(display, EGL_VENDOR), glGetString(GL_RENDERER));
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, PROBE_W, PROBE_H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
#ifdef EVQ_PROBE_SOURCE_QP
    const char *mode = getenv("EVQ_PROBE_MODE");
    REQUIRE(mode);
    bool off = !strcmp(mode, "off");
    bool restore = !strcmp(mode, "restore");
    bool restart = !strcmp(mode, "restart");
    bool limited = restore || restart || !strcmp(mode, "limited");
#endif
#ifdef EVQ_PROBE_LATEST
    /* Simulate a desktop changing while the worker opens. The never
     * submitted target is gray. The first sent frame must be the bars. */
    GLuint old;
    glGenTextures(1, &old);
    glBindTexture(GL_TEXTURE_2D, old);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, PROBE_W, PROBE_H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, old, 0);
    glClearColor(.3f, .3f, .3f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFlush();
    REQUIRE(!evq_avc_open_gl(&session, PROBE_W, PROBE_H, 0, NULL) && !session);
    REQUIRE(!evq_avc_open_gl(&session, 31, PROBE_H, old, NULL) && !session);
    REQUIRE(evq_avc_open_gl(&session, PROBE_W, PROBE_H, old, NULL));
    REQUIRE(!evq_avc_open_gl(&session, PROBE_W, PROBE_H, old, NULL));
    evq_avc_close(&session);
    REQUIRE(!session);
    REQUIRE(evq_avc_open_gl(&session, PROBE_W, PROBE_H, old, NULL));
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
#endif
    for (int i = 0; i < PROBE_FRAMES; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glEnable(GL_SCISSOR_TEST);
        for (int k = 0; k < 4; ++k) {
            int c = (k + i) % 4;
            glScissor((k % 2) * (PROBE_W / 2), k >= 2 ? PROBE_H / 2 : 0,
                      PROBE_W / 2, PROBE_H / 2);
            glClearColor(c == 0 || c == 3, c == 1 || c == 3, c == 2 || c == 3, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glDisable(GL_SCISSOR_TEST);
        glFlush();
        EvqAvcOutput pkt;
        REQUIRE(glGetError() == GL_NO_ERROR);
#ifdef EVQ_PROBE_SOURCE_QP
        if (i == 1) {
            REQUIRE(!evq_avc_quality(session, 20));
            REQUIRE(!evq_avc_quality(session, 47));
            REQUIRE(evq_avc_quality(session, 0) == !off);
            if (limited) {
                REQUIRE(evq_avc_quality(session, 32));
            } else if (off) {
                REQUIRE(!evq_avc_quality(session, 32));
            }
        }
#ifdef EVQ_PROBE_REFRESH
        /* Restore or explicitly restart in the middle of a 32-frame run. */
        if (restore && i == 490) {
            REQUIRE(evq_avc_quality(session, 0));
        }
        bool force = i == 1490 || (restart && i == 488);
        bool key = i == 0 || force ||
                   (restore ? (i >= 490 && (i - 490) % 120 == 0)
                            : limited ? (!restart && i == 1440) : i % 120 == 0);
#else
        if (restore && i == 272) {
            REQUIRE(evq_avc_quality(session, 0));
        }
        bool force = i == 510;
        bool key = i == 0 || force ||
                   (restore ? (i == 272 || i == 392)
                            : limited ? i == 480 : i % 120 == 0);
#endif
#else
        bool force = i == 83;
#endif
#ifdef EVQ_PROBE_LATEST
        REQUIRE(evq_avc_timed(&session, PROBE_W, PROBE_H, tex, force, &pkt, NULL));
#else
        REQUIRE(evq_avc_encode_gl(&session, PROBE_W, PROBE_H, tex, force, &pkt));
#endif
        REQUIRE((pkt.flags != 0) == (i == 0 || force));
#ifdef EVQ_PROBE_SOURCE_QP
        REQUIRE(evq_h264_packet(pkt.bytes, pkt.count, true) == key);
#endif
        REQUIRE(fwrite(pkt.bytes, 1, pkt.count, stdout) == pkt.count);
    }
    evq_avc_close(&session);
#ifdef EVQ_PROBE_LATEST
    glDeleteTextures(1, &old);
#endif
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(display, surface);
    eglDestroyContext(display, ctx);
    eglTerminate(display);
    return 0;
}
