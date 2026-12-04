#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <EGL/egl.h>
#include <GL/glcorearb.h>

static void* (*real_dlsym)(void*, const char*);
static PFNEGLCREATEWINDOWSURFACEPROC create_window_surface;
static PFNEGLSWAPBUFFERSPROC swap_buffers;
static PFNEGLMAKECURRENTPROC make_current;
static PFNEGLGETERRORPROC egl_error;
static PFNGLGENVERTEXARRAYSPROC gen_vertex_arrays;
static EGLint simulated_egl_error;
static PFNGLBINDFRAMEBUFFERPROC bind_framebuffer;
static PFNGLDRAWARRAYSPROC draw_arrays;
static PFNGLDRAWARRAYSINSTANCEDPROC draw_arrays_instanced;
static PFNGLREADPIXELSPROC read_pixels;
static PFNGLGETTEXIMAGEPROC get_tex_image;
static PFNGLBLITFRAMEBUFFERPROC blit_framebuffer;
static PFNGLGENFRAMEBUFFERSPROC gen_framebuffers;
static PFNGLDELETEFRAMEBUFFERSPROC delete_framebuffers;
static PFNGLQUERYCOUNTERPROC query_counter;
static PFNGLBEGINQUERYPROC begin_query;
static PFNGLDISPATCHCOMPUTEPROC dispatch_compute;
static PFNGLCOPYIMAGESUBDATAPROC copy_image;
static int inject(const char* operation, int window_required);

static struct { EGLSurface surface; EGLNativeWindowType window; } surfaces[16];
static unsigned surface_count;
static uintptr_t target_window;
static int armed_frame;
static int previous_failure;
static unsigned matching_bindings;

void mxrEglTestFrame(uintptr_t window, int frame)
{
    target_window = window;
    armed_frame = frame;
    matching_bindings = 0;
    if (frame == 1) inject("pending", 0);
}

static uintptr_t window_for(EGLSurface surface)
{
    for (unsigned i = 0; i < surface_count; ++i)
        if (surfaces[i].surface == surface) return (uintptr_t)surfaces[i].window;
    return 0;
}

static int inject(const char* operation, int window_required)
{
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame <= 0 || !selected || strcmp(selected, operation)) return 0;
    if (window_required && target_window != window_for(eglGetCurrentSurface(EGL_DRAW))) return 0;
    if (previous_failure && !getenv("MXR_EGL_TEST_REPEAT")) return 0;
    if (previous_failure == armed_frame) return 0;
    previous_failure = armed_frame;
    // An unknown framebuffer name generates GL_INVALID_OPERATION in core GL.
    // The failed bind leaves the previous state intact. BGFX owns glGetError().
    bind_framebuffer(GL_FRAMEBUFFER, UINT32_MAX);
    fprintf(stderr, "FAULT injected operation=%s frame=%d window=%lu context=%p\n",
            operation, armed_frame, (unsigned long)target_window, eglGetCurrentContext());
    return 1;
}

static EGLSurface tracked_surface(EGLDisplay display, EGLConfig config, EGLNativeWindowType window,
                                  const EGLint* attributes)
{
    EGLSurface surface = create_window_surface(display, config, window, attributes);
    if (surface != EGL_NO_SURFACE && surface_count < sizeof(surfaces) / sizeof(surfaces[0]))
    {
        surfaces[surface_count].surface = surface;
        surfaces[surface_count++].window = window;
    }
    return surface;
}

static EGLBoolean tracked_swap(EGLDisplay display, EGLSurface surface)
{
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame == 1 && operation && window_for(surface) == target_window)
    {
        if (!strcmp(operation, "present"))
        {
            fprintf(stderr, "FAULT injected operation=present frame=%d window=%lu\n", armed_frame, (unsigned long)target_window);
            return swap_buffers(EGL_NO_DISPLAY, surface);
        }
        if (!strcmp(operation, "lost"))
        {
            simulated_egl_error = EGL_CONTEXT_LOST;
            fprintf(stderr, "FAULT injected operation=lost frame=%d window=%lu\n", armed_frame, (unsigned long)target_window);
            return EGL_FALSE;
        }
    }
    if (armed_frame >= 0)
        fprintf(stderr, "FAULT present frame=%d window=%lu\n", armed_frame, (unsigned long)window_for(surface));
    return swap_buffers(display, surface);
}

static EGLBoolean tracked_make_current(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context)
{
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame == 1 && operation && window_for(draw) == target_window
        && (!strcmp(operation, "shotbind") || !strcmp(operation, "shotlost"))
        && ++matching_bindings == 2)
    {
        simulated_egl_error = !strcmp(operation, "shotlost") ? EGL_CONTEXT_LOST : EGL_BAD_SURFACE;
        fprintf(stderr, "FAULT injected operation=%s frame=%d window=%lu\n", operation, armed_frame, (unsigned long)target_window);
        return EGL_FALSE;
    }
    return make_current(display, draw, read, context);
}

