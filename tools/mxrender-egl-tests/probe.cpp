#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <EGL/egl.h>
#include <dlfcn.h>
#include <GL/glcorearb.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <initializer_list>

#include "vs_clear.bin.h"
#include "fs_clear1.bin.h"

static void phase(const char* name)
{
    std::fprintf(stderr, "CHECK %s context=%p\n", name, eglGetCurrentContext());
}

static void touch(bgfx::ViewId view, bgfx::FrameBufferHandle fb, uint16_t size, uint32_t color = 0x30c040ff)
{
    bgfx::setViewFrameBuffer(view, fb);
    bgfx::setViewRect(view, 0, 0, size, size);
    bgfx::setViewClear(view, BGFX_CLEAR_COLOR, color);
    bgfx::touch(view);
}

#if defined(BGFX_HAS_OPENGL_FAULT_CALLBACK)
static void notice(const bgfx::OpenGLFault& fault, void*)
{
    std::fprintf(stderr, "NOTICE action=%u id=%u frame=%u fb=%u window=%lu generation=%u shot=%s readback=%p\n",
                 unsigned(fault.action), fault.id, fault.frame, fault.framebuffer,
                 static_cast<unsigned long>(fault.nativeWindow), fault.windowGeneration,
                 fault.screenshot ? fault.screenshot : "-", fault.readback);
}
#endif

namespace bgfx
{
void trace(const char*, uint16_t, const char*, ...);
void fatal(const char*, uint16_t, Fatal::Enum, const char*, ...);
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    const char* mode = argv[1];
    if (0 == std::strcmp(mode, "fallback-log"))
    {
        bgfx::trace(__FILE__, __LINE__, "before callback: %s", "100% {raw} [MXR_BGFX]\r\nsecond line");
        return 0;
    }
    if (0 == std::strcmp(mode, "fallback-large"))
    {
        static char longText[40 * 1024];
        std::memset(longText, 'x', sizeof(longText)-1);
        bgfx::trace(__FILE__, __LINE__, "large diagnostic %p %c after-null %s", reinterpret_cast<void*>(uintptr_t(0x761234abcdefULL)), 0, longText);
        return 0;
    }
    if (0 == std::strcmp(mode, "fallback-fatal"))
    {
        bgfx::fatal(__FILE__, __LINE__, bgfx::Fatal::UnableToInitialize, "early fatal: %s", "100% {raw}\r\nsecond line");
        return 30;
    }

    XInitThreads();
    Display* display = XOpenDisplay(nullptr);
    if (!display) return 3;
    const Window root = DefaultRootWindow(display);
    const Window anchor = XCreateSimpleWindow(display, root, 0, 0, 16, 16, 0, 0, 0);
    const Window window = XCreateSimpleWindow(display, root, 0, 0, 64, 64, 0, 0, 0);
    const Window second = XCreateSimpleWindow(display, root, 80, 0, 64, 64, 0, 0, 0);
    XMapWindow(display, window);
    XMapWindow(display, second);
    XSync(display, False);

#if defined(BGFX_HAS_OPENGL_FAULT_CALLBACK)
    bgfx::setOpenGLFaultCallback(notice);
#endif
    bgfx::renderFrame();
    bgfx::Init init;
    init.type = bgfx::RendererType::OpenGL;
    init.fallback = false;
    init.platformData.ndt = display;
    init.platformData.nwh = reinterpret_cast<void*>(anchor);
    init.resolution.width = 16;
    init.resolution.height = 16;
    if (std::strcmp(mode, "resize-flip-after") == 0
        || (std::strncmp(mode, "fault-", 6) == 0 && std::strcmp(mode, "fault-bind-flip-before") != 0))
        init.resolution.reset |= BGFX_RESET_FLIP_AFTER_RENDER;
    if (0 == std::strcmp(mode, "fault-init"))
    {
        auto mark = reinterpret_cast<void (*)(uintptr_t, int)>(dlsym(RTLD_DEFAULT, "mxrEglTestFrame"));
        if (mark == nullptr) return 22;
        mark(anchor, 1);
        if (bgfx::init(init))
        {
            bgfx::shutdown();
            return 23;
        }
        std::fprintf(stderr, "CHECK failed init returned to caller\n");
        XCloseDisplay(display);
        return 0;
    }
    if (!bgfx::init(init)) return 4;
    phase("main");
    auto getString = reinterpret_cast<PFNGLGETSTRINGPROC>(eglGetProcAddress("glGetString"));
    auto getInteger = reinterpret_cast<PFNGLGETINTEGERVPROC>(eglGetProcAddress("glGetIntegerv"));
    GLint profile = 0;
    getInteger(GL_CONTEXT_PROFILE_MASK, &profile);
    std::fprintf(stderr, "CHECK GL version=%s renderer=%s profile=0x%x\n",
                 getString(GL_VERSION), getString(GL_RENDERER), profile);
    const auto windowFb = bgfx::createFrameBuffer(reinterpret_cast<void*>(window), 64, 64);
    if (!bgfx::isValid(windowFb)) return 5;
    const auto secondFb = bgfx::createFrameBuffer(reinterpret_cast<void*>(second), 64, 64);
    if (!bgfx::isValid(secondFb)) return 5;
    bgfx::FrameBufferHandle defaultFb = BGFX_INVALID_HANDLE;
    const bool control = std::strstr(mode, "control") != nullptr;
    const auto queryTarget = control ? defaultFb : windowFb;
    const uint16_t querySize = control ? 16 : 64;

