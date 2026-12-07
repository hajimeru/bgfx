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
static PFNEGLCREATECONTEXTPROC create_context;
static PFNEGLDESTROYCONTEXTPROC destroy_context;
static PFNEGLDESTROYSURFACEPROC destroy_surface;
static PFNEGLSWAPINTERVALPROC swap_interval;
static PFNEGLGETERRORPROC egl_error;
static PFNGLGENVERTEXARRAYSPROC gen_vertex_arrays;
static EGLint simulated_egl_error;
static PFNGLBINDFRAMEBUFFERPROC bind_framebuffer;
static PFNGLDRAWARRAYSPROC draw_arrays;
static PFNGLDRAWARRAYSINSTANCEDPROC draw_arrays_instanced;
static PFNGLREADPIXELSPROC read_pixels;
static PFNGLCLEARPROC clear_buffers;
static PFNGLCHECKFRAMEBUFFERSTATUSPROC check_framebuffer;
static PFNGLRENDERBUFFERSTORAGEMULTISAMPLEPROC msaa_storage;
static PFNGLTEXIMAGE2DPROC tex_image_2d;
static PFNGLGENTEXTURESPROC gen_textures;
static PFNGLTEXSUBIMAGE2DPROC tex_sub_image_2d;
static PFNGLGETERRORPROC get_gl_error;
static GLenum simulated_gl_error;
static int texture_read_lost;
static PFNGLGETTEXIMAGEPROC get_tex_image;
static PFNGLBLITFRAMEBUFFERPROC blit_framebuffer;
static PFNGLGENFRAMEBUFFERSPROC gen_framebuffers;
static PFNGLDELETEFRAMEBUFFERSPROC delete_framebuffers;
static PFNGLQUERYCOUNTERPROC query_counter;
static PFNGLBEGINQUERYPROC begin_query;
static PFNGLGENQUERIESPROC gen_queries;
static PFNGLDELETEQUERIESPROC delete_queries;
static PFNGLGETQUERYOBJECTIVPROC get_query;
static PFNGLGETSTRINGIPROC get_string_indexed;
static PFNGLINSERTEVENTMARKEREXTPROC insert_marker;
static PFNGLOBJECTLABELPROC object_label;
static PFNGLDISPATCHCOMPUTEPROC dispatch_compute;
static PFNGLCOPYIMAGESUBDATAPROC copy_image;
static int inject(const char* operation, int window_required);

static struct { EGLSurface surface; EGLNativeWindowType window; } surfaces[16];
static unsigned surface_count;
static uintptr_t target_window;
static uintptr_t extra_present_window;
static int extra_present_frame;
static int armed_frame;
static int previous_failure;
static unsigned matching_bindings;
static unsigned main_restore_attempts;
static int main_screenshot_read;
static int side_create_started;
static EGLSurface side_candidate_surface;
static EGLContext side_candidate_context;

void mxrEglTestFrame(uintptr_t window, int frame)
{
    target_window = window;
    armed_frame = frame;
    matching_bindings = 0;
    main_restore_attempts = 0;
    if (frame == 1)
    {
        inject("pending", 0);
        inject("labelpending", 0);
    }
}

void mxrEglTestOtherPresent(uintptr_t window, int frame)
{
    extra_present_window = window;
    extra_present_frame = frame;
}

static uintptr_t window_for(EGLSurface surface)
{
    for (unsigned i = 0; i < surface_count; ++i)
        if (surfaces[i].surface == surface) return (uintptr_t)surfaces[i].window;
    return 0;
}

static int select_fault(const char* operation, int window_required)
{
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame <= 0 || !selected || strcmp(selected, operation)) return 0;
    if (window_required && target_window != window_for(eglGetCurrentSurface(EGL_DRAW))) return 0;
    if (previous_failure && !getenv("MXR_EGL_TEST_REPEAT")) return 0;
    const char* repeat_frames = getenv("MXR_EGL_TEST_REPEAT_FRAMES");
    if (previous_failure == armed_frame || armed_frame > (repeat_frames ? atoi(repeat_frames) : 5)) return 0;
    previous_failure = armed_frame;
    return 1;
}

