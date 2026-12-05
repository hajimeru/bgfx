#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static PFN_vkGetDeviceProcAddr get_device_proc;
static PFN_vkEndCommandBuffer end_commands;
static PFN_vkCreateSemaphore create_semaphore;
static PFN_vkCreateFramebuffer create_framebuffer;
static PFN_vkCreateImage create_image;
static PFN_vkCreateBuffer create_buffer;
static PFN_vkMapMemory map_memory;
static PFN_vkCreateSwapchainKHR create_swapchain;
static PFN_vkQueueSubmit queue_submit;
static PFN_vkQueuePresentKHR queue_present;
static PFN_vkDeviceWaitIdle device_wait_idle;
static PFN_vkWaitForFences wait_for_fences;
static VkDevice device;
static VkFence failed_submit_fence;
static int semaphore_calls;
static unsigned failed_submits;
static VkSurfaceKHR surfaces[8];
static unsigned surface_count;
static struct Swapchain
{
    VkSwapchainKHR handle;
    unsigned surface;
} swapchains[256];
static unsigned swapchain_count;

static int armed(const char* operation)
{
    const char* mode = getenv("MXR_VK_TEST_FAULT");
    return mode && strcmp(mode, operation) == 0;
}

static VkResult fail(const char* operation, VkResult result)
{
    fprintf(stderr, "VK_TEST failure=%s result=%d\n", operation, result);
    unsetenv("MXR_VK_TEST_FAULT");
    return result;
}

static VkResult end_commands_hook(VkCommandBuffer command_buffer)
{
    if (armed("end"))
        return fail("vkEndCommandBuffer", VK_ERROR_OUT_OF_HOST_MEMORY);
    return end_commands(command_buffer);
}

