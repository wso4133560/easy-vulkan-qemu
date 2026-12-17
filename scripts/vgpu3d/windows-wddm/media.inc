/* Optional single-stream experiment. Track up to four outstanding captures. The D3D11 resource stays alive until Vulkan releases it. */
typedef struct {
    VkDeviceMemory memory;
    VkImage target;
    VkCommandBuffer pending;
    bool used;
} CaptureSlot;
enum { MAX_SUBMISSIONS=4 };
typedef struct {
    VkFence fence;
    unsigned mask;
} Submission;
typedef struct {
    CaptureSlot slots[4];
    VkDevice dev;
    HMODULE module;
    bool (*frame)(unsigned);
    bool (*available)(unsigned);
    void (*close)(void);
    VkImage source;
    VkCommandBuffer rendering;
    VkImageLayout layout;
    uint32_t family;
    VkExtent3D extent;
    Submission submissions[MAX_SUBMISSIONS];
    VkQueue queue;
    unsigned head, count, occupied, peak, peak_frames, frames;
    unsigned deferred, immediate, waited, captured, skipped;
    bool ready, desktop;
} Capture;
static Capture media;
bool lab_finish_frame(bool wait);
static VkExtent3D screen_extent;
void lab_scanout(uint32_t width,uint32_t height)
{
    screen_extent=(VkExtent3D){width,height,1};
}
static const wchar_t *desktop_mode(void)
{
    const wchar_t *view=_wgetenv(L"EVQ_LAB_VIEW");
    return view ? view : _wgetenv(L"EVQ_LAB_DESKTOP_GATE");
}
static bool desktop_active(void)
{
    if (_wgetenv(L"EVQ_LAB_VIEW")) return true;
    const wchar_t *path=desktop_mode();
    if (!path || !*path) return false;
    DWORD attributes=GetFileAttributesW(path);
    return attributes!=INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static void media_stop(VkDevice dev)
{
    if (!dev || dev!=media.dev) return;
    if (media.submissions[0].fence) {
        if (media.count && !lab_finish_frame(true)) vkDeviceWaitIdle(dev);
        for (unsigned i=0;i<MAX_SUBMISSIONS;i++)
            if (media.submissions[i].fence) vkDestroyFence(dev,media.submissions[i].fence,NULL);
        fprintf(stderr,"VIEW fences submitted=%u ready=%u waited=%u peak=%u frames=%u peak_frames=%u skipped=%u\n",
                media.deferred,media.immediate,media.waited,media.peak,media.captured,
                media.peak_frames,media.skipped);
    }
    for (int i=0;i<4;i++) {
        if (media.slots[i].target) vkDestroyImage(dev,media.slots[i].target,NULL);
        if (media.slots[i].memory) vkFreeMemory(dev,media.slots[i].memory,NULL);
    }
    if (media.close) media.close();
    if (media.module) FreeLibrary(media.module);
    media=(Capture){0};
}
#define IMPORT_STEP(expr) do { VkResult status=(expr); if (status!=VK_SUCCESS) { \
    fprintf(stderr,"MEDIA import failed line=%d result=%d\n",__LINE__,status); return false; } } while(0)
