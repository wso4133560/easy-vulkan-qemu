/* Trusted Windows test overlay only. Run all decoding on the QEMU control thread. */
#define EVQ_WDDM 1
#define EVQ_VM 1
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include "venus_hw.h"
static jmp_buf abort_decode;
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"LAB reject %s:%d %s\n",__FILE__,__LINE__,#x); \
    longjmp(abort_decode, 1); } } while (0)
#include "vn_protocol_renderer.h"
#include <windows.h>
#undef CreateEvent
#undef CreateSemaphore
#include <vulkan/vulkan_win32.h>

extern void *lab_pointer(uint32_t ctx, uint32_t id, uint64_t offset, uint64_t bytes);
extern void *lab_reserve(uint32_t ctx,uint64_t memory,uint64_t bytes);
extern void lab_release(uint32_t ctx,uint64_t memory);
enum { MAX_CTX = 64, MAX_RINGS = 64, MAX_RING_SIZE = 1 << 20 };
typedef struct {
    uint64_t id, seqno, waiting;
    uint32_t resource, reply_id, pos, size, extra_size;
    uint32_t *head, *tail, *status, *extra;
    uint8_t *bytes;
    struct vkr_cs_encoder enc;
} Ring;
typedef struct {
    uint32_t id;
    LabObject handles[MAX_OBJECTS];
    Ring rings[MAX_RINGS];
    VkInstance instance;
    VkDevice device;
    VkQueue first_queue;
    uint32_t mapped_types;
    bool sync_client;
    bool dx;
    bool sharing;
    bool compositor;
    bool failed;
    bool probe;
    uint32_t submits;
} Context;
static Context contexts[MAX_CTX], *current;
static LabObject *device_slot(VkDevice dev)
{
    for (unsigned i=0;i<MAX_OBJECTS;i++)
        if (table[i].value.type==VK_OBJECT_TYPE_DEVICE && table[i].owner==dev)
            return &table[i];
    CHECK(false);
    return NULL;
}
static void select_device(VkDevice dev)
{
    object_device=dev;
    if (current->device!=dev) {
        current->device=dev;
        current->first_queue=device_slot(dev)->queue;
    }
}
static Ring *ring;
static struct vkr_cs_decoder data_dec, ctrl_dec;
static struct vn_dispatch_context work, control;
static uint32_t logged;
static uint32_t last_op;

void lab_capset(struct virgl_renderer_capset_venus *c)
{
    *c = (struct virgl_renderer_capset_venus){
        .wire_format_version = vn_info_wire_format_version(), .vk_xml_version = vn_info_vk_xml_version(),
        .vk_ext_command_serialization_spec_version = 1, .vk_mesa_venus_protocol_spec_version = 3,
        .supports_blob_id_0 = 1, .allow_vk_wait_syncs = 1
    };
    _Static_assert(sizeof(c->vk_extension_mask1)/4 > VN_INFO_EXTENSION_MAX_NUMBER/32, "extension mask");
    vn_info_extension_mask_init(c->vk_extension_mask1);
    c->vk_extension_mask1[0] |= 1;
}
static Context *find_ctx(uint32_t id)
{
    for (size_t i = 0; i < MAX_CTX; i++) if (contexts[i].id == id) return &contexts[i];
    return NULL;
}
static void expire_exports(Context *c,uint64_t object);
#include "media.inc"
static void reset_exports(void);
bool lab_context(uint32_t id, bool create)
{
    if (!id) return false;
    Context *c = find_ctx(id);
    if (create) {
        if (c || !(c = find_ctx(0))) return false;
        c->id = id;
    } else if (c) {
        if (c->probe || c->submits)
            fprintf(stderr,"LAB ctx=%u completed_submits=%u failed=%d\n",id,c->submits,c->failed);
        for (unsigned i=0;i<MAX_OBJECTS;i++) {
            if (c->handles[i].value.type!=VK_OBJECT_TYPE_DEVICE) continue;
            VkDevice dev=c->handles[i].owner;
            vkDeviceWaitIdle(dev);
            media_stop(dev);
            vkDestroyDevice(dev,NULL);
        }
        if (c->instance) vkDestroyInstance(c->instance,NULL);
        expire_exports(c,0);
        lab_release(c->id,0);
        memset(c,0,sizeof(*c));
    }
    return true;
}
void lab_reset_all(void)
{
    for (unsigned i=0; i<MAX_CTX; i++) if (contexts[i].id) lab_context(contexts[i].id,false);
    logged = 0;
    reset_exports();
}
void lab_forget(uint32_t id)
{
    for (unsigned i=0; i<MAX_CTX; i++) {
        if (!contexts[i].id) continue;
        for (unsigned j=0; j<MAX_RINGS; j++) {
            Ring *r = &contexts[i].rings[j];
            if (r->resource == id) memset(r,0,sizeof(*r));
            if (r->reply_id == id) { r->reply_id=0; r->enc.out=(struct writer){0}; }
        }
    }
}

