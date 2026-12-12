// White-box tests run the real Windows threadpool timer with a CPU driver.
#define EVQ_UNIT
#include "../guest/cache.c"
#include <stdio.h>
#define VERIFY(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
enum { LIMIT=14 };
static DWORD test_delay=10;
static Dev device, other;
static int known_device(VkDevice d) {return d && (d==device.dev || d==other.dev);}
static uint32_t w=1280,h=720,mem_type=1;
static VkDeviceSize mem_size=1507328;
enum { MAX_OBJECTS=8192 };
static LONG images[MAX_OBJECTS],memories[MAX_OBJECTS];
static VkImage assigned[MAX_OBJECTS];
static LONG ni,nm,alive_i,alive_m,fail,unsupported,bad_size;
static HANDLE allocating,proceed;
static LONG block_next;
static VkResult VKAPI_CALL create(VkDevice d,const VkImageCreateInfo *info,const VkAllocationCallbacks *c,VkImage *im) {
    (void)c; VERIFY(known_device(d) && info);
    LONG idx=InterlockedIncrement(&ni); VERIFY(idx<MAX_OBJECTS);
    VERIFY(InterlockedExchange(&images[idx],1)==0);InterlockedIncrement(&alive_i);
    *im=(VkImage)(uintptr_t)idx;return VK_SUCCESS;
}
static VkResult VKAPI_CALL alloc(VkDevice d,const VkMemoryAllocateInfo *a,const VkAllocationCallbacks *c,VkDeviceMemory *mem) {
    (void)c;VERIFY(known_device(d) && a);
    if (InterlockedExchange(&block_next,0)) {
        SetEvent(allocating);
        VERIFY(WaitForSingleObject(proceed,4000)==WAIT_OBJECT_0);
    }
    if (InterlockedExchange(&fail,0)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    LONG idx=InterlockedIncrement(&nm);VERIFY(idx<MAX_OBJECTS);
    for(const VkBaseInStructure *p=a->pNext;p;p=p->pNext) {
        if(p->sType==VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO)
            assigned[idx]=((const VkMemoryDedicatedAllocateInfo*)p)->image;
    }
    VERIFY(InterlockedExchange(&memories[idx],1)==0); InterlockedIncrement(&alive_m);
    *mem=(VkDeviceMemory)(uintptr_t)idx; return VK_SUCCESS;
}
static void VKAPI_CALL drop(VkDevice d,VkImage i,const VkAllocationCallbacks *c) {
    (void)c;VERIFY(known_device(d) && (uintptr_t)i<MAX_OBJECTS);
    VERIFY(InterlockedExchange(&images[(uintptr_t)i],0)==1);
    InterlockedDecrement(&alive_i);
}
static void VKAPI_CALL release(VkDevice d,VkDeviceMemory m,const VkAllocationCallbacks *c) {
    (void)c;VERIFY(known_device(d) && (uintptr_t)m<MAX_OBJECTS);
    VERIFY(InterlockedExchange(&memories[(uintptr_t)m],0)==1);
    InterlockedDecrement(&alive_m);
}
static void VKAPI_CALL req(VkDevice d,VkImage i,VkMemoryRequirements *r) {
    VERIFY(known_device(d) && images[(uintptr_t)i]);
    *r=(VkMemoryRequirements){mem_size,65536,bad_size ? 0u : (1u<<mem_type)};
}
static VkResult VKAPI_CALL caps(VkPhysicalDevice ph,const VkPhysicalDeviceImageFormatInfo2 *info,VkImageFormatProperties2 *out) {
    (void)ph;VERIFY(info->usage==image_usage && info->flags==image_flags);
    VkExternalImageFormatProperties *e=out->pNext;
    e->externalMemoryProperties.externalMemoryFeatures=VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    e->externalMemoryProperties.compatibleHandleTypes=kmt;
    out->imageFormatProperties.maxExtent=(VkExtent3D){4096,4096,1};
    return unsupported ? VK_ERROR_FORMAT_NOT_SUPPORTED:VK_SUCCESS;
}

static void VKAPI_CALL memory_caps(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties *m) {
    (void)p;
    m->memoryTypeCount=6;
    m->memoryTypes[mem_type].propertyFlags=VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}
static PFN_vkVoidFunction VKAPI_CALL get(VkInstance i, const char *name) {
    (void)i;
    if (!strcmp(name,"vkGetPhysicalDeviceMemoryProperties")) return (PFN_vkVoidFunction)memory_caps;
    VERIFY(!strcmp(name,"vkGetPhysicalDeviceImageFormatProperties2"));
    return (PFN_vkVoidFunction)caps;
}
static void begin_on(Dev *which) {
    const char *names[]={"VK_KHR_external_memory_win32"};
    VkPhysicalDeviceVulkan12Features feats={.sType=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,.bufferDeviceAddress=1};
    VkDeviceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.pNext=&feats,
                           .enabledExtensionCount=1,.ppEnabledExtensionNames=names};

    char value[32];
    snprintf(value,sizeof(value),"%lu",test_delay);
    SetEnvironmentVariableA("EVQ_VIDEO_DELAY_MS",value);
    SetEnvironmentVariableA("EVQ_VIDEO_TTL_MS","700");
    start_cache(which,&ci,NULL,get,NULL);
}
static void begin(void) { begin_on(&device); }
static void finish(void) {
    stop_cache(&device);
    EvqStats stats={0};
    VERIFY(evq_video_stats(&stats,sizeof(stats)) && !stats.pending_bytes);
    VERIFY(!alive_i && !alive_m && !device.pool);
}
static void ready_count(unsigned n) {
    Cache *c=device.pool;VERIFY(c);
    for (int z=0;z<1600;++z) {
        AcquireSRWLockShared(&c->lock);
        int ready=c->ready==n;
        ReleaseSRWLockShared(&c->lock);
        if(ready) return;
        Sleep(1);
    }
    VERIFY(0);
}
static void full(void) {begin();ready_count(LIMIT);}
static VkImage take(int changed){
    VkExternalMemoryImageCreateInfo e={VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,NULL,kmt};
    VkImageCreateInfo i={VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,&e,image_flags,VK_IMAGE_TYPE_2D,
        VK_FORMAT_G8_B8R8_2PLANE_420_UNORM,{w,h,1},1,1,VK_SAMPLE_COUNT_1_BIT,VK_IMAGE_TILING_OPTIMAL,
        image_usage,VK_SHARING_MODE_EXCLUSIVE,0,NULL,VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage im;
    if(changed==1)i.extent.width=640;
    if(changed==2)e.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    if(changed==3)i.pNext=NULL;
    if(changed==4)i.flags=0;
    VkAllocationCallbacks cb={0};
    VERIFY(create_image(&device,&i,changed==5?&cb:NULL,&im)==VK_SUCCESS);
    return im;
}
static VkDeviceMemory use(VkImage im,int mismatch) {
    VkExportMemoryAllocateInfo x={VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,NULL,kmt};
    VkMemoryDedicatedAllocateInfo m={VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,&x,im,VK_NULL_HANDLE};
    VkMemoryAllocateFlagsInfo f={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,&m,VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,0};
    VkMemoryAllocateInfo a={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,&f,mem_size,mem_type};
    VkDeviceMemory mem;VkAllocationCallbacks cb={0};
    if(mismatch==1)a.memoryTypeIndex=0;
    if(mismatch==2)a.allocationSize*=2;
    if(mismatch==3)f.flags=0;
    VkBaseInStructure extra={VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT,NULL};
    if(mismatch==4)x.pNext=&extra;
    VERIFY(allocate_memory(&device,&a,mismatch==5?&cb:NULL,&mem)==VK_SUCCESS);
    VERIFY(assigned[(uintptr_t)mem]==im);
    return mem;
}
static void dispose(VkImage im,VkDeviceMemory mem) {
    forget_image(&device,im);
    drop(device.dev,im,NULL);
    if(mem)release(device.dev,mem,NULL);
}
static DWORD WINAPI consumer(void *unused){
    (void)unused;
    for(int i=0;i<48;i++){
        VkImage im=take(0);VkDeviceMemory mem=use(im,0);
        dispose(im,mem);
    }
    return 0;
}
static void drained(void) {
    Cache *c=device.pool;VERIFY(c!=NULL);
    for(int z=0;z<3000;z++) {
        AcquireSRWLockShared(&c->lock);
        int stopped=c->stopped;
        ReleaseSRWLockShared(&c->lock);
        if(stopped) {WaitForThreadpoolTimerCallbacks(c->timer,FALSE);return;}
        Sleep(1);
    }
    VERIFY(0);
}
static DWORD WINAPI teardown(void *unused) {
    (void)unused;
    finish();
    return 0;
}

static void shared_budget(void) {
    SetEnvironmentVariableA("EVQ_VIDEO_NV12","1280x720");
    SetEnvironmentVariableA("EVQ_VIDEO_BUDGET_MIB","5");
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT","2");
    other = device; other.dev=(VkDevice)(uintptr_t)2;
    begin();ready_count(2);
    VkImage held=take(0); // the caller owns its image but has not claimed the memory
    begin_on(&other);
    for (int i=0;i<1000;++i) {
        AcquireSRWLockShared(&other.pool->lock);
        const int done=other.pool->expiry;
        ReleaseSRWLockShared(&other.pool->lock);
        if (done) break;
        Sleep(1);
    }
    EvqStats stats;
    VERIFY(evq_video_stats(&stats,sizeof(stats)) && stats.pending_bytes==3*mem_size);
    VERIFY(device.pool->ready==1 && other.pool->ready==1 && device.pool->outstanding==1);
    stop_cache(&other);
    VERIFY(alive_i==2 && alive_m==2);
    dispose(held,use(held,0));
    finish();
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT",NULL);
    SetEnvironmentVariableA("EVQ_VIDEO_BUDGET_MIB",NULL);
    puts("PASS shared process budget includes unclaimed memory and isolates devices");
}
static void adaptive(void) {
    SetEnvironmentVariableA("EVQ_VIDEO_NV12","854x480");
    SetEnvironmentVariableA("EVQ_VIDEO_BUDGET_MIB","3");
    w=854; h=480; mem_type=4; mem_size=983040;
    begin(); ready_count(3);
    WaitForThreadpoolTimerCallbacks(device.pool->timer,FALSE);
    EvqStats stats;
    VERIFY(evq_video_stats(&stats,sizeof(stats)) && stats.pending_bytes==3*mem_size);
    LONG pairs=stats.paired;
    for(int i=0;i<4;i++){VkImage im=take(0);dispose(im,use(im,0));}
    VERIFY(counter.paired==pairs+3);
    finish();

    SetEnvironmentVariableA("EVQ_VIDEO_BUDGET_MIB","32");
    SetEnvironmentVariableA("EVQ_VIDEO_NV12","auto");
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT","6");
    w=1920; h=1080; mem_type=3; mem_size=3276800;
    begin(); VERIFY(device.pool && !alive_i && !alive_m);
    VkImage unused=take(0);dispose(unused,NULL);
    VkImage wrong=take(0);dispose(wrong,use(wrong,3));
    VERIFY(!counter.learned && !alive_i && !alive_m);
    VkImage first=take(0); dispose(first,use(first,0));
    ready_count(5);
    VERIFY(counter.learned==1 && alive_i==5 && alive_m==5);
    pairs=counter.paired;
    for (int i=0;i<6;++i) {VkImage im=take(0); dispose(im,use(im,0));}
    VERIFY(counter.paired==pairs+5);
    finish();
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT",NULL);
    SetEnvironmentVariableA("EVQ_VIDEO_BUDGET_MIB",NULL);
    puts("PASS dynamic size and memory type, bounded capacity, automatic first pair");
}
int main(void) {
    device=(Dev){.dev=(VkDevice)(uintptr_t)1,.create=create,.alloc=alloc,.req=req,.drop=drop,.release=release};
    SetEnvironmentVariableA("EVQ_VIDEO_NV12","854x480");
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT",NULL);
    SetEnvironmentVariableA("EVQ_VIDEO_DELAY_MS",NULL);
    SetEnvironmentVariableA("EVQ_VIDEO_TTL_MS",NULL);
    SetEnvironmentVariableA("EVQ_VIDEO_BUDGET_MIB",NULL);
    Plan profile;
    VERIFY(read_plan(&profile) && profile.delay_ms==1200 && profile.ttl_ms==90000 &&
           profile.limit==14 && profile.bytes==(21u<<20));
    const char *invalid[]={"off","0x480","855x480","1280x720 ","-1x480","1280x4294968016"};
    for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++){
        SetEnvironmentVariableA("EVQ_VIDEO_NV12",invalid[i]);
        begin();VERIFY(!device.pool);
    }
    SetEnvironmentVariableA("EVQ_VIDEO_NV12","1280x720");
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT","33");
    begin();VERIFY(!device.pool);
    SetEnvironmentVariableA("EVQ_VIDEO_COUNT",NULL);
    unsupported=1;begin();drained();VERIFY(!counter.created && !counter.supported);finish();
    unsupported=0;begin();VERIFY(device.pool);finish();
    full();
    for(int i=1;i<=5;i++){VkImage im=take(i);dispose(im,NULL);}
    VERIFY(counter.taken==0);
    for(int i=1;i<=5;i++){VkImage im=take(0);dispose(im,use(im,i));}
    VERIFY(counter.paired==0 && counter.discarded==5);
    VkImage abandoned=take(0);dispose(abandoned,NULL);VERIFY(counter.discarded==6);
    finish();
    full();
    VkImage ims[LIMIT];VkDeviceMemory ms[LIMIT];
    for(int i=0;i<LIMIT;i++)ims[i]=take(0);
    for(int i=LIMIT;i-->0;)ms[i]=use(ims[i],0);
    VERIFY(counter.paired==LIMIT);
    VkImage fallback=take(0);dispose(fallback,use(fallback,0));
    VERIFY(counter.bypass==1);
    for(int i=0;i<LIMIT;i++)dispose(ims[i],ms[i]);
    finish();
    puts("PASS descriptors, custom allocators, unmatched allocation, abandon, reverse order, exhaustion");
    full();
    fail=1;
    VkMemoryAllocateInfo req2={VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,NULL,4096,mem_type};
    VkDeviceMemory m;
    VERIFY(allocate_memory(&device,&req2,NULL,&m)==VK_SUCCESS);
    VERIFY(!alive_i && alive_m==1);release(device.dev,m,NULL);finish();
    bad_size=1;begin();
    drained();
    VERIFY(counter.failed==1);finish();bad_size=0;
    full();VkImage late=take(0);
    drained();
    VERIFY(alive_i==1 && !alive_m);
    dispose(late,use(late,0));finish();
    puts("PASS memory-pressure retry, incompatible requirements, expiry with outstanding image");
    /* Force the first demand to race the first speculative allocation.
     * No timing race in the test: the worker waits in the mock driver. */
    allocating=CreateEventW(NULL,TRUE,FALSE,NULL);
    proceed=CreateEventW(NULL,TRUE,FALSE,NULL);
    VERIFY(allocating && proceed);
    LONG issued=counter.created,miss=counter.bypass;
    InterlockedExchange(&block_next,1);
    begin();
    VERIFY(WaitForSingleObject(allocating,4000)==WAIT_OBJECT_0);
    VkImage first=take(0);
    dispose(first,use(first,0));
    SetEvent(proceed);
    drained();
    VERIFY(counter.created==issued+1 && counter.bypass==miss+1 && !alive_i && !alive_m);
    finish();
    ResetEvent(allocating);ResetEvent(proceed);
    InterlockedExchange(&block_next,1);
    begin();
    VERIFY(WaitForSingleObject(allocating,4000)==WAIT_OBJECT_0);
    HANDLE tclose=CreateThread(NULL,0,teardown,NULL,0,NULL);VERIFY(tclose);
    VERIFY(WaitForSingleObject(tclose,50)==WAIT_TIMEOUT);
    SetEvent(proceed);
    VERIFY(WaitForSingleObject(tclose,4000)==WAIT_OBJECT_0);
    CloseHandle(tclose);
    CloseHandle(allocating);CloseHandle(proceed);
    LONG queried=counter.supported;
    test_delay=3000;
    issued=counter.created;
    begin();
    VkImage immediate=take(0);
    dispose(immediate,use(immediate,0));
    drained();
    VERIFY(counter.created==issued && counter.supported==queried);
    finish();
    test_delay=10;
    puts("PASS one-shot timer, skipped speculative creation and callback teardown");
    /* An unrelated allocation is short of memory while all 14 images
     * belong to the application but have not claimed their memory yet. */
    full();
    for(int i=0;i<LIMIT;i++)ims[i]=take(0);
    VERIFY(alive_i==LIMIT && alive_m==LIMIT);
    fail=1;
    VERIFY(allocate_memory(&device,&req2,NULL,&m)==VK_SUCCESS);
    VERIFY(alive_i==LIMIT && alive_m==1);
    release(device.dev,m,NULL);
    for(int i=0;i<LIMIT;i++)dispose(ims[i],use(ims[i],0));
    finish();
    puts("PASS first-demand cancellation, in-flight discard and outstanding-only pressure");
    for (int k=0;k<4;k++) {
        full();HANDLE t[4];
        for(unsigned i=0;i<4;++i) {t[i]=CreateThread(NULL,0,consumer,NULL,0,NULL);VERIFY(t[i]);}
        VERIFY(WaitForMultipleObjects(4,t,TRUE,5000)==WAIT_OBJECT_0);
        for(int i=0;i<4;++i)CloseHandle(t[i]);
        finish();
    }
    for (int k=0;k<12;k++) {begin();Sleep(k*2);finish();}
    shared_budget();
    adaptive();
    printf("PASS concurrent consumers and teardown, %ld images, %ld allocations, zero live objects\n",ni,nm);
    return 0;
}
