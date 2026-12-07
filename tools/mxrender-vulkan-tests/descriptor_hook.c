#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

static PFN_vkGetDeviceProcAddr get_device_proc;
static PFN_vkAllocateDescriptorSets allocate_sets;
static PFN_vkCreateDescriptorPool create_pool;
static PFN_vkDestroyDescriptorPool destroy_pool;
static PFN_vkResetDescriptorPool reset_pool;
static PFN_vkUpdateDescriptorSets update_sets;
static PFN_vkCmdBindDescriptorSets bind_sets;
static PFN_vkCmdDraw draw;
static PFN_vkCmdDrawIndexed draw_indexed;
static PFN_vkCmdDispatch dispatch;
static PFN_vkQueuePresentKHR present;
static PFN_vkCreateShaderModule create_shader;
static PFN_vkCreatePipelineLayout create_pipeline_layout;
static PFN_vkCreatePipelineCache create_pipeline_cache;
static PFN_vkCreateGraphicsPipelines create_graphics;
static PFN_vkCreateComputePipelines create_compute;
static PFN_vkCmdBindPipeline bind_pipeline;
static unsigned failures;
static unsigned live_pools;

static int armed(const char* operation)
{
    const char* mode = getenv("MXR_VK_DESCRIPTOR_FAILURE");
    return mode && strcmp(mode, operation) == 0;
}

static VkResult fail(const char* operation, VkResult result)
{
    fprintf(stderr, "DESC_TEST fault=%s result=%d\n", operation, result);
    return result;
}

static int fail_pipeline_operation(const char* operation)
{
    if (failures || !armed(operation))
        return 0;
    ++failures;
    return 1;
}

