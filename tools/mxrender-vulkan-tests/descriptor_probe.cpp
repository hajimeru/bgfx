#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static bgfx::ShaderHandle shader(const char* filename)
{
    std::FILE* file = std::fopen(filename, "rb");
    if (!file)
        std::abort();
    std::fseek(file, 0, SEEK_END);
    const long length = std::ftell(file);
    std::rewind(file);
    if (length <= 0)
        std::abort();
    const auto* code = bgfx::alloc(static_cast<uint32_t>(length));
    if (std::fread(code->data, 1, length, file) != static_cast<size_t>(length))
        std::abort();
    std::fclose(file);
    return bgfx::createShader(code);
}

int main(int argc, char** argv)
{
    if (argc != 3)
        return 1;
    const char* workload = argv[1];
    const char* mode = argv[2];
    const bool graphics = std::strcmp(workload, "graphics") == 0;
    const bool compute = std::strcmp(workload, "compute") == 0;
    const bool recreateProgram = std::strcmp(mode, "shader") == 0 || std::strcmp(mode, "layout") == 0;
    const bool coldCompute = compute && std::strcmp(mode, "pipeline") == 0;
    Display* display = XOpenDisplay(nullptr);
    if (!display)
        return 2;
    const Window main = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 80, 60, 0, 0, 0);
    const Window second = XCreateSimpleWindow(display, DefaultRootWindow(display), 120, 0, 80, 60, 0, 0, 0);
    XMapWindow(display, main);
    XMapWindow(display, second);
    XSync(display, False);

    bgfx::renderFrame();
    bgfx::Init init;
    init.type = bgfx::RendererType::Vulkan;
    init.fallback = false;
    init.platformData.ndt = display;
    init.platformData.nwh = reinterpret_cast<void*>(main);
    init.resolution.width = 80;
    init.resolution.height = 60;
    init.resolution.reset = BGFX_RESET_FLIP_AFTER_RENDER;
    if (!bgfx::init(init))
        return 3;

    const auto secondTarget = bgfx::createFrameBuffer(reinterpret_cast<void*>(second), 80, 60);
    bgfx::ProgramHandle program = BGFX_INVALID_HANDLE;
    bgfx::VertexBufferHandle vertices = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle color = BGFX_INVALID_HANDLE;
    bgfx::TextureHandle image = BGFX_INVALID_HANDLE;
    if (graphics)
    {
        constexpr float triangle[] = {-1, -1, 0, 3, -1, 0, -1, 3, 0};
        bgfx::VertexLayout layout;
        layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        vertices = bgfx::createVertexBuffer(bgfx::copy(triangle, sizeof(triangle)), layout);
        color = bgfx::createUniform("u_probeColor", bgfx::UniformType::Vec4);
        if (!recreateProgram)
            program = bgfx::createProgram(shader("graphics-v.bin"), shader("graphics-f.bin"), true);
    }
    else if (compute)
    {
        if (!recreateProgram)
            program = bgfx::createProgram(shader("compute.bin"), true);
        image = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
    }
    else
    {
        bgfx::setDebug(BGFX_DEBUG_TEXT);
    }

    for (int frame = -4; frame < 4; ++frame)
    {
        if (frame == 1 && std::strcmp(mode, "control") != 0)
            setenv("MXR_VK_DESCRIPTOR_FAILURE", mode, 1);
        else if (frame != 1)
            unsetenv("MXR_VK_DESCRIPTOR_FAILURE");
        if (frame >= 0)
        {
            setenv("MXR_VK_DESCRIPTOR_FRAME", frame == 0 ? "0" : frame == 1 ? "1" : frame == 2 ? "2" : "3", 1);
            std::fprintf(stderr, "DESC_TEST frame=%d\n", frame);
        }
        if (recreateProgram && (frame == 1 || frame == 2))
        {
            if (bgfx::isValid(program))
                bgfx::destroy(program);
            program = graphics
                ? bgfx::createProgram(shader("graphics-v.bin"), shader("graphics-f.bin"), true)
                : bgfx::createProgram(shader("compute.bin"), true);
        }
        bgfx::setViewRect(0, 0, 0, 80, 60);
        bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x202020ff);
        bgfx::touch(0);
        bgfx::setViewFrameBuffer(1, secondTarget);
        bgfx::setViewRect(1, 0, 0, 80, 60);
        bgfx::setViewClear(1, BGFX_CLEAR_COLOR, 0x20a020ff);
        bgfx::touch(1);

        const int count = frame == 1 && std::strcmp(mode, "limit") == 0 ? 80
            : frame == 1 && std::strcmp(mode, "reuse") == 0 ? 2 : 1;
        for (int item = 0; item < count; ++item)
        {
            if (graphics && bgfx::isValid(program))
            {
                constexpr float rgba[] = {0.3f, 0.6f, 0.9f, 1.0f};
                bgfx::setUniform(color, rgba);
                bgfx::setVertexBuffer(0, vertices);
                const bool alternatePipeline = frame >= 1
                    && (std::strcmp(mode, "pipeline") == 0 || std::strcmp(mode, "cache") == 0);
                bgfx::setState(BGFX_STATE_WRITE_RGB | (alternatePipeline ? 0 : BGFX_STATE_WRITE_A));
                const bgfx::ViewId view = item == 1 && std::strcmp(mode, "reuse") == 0 ? 1 : 0;
                bgfx::submit(view, program);
            }
            else if (compute && bgfx::isValid(program) && (!coldCompute || frame >= 1))
            {
                bgfx::setImage(0, image, 0, bgfx::Access::Write);
                bgfx::dispatch(2, program, 1, 1, 1);
            }
            else if (!graphics && !compute)
            {
                bgfx::dbgTextClear();
                bgfx::dbgTextPrintf(1, 1, 0x0f, "Test BGFX descriptor");
            }
        }
        if (graphics && frame >= 0)
        {
            char screenshot[32];
            std::snprintf(screenshot, sizeof(screenshot), "%s-graphics-%d", mode, frame);
            bgfx::requestScreenShot(BGFX_INVALID_HANDLE, screenshot);
            if (frame == 1 && std::strcmp(mode, "reuse") == 0)
                bgfx::requestScreenShot(secondTarget, "reuse-secondary");
        }
        bgfx::frame();
    }

    unsetenv("MXR_VK_DESCRIPTOR_FRAME");
    if (bgfx::isValid(image))
        bgfx::destroy(image);
    if (bgfx::isValid(program))
        bgfx::destroy(program);
    if (bgfx::isValid(vertices))
        bgfx::destroy(vertices);
    if (bgfx::isValid(color))
        bgfx::destroy(color);
    bgfx::destroy(secondTarget);
    bgfx::shutdown();
    XDestroyWindow(display, second);
    XDestroyWindow(display, main);
    XCloseDisplay(display);
    return 0;
}
