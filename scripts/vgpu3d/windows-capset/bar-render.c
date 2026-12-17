/* SPDX-License-Identifier: GPL-2.0-or-later
 * Test-only graphics pass in the isolated QEMU process. The render target is
 * private. Vulkan copies the image directly into the imported guest BAR pages.
 * All objects live for this disposable process only. */
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "BAR test failed: %s\n", #x); return 0; } } while (0)
#define VK(call) do { VkResult rc = (call); if (rc != VK_SUCCESS) { \
    fprintf(stderr, "BAR test VkResult %d: %s\n", rc, #call); return 0; } } while (0)

static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkImage image;
static VkBuffer readback;
static VkRenderPass pass;
static VkFramebuffer framebuffer;
static VkCommandBuffer cmd;
static VkFence fence;
static const VkFormat format = VK_FORMAT_R8G8B8A8_UINT;
enum { W = 512, BYTES = W * W * 4 };

static uint32_t find_type(uint32_t bits, VkMemoryPropertyFlags required)
{
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & required) == required)
            return i;
    }
    return UINT32_MAX;
}

static int initialize(void *pixels)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "EVQ WHPX graphics BAR test", .apiVersion = VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app };
    VkInstance instance;
    VK(vkCreateInstance(&ic, NULL, &instance));
    VkPhysicalDevice candidates[16];
    uint32_t count = 16;
    VK(vkEnumeratePhysicalDevices(instance, &count, candidates));
    VkPhysicalDeviceProperties props;
    for (uint32_t i = 0; i < count; ++i) {
        vkGetPhysicalDeviceProperties(candidates[i], &props);
        if (props.vendorID == 0x1002 && (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
            props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)) {
            physical = candidates[i];
            break;
        }
    }
    REQUIRE(physical);
    fprintf(stderr, "BAR test device=%s id=%04x:%04x\n", props.deviceName,
            props.vendorID, props.deviceID);
    VkQueueFamilyProperties families[32];
    count = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    REQUIRE(family < count);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qc = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority };
    const char *ext = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    VkDeviceCreateInfo dc = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &qc,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &ext };
    VK(vkCreateDevice(physical, &dc, NULL, &device));
    vkGetDeviceQueue(device, family, 0, &queue);

    VkPhysicalDeviceExternalMemoryHostPropertiesEXT host = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT };
    VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &host };
    vkGetPhysicalDeviceProperties2(physical, &p2);
    REQUIRE(host.minImportedHostPointerAlignment &&
            !((uintptr_t)pixels % host.minImportedHostPointerAlignment) &&
            !(BYTES % host.minImportedHostPointerAlignment));
    VkPhysicalDeviceExternalBufferInfo query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT };
    VkExternalBufferProperties caps = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES };
    vkGetPhysicalDeviceExternalBufferProperties(physical, &query, &caps);
    VkExternalMemoryFeatureFlags flags = caps.externalMemoryProperties.externalMemoryFeatures;
    REQUIRE(flags & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT);
    REQUIRE(!(flags & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT));
    VkExternalMemoryBufferCreateInfo external = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = query.handleType };
    VkBufferCreateInfo bc = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &external,
        .usage = query.usage, .size = BYTES };
    VK(vkCreateBuffer(device, &bc, NULL, &readback));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, readback, &req);
    REQUIRE(req.size <= BYTES);
    PFN_vkGetMemoryHostPointerPropertiesEXT get_ptr =
        (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(device, "vkGetMemoryHostPointerPropertiesEXT");
    REQUIRE(get_ptr);
    VkMemoryHostPointerPropertiesEXT ptr = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
    VK(get_ptr(device, query.handleType, pixels, &ptr));
    VkImportMemoryHostPointerInfoEXT import = { .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType = query.handleType, .pHostPointer = pixels };
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &import,
        .allocationSize = BYTES, .memoryTypeIndex = find_type(ptr.memoryTypeBits & req.memoryTypeBits,
             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    REQUIRE(ai.memoryTypeIndex != UINT32_MAX);
    VkDeviceMemory shared, local;
    VK(vkAllocateMemory(device, &ai, NULL, &shared));
    VK(vkBindBufferMemory(device, readback, shared, 0));
    fprintf(stderr, "BAR test imported=%u alignment=%llu type=%u\n", BYTES,
            (unsigned long long)host.minImportedHostPointerAlignment, ai.memoryTypeIndex);

    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {W, W, 1},
        .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VK(vkCreateImage(device, &image_info, NULL, &image));
    vkGetImageMemoryRequirements(device, image, &req);
    ai.pNext = NULL;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = find_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    REQUIRE(ai.memoryTypeIndex != UINT32_MAX);
    VK(vkAllocateMemory(device, &ai, NULL, &local));
    VK(vkBindImageMemory(device, image, local, 0));
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image, .format = format, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1} };
    VkImageView view;
    VK(vkCreateImageView(device, &view_info, NULL, &view));
    VkAttachmentDescription attachment = { .format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &ref };
    VkSubpassDependency dependency = { .srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    VkRenderPassCreateInfo rp = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 1, .pDependencies = &dependency };
    VK(vkCreateRenderPass(device, &rp, NULL, &pass));
    VkFramebufferCreateInfo fb = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = pass, .attachmentCount = 1, .pAttachments = &view, .width = W, .height = W, .layers = 1 };
    VK(vkCreateFramebuffer(device, &fb, NULL, &framebuffer));
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = family, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandPool pool;
    VK(vkCreateCommandPool(device, &pool_info, NULL, &pool));
    VkCommandBufferAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool, .commandBufferCount = 1 };
    VK(vkAllocateCommandBuffers(device, &alloc, &cmd));
    VkFenceCreateInfo fc = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VK(vkCreateFence(device, &fc, NULL, &fence));
    return 1;
}

int evq_draw_bar(void *pixels, uint32_t seed)
{
    if (!device && !initialize(pixels)) return 0;
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VK(vkBeginCommandBuffer(cmd, &begin));
    VkRenderPassBeginInfo render = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = framebuffer, .renderArea.extent = {W, W} };
    vkCmdBeginRenderPass(cmd, &render, VK_SUBPASS_CONTENTS_INLINE);
    for (uint32_t i = 0; i < 4; ++i) {
        VkClearAttachment color = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .clearValue.color.uint32 = {(seed + i * 43) & 255, (seed >> 8) & 255, 60*i, 255} };
        VkClearRect rect = { .rect = {{(i % 2)*256, (i / 2)*256}, {256, 256}}, .layerCount = 1 };
        vkCmdClearAttachments(cmd, 1, &color, 1, &rect);
    }
    vkCmdEndRenderPass(cmd);
    VkBufferImageCopy copy = { .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {W, W, 1} };
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &barrier, 0, NULL, 0, NULL);
    VK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &cmd };
    VK(vkQueueSubmit(queue, 1, &submit, fence));
    VK(vkWaitForFences(device, 1, &fence, VK_TRUE, 3000000000ULL));
    VK(vkResetFences(device, 1, &fence));
    return 1;
}