static bool media_import(VkDevice dev,HANDLE handle,CaptureSlot *slot)
{
    const VkExternalMemoryHandleTypeFlagBits type=VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT;
    VkExternalMemoryImageCreateInfo ext={.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,.handleTypes=type};
    VkImageCreateInfo ci={.sType=VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,.pNext=&ext,
        .imageType=VK_IMAGE_TYPE_2D,.format=VK_FORMAT_B8G8R8A8_UNORM,.extent=media.extent,
        .mipLevels=1,.arrayLayers=1,.samples=VK_SAMPLE_COUNT_1_BIT,.tiling=VK_IMAGE_TILING_OPTIMAL,
        .usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT|VK_IMAGE_USAGE_SAMPLED_BIT};
    IMPORT_STEP(vkCreateImage(dev,&ci,NULL,&slot->target));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev,slot->target,&req);
    PFN_vkGetMemoryWin32HandlePropertiesKHR query=(PFN_vkGetMemoryWin32HandlePropertiesKHR)
        vkGetDeviceProcAddr(dev,"vkGetMemoryWin32HandlePropertiesKHR");
    VkMemoryWin32HandlePropertiesKHR hp={.sType=VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    if (!query) return false;
    IMPORT_STEP(query(dev,type,handle,&hp));
    uint32_t bits=req.memoryTypeBits & hp.memoryTypeBits;
    if (!bits) return false;
    VkMemoryDedicatedAllocateInfo dedicated={.sType=VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,.image=slot->target};
    VkImportMemoryWin32HandleInfoKHR imp={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
        .pNext=&dedicated,.handleType=type,.handle=handle};
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.pNext=&imp,
        .allocationSize=req.size,.memoryTypeIndex=__builtin_ctz(bits)};
    IMPORT_STEP(vkAllocateMemory(dev,&ai,NULL,&slot->memory));
    IMPORT_STEP(vkBindImageMemory(dev,slot->target,slot->memory,0));
    return true;
}
static bool media_start(VkPhysicalDevice gpu,VkDevice dev,uint32_t family,const wchar_t *path,bool desktop)
{
    if (media.dev || !dev || !path || !path[0] || path[1]!=L':' || (path[2]!=L'\\' && path[2]!=L'/')) return false;
    VkPhysicalDeviceIDProperties id={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,.pNext=&id};
    vkGetPhysicalDeviceProperties2(gpu,&props);
    if (!id.deviceLUIDValid || props.properties.vendorID!=0x1002 || props.properties.deviceID!=0x15bf) return false;
    LUID luid;
    memcpy(&luid,id.deviceLUID,sizeof luid);
    media.dev=dev;
    media.desktop=desktop;
    media.extent=desktop ? screen_extent : (VkExtent3D){256,256,1};
    media.family=family;
    media.module=LoadLibraryExW(path,NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!media.module) return false;
    bool (*open_fn)(LUID,HANDLE *,unsigned,unsigned)=(void *)GetProcAddress(media.module,"media_open_sized");
    media.frame=(void *)GetProcAddress(media.module,"media_frame");
    media.available=(void *)GetProcAddress(media.module,"media_slot_ready");
    media.close=(void *)GetProcAddress(media.module,"media_close");
    if (!open_fn || !media.frame || !media.close || !media.available) return false;
    HANDLE handles[4]={0};
    if (!open_fn(luid,handles,media.extent.width,media.extent.height)) return false;
    for (unsigned i=0;i<4;i++)
        if (!handles[i] || !media_import(dev,handles[i],&media.slots[i])) return false;
    if (desktop && _wgetenv(L"EVQ_LAB_VIEW")) {
        VkFenceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        for (unsigned i=0;i<MAX_SUBMISSIONS;i++)
            IMPORT_STEP(vkCreateFence(dev,&ci,NULL,&media.submissions[i].fence));
    }
    media.ready=true;
    fprintf(stderr,"MEDIA Vulkan imported D3D11 KMT family=%u source=%s ctx=%u size=%ux%u\n",
            family,desktop?"dwm":"window",current->id,media.extent.width,media.extent.height);
    return true;
}
#undef IMPORT_STEP
static LabObject *media_object(uintptr_t native,VkObjectType type)
{
    for (unsigned i=0;i<MAX_OBJECTS;i++)
        if (table[i].value.type==type && table[i].value.handle.u64==native) return &table[i];
    return NULL;
}
static void media_copy(VkCommandBuffer cmd,VkImage source,VkImageLayout layout)
{
    if (!media.ready || media.dev!=current->device || !source) return;
    CaptureSlot *slot=NULL;
    for (unsigned i=0;i<4;i++)
        if (!(media.occupied & (1u<<i)) && !media.slots[i].pending && media.available(i)) {
            slot=&media.slots[i];
            break;
        }
    if (!slot) { ++media.skipped; return; }
    const VkImageSubresourceRange range={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    VkImageMemoryBarrier b[2]={
        {.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.image=source,.subresourceRange=range,
         .oldLayout=layout,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         .srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT,.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT,
         .srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED,.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED},
        {.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,.image=slot->target,.subresourceRange=range,
         .oldLayout=slot->used?VK_IMAGE_LAYOUT_GENERAL:VK_IMAGE_LAYOUT_UNDEFINED,.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         .dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.srcQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL,.dstQueueFamilyIndex=media.family}};
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,NULL,0,NULL,2,b);
    VkImageSubresourceLayers layers={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    VkImageCopy copy={.srcSubresource=layers,.dstSubresource=layers,.extent=media.extent};
    vkCmdCopyImage(cmd,source,b[0].newLayout,slot->target,b[1].newLayout,1,&copy);
    b[0].oldLayout=b[0].newLayout;
    b[0].newLayout=layout;
    b[0].srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    b[0].dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    b[1].oldLayout=b[1].newLayout;
    b[1].newLayout=VK_IMAGE_LAYOUT_GENERAL;
    b[1].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    b[1].dstAccessMask=0;
    b[1].srcQueueFamilyIndex=media.family;
    b[1].dstQueueFamilyIndex=VK_QUEUE_FAMILY_EXTERNAL;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,NULL,0,NULL,2,b);
    slot->pending=cmd;
}
/* DWM's transfer can describe a small dirty rectangle. Only the source image
 * of the transfer is the desktop candidate. The encoder needs the full extent. */