static void log_fault(const char* operation)
{
    fprintf(stderr, "FAULT injected operation=%s frame=%d window=%lu context=%p\n",
            operation, armed_frame, (unsigned long)target_window, eglGetCurrentContext());
}

static int inject(const char* operation, int window_required)
{
    if (!select_fault(operation, window_required)) return 0;
    // The failed bind leaves the previous state intact. BGFX owns glGetError().
    bind_framebuffer(GL_FRAMEBUFFER, UINT32_MAX);
    log_fault(operation);
    return 1;
}

struct incomplete_fbo { GLenum target; GLint previous; GLuint empty; };

static int begin_incomplete_fbo(const char* operation, int window_required,
                                GLenum target, struct incomplete_fbo* binding)
{
    if (!getenv("MXR_EGL_TEST_INCOMPLETE_FBO") || !select_fault(operation, window_required)) return 0;
    PFNGLGETINTEGERVPROC get_integer = (PFNGLGETINTEGERVPROC)eglGetProcAddress("glGetIntegerv");
    binding->target = target;
    get_integer(target == GL_DRAW_FRAMEBUFFER ? GL_DRAW_FRAMEBUFFER_BINDING : GL_READ_FRAMEBUFFER_BINDING,
                &binding->previous);
    gen_framebuffers(1, &binding->empty);
    bind_framebuffer(target, binding->empty);
    log_fault(operation);
    return 1;
}

static void end_incomplete_fbo(const struct incomplete_fbo* binding)
{
    bind_framebuffer(binding->target, (GLuint)binding->previous);
    delete_framebuffers(1, &binding->empty);
}

static EGLSurface tracked_surface(EGLDisplay display, EGLConfig config, EGLNativeWindowType window,
                                  const EGLint* attributes)
{
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame == 1 && operation && !strncmp(operation, "side", 4) && (uintptr_t)window == target_window)
    {
        side_create_started = 1;
        if (!strcmp(operation, "sidesurface"))
        {
            simulated_egl_error = EGL_BAD_ALLOC;
            fprintf(stderr, "FAULT injected operation=sidesurface frame=1 window=%lu\n", (unsigned long)target_window);
            return EGL_NO_SURFACE;
        }
    }
    EGLSurface surface = create_window_surface(display, config, window, attributes);
    if (armed_frame == 1 && side_create_started && (uintptr_t)window == target_window)
        side_candidate_surface = surface;
    if (surface != EGL_NO_SURFACE && surface_count < sizeof(surfaces) / sizeof(surfaces[0]))
    {
        surfaces[surface_count].surface = surface;
        surfaces[surface_count++].window = window;
    }
    return surface;
}

static EGLContext tracked_create_context(EGLDisplay display, EGLConfig config, EGLContext share,
                                         const EGLint* attributes)
{
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame == 1 && side_create_started && operation && !strcmp(operation, "sidecontext") && share != EGL_NO_CONTEXT)
    {
        side_create_started = 0;
        simulated_egl_error = EGL_BAD_ALLOC;
        fprintf(stderr, "FAULT injected operation=sidecontext frame=1 window=%lu\n", (unsigned long)target_window);
        return EGL_NO_CONTEXT;
    }
    EGLContext context = create_context(display, config, share, attributes);
    if (armed_frame == 1 && side_create_started && share != EGL_NO_CONTEXT)
        side_candidate_context = context;
    return context;
}

static EGLBoolean tracked_destroy_context(EGLDisplay display, EGLContext context)
{
    if (side_candidate_context != EGL_NO_CONTEXT && side_candidate_context == context)
    {
        fprintf(stderr, "FAULT candidate-destroy context\n");
        side_candidate_context = EGL_NO_CONTEXT;
    }
    return destroy_context(display, context);
}

