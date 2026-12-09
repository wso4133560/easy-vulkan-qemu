// Test-only queue-family fixture for llvmpipe, which exposes one real queue.
// Rendering and WSI stay on that real queue. The second queue accepts only an
// empty submission waiting for a real timeline semaphore on the same VkDevice.
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <mutex>
#include <vector>
#include <vulkan/vulkan.h>
namespace {
alignas(16) char marker[64];
VkQueue other = reinterpret_cast<VkQueue>(marker);
VkDevice owner;
VkSemaphore blocked{};
uint64_t value{};
std::mutex mutex;
template <class T> T real(const char *name) {
  return reinterpret_cast<T>(dlsym(RTLD_NEXT, name));
}
} // namespace
extern "C" VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(
    VkPhysicalDevice pd, uint32_t *n, VkQueueFamilyProperties *props) {
  real<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(__func__)(pd, n, props);
  if (props && *n && props[0].queueCount == 1)
    props[0].queueCount = 2;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *in,
               const VkAllocationCallbacks *a, VkDevice *out) {
  VkDeviceCreateInfo copy = *in;
  std::vector<VkDeviceQueueCreateInfo> families(
      in->pQueueCreateInfos, in->pQueueCreateInfos + in->queueCreateInfoCount);
  for (auto &f : families)
    if (f.queueFamilyIndex == 0 && f.queueCount == 2)
      f.queueCount = 1;
  copy.pQueueCreateInfos = families.data();
  auto r = real<PFN_vkCreateDevice>(__func__)(pd, &copy, a, out);
  if (r == VK_SUCCESS)
    owner = *out;
  return r;
}
extern "C" VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice dev,
                                                       uint32_t family,
                                                       uint32_t index,
                                                       VkQueue *queue) {
  if (family == 0 && index == 1) {
    *queue = other;
    return;
  }
  real<PFN_vkGetDeviceQueue>(__func__)(dev, family, index, queue);
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *infos, VkFence fence) {
  if (q != other)
    return real<PFN_vkQueueSubmit>(__func__)(q, n, infos, fence);
  if (n != 1 || infos->commandBufferCount || infos->signalSemaphoreCount ||
      infos->waitSemaphoreCount != 1 || fence)
    abort();
  auto *timeline =
      static_cast<const VkTimelineSemaphoreSubmitInfo *>(infos->pNext);
  if (!timeline ||
      timeline->sType != VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
    abort();
  std::lock_guard<std::mutex> l(mutex);
  blocked = infos->pWaitSemaphores[0];
  value = *timeline->pWaitSemaphoreValues;
  uint64_t current = 99;
  real<PFN_vkGetSemaphoreCounterValue>("vkGetSemaphoreCounterValue")(
      owner, blocked, &current);
  if (current >= value)
    abort();
  fprintf(stderr,
          "fixture queue B pending real timeline counter=%lu wait=%lu\n",
          current, value);
  return VK_SUCCESS;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkQueueWaitIdle(VkQueue q) {
  if (q != other)
    return real<PFN_vkQueueWaitIdle>(__func__)(q);
  std::lock_guard<std::mutex> l(mutex);
  VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  wi.semaphoreCount = 1;
  wi.pSemaphores = &blocked;
  wi.pValues = &value;
  auto r =
      real<PFN_vkWaitSemaphores>("vkWaitSemaphores")(owner, &wi, 1000000000);
  if (r == VK_SUCCESS)
    fprintf(stderr, "fixture queue B completed pending wait=%lu\n", value);
  return r;
}
