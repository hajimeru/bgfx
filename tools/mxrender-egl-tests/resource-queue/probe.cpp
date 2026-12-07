#include <bgfx/bgfx.h>
#include <EGL/egl.h>
#include <X11/Xlib.h>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace
{
using Clock = std::chrono::steady_clock;

struct Stats
{
    size_t outstandingBytes = 0;
    size_t outstandingRefs = 0;
    size_t outstandingTargetUpdates = 0;
    size_t totalRefs = 0;
    size_t totalReleased = 0;
    size_t readFailures = 0;
    size_t shotFailures = 0;
    size_t shotSuccesses = 0;
    size_t expectedReadFailures = 0;
    size_t expectedFailedShots = 0;
    size_t warmShotColors = 0;
    size_t segmentedShotColors = 0;
    size_t segmentedDependentSuccesses = 0;
    size_t segmentedDependentFailures = 0;
    uint8_t segmentBlue = 0;
};

struct Upload
{
    Stats* stats;
    size_t bytes;
    bool update;
};

void releaseUpload(void* data, void* user)
{
    auto* upload = static_cast<Upload*>(user);
    upload->stats->outstandingBytes -= upload->bytes;
    --upload->stats->outstandingRefs;
    if (upload->update)
        --upload->stats->outstandingTargetUpdates;
    ++upload->stats->totalReleased;
    std::free(upload);
    std::free(data);
}

const bgfx::Memory* allocateUpload(Stats& stats, uint32_t bytes, uint8_t value, bool update = false)
{
    auto* upload = static_cast<Upload*>(std::malloc(sizeof(Upload)));
    auto* data = static_cast<uint8_t*>(value ? std::malloc(bytes) : std::calloc(1, bytes));
    if (!data || !upload) std::abort();
    *upload = {&stats, bytes, update};
    if (value)
        std::memset(data, value, bytes);
    stats.outstandingBytes += bytes;
    ++stats.outstandingRefs;
    if (update)
        ++stats.outstandingTargetUpdates;
    ++stats.totalRefs;
    return bgfx::makeRef(data, bytes, releaseUpload, upload);
}

long rssKiB()
{
    FILE* file = std::fopen("/proc/self/status", "r");
    if (!file) return -1;
    char line[256];
    long result = -1;
    while (std::fgets(line, sizeof(line), file))
        if (std::sscanf(line, "VmRSS: %ld kB", &result) == 1) break;
    std::fclose(file);
    return result;
}

void receiveFault(const bgfx::OpenGLFault& fault, void* user)
{
    auto& stats = *static_cast<Stats*>(user);
    if (fault.action == bgfx::OpenGLFaultAction::FailReadback)
        ++stats.readFailures;
    else if (fault.action == bgfx::OpenGLFaultAction::FailScreenshot)
    {
        ++stats.shotFailures;
        if (fault.screenshot && std::strcmp(fault.screenshot, "segment-a") == 0)
            ++stats.segmentedDependentFailures;
    }
}

bgfx::ShaderHandle loadShader(const std::string& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto length = file.tellg();
    if (length <= 0) return BGFX_INVALID_HANDLE;
    const auto* memory = bgfx::alloc(uint32_t(length));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(memory->data), length)) std::abort();
    return bgfx::createShader(memory);
}

struct Callback final : bgfx::CallbackI
{
    explicit Callback(Stats& s) : stats(s) {}
    Stats& stats;

