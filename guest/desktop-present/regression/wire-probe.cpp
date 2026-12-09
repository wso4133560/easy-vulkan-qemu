#define VK_USE_PLATFORM_WAYLAND_KHR
#include "common/desktop_present.hpp"
#include "server/own_window.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <set>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <vulkan/vulkan.h>
#define OK(x)                                                                  \
  do {                                                                         \
    VkResult rr = (x);                                                         \
    if (rr != VK_SUCCESS && rr != VK_SUBOPTIMAL_KHR) {                         \
      fprintf(stderr, "line=%d result=%d %s\n", __LINE__, int(rr), #x);        \
      return 1;                                                                \
    }                                                                          \
  } while (false)
int main(int argc, char **argv) {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_2;
  VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ii.pApplicationInfo = &app;
  const char *exts[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                        VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
  ii.enabledExtensionCount = 2;
  ii.ppEnabledExtensionNames = exts;
  VkInstance inst{};
  OK(vkCreateInstance(&ii, nullptr, &inst));
  uint32_t n = 1;
  VkPhysicalDevice pd{};
  OK(vkEnumeratePhysicalDevices(inst, &n, &pd));
  struct Target {
    OwnWindow win;
    VkSurfaceKHR surface{};
    VkSwapchainKHR swap{};
    VkSemaphore acquired{};
    std::vector<VkImage> images;
  };
  constexpr unsigned N = 3;
  Target targets[N];
  for (auto &t : targets) {
    if (!t.win.create())
      return 2;
    VkWaylandSurfaceCreateInfoKHR wi{
        VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR};
    wi.display = t.win.display();
    wi.surface = t.win.surface();
    OK(vkCreateWaylandSurfaceKHR(inst, &wi, nullptr, &t.surface));
  }
  const VkExtent2D extent{uint32_t(atoi(argv[1])), uint32_t(atoi(argv[2]))};
  uint32_t f = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, nullptr);
  for (; f < n; ++f) {
    VkBool32 supports{};
    OK(vkGetPhysicalDeviceSurfaceSupportKHR(pd, f, targets[0].surface,
                                            &supports));
    if (supports)
      break;
  }
  if (f == n)
    return 3;
  const bool fixture = getenv("DESKTOP_QUEUE_FIXTURE") != nullptr;
  float priority[2] = {1, 1};
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueCount = fixture ? 2 : 1;
  qi.pQueuePriorities = priority;
  qi.queueFamilyIndex = f;
  VkPhysicalDeviceTimelineSemaphoreFeatures timeline_feature{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
  timeline_feature.timelineSemaphore = VK_TRUE;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.pNext = &timeline_feature;
  const char *devexts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  di.ppEnabledExtensionNames = devexts;
  di.enabledExtensionCount = 1;
  di.queueCreateInfoCount = 1;
  di.pQueueCreateInfos = &qi;
  VkDevice dev{};
  OK(vkCreateDevice(pd, &di, nullptr, &dev));
  VkQueue queue{}, independent{};
  vkGetDeviceQueue(dev, f, 0, &queue);
  if (fixture)
    vkGetDeviceQueue(dev, f, 1, &independent);
  VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  VkSemaphore painted{};
  OK(vkCreateSemaphore(dev, &si, nullptr, &painted));
  VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  si.pNext = &ti;
  VkSemaphore timeline{};
  OK(vkCreateSemaphore(dev, &si, nullptr, &timeline));
  si.pNext = nullptr;
  VkSwapchainKHR swaps[N];
  VkSemaphore acquired[N];
  VkPipelineStageFlags stages[N];
  for (unsigned i = 0; i < N; ++i) {
    auto &t = targets[i];
    VkSurfaceCapabilitiesKHR caps{};
    OK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, t.surface, &caps));
    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = t.surface;
    sci.minImageCount = caps.minImageCount;
    sci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    sci.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    sci.imageExtent = extent;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    OK(vkCreateSwapchainKHR(dev, &sci, nullptr, &t.swap));
    swaps[i] = t.swap;
    OK(vkGetSwapchainImagesKHR(dev, t.swap, &n, nullptr));
    t.images.resize(n);
    OK(vkGetSwapchainImagesKHR(dev, t.swap, &n, t.images.data()));
    OK(vkCreateSemaphore(dev, &si, nullptr, &t.acquired));
    acquired[i] = t.acquired;
    stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
  }
  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.queueFamilyIndex = f;
  VkCommandPool pool{};
  OK(vkCreateCommandPool(dev, &pi, nullptr, &pool));
  VkCommandBufferAllocateInfo ai{
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ai.commandPool = pool;
  ai.commandBufferCount = 1;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  VkCommandBuffer cmd{};
  OK(vkAllocateCommandBuffers(dev, &ai, &cmd));
  const size_t barlen = 32u << 20;
  int fd = open(getenv("VK_REMOTING_IVSHMEM_FILE"), O_RDWR);
  auto *bytes =
      (char *)mmap(nullptr, barlen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (bytes == MAP_FAILED)
    return 4;
  const uint32_t slot_size = remoting::desktop_slot_bytes(barlen);
  unsigned hits[N]{}, checks = 0, blocked_present_ms = 0;
  for (unsigned frame = 0; frame < 10; ++frame) {
    fprintf(stderr, "starting frame=%u\n", frame);
    uint32_t indices[N]{};
    for (unsigned i = 0; i < N; ++i)
      OK(vkAcquireNextImageKHR(dev, swaps[i], UINT64_MAX, acquired[i],
                               VK_NULL_HANDLE, &indices[i]));
    OK(vkResetCommandPool(dev, pool, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cmd, &bi));
    for (unsigned i = 0; i < N; ++i) {
      VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      b.image = targets[i].images[indices[i]];
      b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                           nullptr, 1, &b);
      VkClearColorValue color{
          {float(i + 1) / 255.f, float(frame + 1) / 255.f, 1.f, 1.f}};
      vkCmdClearColorImage(cmd, b.image, b.newLayout, &color, 1,
                           &b.subresourceRange);
      b.oldLayout = b.newLayout;
      b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      b.dstAccessMask = 0;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr,
                           0, nullptr, 1, &b);
    }
    OK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.waitSemaphoreCount = N;
    submit.pWaitSemaphores = acquired;
    submit.pWaitDstStageMask = stages;
    if (frame != 3) {
      submit.signalSemaphoreCount = 1;
      submit.pSignalSemaphores = &painted;
    }
    OK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.swapchainCount = N;
    present.pSwapchains = swaps;
    present.pImageIndices = indices;
    if (fixture && frame == 4) {
      const uint64_t value = 2;
      VkTimelineSemaphoreSubmitInfo ts{
          VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
      ts.waitSemaphoreValueCount = 1;
      ts.pWaitSemaphoreValues = &value;
      VkSubmitInfo unrelated{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      unrelated.pNext = &ts;
      unrelated.waitSemaphoreCount = 1;
      unrelated.pWaitSemaphores = &timeline;
      unrelated.pWaitDstStageMask = stages;
      OK(vkQueueSubmit(independent, 1, &unrelated, VK_NULL_HANDLE));
    }
    if (frame == 3) {
      OK(vkQueueWaitIdle(queue));
      const uint64_t value = 1;
      VkTimelineSemaphoreSubmitInfo ts{
          VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
      ts.waitSemaphoreValueCount = 1;
      ts.pWaitSemaphoreValues = &value;
      VkSubmitInfo blocked{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      blocked.pNext = &ts;
      blocked.waitSemaphoreCount = 1;
      blocked.pWaitSemaphores = &timeline;
      blocked.pWaitDstStageMask = stages;
      OK(vkQueueSubmit(queue, 1, &blocked, VK_NULL_HANDLE));
      const auto start = std::chrono::steady_clock::now();
      VkResult signal_result = VK_NOT_READY;
      std::thread later([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
        signal.semaphore = timeline;
        signal.value = 1;
        signal_result = vkSignalSemaphore(dev, &signal);
      });
      const auto presented = vkQueuePresentKHR(queue, &present);
      later.join();
      OK(presented);
      OK(signal_result);
      blocked_present_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - start)
              .count();
      fprintf(stderr, "later host signal OK present_ms=%u\n",
              blocked_present_ms);
    } else {
      present.waitSemaphoreCount = 1;
      present.pWaitSemaphores = &painted;
      OK(vkQueuePresentKHR(queue, &present));
    }
    OK(vkQueueWaitIdle(queue));
    unsigned arrived = 0;
    for (unsigned retry = 0; retry < 100 && arrived < 2; ++retry) {
      for (unsigned j = 0; j < remoting::kDesktopSlots; ++j) {
        char *slot = bytes + remoting::kDesktopOffset + j * slot_size;
        if (!remoting::desktop_cas(slot, remoting::DesktopReady,
                                   remoting::DesktopReading))
          continue;
        remoting::DesktopFrame meta{};
        memcpy(&meta, slot + 8, sizeof(meta));
        if (meta.width != extent.width || meta.height != extent.height ||
            meta.stride != extent.width * 4 ||
            meta.format != VK_FORMAT_B8G8R8A8_UNORM || !meta.swapchain ||
            meta.swapchain > N)
          return 5;
        uint32_t expected =
            0xff0000ffu | uint32_t(meta.swapchain) << 16 | (frame + 1) << 8;
        for (size_t k = 0; k < size_t(extent.width) * extent.height; ++k) {
          uint32_t actual;
          memcpy(&actual, slot + remoting::kDesktopHeader + k * 4, 4);
          if (actual != expected) {
            fprintf(stderr,
                    "wrong pixel frame=%u chain=%lu pixel=%08x expected=%08x\n",
                    frame, meta.swapchain, actual, expected);
            return 6;
          }
        }
        ++hits[meta.swapchain - 1];
        ++checks;
        ++arrived;
        remoting::ring_store(slot, remoting::DesktopFree);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (arrived != 2) {
      fprintf(stderr, "missing frame=%u count=%u\n", frame, arrived);
      return 8;
    }
    if (fixture && frame == 7) {
      VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
      signal.semaphore = timeline;
      signal.value = 2;
      OK(vkSignalSemaphore(dev, &signal));
      OK(vkQueueWaitIdle(independent));
      fprintf(stderr, "render queue continued for 4 frames while separate "
                      "queue waited for signal 2\n");
    }
  }
  OK(vkDeviceWaitIdle(dev));
  vkDestroyCommandPool(dev, pool, nullptr);
  vkDestroySemaphore(dev, timeline, nullptr);
  vkDestroySemaphore(dev, painted, nullptr);
  for (auto &t : targets) {
    vkDestroySemaphore(dev, t.acquired, nullptr);
    vkDestroySwapchainKHR(dev, t.swap, nullptr);
  }
  OK(vkDeviceWaitIdle(dev));
  vkDestroyDevice(dev, nullptr);
  for (auto &t : targets)
    vkDestroySurfaceKHR(inst, t.surface, nullptr);
  vkDestroyInstance(inst, nullptr);
  munmap(bytes, barlen);
  printf(
      "wire WSI %ux%u checked=%u counts=%u/%u/%u future_signal_present_ms=%u\n",
      extent.width, extent.height, checks, hits[0], hits[1], hits[2],
      blocked_present_ms);
  return checks >= 12 && hits[0] && hits[1] && hits[2] &&
                 blocked_present_ms < 1000
             ? 0
             : 7;
}
