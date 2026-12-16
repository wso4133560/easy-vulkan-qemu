/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Single NVIDIA GPU, desktop GL. Verify the actual external sampling code
 * against a Vulkan-cleared LINEAR image. This test alone reads pixels. */
#ifdef NDEBUG
#error "Run with assertions enabled"
#endif
#include <epoxy/gl.h>
#include <epoxy/egl.h>
#include <stdio.h>
#include <gbm.h>
#include <stdbool.h>
#include <glib.h>
#define info_report(...)                                                             \
    do {                                                                             \
        fprintf(stderr, __VA_ARGS__);                                                \
        fprintf(stderr, "\n");                                                       \
    } while (0)
#define error_report info_report
#define error_report_once info_report
#include <fcntl.h>
#include <errno.h>

/* Only this test interposes the driver calls. Count the actual blocking
 * completion and exercise a failed cache pin without exhausting host fds. */
static GLenum test_wait_status;
static bool test_no_dup;
static unsigned test_finishes;

static GLenum test_wait(GLsync sync, GLbitfield flags, GLuint64 timeout)
{
    return test_wait_status ? test_wait_status : glClientWaitSync(sync, flags, timeout);
}

static void test_finish(void)
{
    test_finishes++;
    glFinish();
}

static int test_dup(int fd, int cmd, int arg)
{
    if (test_no_dup && cmd == F_DUPFD_CLOEXEC) {
        errno = EMFILE;
        return -1;
    }
    return fcntl(fd, cmd, arg);
}

#undef glClientWaitSync
#undef glFinish
#define glClientWaitSync test_wait
#define glFinish test_finish
#define fcntl(fd, cmd, arg) test_dup(fd, cmd, arg)
#include <evq_scanout.h>
#undef fcntl
#undef glClientWaitSync
#undef glFinish
#include <assert.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <drm_fourcc.h>
#define VK(f)                                                                        \
    do {                                                                             \
        VkResult r_ = (f);                                                           \
        if (r_) {                                                                    \
            fprintf(stderr, "line %d: %d\n", __LINE__, r_);                          \
            return 1;                                                                \
        }                                                                            \
    } while (0)
