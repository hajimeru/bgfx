#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <EGL/egl.h>
#include <GL/glcorearb.h>

static PFNGLUNIFORM4FPROC uniform4f;
static PFNGLUNIFORM4FVPROC uniform4fv;
static PFNGLBINDTEXTUREPROC bind_texture;
static PFNGLBINDSAMPLERPROC bind_sampler;
static PFNGLSAMPLERPARAMETERIPROC sampler_parameter_i;
static PFNGLTEXTUREVIEWPROC texture_view;
static PFNGLDISPATCHCOMPUTEPROC dispatch_compute;
static PFNGLBUFFERDATAPROC buffer_data;
static PFNGLBUFFERSUBDATAPROC buffer_sub_data;
static PFNEGLCREATEWINDOWSURFACEPROC create_window_surface;
static PFNEGLSWAPBUFFERSPROC swap_buffers;
static struct { EGLSurface surface; unsigned long window; } surfaces[16];
static unsigned surface_count;
static const char* operation;
static int target_binding;
static int injected;

void mxrDrawIsolationArm(const char* mode)
{
    operation = mode;
    target_binding = 0;
    injected = 0;
}

static int uniform_fault(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (!operation || injected || x != 1.0f || y != 0.0f || z != 1.0f || w != 1.0f)
        return 0;
    if (strncmp(operation, "texture", 7) == 0 || strncmp(operation, "sampler", 7) == 0)
    {
        target_binding = 1;
        return 0;
    }
    const char* fault = strncmp(operation, "compute-", 8) == 0 ? operation + 8 : operation;
    if (strncmp(fault, "uniform", 7) != 0)
        return 0;
    injected = 1;
    fprintf(stderr, "INJECT %s loc=%i\n", operation, location);
    if (strncmp(fault, "uniform502", 10) == 0)
        uniform4f(-2, x, y, z, w); // Invalid location in an actual GL uniform call.
    else if (strncmp(fault, "uniform501", 10) == 0)
    {
        const GLfloat value[] = {x, y, z, w};
        uniform4fv(location, -1, value);
    }
    else
        bind_texture(GL_TEXTURE0, 0); // Produce the driver flag at this boundary.
    return 1;
}

static void fault_uniform4f(GLint location, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    if (!uniform_fault(location, x, y, z, w))
        uniform4f(location, x, y, z, w);
}

static void fault_uniform4fv(GLint location, GLsizei count, const GLfloat* value)
{
    if (count != 1 || !uniform_fault(location, value[0], value[1], value[2], value[3]))
        uniform4fv(location, count, value);
}

static void fault_bind_texture(GLenum target, GLuint texture)
{
    if (target_binding && !injected && target == GL_TEXTURE_2D && texture
        && (strcmp(operation, "texture500") == 0 || strcmp(operation, "texture502") == 0))
    {
        injected = 1;
        fprintf(stderr, "INJECT %s target=%x name=%u\n", operation, target, texture);
        if (strcmp(operation, "texture502") == 0)
            bind_texture(GL_TEXTURE_2D, UINT32_MAX); // Unallocated name in a core context.
        else
            bind_texture(GL_TEXTURE0, texture);
        return;
    }
    bind_texture(target, texture);
}

static void fault_bind_sampler(GLuint unit, GLuint sampler)
{
    if (target_binding && !injected && strcmp(operation, "sampler501") == 0)
    {
        injected = 1;
        fprintf(stderr, "INJECT %s unit=%u name=%u\n", operation, unit, sampler);
        bind_sampler(UINT32_MAX, sampler);
        return;
    }
    bind_sampler(unit, sampler);
}

static void fault_sampler_parameter_i(GLuint sampler, GLenum pname, GLint param)
{
    if (target_binding && !injected && strcmp(operation, "sampler-parameter500") == 0)
    {
        injected = 1;
        fprintf(stderr, "INJECT %s pname=%x name=%u\n", operation, pname, sampler);
        sampler_parameter_i(sampler, GL_TEXTURE0, param);
        return;
    }
    sampler_parameter_i(sampler, pname, param);
}

