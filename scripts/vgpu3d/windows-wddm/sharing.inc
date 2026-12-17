/* Trusted lab only. Venus resource ids locate NT handles owned by the
 * renderer. The guest never supplies or receives a native host handle. */
#define WIN_MEM VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT
#define WIRE_MEM VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT
typedef struct {
    uint32_t owner, resource, type;
    uint64_t object, bytes, attached;
    HANDLE handle;
    bool retired;
} SharedAllocation;
static SharedAllocation shared[256];

static void close_export(SharedAllocation *s)
{
    if (s->handle) CloseHandle(s->handle);
    *s=(SharedAllocation){0};
}

static void expire_exports(Context *c,uint64_t object)
{
    for (unsigned i=0;i<256;i++) {
        SharedAllocation *s=&shared[i];
        if (!object) s->attached &= ~(UINT64_C(1)<<(c-contexts));
        if (s->retired && !s->attached) { close_export(s); continue; }
        if (s->owner!=c->id || (object && object!=s->object)) continue;
        if (!s->resource) close_export(s);
        else { s->owner=0; s->object=0; }
    }
}
static SharedAllocation *shared_resource(uint32_t id)
{
    for (unsigned i=0;i<256;i++)
        if (id && shared[i].resource==id) return &shared[i];
    return NULL;
}
bool lab_export_blob(uint32_t ctx,uint32_t id,uint64_t object,uint64_t bytes)
{
    if (!id || !ctx || !object || !bytes || shared_resource(id)) return false;
    for (unsigned i=0;i<256;i++) {
        SharedAllocation *s=&shared[i];
        if (s->owner==ctx && s->object==object && s->handle && !s->resource && bytes<=s->bytes) {
            s->resource=id;
            fprintf(stderr,"LAB ctx=%u shared export resource=%u bytes=%llu\n",ctx,id,(unsigned long long)bytes);
            return true;
        }
    }
    return false;
}
bool lab_share_attach(uint32_t ctx,uint32_t id,bool attach)
{
    SharedAllocation *s=shared_resource(id);
    Context *c=find_ctx(ctx);
    if (!s || !ctx || !c) return false;
    uint64_t bit=UINT64_C(1)<<(c-contexts);
    if (attach && s->retired) return false;
    if (attach) s->attached|=bit;
    else s->attached&=~bit;
    if (s->retired && !s->attached) close_export(s);
    fprintf(stderr,"LAB ctx=%u shared resource=%u attached=%d\n",ctx,id,attach);
    return true;
}
bool lab_share_drop(uint32_t id)
{
    SharedAllocation *s=shared_resource(id);
    if (!s) return false;
    if (s->attached) s->retired=true;
    else close_export(s);
    return true;
}
static SharedAllocation *import_source(uint32_t id)
{
    SharedAllocation *s=shared_resource(id);
    CHECK(s && !s->retired && (s->attached & (UINT64_C(1)<<(current-contexts))));
    return s;
}
static void remove_next(VkBaseOutStructure *base,VkStructureType type)
{
    while (base->pNext) {
        if (base->pNext->sType==type) base->pNext=base->pNext->pNext;
        else base=base->pNext;
    }
}
static void *lookup_next(const void *base,VkStructureType type)
{
    for (const VkBaseInStructure *p=base;p;p=p->pNext)
        if (p->sType==type) return (void *)p;
    return NULL;
}
/* Both ends are the same AMD ICD. The guest's single modifier is an
 * internal interchange convention. Use identical optimal images on Win32. */