static void media_desktop(VkCommandBuffer cmd,const VkCopyImageToBufferInfo2 *info)
{
    if (!current->compositor || !info->regionCount || !desktop_active()) return;
    LabObject *image=media_object((uintptr_t)info->srcImage,VK_OBJECT_TYPE_IMAGE);
    if (!image || !image->capture_image || image->owner!=current->device) return;
    if (image->capture_extent.width!=screen_extent.width ||
        image->capture_extent.height!=screen_extent.height) return;
    if (media.dev && (media.extent.width!=screen_extent.width || media.extent.height!=screen_extent.height)) {
        if (media.dev!=current->device || !_wgetenv(L"EVQ_LAB_VIEW")) return;
        CHECK(lab_finish_frame(true));
        for (unsigned i=0;i<4;i++)
            if (media.slots[i].pending || !media.available(i)) return;
        media_stop(current->device);
    }
    if (!media.dev) {
        static bool attempted;
        if (attempted && !_wgetenv(L"EVQ_LAB_VIEW")) return;
        static ULONGLONG retry;
        if (GetTickCount64()<retry) return;
        retry=GetTickCount64()+2000;
        attempted=true;
        LabObject *device=device_slot(current->device);
        if (!device->gpu || !media_start(device->gpu,current->device,device->family,_wgetenv(L"EVQ_LAB_MEDIA"),true)) {
            fprintf(stderr,"MEDIA start failed\n");
            media_stop(current->device);
            return;
        }
        retry=0;
    }
    if (!media.ready || !media.desktop || media.dev!=current->device) return;
    for (unsigned i=0;i<4;i++) if (media.slots[i].pending==cmd) return;
    const VkExtent3D dirty=info->pRegions[0].imageExtent;
    if (!_wgetenv(L"EVQ_LAB_VIEW")) fprintf(stderr,"DESKTOP ctx=%u source=%llu dirty=%ux%u regions=%u\n",current->id,
            (unsigned long long)image->id,dirty.width,dirty.height,info->regionCount);
    media_copy(cmd,info->srcImage,info->srcImageLayout);
}
static unsigned media_mask(VkCommandBuffer cmd)
{
    if (!media.ready || media.dev!=current->device || !cmd) return 0;
    unsigned mask=0;
    for (unsigned i=0;i<4;i++)
        if (media.slots[i].pending==cmd) mask|=1u<<i;
    return mask;
}
static void media_publish(unsigned mask)
{
    for (unsigned i=0;i<4;i++) {
        CaptureSlot *slot=&media.slots[i];
        if (!(mask & (1u<<i))) continue;
        slot->pending=NULL;
        slot->used=true;
        if (media.desktop && !desktop_active()) continue;
        if (!media.frame(i)) {
            fprintf(stderr,"MEDIA output stopped\n");
            media.ready=false;
            return;
        }
    }
}
static void media_submitted(VkCommandBuffer cmd)
{
    media_publish(media_mask(cmd));
}
/* Only the QEMU control thread mutates the FIFO. Retire in submit order even
 * if the driver reports younger fences first. Don't recycle a texture until
 * both its Vulkan fence and the subsequent D3D11 read are complete. */
static bool retire_oldest(bool wait)
{
    Submission *s=&media.submissions[media.head];
    VkResult result=vkGetFenceStatus(media.dev,s->fence);
    if (result==VK_NOT_READY) {
        if (!wait) return true;
        ++media.waited;
        result=vkWaitForFences(media.dev,1,&s->fence,VK_TRUE,5000000000ULL);
    } else if (result==VK_SUCCESS) ++media.immediate;
    if (result!=VK_SUCCESS) return false;
    if (s->mask) {
        if (media.ready) media_publish(s->mask);
        media.occupied&=~s->mask;
        --media.frames;
    }
    media.head=(media.head+1)%MAX_SUBMISSIONS;
    --media.count;
    return true;
}
bool lab_finish_frame(bool wait)
{
    while (media.count) {
        unsigned previous=media.count;
        if (!retire_oldest(wait)) return false;
        if (media.count==previous) break;
    }
    return true;
}
static Submission *media_reserve(VkQueue queue,unsigned mask)
{
    if (media.count && media.queue!=queue) CHECK(lab_finish_frame(true));
    CHECK(lab_finish_frame(false));
    if (media.count==MAX_SUBMISSIONS) CHECK(retire_oldest(true));
    CHECK(!(media.occupied & mask));
    media.queue=queue;
    Submission *s=&media.submissions[(media.head+media.count)%MAX_SUBMISSIONS];
    CHECK(vkResetFences(media.dev,1,&s->fence)==VK_SUCCESS);
    s->mask=mask;
    return s;
}
static void media_commit(const Submission *s)
{
    ++media.deferred;
    if (++media.count>media.peak) media.peak=media.count;
    if (s->mask) {
        ++media.captured;
        media.occupied|=s->mask;
        if (++media.frames>media.peak_frames) media.peak_frames=media.frames;
    }
}
