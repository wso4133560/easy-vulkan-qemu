#define _GNU_SOURCE
#include <vulkan/vulkan.h>
#include <linux/kvm.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#define VK(expr) do {VkResult r=(expr); if(r!=VK_SUCCESS){fprintf(stderr,"%s: VkResult %d\n",#expr,r);exit(1);}}while(0)
#define SYS(expr) do {if((expr)<0){perror(#expr);exit(1);}}while(0)
int main(int argc,char **argv) {
    if(argc<3){fprintf(stderr,"usage: export-run TYPE BYTES [COMMAND [ARGS...]]\n");return 2;}
    int type=atoi(argv[1]);size_t size=strtoull(argv[2],0,0);
    if(size<65536 || size%4096){fprintf(stderr,"size must be page aligned >=64 KiB\n");return 2;}
    setbuf(stdout,NULL);
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.apiVersion=VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    VkInstance inst; VK(vkCreateInstance(&ici,0,&inst));
    uint32_t n=1;VkPhysicalDevice pd;VK(vkEnumeratePhysicalDevices(inst,&n,&pd));
    VkPhysicalDeviceProperties props;vkGetPhysicalDeviceProperties(pd,&props);printf("device=%s ",props.deviceName);
    VkPhysicalDeviceMemoryProperties mem;vkGetPhysicalDeviceMemoryProperties(pd,&mem);
    if(type<0 || (unsigned)type>=mem.memoryTypeCount || (mem.memoryTypes[type].propertyFlags&6)!=6){fprintf(stderr,"need coherent visible type\n");return 1;}
    uint32_t count=0;vkGetPhysicalDeviceQueueFamilyProperties(pd,&count,0);
    VkQueueFamilyProperties *families=calloc(count,sizeof(*families));vkGetPhysicalDeviceQueueFamilyProperties(pd,&count,families);
    uint32_t q=0;while(q<count && !(families[q].queueFlags&VK_QUEUE_COMPUTE_BIT))++q;if(q==count)return 1;
    const char *extensions[]={"VK_KHR_external_memory_fd","VK_EXT_external_memory_dma_buf"};
    float priority=1;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=q,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi,.enabledExtensionCount=2,.ppEnabledExtensionNames=extensions};
    VkDevice dev;VK(vkCreateDevice(pd,&ci,0,&dev));VkQueue queue;vkGetDeviceQueue(dev,q,0,&queue);
    VkExternalMemoryBufferCreateInfo external={.sType=VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.pNext=&external,.size=size,.usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer buf;VK(vkCreateBuffer(dev,&bi,0,&buf));VkMemoryRequirements req;vkGetBufferMemoryRequirements(dev,buf,&req);
    if(req.size!=size || !(req.memoryTypeBits&(1u<<type)))return 1;
    int fd=atoi(getenv("EVQ_SHARED_FD"));
    void *mapping=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(mapping==MAP_FAILED){perror("mmap");return 1;}
    PFN_vkGetMemoryFdPropertiesKHR get_props=(PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(dev,"vkGetMemoryFdPropertiesKHR");
    VkMemoryFdPropertiesKHR fp={.sType=VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
    VK(get_props(dev,VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,fd,&fp));
    printf("import fd compatible types=%x buffer types=%x\n",fp.memoryTypeBits,req.memoryTypeBits);
    if(!(fp.memoryTypeBits & (1u<<type)))return 1;
    VkImportMemoryFdInfoKHR imp={.sType=VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,.handleType=VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,.fd=fd};
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.pNext=&imp,.allocationSize=size,.memoryTypeIndex=type};
    VkDeviceMemory memory;VK(vkAllocateMemory(dev,&ai,0,&memory));VK(vkBindBufferMemory(dev,buf,memory,0));
    VkCommandPoolCreateInfo pi={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,.queueFamilyIndex=q};
    VkCommandPool pool;VK(vkCreateCommandPool(dev,&pi,0,&pool));
    VkCommandBufferAllocateInfo cai={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.commandBufferCount=1,.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY};
    VkCommandBuffer cmd;VK(vkAllocateCommandBuffers(dev,&cai,&cmd));
    VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkSubmitInfo submit={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
    VkMemoryBarrier gpu_host={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT};
    VK(vkBeginCommandBuffer(cmd,&begin));
    VkBufferCopy copy={.srcOffset=4<<20,.dstOffset=(4<<20)+4,.size=4};vkCmdCopyBuffer(cmd,buf,buf,1,&copy);
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&gpu_host,0,0,0,0);
    VK(vkEndCommandBuffer(cmd));VK(vkQueueSubmit(queue,1,&submit,VK_NULL_HANDLE));VK(vkQueueWaitIdle(queue));
    unsigned actual=((uint32_t*)mapping)[(4<<18)+1];
    printf("guest -> imported VkDeviceMemory -> GPU copy -> CPU 0x%08x\n",actual);
    vkDestroyCommandPool(dev,pool,NULL);
    vkDestroyBuffer(dev,buf,NULL);
    vkFreeMemory(dev,memory,NULL);
    vkDestroyDevice(dev,NULL);
    vkDestroyInstance(inst,NULL);
    free(families);
    munmap(mapping,size);
    return actual!=0x771bcafe;
}
