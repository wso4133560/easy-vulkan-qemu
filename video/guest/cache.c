#include "plan.h"
#include <stdlib.h>

// Only fresh, unbound and unexported objects are retained. Once handed out,
// an image or allocation belongs exclusively to the application.
typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkDeviceSize bytes;
    uint32_t type;
} Pair;

typedef struct Cache {
    Dev *d;
    Plan plan;
    SRWLOCK lock;
    PTP_TIMER timer;
    VkPhysicalDevice physical;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 query;
    VkPhysicalDeviceMemoryProperties properties;
    int stopped, expiry, armed;
    unsigned requests, ready, outstanding;
    Pair idle[MAX_PENDING], pending[MAX_PENDING];
    // In auto mode only the first matching image is observed. If destroyed
    // or allocated differently, the next applicable image can be observed.
    VkImage observed;
    VkDeviceSize learned_size;
    uint32_t learned_type;
} Cache;

static const VkExternalMemoryHandleTypeFlags kmt = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
static const VkImageCreateFlags image_flags =
    VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
static const VkImageUsageFlags image_usage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

static EvqStats counter;
static SRWLOCK budget_lock = SRWLOCK_INIT;

// The process budget covers in-flight, ready and unclaimed allocations on
// all devices. Ownership passes to the caller at vkAllocateMemory, not at
// vkCreateImage. Never call into Vulkan under this lock.
static int reserve_bytes(uint64_t bytes, uint64_t budget) {
    AcquireSRWLockExclusive(&budget_lock);
    const int fits = bytes && bytes <= budget && counter.pending_bytes <= budget - bytes;
    if (fits) counter.pending_bytes += bytes;
    ReleaseSRWLockExclusive(&budget_lock);
    return fits;
}

static void return_bytes(uint64_t bytes) {
    AcquireSRWLockExclusive(&budget_lock);
    counter.pending_bytes -= bytes;
    ReleaseSRWLockExclusive(&budget_lock);
}

int evq_video_stats(EvqStats *value, uint32_t size) {
    if (!value || size != sizeof(*value)) return 0;
#define GET(field) value->field = InterlockedCompareExchange(&counter.field, 0, 0)
    GET(supported); GET(started); GET(learned); GET(created); GET(taken);
    GET(paired); GET(discarded); GET(bypass); GET(limited); GET(failed); GET(expired);
#undef GET
    AcquireSRWLockShared(&budget_lock);
    value->pending_bytes = counter.pending_bytes;
    ReleaseSRWLockShared(&budget_lock);
    return 1;
}

static int matches(const VkImageCreateInfo *i) {
    if (i->format != VK_FORMAT_G8_B8R8_2PLANE_420_UNORM ||
        i->sType != VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO || i->imageType != VK_IMAGE_TYPE_2D ||
        i->flags != image_flags || i->usage != image_usage ||
        !valid_extent(i->extent.width, i->extent.height) || i->extent.depth != 1 ||
        i->mipLevels != 1 || i->arrayLayers != 1 || i->samples != VK_SAMPLE_COUNT_1_BIT ||
        i->tiling != VK_IMAGE_TILING_OPTIMAL || i->initialLayout != VK_IMAGE_LAYOUT_UNDEFINED ||
        i->sharingMode != VK_SHARING_MODE_EXCLUSIVE || i->queueFamilyIndexCount) return 0;
    const VkExternalMemoryImageCreateInfo *e = i->pNext;
    return e && e->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO &&
           !e->pNext && e->handleTypes == kmt;
}

static int exact_dedicated(const VkMemoryAllocateInfo *i, VkImage image) {
    if (i->sType != VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO) return 0;
    const VkMemoryAllocateFlagsInfo *f = i->pNext;
    if (!f || f->sType != VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO ||
        f->flags != VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT || f->deviceMask) return 0;
    const VkMemoryDedicatedAllocateInfo *m = f->pNext;
    if (!m || m->sType != VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO ||
        m->image != image || m->buffer) return 0;
    const VkExportMemoryAllocateInfo *e = m->pNext;
    return e && e->sType == VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO &&
           !e->pNext && e->handleTypes == kmt;
}

