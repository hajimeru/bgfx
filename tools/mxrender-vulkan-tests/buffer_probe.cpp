#include <bgfx/bgfx.h>
#include <X11/Xlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

struct Geometry
{
    bgfx::VertexBufferHandle vertices = BGFX_INVALID_HANDLE;
    bgfx::IndexBufferHandle indices = BGFX_INVALID_HANDLE;
    bgfx::DynamicVertexBufferHandle dynamicVertices = BGFX_INVALID_HANDLE;
    bgfx::DynamicIndexBufferHandle dynamicIndices = BGFX_INVALID_HANDLE;

    void draw(bgfx::ProgramHandle program, bgfx::ViewId view = 0) const
    {
        if (bgfx::isValid(dynamicVertices))
            bgfx::setVertexBuffer(0, dynamicVertices, 0, 3);
        else
            bgfx::setVertexBuffer(0, vertices, 0, 3);
        if (bgfx::isValid(dynamicIndices))
            bgfx::setIndexBuffer(dynamicIndices, 0, 3);
        else
            bgfx::setIndexBuffer(indices, 0, 3);
        bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
        bgfx::submit(view, program);
    }

    void destroy() const
    {
        if (bgfx::isValid(vertices)) bgfx::destroy(vertices);
        if (bgfx::isValid(indices)) bgfx::destroy(indices);
        if (bgfx::isValid(dynamicVertices)) bgfx::destroy(dynamicVertices);
        if (bgfx::isValid(dynamicIndices)) bgfx::destroy(dynamicIndices);
    }
};

static bgfx::ShaderHandle loadShader(const char* path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0) return BGFX_INVALID_HANDLE;
    input.seekg(0);
    const auto* bytes = bgfx::alloc(uint32_t(size));
    if (!input.read(reinterpret_cast<char*>(bytes->data), size)) std::abort();
    return bgfx::createShader(bytes);
}

