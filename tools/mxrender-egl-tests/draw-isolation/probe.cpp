#include "core/Runtime.h"

#include <QApplication>
#include <QFile>
#include <QTimer>
#include <QWindow>

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <stdexcept>

using mxr::bgfx_backend::detail::Runtime;

namespace
{
void require(bool condition, const char* reason)
{
    if (!condition)
        throw std::runtime_error(reason);
}

bgfx::ShaderHandle loadShader(const char* path)
{
    QFile file(QString::fromUtf8(path));
    require(file.open(QIODevice::ReadOnly), "cannot open shader");
    const auto bytes = file.readAll();
    return bgfx::createShader(bgfx::copy(bytes.constData(), static_cast<uint32_t>(bytes.size())));
}

void describe(const char* name, const std::optional<QImage>& result)
{
    if (!result || result->isNull())
    {
        std::fprintf(stderr, "PIXELS %s %s\n", name, result ? "empty" : "pending");
        return;
    }
    const auto& image = *result;
    std::fprintf(stderr, "PIXELS %s %06x %06x %06x\n", name,
                 image.pixel(10, 32) & 0xffffff, image.pixel(32, 32) & 0xffffff,
                 image.pixel(54, 32) & 0xffffff);
}
}

int main(int argc, char** argv)
{
    if (argc != 5)
        return 2;
    QApplication app(argc, argv);
    try
    {
        const QByteArray mode = argv[1];
        using Arm = void (*)(const char*);
        const auto arm = reinterpret_cast<Arm>(dlsym(RTLD_DEFAULT, "mxrDrawIsolationArm"));
        require(arm != nullptr, "draw test hook missing");
        auto& graphics = Runtime::acquire(mxr::bgfx_backend::Renderer::OpenGL, {});
        QWindow affected, independent;
        affected.setGeometry(0, 0, 64, 64);
        independent.setGeometry(80, 0, 64, 64);
        affected.show();
        independent.show();
        QCoreApplication::processEvents();
        const auto target = bgfx::createFrameBuffer(reinterpret_cast<void*>(affected.winId()), 64, 64);
        const auto other = bgfx::createFrameBuffer(reinterpret_cast<void*>(independent.winId()), 64, 64);
        require(bgfx::isValid(target) && bgfx::isValid(other), "window framebuffer unavailable");
        const bool computeMode = mode.startsWith("compute-");
        const auto computeView = computeMode ? graphics.allocateView() : bgfx::ViewId(-1);
        const auto view = graphics.allocateView();
        const auto otherView = graphics.allocateView();
        bgfx::setViewMode(view, bgfx::ViewMode::Sequential);

        const auto program = bgfx::createProgram(loadShader(argv[2]), loadShader(argv[3]), true);
        bgfx::ProgramHandle computeProgram = BGFX_INVALID_HANDLE;
        bgfx::TextureHandle computeOutputs[3] = {BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE, BGFX_INVALID_HANDLE};
        if (computeMode)
        {
            computeProgram = bgfx::createProgram(loadShader(argv[4]), true);
            require(bgfx::isValid(computeProgram), "compute program unavailable");
            bgfx::setViewMode(computeView, bgfx::ViewMode::Sequential);
            for (auto& output : computeOutputs)
                output = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
        }
        const auto color = bgfx::createUniform("u_drawColor", bgfx::UniformType::Vec4);
        const auto sampler = bgfx::createUniform("s_drawTexture", bgfx::UniformType::Sampler);
        const auto stale = bgfx::createUniform("u_removed", bgfx::UniformType::Vec4);
        bgfx::destroy(stale);
        bgfx::VertexLayout layout;
        layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        constexpr float middle[] = {-1.0f/3, -1, 0, 1.0f/3, -1, 0, -1.0f/3, 1, 0,
                                    -1.0f/3, 1, 0, 1.0f/3, -1, 0, 1.0f/3, 1, 0};
        bgfx::DynamicVertexBufferHandle dynamicMiddle = BGFX_INVALID_HANDLE;
        if (mode == "vertex-upload501")
            dynamicMiddle = bgfx::createDynamicVertexBuffer(bgfx::copy(middle, sizeof(middle)), layout);
        bgfx::VertexBufferHandle vertices[3];
        for (unsigned i = 0; i < 3; ++i)
        {
            const float left = -1.0f + 2.0f * float(i) / 3.0f;
            const float right = -1.0f + 2.0f * float(i + 1) / 3.0f;
            const float positions[] = {left, -1, 0, right, -1, 0, left, 1, 0,
                                       left, 1, 0, right, -1, 0, right, 1, 0};
            vertices[i] = bgfx::createVertexBuffer(bgfx::copy(positions, sizeof(positions)), layout);
        }
        constexpr uint8_t white[] = {255, 255, 255, 255};
        constexpr uint8_t tinted[] = {255, 128, 255, 255};
        const auto originalTexture = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8,
                                                          BGFX_TEXTURE_NONE, bgfx::copy(white, sizeof(white)));
        const auto differentTexture = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8,
                                                           BGFX_TEXTURE_NONE, bgfx::copy(tinted, sizeof(tinted)));
        constexpr uint8_t mipColors[] = {255, 0, 0, 255, 255, 0, 0, 255,
                                        255, 0, 0, 255, 255, 0, 0, 255, 255, 128, 255, 255};
        const auto mipped = bgfx::createTexture2D(2, 2, true, 1, bgfx::TextureFormat::RGBA8,
                                                  BGFX_TEXTURE_COMPUTE_WRITE);
        bgfx::updateTexture2D(mipped, 0, 0, 0, 0, 2, 2, bgfx::copy(mipColors, 16));
        bgfx::updateTexture2D(mipped, 0, 1, 0, 0, 1, 1, bgfx::copy(mipColors + 16, 4));
        const auto staleTexture = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8);
        const auto wrongSampler = bgfx::createUniform("u_wrongSampler", bgfx::UniformType::Vec4);
        bgfx::destroy(staleTexture);
        graphics.drain(5);

        int heartbeats = 0;
        QTimer timer;
        QObject::connect(&timer, &QTimer::timeout, &app, [&heartbeats] { ++heartbeats; });
        timer.start(0);
        constexpr float colors[3][4] = {{1, 0, 0, 1}, {1, 0, 1, 1}, {0, 1, 0, 1}};
        constexpr float untinted[] = {1, 1, 1, 1};
        std::fprintf(stderr, "TARGET view=%u window=%lu independent=%lu\n", view,
                     static_cast<unsigned long>(affected.winId()), static_cast<unsigned long>(independent.winId()));
        auto frame = [&](const QByteArray& scenario, const char* label) {
            std::fprintf(stderr, "FRAME %s\n", label);
            arm(scenario.constData());
            bgfx::VertexBufferHandle vertexForFrame = BGFX_INVALID_HANDLE;
            bgfx::IndexBufferHandle indexForFrame = BGFX_INVALID_HANDLE;
            if (mode == "vertex-storage501")
                vertexForFrame = bgfx::createVertexBuffer(bgfx::copy(middle, sizeof(middle)), layout);
            if (mode == "index-storage501")
            {
                constexpr uint16_t indices[] = {0, 1, 2, 3, 4, 5};
                indexForFrame = bgfx::createIndexBuffer(bgfx::copy(indices, sizeof(indices)));
            }
            if (bgfx::isValid(dynamicMiddle))
            {
                // A failed write leaves the previous middle rectangle. The same successful
                // write on the next frame moves it to the left on top of the red draw.
                constexpr float moved[] = {-1, -1, 0, -1.0f/3, -1, 0, -1, 1, 0,
                                            -1, 1, 0, -1.0f/3, -1, 0, -1.0f/3, 1, 0};
                bgfx::update(dynamicMiddle, 0, bgfx::copy(moved, sizeof(moved)));
            }
            if (computeMode)
            {
                for (unsigned i = 0; i < 3; ++i)
                {
                    const uint8_t mip = i == 1 && scenario == "compute-image-mip" ? 1 : 0;
                    bgfx::setImage(0, computeOutputs[i], mip, bgfx::Access::Write);
                    bgfx::setUniform(color, colors[i]);
                    bgfx::dispatch(computeView, computeProgram);
                }
            }
            bgfx::setViewFrameBuffer(view, target);
            bgfx::setViewRect(view, 0, 0, 64, 64);
            bgfx::setViewClear(view, BGFX_CLEAR_COLOR, 0x000000ff);
            for (unsigned i = 0; i < 3; ++i)
            {
                if (i == 1 && scenario.startsWith("compute-"))
                    continue;
                if (i == 1 && scenario == "bad-format")
                {
                    const auto invalid = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::Count);
                    require(!bgfx::isValid(invalid), "invalid texture format was accepted");
                    continue;
                }
                if ((i != 1 || scenario != "missing-uniform") && (i != 2 || !scenario.endsWith("-dependent")))
                {
                    auto handle = color;
                    if (i == 1 && scenario == "invalid-uniform") handle = BGFX_INVALID_HANDLE;
                    if (i == 1 && scenario == "stale-uniform") handle = stale;
                    if (i == 1 && scenario == "uniform-count")
                    {
                        constexpr float invalidValues[8] = {1, 0, 1, 1, 1, 0, 1, 1};
                        bgfx::setUniform(handle, invalidValues, 2);
                    }
                    else
                        bgfx::setUniform(handle, computeMode ? untinted : colors[i == 2 && scenario.endsWith("-same-value") ? 1 : i]);
                }
                if (computeMode)
                    bgfx::setTexture(0, sampler, computeOutputs[i]);
                else if (i != 0 && scenario == "texture-view501")
                    bgfx::setTexture(0, sampler, mipped, 0, 1, 1, 1);
                else if (i != 0 && scenario == "sampler-parameter500")
                    bgfx::setTexture(0, sampler, differentTexture, BGFX_SAMPLER_POINT | BGFX_SAMPLER_U_CLAMP);
                else if (i == 1 && scenario == "sampler-mip")
                    bgfx::setTexture(0, sampler, differentTexture, 0, 1, 1, 1);
                else if (i != 1 || scenario != "missing-sampler")
                {
                    const uint8_t stage = i == 1 && scenario == "sampler-stage" ? bgfx::getCaps()->limits.maxTextureSamplers : 0;
                    const auto texture = i == 1 && scenario == "stale-texture" ? staleTexture : i == 0 ? originalTexture : differentTexture;
                    bgfx::setTexture(stage, i == 1 && scenario == "sampler-type" ? wrongSampler : sampler, texture);
                }
                if (i == 1 && scenario == "vertex-offset")
                    bgfx::setVertexBuffer(0, vertices[i], 7, 0);
                else if (i == 1 && bgfx::isValid(vertexForFrame))
                    bgfx::setVertexBuffer(0, vertexForFrame);
                else if (i == 1 && bgfx::isValid(dynamicMiddle))
                    bgfx::setVertexBuffer(0, dynamicMiddle);
                else
                    bgfx::setVertexBuffer(0, vertices[i]);
                if (i == 1 && bgfx::isValid(indexForFrame))
                    bgfx::setIndexBuffer(indexForFrame);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(view, program);
            }
            bgfx::setViewFrameBuffer(otherView, other);
            bgfx::setViewRect(otherView, 0, 0, 64, 64);
            bgfx::setViewClear(otherView, BGFX_CLEAR_COLOR, 0x3050f0ff);
            bgfx::touch(otherView);
            const auto affectedShot = graphics.requestShot(target);
            const auto independentShot = graphics.requestShot(other);
            graphics.drain(3);
            QCoreApplication::processEvents();
            arm(nullptr);
            describe("affected", graphics.takeShot(affectedShot));
            describe("independent", graphics.takeShot(independentShot));
            if (bgfx::isValid(vertexForFrame)) bgfx::destroy(vertexForFrame);
            if (bgfx::isValid(indexForFrame)) bgfx::destroy(indexForFrame);
        };
        const int repeats = qEnvironmentVariableIntValue("MXR_DRAW_ISOLATION_REPEAT");
        for (int i = 0; i < (repeats > 0 ? repeats : 1); ++i)
            frame(mode, "tested");
        if (computeMode)
        {
            // A successful dispatch does not prove every texel was rewritten. Replace the invalid output.
            bgfx::destroy(computeOutputs[1]);
            computeOutputs[1] = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_COMPUTE_WRITE);
        }
        frame("control", "next");
        std::fprintf(stderr, "HEARTBEAT events=%d\n", heartbeats);
        require(heartbeats >= 2, "Qt event loop did not advance");

        bgfx::setViewFrameBuffer(view, BGFX_INVALID_HANDLE);
        bgfx::setViewFrameBuffer(otherView, BGFX_INVALID_HANDLE);
        bgfx::destroy(target);
        bgfx::destroy(other);
        bgfx::destroy(originalTexture);
        bgfx::destroy(differentTexture);
        bgfx::destroy(mipped);
        bgfx::destroy(program);
        if (computeMode)
        {
            bgfx::destroy(computeProgram);
            for (const auto output : computeOutputs)
                bgfx::destroy(output);
            graphics.releaseView(computeView);
        }
        bgfx::destroy(color);
        bgfx::destroy(sampler);
        bgfx::destroy(wrongSampler);
        for (const auto buffer : vertices)
            bgfx::destroy(buffer);
        if (bgfx::isValid(dynamicMiddle)) bgfx::destroy(dynamicMiddle);
        graphics.releaseView(view);
        graphics.releaseView(otherView);
        graphics.drain(4);
    }
    catch (const std::exception& exception)
    {
        std::fprintf(stderr, "FAIL %s\n", exception.what());
        return 1;
    }
}