static void fault_texture_view(GLuint texture, GLenum target, GLuint original, GLenum format,
                              GLuint level, GLuint levels, GLuint layer, GLuint layers)
{
    if (target_binding && !injected && strcmp(operation, "texture-view501") == 0)
    {
        injected = 1;
        fprintf(stderr, "INJECT %s mip=%u name=%u\n", operation, level, texture);
        texture_view(texture, target, original, format, UINT32_MAX, levels, layer, layers);
        return;
    }
    texture_view(texture, target, original, format, level, levels, layer, layers);
}

static void track_dispatch(GLuint x, GLuint y, GLuint z)
{
    if (operation)
        fprintf(stderr, "EXECUTE dispatch\n");
    dispatch_compute(x, y, z);
}

static void fault_buffer_data(GLenum target, GLsizeiptr size, const void* data, GLenum usage)
{
    if (operation && !injected && data && usage == GL_STATIC_DRAW
        && ((target == GL_ARRAY_BUFFER && strcmp(operation, "vertex-storage501") == 0)
            || (target == GL_ELEMENT_ARRAY_BUFFER && strcmp(operation, "index-storage501") == 0)))
    {
        injected = 1;
        fprintf(stderr, "INJECT %s target=%x size=%zd\n", operation, target, size);
        buffer_data(target, -1, data, usage);
        return;
    }
    buffer_data(target, size, data, usage);
}

static void fault_buffer_sub_data(GLenum target, GLintptr offset, GLsizeiptr size, const void* data)
{
    if (operation && !injected && target == GL_ARRAY_BUFFER && strcmp(operation, "vertex-upload501") == 0)
    {
        injected = 1;
        fprintf(stderr, "INJECT %s target=%x offset=%zd size=%zd\n", operation, target, offset, size);
        buffer_sub_data(target, -1, size, data);
        return;
    }
    buffer_sub_data(target, offset, size, data);
}

static EGLSurface track_surface(EGLDisplay display, EGLConfig config, EGLNativeWindowType window, const EGLint* attrs)
{
    EGLSurface surface = create_window_surface(display, config, window, attrs);
    if (surface != EGL_NO_SURFACE && surface_count < sizeof(surfaces) / sizeof(surfaces[0]))
    {
        surfaces[surface_count].surface = surface;
        surfaces[surface_count++].window = (unsigned long)(uintptr_t)window;
    }
    return surface;
}

static EGLBoolean track_swap(EGLDisplay display, EGLSurface surface)
{
    const EGLBoolean result = swap_buffers(display, surface);
    if (operation && result == EGL_TRUE)
    {
        for (unsigned i = 0; i < surface_count; ++i)
            if (surfaces[i].surface == surface)
                fprintf(stderr, "PRESENT window=%lu\n", surfaces[i].window);
    }
    return result;
}

void* dlsym(void* library, const char* name)
{
    void* (*real_dlsym)(void*, const char*) = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    void* result = real_dlsym(library, name);
    if (!result)
        return result;
#define WRAP(name_, slot, hook) if (strcmp(name, #name_) == 0) { slot = (__typeof__(slot))result; return hook; }
    WRAP(glUniform4f, uniform4f, fault_uniform4f)
    WRAP(glUniform4fv, uniform4fv, fault_uniform4fv)
    WRAP(glBindTexture, bind_texture, fault_bind_texture)
    WRAP(glBindSampler, bind_sampler, fault_bind_sampler)
    WRAP(glSamplerParameteri, sampler_parameter_i, fault_sampler_parameter_i)
    WRAP(glTextureView, texture_view, fault_texture_view)
    WRAP(glDispatchCompute, dispatch_compute, track_dispatch)
    WRAP(glBufferData, buffer_data, fault_buffer_data)
    WRAP(glBufferSubData, buffer_sub_data, fault_buffer_sub_data)
    WRAP(eglCreateWindowSurface, create_window_surface, track_surface)
    WRAP(eglSwapBuffers, swap_buffers, track_swap)
#undef WRAP
    return result;
}
