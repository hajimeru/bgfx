#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
constexpr unsigned kSize = 48;

struct Callback final : bgfx::CallbackI
{
    void fatal(const char*, uint16_t, bgfx::Fatal::Enum code, const char* message) override
    {
        std::fprintf(stderr, "FATAL code=%d %s\n", code, message);
        std::abort();
    }

    void traceVargs(const char*, uint16_t, const char* format, va_list args) override
    {
        std::vfprintf(stderr, format, args);
    }

    void profilerBegin(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerBeginLiteral(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerEnd() override {}
    uint32_t cacheReadSize(uint64_t key) override { return reportMissingCache && key == cacheKey ? cacheSize : 0; }
    bool cacheRead(uint64_t, void*, uint32_t) override
    {
        ++cacheReads;
        return false;
    }
    void cacheWrite(uint64_t key, const void*, uint32_t size) override
    {
        ++cacheWrites;
        cacheKey = key;
        cacheSize = size;
    }
    void screenShot(const char*, uint32_t, uint32_t, uint32_t, bgfx::TextureFormat::Enum, const void*, uint32_t, bool) override {}
    void captureBegin(uint32_t, uint32_t, uint32_t, bgfx::TextureFormat::Enum, bool) override {}
    void captureEnd() override {}
    void captureFrame(const void*, uint32_t) override {}

    unsigned cacheWrites = 0;
    unsigned cacheReads = 0;
    bool reportMissingCache = false;
    uint64_t cacheKey = 0;
    uint32_t cacheSize = 0;
};

bgfx::ShaderHandle shader(char stage, const char* source)
{
    // An ordinary version 11 GL shader record, with matching interface hashes and no uniforms.
    std::vector<uint8_t> bytes = {uint8_t(stage), 'S', 'H', 11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const auto length = static_cast<uint32_t>(std::strlen(source));
    for (unsigned shift = 0; shift != 32; shift += 8)
        bytes.push_back(uint8_t(length >> shift));
    bytes.insert(bytes.end(), source, source + length + 1);
    return bgfx::createShader(bgfx::copy(bytes.data(), static_cast<uint32_t>(bytes.size())));
}

constexpr auto kVertex = R"(#version 150
in vec3 a_position;
out vec3 materialColor;
void main() {
    materialColor = vec3(1, 0, 1);
    gl_Position = vec4(a_position, 1);
}
)";
constexpr auto kFragment = R"(#version 150
in vec3 materialColor;
out vec4 bgfx_FragColor;
void main() { bgfx_FragColor = vec4(materialColor, 1); }
)";
constexpr auto kCompileFailure = R"(#version 150
out vec4 bgfx_FragColor;
void main() { bgfx_FragColor = missing_value; }
)";
constexpr auto kLinkFailure = R"(#version 150
in vec4 materialColor;
out vec4 bgfx_FragColor;
void main() { bgfx_FragColor = materialColor; }
)";

bgfx::ProgramHandle program(const char* fragment)
{
    const auto vs = shader('V', kVertex);
    const auto fs = shader('F', fragment);
    return bgfx::createProgram(vs, fs, true);
}

bool pixel(XImage& image, unsigned x, unsigned long expected)
{
    return (XGetPixel(&image, x, kSize / 2) & 0xffffff) == expected;
}
}