static EGLBoolean tracked_destroy_surface(EGLDisplay display, EGLSurface surface)
{
    if (side_candidate_surface != EGL_NO_SURFACE && side_candidate_surface == surface)
    {
        fprintf(stderr, "FAULT candidate-destroy surface\n");
        side_candidate_surface = EGL_NO_SURFACE;
    }
    return destroy_surface(display, surface);
}

static EGLBoolean tracked_swap(EGLDisplay display, EGLSurface surface)
{
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (extra_present_window && armed_frame == extra_present_frame && window_for(surface) == extra_present_window)
    {
        fprintf(stderr, "FAULT injected operation=secondary-present frame=%d window=%lu\n",
                armed_frame, (unsigned long)extra_present_window);
        extra_present_window = 0;
        return swap_buffers(EGL_NO_DISPLAY, surface);
    }
    const int repeated_present = getenv("MXR_EGL_TEST_REPEAT") && armed_frame > 0 && armed_frame <= 5;
    if ((armed_frame == 1 || repeated_present) && operation && window_for(surface) == target_window)
    {
        if (!strcmp(operation, "present"))
        {
            fprintf(stderr, "FAULT injected operation=present frame=%d window=%lu\n", armed_frame, (unsigned long)target_window);
            return swap_buffers(EGL_NO_DISPLAY, surface);
        }
        if (armed_frame == 1 && !strcmp(operation, "lost"))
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
    if (armed_frame == 1 && side_create_started && operation
        && ((!strcmp(operation, "sidebind") && window_for(draw) == target_window)
            || (!strcmp(operation, "siderestore") && window_for(draw) != target_window
                && window_for(eglGetCurrentSurface(EGL_DRAW)) == target_window)))
    {
        side_create_started = 0;
        simulated_egl_error = EGL_BAD_ACCESS;
        fprintf(stderr, "FAULT injected operation=%s frame=1 window=%lu\n", operation, (unsigned long)target_window);
        return EGL_FALSE;
    }
    if (armed_frame > 0 && armed_frame <= 4 && operation && window_for(draw) == target_window
        && (!strcmp(operation, "mainresources") || (armed_frame == 1
            && (!strcmp(operation, "mainrestore") || (!strcmp(operation, "mainshot") && main_screenshot_read))))
        && main_restore_attempts < 2)
    {
        simulated_egl_error = EGL_BAD_ACCESS;
        fprintf(stderr, "FAULT injected operation=%s frame=%d attempt=%u\n", operation, armed_frame, ++main_restore_attempts);
        return EGL_FALSE;
    }
    if (armed_frame == 1 && operation && window_for(draw) == target_window
        && (!strcmp(operation, "shotbind") || !strcmp(operation, "shotlost") || !strcmp(operation, "viewbind"))
        && ++matching_bindings == (!strcmp(operation, "viewbind") ? 1u : 2u))
    {
        simulated_egl_error = !strcmp(operation, "shotlost") ? EGL_CONTEXT_LOST : EGL_BAD_SURFACE;
        fprintf(stderr, "FAULT injected operation=%s frame=%d window=%lu\n", operation, armed_frame, (unsigned long)target_window);
        return EGL_FALSE;
    }
    return make_current(display, draw, read, context);
}

static EGLBoolean tracked_interval(EGLDisplay display, EGLint value)
{
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame == 1 && selected && !strcmp(selected, "interval") && !previous_failure
        && window_for(eglGetCurrentSurface(EGL_DRAW)) == target_window)
    {
        previous_failure = armed_frame;
        simulated_egl_error = EGL_BAD_MATCH;
        fprintf(stderr, "FAULT injected operation=interval frame=1\n");
        return EGL_FALSE;
    }
    return swap_interval(display, value);
}

