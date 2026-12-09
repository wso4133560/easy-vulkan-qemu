#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <mmsystem.h>
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "marker.h"

static int keys;
static HANDLE stop_sample;
static LARGE_INTEGER frequency;
static double now_ms(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return 1000.0 * (double)t.QuadPart / (double)frequency.QuadPart;
}
static LRESULT CALLBACK wndproc(HWND w, UINT msg, WPARAM key, LPARAM bits) {
    if (msg == WM_KEYDOWN && key == VK_F8 && !(bits & (1L << 30))) {
        ++keys;
        printf("KEY %d %.3f\n", keys, now_ms());
        return 0;
    }
    return DefWindowProcW(w, msg, key, bits);
}
static void pump(void) {
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}
static DWORD WINAPI sample_desktop(LPVOID param) {
    HWND hwnd = (HWND)param;
    POINT pt = {24, 24};
    ClientToScreen(hwnd, &pt);
    HDC screen = GetDC(NULL);
    int last = 0, sent = 0, previous_state = 0, pending = 0;
    printf("OBSERVER guest-screen point=%ld,%ld hwnd=%p\n", pt.x, pt.y, (void *)hwnd);
    struct sample_cadence cadence = {0};
    while (WaitForSingleObject(stop_sample, 0) == WAIT_TIMEOUT) {
        COLORREF c = GetPixel(screen, pt.x, pt.y);
        double t = now_ms();
        if (last && last != frame_count)
            sample_tick(&cadence, t);
        int state = 0;
        int id = marker_decode(GetRValue(c), GetGValue(c), GetBValue(c), &state);
        if (id && id != last && WindowFromPoint(pt) == hwnd) {
            printf("VISIBLE %d %d %.3f\n", id, state, t);
            last = id;
            if (pending && state != previous_state)
                pending = 0;
            if (!pending && sent < max_inputs && id >= 12 + sent * 17 && id < frame_count - 5) {
                INPUT events[2] = {{0}};
                events[0].type = events[1].type = INPUT_KEYBOARD;
                events[0].ki.wVk = events[1].ki.wVk = VK_F8;
                events[1].ki.dwFlags = KEYEVENTF_KEYUP;
                double start = now_ms();
                if (SendInput(2, events, sizeof(INPUT)) == 2) {
                    ++sent;
                    previous_state = state;
                    pending = 1;
                    printf("INPUT %d %d %.3f\n", sent, state ^ 1, start);
                }
            }
        }
        Sleep(1);
    }
    printf("SAMPLING %u %.3f %.3f\n", cadence.samples, sample_p95(&cadence), cadence.longest);
    ReleaseDC(NULL, screen);
    return 0;
}

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL line=%d expression=%s\n", __LINE__, #x);                         \
            goto done;                                                                             \
        }                                                                                          \
    } while (0)
#define VKOK(x)                                                                                    \
    do {                                                                                           \
        VkResult v = (x);                                                                          \
        if (v != VK_SUCCESS && v != VK_SUBOPTIMAL_KHR) {                                           \
            fprintf(stderr, "FAIL line=%d %s=%d\n", __LINE__, #x, (int)v);                         \
            goto done;                                                                             \
        }                                                                                          \
    } while (0)

static float channel(int value, int srgb) {
    float v = (float)value / 255.0f;
    return srgb ? (v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f)) : v;
}
#ifdef BENCH_FAST
#include "precomputed.h"
#endif

