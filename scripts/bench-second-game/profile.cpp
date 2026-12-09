#define VK_NO_PROTOTYPES
#define NOMINMAX
#include <windows.h>
#include <vulkan/vk_layer.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>
#include <utility>
static PFN_vkGetInstanceProcAddr nextI; static VkInstance gameInstance;
static PFN_vkGetDeviceProcAddr nextD;
static PFN_vkFlushMappedMemoryRanges fnFlushMappedMemoryRanges;
static PFN_vkInvalidateMappedMemoryRanges fnInvalidateMappedMemoryRanges;
static PFN_vkBeginCommandBuffer fnBeginCommandBuffer;
static PFN_vkEndCommandBuffer fnEndCommandBuffer;
static PFN_vkQueueSubmit fnQueueSubmit;
static PFN_vkQueuePresentKHR fnQueuePresentKHR;
static PFN_vkAcquireNextImageKHR fnAcquireNextImageKHR;
static PFN_vkWaitForFences fnWaitForFences;
static PFN_vkResetFences fnResetFences;
static PFN_vkResetCommandPool fnResetCommandPool;
static PFN_vkCmdExecuteCommands fnCmdExecuteCommands;
static const char* labels[]={"FlushMappedMemoryRanges","InvalidateMappedMemoryRanges","BeginCommandBuffer","EndCommandBuffer","QueueSubmit","QueuePresentKHR","AcquireNextImageKHR","WaitForFences","ResetFences","ResetCommandPool","CmdExecuteCommands"};
enum { PresentOp=5, N=sizeof(labels)/sizeof(labels[0]) };
using Tick=long long;
static Tick now(){LARGE_INTEGER v; QueryPerformanceCounter(&v);return v.QuadPart;}
struct Event{Tick a,b;int op;unsigned n;};
static SRWLOCK lock=SRWLOCK_INIT;
static Event buf[350000];
static int used,overflow,presents;
using Span=std::pair<Tick,Tick>;
static Tick unite(std::vector<Span>& s){
 std::sort(s.begin(),s.end());Tick total=0,last=0;
 for(auto [a,b]:s){if(b>last){total+=b-std::max(a,last);last=b;}} return total;
}
static void summarize(){
 std::vector<Tick> ends;
 for(int j=0;j<used;j++)if(buf[j].op==PresentOp)ends.push_back(buf[j].b);
 std::sort(ends.begin(),ends.end());if(ends.size()<500)return;
 auto a=ends[99],b=ends[499];LARGE_INTEGER hz;QueryPerformanceFrequency(&hz);
 double k=1000.0/hz.QuadPart/400;
 FILE* f=fopen("vk-api-profile.tsv","w");if(!f)return;
 fprintf(f,"header window=101..500 frames=400 overflow=%d wall_ms_frame=%.6f\n",overflow,(b-a)*k);
 std::vector<Span> all;
 for(int op=0;op<N;op++){
  std::vector<Span> spans;Tick inc=0;int count=0;long long items=0;
  for(int j=0;j<used;j++){auto e=buf[j];if(e.op!=op)continue;
   if(e.b>a && e.b<=b){count++;items+=e.n;}
   auto x=std::max(e.a,a),y=std::min(e.b,b);
   if(x<y){inc+=y-x;spans.emplace_back(x,y);all.emplace_back(x,y);}}
  fprintf(f,"%s calls=%.5f items=%.5f union_ms=%.6f sum_ms=%.6f\n",labels[op],count/400.,items/400.,unite(spans)*k,inc*k);
 }
 fprintf(f,"OBSERVED union_ms=%.6f\n",unite(all)*k);fclose(f);
}
static void record(int op,unsigned n,Tick a){
 Tick b=now();AcquireSRWLockExclusive(&lock);
 if(presents<510){if(used<(int)(sizeof(buf)/sizeof(buf[0])))buf[used++]={a,b,op,n};else ++overflow;
 if(op==PresentOp && ++presents==510)summarize();}
 ReleaseSRWLockExclusive(&lock);
}
static VkResult VKAPI_CALL tapFlushMappedMemoryRanges(VkDevice d,uint32_t n,const VkMappedMemoryRange* r){Tick a=now();VkResult result=fnFlushMappedMemoryRanges(d,n,r);record(0,n,a);return result;}
static VkResult VKAPI_CALL tapInvalidateMappedMemoryRanges(VkDevice d,uint32_t n,const VkMappedMemoryRange* r){Tick a=now();VkResult result=fnInvalidateMappedMemoryRanges(d,n,r);record(1,n,a);return result;}
static VkResult VKAPI_CALL tapBeginCommandBuffer(VkCommandBuffer c,const VkCommandBufferBeginInfo* i){Tick a=now();VkResult result=fnBeginCommandBuffer(c,i);record(2,1,a);return result;}
static VkResult VKAPI_CALL tapEndCommandBuffer(VkCommandBuffer c){Tick a=now();VkResult result=fnEndCommandBuffer(c);record(3,1,a);return result;}
static VkResult VKAPI_CALL tapQueueSubmit(VkQueue q,uint32_t n,const VkSubmitInfo* i,VkFence f){Tick a=now();VkResult result=fnQueueSubmit(q,n,i,f);record(4,n,a);return result;}
static VkResult VKAPI_CALL tapQueuePresentKHR(VkQueue q,const VkPresentInfoKHR* i){Tick a=now();VkResult result=fnQueuePresentKHR(q,i);record(5,1,a);return result;}
static VkResult VKAPI_CALL tapAcquireNextImageKHR(VkDevice d,VkSwapchainKHR s,uint64_t t,VkSemaphore sem,VkFence f,uint32_t* i){Tick a=now();VkResult result=fnAcquireNextImageKHR(d,s,t,sem,f,i);record(6,1,a);return result;}
static VkResult VKAPI_CALL tapWaitForFences(VkDevice d,uint32_t n,const VkFence* f,VkBool32 all,uint64_t t){Tick a=now();VkResult result=fnWaitForFences(d,n,f,all,t);record(7,n,a);return result;}
static VkResult VKAPI_CALL tapResetFences(VkDevice d,uint32_t n,const VkFence* f){Tick a=now();VkResult result=fnResetFences(d,n,f);record(8,n,a);return result;}
static VkResult VKAPI_CALL tapResetCommandPool(VkDevice d,VkCommandPool p,VkCommandPoolResetFlags f){Tick a=now();VkResult result=fnResetCommandPool(d,p,f);record(9,1,a);return result;}
static void VKAPI_CALL tapCmdExecuteCommands(VkCommandBuffer c,uint32_t n,const VkCommandBuffer* p){Tick a=now();fnCmdExecuteCommands(c,n,p);record(10,n,a);}
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance,const char*);
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice,const char*);
template<class T> T* link_info(const void* first,VkStructureType type){
 auto* p=(T*)first;
 while(p && (p->sType!=type || p->function!=VK_LAYER_LINK_INFO))p=(T*)p->pNext;
 return p;
}
static VkResult VKAPI_CALL createI(const VkInstanceCreateInfo* ci,const VkAllocationCallbacks* a,VkInstance* v){
 auto* p=link_info<VkLayerInstanceCreateInfo>(ci->pNext,VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
 if(!p)return VK_ERROR_INITIALIZATION_FAILED;
 auto* link=p->u.pLayerInfo;nextI=link->pfnNextGetInstanceProcAddr;p->u.pLayerInfo=link->pNext;
 auto r=((PFN_vkCreateInstance)nextI(nullptr,"vkCreateInstance"))(ci,a,v); if(r==VK_SUCCESS)gameInstance=*v; return r;
}
static VkResult VKAPI_CALL createD(VkPhysicalDevice pd,const VkDeviceCreateInfo* ci,const VkAllocationCallbacks* a,VkDevice* d){
 auto* p=link_info<VkLayerDeviceCreateInfo>(ci->pNext,VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
 if(!p)return VK_ERROR_INITIALIZATION_FAILED;
 auto* l=p->u.pLayerInfo;auto gi=l->pfnNextGetInstanceProcAddr;nextD=l->pfnNextGetDeviceProcAddr;p->u.pLayerInfo=l->pNext;
 auto result=((PFN_vkCreateDevice)gi(gameInstance,"vkCreateDevice"))(pd,ci,a,d);
 if(result==VK_SUCCESS){
 fnFlushMappedMemoryRanges=(PFN_vkFlushMappedMemoryRanges)nextD(*d,"vkFlushMappedMemoryRanges");
fnInvalidateMappedMemoryRanges=(PFN_vkInvalidateMappedMemoryRanges)nextD(*d,"vkInvalidateMappedMemoryRanges");
fnBeginCommandBuffer=(PFN_vkBeginCommandBuffer)nextD(*d,"vkBeginCommandBuffer");
fnEndCommandBuffer=(PFN_vkEndCommandBuffer)nextD(*d,"vkEndCommandBuffer");
fnQueueSubmit=(PFN_vkQueueSubmit)nextD(*d,"vkQueueSubmit");
fnQueuePresentKHR=(PFN_vkQueuePresentKHR)nextD(*d,"vkQueuePresentKHR");
fnAcquireNextImageKHR=(PFN_vkAcquireNextImageKHR)nextD(*d,"vkAcquireNextImageKHR");
fnWaitForFences=(PFN_vkWaitForFences)nextD(*d,"vkWaitForFences");
fnResetFences=(PFN_vkResetFences)nextD(*d,"vkResetFences");
fnResetCommandPool=(PFN_vkResetCommandPool)nextD(*d,"vkResetCommandPool");
fnCmdExecuteCommands=(PFN_vkCmdExecuteCommands)nextD(*d,"vkCmdExecuteCommands");
 }
 return result;
}
static PFN_vkVoidFunction hook(const char* name){
 if(!strcmp(name,"vkFlushMappedMemoryRanges"))return (PFN_vkVoidFunction)tapFlushMappedMemoryRanges;
if(!strcmp(name,"vkInvalidateMappedMemoryRanges"))return (PFN_vkVoidFunction)tapInvalidateMappedMemoryRanges;
if(!strcmp(name,"vkBeginCommandBuffer"))return (PFN_vkVoidFunction)tapBeginCommandBuffer;
if(!strcmp(name,"vkEndCommandBuffer"))return (PFN_vkVoidFunction)tapEndCommandBuffer;
if(!strcmp(name,"vkQueueSubmit"))return (PFN_vkVoidFunction)tapQueueSubmit;
if(!strcmp(name,"vkQueuePresentKHR"))return (PFN_vkVoidFunction)tapQueuePresentKHR;
if(!strcmp(name,"vkAcquireNextImageKHR"))return (PFN_vkVoidFunction)tapAcquireNextImageKHR;
if(!strcmp(name,"vkWaitForFences"))return (PFN_vkVoidFunction)tapWaitForFences;
if(!strcmp(name,"vkResetFences"))return (PFN_vkVoidFunction)tapResetFences;
if(!strcmp(name,"vkResetCommandPool"))return (PFN_vkVoidFunction)tapResetCommandPool;
if(!strcmp(name,"vkCmdExecuteCommands"))return (PFN_vkVoidFunction)tapCmdExecuteCommands;
 return nullptr;
}
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice d,const char* name){
 if(!strcmp(name,"vkGetDeviceProcAddr"))return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
 auto f=nextD(d,name);auto h=hook(name);return f&&h?h:f;
}
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance i,const char* name){
 if(!strcmp(name,"vkGetInstanceProcAddr"))return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
 if(!strcmp(name,"vkGetDeviceProcAddr"))return (PFN_vkVoidFunction)vkGetDeviceProcAddr;
 if(!strcmp(name,"vkCreateInstance"))return (PFN_vkVoidFunction)createI;
 if(!strcmp(name,"vkCreateDevice"))return (PFN_vkVoidFunction)createD;
 auto f=nextI?nextI(i,name):nullptr;auto h=hook(name);return f&&h?h:f;
}
extern "C" __declspec(dllexport) VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* i){
 i->loaderLayerInterfaceVersion=std::min(i->loaderLayerInterfaceVersion,2u);
 i->pfnGetInstanceProcAddr=vkGetInstanceProcAddr;i->pfnGetDeviceProcAddr=vkGetDeviceProcAddr;i->pfnGetPhysicalDeviceProcAddr=nullptr;return VK_SUCCESS;
}
