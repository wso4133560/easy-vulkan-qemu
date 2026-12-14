#include <cassert>
#include <vector>
#include <thread>
#include "evq_library.h"
#include <vulkan/vulkan.h>
#include "evq_video.h"

int main() {
  using namespace dxvk::evq;
  assert(!preparingLibrary);
  {
    PrepareLibraryScope outer;
    { PrepareLibraryScope nested; assert(preparingLibrary); }
    assert(preparingLibrary);
    std::thread other([] { assert(!preparingLibrary); });
    other.join();
  }
  assert(!preparingLibrary);
  LibraryPublication tested;
  tested.publish(true, false);
  assert(!tested.ready());
  tested.select();
  tested.publish(false, false);
  tested.publish(true, true);
  assert(!tested.ready());
  int flags = 0;
  std::thread publish([&] { flags = 17; tested.publish(true, false); });
  while (!tested.ready()) std::this_thread::yield();
  assert(flags == 17);
  publish.join();
  assert(!requested("", ""));
  assert(!requested("iv42", "async"));
  assert(!requested("venus", "cpu"));
  assert(!requested("venus", ""));
  assert(!requested("auto", "other"));
  assert(requested("venus", "copy"));
  assert(requested("venus", "async"));
  assert(!requested("auto", "direct")); // retain the old eager probe and IV42 fallback
  assert(requested("venus", "direct"));
  assert(requested("venus", "tracked"));
  assert(!requested("auto", "tracked"));
  assert(requested("venus", "queued"));
  assert(!requested("auto", "queued"));
  assert(needsFlush(0, 0));
  assert(needsFlush(0, 22));
  assert(needsFlush(23, 22));
  assert(!needsFlush(22, 22));
  assert(!needsFlush(8, 22));
  struct Wait { int fence; uint64_t value; };
  std::vector<Wait> waits = {{2, 77}};
  addWait(waits, Wait{1, 2});
  addWait(waits, Wait{1, 7});
  addWait(waits, Wait{1, 4});
  addWait(waits, Wait{2, 13});
  assert(waits.size() == 2 && waits[0].value == 77 && waits[1].value == 7);
  // D3D11CommonTexture assigns both flags to every multi-plane image.
  constexpr VkImageCreateFlags planeViews = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT
                                        | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
  assert(canReplacePlaneViews(planeViews));
  assert(canReplacePlaneViews(0));
  assert(!canReplacePlaneViews(planeViews | VK_IMAGE_CREATE_SPARSE_BINDING_BIT));
  assert(!canReplacePlaneViews(VK_IMAGE_CREATE_DISJOINT_BIT));
  VkVideoFormatPropertiesKHR props = {};
  props.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
  props.imageTiling = VK_IMAGE_TILING_OPTIMAL;
  props.imageUsageFlags = directUsage;
  props.imageType = VK_IMAGE_TYPE_2D;
  assert(canSampleVideo(props, VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT, true));
  assert(!canSampleVideo(props, VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT, false));
  assert(!canSampleVideo(props, 0, true));
  props.imageUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
  assert(!canSampleVideo(props, VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT, true));
  assert(directExtent(1280, 720));
  assert(directExtent(1920, 1152)); // FFmpeg aligns AV1 surfaces to 128 rows
  assert(directExtent(1920, 1088));
  assert(!directExtent(1920, 1080));
  assert(!directExtent(0, 720));
  assert(!directExtent(1936, 1152));
  assert(!directExtent(1920, 1168));
  VkQueueFamilyProperties q = {};
  q.queueCount = 1;
  q.queueFlags = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_VIDEO_DECODE_BIT_KHR;
  assert(!usable(q, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR));
  assert(usable(q, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR));
  q.queueFlags |= VK_QUEUE_GRAPHICS_BIT;
  assert(!usable(q, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR));
  q.queueFlags = VK_QUEUE_VIDEO_DECODE_BIT_KHR;
  assert(!usable(q, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR));
  q.queueFlags |= VK_QUEUE_TRANSFER_BIT;
  q.queueCount = 0;
  assert(!usable(q, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR));
}