int main(int argc, char** argv)
{
    if (argc != 3) return 2;
    const char* kind = argv[1];
    const char* fault = argv[2];
    const bool dynamic = std::strstr(kind, "dynamic") != nullptr;
    const bool unusedStorage = std::strstr(kind, "unused-storage") != nullptr;
    const uint16_t dynamicFlags = std::strstr(kind, "dedicated") ? BGFX_BUFFER_COMPUTE_READ : BGFX_BUFFER_NONE;
    const bool vertex = std::strstr(kind, "vertex") != nullptr;
    const bool upload = std::strcmp(fault, "map") == 0 || std::strcmp(fault, "staging") == 0 || std::strcmp(fault, "control-large") == 0;
    const bool control = std::strncmp(fault, "control", 7) == 0;
    auto* display = XOpenDisplay(nullptr);
    if (!display) return 3;
    const auto root = DefaultRootWindow(display);
    const auto a = XCreateSimpleWindow(display, root, 0, 0, 64, 64, 0, 0, 0);
    const auto b = XCreateSimpleWindow(display, root, 80, 0, 64, 64, 0, 0, 0);
    XMapWindow(display, a);
    XMapWindow(display, b);
    XSync(display, False);

    bgfx::renderFrame();
    bgfx::Init init;
    init.type = bgfx::RendererType::Vulkan;
    init.fallback = false;
    init.platformData.ndt = display;
    init.platformData.nwh = reinterpret_cast<void*>(a);
    init.resolution.width = init.resolution.height = 64;
    init.resolution.reset = BGFX_RESET_FLIP_AFTER_RENDER;
    if (!bgfx::init(init)) return 4;
    const auto targetB = bgfx::createFrameBuffer(reinterpret_cast<void*>(b), 64, 64);
    const auto vs = loadShader("../buffer_vs.bin");
    const auto fs = loadShader("../buffer_fs.bin");
    if (!bgfx::isValid(vs) || !bgfx::isValid(fs)) return 5;
    const auto program = bgfx::createProgram(vs, fs, true);
    bgfx::frame();

    bgfx::VertexLayout layout;
    layout.begin(bgfx::RendererType::Vulkan).add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
    static const float positions[] = {-1.0f, -1.0f, 0.0f, 3.0f, -1.0f, 0.0f, -1.0f, 3.0f, 0.0f};
    static const uint16_t indices[] = {0, 1, 2};
    Geometry healthy;
    if (unusedStorage)
    {
        healthy.vertices = bgfx::createVertexBuffer(bgfx::copy(positions, sizeof(positions)), layout);
        healthy.indices = bgfx::createIndexBuffer(bgfx::copy(indices, sizeof(indices)));
        bgfx::frame();
    }
    std::vector<float> largeVertex;
    std::vector<uint16_t> largeIndex;
    if (upload && vertex)
    {
        largeVertex.resize(((17 << 20) / (3 * sizeof(float)) + 1) * 3);
        std::memcpy(largeVertex.data(), positions, sizeof(positions));
    }
    else if (upload)
    {
        largeIndex.resize((17 << 20) / sizeof(uint16_t));
        std::memcpy(largeIndex.data(), indices, sizeof(indices));
    }

    auto create = [&] {
        Geometry geometry;
        if (dynamic && vertex)
        {
            geometry.dynamicVertices = bgfx::createDynamicVertexBuffer(upload ? uint32_t(largeVertex.size()/3) : 3, layout, dynamicFlags);
            bgfx::update(geometry.dynamicVertices, 0, upload
                ? bgfx::copy(largeVertex.data(), uint32_t(largeVertex.size()*sizeof(float)))
                : bgfx::copy(positions, sizeof(positions)));
        }
        else
        {
            geometry.vertices = bgfx::createVertexBuffer(vertex && upload
                ? bgfx::copy(largeVertex.data(), uint32_t(largeVertex.size()*sizeof(float)))
                : bgfx::copy(positions, sizeof(positions)), layout, unusedStorage ? BGFX_BUFFER_COMPUTE_READ : BGFX_BUFFER_NONE);
        }
        if (dynamic && !vertex)
        {
            geometry.dynamicIndices = bgfx::createDynamicIndexBuffer(upload ? uint32_t(largeIndex.size()) : 3, dynamicFlags);
            bgfx::update(geometry.dynamicIndices, 0, upload
                ? bgfx::copy(largeIndex.data(), uint32_t(largeIndex.size()*sizeof(uint16_t)))
                : bgfx::copy(indices, sizeof(indices)));
        }
        else
        {
            geometry.indices = bgfx::createIndexBuffer(!vertex && upload
                ? bgfx::copy(largeIndex.data(), uint32_t(largeIndex.size()*sizeof(uint16_t)))
                : bgfx::copy(indices, sizeof(indices)));
        }
        return geometry;
    };

    auto frame = [&](const Geometry& geometry, int sequence) {
        fprintf(stderr, "BUFFER_TEST frame=%d\n", sequence);
        bgfx::setViewRect(0, 0, 0, 64, 64);
        bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x2040a0ff);
        bgfx::touch(0);
        geometry.draw(program);
        bgfx::setViewFrameBuffer(1, targetB);
        bgfx::setViewRect(1, 0, 0, 64, 64);
        bgfx::setViewClear(1, BGFX_CLEAR_COLOR, 0xa04020ff + (uint32_t(sequence) << 8));
        bgfx::touch(1);
        if (unusedStorage)
        {
            bgfx::setBuffer(1, geometry.vertices, bgfx::Access::Read);
            healthy.draw(program, 1);
        }
        const char* aShots[] = {"a-failure", "a-retry", "a-recreate"};
        const char* bShots[] = {"b-failure", "b-retry", "b-recreate"};
        bgfx::requestScreenShot(BGFX_INVALID_HANDLE, aShots[sequence]);
        bgfx::requestScreenShot(targetB, bShots[sequence]);
        const char number[] = {char('0' + sequence), '\0'};
        setenv("MXR_VK_BUFFER_FRAME", number, 1);
        bgfx::frame();
        unsetenv("MXR_VK_BUFFER_FRAME");
    };

    Geometry geometry;
    if (dynamic && upload)
    {
        geometry = create();
        bgfx::setViewRect(0, 0, 0, 64, 64);
        geometry.draw(program);
        bgfx::frame();
    }
    if (!control)
    {
        setenv("MXR_VK_BUFFER_KIND", kind, 1);
        setenv("MXR_VK_BUFFER_FAULT", fault, 1);
    }
    if (dynamic && upload && !control)
    {
        if (vertex)
        {
            std::fill(largeVertex.begin(), largeVertex.end(), 0.0f);
            bgfx::update(geometry.dynamicVertices, 0, bgfx::copy(largeVertex.data(), uint32_t(largeVertex.size()*sizeof(float))));
        }
        else
        {
            std::fill(largeIndex.begin(), largeIndex.end(), uint16_t(0));
            bgfx::update(geometry.dynamicIndices, 0, bgfx::copy(largeIndex.data(), uint32_t(largeIndex.size()*sizeof(uint16_t))));
        }
    }
    else if (!dynamic || !upload)
    {
        geometry = create();
    }
    frame(geometry, 0);
    auto targetId = [&](const Geometry& buffers) {
        if (dynamic)
            return vertex ? buffers.dynamicVertices.idx : buffers.dynamicIndices.idx;
        return vertex ? buffers.vertices.idx : buffers.indices.idx;
    };
    const uint16_t originalHandle = targetId(geometry);
    unsetenv("MXR_VK_BUFFER_FAULT");
    unsetenv("MXR_VK_BUFFER_KIND");
    if (upload && vertex)
        std::memcpy(largeVertex.data(), positions, sizeof(positions));
    else if (upload)
        std::memcpy(largeIndex.data(), indices, sizeof(indices));

    if (dynamic && upload)
    {
        if (vertex)
            bgfx::update(geometry.dynamicVertices, 0, bgfx::copy(largeVertex.data(), uint32_t(largeVertex.size()*sizeof(float))));
        else
            bgfx::update(geometry.dynamicIndices, 0, bgfx::copy(largeIndex.data(), uint32_t(largeIndex.size()*sizeof(uint16_t))));
        frame(geometry, 1);
    }
    geometry.destroy();
    for (int i = 0; i < 5; ++i) bgfx::frame();

    geometry = create();
    fprintf(stderr, "BUFFER_TEST original=%u recreated=%u\n", unsigned(originalHandle), unsigned(targetId(geometry)));
    frame(geometry, dynamic && upload ? 2 : 1);
    geometry.destroy();
    healthy.destroy();
    bgfx::destroy(program);
    bgfx::destroy(targetB);
    bgfx::shutdown();
    XDestroyWindow(display, b);
    XDestroyWindow(display, a);
    XCloseDisplay(display);
    return 0;
}