    void fatal(const char* path, uint16_t line, bgfx::Fatal::Enum category, const char* message) override
    {
        std::fprintf(stderr, "fatal %u %s:%u %s\n", unsigned(category), path, line, message);
        std::abort();
    }
    void traceVargs(const char*, uint16_t, const char* format, va_list args) override
    {
        if (std::strncmp(format, "EGL GL fault #", 14) != 0)
            return;
        std::vfprintf(stderr, format, args);
    }
    void profilerBegin(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerBeginLiteral(const char*, uint32_t, const char*, uint16_t) override {}
    void profilerEnd() override {}
    uint32_t cacheReadSize(uint64_t) override { return 0; }
    bool cacheRead(uint64_t, void*, uint32_t) override { return false; }
    void cacheWrite(uint64_t, const void*, uint32_t) override {}
    void screenShot(const char* token, uint32_t width, uint32_t height, uint32_t pitch, bgfx::TextureFormat::Enum format,
                    const void* data, uint32_t, bool) override
    {
        ++stats.shotSuccesses;
        if (std::strcmp(token, "segment-a") == 0)
        {
            ++stats.segmentedDependentSuccesses;
            return;
        }
        const bool segment = std::strcmp(token, "segment-b") == 0;
        if (!segment && std::strcmp(token, "recovery-a") != 0 && std::strcmp(token, "recovery-b") != 0)
            return;
        if (!data || (format != bgfx::TextureFormat::BGRA8 && format != bgfx::TextureFormat::RGBA8)
        || width != 64 || height != 64)
        {
            std::fprintf(stderr, "invalid recovery screenshot %s size=%ux%u format=%u\n", token, width, height, unsigned(format));
            return;
        }
        const auto* center = static_cast<const uint8_t*>(data) + height/2 * pitch + width/2 * 4;
        const bool a = std::strcmp(token, "recovery-a") == 0;
        const auto red = center[format == bgfx::TextureFormat::BGRA8 ? 2 : 0];
        const auto blue = center[format == bgfx::TextureFormat::BGRA8 ? 0 : 2];
        if (red == (a ? 0x30 : 0xe0) && center[1] == (a ? 0xc0 : 0x40) && blue == (a ? 0x40 : segment ? stats.segmentBlue : 0x10))
        {
            if (segment)
                ++stats.segmentedShotColors;
            else
                ++stats.warmShotColors;
        }
        else
            std::fprintf(stderr, "invalid recovery RGB %s %u,%u,%u\n", token, red, center[1], blue);
    }
    void captureBegin(uint32_t, uint32_t, uint32_t, bgfx::TextureFormat::Enum, bool) override {}
    void captureEnd() override {}
    void captureFrame(const void*, uint32_t) override {}
};
}