static VkResult create_shader_hook(VkDevice device, const VkShaderModuleCreateInfo* info,
                                  const VkAllocationCallbacks* allocator, VkShaderModule* shader)
{
    if (fail_pipeline_operation("shader"))
        return fail("shader", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_shader(device, info, allocator, shader);
}

static VkResult create_pipeline_layout_hook(VkDevice device, const VkPipelineLayoutCreateInfo* info,
                                           const VkAllocationCallbacks* allocator, VkPipelineLayout* layout)
{
    if (fail_pipeline_operation("layout"))
        return fail("layout", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_pipeline_layout(device, info, allocator, layout);
}

static VkResult create_pipeline_cache_hook(VkDevice device, const VkPipelineCacheCreateInfo* info,
                                          const VkAllocationCallbacks* allocator, VkPipelineCache* cache)
{
    if (fail_pipeline_operation("cache"))
        return fail("cache", VK_ERROR_OUT_OF_HOST_MEMORY);
    return create_pipeline_cache(device, info, allocator, cache);
}

static VkResult create_graphics_hook(VkDevice device, VkPipelineCache cache, uint32_t count,
                                    const VkGraphicsPipelineCreateInfo* infos,
                                    const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
{
    if (fail_pipeline_operation("pipeline"))
    {
        memset(pipelines, 0, count * sizeof(*pipelines));
        return fail("pipeline", VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    return create_graphics(device, cache, count, infos, allocator, pipelines);
}

static VkResult create_compute_hook(VkDevice device, VkPipelineCache cache, uint32_t count,
                                   const VkComputePipelineCreateInfo* infos,
                                   const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
{
    if (fail_pipeline_operation("pipeline"))
    {
        memset(pipelines, 0, count * sizeof(*pipelines));
        return fail("pipeline", VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    return create_compute(device, cache, count, infos, allocator, pipelines);
}

static void bind_pipeline_hook(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline pipeline)
{
    if (!pipeline)
    {
        fprintf(stderr, "DESC_TEST invalid-pipeline\n");
        abort();
    }
    bind_pipeline(cmd, point, pipeline);
}

static VkResult allocate_sets_hook(VkDevice device, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* sets)
{
    if (armed("limit") || (failures == 0 && (armed("pool") || armed("fragmented") || armed("create") || armed("retry"))))
    {
        ++failures;
        return fail("allocate", armed("fragmented") ? VK_ERROR_FRAGMENTED_POOL : VK_ERROR_OUT_OF_POOL_MEMORY);
    }
    if ((failures == 0 && (armed("other") || armed("reuse"))) || (failures == 1 && armed("retry")))
    {
        ++failures;
        return fail("allocate", VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    return allocate_sets(device, info, sets);
}

static VkResult create_pool_hook(VkDevice device, const VkDescriptorPoolCreateInfo* info, const VkAllocationCallbacks* allocator, VkDescriptorPool* pool)
{
    if (armed("create"))
        return fail("create", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    const VkResult result = create_pool(device, info, allocator, pool);
    if (result == VK_SUCCESS)
        ++live_pools;
    if (getenv("MXR_VK_DESCRIPTOR_FRAME"))
        fprintf(stderr, "DESC_TEST pool=%d\n", result);
    return result;
}

static void destroy_pool_hook(VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks* allocator)
{
    if (pool)
        --live_pools;
    destroy_pool(device, pool, allocator);
}

static VkResult reset_pool_hook(VkDevice device, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
    if (failures == 0 && armed("reset"))
    {
        ++failures;
        return fail("reset", VK_ERROR_UNKNOWN);
    }
    return reset_pool(device, pool, flags);
}

__attribute__((destructor)) static void report_pools(void)
{
    if (get_device_proc)
        fprintf(stderr, "DESC_TEST live-pools=%u\n", live_pools);
}

static void update_sets_hook(VkDevice device, uint32_t count, const VkWriteDescriptorSet* writes,
                             uint32_t copies, const VkCopyDescriptorSet* copy)
{
    for (uint32_t index = 0; index < count; ++index)
        if (!writes[index].dstSet)
        {
            fprintf(stderr, "DESC_TEST invalid-update\n");
            abort();
        }
    update_sets(device, count, writes, copies, copy);
}

static void bind_sets_hook(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
                           uint32_t first, uint32_t count, const VkDescriptorSet* sets,
                           uint32_t offsets, const uint32_t* dynamic_offsets)
{
    for (uint32_t index = 0; index < count; ++index)
        if (!sets[index])
        {
            fprintf(stderr, "DESC_TEST invalid-bind\n");
            abort();
        }
    bind_sets(cmd, point, layout, first, count, sets, offsets, dynamic_offsets);
}

static void draw_hook(VkCommandBuffer cmd, uint32_t vertices, uint32_t instances, uint32_t vertex, uint32_t instance)
{
    if (getenv("MXR_VK_DESCRIPTOR_FRAME"))
        fprintf(stderr, "DESC_TEST draw\n");
    draw(cmd, vertices, instances, vertex, instance);
}

static void draw_indexed_hook(VkCommandBuffer cmd, uint32_t count, uint32_t instances, uint32_t first, int32_t vertex, uint32_t instance)
{
    if (getenv("MXR_VK_DESCRIPTOR_FRAME"))
        fprintf(stderr, "DESC_TEST draw-indexed\n");
    draw_indexed(cmd, count, instances, first, vertex, instance);
}

static void dispatch_hook(VkCommandBuffer cmd, uint32_t x, uint32_t y, uint32_t z)
{
    if (getenv("MXR_VK_DESCRIPTOR_FRAME"))
        fprintf(stderr, "DESC_TEST dispatch\n");
    dispatch(cmd, x, y, z);
}

static VkResult present_hook(VkQueue queue, const VkPresentInfoKHR* info)
{
    const VkResult result = present(queue, info);
    if (getenv("MXR_VK_DESCRIPTOR_FRAME"))
        fprintf(stderr, "DESC_TEST present=%d\n", result);
    return result;
}

static PFN_vkVoidFunction get_device_proc_hook(VkDevice device, const char* name)
{
    PFN_vkVoidFunction proc = get_device_proc(device, name);
    if (!proc)
        return proc;
#define WRAP(symbol, slot) if (strcmp(name, #symbol) == 0) { slot = (PFN_##symbol)proc; return (PFN_vkVoidFunction)slot##_hook; }
    WRAP(vkAllocateDescriptorSets, allocate_sets)
    WRAP(vkCreateDescriptorPool, create_pool)
    WRAP(vkDestroyDescriptorPool, destroy_pool)
    WRAP(vkResetDescriptorPool, reset_pool)
    WRAP(vkUpdateDescriptorSets, update_sets)
    WRAP(vkCmdBindDescriptorSets, bind_sets)
    WRAP(vkCmdDraw, draw)
    WRAP(vkCmdDrawIndexed, draw_indexed)
    WRAP(vkCmdDispatch, dispatch)
    WRAP(vkQueuePresentKHR, present)
    WRAP(vkCreateShaderModule, create_shader)
    WRAP(vkCreatePipelineLayout, create_pipeline_layout)
    WRAP(vkCreatePipelineCache, create_pipeline_cache)
    WRAP(vkCreateGraphicsPipelines, create_graphics)
    WRAP(vkCreateComputePipelines, create_compute)
    WRAP(vkCmdBindPipeline, bind_pipeline)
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
