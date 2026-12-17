/* Exercise Venus's resource-zero import on a real Windows Vulkan queue.
 * No VM or memory resources are needed for this isolated handler test. */
#include "dispatch.c"

void *lab_pointer(uint32_t c,uint32_t i,uint64_t off,uint64_t n) { abort(); }
void *lab_reserve(uint32_t c,uint64_t i,uint64_t n) { abort(); }
void lab_release(uint32_t c,uint64_t i) {}

static bool try_import(uint32_t resource)
{
    if (setjmp(abort_decode)) return false;
    VkImportSemaphoreResourceInfoMESA res={
        .sType=VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_RESOURCE_INFO_MESA,
        .semaphore=(VkSemaphore)lab_lookup(2,VK_OBJECT_TYPE_SEMAPHORE),.resourceId=resource};
    struct vn_command_vkImportSemaphoreResourceMESA cmd={
        .device=(VkDevice)lab_lookup(1,VK_OBJECT_TYPE_DEVICE),.pImportSemaphoreResourceInfo=&res};
    on_ImportSemaphoreResourceMESA(&work,&cmd);
    return true;
}

static unsigned published;
static bool check_order(unsigned slot)
{
    CHECK(slot==published%4);
    ++published;
    return true;
}

static void test_submissions(void)
{
    const VkDevice dev=current->device;
    const VkQueue queue=current->first_queue;
    media.dev=dev;
    media.ready=true;
    media.frame=check_order;
    VkFenceCreateInfo fi={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    for (unsigned i=0;i<MAX_SUBMISSIONS;i++)
        VK_OK(vkCreateFence(dev,&fi,NULL,&media.submissions[i].fence));
    // A host-signalled timeline gates the first submission so fast GPUs
    // cannot complete it before the FIFO fills. No guest waits are involved.
    VkSemaphoreTypeCreateInfo type={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType=VK_SEMAPHORE_TYPE_TIMELINE};
    VkSemaphoreCreateInfo ci={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,.pNext=&type};
    VkSemaphore gate;
    VK_OK(vkCreateSemaphore(dev,&ci,NULL,&gate));
    for (uint64_t pass=1;pass<=3;pass++) {
        const VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkTimelineSemaphoreSubmitInfo wait={.sType=VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
            .waitSemaphoreValueCount=1,.pWaitSemaphoreValues=&pass};
        VkSubmitInfo info={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.pNext=&wait,
            .waitSemaphoreCount=1,.pWaitSemaphores=&gate,.pWaitDstStageMask=&stage};
        for (unsigned i=0;i<4;i++) {
            Submission *s=media_reserve(queue,1u<<i);
            VK_OK(vkQueueSubmit(queue,1,&info,s->fence));
            media_commit(s);
        }
        bool pending=lab_finish_frame(false) && media.count==4 && media.occupied==15 &&
                     published==(pass-1)*4;
        VkSemaphoreSignalInfo signal={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,.semaphore=gate,.value=pass};
        VK_OK(vkSignalSemaphore(dev,&signal));
        CHECK(pending && lab_finish_frame(true) && !media.count && !media.occupied && published==pass*4);
    }
    CHECK(media.peak_frames==4);
    vkDestroySemaphore(dev,gate,NULL);
    media_stop(dev);
    puts("PASS AMD Vulkan FIFO depth=4 ordered retirements=12");
}
int main(void)
{
    if (setjmp(abort_decode)) return 1;
    CHECK(lab_context(1,true));
    current=find_ctx(1);
    table=current->handles;
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_3};
    VkInstanceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VK_OK(vkCreateInstance(&ci,NULL,&current->instance));
    VkPhysicalDevice adapters[32],gpu=NULL;
    uint32_t count=32;
    VK_OK(vkEnumeratePhysicalDevices(current->instance,&count,adapters));
    for (unsigned i=0;i<count;i++) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(adapters[i],&p);
        if (p.vendorID==0x1002 && p.deviceID==0x15bf) gpu=adapters[i];
    }
    CHECK(gpu);
    VkQueueFamilyProperties families[32];
    count=32;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu,&count,families);
    unsigned family=0;
    while (family<count && !(families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT)) family++;
    CHECK(family<count);
    const float priority=1;
    VkDeviceQueueCreateInfo q={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
    VkPhysicalDeviceTimelineSemaphoreFeatures timelines={
        .sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES,.timelineSemaphore=VK_TRUE};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=&timelines,.queueCreateInfoCount=1,
                           .pQueueCreateInfos=&q};
    VK_OK(vkCreateDevice(gpu,&di,NULL,&current->device));
    vkGetDeviceQueue(current->device,family,0,&current->first_queue);
    bind_object(1,VK_OBJECT_TYPE_DEVICE,(uintptr_t)current->device);
    VkSemaphoreCreateInfo si={.sType=VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore sem;
    VK_OK(vkCreateSemaphore(current->device,&si,NULL,&sem));
    bind_object(2,VK_OBJECT_TYPE_SEMAPHORE,(uintptr_t)sem);
    const VkPipelineStageFlags stage=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo consume={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.waitSemaphoreCount=1,
                         .pWaitSemaphores=&sem,.pWaitDstStageMask=&stage};
    if (try_import(1)) return 2;
    for (unsigned i=0;i<2;i++) {
        if (!try_import(0) || try_import(0)) return 3;
        if (setjmp(abort_decode)) return 4;
        check_wait(sem,0);
        VK_OK(vkQueueSubmit(current->first_queue,1,&consume,NULL));
        VK_OK(vkQueueWaitIdle(current->first_queue));
    }
    vkDestroySemaphore(current->device,sem,NULL);
    test_submissions();
    lab_context(1,false);
    puts("PASS 1002:15bf import zero and consume twice, rejected nonzero and duplicate payloads");
    return 0;
}
