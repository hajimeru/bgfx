#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static PFN_vkGetDeviceProcAddr get_device_proc;
static PFN_vkCreateImage create_image;
static PFN_vkDestroyImage destroy_image;
static PFN_vkGetImageMemoryRequirements get_requirements;
static PFN_vkAllocateMemory allocate_memory;
static PFN_vkCreateSwapchainKHR create_swapchain;
static PFN_vkQueuePresentKHR queue_present;
static VkImage failed_image;
static VkDeviceSize failed_image_memory_size;
static VkSwapchainKHR swapchains[2];
static unsigned swapchain_count;

static int armed(const char* mode)
{
    const char* value = getenv("MXR_VK_TEXTURE_FAULT");
    return value && strcmp(value, mode) == 0;
}

static VkResult create_image_hook(VkDevice device, const VkImageCreateInfo* info,
                                  const VkAllocationCallbacks* allocator, VkImage* image)
{
    const int target = info->extent.width == 13 && info->extent.height == 11
        && info->usage == (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
            | VK_IMAGE_USAGE_SAMPLED_BIT);
    if (target && armed("create"))
    {
        fputs("TEXTURE_TEST failure=vkCreateImage result=-2\n", stderr);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    const VkResult result = create_image(device, info, allocator, image);
    if (result == VK_SUCCESS && target && armed("allocate"))
        failed_image = *image;
    return result;
}

static void destroy_image_hook(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator)
{
    if (image && image == failed_image)
    {
        fputs("TEXTURE_TEST destroy-failed-image\n", stderr);
        failed_image = VK_NULL_HANDLE;
        failed_image_memory_size = 0;
    }
    destroy_image(device, image, allocator);
}

static void get_requirements_hook(VkDevice device, VkImage image, VkMemoryRequirements* requirements)
{
    if (!image)
    {
        fputs("TEXTURE_TEST invalid-requirements\n", stderr);
        abort();
    }
    get_requirements(device, image, requirements);
    if (image == failed_image)
        failed_image_memory_size = requirements->size;
}

static VkResult allocate_memory_hook(VkDevice device, const VkMemoryAllocateInfo* info,
                                     const VkAllocationCallbacks* allocator, VkDeviceMemory* memory)
{
    if (armed("allocate") && failed_image && info->allocationSize == failed_image_memory_size)
    {
        fputs("TEXTURE_TEST failure=vkAllocateMemory result=-2\n", stderr);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    return allocate_memory(device, info, allocator, memory);
}

static VkResult create_swapchain_hook(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                      const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
    const VkResult result = create_swapchain(device, info, allocator, swapchain);
    if (result == VK_SUCCESS && swapchain_count < 2)
        swapchains[swapchain_count++] = *swapchain;
    return result;
}

static VkResult queue_present_hook(VkQueue queue, const VkPresentInfoKHR* info)
{
    const VkResult result = queue_present(queue, info);
    if (result == VK_SUCCESS && getenv("MXR_VK_TEXTURE_FRAME"))
        for (uint32_t i = 0; i < info->swapchainCount; ++i)
            for (unsigned j = 0; j < swapchain_count; ++j)
                if (info->pSwapchains[i] == swapchains[j])
                    fprintf(stderr, "TEXTURE_TEST present=%c\n", 'a' + j);
    return result;
}

static PFN_vkVoidFunction get_device_proc_hook(VkDevice device, const char* name)
{
    PFN_vkVoidFunction proc = get_device_proc(device, name);
    if (!proc)
        return NULL;
#define WRAP(symbol, slot) if (strcmp(name, #symbol) == 0) { slot = (PFN_##symbol)proc; return (PFN_vkVoidFunction)slot##_hook; }
    WRAP(vkCreateImage, create_image)
    WRAP(vkDestroyImage, destroy_image)
    WRAP(vkGetImageMemoryRequirements, get_requirements)
    WRAP(vkAllocateMemory, allocate_memory)
    WRAP(vkCreateSwapchainKHR, create_swapchain)
    WRAP(vkQueuePresentKHR, queue_present)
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