int main(int argc, char **argv) {
    if (argc != 4) {
        fputs("usage: probe WIDTH HEIGHT host|desktop\n", stderr);
        return 2;
    }
    const int width = atoi(argv[1]), height = atoi(argv[2]), guest = !strcmp(argv[3], "desktop");
    if (width <= 0 || height <= 0 || (!guest && strcmp(argv[3], "host")))
        return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    QueryPerformanceFrequency(&frequency);
    SetProcessDPIAware();
    timeBeginPeriod(1);
    int rc = 1, changed_mode = 0;
    HWND window = NULL;
    HANDLE thread = NULL;
    DEVMODEW initial = {.dmSize = sizeof(DEVMODEW)};
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR swap = VK_NULL_HANDLE;
    VkImage *images = NULL;
    VkSurfaceFormatKHR *formats = NULL;
    VkQueueFamilyProperties *families = NULL;
    VkPhysicalDevice *devices = NULL;
    VkImageView *views = NULL;
    VkFramebuffer *fbs = NULL;
    VkSemaphore *drawn = NULL;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    uint32_t count = 0;
    HINSTANCE module = GetModuleHandleW(NULL);
    if (guest &&
        (GetSystemMetrics(SM_CXSCREEN) < width || GetSystemMetrics(SM_CYSCREEN) < height)) {
        CHECK(EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &initial));
        DEVMODEW mode = initial;
        mode.dmPelsWidth = width;
        mode.dmPelsHeight = height;
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        LONG result = ChangeDisplaySettingsW(&mode, 0);
        printf("DISPLAY mode_requested=%dx%d result=%ld\n", width, height, result);
        CHECK(result == DISP_CHANGE_SUCCESSFUL);
        changed_mode = 1;
    }
    WNDCLASSW wc = {.lpfnWndProc = wndproc,
                    .hInstance = module,
                    .lpszClassName = L"VulkanDesktopSequence",
                    .hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH)};
    CHECK(RegisterClassW(&wc));
    int x = width < GetSystemMetrics(SM_CXSCREEN) ? 8 : 0;
    int y = height < GetSystemMetrics(SM_CYSCREEN) ? 8 : 0;
    window = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Vulkan desktop frame sequence",
                             WS_POPUP | WS_VISIBLE, x, y, width, height, NULL, NULL, module, NULL);
    CHECK(window);
    SetForegroundWindow(window);
    UpdateWindow(window);
    pump();
    RECT client;
    CHECK(GetClientRect(window, &client));
    printf("WINDOW hwnd=%p client=%ldx%ld desktop=%dx%d\n", (void *)window, client.right,
           client.bottom, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    CHECK(client.right == width && client.bottom == height);
    const char *ie[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .pApplicationName = "desktop-sequence",
                             .apiVersion = VK_API_VERSION_1_0};
    VkInstanceCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                               .pApplicationInfo = &app,
                               .enabledExtensionCount = 2,
                               .ppEnabledExtensionNames = ie};
    VKOK(vkCreateInstance(&ic, NULL, &inst));
    VkWin32SurfaceCreateInfoKHR sc = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                      .hinstance = module,
                                      .hwnd = window};
    VKOK(vkCreateWin32SurfaceKHR(inst, &sc, NULL, &surface));
    uint32_t n = 0;
    VKOK(vkEnumeratePhysicalDevices(inst, &n, NULL));
    CHECK(n);
    devices = calloc(n, sizeof(*devices));
    CHECK(devices);
    VKOK(vkEnumeratePhysicalDevices(inst, &n, devices));
    VkPhysicalDevice gpu = devices[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    printf("GPU device=%s vendor=%04x driver=%u api=%u\n", props.deviceName, props.vendorID,
           props.driverVersion, props.apiVersion);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, NULL);
    CHECK(n);
    families = calloc(n, sizeof(*families));
    CHECK(families);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, families);
    uint32_t family = 0;
    for (; family < n; ++family) {
        VkBool32 ok = VK_FALSE;
        VKOK(vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, surface, &ok));
        if (ok && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            break;
    }
    CHECK(family < n);
    const float priority = 1;
    VkDeviceQueueCreateInfo qc = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                  .queueFamilyIndex = family,
                                  .queueCount = 1,
                                  .pQueuePriorities = &priority};
    const char *de = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo dc = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                             .queueCreateInfoCount = 1,
                             .pQueueCreateInfos = &qc,
                             .enabledExtensionCount = 1,
                             .ppEnabledExtensionNames = &de};
    VKOK(vkCreateDevice(gpu, &dc, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, family, 0, &q);
    VkSurfaceCapabilitiesKHR caps;
    VKOK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
    VKOK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, NULL));
    CHECK(n);
    formats = calloc(n, sizeof(*formats));
    CHECK(formats);
    VKOK(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, formats));
    VkSurfaceFormatKHR fmt = formats[0];
    if (fmt.format == VK_FORMAT_UNDEFINED)
        fmt.format = VK_FORMAT_B8G8R8A8_UNORM;
    for (uint32_t i = 0; i < n; ++i)
        if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM) {
            fmt = formats[i];
            break;
        }
    int srgb = fmt.format == VK_FORMAT_B8G8R8A8_SRGB || fmt.format == VK_FORMAT_R8G8B8A8_SRGB;
    CHECK(srgb || fmt.format == VK_FORMAT_B8G8R8A8_UNORM || fmt.format == VK_FORMAT_R8G8B8A8_UNORM);
    VkExtent2D extent = {(uint32_t)width, (uint32_t)height};
    printf("SURFACE requested=%dx%d current=%ux%u format=%d\n", width, height,
           caps.currentExtent.width, caps.currentExtent.height, fmt.format);
    CHECK(caps.currentExtent.width == UINT32_MAX ||
          (caps.currentExtent.width == extent.width && caps.currentExtent.height == extent.height));
    uint32_t alpha = caps.supportedCompositeAlpha;
    VkSwapchainCreateInfoKHR sw = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                   .surface = surface,
                                   .minImageCount = caps.minImageCount,
                                   .imageFormat = fmt.format,
                                   .imageColorSpace = fmt.colorSpace,
                                   .imageExtent = extent,
                                   .imageArrayLayers = 1,
                                   .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                   .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .preTransform = caps.currentTransform,
                                   .compositeAlpha =
                                       (VkCompositeAlphaFlagBitsKHR)(alpha & (0u - alpha)),
                                   .presentMode = VK_PRESENT_MODE_FIFO_KHR,
                                   .clipped = VK_TRUE};
    VKOK(vkCreateSwapchainKHR(dev, &sw, NULL, &swap));
    VKOK(vkGetSwapchainImagesKHR(dev, swap, &count, NULL));
    CHECK(count);
    images = calloc(count, sizeof(*images));
    views = calloc(count, sizeof(*views));
    fbs = calloc(count, sizeof(*fbs));
    drawn = calloc(count, sizeof(*drawn));
    CHECK(images && views && fbs && drawn);
    VKOK(vkGetSwapchainImagesKHR(dev, swap, &count, images));
    VkAttachmentDescription attachment = {.format = fmt.format,
                                          .samples = VK_SAMPLE_COUNT_1_BIT,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                          .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                               .colorAttachmentCount = 1,
                               .pColorAttachments = &ref};
    VkRenderPassCreateInfo rp = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                 .attachmentCount = 1,
                                 .pAttachments = &attachment,
                                 .subpassCount = 1,
                                 .pSubpasses = &sp};
    VKOK(vkCreateRenderPass(dev, &rp, NULL, &pass));
    for (uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo view_info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = fmt.format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VKOK(vkCreateImageView(dev, &view_info, NULL, &views[i]));
        VkFramebufferCreateInfo fb = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                      .renderPass = pass,
                                      .attachmentCount = 1,
                                      .pAttachments = &views[i],
                                      .width = extent.width,
                                      .height = extent.height,
                                      .layers = 1};
        VKOK(vkCreateFramebuffer(dev, &fb, NULL, &fbs[i]));
        VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VKOK(vkCreateSemaphore(dev, &si, NULL, &drawn[i]));
    }
    VkCommandPoolCreateInfo cp = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                  .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                  .queueFamilyIndex = family};
    VKOK(vkCreateCommandPool(dev, &cp, NULL, &pool));
    VkCommandBufferAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .commandPool = pool,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandBufferCount = 1};
    VkCommandBuffer cmd;
    VKOK(vkAllocateCommandBuffers(dev, &alloc, &cmd));
    VkFenceCreateInfo fc = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VKOK(vkCreateFence(dev, &fc, NULL, &fence));
    stop_sample = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(stop_sample);
    if (guest) {
        POINT external_point = {32, 32};
        CHECK(WindowFromPoint(external_point) == window);
        printf("WINDOWATPOINT 32 32 hwnd=%p\n", (void *)window);
    }
    if (guest && !getenv("BENCH_RFB_OBSERVER")) {
        thread = CreateThread(NULL, 0, sample_desktop, window, 0, NULL);
        CHECK(thread);
    }
