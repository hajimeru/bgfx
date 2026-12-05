#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static PFN_vkGetDeviceProcAddr device_proc;
static PFN_vkGetInstanceProcAddr instance_proc;
static PFN_vkGetPhysicalDeviceFeatures2KHR features;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR caps;
static VkSurfaceKHR surface_a;
static VkSwapchainKHR held_chain;
static PFN_vkDestroySwapchainKHR destroy_chain;
static PFN_vkQueuePresentKHR present;
static PFN_vkDeviceWaitIdle idle;
static PFN_vkWaitForFences wait_fences;
static PFN_vkCreateSwapchainKHR create_chain;
static VkSwapchainKHR window_a;
static VkFence delayed;
static int frame = -1;
static VkFence teardown_fence;
static unsigned teardown_failures;
static PFN_vkGetFenceStatus fence_status;

void retirement_frame(int n) { frame = n; }
static long long ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (long long)t.tv_sec*1000000000LL+t.tv_nsec; }

static VkResult present_hook(VkQueue q, const VkPresentInfoKHR* info)
{
    const int active = frame >= 0 && frame < 12;
    if (active && !window_a) window_a = info->pSwapchains[0];
    const int a = window_a == info->pSwapchains[0];
    const VkBaseInStructure* next = (const VkBaseInStructure*)info->pNext;
    VkFence fence = VK_NULL_HANDLE;
    for (; next; next=next->pNext)
        if (next->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT)
            fence = ((const VkSwapchainPresentFenceInfoEXT*)next)->pFences[0];
    if (a && frame==3 && getenv("RETIREMENT_OOM")) { fprintf(stderr,"RET unqueued=3\n"); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    VkResult r = present(q, info);
    if (a && frame == 11 && r == VK_SUCCESS) teardown_fence = fence;
    if (active) fprintf(stderr, "RET frame=%d window=%c present=%d fence=%d ns=%lld\n",frame,a?'A':'B',r,!!fence,ns());
    if (a && !getenv("RETIREMENT_REAL_RESIZE") && (frame == 3 || frame == 6) && r == VK_SUCCESS)
    {
        if (frame == 3) {delayed = fence; held_chain = window_a;}
        if (frame == 3 && getenv("RETIREMENT_SURFACE_LOST")) return VK_ERROR_SURFACE_LOST_KHR;
        return VK_ERROR_OUT_OF_DATE_KHR; // Presentation and its synchronization were really enqueued.
    }
    return r;
}
static VkResult create_hook(VkDevice d,const VkSwapchainCreateInfoKHR* ci,const VkAllocationCallbacks* ac,VkSwapchainKHR* out)
{
    VkResult r=create_chain(d,ci,ac,out);
    if (r==VK_SUCCESS && ((ci->oldSwapchain && ci->oldSwapchain==window_a)
        || (frame==4 && getenv("RETIREMENT_SURFACE_LOST"))))
    {
        window_a=*out; surface_a=ci->surface;
        if (getenv("RETIREMENT_API_RESIZE"))
            fprintf(stderr,"RET resize=%d extent=%ux%u\n",frame,ci->imageExtent.width,ci->imageExtent.height);
    }
    return r;
}
static void destroy_hook(VkDevice d,VkSwapchainKHR chain,const VkAllocationCallbacks* ac)
{
    if (chain == held_chain) {fprintf(stderr,"RET destroyed=%d\n",frame); held_chain=VK_NULL_HANDLE;}
    destroy_chain(d,chain,ac);
}
static VkResult caps_hook(VkPhysicalDevice d,VkSurfaceKHR surface,VkSurfaceCapabilitiesKHR* result)
{
    VkResult r=caps(d,surface,result);
    if (r==VK_SUCCESS && surface==surface_a && frame==7 && getenv("RETIREMENT_ZERO"))
    {
        result->currentExtent.width=0;
        result->currentExtent.height=0;
        fprintf(stderr,"RET zero=7\n");
    }
    return r;
}
static VkResult wait_hook(VkDevice d,uint32_t n,const VkFence* f,VkBool32 all,uint64_t timeout)
{
    if (frame==12 && timeout && teardown_failures < 2 && getenv("RETIREMENT_WAIT_OOM"))
        for (uint32_t j=0;j<n;++j) if (f[j] && f[j]==teardown_fence)
        {++teardown_failures;fprintf(stderr,"RET teardown_wait_oom\n"); return VK_ERROR_OUT_OF_HOST_MEMORY;}
    if (delayed && !timeout && frame>=4 && frame<=5)
        for (uint32_t j=0;j<n;++j) if (f[j]==delayed) { fprintf(stderr,"RET hold=%d\n",frame); return VK_TIMEOUT; }
    return wait_fences(d,n,f,all,timeout);
}
static VkResult status_hook(VkDevice d,VkFence f)
{
    if (teardown_failures==2 && f==teardown_fence) {++teardown_failures;return VK_NOT_READY;}
    return fence_status(d,f);
}
static VkResult idle_hook(VkDevice d)
{
    long long start=ns(); VkResult r=idle(d);
    fprintf(stderr,"RET idle=%d ns=%lld\n",frame,ns()-start); return r;
}
static PFN_vkVoidFunction proc_hook(VkDevice d,const char* name)
{
    PFN_vkVoidFunction fn=device_proc(d,name);
    if (!fn) return NULL;
#define HOOK(n,slot,replacement) if(!strcmp(name,#n)){slot=(PFN_##n)fn;return(PFN_vkVoidFunction)replacement;}
    HOOK(vkQueuePresentKHR,present,present_hook)
    HOOK(vkDeviceWaitIdle,idle,idle_hook)
    HOOK(vkWaitForFences,wait_fences,wait_hook)
    HOOK(vkGetFenceStatus,fence_status,status_hook)
    HOOK(vkCreateSwapchainKHR,create_chain,create_hook)
    HOOK(vkDestroySwapchainKHR,destroy_chain,destroy_hook)
    return fn;
}

static void features_hook(VkPhysicalDevice d, VkPhysicalDeviceFeatures2* fs)
{
    features(d,fs);
    if (!getenv("RETIREMENT_DISABLE")) return;
    for (VkBaseOutStructure* n=fs->pNext;n;n=n->pNext)
        if (n->sType==VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT)
            ((VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT*)n)->swapchainMaintenance1=VK_FALSE;
}
static PFN_vkVoidFunction instance_hook(VkInstance i,const char* name)
{
    PFN_vkVoidFunction fn=instance_proc(i,name);
    if (fn && !strcmp(name,"vkGetPhysicalDeviceFeatures2KHR")){features=(PFN_vkGetPhysicalDeviceFeatures2KHR)fn;return(PFN_vkVoidFunction)features_hook;}
    if (fn && !strcmp(name,"vkGetPhysicalDeviceSurfaceCapabilitiesKHR")){caps=(PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)fn;return(PFN_vkVoidFunction)caps_hook;}
    return fn;
}
void* dlsym(void* lib,const char* name)
{
    void* (*real)(void*,const char*)=dlvsym(RTLD_NEXT,"dlsym","GLIBC_2.2.5");
    void* fn=real(lib,name);
    if(fn && !strcmp(name,"vkGetInstanceProcAddr")){instance_proc=(PFN_vkGetInstanceProcAddr)fn;return instance_hook;}
    if(fn && !strcmp(name,"vkGetDeviceProcAddr")){device_proc=(PFN_vkGetDeviceProcAddr)fn;return proc_hook;}
    return fn;
}