static void fault_bind(GLenum target, GLuint framebuffer)
{
    if (texture_read_lost)
        fprintf(stderr, "FAULT glBindFramebuffer after readback context loss\n");
    if (!inject("bind", 1) && (0 == framebuffer || !inject("rtt", 1))) bind_framebuffer(target, framebuffer);
}

static void fault_draw(GLenum mode, GLint first, GLsizei count)
{
    struct incomplete_fbo binding;
    if (begin_incomplete_fbo("draw", 1, GL_DRAW_FRAMEBUFFER, &binding))
    {
        draw_arrays(mode, first, count);
        end_incomplete_fbo(&binding);
    }
    else if (!inject("draw", 1)) draw_arrays(mode, first, count);
}

static void fault_draw_instanced(GLenum mode, GLint first, GLsizei count, GLsizei instances)
{
    if (select_fault("lost-gl", 1))
    {
        simulated_gl_error = GL_CONTEXT_LOST;
        log_fault("lost-gl");
        return;
    }
    struct incomplete_fbo binding;
    if (begin_incomplete_fbo("draw", 1, GL_DRAW_FRAMEBUFFER, &binding))
    {
        draw_arrays_instanced(mode, first, count, instances);
        end_incomplete_fbo(&binding);
    }
    else if (!inject("draw", 1) && !inject("main", 0)) draw_arrays_instanced(mode, first, count, instances);
}

static GLenum fault_gl_error(void)
{
    if (GL_NO_ERROR == simulated_gl_error) return get_gl_error();
    const GLenum result = simulated_gl_error;
    simulated_gl_error = GL_NO_ERROR;
    return result;
}

static void fault_clear(GLbitfield mask)
{
    struct incomplete_fbo binding;
    const int inject_clear = begin_incomplete_fbo("clear", 1, GL_DRAW_FRAMEBUFFER, &binding);
    clear_buffers(mask);
    if (inject_clear) end_incomplete_fbo(&binding);
}

static GLenum fault_framebuffer_status(GLenum target)
{
    struct incomplete_fbo binding;
    if (!begin_incomplete_fbo("status", 0, GL_DRAW_FRAMEBUFFER, &binding)
        && !begin_incomplete_fbo("refresh", 0, GL_DRAW_FRAMEBUFFER, &binding)
        && !begin_incomplete_fbo("msaa-status", 0, GL_DRAW_FRAMEBUFFER, &binding))
        return check_framebuffer(target);
    const GLenum status = check_framebuffer(GL_DRAW_FRAMEBUFFER);
    end_incomplete_fbo(&binding);
    return status;
}

static void fault_msaa_storage(GLenum target, GLsizei samples, GLenum format, GLsizei width, GLsizei height)
{
    if (select_fault("msaa-storage", 0))
    {
        msaa_storage(target, samples, format, -1, height);
        log_fault("msaa-storage");
        return;
    }
    msaa_storage(target, samples, format, width, height);
}

static void fault_tex_image_2d(GLenum target, GLint level, GLint internal_format,
                               GLsizei width, GLsizei height, GLint border,
                               GLenum format, GLenum type, const void* pixels)
{
    if (select_fault("texture-storage", 0))
    {
        tex_image_2d(target, level, internal_format, -1, height, border, format, type, NULL);
        log_fault("texture-storage");
        return;
    }
    tex_image_2d(target, level, internal_format, width, height, border, format, type, pixels);
}

static void fault_gen_textures(GLsizei count, GLuint* textures)
{
    if (select_fault("texture-name", 0))
    {
        gen_textures(-1, textures);
        log_fault("texture-name");
        return;
    }
    gen_textures(count, textures);
}

static void fault_tex_sub_image_2d(GLenum target, GLint level, GLint x, GLint y,
                                   GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels)
{
    if (select_fault("texture-update", 0))
    {
        tex_sub_image_2d(target, level, x, y, -1, height, format, type, pixels);
        log_fault("texture-update");
        return;
    }
    tex_sub_image_2d(target, level, x, y, width, height, format, type, pixels);
}