    if (std::strncmp(mode, "resize", 6) == 0)
    {
        const auto original = bgfx::createFrameBuffer(64, 64, bgfx::TextureFormat::RGBA8);
        if (!bgfx::isValid(original)) return 6;
        touch(0, original, 64);
        if (!control) touch(1, windowFb, 64);
        bgfx::frame();
        if (!control)
        {
            XResizeWindow(display, window, 96, 96);
            XSync(display, False);
        }
        phase("resize-create-and-draw");
        const auto resized = bgfx::createFrameBuffer(96, 96, bgfx::TextureFormat::RGBA8);
        if (!bgfx::isValid(resized)) return 6;
        touch(0, resized, 96);
        bgfx::destroy(original);
        bgfx::frame();
        phase("resize-destroy");
        bgfx::setViewFrameBuffer(0, defaultFb);
        bgfx::destroy(resized);
        bgfx::frame();
    }
    else if (std::strncmp(mode, "screenshot", 10) == 0)
    {
        phase("screenshot-create");
        const auto target = bgfx::createFrameBuffer(32, 32, bgfx::TextureFormat::RGBA8);
        if (!bgfx::isValid(target)) return 7;
        touch(0, target, 32);
        bgfx::frame();
        bgfx::setViewFrameBuffer(0, defaultFb);
        touch(1, windowFb, 64);
        touch(2, secondFb, 64, 0xe04010ff);
        phase("screenshot-and-destroy");
        if (!control)
        {
            bgfx::requestScreenShot(windowFb, "window-shot");
            bgfx::requestScreenShot(secondFb, "second-shot");
        }
        bgfx::destroy(target);
        bgfx::frame();
    }
    else if (std::strncmp(mode, "msaa", 4) == 0)
    {
        phase("msaa-main-then-window");
        bgfx::reset(16, 16, BGFX_RESET_MSAA_X4);
        touch(0, defaultFb, 16);
        if (!control)
        {
            touch(1, windowFb, 64, 0xe04010ff);
            bgfx::requestScreenShot(windowFb, "msaa-window-shot");
        }
        bgfx::requestScreenShot(defaultFb, "msaa-main-shot");
        bgfx::frame();
    }
    else if (std::strncmp(mode, "fault-", 6) == 0)
    {
        auto mark = reinterpret_cast<void (*)(uintptr_t, int)>(dlsym(RTLD_DEFAULT, "mxrEglTestFrame"));
        if (mark == nullptr) return 22;
        const bool testDraw = 0 == std::strncmp(mode, "fault-draw", 10);
        const bool testDownload = 0 == std::strcmp(mode, "fault-download");
        const bool testResource = 0 == std::strcmp(mode, "fault-pre");
        const bool testDestroy = 0 == std::strcmp(mode, "fault-post");
        const bool testRtt = 0 == std::strcmp(mode, "fault-rtt");
        const bool testCopy = testRtt || 0 == std::strcmp(mode, "fault-copy");
        const bool loseScreenshotContext = 0 == std::strcmp(mode, "fault-shotlost");
        const bool loseMain = 0 == std::strcmp(mode, "fault-lost-main");
        const bool testMain = 0 == std::strcmp(mode, "fault-main") || loseMain;
        const bool testCompute = 0 == std::strcmp(mode, "fault-compute");
        bgfx::ProgramHandle compute = BGFX_INVALID_HANDLE;
        if (testCompute)
        {
            const char* shader = std::getenv("MXR_EGL_TEST_COMPUTE_SHADER");
            if (!shader || !(bgfx::getCaps()->supported & BGFX_CAPS_COMPUTE)) return 26;
            std::FILE* file = std::fopen(shader, "rb");
            if (!file) return 27;
            std::fseek(file, 0, SEEK_END);
            const auto bytes = std::ftell(file);
            std::rewind(file);
            if (bytes <= 0) { std::fclose(file); return 27; }
            const bgfx::Memory* memory = bgfx::alloc(static_cast<uint32_t>(bytes));
            const auto read = std::fread(memory->data, 1, static_cast<size_t>(bytes), file);
            std::fclose(file);
            if (read != static_cast<size_t>(bytes)) return 27;
            compute = bgfx::createProgram(bgfx::createShader(memory), true);
            if (!bgfx::isValid(compute)) return 28;
        }
        const bool testQuery = 0 == std::strcmp(mode, "fault-query");
        bgfx::OcclusionQueryHandle query = BGFX_INVALID_HANDLE;
        if (testQuery) query = bgfx::createOcclusionQuery();
        bgfx::VertexLayout layout;
        layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        static const float vertices[] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
        const auto buffer = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
        const auto vs = bgfx::createShader(bgfx::copy(vs_clear_glsl, sizeof(vs_clear_glsl)));
        const auto fs = bgfx::createShader(bgfx::copy(fs_clear1_glsl, sizeof(fs_clear1_glsl)));
        const auto program = bgfx::createProgram(vs, fs, true);
        fprintf(stderr, "FAULT windows A=%lu B=%lu\n", window, second);
        touch(1, windowFb, 64);
        touch(2, secondFb, 64, 0xe04010ff);
        bgfx::frame();
        bgfx::frame();
        bgfx::FrameBufferHandle offscreen = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle staging = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle image = BGFX_INVALID_HANDLE;
        uint8_t pixels[16 * 16 * 4];
        std::memset(pixels, 0x5a, sizeof(pixels));
        if (testDestroy || testCompute || testCopy)
        {
            offscreen = bgfx::createFrameBuffer(16, 16, bgfx::TextureFormat::RGBA8);
            if (testCompute)
            {
                image = bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8,
                                              BGFX_TEXTURE_COMPUTE_WRITE);
                if (!bgfx::isValid(image)) return 29;
            }
            touch(0, offscreen, 16);
            bgfx::frame();
        }
        if (testResource || testCopy || testDownload)
        {
            staging = bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8,
                                            BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
            bgfx::frame();
        }
        for (int frame = 1; frame <= 4; ++frame)
        {
            mark((loseMain || testRtt) ? anchor : window, frame);
            if (0 == std::strcmp(mode, "fault-resolve"))
            {
                if (frame == 1) bgfx::reset(16, 16, BGFX_RESET_MSAA_X4 | BGFX_RESET_FLIP_AFTER_RENDER);
                touch(0, defaultFb, 16);
            }
            if (testResource && frame == 1)
            {
                offscreen = bgfx::createFrameBuffer(16, 16, bgfx::TextureFormat::RGBA8);
                touch(0, offscreen, 16);
                bgfx::readTexture(staging, pixels);
            }
            if (testDownload && frame == 1)
                bgfx::readTexture(staging, pixels);
            if (testCopy)
            {
                if (!testRtt || frame != 2) touch(0, offscreen, 16, 0x1010e0ff);
                bgfx::blit(1, staging, 0, 0, bgfx::getTexture(offscreen), 0, 0, 16, 16);
            }
            touch(1, windowFb, 64);
            touch(2, secondFb, 64, 0xe04010ff);
            if (testMain)
            {
                bgfx::setViewFrameBuffer(0, defaultFb);
                bgfx::setViewRect(0, 0, 0, 16, 16);
                bgfx::setVertexBuffer(0, buffer);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(0, program);
            }
            if (testQuery)
            {
                bgfx::setViewFrameBuffer(0, defaultFb);
                bgfx::setViewRect(0, 0, 0, 16, 16);
                bgfx::setVertexBuffer(0, buffer);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(0, program, query);
            }
            if (testCompute)
            {
                touch(0, offscreen, 16);
                bgfx::setImage(0, image, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
                bgfx::dispatch(0, compute, 1, 1, 1);
            }
            if (testDraw)
            {
                bgfx::setVertexBuffer(0, buffer);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(1, program);
            }
            if (frame == 1)
            {
                if (testDestroy)
                {
                    bgfx::setViewFrameBuffer(0, defaultFb);
                    bgfx::destroy(offscreen);
                    offscreen = BGFX_INVALID_HANDLE;
                }
                bgfx::requestScreenShot(windowFb, "fault-a");
                bgfx::requestScreenShot(secondFb, "fault-b");
            }
            bgfx::frame();
            if (frame == 1 && (0 == std::strncmp(mode, "fault-lost", 10) || loseScreenshotContext))
            {
                if (bgfx::getRendererType() != bgfx::RendererType::Noop) return 24;
                std::fprintf(stderr, "CHECK device-lost fallback is Noop\n");
            }
        }
        mark(window, -1);
        if (bgfx::isValid(offscreen)) bgfx::destroy(offscreen);
        if (bgfx::isValid(staging))
        {
            for (uint8_t value : pixels) if (value != 0x5a) return 25;
            bgfx::destroy(staging);
        }
        if (bgfx::isValid(query)) bgfx::destroy(query);
        if (bgfx::isValid(compute)) bgfx::destroy(compute);
        if (bgfx::isValid(image)) bgfx::destroy(image);
        bgfx::destroy(buffer);
        bgfx::destroy(program);
    }
    else if (std::strcmp(mode, "last-msaa-blit") == 0)
    {
        constexpr auto imageFormat = bgfx::TextureFormat::RGBA8;
        constexpr uint16_t size = 16;
        const auto source = bgfx::createTexture2D(size, size, false, 1, imageFormat, BGFX_TEXTURE_RT_MSAA_X4);
        const auto destination = bgfx::createTexture2D(size, size, false, 1, imageFormat,
                                                       BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
        const auto target = bgfx::createFrameBuffer(1, &source, true);
        if (!bgfx::isValid(target) || !bgfx::isValid(destination)) return 19;
        uint8_t image[size * size * 4] = {};
        touch(0, target, size);
        bgfx::blit(1, destination, 0, 0, source);
        const auto ready = bgfx::readTexture(destination, image);
        for (int i = 0; i < 12; ++i)
        {
            if (bgfx::frame() >= ready) break;
        }
        const uint8_t* pixel = image + ((size / 2) * size + size / 2) * 4;
        if (pixel[0] != 48 || pixel[1] != 192 || pixel[2] != 64)
        {
            std::fprintf(stderr, "CHECK resolved pixel %u,%u,%u\n", pixel[0], pixel[1], pixel[2]);
            return 20;
        }
        bgfx::setViewFrameBuffer(0, defaultFb);
        bgfx::destroy(target);
        bgfx::destroy(destination);
    }
    else if (std::strncmp(mode, "timer", 5) == 0)
    {
        phase("timer-query");
        bgfx::setDebug(BGFX_DEBUG_PROFILER);
        for (int frame = 0; frame < 8; ++frame)
        {
            touch(0, defaultFb, 16);
            touch(1, queryTarget, querySize);
            bgfx::frame();
        }
        const auto* stats = bgfx::getStats();
        bool windowStats = false;
        for (uint16_t i = 0; i < stats->numViews; ++i)
        {
            const auto& view = stats->viewStats[i];
            if (view.view == 1)
            {
                windowStats = view.cpuTimeBegin != 0 && view.cpuTimeEnd >= view.cpuTimeBegin;
                if (!control && (view.gpuTimeBegin || view.gpuTimeEnd || view.gpuFrameNum)) return 13;
            }
        }
        if (!windowStats) return 14;
        bgfx::setDebug(BGFX_DEBUG_NONE);
    }
    else if (std::strncmp(mode, "occlusion", 9) == 0)
    {
        if (0 == (bgfx::getCaps()->supported & BGFX_CAPS_OCCLUSION_QUERY)) return 8;
        bgfx::VertexLayout layout;
        layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        static const float vertices[] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
        const auto buffer = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
        const auto vs = bgfx::createShader(bgfx::copy(vs_clear_glsl, sizeof(vs_clear_glsl)));
        const auto fs = bgfx::createShader(bgfx::copy(fs_clear1_glsl, sizeof(fs_clear1_glsl)));
        const auto program = bgfx::createProgram(vs, fs, true);
        const auto query = bgfx::createOcclusionQuery();
        if (!bgfx::isValid(program) || !bgfx::isValid(query)) return 9;
        const auto submitQuery = [&](bgfx::FrameBufferHandle target, uint16_t size, bool clipped = false)
        {
            bgfx::setViewFrameBuffer(0, target);
            bgfx::setViewRect(0, 0, 0, size, size);
            bgfx::setVertexBuffer(0, buffer);
            bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            if (clipped) bgfx::setScissor(size + 1, size + 1, 1, 1);
            bgfx::submit(0, program, query);
            bgfx::frame();
        };
        const auto waitForResult = [&]()
        {
            for (int frame = 0; frame < 32; ++frame)
            {
                touch(0, defaultFb, 16);
                bgfx::frame();
                if (bgfx::getResult(query) != bgfx::OcclusionQueryResult::NoResult) return true;
            }
            return false;
        };

        phase("occlusion-query");
        const bool testReuse = std::strcmp(mode, "occlusion-reuse") == 0;
        if (testReuse)
        {
            submitQuery(defaultFb, 16);
            if (!waitForResult()) return 15;
        }

        submitQuery(queryTarget, querySize);
        if (control != waitForResult()) return 16;

        if (testReuse)
        {
            for (int frame = 0; frame < 4; ++frame)
            {
                bgfx::setViewFrameBuffer(0, windowFb);
                bgfx::setViewRect(0, 0, 0, 64, 64);
                for (bool visible : {false, true})
                {
                    bgfx::setCondition(query, visible);
                    bgfx::setVertexBuffer(0, buffer);
                    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                    bgfx::submit(0, program);
                }
                bgfx::frame();
            }
            const auto triangles = bgfx::getStats()->numPrims[bgfx::Topology::TriList];
            if (triangles != 2)
            {
                std::fprintf(stderr, "CHECK conditional draws rendered %u triangles, expected 2\n", triangles);
                return 17;
            }

            submitQuery(defaultFb, 16);
            if (!waitForResult()) return 18;
            submitQuery(windowFb, 64, true);
            if (waitForResult()) return 21;
        }
        bgfx::destroy(query);
        bgfx::destroy(buffer);
        bgfx::destroy(program);
    }
    else if (0 == std::strcmp(mode, "fallback-after"))
    {
        touch(0, defaultFb, 16);
        bgfx::frame();
    }
    else return 10;

    phase("cleanup");
    bgfx::setViewFrameBuffer(0, defaultFb);
    bgfx::setViewFrameBuffer(1, defaultFb);
    bgfx::setViewFrameBuffer(2, defaultFb);
    bgfx::destroy(windowFb);
    bgfx::destroy(secondFb);
    bgfx::frame();
    bgfx::shutdown();
    if (0 == std::strcmp(mode, "fallback-after"))
        bgfx::trace(__FILE__, __LINE__, "after callback: %s", "88% {teardown}");
    XDestroyWindow(display, second);
    XDestroyWindow(display, window);
    XDestroyWindow(display, anchor);
    XCloseDisplay(display);
    std::fprintf(stderr, "CHECK finished\n");
}