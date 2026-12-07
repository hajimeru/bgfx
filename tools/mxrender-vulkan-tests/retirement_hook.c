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
static PFN_vkCreateFence create_fence;
static VkFence last_a_fence;
static int fence_retry_injected;
static int force_fence_allocation;
static PFN_vkCmdCopyQueryPoolResults query_copy;
static PFN_vkCreateQueryPool create_query_pool;
static PFN_vkGetQueryPoolResults query_results;
static PFN_vkCmdBeginQuery begin_query;
static PFN_vkCmdDraw draw;
static VkQueryPool occlusion_pool;
static unsigned query_error_types;
static unsigned queries_this_frame;
static unsigned draws_this_frame;

void retirement_frame(int n)
{
    if (frame >= 0 && frame < 12 && getenv("RETIREMENT_QUERY_PRESSURE"))
        fprintf(stderr, "RET pressure=%d queries=%u draws=%u\n", frame, queries_this_frame, draws_this_frame);
    queries_this_frame = 0;
    draws_this_frame = 0;
    frame = n;
}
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
    if (a && r == VK_SUCCESS)
        last_a_fence = fence;
    if (a && frame == 11 && r == VK_SUCCESS) teardown_fence = fence;
    if (a && frame == 4 && r == VK_SUCCESS && getenv("RETIREMENT_CLOSE")) {delayed = fence; held_chain = window_a;}
    if (active) fprintf(stderr, "RET frame=%d window=%c present=%d fence=%d ns=%lld\n",frame,a?'A':'B',r,!!fence,ns());
    if (a && !getenv("RETIREMENT_REAL_RESIZE") && !getenv("RETIREMENT_QUERY") && !getenv("RETIREMENT_CLOSE") && !getenv("RETIREMENT_FENCE_OOM")
        && (frame == 3 || frame == 6) && r == VK_SUCCESS)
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
    if (r==VK_SUCCESS && !ci->oldSwapchain &&
        ((frame==6 && getenv("RETIREMENT_REPLACE"))
        || (frame>=6 && ci->surface!=surface_a && !getenv("RETIREMENT_REPLACE") && getenv("RETIREMENT_REOPEN"))))
    {
        window_a=*out;
        surface_a=ci->surface;
        fprintf(stderr,"RET replacement=%d\n",frame);
    }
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
    if (frame == 3 && !timeout && n == 1 && f[0] && f[0] == last_a_fence
        && !fence_retry_injected && getenv("RETIREMENT_FENCE_OOM"))
    {
        force_fence_allocation = 1;
        return VK_TIMEOUT;
    }
    if (frame == 12 && teardown_fence && getenv("RETIREMENT_WAIT_OOM"))
    {
        for (uint32_t j = 0; j < n; ++j)
        {
            if (f[j] != teardown_fence)
                continue;
            // Keep this generation pending through nonblocking collection so shutdown waits on it.
            if (!timeout)
                return VK_TIMEOUT;
            if (teardown_failures < 2)
            {
                ++teardown_failures;
                fprintf(stderr, "RET teardown_wait_oom\n");
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
        }
    }
    if (delayed && !timeout && frame>=4 && frame<=(getenv("RETIREMENT_CLOSE") ? 6 : 5))
        for (uint32_t j=0;j<n;++j) if (f[j]==delayed) { fprintf(stderr,"RET hold=%d\n",frame); return VK_TIMEOUT; }
    return wait_fences(d,n,f,all,timeout);
}
static VkResult status_hook(VkDevice d,VkFence f)
{
    if (teardown_failures==2 && f==teardown_fence) {++teardown_failures;return VK_NOT_READY;}
    return fence_status(d,f);
}
static VkResult create_fence_hook(VkDevice d, const VkFenceCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkFence* fence)
{
    if (force_fence_allocation && frame == 3 && !info->flags)
    {
        force_fence_allocation = 0;
        fence_retry_injected = 1;
        fprintf(stderr, "RET create_present_fence=%d result=%d\n", frame, VK_ERROR_OUT_OF_HOST_MEMORY);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return create_fence(d, info, allocator, fence);
}
static VkResult idle_hook(VkDevice d)
{
    long long start=ns(); VkResult r=idle(d);
    fprintf(stderr,"RET idle=%d ns=%lld\n",frame,ns()-start); return r;
}
static void query_copy_hook(VkCommandBuffer commands, VkQueryPool pool, uint32_t first,
    uint32_t count, VkBuffer dst, VkDeviceSize offset, VkDeviceSize stride, VkQueryResultFlags flags)
{
    if (frame >= 0 && getenv("RETIREMENT_QUERY") && (flags & VK_QUERY_RESULT_WAIT_BIT))
        fprintf(stderr, "RET query_wait=%d count=%u\n", frame, count);
    query_copy(commands, pool, first, count, dst, offset, stride, flags);
}

static VkResult query_results_hook(VkDevice device, VkQueryPool pool, uint32_t first,
    uint32_t count, size_t size, void* data, VkDeviceSize stride, VkQueryResultFlags flags)
{
    if (getenv("RETIREMENT_QUERY"))
    {
        const unsigned kind = pool == occlusion_pool ? 1 : 2;
        if (flags & VK_QUERY_RESULT_WAIT_BIT)
            fprintf(stderr, "RET query_wait=%d count=%u\n", frame, count);
        if (frame < 5 || (frame == 5 && (query_error_types & kind)))
        {
            fprintf(stderr, "RET query_poll=%d result=%d\n", frame, VK_NOT_READY);
            return VK_NOT_READY;
        }
        if (frame == 5)
        {
            query_error_types |= kind;
            fprintf(stderr, "RET query_poll=%d result=%d type=%s\n", frame,
                VK_ERROR_OUT_OF_HOST_MEMORY, kind == 1 ? "occlusion" : "timer");
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
    }
    return query_results(device, pool, first, count, size, data, stride, flags);
}

static VkResult create_query_pool_hook(VkDevice d, const VkQueryPoolCreateInfo* info,
    const VkAllocationCallbacks* allocator, VkQueryPool* pool)
{
    const VkResult result = create_query_pool(d, info, allocator, pool);
    if (result == VK_SUCCESS && info->queryType == VK_QUERY_TYPE_OCCLUSION)
        occlusion_pool = *pool;
    return result;
}

static void begin_query_hook(VkCommandBuffer command, VkQueryPool pool, uint32_t slot, VkQueryControlFlags flags)
{
    if (pool == occlusion_pool)
        ++queries_this_frame;
    begin_query(command, pool, slot, flags);
}

static void draw_hook(VkCommandBuffer command, uint32_t count, uint32_t instances, uint32_t first, uint32_t first_instance)
{
    ++draws_this_frame;
    draw(command, count, instances, first, first_instance);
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
    HOOK(vkCreateFence,create_fence,create_fence_hook)
    HOOK(vkCreateSwapchainKHR,create_chain,create_hook)
    HOOK(vkDestroySwapchainKHR,destroy_chain,destroy_hook)
    HOOK(vkCmdCopyQueryPoolResults,query_copy,query_copy_hook)
    HOOK(vkCreateQueryPool,create_query_pool,create_query_pool_hook)
    HOOK(vkGetQueryPoolResults,query_results,query_results_hook)
    HOOK(vkCmdBeginQuery,begin_query,begin_query_hook)
    HOOK(vkCmdDraw,draw,draw_hook)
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