static uint32_t memory_type(const Cache *c, const VkMemoryRequirements *req) {
    uint32_t best = UINT32_MAX;
    for (uint32_t k = 0; k < c->properties.memoryTypeCount && k < 32; ++k) {
        if (!(req->memoryTypeBits & (1u << k))) continue;
        const VkMemoryPropertyFlags flags = c->properties.memoryTypes[k].propertyFlags;
        if (!(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
            (flags & (VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT)))
            continue;
        if (c->plan.learn) {
            if (k == c->learned_type && c->learned_size == req->size) return k;
        } else {
            if (!(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) return k;
            if (best == UINT32_MAX) best = k;
        }
    }
    return best;
}

static void dispose_pair(Dev *d, Pair p) {
    if (p.memory) {
        d->release(d->dev, p.memory, NULL);
        return_bytes(p.bytes);
    }
    if (p.image) d->drop(d->dev, p.image, NULL);
    InterlockedIncrement(&counter.discarded);
}

static int make_pair(Cache *c, Pair *out) {
    Dev *d = c->d;
    const VkExternalMemoryImageCreateInfo e = {
        VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, kmt};
    const VkImageCreateInfo info = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &e, image_flags,
        VK_IMAGE_TYPE_2D, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, {c->plan.width, c->plan.height, 1},
        1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, image_usage,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage image;
    if (d->create(d->dev, &info, NULL, &image) != VK_SUCCESS) return -1;
    VkMemoryRequirements req = {0};
    d->req(d->dev, image, &req);
    const uint32_t type = memory_type(c, &req);
    if (type == UINT32_MAX || !req.size) {
        d->drop(d->dev, image, NULL);
        return -1;
    }
    if (!reserve_bytes(req.size, c->plan.bytes)) {
        d->drop(d->dev, image, NULL);
        return 0;
    }
    const VkExportMemoryAllocateInfo x = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, NULL, kmt};
    const VkMemoryDedicatedAllocateInfo m = {
        VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &x, image, VK_NULL_HANDLE};
    const VkMemoryAllocateFlagsInfo f = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &m,
                                         VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
    const VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &f, req.size, type};
    VkDeviceMemory memory;
    if (d->alloc(d->dev, &a, NULL, &memory) != VK_SUCCESS) {
        return_bytes(req.size);
        d->drop(d->dev, image, NULL);
        return -1;
    }
    *out = (Pair){image, memory, req.size, type};
    return 1;
}

static void schedule_locked(Cache *c, DWORD ms) {
    LARGE_INTEGER relative;
    relative.QuadPart = ms ? -((LONGLONG)ms * 10000) : -1;
    FILETIME due = {relative.LowPart, (DWORD)relative.HighPart};
    SetThreadpoolTimer(c->timer, &due, 0, 0);
}

static void cancel_locked(Cache *c) {
    if (c->stopped) return;
    c->stopped = 1;
    SetThreadpoolTimer(c->timer, NULL, 0, 0);
}

static void discard_idle(Cache *c) {
    Pair drop[MAX_PENDING * 2];
    unsigned n = 0;
    AcquireSRWLockExclusive(&c->lock);
    cancel_locked(c);
    while (c->ready) drop[n++] = c->idle[--c->ready];
    c->outstanding = 0;
    for (unsigned i = 0; i < MAX_PENDING; ++i) {
        if (!c->pending[i].memory) continue;
        // The caller already owns this image.
        c->pending[i].image = VK_NULL_HANDLE;
        drop[n++] = c->pending[i];
        c->pending[i] = (Pair){0};
    }
    ReleaseSRWLockExclusive(&c->lock);
    for (unsigned i = 0; i < n; ++i) dispose_pair(c->d, drop[i]);
}

static int format_supported(Cache *c) {
    VkPhysicalDeviceExternalImageFormatInfo ext = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, NULL, kmt};
    VkPhysicalDeviceImageFormatInfo2 fmt = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        &ext, VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        image_usage, image_flags};
    VkExternalImageFormatProperties out = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 props = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &out};
    return c->query(c->physical, &fmt, &props) == VK_SUCCESS &&
           (out.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) &&
           (out.externalMemoryProperties.compatibleHandleTypes & kmt) &&
           props.imageFormatProperties.maxExtent.width >= c->plan.width &&
           props.imageFormatProperties.maxExtent.height >= c->plan.height;
}

// Hinted preparation stops at first use. Learning may only fill the *rest*
// of this batch. Neither mode waits on a foreground create/allocate.
static int need_locked(const Cache *c) {
    return !c->stopped && (c->plan.learn || !c->requests) &&
           c->requests + c->ready < c->plan.limit;
}