int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    const bool cacheMiss = std::strcmp(argv[1], "cache-miss") == 0;
    const bool control = std::strcmp(argv[1], "control") == 0 || cacheMiss;
    const bool compileFailure = std::strcmp(argv[1], "compile") == 0;
    if (!control && !compileFailure && std::strcmp(argv[1], "link") != 0) return 2;

    XInitThreads();
    auto* display = XOpenDisplay(nullptr);
    if (!display) return 3;
    const auto root = DefaultRootWindow(display);
    const auto anchor = XCreateSimpleWindow(display, root, 0, 0, 8, 8, 0, 0, 0);
    const auto affected = XCreateSimpleWindow(display, root, 32, 0, kSize, kSize, 0, 0, 0);
    const auto independent = XCreateSimpleWindow(display, root, 96, 0, kSize, kSize, 0, 0, 0);
    XMapWindow(display, affected);
    XMapWindow(display, independent);
    XSync(display, False);

    Callback callback;
    bgfx::renderFrame();
    bgfx::Init init;
    init.type = bgfx::RendererType::OpenGL;
    init.fallback = false;
    init.platformData.ndt = display;
    init.platformData.nwh = reinterpret_cast<void*>(anchor);
    init.resolution.width = 8;
    init.resolution.height = 8;
    init.resolution.reset = BGFX_RESET_FLIP_AFTER_RENDER;
    init.callback = &callback;
    if (!bgfx::init(init)) return 4;
    const auto target = bgfx::createFrameBuffer(reinterpret_cast<void*>(affected), kSize, kSize);
    const auto other = bgfx::createFrameBuffer(reinterpret_cast<void*>(independent), kSize, kSize);
    bgfx::VertexLayout layout;
    layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    bgfx::VertexBufferHandle vertices[3];
    for (unsigned i = 0; i < 3; ++i)
    {
        const float left = -1.0f + 2.0f * float(i) / 3.0f;
        const float right = -1.0f + 2.0f * float(i + 1) / 3.0f;
        const float positions[] = {left, -1, 0, right, -1, 0, left, 1, 0,
                                   left, 1, 0, right, -1, 0, right, 1, 0};
        vertices[i] = bgfx::createVertexBuffer(bgfx::copy(positions, sizeof(positions)), layout);
    }

    const auto good = program(kFragment);
    bgfx::frame();
    const unsigned initialWrites = callback.cacheWrites;
    callback.reportMissingCache = cacheMiss;
    std::fprintf(stderr, "TEST mode=%s\n", argv[1]);
    const auto optional = program(control ? kFragment : compileFailure ? kCompileFailure : kLinkFailure);
    bgfx::setViewMode(0, bgfx::ViewMode::Sequential);
    bgfx::setViewFrameBuffer(0, target);
    bgfx::setViewRect(0, 0, 0, kSize, kSize);
    bgfx::setViewFrameBuffer(1, other);
    bgfx::setViewRect(1, 0, 0, kSize, kSize);
    auto render = [&](bgfx::ProgramHandle material, bool visible, const char* phase, unsigned long independentColor) {
        bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x000000ff);
        for (unsigned i = 0; i < 3; ++i)
        {
            bgfx::setVertexBuffer(0, vertices[i]);
            bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
            bgfx::submit(0, 1 == i ? material : good);
        }
        bgfx::setViewClear(1, BGFX_CLEAR_COLOR, (independentColor << 8) | 0xff);
        bgfx::touch(1);
        bgfx::frame();
        XSync(display, False);
        auto* image = XGetImage(display, affected, 0, 0, kSize, kSize, AllPlanes, ZPixmap);
        auto* otherImage = XGetImage(display, independent, 0, 0, kSize, kSize, AllPlanes, ZPixmap);
        if (!image || !otherImage) return false;
        const bool valid = pixel(*image, 8, 0xff00ff) && pixel(*image, 24, visible ? 0xff00ff : 0)
            && pixel(*image, 40, 0xff00ff) && pixel(*otherImage, 24, independentColor);
        std::fprintf(stderr, "PIXELS phase=%s A=%06lx optional=%06lx B=%06lx C=%06lx cached=%u\n",
                     phase, XGetPixel(image, 8, 24), XGetPixel(image, 24, 24), XGetPixel(image, 40, 24),
                     XGetPixel(otherImage, 24, 24), callback.cacheWrites);
        XDestroyImage(image);
        XDestroyImage(otherImage);
        return valid;
    };
    const bool isolated = render(optional, control, "isolation", 0x3050f0);
    const bool cacheUnchanged = control || initialWrites == callback.cacheWrites;
    const bool cacheExercised = !cacheMiss || callback.cacheReads == 1;
    callback.reportMissingCache = false;
    bgfx::destroy(optional);
    bgfx::frame();
    const auto replacement = program(kFragment);
    const bool recovered = render(replacement, true, "recovery", 0x30d050);

    bgfx::destroy(replacement);
    bgfx::destroy(good);
    for (auto buffer : vertices) bgfx::destroy(buffer);
    bgfx::destroy(other);
    bgfx::destroy(target);
    bgfx::shutdown();
    XCloseDisplay(display);
    return isolated && cacheUnchanged && cacheExercised && recovered ? 0 : 5;
}
