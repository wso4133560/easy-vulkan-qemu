/* Windows guest, standard loader. Submit a binary signal, consume it on a
 * second submit, check timeline progress and verify every mapped word. */
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define OK(expr) do { VkResult r=(expr); if (r!=VK_SUCCESS) { \
    printf("FAIL %s result=%d\n",#expr,r); return 1; } } while (0)
#define REQUIRE(expr) do { if (!(expr)) { printf("FAIL %s\n",#expr); return 2; } } while (0)
int main(void)
{
    setvbuf(stdout,NULL,_IONBF,0);
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="evq-sync2",
                           .apiVersion=VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance instance;
    OK(vkCreateInstance(&ci,NULL,&instance));
    VkPhysicalDevice gpu;
    uint32_t count=1;
    OK(vkEnumeratePhysicalDevices(instance,&count,&gpu));
    REQUIRE(count==1);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu,&props);
    printf("device=%s API=%u.%u\n",props.deviceName,VK_VERSION_MAJOR(props.apiVersion),
           VK_VERSION_MINOR(props.apiVersion));
    REQUIRE(props.apiVersion>=VK_API_VERSION_1_3 && props.vendorID==0x1002 &&
            props.deviceID==0x15bf && strstr(props.deviceName,"Venus"));
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline={
        .sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceSynchronization2Features sync={
        .sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES,.pNext=&timeline};
    VkPhysicalDeviceFeatures2 features={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,.pNext=&sync};
    vkGetPhysicalDeviceFeatures2(gpu,&features);
    REQUIRE(sync.synchronization2 && timeline.timelineSemaphore);
    VkQueueFamilyProperties families[32];
    count=32;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&count,families);
    uint32_t family=0;
    while (family<count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
    REQUIRE(family<count);
    const float priority=1;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,
        .pQueueCreateInfos=&qi,.pNext=&sync};
    VkDevice dev;
    OK(vkCreateDevice(gpu,&di,NULL,&dev));
    VkQueue q;
    vkGetDeviceQueue(dev,family,0,&q);
    const uint32_t bytes=1<<20, value=0x780d1337u;
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size=bytes,.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buf;
    OK(vkCreateBuffer(dev,&bi,NULL,&buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev,buf,&req);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(gpu,&mp);
    uint32_t type=0,flags=VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    while (type<mp.memoryTypeCount && (!(req.memoryTypeBits & (1u<<type)) ||
           (mp.memoryTypes[type].propertyFlags & flags)!=flags)) type++;
    REQUIRE(type<mp.memoryTypeCount);
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize=req.size,.memoryTypeIndex=type};
    VkDeviceMemory mem;
    OK(vkAllocateMemory(dev,&ai,NULL,&mem));
    OK(vkBindBufferMemory(dev,buf,mem,0));
    void *map;
    OK(vkMapMemory(dev,mem,0,bytes,0,&map));
    memset(map,0,bytes);
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family};
    VkCommandPool pool;
    OK(vkCreateCommandPool(dev,&pi,NULL,&pool));
    VkCommandBufferAllocateInfo ca={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool=pool,.commandBufferCount=1};
    VkCommandBuffer cb;
    OK(vkAllocateCommandBuffers(dev,&ca,&cb));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cb,&begin));
    vkCmdFillBuffer(cb,buf,0,bytes,value);
    VkMemoryBarrier2 barrier={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask=VK_PIPELINE_STAGE_2_TRANSFER_BIT,.srcAccessMask=VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask=VK_PIPELINE_STAGE_2_HOST_BIT,.dstAccessMask=VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo dep={.sType=VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount=1,.pMemoryBarriers=&barrier};
    vkCmdPipelineBarrier2(cb,&dep);
    OK(vkEndCommandBuffer(cb));
    VkSemaphoreCreateInfo sc={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore binary,clock;
    OK(vkCreateSemaphore(dev,&sc,NULL,&binary));
    VkSemaphoreTypeCreateInfo ti={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                  .semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE};
    sc.pNext=&ti;
    OK(vkCreateSemaphore(dev,&sc,NULL,&clock));
    VkSemaphoreSubmitInfo sem={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore=binary,.stageMask=VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkSubmitInfo2 first={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .signalSemaphoreInfoCount=1,.pSignalSemaphoreInfos=&sem};
    OK(vkQueueSubmit2(q,1,&first,NULL));
    VkSemaphoreSubmitInfo signal=sem;
    signal.semaphore=clock;
    signal.value=17;
    VkCommandBufferSubmitInfo cmd={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,.commandBuffer=cb};
    VkSubmitInfo2 second={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO_2,.waitSemaphoreInfoCount=1,
        .pWaitSemaphoreInfos=&sem,.signalSemaphoreInfoCount=1,.pSignalSemaphoreInfos=&signal,
        .commandBufferInfoCount=1,.pCommandBufferInfos=&cmd};
    OK(vkQueueSubmit2(q,1,&second,NULL));
    VkSemaphoreWaitInfo wait={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount=1,.pSemaphores=&clock,.pValues=&signal.value};
    OK(vkWaitSemaphores(dev,&wait,5000000000ULL));
    uint64_t counter=0;
    OK(vkGetSemaphoreCounterValue(dev,clock,&counter));
    REQUIRE(counter==17);
    for (unsigned i=0;i<bytes/4;i++) REQUIRE(((uint32_t*)map)[i]==value);
    OK(vkQueueWaitIdle(q));
    vkDestroySemaphore(dev,binary,NULL);
    vkDestroySemaphore(dev,clock,NULL);
    vkDestroyCommandPool(dev,pool,NULL);
    vkUnmapMemory(dev,mem);
    vkDestroyBuffer(dev,buf,NULL);
    vkFreeMemory(dev,mem,NULL);
    vkDestroyDevice(dev,NULL);
    vkDestroyInstance(instance,NULL);
    printf("SYNC2_PASS timeline=%llu words=%u value=%08x\n",(unsigned long long)counter,bytes/4,value);
    return 0;
}