int main(int argc, char** argv)
{
    if (argc != 4) return 2;
    const char* mode = argv[1];
    const int frameCount = std::atoi(argv[2]);
    const int inputSize = std::atoi(argv[3]);
    if (frameCount < 1 || frameCount > 2000 || inputSize < 4 || inputSize > 1024) return 3;
    const auto size = uint16_t(inputSize);
    const auto uploadBytes = uint32_t(size) * uint32_t(size) * 4;
    const bool reject = std::strcmp(mode, "healthy") != 0;
    const bool commandPressure = std::strcmp(mode, "command-pressure") == 0;
    const bool largeCompound = std::strcmp(mode, "large-compound-shutdown") == 0;
    const bool upload = !commandPressure && std::strcmp(mode, "no-upload") != 0;
    const bool close = std::strcmp(mode, "close") == 0;
    const bool bounded = std::getenv("MXR_STRESS_EXPECT_BOUNDED") != nullptr;
    const bool segmented = std::strncmp(mode, "segmented", 9) == 0;
    const bool dependent = std::strcmp(mode, "segmented-dependent") == 0;
    const bool interrupted = std::strcmp(mode, "segmented-interrupted") == 0;
    const int episodes = std::strcmp(mode, "repeat") == 0 ? 2 : 1;

    const auto setWindows = reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(dlsym(RTLD_DEFAULT, "mxr_egl_stress_windows"));
    const auto setFault = reinterpret_cast<void (*)(int)>(dlsym(RTLD_DEFAULT, "mxr_egl_stress_fault"));
    const auto getCounts = reinterpret_cast<void (*)(unsigned long*, unsigned long*, unsigned long*)>(dlsym(RTLD_DEFAULT, "mxr_egl_stress_counts"));
    if (!setWindows || !setFault || !getCounts) return 4;
    Display* display = XOpenDisplay(nullptr);
    if (!display) return 5;
    const auto root = DefaultRootWindow(display);
    const auto a = XCreateSimpleWindow(display, root, 0, 0, 64, 64, 0, 0, 0);
    const auto b = XCreateSimpleWindow(display, root, 80, 0, 64, 64, 0, 0, 0);
    XMapWindow(display, a);
    XMapWindow(display, b);
    XSync(display, False);
    setWindows(a, b);

    bgfx::renderFrame();
    Stats stats;
    Callback callback(stats);
    bgfx::setOpenGLFaultCallback(receiveFault, &stats);
    bgfx::Init init;
    init.type = bgfx::RendererType::OpenGL;
    init.fallback = false;
    init.platformData.ndt = display;
    init.platformData.nwh = reinterpret_cast<void*>(a);
    init.callback = &callback;
    init.resolution.width = 64;
    init.resolution.height = 64;
    init.resolution.reset = BGFX_RESET_FLIP_AFTER_RENDER;
    if (!bgfx::init(init)) return 6;

    auto targetB = bgfx::createFrameBuffer(reinterpret_cast<void*>(b), 64, 64);
    const auto texture = bgfx::createTexture2D(size, size, false, 1, bgfx::TextureFormat::RGBA8);
    const auto tinyReadback = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
    const auto textureReadback = bgfx::createTexture2D(size, size, false, 1, bgfx::TextureFormat::RGBA8,
        BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
    if (!bgfx::isValid(targetB) || !bgfx::isValid(texture) || !bgfx::isValid(tinyReadback) || !bgfx::isValid(textureReadback))
        return 7;

    bgfx::ProgramHandle material = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle sample = BGFX_INVALID_HANDLE;
    bgfx::VertexBufferHandle triangle = BGFX_INVALID_HANDLE;
    if (dependent)
    {
        const auto* folder = std::getenv("MXR_STRESS_SHADER_DIR");
        if (!folder) return 16;
        const auto vertex = loadShader(std::string(folder) + "/stress_vs.bin");
        const auto fragment = loadShader(std::string(folder) + "/stress_fs.bin");
        if (!bgfx::isValid(vertex) || !bgfx::isValid(fragment)) return 17;
        material = bgfx::createProgram(vertex, fragment, true);
        sample = bgfx::createUniform("s_stress", bgfx::UniformType::Sampler);
        bgfx::VertexLayout layout;
        layout.begin(bgfx::RendererType::OpenGL).add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        const float positions[] = {-1.f, -1.f, 0.f, 3.f, -1.f, 0.f, -1.f, 3.f, 0.f};
        triangle = bgfx::createVertexBuffer(bgfx::copy(positions, sizeof(positions)), layout);
    }
    bgfx::TextureHandle independentReadback = BGFX_INVALID_HANDLE;
    std::array<uint8_t, 64> directRead{};
    if (segmented)
    {
        std::array<uint8_t, 64> pixels;
        pixels.fill(0x47);
        const auto source = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8,
                                                  BGFX_TEXTURE_NONE, bgfx::copy(pixels.data(), pixels.size()));
        independentReadback = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8,
                                                    BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK);
        if (!bgfx::isValid(source) || !bgfx::isValid(independentReadback)) return 18;
        bgfx::blit(2, independentReadback, 0, 0, source);
        bgfx::destroy(source);
    }

    std::vector<std::array<uint8_t, 64>> readbacks(size_t(frameCount) * episodes);
    for (auto& readback : readbacks)
        readback.fill(0xab);
    std::vector<uint8_t> recovered(uploadBytes);
    std::printf("mode,episode,phase,frame,elapsed_us,rss_kib,outstanding_bytes,outstanding_refs,total_refs,total_released,bind_failures,present_a,present_b,read_failures,shot_failures,shot_successes,outstanding_target_updates\n");

    auto render = [&](int episode, const char* phase, int frame, bool requestShots, bool recovering, bool replay = false) {
        if (!replay || dependent)
        {
            bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
            bgfx::setViewRect(0, 0, 0, 64, 64);
            bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x30c040ff);
            if (replay && dependent)
            {
                bgfx::setTexture(0, sample, texture);
                bgfx::setVertexBuffer(0, triangle);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(0, material);
            }
            else
            {
                bgfx::touch(0);
            }
        }
        if (bgfx::isValid(targetB))
        {
            bgfx::setViewFrameBuffer(1, targetB);
            bgfx::setViewRect(1, 0, 0, 64, 64);
            bgfx::setViewClear(1, BGFX_CLEAR_COLOR, replay ? 0xe04000ff | uint32_t(stats.segmentBlue) << 8 : 0xe04010ff);
            bgfx::touch(1);
        }
        if (requestShots)
        {
            if (!replay || dependent)
                bgfx::requestScreenShot(BGFX_INVALID_HANDLE, replay ? "segment-a" : recovering ? "recovery-a" : "during-a");
            if (bgfx::isValid(targetB))
                bgfx::requestScreenShot(targetB, replay ? "segment-b" : recovering ? "recovery-b" : "during-b");
        }
        const auto begin = Clock::now();
        bgfx::frame();
        const auto duration = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - begin).count();
        unsigned long binds, presentA, presentB;
        getCounts(&binds, &presentA, &presentB);
        std::printf("%s,%d,%s,%d,%lld,%ld,%zu,%zu,%zu,%zu,%lu,%lu,%lu,%zu,%zu,%zu,%zu\n",
            mode, episode, phase, frame, static_cast<long long>(duration), rssKiB(),
            stats.outstandingBytes, stats.outstandingRefs, stats.totalRefs, stats.totalReleased,
            binds, presentA, presentB, stats.readFailures, stats.shotFailures, stats.shotSuccesses,
            stats.outstandingTargetUpdates);
        std::fflush(stdout);
    };

    render(0, "warm", -2, false, false);
    render(0, "warm", -1, false, false);
    if (largeCompound)
    {
        constexpr uint32_t largeBufferBytes = 150u * 1024u * 1024u;
        const auto first = bgfx::createIndexBuffer(allocateUpload(stats, largeBufferBytes, 0));
        const auto second = bgfx::createIndexBuffer(allocateUpload(stats, largeBufferBytes, 0));
        if (!bgfx::isValid(first) || !bgfx::isValid(second)) return 23;
        const auto eglDisplay = eglGetCurrentDisplay();
        if (eglDisplay == EGL_NO_DISPLAY
            || eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE)
            return 24;
        setFault(true);
        render(0, "queued-before-fault", 0, false, false);
        unsigned long binds, presentA, presentB;
        getCounts(&binds, &presentA, &presentB);
        if (0 == binds || stats.outstandingRefs != 2 || stats.outstandingBytes != 2 * largeBufferBytes)
            return 25;
        bgfx::destroy(first);
        bgfx::destroy(second);
        bgfx::destroy(targetB);
        bgfx::destroy(texture);
        bgfx::destroy(textureReadback);
        bgfx::destroy(tinyReadback);
        bgfx::shutdown();
        bgfx::setOpenGLFaultCallback(nullptr);
        XDestroyWindow(display, b);
        XDestroyWindow(display, a);
        XCloseDisplay(display);
        return stats.totalReleased == 2 && stats.outstandingBytes == 0 ? 0 : 26;
    }
    uint8_t lastValue = 0;
    unsigned createRejects = 0;
    unsigned updateRejects = 0;
    size_t usefulBWhilePending = 0;
    size_t dependentASkips = 0;
    const std::string viewName(928, 'a');
    for (int episode = 0; episode < episodes; ++episode)
    {
        setFault(reject);
        render(episode, "arm", -1, false, false);
        for (int frame = 0; frame < frameCount; ++frame)
        {
            if (commandPressure)
            {
                for (int name = 0; name < 16; ++name)
                    bgfx::setViewName(3, viewName.c_str());
            }
            if (upload)
            {
                const auto st = bgfx::createTexture2D(size, size, false, 1, bgfx::TextureFormat::RGBA8,
                    BGFX_TEXTURE_NONE, allocateUpload(stats, uploadBytes, 0x33));
                if (bgfx::isValid(st))
                    bgfx::destroy(st);
                else
                    ++createRejects;
                const auto value = uint8_t(1 + (episode * frameCount + frame) % 251);
                const auto priorUpdates = stats.outstandingTargetUpdates;
                bgfx::updateTexture2D(texture, 0, 0, 0, 0, size, size, allocateUpload(stats, uploadBytes, value, true));
                if (stats.outstandingTargetUpdates > priorUpdates)
                    lastValue = value;
                else
                    ++updateRejects;
            }
            const auto readFrame = bgfx::readTexture(tinyReadback, readbacks[size_t(episode) * frameCount + frame].data());
            if (reject)
            {
                if (UINT32_MAX != readFrame)
                    ++stats.expectedReadFailures;
                stats.expectedFailedShots += 2;
            }
            render(episode, "submit", frame, true, false);
        }

        if (close)
        {
            bgfx::setViewFrameBuffer(1, BGFX_INVALID_HANDLE);
            bgfx::destroy(targetB);
            targetB = BGFX_INVALID_HANDLE;
            XDestroyWindow(display, b);
            XSync(display, False);
            render(episode, "close", frameCount, false, false);
        }

        setFault(false);
        if (bounded && upload && stats.outstandingBytes > 32u * 1024u * 1024u)
        {
            std::fprintf(stderr, "upload queue exceeded the outage budget: %zu\n", stats.outstandingBytes);
            return 16;
        }
        if (segmented)
        {
            for (int slice = 0; stats.outstandingRefs != 0 && slice < 256; ++slice)
            {
                const bool checkDirectRead = slice == 0;
                if (checkDirectRead)
                {
                    if (UINT32_MAX == bgfx::readTexture(independentReadback, directRead.data())) return 19;
                    bgfx::destroy(independentReadback);
                    independentReadback = BGFX_INVALID_HANDLE;
                }
                stats.segmentBlue = uint8_t(0x10 + slice % 128);
                unsigned long binds, presentA, presentB;
                getCounts(&binds, &presentA, &presentB);
                const auto validated = stats.segmentedShotColors;
                const auto failedA = stats.segmentedDependentFailures;
                const auto succeededA = stats.segmentedDependentSuccesses;
                render(episode, "replay", frameCount + slice, true, false, true);

                unsigned long actualBinds, actualA, actualB;
                getCounts(&actualBinds, &actualA, &actualB);
                if (stats.segmentedShotColors != validated + 1 || actualB != presentB + 1 || actualBinds != binds)
                {
                    std::fprintf(stderr, "independent B invalid at replay slice=%d refs=%zu\n", slice, stats.outstandingRefs);
                    return 14;
                }
                if (checkDirectRead && !std::all_of(directRead.begin(), directRead.end(), [](uint8_t value) { return value == 0x47; }))
                {
                    std::fprintf(stderr, "independent read before destroy returned invalid pixels during replay\n");
                    return 19;
                }
                if (stats.outstandingRefs != 0)
                    ++usefulBWhilePending;
                if (dependent && stats.outstandingTargetUpdates != 0)
                {
                    if (actualA != presentA || stats.segmentedDependentSuccesses != succeededA
                    || stats.segmentedDependentFailures != failedA + 1)
                    {
                        std::fprintf(stderr, "dependent A not skipped at replay slice=%d updates=%zu\n",
                                     slice, stats.outstandingTargetUpdates);
                        return 15;
                    }
                    ++dependentASkips;
                }
                stats.expectedFailedShots += stats.segmentedDependentFailures-failedA;
                if (interrupted && slice == 0 && stats.outstandingRefs != 0)
                {
                    const auto eglDisplay = eglGetCurrentDisplay();
                    if (eglDisplay == EGL_NO_DISPLAY
                        || eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT) != EGL_TRUE)
                        return 20;
                    setFault(true);
                    render(episode, "interrupted", frameCount + slice, false, false);
                    unsigned long newBinds, interruptedA, interruptedB;
                    getCounts(&newBinds, &interruptedA, &interruptedB);
                    if (newBinds == actualBinds || interruptedB != actualB || interruptedA != actualA)
                        return 20;
                    setFault(false);
                }
            }
        }
        const auto expectedColors = stats.warmShotColors + (close ? 1 : 2);
        unsigned long priorBinds, priorPresentA, priorPresentB;
        getCounts(&priorBinds, &priorPresentA, &priorPresentB);
        render(episode, "recover", frameCount, true, true);
        unsigned long currentBinds, currentPresentA, currentPresentB;
        getCounts(&currentBinds, &currentPresentA, &currentPresentB);
        if (currentPresentA != priorPresentA+1 || currentPresentB != priorPresentB+(close ? 0 : 1) || currentBinds != priorBinds)
        {
            std::fprintf(stderr, "unexpected recovery present counts prior=%lu,%lu,%lu current=%lu,%lu,%lu\n",
                         priorBinds, priorPresentA, priorPresentB, currentBinds, currentPresentA, currentPresentB);
            return 8;
        }
        if (bounded)
        {
            for (int slice = 0; stats.outstandingRefs != 0 && slice < 32; ++slice)
                render(episode, "drain", frameCount + 1 + slice, false, false);
        }
        for (int drain = 0; drain < 3; ++drain)
        {
            if (upload && 0 == drain)
            {
                bgfx::blit(0, textureReadback, 0, 0, texture);
                bgfx::readTexture(textureReadback, recovered.data());
            }
            render(episode, "after", frameCount+1+drain, false, false);
        }

        if (stats.warmShotColors != expectedColors || stats.outstandingBytes != 0 || stats.totalRefs != stats.totalReleased)
        {
            std::fprintf(stderr, "incomplete recovery colors=%zu expected=%zu refs=%zu/%zu\n",
                stats.warmShotColors, expectedColors, stats.totalReleased, stats.totalRefs);
            return 9;
        }
        if (lastValue != 0 && (recovered.front() != lastValue || recovered.back() != lastValue))
        {
            std::fprintf(stderr, "upload ordering readback expected=%u first=%u last=%u\n", lastValue, recovered.front(), recovered.back());
            return 10;
        }
    }

    if (reject && (stats.readFailures != stats.expectedReadFailures || stats.shotFailures != stats.expectedFailedShots))
    {
        std::fprintf(stderr, "unexpected terminal counts reads=%zu expected=%zu shots=%zu expected=%zu\n",
            stats.readFailures, stats.expectedReadFailures, stats.shotFailures, stats.expectedFailedShots);
        return 11;
    }
    if (reject)
        for (const auto& readback : readbacks)
            for (auto value : readback)
                if (value != 0xab) return 12;
    if (bgfx::isValid(targetB)) bgfx::destroy(targetB);
    if (dependent)
    {
        bgfx::destroy(material);
        bgfx::destroy(sample);
        bgfx::destroy(triangle);
    }
    bgfx::destroy(texture);
    bgfx::destroy(textureReadback);
    bgfx::destroy(tinyReadback);
    bgfx::shutdown();
    bgfx::setOpenGLFaultCallback(nullptr);
    if (!close) XDestroyWindow(display, b);
    XDestroyWindow(display, a);
    XCloseDisplay(display);
    if (segmented && usefulBWhilePending == 0)
    {
        std::fprintf(stderr, "RED bulk replay: B had no visible frame while owned uploads still remained\n");
        return 13;
    }
    if (dependent && dependentASkips == 0)
    {
        std::fprintf(stderr, "A was never tested with a pending sampled texture update\n");
        return 18;
    }
    std::fprintf(stderr, "PASS mode=%s releases=%zu create_rejects=%u update_rejects=%u screenshot_failures=%zu readback_failures=%zu\n",
        mode, stats.totalReleased, createRejects, updateRejects, stats.shotFailures, stats.readFailures);
    return 0;
}