#define W 1024
#define H 768
int main(void)
{
    setbuf(stdout, NULL);
    EGLDeviceEXT devs[16];
    EGLint n;
    EGLDisplay ed = EGL_NO_DISPLAY;
    assert(eglQueryDevicesEXT(16, devs, &n));
    for (int i = 0; i < n; i++) {
        EGLDisplay d =
            eglGetPlatformDisplayEXT(EGL_PLATFORM_DEVICE_EXT, devs[i], NULL);
        if (eglInitialize(d, NULL, NULL) &&
            strstr(eglQueryString(d, EGL_VENDOR), "NVIDIA")) {
            ed = d;
            break;
        }
    }
    assert(ed && eglBindAPI(EGL_OPENGL_API));
    EGLConfig cfg;
    EGLint att[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
                    EGL_OPENGL_BIT, EGL_NONE};
    assert(eglChooseConfig(ed, att, &cfg, 1, &n) && n == 1);
    EGLContext ec = eglCreateContext(ed, cfg, 0, NULL);
    assert(ec && eglMakeCurrent(ed, 0, 0, ec));
    printf("GL %s\n", glGetString(GL_RENDERER));
    EGLuint64KHR mods[128];
    EGLBoolean external[128];
    int fourcc = DRM_FORMAT_ARGB8888;
    assert(eglQueryDmaBufModifiersEXT(ed, fourcc, 128, mods, external, &n));
    printf("EGL modifiers %d\n", n);
    for (int j = 0; j < n; j++)
        if (!mods[j])
            printf("linear external-only=%d\n", external[j]);
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &app};
    VkInstance inst;
    VK(vkCreateInstance(&ci, NULL, &inst));
    uint32_t cnt = 1;
    VkPhysicalDevice pd;
    VK(vkEnumeratePhysicalDevices(inst, &cnt, &pd));
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    assert(props.vendorID == 0x10de);
    float priority = 1;
    const char *extensions[] = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                                VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
                                VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME};
    VkDeviceQueueCreateInfo qci = {.sType =
                                       VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = 0,
                                   .queueCount = 1,
                                   .pQueuePriorities = &priority};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .pQueueCreateInfos = &qci,
                              .queueCreateInfoCount = 1,
                              .enabledExtensionCount = 3,
                              .ppEnabledExtensionNames = extensions};
    VkDevice device;
    VK(vkCreateDevice(pd, &dci, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    uint64_t linear = DRM_FORMAT_MOD_LINEAR;
    VkImageDrmFormatModifierListCreateInfoEXT ml = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT,
        .pDrmFormatModifiers = &linear,
        .drmFormatModifierCount = 1};
    VkExternalMemoryImageCreateInfo ext = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = &ml,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkImageCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .pNext = &ext,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_B8G8R8A8_UNORM,
                            .extent = {W, H, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = 1,
                            .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                     VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImage im;
    VK(vkCreateImage(device, &ic, NULL, &im));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, im, &req);
    VkMemoryDedicatedAllocateInfo da = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = im};
    VkExportMemoryAllocateInfo ex = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .pNext = &da,
        .handleTypes = ext.handleTypes};
    VkMemoryAllocateInfo ma = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .pNext = &ex,
                               .allocationSize = req.size,
                               .memoryTypeIndex = __builtin_ctz(req.memoryTypeBits)};
    VkDeviceMemory mem;
    VK(vkAllocateMemory(device, &ma, NULL, &mem));
    VK(vkBindImageMemory(device, im, mem, 0));
    VkImageSubresource sr = {.aspectMask = VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT};
    VkSubresourceLayout lay;
    vkGetImageSubresourceLayout(device, im, &sr, &lay);
    printf("Vulkan B8 pitch %lu offset %lu size %lu\n", lay.rowPitch, lay.offset,
           req.size);
    VkCommandPoolCreateInfo pc = {.sType =
                                      VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool;
    VK(vkCreateCommandPool(device, &pc, NULL, &pool));
    VkCommandBufferAllocateInfo ca = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool,
        .commandBufferCount = 1};
    VkCommandBuffer cb;
    VK(vkAllocateCommandBuffers(device, &ca, &cb));
    VkCommandBufferBeginInfo bi = {.sType =
                                       VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK(vkBeginCommandBuffer(cb, &bi));
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .image = im,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkClearColorValue color = {.float32 = {1, 0.25, 0.50, 1}};
    vkCmdClearColorImage(cb, im, VK_IMAGE_LAYOUT_GENERAL, &color, 1,
                         &b.subresourceRange);
    b.oldLayout = b.newLayout;
    b.srcAccessMask = b.dstAccessMask;
    b.dstAccessMask = 0;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1,
                         &b);
    VK(vkEndCommandBuffer(cb));
    VkSubmitInfo sub = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                        .commandBufferCount = 1,
                        .pCommandBuffers = &cb};
    VK(vkQueueSubmit(queue, 1, &sub, 0));
    VK(vkQueueWaitIdle(queue));
    int fd;
    VkMemoryGetFdInfoKHR fi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
                               .memory = mem,
                               .handleType = ext.handleTypes};
    PFN_vkGetMemoryFdKHR export =
        (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR");
    assert(export);
    VK(export(device, &fi, &fd));

    EvqScanout s = {0};
    assert(!evq_scan_import(&s, -1, W, H, lay.rowPitch, fourcc));
    assert(!evq_scan_import(&s, fd, W, H, W * 4 - 4, fourcc));
    assert(!evq_scan_import(&s, fd, W, H, lay.rowPitch, DRM_FORMAT_NV12));
    assert(!evq_scan_import(&s, fd, 4097, H, 4097 * 4, fourcc));
    assert(!s.input && !s.imports);
    GLuint f, dst;
    glGenTextures(1, &dst);
    glBindTexture(GL_TEXTURE_2D, dst);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 NULL);
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst,
                           0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    for (int i = 0; i < 120; i++) {
        assert(evq_scan_import(&s, fd, W, H, lay.rowPitch, fourcc));
        assert(!evq_scan_draw(&s, 0, W, H));
        assert(!evq_scan_draw(&s, f, W - 1, H));
        assert(evq_scan_draw(&s, f, W, H));
    }
    assert(s.imports == 120 && s.sampled == 120 && !s.errors);
    evq_scan_close(&s);
    assert(!s.input && !s.program && !s.vao);
    unsigned char c[4] = {0};
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
    printf("RGBA %d %d %d %d err=%x\n", c[0], c[1], c[2], c[3], glGetError());

    /* Alternate three real primaries, repeatedly change their pixel values
     * and then rotate beyond the cache bound. A fresh fd number is NOT an
     * identity: remap every test input onto the same descriptor number. */
    VkImage images[6];
    VkDeviceMemory memory[6];
    int exports[6], alias = dup(fd);
    assert(alias >= 0);
    bool written[6] = {false};
    for (int i = 0; i < 6; ++i) {
        VK(vkCreateImage(device, &ic, NULL, &images[i]));
        da.image = images[i];
        VK(vkAllocateMemory(device, &ma, NULL, &memory[i]));
        VK(vkBindImageMemory(device, images[i], memory[i], 0));
        fi.memory = memory[i];
        VK(export(device, &fi, &exports[i]));
    }

    for (int pass = 0; pass < 4; pass++) {
        EvqScanout x = {0};
        x.cost.reuse = pass & 1;
        x.cost.fence = pass & 2;
        for (int i = 0; i < 66; i++) {
            int k = i < 60 ? i % 3 : i % 6;
            uint8_t value = (uint8_t)(i * 37 + k);
            assert(dup2(exports[k], alias) == alias);
            VK(vkResetCommandPool(device, pool, 0));
            VK(vkBeginCommandBuffer(cb, &bi));
            b.image = images[k];
            b.oldLayout = written[k] ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
            b.srcAccessMask = 0;
            b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.srcQueueFamilyIndex = written[k] ? VK_QUEUE_FAMILY_EXTERNAL : 0;
            b.dstQueueFamilyIndex = 0;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
            color.float32[0] = value / 255.f;
            vkCmdClearColorImage(cb, b.image, VK_IMAGE_LAYOUT_GENERAL, &color, 1,
                                 &b.subresourceRange);
            b.oldLayout = b.newLayout;
            b.srcQueueFamilyIndex = 0;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = 0;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0,
                                 NULL, 1, &b);
            VK(vkEndCommandBuffer(cb));
            VK(vkQueueSubmit(queue, 1, &sub, 0));
            VK(vkQueueWaitIdle(queue));
            written[k] = true;

            assert(evq_scan_import(&x, alias, W, H, lay.rowPitch, fourcc));
            assert(evq_scan_draw(&x, f, W, H));
            unsigned char pixel[4] = {0};
            glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            assert(pixel[0] == value && pixel[1] == 64 && pixel[2] == 128 &&
                   pixel[3] == 255 && glGetError() == GL_NO_ERROR);
        }
        EvqScanCost t = x.cost;
        assert(t.lookups == 66 && t.draws == 66 && !t.bypass);
        assert(t.hits == (t.reuse ? 60 : 0));
        assert(t.peak == (t.reuse ? 4 : 0));
        assert(t.evictions == (t.reuse ? 2 : 0));
        assert(t.waits == (t.fence ? 66 : 0));
        printf("cache=%d fence=%d imports=%lu hits=%lu evictions=%lu import_us=%lu "
               "wait_us=%lu timeout=%lu\n", t.reuse, t.fence, x.imports, t.hits,
               t.evictions, t.import_us, t.wait_us, t.fallback);
        unsigned before = x.imports;
        assert(evq_scan_import(&x, alias, W, H, lay.rowPitch, DRM_FORMAT_XRGB8888));
        assert(x.imports == before + 1);
        int pin = -1;
        if (t.reuse) {
            assert(x.cost.pins == 1);
            for (unsigned j = 0; j < EVQ_SCAN_SLOTS; j++) {
                if (x.slots[j].texture) {
                    pin = x.slots[j].pin;
                }
            }
            assert(pin >= 0 && fcntl(pin, F_GETFD) == FD_CLOEXEC);
        }
        evq_scan_trim(&x);
        if (t.reuse) {
            assert(fcntl(pin, F_GETFD) == -1 && errno == EBADF);
        }
        assert(!x.cost.pins && x.input && !x.cached);
        assert(evq_scan_draw(&x, f, W, H));
        if (pass == 3) {
            unsigned finished = test_finishes;
            uint64_t fallback = x.cost.fallback;
            test_no_dup = true;
            assert(evq_scan_import(&x, alias, W, H, lay.rowPitch, fourcc));
            test_no_dup = false;
            assert(!x.cached && !x.cost.pins && x.cost.bypass == 1);
            test_wait_status = GL_TIMEOUT_EXPIRED;
            assert(evq_scan_draw(&x, f, W, H));
            test_wait_status = GL_WAIT_FAILED;
            assert(evq_scan_draw(&x, f, W, H));
            test_wait_status = 0;
            assert(x.cost.fallback == fallback + 2 && test_finishes == finished + 2);
            assert(evq_scan_import(&x, alias, W, H, lay.rowPitch, fourcc));
            assert(x.cached && x.cost.pins == 1);
            puts("PASS pin close, failed pin, timeout and failed wait recovery");
        }
        evq_scan_drop(&x);
        assert(!x.input && !x.cost.pins);
        evq_scan_close(&x);
    }
    close(alias);
    for (int i = 0; i < 6; ++i) {
        close(exports[i]);
        vkDestroyImage(device, images[i], NULL);
        vkFreeMemory(device, memory[i], NULL);
    }
    puts("PASS 264 changing pixels, fd reuse, eviction, format switch and trim");
    glDeleteFramebuffers(1, &f);
    glDeleteTextures(1, &dst);
    close(fd);
    vkDestroyCommandPool(device, pool, NULL);
    vkDestroyImage(device, im, NULL);
    vkFreeMemory(device, mem, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(inst, NULL);
    eglMakeCurrent(ed, 0, 0, 0);
    eglDestroyContext(ed, ec);
    eglTerminate(ed);
    return c[0] == 255 && c[1] == 64 && c[2] == 128 && c[3] == 255 ? 0 : 3;
}