#ifdef BENCH_FAST
    CHECK(run_precomputed(dev, pool, q, swap, pass, fbs, drawn, extent, count, srgb, window,
                          guest) == 0);
#else
    for (int id = 1; id <= frame_count; ++id) {
        if (guest && (id == 120 || id == frame_count)) {
            POINT pt = {32, 32};
            CHECK(WindowFromPoint(pt) == window);
        }
        pump();
        uint32_t idx;
        VKOK(vkAcquireNextImageKHR(dev, swap, UINT64_C(5000000000), VK_NULL_HANDLE, fence, &idx));
        VKOK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
        VKOK(vkResetFences(dev, 1, &fence));
        pump();
        int r, g, b;
        marker_rgb(id, keys, &r, &g, &b);
        VkClearValue clear = {
            .color.float32 = {channel(r, srgb), channel(g, srgb), channel(b, srgb), 1}};
        VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                          .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        VKOK(vkBeginCommandBuffer(cmd, &begin));
        VkRenderPassBeginInfo pb = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                    .renderPass = pass,
                                    .framebuffer = fbs[idx],
                                    .renderArea = {{0, 0}, extent},
                                    .clearValueCount = 1,
                                    .pClearValues = &clear};
        vkCmdBeginRenderPass(cmd, &pb, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdEndRenderPass(cmd);
        VKOK(vkEndCommandBuffer(cmd));
        VkSubmitInfo sub = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd,
                            .signalSemaphoreCount = 1,
                            .pSignalSemaphores = &drawn[idx]};
        VKOK(vkQueueSubmit(q, 1, &sub, fence));
        VkPresentInfoKHR pre = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                .waitSemaphoreCount = 1,
                                .pWaitSemaphores = &drawn[idx],
                                .swapchainCount = 1,
                                .pSwapchains = &swap,
                                .pImageIndices = &idx};
        VKOK(vkQueuePresentKHR(q, &pre));
        printf("PRESENT %d %d %.3f\n", id, keys & 1, now_ms());
        VKOK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
        VKOK(vkResetFences(dev, 1, &fence));
        VKOK(vkResetCommandBuffer(cmd, 0));
    }