static VkResult create_semaphore_hook(VkDevice handle, const VkSemaphoreCreateInfo* info,
                                     const VkAllocationCallbacks* allocator, VkSemaphore* result)
{
    if ((armed("semaphore-first") || armed("semaphore-second"))
        && ++semaphore_calls == (armed("semaphore-first") ? 1 : 2))
        return fail("vkCreateSemaphore", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_semaphore(handle, info, allocator, result);
}

static VkResult create_framebuffer_hook(VkDevice handle, const VkFramebufferCreateInfo* info,
                                       const VkAllocationCallbacks* allocator, VkFramebuffer* result)
{
    if (armed("framebuffer"))
        return fail("vkCreateFramebuffer", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_framebuffer(handle, info, allocator, result);
}

static VkResult create_image_hook(VkDevice handle, const VkImageCreateInfo* info,
                                 const VkAllocationCallbacks* allocator, VkImage* result)
{
    if (armed("attachment") && (info->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return fail("vkCreateImage", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_image(handle, info, allocator, result);
}

static VkResult create_buffer_hook(VkDevice handle, const VkBufferCreateInfo* info,
                                  const VkAllocationCallbacks* allocator, VkBuffer* result)
{
    if (armed("shot-buffer") && info->usage == (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return fail("vkCreateBuffer", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_buffer(handle, info, allocator, result);
}

static VkResult map_memory_hook(VkDevice handle, VkDeviceMemory memory, VkDeviceSize offset,
                               VkDeviceSize size, VkMemoryMapFlags flags, void** data)
{
    if (armed("shot-map"))
        return fail("vkMapMemory", VK_ERROR_MEMORY_MAP_FAILED);
    return map_memory(handle, memory, offset, size, flags, data);
}

static VkResult create_swapchain_hook(VkDevice handle, const VkSwapchainCreateInfoKHR* info,
                                     const VkAllocationCallbacks* allocator, VkSwapchainKHR* result)
{
    const VkResult status = create_swapchain(handle, info, allocator, result);
    if (status == VK_SUCCESS)
    {
        unsigned surface = 0;
        while (surface < surface_count && surfaces[surface] != info->surface)
            ++surface;
        if (surface == surface_count && surface_count < sizeof(surfaces) / sizeof(surfaces[0]))
            surfaces[surface_count++] = info->surface;
        if (swapchain_count < sizeof(swapchains) / sizeof(swapchains[0]))
            swapchains[swapchain_count++] = (struct Swapchain){ *result, surface + 1 };
    }
    return status;
}

static VkResult wait_for_fences_hook(VkDevice handle, uint32_t count, const VkFence* fences,
                                    VkBool32 all, uint64_t timeout)
{
    for (uint32_t i = 0; i < count; ++i)
    {
        if (failed_submit_fence && failed_submit_fence == fences[i])
        {
            fprintf(stderr, "VK_TEST wait_on_unsubmitted_fence\n");
            return VK_ERROR_DEVICE_LOST;
        }
    }
    return wait_for_fences(handle, count, fences, all, timeout);
}

static VkResult queue_submit_hook(VkQueue queue, uint32_t count, const VkSubmitInfo* info, VkFence fence)
{
    if (armed("submit"))
    {
        failed_submit_fence = fence;
        return fail("vkQueueSubmit", VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    if (armed("submit-repeat"))
    {
        failed_submit_fence = fence;
        if (++failed_submits == 2)
            return fail("vkQueueSubmit", VK_ERROR_OUT_OF_HOST_MEMORY);
        fprintf(stderr, "VK_TEST failure=vkQueueSubmit result=%d\n", VK_ERROR_OUT_OF_HOST_MEMORY);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (armed("lost"))
    {
        failed_submit_fence = fence;
        // The real driver stays usable during this test, so finish earlier real work.
        device_wait_idle(device);
        return fail("vkQueueSubmit", VK_ERROR_DEVICE_LOST);
    }
    const VkResult result = queue_submit(queue, count, info, fence);
    if (result == VK_SUCCESS && fence == failed_submit_fence)
        failed_submit_fence = VK_NULL_HANDLE;
    if (result == VK_SUCCESS)
        fprintf(stderr, "VK_TEST submit=success\n");
    return result;
}

static VkResult queue_present_hook(VkQueue queue, const VkPresentInfoKHR* info)
{
    const VkResult result = queue_present(queue, info);
    for (uint32_t i = 0; i < info->swapchainCount; ++i)
    {
        unsigned surface = 0;
        for (unsigned j = swapchain_count; j != 0; --j)
        {
            if (swapchains[j - 1].handle == info->pSwapchains[i])
            {
                surface = swapchains[j - 1].surface;
                break;
            }
        }
        fprintf(stderr, "VK_TEST present=%d surface=%u\n", result, surface);
    }
    return result;
}

static VkResult device_wait_idle_hook(VkDevice handle)
{
    fprintf(stderr, "VK_TEST device_wait_idle\n");
    return device_wait_idle(handle);
}

static PFN_vkVoidFunction get_device_proc_hook(VkDevice handle, const char* name)
{
    device = handle;
    PFN_vkVoidFunction proc = get_device_proc(handle, name);
    if (!proc)
        return NULL;
#define WRAP(symbol, slot) if (strcmp(name, #symbol) == 0) { slot = (PFN_##symbol)proc; return (PFN_vkVoidFunction)slot##_hook; }
    WRAP(vkEndCommandBuffer, end_commands)
    WRAP(vkCreateSemaphore, create_semaphore)
    WRAP(vkCreateFramebuffer, create_framebuffer)
    WRAP(vkCreateImage, create_image)
    WRAP(vkCreateBuffer, create_buffer)
    WRAP(vkMapMemory, map_memory)
    WRAP(vkCreateSwapchainKHR, create_swapchain)
    WRAP(vkWaitForFences, wait_for_fences)
    WRAP(vkQueueSubmit, queue_submit)
    WRAP(vkQueuePresentKHR, queue_present)
    WRAP(vkDeviceWaitIdle, device_wait_idle)
#undef WRAP
    return proc;
}

void* dlsym(void* library, const char* name)
{
    void* (*real_dlsym)(void*, const char*) = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    void* proc = real_dlsym(library, name);
    if (proc && strcmp(name, "vkGetDeviceProcAddr") == 0)
    {
        get_device_proc = (PFN_vkGetDeviceProcAddr)proc;
        return get_device_proc_hook;
    }
    return proc;
}
