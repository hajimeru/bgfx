#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static PFN_vkGetDeviceProcAddr get_device_proc;
static PFN_vkCreateBuffer create_buffer;
static PFN_vkDestroyBuffer destroy_buffer;
static PFN_vkGetBufferMemoryRequirements buffer_requirements;
static PFN_vkAllocateMemory allocate_memory;
static PFN_vkBindBufferMemory bind_memory;
static PFN_vkMapMemory map_memory;
static PFN_vkCmdCopyBuffer copy_buffer;
static PFN_vkCreateSwapchainKHR create_swapchain;
static PFN_vkQueuePresentKHR queue_present;
static VkBuffer target;
static VkBuffer staging;
static VkDeviceMemory staging_memory;
static VkDeviceSize target_memory_size;
static VkSwapchainKHR chains[2];
static unsigned chain_count;

static int armed(const char* mode)
{
    const char* selected = getenv("MXR_VK_BUFFER_FAULT");
    return selected && strcmp(selected, mode) == 0;
}

static VkResult fail(const char* operation, VkResult result)
{
    fprintf(stderr, "BUFFER_TEST failure=%s result=%d\n", operation, result);
    return result;
}

static VkResult create_buffer_hook(VkDevice device, const VkBufferCreateInfo* info,
                                   const VkAllocationCallbacks* allocator, VkBuffer* buffer)
{
    const char* kind = getenv("MXR_VK_BUFFER_KIND");
    const int upload = (armed("staging") || armed("map")) && info->size > (16 << 20)
        && info->usage == (VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const int selected = kind && (strstr(kind, "vertex") ? info->usage & VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                                       : info->usage & VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    if (selected && armed("create"))
        return fail("vkCreateBuffer", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    if (upload && armed("staging"))
        return fail("vkCreateBuffer(staging)", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    const VkResult result = create_buffer(device, info, allocator, buffer);
    if (result == VK_SUCCESS && selected)
        target = *buffer;
    if (result == VK_SUCCESS && upload)
        staging = *buffer;
    return result;
}

static void destroy_buffer_hook(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* allocator)
{
    if (buffer && buffer == target)
    {
        fputs("BUFFER_TEST destroy-target\n", stderr);
        target = VK_NULL_HANDLE;
    }
    if (buffer && buffer == staging)
    {
        fputs("BUFFER_TEST destroy-staging\n", stderr);
        staging = VK_NULL_HANDLE;
    }
    destroy_buffer(device, buffer, allocator);
}

static void buffer_requirements_hook(VkDevice device, VkBuffer buffer, VkMemoryRequirements* requirements)
{
    if (buffer == VK_NULL_HANDLE)
    {
        fputs("BUFFER_TEST invalid-requirements\n", stderr);
        abort();
    }
    buffer_requirements(device, buffer, requirements);
    if (buffer == target)
        target_memory_size = requirements->size;
}

static VkResult allocate_memory_hook(VkDevice device, const VkMemoryAllocateInfo* info,
                                     const VkAllocationCallbacks* allocator, VkDeviceMemory* memory)
{
    if (armed("allocate") && target && info->allocationSize == target_memory_size)
        return fail("vkAllocateMemory", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    return allocate_memory(device, info, allocator, memory);
}

static VkResult bind_memory_hook(VkDevice device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
    if (target == buffer && armed("bind"))
        return fail("vkBindBufferMemory", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    if (staging == buffer)
        staging_memory = memory;
    return bind_memory(device, buffer, memory, offset);
}

static VkResult map_memory_hook(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                VkDeviceSize size, VkMemoryMapFlags flags, void** data)
{
    if (memory == staging_memory && armed("map"))
    {
        staging_memory = VK_NULL_HANDLE;
        return fail("vkMapMemory", VK_ERROR_MEMORY_MAP_FAILED);
    }
    return map_memory(device, memory, offset, size, flags, data);
}

static void copy_buffer_hook(VkCommandBuffer commands, VkBuffer source, VkBuffer destination,
                             uint32_t count, const VkBufferCopy* regions)
{
    if (destination == target && getenv("MXR_VK_BUFFER_FAULT"))
        fputs("BUFFER_TEST unexpected-copy\n", stderr);
    copy_buffer(commands, source, destination, count, regions);
}

static VkResult create_swapchain_hook(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                      const VkAllocationCallbacks* allocator, VkSwapchainKHR* swapchain)
{
    const VkResult result = create_swapchain(device, info, allocator, swapchain);
    if (result == VK_SUCCESS && chain_count < 2)
        chains[chain_count++] = *swapchain;
    return result;
}

static VkResult queue_present_hook(VkQueue queue, const VkPresentInfoKHR* info)
{
    const VkResult result = queue_present(queue, info);
    const char* frame = getenv("MXR_VK_BUFFER_FRAME");
    if (frame && result == VK_SUCCESS)
        for (uint32_t i = 0; i < info->swapchainCount; ++i)
            for (unsigned j = 0; j < chain_count; ++j)
                if (info->pSwapchains[i] == chains[j])
                    fprintf(stderr, "BUFFER_TEST present frame=%s window=%c\n", frame, 'a' + j);
    return result;
}

static PFN_vkVoidFunction get_device_proc_hook(VkDevice device, const char* name)
{
    PFN_vkVoidFunction proc = get_device_proc(device, name);
    if (!proc)
        return NULL;
#define WRAP(symbol, slot) if (strcmp(name, #symbol) == 0) { slot = (PFN_##symbol)proc; return (PFN_vkVoidFunction)slot##_hook; }
    WRAP(vkCreateBuffer, create_buffer)
    WRAP(vkDestroyBuffer, destroy_buffer)
    WRAP(vkGetBufferMemoryRequirements, buffer_requirements)
    WRAP(vkAllocateMemory, allocate_memory)
    WRAP(vkBindBufferMemory, bind_memory)
    WRAP(vkMapMemory, map_memory)
    WRAP(vkCmdCopyBuffer, copy_buffer)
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
