#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct TestCallback final : bgfx::CallbackI
{
    void fatal(const char*, uint16_t, bgfx::Fatal::Enum, const char* message) override
    {
        fprintf(stderr, "VK_TEST fatal=%s\n", message);
        std::abort();
    }
    void traceVargs(const char*, uint16_t, const char* format, va_list arguments) override
    {
        if (!std::strstr(format, "%c%c%c%c%c %19s, %s, %d: %s"))
            return;
        char message[16384];
        std::vsnprintf(message, sizeof(message), format, arguments);
        if (std::strstr(message, "Validation Error") || std::strstr(message, "SYNC-HAZARD"))
            fprintf(stderr, "%s\n", message);
    }
    void profilerBegin(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerBeginLiteral(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerEnd() override {}
    uint32_t cacheReadSize(uint64_t) override { return 0; }
    bool cacheRead(uint64_t, void*, uint32_t) override { return false; }
    void cacheWrite(uint64_t, const void*, uint32_t) override {}
    void screenShot(const char* token, uint32_t width, uint32_t height, uint32_t pitch,
                    bgfx::TextureFormat::Enum format, const void* pixels, uint32_t size, bool) override
    {
        const auto* color = static_cast<const unsigned char*>(pixels);
        const bool valid = width == 80 && height == 60 && pitch >= 320 && size == height * pitch && color
            && (format == bgfx::TextureFormat::BGRA8 ? color[2] == 0x20 && color[0] == 0xa0
                                                     : color[0] == 0x20 && color[2] == 0xa0);
        fprintf(stderr, "VK_TEST shot=%s result=%s\n", token, valid ? "success" : "bad-pixels");
    }
    void captureBegin(uint32_t, uint32_t, uint32_t, bgfx::TextureFormat::Enum, bool) override {}
    void captureEnd() override {}
    void captureFrame(const void*, uint32_t) override {}
};

static void failedScreenshot(const bgfx::OpenGLFault& fault, void*)
{
    if (fault.action == bgfx::OpenGLFaultAction::FailScreenshot)
        fprintf(stderr, "VK_TEST shot=%s result=failed\n", fault.screenshot);
}

int main(int argc, char** argv)
{
    const char* mode = argc == 2 ? argv[1] : "control";
    Display* display = XOpenDisplay(nullptr);
    if (!display)
        return 2;
    const Window window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 80, 60, 0, 0, 0);
    const Window second = XCreateSimpleWindow(display, DefaultRootWindow(display), 120, 0, 80, 60, 0, 0, 0);
    XMapWindow(display, window);
    XMapWindow(display, second);
    XSync(display, False);

    bgfx::renderFrame();
    TestCallback callback;
    bgfx::setOpenGLFaultCallback(failedScreenshot);
    bgfx::Init init;
    init.type = bgfx::RendererType::Vulkan;
    init.fallback = false;
    init.callback = &callback;
    init.platformData.ndt = display;
    init.platformData.nwh = reinterpret_cast<void*>(window);
    init.resolution.width = 80;
    init.resolution.height = 60;
    init.resolution.reset = BGFX_RESET_FLIP_AFTER_RENDER;
    if (!bgfx::init(init))
        return 3;

    const auto secondTarget = bgfx::createFrameBuffer(reinterpret_cast<void*>(second), 80, 60);
    const bool resize = std::strncmp(mode, "semaphore-", 10) == 0
        || std::strcmp(mode, "framebuffer") == 0 || std::strcmp(mode, "attachment") == 0;
    const bool screenshot = std::strncmp(mode, "shot-", 5) == 0;
    for (int frame = 0; frame != 8; ++frame)
    {
        int width = resize && frame >= 3 ? 96 : 80;
        if (frame == 3 && std::strcmp(mode, "control") != 0)
        {
            fprintf(stderr, "VK_TEST arm=%s\n", mode);
            setenv("MXR_VK_TEST_FAULT", mode, true);
            if (resize)
            {
                XResizeWindow(display, window, width, 60);
                XSync(display, False);
                bgfx::reset(width, 60, BGFX_RESET_FLIP_AFTER_RENDER);
            }
        }

        fprintf(stderr, "VK_TEST frame=%d\n", frame);
        bgfx::setViewRect(0, 0, 0, width, 60);
        bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x2020a0ff);
        if (frame != 3 || std::strcmp(mode, "shot-unreadable") != 0)
            bgfx::touch(0);
        bgfx::setViewFrameBuffer(1, secondTarget);
        bgfx::setViewRect(1, 0, 0, 80, 60);
        bgfx::setViewClear(1, BGFX_CLEAR_COLOR, 0x20a020ff);
        bgfx::touch(1);
        if (screenshot && frame == 3)
        {
            bgfx::requestScreenShot(BGFX_INVALID_HANDLE, "test-shot");
            if (std::strcmp(mode, "shot-duplicate") == 0)
                bgfx::requestScreenShot(BGFX_INVALID_HANDLE, "duplicate-shot");
        }
        bgfx::frame();
    }

    fprintf(stderr, "VK_TEST renderer=%s\n", bgfx::getRendererName(bgfx::getRendererType()));
    bgfx::destroy(secondTarget);
    bgfx::shutdown();
    bgfx::setOpenGLFaultCallback(nullptr);
    XDestroyWindow(display, second);
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    return 0;
}
