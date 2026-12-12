// Explicit, process-local Vulkan layer. No implicit manifest or registry install.
#include "cache.h"
#include <stdlib.h>
#include <string.h>
#include <vulkan/vk_layer.h>

#define EXPORT __declspec(dllexport)
typedef struct Instance {
    void *key;
    VkInstance handle;
    PFN_vkGetInstanceProcAddr get;
    PFN_GetPhysicalDeviceProcAddr physical;
    struct Instance *next;
} Instance;
typedef struct Device {
    Dev state;
    struct Device *next;
} Device;
static Instance *instances;
static Device *devices;
static SRWLOCK registry = SRWLOCK_INIT;

static void *dispatch(void *object) { return object ? *(void **)object : NULL; }

static Instance *lookup(void *object) {
    void *key = dispatch(object);
    AcquireSRWLockShared(&registry);
    Instance *i = instances;
    while (i && i->key != key) i = i->next;
    ReleaseSRWLockShared(&registry);
    return i;
}

static Dev *device_for(VkDevice device) {
    AcquireSRWLockShared(&registry);
    Device *it = devices;
    while (it && it->state.dev != device) it = it->next;
    ReleaseSRWLockShared(&registry);
    return it ? &it->state : NULL;
}

// The loader supplies a private mutable link in each creation chain.
static VkLayerInstanceCreateInfo *instance_link(const VkInstanceCreateInfo *ci) {
    for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext) {
        if (p->sType != VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO) continue;
        VkLayerInstanceCreateInfo *link = (VkLayerInstanceCreateInfo *)p;
        if (link->function == VK_LAYER_LINK_INFO) return link;
    }
    return NULL;
}

static VkLayerDeviceCreateInfo *device_link(const VkDeviceCreateInfo *ci) {
    for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext) {
        if (p->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
        VkLayerDeviceCreateInfo *link = (VkLayerDeviceCreateInfo *)p;
        if (link->function == VK_LAYER_LINK_INFO) return link;
    }
    return NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *ci,
        const VkAllocationCallbacks *cb, VkInstance *out) {
    VkLayerInstanceCreateInfo *link = instance_link(ci);
    if (!link || !link->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    Instance *i = calloc(1, sizeof(*i));
    if (!i) return VK_ERROR_OUT_OF_HOST_MEMORY;
    i->get = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    i->physical = link->u.pLayerInfo->pfnNextGetPhysicalDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)i->get(NULL, "vkCreateInstance");
    const VkResult result = create ? create(ci, cb, out) : VK_ERROR_INITIALIZATION_FAILED;
    if (result != VK_SUCCESS) { free(i); return result; }
    i->handle = *out;
    i->key = dispatch(*out);
    AcquireSRWLockExclusive(&registry);
    i->next = instances;
    instances = i;
    ReleaseSRWLockExclusive(&registry);
    return result;
}

static VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance handle, const VkAllocationCallbacks *cb) {
    AcquireSRWLockExclusive(&registry);
    Instance **it = &instances;
    while (*it && (*it)->handle != handle) it = &(*it)->next;
    Instance *i = *it;
    if (i) *it = i->next;
    ReleaseSRWLockExclusive(&registry);
    if (i) {
        PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)i->get(handle, "vkDestroyInstance");
        destroy(handle, cb);
        free(i);
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice ph,
        const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *cb, VkDevice *out) {
    Instance *i = lookup(ph);
    VkLayerDeviceCreateInfo *link = device_link(ci);
    if (!i || !link || !link->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    Device *entry = calloc(1, sizeof(*entry));
    if (!entry) return VK_ERROR_OUT_OF_HOST_MEMORY;
    Dev *d = &entry->state;
    d->gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    PFN_vkGetInstanceProcAddr get = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    PFN_vkCreateDevice create = (PFN_vkCreateDevice)get(i->handle, "vkCreateDevice");
    const VkResult result = create ? create(ph, ci, cb, out) : VK_ERROR_INITIALIZATION_FAILED;
    if (result != VK_SUCCESS) { free(entry); return result; }
    d->dev = *out;
#define FN(member, name) d->member = (PFN_vk##name)d->gdpa(*out, "vk" #name)
    FN(create, CreateImage);
    FN(drop, DestroyImage);
    FN(alloc, AllocateMemory);
    FN(release, FreeMemory);
    FN(req, GetImageMemoryRequirements);
    FN(destroy, DestroyDevice);
#undef FN
    if (!cb) start_cache(d, ci, i->handle, i->get, ph);
    AcquireSRWLockExclusive(&registry);
    entry->next = devices;
    devices = entry;
    ReleaseSRWLockExclusive(&registry);
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *cb) {
    AcquireSRWLockExclusive(&registry);
    Device **it = &devices;
    while (*it && (*it)->state.dev != device) it = &(*it)->next;
    Device *entry = *it;
    if (entry) *it = entry->next;
    ReleaseSRWLockExclusive(&registry);
    if (entry) {
        stop_cache(&entry->state);
        entry->state.destroy(device, cb);
        free(entry);
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo *i,
        const VkAllocationCallbacks *cb, VkImage *image) {
    return create_image(device_for(device), i, cb, image);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *i,
        const VkAllocationCallbacks *cb, VkDeviceMemory *memory) {
    return allocate_memory(device_for(device), i, cb, memory);
}

static VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image,
        const VkAllocationCallbacks *cb) {
    Dev *d = device_for(device);
    forget_image(d, image);
    d->drop(device, image, cb);
}

#define HOOK(name) if (!strcmp(n, "vk" #name)) return (PFN_vkVoidFunction)vk##name
static PFN_vkVoidFunction hook(const char *n) {
    HOOK(CreateImage);
    HOOK(AllocateMemory);
    HOOK(DestroyImage);
    HOOK(DestroyDevice);
    return NULL;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *n) {
    HOOK(GetDeviceProcAddr);
    Dev *d = device_for(device);
    if (!d) return NULL;
    PFN_vkVoidFunction next = d->gdpa(device, n), local = hook(n);
    return next && local ? local : next;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance h, const char *n) {
    HOOK(GetInstanceProcAddr);
    HOOK(CreateInstance);
    if (!h) return NULL;
    HOOK(GetDeviceProcAddr);
    HOOK(CreateDevice);
    HOOK(DestroyInstance);
    PFN_vkVoidFunction local = hook(n);
    if (local) return local;
    Instance *i = lookup(h);
    return i ? i->get(h, n) : NULL;
}
#undef HOOK

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL physical_addr(VkInstance h, const char *n) {
    Instance *i = lookup(h);
    return i && i->physical ? i->physical(h, n) : NULL;
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(
        VkNegotiateLayerInterface *info) {
    if (info->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    info->loaderLayerInterfaceVersion = 2;
    info->pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    info->pfnGetDeviceProcAddr = vkGetDeviceProcAddr;
    info->pfnGetPhysicalDeviceProcAddr = physical_addr;
    return VK_SUCCESS;
}