static VOID CALLBACK prepare(PTP_CALLBACK_INSTANCE instance, void *opaque, PTP_TIMER timer) {
    (void)instance; (void)timer;
    Cache *c = opaque;
    AcquireSRWLockShared(&c->lock);
    int stop = c->stopped, expiry = c->expiry;
    ReleaseSRWLockShared(&c->lock);
    if (stop) return;
    if (expiry) {
        InterlockedIncrement(&counter.expired);
        discard_idle(c);
        return;
    }
    if (!format_supported(c)) { discard_idle(c); return; }
    InterlockedIncrement(&counter.supported);
    for (unsigned k = 0; k < c->plan.limit; ++k) {
        AcquireSRWLockShared(&c->lock);
        int need = need_locked(c);
        ReleaseSRWLockShared(&c->lock);
        if (!need) break;
        Pair p;
        const int result = make_pair(c, &p);
        if (result < 0) {
            InterlockedIncrement(&counter.failed);
            discard_idle(c);
            return;
        }
        if (!result) { InterlockedIncrement(&counter.limited); break; }
        InterlockedIncrement(&counter.created);
        AcquireSRWLockExclusive(&c->lock);
        if (need_locked(c)) {
            c->idle[c->ready++] = p;
            p = (Pair){0};
        }
        ReleaseSRWLockExclusive(&c->lock);
        if (p.memory) dispose_pair(c->d, p);
    }
    AcquireSRWLockExclusive(&c->lock);
    if (!c->stopped) {
        if (c->ready || c->outstanding) {
            c->expiry = 1;
            schedule_locked(c, c->plan.ttl_ms);
        } else cancel_locked(c);
    }
    ReleaseSRWLockExclusive(&c->lock);
}

void start_cache(Dev *d, const VkDeviceCreateInfo *ci, VkInstance instance,
                 PFN_vkGetInstanceProcAddr get, VkPhysicalDevice phys) {
    Plan plan;
    if (!read_plan(&plan)) return;
    int external = 0, address = 0;
    for (unsigned i = 0; i < ci->enabledExtensionCount; ++i)
        if (!strcmp(ci->ppEnabledExtensionNames[i], "VK_KHR_external_memory_win32"))
            external = 1;
    for (const VkBaseInStructure *p = ci->pNext; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
            address = ((const VkPhysicalDeviceVulkan12Features *)p)->bufferDeviceAddress;
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)
            address = ((const VkPhysicalDeviceBufferDeviceAddressFeatures *)p)->bufferDeviceAddress;
    }
    if (!external || !address) return;
    PFN_vkGetPhysicalDeviceImageFormatProperties2 query =
        (PFN_vkGetPhysicalDeviceImageFormatProperties2)get(instance, "vkGetPhysicalDeviceImageFormatProperties2");
    PFN_vkGetPhysicalDeviceMemoryProperties memory =
        (PFN_vkGetPhysicalDeviceMemoryProperties)get(instance, "vkGetPhysicalDeviceMemoryProperties");
    if (!query || !memory) return;
    Cache *c = calloc(1, sizeof(*c));
    if (!c) return;
    InitializeSRWLock(&c->lock);
    c->d = d;
    c->plan = plan;
    c->physical = phys;
    c->query = query;
    memory(phys, &c->properties);
    c->timer = CreateThreadpoolTimer(prepare, c, NULL);
    if (!c->timer) { free(c); return; }
    d->pool = c;
    if (!plan.learn) {
        AcquireSRWLockExclusive(&c->lock);
        c->armed = 1;
        schedule_locked(c, plan.delay_ms);
        ReleaseSRWLockExclusive(&c->lock);
    }
    InterlockedIncrement(&counter.started);
}

void stop_cache(Dev *d) {
    Cache *c = d->pool;
    if (!c) return;
    AcquireSRWLockExclusive(&c->lock);
    cancel_locked(c);
    ReleaseSRWLockExclusive(&c->lock);
    WaitForThreadpoolTimerCallbacks(c->timer, TRUE);
    discard_idle(c);
    CloseThreadpoolTimer(c->timer);
    d->pool = NULL;
    free(c);
}

static void cancel_if_drained(Cache *c) {
    if (!c->ready && !c->outstanding && (c->expiry || !need_locked(c)))
        cancel_locked(c);
}

