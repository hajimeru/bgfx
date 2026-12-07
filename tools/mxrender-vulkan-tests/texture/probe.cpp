#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <array>
#include <cstdio>
#include <cstdlib>

static bgfx::ShaderHandle loadShader(const char* filename)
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

static bgfx::TextureHandle makeTexture(uint16_t width, uint16_t height, uint32_t rgba)
{
    std::array<uint8_t, 13 * 11 * 4> pixels;
    for (size_t i = 0; i < width * height; ++i)
        for (unsigned channel = 0; channel < 4; ++channel)
            pixels[i * 4 + channel] = (rgba >> (24 - channel * 8)) & 0xff;
    return bgfx::createTexture2D(width, height, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_SAMPLER_POINT, bgfx::copy(pixels.data(), width * height * 4));
}

int main(int argc, char** argv)
{
    if (argc != 2)
        return 1;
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
    const auto program = bgfx::createProgram(loadShader("vertex.bin"), loadShader("fragment.bin"), true);
    constexpr float triangle[] = {-1, -1, 0, 3, -1, 0, -1, 3, 0};
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    const auto vertices = bgfx::createVertexBuffer(bgfx::copy(triangle, sizeof(triangle)), layout);
    const auto sampler = bgfx::createUniform("s_probe", bgfx::UniformType::Sampler);
    const auto unusedSampler = bgfx::createUniform("s_unused", bgfx::UniformType::Sampler);
    const auto stable = makeTexture(4, 4, 0x30a050ff);
    constexpr uint32_t colors[] = { 0x106090ff, 0xe01020ff, 0x2080b0ff };

    for (int frame = -3; frame < 3; ++frame)
    {
        bgfx::TextureHandle candidate = stable;
        if (frame >= 0)
        {
            char number[8];
            std::snprintf(number, sizeof(number), "%d", frame);
            setenv("MXR_VK_TEXTURE_FRAME", number, 1);
            std::fprintf(stderr, "TEXTURE_TEST frame=%d\n", frame);
            if (frame == 1)
                setenv("MXR_VK_TEXTURE_FAULT", argv[1], 1);
            else
                unsetenv("MXR_VK_TEXTURE_FAULT");
            candidate = makeTexture(frame ? 13 : 4, frame ? 11 : 4, colors[frame]);
            std::fprintf(stderr, "TEXTURE_TEST handle=%u\n", unsigned(candidate.idx));
        }

        bgfx::setViewFrameBuffer(1, secondTarget);
        for (bgfx::ViewId view = 0; view < 2; ++view)
        {
            bgfx::setViewRect(view, 0, 0, 80, 60);
            bgfx::setViewClear(view, BGFX_CLEAR_COLOR, 0x202020ff);
            bgfx::touch(view);
            bgfx::setTexture(0, sampler, view == 0 ? candidate : stable);
            if (view == 1)
                bgfx::setTexture(1, unusedSampler, candidate);
            bgfx::setVertexBuffer(0, vertices);
            bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            bgfx::submit(view, program);
        }
        if (frame >= 0)
        {
            char path[32];
            std::snprintf(path, sizeof(path), "main-%d", frame);
            bgfx::requestScreenShot(BGFX_INVALID_HANDLE, path);
            std::snprintf(path, sizeof(path), "second-%d", frame);
            bgfx::requestScreenShot(secondTarget, path);
            bgfx::destroy(candidate);
        }
        bgfx::frame();
    }

    unsetenv("MXR_VK_TEXTURE_FRAME");
    bgfx::destroy(stable);
    bgfx::destroy(unusedSampler);
    bgfx::destroy(sampler);
    bgfx::destroy(vertices);
    bgfx::destroy(program);
    bgfx::destroy(secondTarget);
    bgfx::shutdown();
    XDestroyWindow(display, second);
    XDestroyWindow(display, main);
    XCloseDisplay(display);
    return 0;
}