static void convert_image(VkImageCreateInfo *info)
{
    VkExternalMemoryImageCreateInfo *ext=lookup_next(info,VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
    if (!ext) return;
    CHECK(current->sharing && ext->handleTypes==WIRE_MEM);
    ext->handleTypes=WIN_MEM;
    if (info->tiling==VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
        VkImageDrmFormatModifierListCreateInfoEXT *list=lookup_next(info,VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT);
        CHECK(list && list->drmFormatModifierCount==1 && !list->pDrmFormatModifiers[0]);
        remove_next((void *)info,list->sType);
        info->tiling=VK_IMAGE_TILING_OPTIMAL;
    }
}
HANDLER(GetPhysicalDeviceImageFormatProperties2)
{
    UNWRAP(GetPhysicalDeviceImageFormatProperties2);
    VkPhysicalDeviceImageFormatInfo2 info=*a->pImageFormatInfo;
    VkPhysicalDeviceExternalImageFormatInfo *ext=lookup_next(&info,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO);
    if (!ext || ext->handleType!=WIRE_MEM) {
        a->ret=vkGetPhysicalDeviceImageFormatProperties2(a->physicalDevice,&info,a->pImageFormatProperties);
        return;
    }
    CHECK(current->sharing);
    ext->handleType=WIN_MEM;
    if (info.tiling==VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT) {
        VkPhysicalDeviceImageDrmFormatModifierInfoEXT *mod=lookup_next(&info,VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT);
        CHECK(mod && !mod->drmFormatModifier);
        remove_next((void *)&info,mod->sType);
        info.tiling=VK_IMAGE_TILING_OPTIMAL;
    }
    a->ret=vkGetPhysicalDeviceImageFormatProperties2(a->physicalDevice,&info,a->pImageFormatProperties);
    VkExternalImageFormatProperties *out=lookup_next(a->pImageFormatProperties,VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES);
    if (a->ret==VK_SUCCESS && out) {
        VkExternalMemoryProperties *p=&out->externalMemoryProperties;
        p->compatibleHandleTypes=p->compatibleHandleTypes&WIN_MEM?WIRE_MEM:0;
        p->exportFromImportedHandleTypes=p->exportFromImportedHandleTypes&WIN_MEM?WIRE_MEM:0;
    }
}
HANDLER(GetDeviceImageMemoryRequirements)
{
    UNWRAP(GetDeviceImageMemoryRequirements);
    convert_image((void *)a->pInfo->pCreateInfo);
    vkGetDeviceImageMemoryRequirements(a->device,a->pInfo,a->pMemoryRequirements);
}
HANDLER(CreateImage)
{
    UNWRAP(CreateImage);
    CHECK(a->pCreateInfo && a->pImage);
    VkImageCreateInfo info=*a->pCreateInfo;
    convert_image(&info);
    VkImage img=NULL;
    a->ret=vkCreateImage(a->device,&info,NULL,&img);
    if (a->ret==VK_SUCCESS) {
        bind_object((uintptr_t)*a->pImage,VK_OBJECT_TYPE_IMAGE,(uintptr_t)img);
        const bool desktop=current->compositor && desktop_mode() &&
            info.extent.width>=640 && info.extent.height>=480 &&
            info.extent.width<=3840 && info.extent.height<=2160 &&
            !lookup_next(&info,VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO);
        const bool window=media.ready && !media.desktop && a->device==media.dev &&
            info.extent.width==256 && info.extent.height==256;
        if ((window || desktop) && info.format==VK_FORMAT_B8G8R8A8_UNORM && info.extent.depth==1 &&
            info.samples==VK_SAMPLE_COUNT_1_BIT && info.arrayLayers==1 && info.mipLevels==1 &&
            (info.usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
            LabObject *candidate=media_object((uintptr_t)img,VK_OBJECT_TYPE_IMAGE);
            candidate->capture_image=img;
            candidate->capture_extent=info.extent;
        }
    }
}
HANDLER(GetMemoryResourcePropertiesMESA)
{
    UNWRAP(GetMemoryResourcePropertiesMESA);
    SharedAllocation *s=import_source(a->resourceId);
    CHECK(a->pMemoryResourceProperties);
    a->pMemoryResourceProperties->memoryTypeBits=1u<<s->type;
    VkMemoryResourceAllocationSizePropertiesMESA *size=lookup_next(a->pMemoryResourceProperties,
        VK_STRUCTURE_TYPE_MEMORY_RESOURCE_ALLOCATION_SIZE_PROPERTIES_MESA);
    if (size) size->allocationSize=s->bytes;
    a->ret=VK_SUCCESS;
}
static bool shared_memory(struct vn_command_vkAllocateMemory *a,VkMemoryAllocateInfo info,uint64_t id)
{
    VkExportMemoryAllocateInfo *exp=lookup_next(&info,VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO);
    VkImportMemoryResourceInfoMESA *imp=lookup_next(&info,VK_STRUCTURE_TYPE_IMPORT_MEMORY_RESOURCE_INFO_MESA);
    if (!exp && !imp) return false;
    CHECK(current->sharing);
    VkDeviceMemory mem=NULL;
    VkImportMemoryWin32HandleInfoKHR win={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
                                         .handleType=WIN_MEM};
    if (imp) {
        SharedAllocation *s=import_source(imp->resourceId);
        CHECK(s->bytes==info.allocationSize && s->type==info.memoryTypeIndex);
        remove_next((void *)&info,imp->sType);
        if (exp) remove_next((void *)&info,exp->sType);
        win.handle=s->handle;
        win.pNext=info.pNext;
        info.pNext=&win;
        fprintf(stderr,"LAB ctx=%u shared import resource=%u\n",current->id,imp->resourceId);
    } else {
        CHECK(exp->handleTypes==WIRE_MEM);
        exp->handleTypes=WIN_MEM;
    }
    a->ret=vkAllocateMemory(a->device,&info,NULL,&mem);
    if (a->ret!=VK_SUCCESS) {
        fprintf(stderr,"LAB ctx=%u shared allocation failed=%d\n",current->id,a->ret);
        return true;
    }
    bind_object(id,VK_OBJECT_TYPE_DEVICE_MEMORY,(uintptr_t)mem);
    if (!imp) {
        PFN_vkGetMemoryWin32HandleKHR get=(PFN_vkGetMemoryWin32HandleKHR)
            vkGetDeviceProcAddr(a->device,"vkGetMemoryWin32HandleKHR");
        unsigned i=0;
        while (i<256 && shared[i].handle) i++;
        CHECK(i<256 && get);
        VkMemoryGetWin32HandleInfoKHR req={.sType=VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR,
                                         .memory=mem,.handleType=WIN_MEM};
        HANDLE h=NULL;
        CHECK(get(a->device,&req,&h)==VK_SUCCESS && h);
        shared[i]=(SharedAllocation){current->id,0,info.memoryTypeIndex,id,info.allocationSize,0,h,false};
        fprintf(stderr,"LAB ctx=%u shared reserved bytes=%llu type=%u\n",current->id,
                (unsigned long long)info.allocationSize,info.memoryTypeIndex);
    }
    return true;
}