static void fault_bind(GLenum target, GLuint framebuffer)
{
    if (!inject("bind", 1) && (0 == framebuffer || !inject("rtt", 1))) bind_framebuffer(target, framebuffer);
}

static void fault_draw(GLenum mode, GLint first, GLsizei count)
{
    if (!inject("draw", 1)) draw_arrays(mode, first, count);
}

static void fault_draw_instanced(GLenum mode, GLint first, GLsizei count, GLsizei instances)
{
    if (!inject("draw", 1) && !inject("main", 0)) draw_arrays_instanced(mode, first, count, instances);
}

static void fault_read(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* data)
{
    if (!inject("read", 1)) read_pixels(x, y, width, height, format, type, data);
}

static void fault_download(GLenum target, GLint level, GLenum format, GLenum type, void* data)
{
    if (!inject("download", 0)) get_tex_image(target, level, format, type, data);
}

static void fault_resolve(GLint x0, GLint y0, GLint x1, GLint y1,
                          GLint u0, GLint v0, GLint u1, GLint v1, GLbitfield mask, GLenum filter)
{
    if (!inject("resolve", 0)) blit_framebuffer(x0, y0, x1, y1, u0, v0, u1, v1, mask, filter);
}

static void fault_gen(GLsizei count, GLuint* names)
{
    if (!inject("pre", 0)) gen_framebuffers(count, names);
}

static void fault_timer(GLuint id, GLenum target)
{
    if (!inject("timer", 0)) query_counter(id, target);
}

static void fault_query(GLenum target, GLuint id)
{
    if (!inject("query", 0)) begin_query(target, id);
}

static EGLint fault_egl_error(void)
{
    if (simulated_egl_error)
    {
        const EGLint error = simulated_egl_error;
        simulated_egl_error = 0;
        return error;
    }
    return egl_error();
}

static void fault_init(GLsizei count, GLuint* arrays)
{
    if (!inject("init", 0)) gen_vertex_arrays(count, arrays);
}

static void fault_delete(GLsizei count, const GLuint* names)
{
    if (!inject("post", 0)) delete_framebuffers(count, names);
}

static void fault_compute(GLuint x, GLuint y, GLuint z)
{
    if (!inject("compute", 0)) dispatch_compute(x, y, z);
}

static void fault_copy(GLuint src, GLenum src_target, GLint src_level, GLint sx, GLint sy, GLint sz,
                       GLuint dst, GLenum dst_target, GLint dst_level, GLint dx, GLint dy, GLint dz,
                       GLsizei w, GLsizei h, GLsizei depth)
{
    if (!inject("copy", 0))
        copy_image(src, src_target, src_level, sx, sy, sz, dst, dst_target, dst_level, dx, dy, dz, w, h, depth);
}

void* dlsym(void* handle, const char* name)
{
    if (!real_dlsym)
        real_dlsym = (void* (*)(void*, const char*))dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    void* symbol = real_dlsym(handle, name);
    if (!symbol) return symbol;
#define WRAP(symbol_name, original, replacement) \
    if (strcmp(name, symbol_name) == 0) { original = (__typeof__(original))symbol; return replacement; }
    WRAP("eglCreateWindowSurface", create_window_surface, tracked_surface)
    WRAP("eglSwapBuffers", swap_buffers, tracked_swap)
    WRAP("eglMakeCurrent", make_current, tracked_make_current)
    WRAP("eglGetError", egl_error, fault_egl_error)
    WRAP("glGenVertexArrays", gen_vertex_arrays, fault_init)
    WRAP("glBindFramebuffer", bind_framebuffer, fault_bind)
    WRAP("glDrawArrays", draw_arrays, fault_draw)
    WRAP("glDrawArraysInstanced", draw_arrays_instanced, fault_draw_instanced)
    WRAP("glReadPixels", read_pixels, fault_read)
    WRAP("glGetTexImage", get_tex_image, fault_download)
    WRAP("glBlitFramebuffer", blit_framebuffer, fault_resolve)
    WRAP("glGenFramebuffers", gen_framebuffers, fault_gen)
    WRAP("glDeleteFramebuffers", delete_framebuffers, fault_delete)
    WRAP("glQueryCounter", query_counter, fault_timer)
    WRAP("glBeginQuery", begin_query, fault_query)
    WRAP("glDispatchCompute", dispatch_compute, fault_compute)
    WRAP("glCopyImageSubData", copy_image, fault_copy)
#undef WRAP
    return symbol;
}