static void fault_read(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void* data)
{
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame == 1 && operation && !strcmp(operation, "mainshot")
        && 0 != window_for(eglGetCurrentSurface(EGL_DRAW)) && target_window != window_for(eglGetCurrentSurface(EGL_DRAW)))
        main_screenshot_read = 1;
    struct incomplete_fbo binding;
    if (begin_incomplete_fbo("read", 1, GL_READ_FRAMEBUFFER, &binding))
    {
        read_pixels(x, y, width, height, format, type, data);
        end_incomplete_fbo(&binding);
    }
    else if (!inject("read", 1)) read_pixels(x, y, width, height, format, type, data);
}

static void fault_download(GLenum target, GLint level, GLenum format, GLenum type, void* data)
{
    if (select_fault("lost-readback", 0))
    {
        simulated_gl_error = GL_CONTEXT_LOST;
        texture_read_lost = 1;
        log_fault("lost-readback");
        return;
    }
    if (!inject("download", 0)) get_tex_image(target, level, format, type, data);
}

static void fault_resolve(GLint x0, GLint y0, GLint x1, GLint y1,
                          GLint u0, GLint v0, GLint u1, GLint v1, GLbitfield mask, GLenum filter)
{
    struct incomplete_fbo binding;
    if (begin_incomplete_fbo("resolve", 0, GL_READ_FRAMEBUFFER, &binding))
    {
        blit_framebuffer(x0, y0, x1, y1, u0, v0, u1, v1, mask, filter);
        end_incomplete_fbo(&binding);
    }
    else if (!inject("resolve", 0)) blit_framebuffer(x0, y0, x1, y1, u0, v0, u1, v1, mask, filter);
}

static void fault_gen(GLsizei count, GLuint* names)
{
    if (!inject("pre", 0)) gen_framebuffers(count, names);
}

static void observe_query_issue(const char* selected, GLuint id)
{
    // Mesa query names are small in this harness. Detect reuse while every prior
    // result is deliberately reported unavailable, before allowing the real call.
    static unsigned char used[4096];
    if (armed_frame <= 0 || id >= sizeof(used)) return;
    const char* operation = getenv("MXR_EGL_TEST_FAULT");
    if (operation && !strcmp(operation, selected) && used[id]++)
        fprintf(stderr, "CHECK reused unavailable query id=%u\n", id);
}

static void fault_timer(GLuint id, GLenum target)
{
    observe_query_issue("timerpool", id);
    if (!inject("timer", 0)) query_counter(id, target);
}

static void fault_query(GLenum target, GLuint id)
{
    observe_query_issue("occpool", id);
    if (!inject("query", 0)) begin_query(target, id);
}

static unsigned generated_queries;
static unsigned deleted_queries;

static void fault_gen_queries(GLsizei count, GLuint* ids)
{
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    const unsigned timer_names = 256 * 4 * 2; // Default packaged BGFX_CONFIG_MAX_VIEWS.
    if (selected && ((!strcmp(selected, "timeralloc") && generated_queries == 3)
        || (!strcmp(selected, "occalloc") && generated_queries == timer_names + 3))
        && inject(selected, 0)) return;
    gen_queries(count, ids);
    generated_queries += (unsigned)count;
}

static void track_delete_queries(GLsizei count, const GLuint* ids)
{
    delete_queries(count, ids);
    for (GLsizei i = 0; i < count; ++i)
        if (ids[i] != 0) ++deleted_queries;
}

unsigned mxrEglTestDeletedQueries(void)
{
    return deleted_queries;
}

static void fault_get_query(GLuint id, GLenum pname, GLint* value)
{
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    if (armed_frame > 0 && selected && (!strcmp(selected, "timerpool") || !strcmp(selected, "occpool")))
    {
        if (pname == GL_QUERY_RESULT_AVAILABLE)
        {
            *value = GL_FALSE;
            return;
        }
        if (pname == GL_QUERY_RESULT)
            fprintf(stderr, "CHECK blocking query read while unavailable\n");
    }
    get_query(id, pname, value);
}

