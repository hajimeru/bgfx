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
    Window replacement = None;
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
        || (std::strncmp(mode, "fault-", 6) == 0 && std::strcmp(mode, "fault-bind-flip-before") != 0
            && std::strcmp(mode, "fault-mainrestore-before") != 0 && !std::getenv("MXR_EGL_TEST_FLIP_BEFORE")))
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
    const bool timerAlloc = 0 == std::strncmp(mode, "fault-timeralloc", 16);
    const bool occAlloc = 0 == std::strncmp(mode, "fault-occalloc", 14);
    if (timerAlloc || occAlloc)
    {
        auto mark = reinterpret_cast<void (*)(uintptr_t, int)>(dlsym(RTLD_DEFAULT, "mxrEglTestFrame"));
        if (!mark) return 22;
        mark(anchor, 1);
    }
    if (!bgfx::init(init)) return 4;
    phase("main");
    if (timerAlloc || occAlloc)
    {
        auto deleted = reinterpret_cast<unsigned (*)(void)>(dlsym(RTLD_DEFAULT, "mxrEglTestDeletedQueries"));
        if (!deleted || deleted() != 3) return 32;
        if (occAlloc == bool(bgfx::getCaps()->supported & BGFX_CAPS_OCCLUSION_QUERY)) return 33;
        std::fprintf(stderr, "CHECK partial query allocation cleaned up\n");
    }
    auto getString = reinterpret_cast<PFNGLGETSTRINGPROC>(eglGetProcAddress("glGetString"));
    auto getInteger = reinterpret_cast<PFNGLGETINTEGERVPROC>(eglGetProcAddress("glGetIntegerv"));
    GLint profile = 0;
    getInteger(GL_CONTEXT_PROFILE_MASK, &profile);
    std::fprintf(stderr, "CHECK GL version=%s renderer=%s profile=0x%x\n",
                 getString(GL_VERSION), getString(GL_RENDERER), profile);
    const bool sideCreate = 0 == std::strncmp(mode, "fault-side", 10);
    auto windowFb = sideCreate ? bgfx::FrameBufferHandle{UINT16_MAX}
        : bgfx::createFrameBuffer(reinterpret_cast<void*>(window), 64, 64);
    if (!sideCreate && !bgfx::isValid(windowFb)) return 5;
    const auto secondFb = bgfx::createFrameBuffer(reinterpret_cast<void*>(second), 64, 64);
    if (!bgfx::isValid(secondFb)) return 5;
    bgfx::FrameBufferHandle defaultFb = BGFX_INVALID_HANDLE;
    const bool control = std::strstr(mode, "control") != nullptr;
    const auto queryTarget = control ? defaultFb : windowFb;
    const uint16_t querySize = control ? 16 : 64;

    if (std::strcmp(mode, "window-extent") == 0)
    {
        void* const native = reinterpret_cast<void*>(window);
        void* const other = reinterpret_cast<void*>(second);
        const uint32_t firstGeneration = bgfx::getWindowFrameBufferGeneration(windowFb, native);
        if (!firstGeneration) return 40;
        XMoveWindow(display, second, 140, 0);
        touch(1, windowFb, 64, 0xa02030ff);
        touch(2, secondFb, 64, 0x10b030ff);
        bgfx::frame();
        bgfx::frame();

        XResizeWindow(display, window, 96, 96);
        XSync(display, False);
        if (bgfx::resizeWindowFrameBuffer(windowFb, other, 96, 96)
         || bgfx::resizeWindowFrameBuffer(windowFb, native, 0, 0)) return 41;
        if (!bgfx::resizeWindowFrameBuffer(windowFb, native, 80, 80)
         || !bgfx::resizeWindowFrameBuffer(windowFb, native, 96, 96)) return 42;
        if (bgfx::getWindowFrameBufferGeneration(windowFb, native) != firstGeneration) return 43;
        touch(1, windowFb, 96, 0x2040c0ff);
        touch(2, secondFb, 64, 0x10b030ff);
        bgfx::requestScreenShot(windowFb, "grown-window");
        bgfx::requestScreenShot(secondFb, "unchanged-window");
        bgfx::frame();
        bgfx::frame();

        // Consume one more old-generation command before destruction and then
        // create a new native generation, possibly using the same slot.
        if (!bgfx::resizeWindowFrameBuffer(windowFb, native, 83, 83)) return 44;
        bgfx::setViewFrameBuffer(1, defaultFb);
        bgfx::destroy(windowFb);
        bgfx::frame();
        bgfx::frame();
        replacement = XCreateSimpleWindow(display, root, 0, 0, 48, 48, 0, 0, 0);
        XUnmapWindow(display, window);
        XMapWindow(display, replacement);
        XSync(display, False);
        void* const replacementNative = reinterpret_cast<void*>(replacement);
        windowFb = bgfx::createFrameBuffer(replacementNative, 48, 48);
        const uint32_t newGeneration = bgfx::getWindowFrameBufferGeneration(windowFb, replacementNative);
        if (!newGeneration || newGeneration == firstGeneration) return 45;
        if (bgfx::resizeWindowFrameBuffer(windowFb, native, 83, 83)) return 46;
        touch(1, windowFb, 48, 0xe04010ff);
        bgfx::requestScreenShot(windowFb, "new-generation");
        bgfx::frame();
        bgfx::frame();
        std::fprintf(stderr, "CHECK resize preserved generation=%u and replaced generation=%u\n",
                     firstGeneration, newGeneration);
    }
    else if (std::strncmp(mode, "resize", 6) == 0)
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
        const bool loseGl = 0 == std::strncmp(mode, "fault-lost-gl", 13);
        const bool testDraw = 0 == std::strncmp(mode, "fault-draw", 10) || loseGl;
        const bool incompleteFbo = nullptr != std::getenv("MXR_EGL_TEST_INCOMPLETE_FBO");
        const bool testDownload = 0 == std::strcmp(mode, "fault-download")
            || 0 == std::strcmp(mode, "fault-lost-readback");
        const bool testTextureStorage = 0 == std::strcmp(mode, "fault-texture-storage")
            || 0 == std::strcmp(mode, "fault-texture-name");
        const bool testResource = 0 == std::strcmp(mode, "fault-pre") || 0 == std::strcmp(mode, "fault-status")
            || testTextureStorage;
        const bool testDestroy = 0 == std::strcmp(mode, "fault-post");
        const bool testTextureUpdate = 0 == std::strcmp(mode, "fault-texture-update");
        const bool testRefresh = 0 == std::strncmp(mode, "fault-refresh", 13);
        const bool testMsaaSetup = 0 == std::strncmp(mode, "fault-msaa-", 11);
        const bool testRtt = 0 == std::strncmp(mode, "fault-rtt", 9) || testTextureUpdate || testRefresh;
        const bool testRttReadback = 0 == std::strncmp(mode, "fault-rtt-clear", 15) || testTextureUpdate || testRefresh;
        const bool testRttDepth = 0 == std::strcmp(mode, "fault-rtt-clear-depth");
        const bool unrelatedBlit = 0 == std::strcmp(mode, "fault-bind-blit");
        const bool testCopy = testRtt || unrelatedBlit || 0 == std::strcmp(mode, "fault-copy");
        const bool loseScreenshotContext = 0 == std::strcmp(mode, "fault-shotlost");
        const bool loseMain = 0 == std::strcmp(mode, "fault-lost-main");
        const bool deferredUpload = 0 == std::strcmp(mode, "fault-mainresources");
        const bool recoverMain = 0 == std::strncmp(mode, "fault-mainrestore", 17) || 0 == std::strcmp(mode, "fault-mainshot") || deferredUpload;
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
        const bool timerPool = 0 == std::strcmp(mode, "fault-timerpool");
        const bool occPool = 0 == std::strcmp(mode, "fault-occpool");
        const bool testMarker = 0 == std::strncmp(mode, "fault-marker", 12);
        const bool testLabel = 0 == std::strncmp(mode, "fault-label", 11);
        bgfx::OcclusionQueryHandle query = BGFX_INVALID_HANDLE;
        if (testQuery || occPool) query = bgfx::createOcclusionQuery();
        bgfx::VertexLayout layout;
        layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        static const float vertices[] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
        const auto buffer = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
        const auto vs = bgfx::createShader(bgfx::copy(vs_clear_glsl, sizeof(vs_clear_glsl)));
        const auto fs = bgfx::createShader(bgfx::copy(fs_clear1_glsl, sizeof(fs_clear1_glsl)));
        const auto program = bgfx::createProgram(vs, fs, true);
        fprintf(stderr, "FAULT windows A=%lu B=%lu\n", window, second);
        if (timerPool || timerAlloc) bgfx::setDebug(BGFX_DEBUG_PROFILER);
        const auto submit = [&](bgfx::ViewId view, bgfx::OcclusionQueryHandle occlusion = BGFX_INVALID_HANDLE)
        {
            bgfx::setVertexBuffer(0, buffer);
            bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            if (bgfx::isValid(occlusion)) bgfx::submit(view, program, occlusion);
            else bgfx::submit(view, program);
        };
        if (occPool)
        {
            bgfx::setViewRect(0, 0, 0, 16, 16);
            submit(0, query);
            for (int frame = 0; frame < 32 && bgfx::getResult(query) == bgfx::OcclusionQueryResult::NoResult; ++frame)
            {
                touch(0, defaultFb, 16);
                bgfx::frame();
            }
            if (bgfx::getResult(query) != bgfx::OcclusionQueryResult::Visible) return 34;
        }
        touch(1, windowFb, 64);
        touch(2, secondFb, 64, 0xe04010ff);
        bgfx::frame();
        bgfx::frame();
        bgfx::FrameBufferHandle offscreen = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle staging = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle image = BGFX_INVALID_HANDLE;
        uint8_t pixels[16 * 16 * 4];
        uint8_t rewrittenPixels[sizeof(pixels)] = {};
        std::memset(pixels, 0x5a, sizeof(pixels));
        uint8_t upload[sizeof(pixels)];
        uint8_t borrowedUpload[sizeof(pixels)];
        uint8_t uploadedPixels[sizeof(pixels)] = {};
        std::memset(upload, 0x39, sizeof(upload));
        std::memset(borrowedUpload, 0x6b, sizeof(borrowedUpload));
        int uploaded = 0;
        bgfx::TextureHandle deferredTexture = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle borrowedTexture = BGFX_INVALID_HANDLE;
        if (testDestroy || testCompute || testCopy || recoverMain)
        {
            if (testRttDepth)
            {
                bgfx::Attachment attachments[2];
                attachments[0].init(bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_RT));
                attachments[1].init(bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::D24S8, BGFX_TEXTURE_RT),
                                    bgfx::Access::Write, 0, 1, 0, BGFX_RESOLVE_NONE);
                offscreen = bgfx::createFrameBuffer(2, attachments, true);
            }
            else
            {
                offscreen = bgfx::createFrameBuffer(16, 16, bgfx::TextureFormat::RGBA8);
            }
            if (testCompute)
            {
                image = bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8,
                                              BGFX_TEXTURE_COMPUTE_WRITE);
                if (!bgfx::isValid(image)) return 29;
            }
            touch(0, offscreen, 16);
            bgfx::frame();
        }
        if (testResource || testCopy || testDownload || recoverMain || loseGl)
        {
            staging = bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8,
                                            BGFX_TEXTURE_READ_BACK | BGFX_TEXTURE_BLIT_DST);
            bgfx::frame();
        }
        const bool repeat = nullptr != std::getenv("MXR_EGL_TEST_REPEAT");
        const auto sampler = bgfx::createUniform("s_faultInput", bgfx::UniformType::Sampler);
        const int frames = timerPool ? 520 : occPool ? 260 : repeat || deferredUpload ? 6 : 4;
        const int restoredReadbackFrame = testRefresh && repeat ? frames : 3;
        uint32_t lastArmedFrame = 0;
        for (int frame = 1; frame <= frames; ++frame)
        {
            const bool intervalResize = 0 == std::strcmp(mode, "fault-interval-resize");
            mark((loseMain || testRtt || intervalResize || recoverMain) ? anchor : window, frame);
            if (sideCreate && (frame == 1 || frame == 2))
                windowFb = bgfx::createFrameBuffer(reinterpret_cast<void*>(window), 64, 64);
            if (sideCreate && frame == 2)
                bgfx::requestScreenShot(windowFb, "side-restored");
            if (recoverMain && frame == 1)
            {
                bgfx::readTexture(staging, pixels);
                bgfx::destroy(offscreen);
                offscreen = BGFX_INVALID_HANDLE;
            }
            if (deferredUpload && frame == 2)
            {
                const auto memory = bgfx::makeRef(upload, sizeof(upload), [](void*, void* count) { ++*static_cast<int*>(count); }, &uploaded);
                deferredTexture = bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8, 0, memory);
                borrowedTexture = bgfx::createTexture2D(16, 16, false, 1, bgfx::TextureFormat::RGBA8, 0,
                                                        bgfx::makeRef(borrowedUpload, sizeof(borrowedUpload)));
            }
            if (deferredUpload && frame == 5)
            {
                bgfx::blit(0, staging, 0, 0, deferredTexture);
                bgfx::readTexture(staging, uploadedPixels);
            }
            if (deferredUpload && frame == 6)
            {
                bgfx::blit(0, staging, 0, 0, borrowedTexture);
                bgfx::readTexture(staging, uploadedPixels);
            }
            if (recoverMain && frame == (deferredUpload ? 5 : 2))
            {
                bgfx::requestScreenShot(windowFb, "restored-a");
                bgfx::requestScreenShot(secondFb, "restored-b");
            }
            if (intervalResize && frame == 1) bgfx::reset(16, 16, BGFX_RESET_VSYNC | BGFX_RESET_FLIP_AFTER_RENDER);
            if (testRefresh && frame == 1) bgfx::reset(20, 20, BGFX_RESET_FLIP_AFTER_RENDER);
            if (testMsaaSetup || 0 == std::strcmp(mode, "fault-resolve"))
            {
                if (frame == 1) bgfx::reset(16, 16, BGFX_RESET_MSAA_X4 | BGFX_RESET_FLIP_AFTER_RENDER);
                touch(0, defaultFb, 16);
                if (testMsaaSetup && frame == 2)
                    bgfx::requestScreenShot(defaultFb, "msaa-restored-main");
            }
            if (testResource && frame == 1)
            {
                const uint64_t flags = testTextureStorage ? BGFX_TEXTURE_BLIT_DST : 0;
                offscreen = bgfx::createFrameBuffer(16, 16, bgfx::TextureFormat::RGBA8, flags);
                touch(0, offscreen, 16);
                if (testTextureStorage)
                    bgfx::blit(1, bgfx::getTexture(offscreen), 0, 0, staging, 0, 0, 16, 16);
                bgfx::blit(1, staging, 0, 0, bgfx::getTexture(offscreen), 0, 0, 16, 16);
                bgfx::readTexture(staging, pixels);
            }
            if (testTextureStorage && frame == 2)
            {
                bgfx::setViewFrameBuffer(0, defaultFb);
                bgfx::destroy(offscreen);
                offscreen = bgfx::createFrameBuffer(16, 16, bgfx::TextureFormat::RGBA8);
                touch(0, offscreen, 16, 0x1010e0ff);
                bgfx::blit(1, staging, 0, 0, bgfx::getTexture(offscreen), 0, 0, 16, 16);
                bgfx::readTexture(staging, rewrittenPixels);
            }
            if ((testDownload || loseGl) && frame == 1)
                bgfx::readTexture(staging, pixels);
            if (testCopy)
            {
                if (testTextureUpdate && frame <= 3)
                {
                    uint8_t color[16 * 16 * 4];
                    constexpr uint8_t rgba[] = {0x10, 0x10, 0xe0, 0xff};
                    for (unsigned i = 0; i < sizeof(color); i += sizeof(rgba))
                        std::memcpy(color + i, rgba, sizeof(rgba));
                    const uint16_t width = frame == 2 ? 8 : 16;
                    bgfx::updateTexture2D(bgfx::getTexture(offscreen), 0, 0, 0, 0, width, 16, bgfx::copy(color, width * 16 * 4));
                }
                else if (!testTextureUpdate && (!testRtt || frame != 2 || testRefresh))
                {
                    touch(0, offscreen, 16, 0x1010e0ff);
                    if (testRttDepth)
                        bgfx::setViewClear(0, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH | BGFX_CLEAR_STENCIL,
                                           0x1010e0ff, 0.4f, 3);
                }
                bgfx::blit(1, staging, 0, 0, bgfx::getTexture(offscreen), 0, 0, 16, 16);
                if (testRttReadback && frame == 1) bgfx::readTexture(staging, pixels);
                if (testRttReadback && frame == restoredReadbackFrame) bgfx::readTexture(staging, rewrittenPixels);
            }
            touch(1, windowFb, 64);
            touch(2, secondFb, 64, 0xe04010ff + (repeat ? uint32_t(frame - 1) << 8 : 0));
            if (testRtt)
            {
                bgfx::setTexture(0, sampler, bgfx::getTexture(offscreen));
                bgfx::setVertexBuffer(0, buffer);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(1, program);
            }
            if (testMain)
            {
                bgfx::setViewFrameBuffer(0, defaultFb);
                bgfx::setViewRect(0, 0, 0, 16, 16);
                bgfx::setVertexBuffer(0, buffer);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(0, program);
            }
            if (testQuery || occPool)
            {
                bgfx::setViewFrameBuffer(0, defaultFb);
                bgfx::setViewRect(0, 0, 0, 16, 16);
                if (!occPool || frame <= 257) submit(0, query);
                else
                {
                    for (bool visible : {false, true})
                    {
                        bgfx::setCondition(query, visible);
                        submit(0);
                    }
                }
            }
            if (timerPool || timerAlloc) touch(0, defaultFb, 16);
            if (testLabel && frame == 1) bgfx::setName(buffer, "injected-label");
            if (testMarker && frame == 1)
            {
                touch(0, defaultFb, 16);
                bgfx::setMarker("injected-marker");
                submit(0);
            }
            if (testCompute)
            {
                touch(0, offscreen, 16);
                bgfx::setImage(0, image, 0, bgfx::Access::Write, bgfx::TextureFormat::RGBA8);
                bgfx::dispatch(0, compute, 1, 1, 1);
            }
            if (testDraw && (!incompleteFbo || frame == 1))
            {
                bgfx::setVertexBuffer(0, buffer);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(1, program);
            }
            if (frame == 1 || ((timerPool || occPool) && frame == frames))
            {
                if (testDestroy)
                {
                    bgfx::setViewFrameBuffer(0, defaultFb);
                    bgfx::destroy(offscreen);
                    offscreen = BGFX_INVALID_HANDLE;
                }
                if (testMain || testMsaaSetup || 0 == std::strcmp(mode, "fault-resolve"))
                    bgfx::requestScreenShot(defaultFb, "fault-main-target");
                bgfx::requestScreenShot(windowFb, "fault-a");
                bgfx::requestScreenShot(secondFb, "fault-b");
            }
            if (incompleteFbo && !testRttReadback && frame == 2)
            {
                bgfx::requestScreenShot(windowFb, "fbo-restored-a");
                bgfx::requestScreenShot(secondFb, "fbo-restored-b");
            }
            if (testRttReadback && frame == restoredReadbackFrame)
                bgfx::requestScreenShot(windowFb, "rtt-restored-a");
            if (repeat)
            {
                char token[32];
                std::snprintf(token, sizeof(token), "repeat-b-%d", frame);
                if (frame != 1) bgfx::requestScreenShot(secondFb, token);
                if (frame == 6) bgfx::requestScreenShot(windowFb, "repeat-a-six");
            }
            if (sideCreate && frame == 1)
                bgfx::destroy(windowFb);
            lastArmedFrame = bgfx::frame();
            if (deferredUpload && frame == 2 && uploaded != 0) return 40;
            if (deferredUpload && frame == 4) std::memset(borrowedUpload, 0xa7, sizeof(borrowedUpload));
            if (deferredUpload && frame == 5 && (uploaded != 1 || std::memcmp(upload, uploadedPixels, sizeof(upload)) != 0)) return 41;
            if (recoverMain)
                std::fprintf(stderr, "CHECK main renderer frame=%d name=%s\n", frame, bgfx::getRendererName(bgfx::getRendererType()));
            if (frame == 1 && (0 == std::strncmp(mode, "fault-lost", 10) || loseScreenshotContext))
            {
                if (bgfx::getRendererType() != bgfx::RendererType::Noop) return 24;
                std::fprintf(stderr, "CHECK device-lost fallback is Noop\n");
            }
        }
        mark(window, -1);
        if (testRttReadback || testTextureStorage)
        {
            constexpr uint8_t expected[] = {0x10, 0x10, 0xe0, 0xff};
            for (unsigned i = 0; i < sizeof(rewrittenPixels); i += sizeof(expected))
                if (0 != std::memcmp(rewrittenPixels + i, expected, sizeof(expected))) return 43;
            std::fprintf(stderr, "CHECK rewritten RTT readback matches pixels\n");
        }
        if (deferredUpload)
        {
            for (uint8_t value : uploadedPixels) if (value != 0x6b) return 42;
            std::fprintf(stderr, "CHECK deferred upload completed once with original pixels\n");
            bgfx::destroy(deferredTexture);
            bgfx::destroy(borrowedTexture);
        }
        if (timerAlloc || timerPool)
        {
            const bgfx::Stats* stats = bgfx::getStats();
            if (stats->cpuTimeBegin == 0 || stats->cpuTimeEnd < stats->cpuTimeBegin
                || stats->gpuTimeBegin || stats->gpuTimeEnd || stats->gpuFrameNum) return 35;
            bool cpuView = false;
            for (uint16_t i = 0; i < stats->numViews; ++i)
            {
                const bgfx::ViewStats& view = stats->viewStats[i];
                if (view.view == 0 && view.cpuTimeBegin && view.cpuTimeEnd >= view.cpuTimeBegin
                    && !view.gpuTimeBegin && !view.gpuTimeEnd && !view.gpuFrameNum) cpuView = true;
            }
            if (!cpuView) return 36;
            std::fprintf(stderr, "CHECK CPU frame and view timing preserved without a GPU sample\n");
            if (timerPool)
            {
                for (int i = 0; i < 32 && bgfx::getStats()->gpuFrameNum <= lastArmedFrame; ++i)
                {
                    touch(0, defaultFb, 16);
                    bgfx::frame();
                }
                if (bgfx::getStats()->gpuFrameNum <= lastArmedFrame) return 38;
                std::fprintf(stderr, "CHECK GPU timing resumed with a fresh sample\n");
            }
            bgfx::setDebug(BGFX_DEBUG_NONE);
        }
        if (occPool)
        {
            if (bgfx::getResult(query) != bgfx::OcclusionQueryResult::NoResult
                || bgfx::getStats()->numPrims[bgfx::Topology::TriList] != 2) return 37;
            std::fprintf(stderr, "CHECK both conditional draws rendered without an occlusion result\n");
            submit(0, query);
            for (int i = 0; i < 32 && bgfx::getResult(query) == bgfx::OcclusionQueryResult::NoResult; ++i)
            {
                touch(0, defaultFb, 16);
                bgfx::frame();
            }
            if (bgfx::getResult(query) != bgfx::OcclusionQueryResult::Visible) return 39;
            std::fprintf(stderr, "CHECK occlusion resumed with a fresh sample\n");
        }
        bgfx::destroy(sampler);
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
    if (replacement != None) XDestroyWindow(display, replacement);
    XDestroyWindow(display, second);
    XDestroyWindow(display, window);
    XDestroyWindow(display, anchor);
    XCloseDisplay(display);
    std::fprintf(stderr, "CHECK finished\n");
}
