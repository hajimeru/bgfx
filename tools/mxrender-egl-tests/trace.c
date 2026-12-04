#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <EGL/egl.h>
#include <GL/glcorearb.h>

static void* (*real_dlsym)(void*, const char*);
static PFNGLGENFRAMEBUFFERSPROC actual_gen;
static PFNGLBINDFRAMEBUFFERPROC actual_bind;
static PFNGLDELETEFRAMEBUFFERSPROC actual_delete;
static PFNGLFRAMEBUFFERTEXTURE2DPROC actual_texture_2d;
static PFNGLFRAMEBUFFERTEXTUREPROC actual_texture;
static PFNGLQUERYCOUNTERPROC actual_counter;
static PFNGLBEGINQUERYPROC actual_begin;
static PFNGLENDQUERYPROC actual_end;
static PFNGLGETQUERYOBJECTIVPROC actual_query_result;

static GLenum error_code(void)
{
    PFNGLGETERRORPROC get_error = (PFNGLGETERRORPROC)eglGetProcAddress("glGetError");
    return get_error();
}

static int is_framebuffer(GLuint id)
{
    PFNGLISFRAMEBUFFERPROC is_fbo = (PFNGLISFRAMEBUFFERPROC)eglGetProcAddress("glIsFramebuffer");
    return is_fbo(id);
}

static void gen(GLsizei count, GLuint* ids)
{
    actual_gen(count, ids);
    for (GLsizei i = 0; i < count; ++i)
        fprintf(stderr, "PROBE FBO gen context=%p id=%u\n", eglGetCurrentContext(), ids[i]);
}

static void texture_2d(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
{
    actual_texture_2d(target, attachment, textarget, texture, level);
    if (attachment == GL_COLOR_ATTACHMENT0 && texture != 0)
        fprintf(stderr, "PROBE FBO attach context=%p texture=%u\n", eglGetCurrentContext(), texture);
}

static void texture(GLenum target, GLenum attachment, GLuint id, GLint level)
{
    actual_texture(target, attachment, id, level);
    if (attachment == GL_COLOR_ATTACHMENT0 && id != 0)
        fprintf(stderr, "PROBE FBO attach context=%p texture=%u\n", eglGetCurrentContext(), id);
}

static void bind(GLenum target, GLuint id)
{
    if (id == 0)
    {
        actual_bind(target, id);
        return;
    }
    int exists = is_framebuffer(id);
    error_code();
    actual_bind(target, id);
    GLenum error = error_code();
    GLint color = 0;
    if (exists && error == GL_NO_ERROR)
    {
        PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC get_attachment =
            (PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC)eglGetProcAddress("glGetFramebufferAttachmentParameteriv");
        GLint type = GL_NONE;
        get_attachment(target, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &type);
        if (type != GL_NONE)
            get_attachment(target, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &color);
    }
    fprintf(stderr, "PROBE FBO bind context=%p id=%u existed=%d color=%d error=0x%x\n",
            eglGetCurrentContext(), id, exists, color, error);
}

static void delete_fbos(GLsizei count, const GLuint* ids)
{
    for (GLsizei i = 0; i < count; ++i)
        fprintf(stderr, "PROBE FBO delete context=%p id=%u existed=%d\n",
                eglGetCurrentContext(), ids[i], is_framebuffer(ids[i]));
    actual_delete(count, ids);
}

static void counter(GLuint id, GLenum target)
{
    error_code();
    actual_counter(id, target);
    fprintf(stderr, "PROBE TIMER counter context=%p id=%u error=0x%x\n",
            eglGetCurrentContext(), id, error_code());
}

static void begin(GLenum target, GLuint id)
{
    error_code();
    actual_begin(target, id);
    fprintf(stderr, "PROBE OCCLUSION begin context=%p id=%u error=0x%x\n",
            eglGetCurrentContext(), id, error_code());
}

static void end(GLenum target)
{
    error_code();
    actual_end(target);
    fprintf(stderr, "PROBE OCCLUSION end context=%p error=0x%x\n", eglGetCurrentContext(), error_code());
}

static void query_result(GLuint id, GLenum pname, GLint* result)
{
    error_code();
    actual_query_result(id, pname, result);
    GLenum error = error_code();
    if (error != GL_NO_ERROR)
        fprintf(stderr, "PROBE QUERY result context=%p id=%u error=0x%x\n",
                eglGetCurrentContext(), id, error);
}

void* dlsym(void* handle, const char* name)
{
    if (!real_dlsym)
        real_dlsym = (void* (*)(void*, const char*))dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");
    void* symbol = real_dlsym(handle, name);
    if (!symbol) return symbol;
#define WRAP(name_literal, original, wrapper) \
    if (strcmp(name, name_literal) == 0) { original = (__typeof__(original))symbol; return wrapper; }
    WRAP("glGenFramebuffers", actual_gen, gen)
    WRAP("glBindFramebuffer", actual_bind, bind)
    WRAP("glDeleteFramebuffers", actual_delete, delete_fbos)
    WRAP("glFramebufferTexture2D", actual_texture_2d, texture_2d)
    WRAP("glFramebufferTexture", actual_texture, texture)
    WRAP("glQueryCounter", actual_counter, counter)
    WRAP("glBeginQuery", actual_begin, begin)
    WRAP("glEndQuery", actual_end, end)
    WRAP("glGetQueryObjectiv", actual_query_result, query_result)
#undef WRAP
    return symbol;
}