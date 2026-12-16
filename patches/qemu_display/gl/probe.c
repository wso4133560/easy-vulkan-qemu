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

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "%s failed at %d\n", #x, __LINE__); return 2; } } while (0)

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
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 320, 192, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    for (int i = 0; i < 181; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glEnable(GL_SCISSOR_TEST);
        for (int k = 0; k < 4; ++k) {
            int c = (k + i) % 4;
            glScissor((k % 2) * 160, k >= 2 ? 96 : 0, 160, 96);
            glClearColor(c == 0 || c == 3, c == 1 || c == 3, c == 2 || c == 3, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glDisable(GL_SCISSOR_TEST);
        glFlush();
        EvqAvcOutput pkt;
        REQUIRE(glGetError() == GL_NO_ERROR);
        REQUIRE(evq_avc_encode_gl(&session, 320, 192, tex, i == 83, &pkt));
        REQUIRE((pkt.flags != 0) == (i == 0 || i == 83));
        REQUIRE(fwrite(pkt.bytes, 1, pkt.count, stdout) == pkt.count);
    }
    evq_avc_close(&session);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(display, surface);
    eglDestroyContext(display, ctx);
    eglTerminate(display);
    return 0;
}