static const GLubyte* provide_marker_extension(GLenum pname, GLuint index)
{
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    if (pname == GL_EXTENSIONS && index == 0 && selected && !strcmp(selected, "marker"))
        return (const GLubyte*)"GL_EXT_debug_marker";
    return get_string_indexed(pname, index);
}

static void fault_marker(GLsizei length, const GLchar* name)
{
    if (!inject("marker", 0) && insert_marker) insert_marker(length, name);
}

static void fault_label(GLenum type, GLuint id, GLsizei length, const GLchar* name)
{
    if (!inject("label", 0)) object_label(type, id, length, name);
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
    const char* selected = getenv("MXR_EGL_TEST_FAULT");
    if (!symbol && selected && !strcmp(selected, "marker") && !strcmp(name, "glInsertEventMarker"))
        return fault_marker;
    if (!symbol) return symbol;
#define WRAP(symbol_name, original, replacement) \
    if (strcmp(name, symbol_name) == 0) { original = (__typeof__(original))symbol; return replacement; }
    WRAP("eglCreateWindowSurface", create_window_surface, tracked_surface)
    WRAP("eglSwapInterval", swap_interval, tracked_interval)
    WRAP("eglSwapBuffers", swap_buffers, tracked_swap)
    WRAP("eglMakeCurrent", make_current, tracked_make_current)
    WRAP("eglCreateContext", create_context, tracked_create_context)
    WRAP("eglDestroyContext", destroy_context, tracked_destroy_context)
    WRAP("eglDestroySurface", destroy_surface, tracked_destroy_surface)
    WRAP("eglGetError", egl_error, fault_egl_error)
    WRAP("glGenVertexArrays", gen_vertex_arrays, fault_init)
    WRAP("glBindFramebuffer", bind_framebuffer, fault_bind)
    WRAP("glDrawArrays", draw_arrays, fault_draw)
    WRAP("glDrawArraysInstanced", draw_arrays_instanced, fault_draw_instanced)
    WRAP("glClear", clear_buffers, fault_clear)
    WRAP("glCheckFramebufferStatus", check_framebuffer, fault_framebuffer_status)
    WRAP("glRenderbufferStorageMultisample", msaa_storage, fault_msaa_storage)
    WRAP("glTexImage2D", tex_image_2d, fault_tex_image_2d)
    WRAP("glGenTextures", gen_textures, fault_gen_textures)
    WRAP("glTexSubImage2D", tex_sub_image_2d, fault_tex_sub_image_2d)
    WRAP("glGetError", get_gl_error, fault_gl_error)
    WRAP("glReadPixels", read_pixels, fault_read)
    WRAP("glGetTexImage", get_tex_image, fault_download)
    WRAP("glBlitFramebuffer", blit_framebuffer, fault_resolve)
    WRAP("glGenFramebuffers", gen_framebuffers, fault_gen)
    WRAP("glDeleteFramebuffers", delete_framebuffers, fault_delete)
    WRAP("glQueryCounter", query_counter, fault_timer)
    WRAP("glBeginQuery", begin_query, fault_query)
    WRAP("glGenQueries", gen_queries, fault_gen_queries)
    WRAP("glDeleteQueries", delete_queries, track_delete_queries)
    WRAP("glGetQueryObjectiv", get_query, fault_get_query)
    WRAP("glGetStringi", get_string_indexed, provide_marker_extension)
    WRAP("glInsertEventMarker", insert_marker, fault_marker)
    WRAP("glInsertEventMarkerEXT", insert_marker, fault_marker)
    WRAP("glObjectLabel", object_label, fault_label)
    WRAP("glDispatchCompute", dispatch_compute, fault_compute)
    WRAP("glCopyImageSubData", copy_image, fault_copy)
#undef WRAP
    return symbol;
}