VkResult create_image(Dev *d, const VkImageCreateInfo *i, const VkAllocationCallbacks *cb, VkImage *img) {
    Cache *c = d->pool;
    if (!c || cb || !matches(i)) return d->create(d->dev, i, cb, img);
    AcquireSRWLockExclusive(&c->lock);
    const int observe = !c->stopped && !c->armed && !c->observed;
    if (c->armed && c->plan.width == i->extent.width && c->plan.height == i->extent.height) {
        if (c->requests < c->plan.limit) ++c->requests;
        if (c->ready) {
            for (unsigned j = 0; j < MAX_PENDING; ++j) {
                if (c->pending[j].memory) continue;
                c->pending[j] = c->idle[--c->ready];
                *img = c->pending[j].image;
                ++c->outstanding;
                ReleaseSRWLockExclusive(&c->lock);
                InterlockedIncrement(&counter.taken);
                return VK_SUCCESS;
            }
        }
        cancel_if_drained(c);
        InterlockedIncrement(&counter.bypass);
    }
    ReleaseSRWLockExclusive(&c->lock);
    const VkResult result = d->create(d->dev, i, cb, img);
    if (observe && result == VK_SUCCESS) {
        AcquireSRWLockExclusive(&c->lock);
        if (!c->observed && !c->armed && !c->stopped) {
            c->observed = *img;
            c->plan.width = i->extent.width;
            c->plan.height = i->extent.height;
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
    return result;
}

static Pair claim(Cache *c, VkImage image) {
    Pair p = {0};
    AcquireSRWLockExclusive(&c->lock);
    for (unsigned j = 0; c->outstanding && j < MAX_PENDING; ++j) {
        if (c->pending[j].image != image) continue;
        p = c->pending[j];
        p.image = VK_NULL_HANDLE;
        c->pending[j] = (Pair){0};
        --c->outstanding;
        cancel_if_drained(c);
        break;
    }
    ReleaseSRWLockExclusive(&c->lock);
    return p;
}

void forget_image(Dev *d, VkImage image) {
    Cache *c = d->pool;
    if (!image || !c) return;
    AcquireSRWLockExclusive(&c->lock);
    if (c->observed == image) c->observed = VK_NULL_HANDLE;
    ReleaseSRWLockExclusive(&c->lock);
    Pair p = claim(c, image);
    if (p.memory) dispose_pair(d, p);
}

static VkImage dedicated_image(const VkMemoryAllocateInfo *i) {
    for (const VkBaseInStructure *p = i->pNext; p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
            return ((const VkMemoryDedicatedAllocateInfo *)p)->image;
    return VK_NULL_HANDLE;
}

VkResult allocate_memory(Dev *d, const VkMemoryAllocateInfo *i,
                         const VkAllocationCallbacks *cb, VkDeviceMemory *out) {
    Cache *c = d->pool;
    if (!c) return d->alloc(d->dev, i, cb, out);
    const VkImage image = dedicated_image(i);
    const int exact = image && !cb && exact_dedicated(i, image);
    if (image) {
        Pair p = claim(c, image);
        if (p.memory) {
            if (exact && i->allocationSize == p.bytes && i->memoryTypeIndex == p.type) {
                *out = p.memory;
                return_bytes(p.bytes);
                InterlockedIncrement(&counter.paired);
                return VK_SUCCESS;
            }
            dispose_pair(d, p);
        }
    }
    VkResult r = d->alloc(d->dev, i, cb, out);
    if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY ||
        r == VK_ERROR_TOO_MANY_OBJECTS) {
        AcquireSRWLockShared(&c->lock);
        const int any = c->ready != 0 || c->outstanding != 0;
        ReleaseSRWLockShared(&c->lock);
        if (any) {
            discard_idle(c);
            r = d->alloc(d->dev, i, cb, out);
        }
    }
    if (image && c->plan.learn) {
        AcquireSRWLockExclusive(&c->lock);
        if (image == c->observed) {
            c->observed = VK_NULL_HANDLE;
            if (r == VK_SUCCESS && exact && !c->stopped && c->plan.limit > 1) {
                c->learned_type = i->memoryTypeIndex;
                c->learned_size = i->allocationSize;
                c->requests = c->armed = 1;
                InterlockedIncrement(&counter.learned);
                schedule_locked(c, 0);
            }
        }
        ReleaseSRWLockExclusive(&c->lock);
    }
    return r;
}
