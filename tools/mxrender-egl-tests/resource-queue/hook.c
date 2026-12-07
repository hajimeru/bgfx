#define _GNU_SOURCE
#include <EGL/egl.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static PFNEGLCREATEWINDOWSURFACEPROC create_window_surface;
static PFNEGLMAKECURRENTPROC make_current;
static PFNEGLGETERRORPROC get_error;
static PFNEGLSWAPBUFFERSPROC swap_buffers;
static EGLSurface main_surface;
static EGLSurface other_surface;
static uintptr_t main_window;
static uintptr_t other_window;
static unsigned long failed_main_binds;
static unsigned long main_presents;
static unsigned long other_presents;
static int reject_main_bind;
static EGLint pending_error;

void mxr_egl_stress_windows(uintptr_t main, uintptr_t other)
{
    main_window = main;
    other_window = other;
}

void mxr_egl_stress_fault(int enable)
{
    reject_main_bind = enable;
}

void mxr_egl_stress_counts(unsigned long *failures, unsigned long *main, unsigned long *other)
{
    *failures = failed_main_binds;
    *main = main_presents;
    *other = other_presents;
}

static EGLSurface create_window_surface_hook(EGLDisplay display, EGLConfig config, EGLNativeWindowType native, const EGLint *attrs)
{
    EGLSurface result = create_window_surface(display, config, native, attrs);
    if ((uintptr_t)native == main_window)
        main_surface = result;
    else if ((uintptr_t)native == other_window)
        other_surface = result;
    return result;
}

static EGLBoolean make_current_hook(EGLDisplay display, EGLSurface draw, EGLSurface read, EGLContext context)
{
    if (reject_main_bind && main_surface != EGL_NO_SURFACE && draw == main_surface && context != EGL_NO_CONTEXT)
    {
        ++failed_main_binds;
        pending_error = EGL_BAD_ACCESS;
        return EGL_FALSE;
    }
    return make_current(display, draw, read, context);
}

static EGLint get_error_hook(void)
{
    if (pending_error)
    {
        EGLint result = pending_error;
        pending_error = 0;
        return result;
    }
    return get_error();
}

static EGLBoolean swap_buffers_hook(EGLDisplay display, EGLSurface surface)
{
    EGLBoolean result = swap_buffers(display, surface);
    if (result == EGL_TRUE)
    {
        if (surface == main_surface)
            ++main_presents;
        else if (surface == other_surface)
            ++other_presents;
    }
    return result;
}

void *dlsym(void *library, const char *name)
{
    void *(*resolve)(void *, const char *) = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    void *proc = resolve(library, name);
    if (!proc)
        return NULL;
#define WRAP(symbol, slot, type) if (strcmp(name, #symbol) == 0) { slot = (type)proc; return slot##_hook; }
    WRAP(eglCreateWindowSurface, create_window_surface, PFNEGLCREATEWINDOWSURFACEPROC)
    WRAP(eglMakeCurrent, make_current, PFNEGLMAKECURRENTPROC)
    WRAP(eglGetError, get_error, PFNEGLGETERRORPROC)
    WRAP(eglSwapBuffers, swap_buffers, PFNEGLSWAPBUFFERSPROC)
#undef WRAP
    return proc;
}