#endif
    for (int i = 0; i < 180; ++i) {
        pump();
        Sleep(5);
    }
    rc = 0;
done:
    if (stop_sample)
        SetEvent(stop_sample);
    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    if (stop_sample)
        CloseHandle(stop_sample);
    if (dev)
        vkDeviceWaitIdle(dev);
    if (pool)
        vkDestroyCommandPool(dev, pool, NULL);
    if (fence)
        vkDestroyFence(dev, fence, NULL);
    for (uint32_t i = 0; i < count; ++i) {
        if (drawn && drawn[i])
            vkDestroySemaphore(dev, drawn[i], NULL);
        if (fbs && fbs[i])
            vkDestroyFramebuffer(dev, fbs[i], NULL);
        if (views && views[i])
            vkDestroyImageView(dev, views[i], NULL);
    }
    if (pass)
        vkDestroyRenderPass(dev, pass, NULL);
    if (swap)
        vkDestroySwapchainKHR(dev, swap, NULL);
    if (dev)
        vkDestroyDevice(dev, NULL);
    if (surface)
        vkDestroySurfaceKHR(inst, surface, NULL);
    if (inst)
        vkDestroyInstance(inst, NULL);
    if (window)
        DestroyWindow(window);
    if (changed_mode)
        ChangeDisplaySettingsW(&initial, 0);
    timeEndPeriod(1);
    free(images);
    free(fbs);
    free(views);
    free(drawn);
    free(formats);
    free(devices);
    free(families);
    return rc;
}