#define HANDLER(name) static void on_##name(struct vn_dispatch_context *ctx, struct vn_command_vk##name *a)
#define UNWRAP(name) vn_replace_vk##name##_args_handle(a)
#define DO(name, ...) HANDLER(name) { UNWRAP(name); vk##name(__VA_ARGS__); }
#define RESULT(name, ...) HANDLER(name) { UNWRAP(name); a->ret = vk##name(__VA_ARGS__); }
#define ON(name) .dispatch_vk##name = on_##name
#include "sharing.inc"
static void reset_exports(void)
{
    for (unsigned i=0;i<256;i++) close_export(shared+i);
}

RESULT(EnumerateInstanceVersion,a->pApiVersion)
HANDLER(CreateInstance)
{
    CHECK(!current->instance && a->pCreateInfo && a->pInstance);
    UNWRAP(CreateInstance);
    const VkApplicationInfo *app=a->pCreateInfo->pApplicationInfo;
    const char *name=app && app->pApplicationName ? app->pApplicationName : "";
    current->compositor=(!_stricmp(name,"dwm.exe") || !_stricmp(name,"dwm")) && getenv("EVQ_LAB_DWM");
    current->sharing=!strcmp(name,"scene.exe") || !strcmp(name,"scene") || current->compositor;
    if (getenv("EVQ_LAB_DWM")) fprintf(stderr,"APP ctx=%u name=%.80s\n",current->id,name);
    current->dx=!strcmp(name,"d3d.exe") || !strcmp(name,"d3d") || current->sharing;
    /* Desktop composition requires explicit opt-in for the isolated VM. */
    current->sync_client=!strcmp(name,"evq-sync2") || !strcmp(name,"d3d.exe") ||
        !strcmp(name,"d3d") || !strcmp(name,"Ubuntu gfxstream compute and readback");
    current->sync_client|=current->sharing;
    if (current->sync_client)
        fprintf(stderr,"LAB ctx=%u app=%.80s\n",current->id,name);
    if (app && app->pApplicationName && strstr(app->pApplicationName,"compute and readback")) {
        current->probe=true;
        fprintf(stderr,"LAB ctx=%u probe=vk-readback\n", current->id);
    }
    a->ret = vkCreateInstance(a->pCreateInfo,NULL,&current->instance);
    if (a->ret == VK_SUCCESS)
        bind_object((uintptr_t)*a->pInstance,VK_OBJECT_TYPE_INSTANCE,(uintptr_t)current->instance);
}
HANDLER(DestroyInstance)
{
    UNWRAP(DestroyInstance);
    CHECK(!current->device && a->instance == current->instance);
    vkDestroyInstance(a->instance,NULL);
    current->instance = NULL;
    memset(table,0,sizeof(current->handles));
}
HANDLER(EnumeratePhysicalDevices)
{
    UNWRAP(EnumeratePhysicalDevices);
    VkPhysicalDevice native[32];
    CHECK(a->pPhysicalDeviceCount && *a->pPhysicalDeviceCount <= 32);
    a->ret = vkEnumeratePhysicalDevices(a->instance,a->pPhysicalDeviceCount,
                                        a->pPhysicalDevices ? native : NULL);
    if (a->pPhysicalDevices && a->ret == VK_SUCCESS)
        for (unsigned i=0; i<*a->pPhysicalDeviceCount; ++i)
            bind_object((uintptr_t)a->pPhysicalDevices[i],VK_OBJECT_TYPE_PHYSICAL_DEVICE,(uintptr_t)native[i]);
}
HANDLER(EnumeratePhysicalDeviceGroups)
{
    UNWRAP(EnumeratePhysicalDeviceGroups);
    VkPhysicalDeviceGroupProperties *groups = a->pPhysicalDeviceGroupProperties;
    a->ret = vkEnumeratePhysicalDeviceGroups(a->instance,a->pPhysicalDeviceGroupCount,groups);
    if (groups && a->ret == VK_SUCCESS)
        for (unsigned i=0; i<*a->pPhysicalDeviceGroupCount; ++i) {
            for (unsigned j=0; j<groups[i].physicalDeviceCount; ++j)
                groups[i].physicalDevices[j] = (VkPhysicalDevice)wire_handle(
                    (uintptr_t)groups[i].physicalDevices[j],VK_OBJECT_TYPE_PHYSICAL_DEVICE);
            for (unsigned j=groups[i].physicalDeviceCount; j<VK_MAX_DEVICE_GROUP_SIZE; ++j)
                groups[i].physicalDevices[j] = NULL;
        }
}
HANDLER(GetPhysicalDeviceProperties)
{
    UNWRAP(GetPhysicalDeviceProperties);
    vkGetPhysicalDeviceProperties(a->physicalDevice,a->pProperties);
    fprintf(stderr,"LAB ctx=%u device=%s\n",current->id,a->pProperties->deviceName);
}
HANDLER(EnumerateDeviceExtensionProperties)
{
    UNWRAP(EnumerateDeviceExtensionProperties);
    CHECK(a->pPropertyCount && !a->pLayerName);
    VkExtensionProperties props[512];
    uint32_t n=512, out=0;
    a->ret=vkEnumerateDeviceExtensionProperties(a->physicalDevice,NULL,&n,props);
    if (a->ret!=VK_SUCCESS) return;
    if (current->sharing && n<=509) {
        bool win=false;
        for (unsigned i=0;i<n;i++)
            if (!strcmp(props[i].extensionName,"VK_KHR_external_memory_win32")) win=true;
        if (win) {
            props[n++]=(VkExtensionProperties){"VK_EXT_external_memory_dma_buf",1};
            props[n++]=(VkExtensionProperties){"VK_EXT_image_drm_format_modifier",2};
        }
    }
    if (current->sync_client && n<512) {
        VkPhysicalDeviceSynchronization2Features sync={
            .sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        VkPhysicalDeviceFeatures2 feats={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,.pNext=&sync};
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(a->physicalDevice,&p);
        if (p.apiVersion>=VK_API_VERSION_1_3) vkGetPhysicalDeviceFeatures2(a->physicalDevice,&feats);
        if (sync.synchronization2) {
            props[n++]=(VkExtensionProperties){"VK_KHR_external_semaphore_fd",1};
        }
    }
    for (unsigned i=0; i<n; ++i) {
        /* Neptune gates Venus BO mapping on the FD transport. Only expose
         * this lab translation when the Windows driver supports host RAM. */
        if (!strcmp(props[i].extensionName,VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) {
            strcpy(props[i].extensionName,"VK_KHR_external_memory_fd");
            props[i].specVersion=1;
        }
        int index=vn_info_extension_index(props[i].extensionName);
        if (index<0) continue;
        uint32_t limit=vn_info_extension_get(index)->spec_version;
        if (!limit) continue;
        if (a->pProperties) {
            if (out>=*a->pPropertyCount) { a->ret=VK_INCOMPLETE; break; }
            if (props[i].specVersion>limit) props[i].specVersion=limit;
            a->pProperties[out]=props[i];
        }
        out++;
    }
    *a->pPropertyCount=out;
    fprintf(stderr,"LAB ctx=%u extensions=%u/%u ret=%d\n",current->id,out,n,a->ret);
}
DO(GetPhysicalDeviceFeatures2,a->physicalDevice,a->pFeatures)
HANDLER(GetPhysicalDeviceProperties2)
{
    UNWRAP(GetPhysicalDeviceProperties2);
    vkGetPhysicalDeviceProperties2(a->physicalDevice,a->pProperties);
    if (a->pProperties->properties.apiVersion>VK_API_VERSION_1_3)
        a->pProperties->properties.apiVersion=VK_API_VERSION_1_3;
}
DO(GetPhysicalDeviceMemoryProperties2,a->physicalDevice,a->pMemoryProperties)
DO(GetPhysicalDeviceQueueFamilyProperties2,a->physicalDevice,a->pQueueFamilyPropertyCount,a->pQueueFamilyProperties)
DO(GetPhysicalDeviceFormatProperties2,a->physicalDevice,a->format,a->pFormatProperties)
DO(GetPhysicalDeviceExternalFenceProperties,a->physicalDevice,a->pExternalFenceInfo,a->pExternalFenceProperties)
DO(GetPhysicalDeviceExternalBufferProperties,a->physicalDevice,a->pExternalBufferInfo,a->pExternalBufferProperties)
HANDLER(GetPhysicalDeviceExternalSemaphoreProperties)
{
    UNWRAP(GetPhysicalDeviceExternalSemaphoreProperties);
    VkExternalSemaphoreProperties *p=a->pExternalSemaphoreProperties;
    CHECK(p && a->pExternalSemaphoreInfo);
    if (current->sync_client && a->pExternalSemaphoreInfo->handleType==VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT) {
        CHECK(!a->pExternalSemaphoreInfo->pNext);
        p->exportFromImportedHandleTypes=0;
        p->compatibleHandleTypes=VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        p->externalSemaphoreFeatures=VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        return;
    }
    vkGetPhysicalDeviceExternalSemaphoreProperties(a->physicalDevice,a->pExternalSemaphoreInfo,p);
}
HANDLER(CreateDevice)
{
    UNWRAP(CreateDevice);
    CHECK(a->pCreateInfo && a->pDevice);
    unsigned devices=0;
    for (unsigned i=0;i<MAX_OBJECTS;i++) devices+=table[i].value.type==VK_OBJECT_TYPE_DEVICE;
    CHECK(devices<8);
    VkDeviceCreateInfo info=*a->pCreateInfo;
    const char *names[256];
    CHECK(info.enabledExtensionCount < 255);
    uint32_t n=0;
    for (unsigned i=0; i<info.enabledExtensionCount; ++i) {
        const char *name=info.ppEnabledExtensionNames[i];
        if (strcmp(name,"VK_KHR_external_memory_fd") && strcmp(name,"VK_KHR_external_semaphore_fd") &&
            strcmp(name,"VK_EXT_external_memory_dma_buf") && strcmp(name,"VK_EXT_image_drm_format_modifier"))
            names[n++]=name;
    }
    names[n++]=VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    if (current->sharing) names[n++]="VK_KHR_external_memory_win32";
    info.ppEnabledExtensionNames=names;
    info.enabledExtensionCount=n;
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(a->physicalDevice,&memory);
    current->mapped_types=0;
    const VkMemoryPropertyFlags flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    for (unsigned i=0;i<memory.memoryTypeCount;i++)
        if ((memory.memoryTypes[i].propertyFlags & flags)==flags) current->mapped_types|=1u<<i;
    VkDevice dev=NULL;
    a->ret=vkCreateDevice(a->physicalDevice,&info,NULL,&dev);
    fprintf(stderr,"LAB ctx=%u vkCreateDevice result=%d\n",current->id,a->ret);
    if (a->ret==VK_SUCCESS) {
        bind_object((uintptr_t)*a->pDevice,VK_OBJECT_TYPE_DEVICE,(uintptr_t)dev);
        select_device(dev);
        if (info.queueCreateInfoCount) {
            device_slot(dev)->gpu=a->physicalDevice;
            device_slot(dev)->family=info.pQueueCreateInfos[0].queueFamilyIndex;
        }
        static bool captured;
        if (!captured && current->sharing && !current->compositor && !desktop_mode() && _wgetenv(L"EVQ_LAB_MEDIA") && !media.dev &&
            info.queueCreateInfoCount && !media_start(a->physicalDevice,dev,device_slot(dev)->family,_wgetenv(L"EVQ_LAB_MEDIA"),false)) {
            fprintf(stderr,"MEDIA start failed\n");
            media_stop(dev);
        }
        if (media.ready) captured=true;
    }
}
HANDLER(GetDeviceQueue2)
{
    UNWRAP(GetDeviceQueue2);
    VkDeviceQueueInfo2 info=*a->pQueueInfo;
    VkQueue queue=NULL;
    info.pNext=NULL; /* the Venus timeline belongs to the transport */
    vkGetDeviceQueue2(a->device,&info,&queue);
    if (!current->first_queue) current->first_queue=device_slot(a->device)->queue=queue;
    bind_object((uintptr_t)*a->pQueue,VK_OBJECT_TYPE_QUEUE,(uintptr_t)queue);
}
HANDLER(DestroyDevice)
{
    UNWRAP(DestroyDevice);
    CHECK(current->device && a->device==current->device);
    vkDeviceWaitIdle(current->device);
    media_stop(current->device);
    vkDestroyDevice(current->device,NULL);
    current->device=NULL;
    current->first_queue=NULL;
    for (unsigned i=0;i<MAX_OBJECTS;++i) {
        if (table[i].owner==a->device) {
            if (table[i].value.type==VK_OBJECT_TYPE_DEVICE_MEMORY) {
                expire_exports(current,table[i].id);
                lab_release(current->id,table[i].id);
            }
            memset(&table[i],0,sizeof(table[i]));
        } else if (table[i].value.type==VK_OBJECT_TYPE_DEVICE) select_device(table[i].owner);
    }
}

#include "buffers.inc"
#include "sync.inc"
#include "compute.inc"
#include "graphics.inc"
#include "draw.inc"
static Ring *find_ring(uint64_t id)
{
    for (unsigned i=0; i<MAX_RINGS; i++) if (current->rings[i].id==id) return &current->rings[i];
    return NULL;
}
static void *section(const VkRingCreateInfoMESA *c,size_t offset,size_t length)
{
    CHECK(offset <= c->size && length <= c->size-offset && !(offset%4));
    void *p = lab_pointer(current->id,c->resourceId,c->offset+offset,length);
    CHECK(p);
    return p;
}
HANDLER(CreateRingMESA)
{
    const VkRingCreateInfoMESA *c = a->pCreateInfo;
    CHECK(c && a->ring && !find_ring(a->ring) && c->bufferSize && c->bufferSize<=MAX_RING_SIZE &&
          !(c->bufferSize & (c->bufferSize-1)) && c->size<=MAX_RING_SIZE*2 && c->offset<=MAX_RING_SIZE*2);
    Ring *r = find_ring(0);
    CHECK(r);
    r->head=section(c,c->headOffset,4);
    r->tail=section(c,c->tailOffset,4);
    r->status=section(c,c->statusOffset,4);
    r->bytes=section(c,c->bufferOffset,c->bufferSize);
    r->extra=section(c,c->extraOffset,c->extraSize);
    r->size=c->bufferSize;
    r->extra_size=c->extraSize;
    r->resource=c->resourceId;
    r->id=a->ring;
    __atomic_store_n(r->status,5,__ATOMIC_SEQ_CST);
}
HANDLER(DestroyRingMESA)
{
    Ring *r=find_ring(a->ring);
    if (r) memset(r,0,sizeof(*r));
}
HANDLER(SetReplyCommandStreamMESA)
{
    const VkCommandStreamDescriptionMESA *s=a->pStream;
    CHECK(ring && s);
    void *base=lab_pointer(current->id,s->resourceId,s->offset,s->size);
    CHECK(base);
    ring->reply_id=s->resourceId;
    ring->enc.out=(struct writer){base,s->size,0};
}
HANDLER(SeekReplyCommandStreamMESA)
{
    CHECK(ring && ring->reply_id && a->position<=ring->enc.out.capacity);
    ring->enc.out.used=a->position;
}
HANDLER(WriteRingExtraMESA)
{
    Ring *r=find_ring(a->ring);
    CHECK(r && !(a->offset%4) && r->extra_size>=4 && a->offset<=r->extra_size-4);
    __atomic_store_n(&r->extra[a->offset/4],a->value,__ATOMIC_RELEASE);
}
HANDLER(SubmitVirtqueueSeqnoMESA)
{
    Ring *r=find_ring(a->ring);
    CHECK(r);
    r->seqno=a->seqno;
}
HANDLER(WaitVirtqueueSeqnoMESA)
{
    CHECK(ring && ctx==&work);
    /* The timer may observe the guest ring before the corresponding control
     * packet arrives. Consume the wait, but leave its successors in the ring. */
    if (ring->seqno<a->seqno) ring->waiting=a->seqno;
}

/* Recording commands and reading progress don't require the previous display
 * copy to be finished. Resource lifetime operations and unknown commands
 * remain barriers. QueueSubmit2 checks device, queue and guest fence itself. */
static bool can_overlap(uint32_t op)
{
    switch (op) {
    case VK_COMMAND_TYPE_vkNotifyRingMESA_EXT:
    case VK_COMMAND_TYPE_vkSetReplyCommandStreamMESA_EXT:
    case VK_COMMAND_TYPE_vkSeekReplyCommandStreamMESA_EXT:
    case VK_COMMAND_TYPE_vkExecuteCommandStreamsMESA_EXT:
    case VK_COMMAND_TYPE_vkGetSemaphoreCounterValue_EXT:
    case VK_COMMAND_TYPE_vkWaitSemaphores_EXT:
    case VK_COMMAND_TYPE_vkQueueSubmit2_EXT:
    case VK_COMMAND_TYPE_vkAllocateCommandBuffers_EXT:
    case VK_COMMAND_TYPE_vkEndCommandBuffer_EXT:
        return true;
    default: {
        const char *name=vn_dispatch_command_name(op);
        return name && !strncmp(name,"vkCmd",5);
    }
    }
}
static void decode(struct vn_dispatch_context *d,struct vkr_cs_decoder *dec,const void *data,size_t n)
{
    dec->in=(struct reader){data,n};
    dec->offset=0;
    while (dec->in.left) {
        uint32_t op,flags;
        CHECK(dec->in.left>=8);
        memcpy(&op,dec->in.cur,4);
        memcpy(&flags,dec->in.cur+4,4);
        CHECK(op<sizeof(vn_dispatch_table)/sizeof(*vn_dispatch_table) && flags<=1);
        if (logged++<220 || (current->compositor && (op==107 || op==206) && current->submits<60) ||
            (current->sync_client && !current->compositor && ((current->dx && !media.submissions[0].fence) || current->submits<4)) || (!current->sync_client && op!=178 && op!=190 && op!=189 && op!=188 &&
                op!=143 && op!=137 && op!=147 && op!=148 && op!=151 && op!=152 && op>14))
            fprintf(stderr,"LAB ctx=%u %s op=%u %s\n",current->id,
            d==&work?"ring":"ctrl",op,vn_dispatch_command_name(op));
        last_op=op;
        /* An indirect stream inherits the active ring's reply encoder.
         * Control packets and unrelated encoders must never write to it. */
        CHECK(!flags || (d!=&control && ring && ring->reply_id &&
                         d->encoder==(struct vn_cs_encoder *)&ring->enc));
        object_device=NULL;
        if (media.count && (!current->compositor || !can_overlap(op)))
            CHECK(lab_finish_frame(true));
        vn_dispatch_command(d);
        if (d==&work && ring && ring->waiting) return;
    }
}
HANDLER(ExecuteCommandStreamsMESA)
{
    static struct vkr_cs_decoder indirect;
    static uint8_t copy[MAX_RING_SIZE];
    CHECK(ctx==&work && a->streamCount && a->streamCount<=64 && a->pStreams &&
          !a->flags && !a->dependencyCount && !a->pReplyPositions);
    struct vn_dispatch_context nested=work;
    nested.decoder=(struct vn_cs_decoder *)&indirect;
    for (unsigned i=0;i<a->streamCount;i++) {
        const VkCommandStreamDescriptionMESA *s=a->pStreams+i;
        CHECK(s->size && s->size<=sizeof(copy) && !(s->size%4));
        void *p=lab_pointer(current->id,s->resourceId,s->offset,s->size);
        CHECK(p);
        memcpy(copy,p,s->size);
        decode(&nested,&indirect,copy,s->size);
    }
}
static void drain(Ring *r)
{
    static uint8_t copy[MAX_RING_SIZE];
    ring=r;
    CHECK(r && r->id);
    if (r->waiting>r->seqno) { ring=NULL; return; }
    r->waiting=0;
    uint32_t tail=__atomic_load_n(r->tail,__ATOMIC_ACQUIRE);
    uint32_t size=tail-r->pos,offset=r->pos%r->size;
    CHECK(size<=r->size && !(size&3));
    uint32_t first=size<r->size-offset?size:r->size-offset;
    memcpy(copy,r->bytes+offset,first);
    memcpy(copy+first,r->bytes,size-first);
    work.encoder=(struct vn_cs_encoder *)&r->enc;
    decode(&work,&data_dec,copy,size);
    r->pos=tail-(uint32_t)data_dec.in.left;
    __atomic_store_n(r->head,r->pos,__ATOMIC_RELEASE);
    __atomic_store_n(r->status,5,__ATOMIC_SEQ_CST);
    ring=NULL;
}
HANDLER(NotifyRingMESA) { drain(find_ring(a->ring)); }
HANDLER(WaitRingSeqnoMESA)
{
    Ring *r=find_ring(a->ring);
    drain(r);
    CHECK((int32_t)(r->pos-(uint32_t)a->seqno)>=0);
}
static struct vn_dispatch_context work = {
    .decoder=(struct vn_cs_decoder *)&data_dec,
    ON(SetReplyCommandStreamMESA),ON(SeekReplyCommandStreamMESA),ON(WaitVirtqueueSeqnoMESA),ON(ExecuteCommandStreamsMESA),
    ON(EnumerateInstanceVersion),ON(CreateInstance),ON(DestroyInstance),
    ON(EnumeratePhysicalDevices),ON(EnumeratePhysicalDeviceGroups),ON(GetPhysicalDeviceProperties),
    ON(EnumerateDeviceExtensionProperties),ON(GetPhysicalDeviceFeatures2),ON(GetPhysicalDeviceProperties2),
    ON(GetPhysicalDeviceMemoryProperties2),ON(GetPhysicalDeviceQueueFamilyProperties2),
    ON(GetPhysicalDeviceFormatProperties2),ON(GetPhysicalDeviceImageFormatProperties2),
    ON(GetPhysicalDeviceExternalFenceProperties),ON(GetPhysicalDeviceExternalSemaphoreProperties),
    ON(GetPhysicalDeviceExternalBufferProperties),ON(CreateDevice),ON(DestroyDevice),ON(GetDeviceQueue2),
    BUFFER_HANDLERS,COMPUTE_HANDLERS,SYNC_HANDLERS,GRAPHICS_HANDLERS,DRAW_HANDLERS,ON(GetMemoryResourcePropertiesMESA)
};
static struct vn_dispatch_context control = {
    .decoder=(struct vn_cs_decoder *)&ctrl_dec,ON(CreateRingMESA),ON(NotifyRingMESA),
    ON(DestroyRingMESA),ON(WriteRingExtraMESA),ON(SubmitVirtqueueSeqnoMESA),ON(WaitRingSeqnoMESA)
};
bool lab_submit(uint32_t ctx,const void *data,size_t n)
{
    current=find_ctx(ctx);
    if (!ctx || !current || current->failed) return false;
    table=current->handles;
    ring=NULL;
    if (setjmp(abort_decode)) {
        fprintf(stderr,"LAB ctx=%u stopped at %s\n",ctx,vn_dispatch_command_name(last_op));
        current->failed=true;
        for (unsigned i=0; i<MAX_RINGS; i++) if (current->rings[i].id)
            __atomic_store_n(current->rings[i].status,2,__ATOMIC_RELEASE);
        return false;
    }
    if (data) {
        decode(&control,&ctrl_dec,data,n);
    } else {
        for (unsigned i=0;i<MAX_RINGS;++i) {
            Ring *r=&current->rings[i];
            if (!r->id) continue;
            if (__atomic_load_n(r->tail,__ATOMIC_ACQUIRE)!=r->pos) drain(r);
            __atomic_fetch_or(r->status,VK_RING_STATUS_ALIVE_BIT_MESA,__ATOMIC_RELEASE);
        }
    }
    return true;
}
void lab_poll(void)
{
    if (!lab_finish_frame(false)) return;
    for (unsigned i=0; i<MAX_CTX; ++i)
        if (contexts[i].id && !contexts[i].failed) lab_submit(contexts[i].id,NULL,0);
}
