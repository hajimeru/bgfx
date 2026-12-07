#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>
#include <vector>

static bgfx::ShaderHandle loadShader(const char* filename)
{
    std::FILE* file = std::fopen(filename, "rb");
    if (!file)
        std::abort();
    std::fseek(file, 0, SEEK_END);
    const long size = std::ftell(file);
    std::rewind(file);
    if (size <= 0)
        std::abort();
    const auto* memory = bgfx::alloc(static_cast<uint32_t>(size));
    if (std::fread(memory->data, 1, size_t(size), file) != size_t(size))
        std::abort();
    std::fclose(file);
    return bgfx::createShader(memory);
}

static bool checkConditionalPixels(Display* display, Window window, bool queryVisible)
{
    XSync(display, False);
    XImage* image = XGetImage(display, window, 0, 0, 80, 60, AllPlanes, ZPixmap);
    if (!image)
        return false;
    const auto left = XGetPixel(image, 20, 30);
    const auto right = XGetPixel(image, 60, 30);
    const bool expected = left == image->red_mask
        && right == (queryVisible ? image->blue_mask : image->green_mask);
    std::fprintf(stderr, "RET conditional query_visible=%d correct=%d pixels=%06lx,%06lx\n",
        queryVisible, expected, left, right);
    XDestroyImage(image);
    return expected;
}

int main()
{
    auto mark = reinterpret_cast<void(*)(int)>(dlsym(RTLD_DEFAULT, "retirement_frame"));
    Display* d = XOpenDisplay(nullptr);
    if (!mark || !d) return 1;
    const bool replaceMode = std::getenv("RETIREMENT_REPLACE");
    const bool reopenMode = std::getenv("RETIREMENT_REOPEN");
    const int windowCount = replaceMode ? 4 : 3;
    Window windows[4];
    for (int i=0;i<windowCount;++i)
    {
        windows[i]=XCreateSimpleWindow(d,DefaultRootWindow(d),i*90,0,80,60,0,0,0);
        XMapWindow(d,windows[i]);
    }
    XSync(d, False);
    bgfx::renderFrame();
    bgfx::Init init;
    init.type=bgfx::RendererType::Vulkan; init.fallback=false;
    init.platformData.ndt=d; init.platformData.nwh=(void*)windows[0];
    init.resolution.width=80; init.resolution.height=60; init.resolution.reset=BGFX_RESET_FLIP_AFTER_RENDER;
    if(!bgfx::init(init)) return 2;
    auto a=bgfx::createFrameBuffer((void*)windows[1],80,60);
    const auto b=bgfx::createFrameBuffer((void*)windows[2],80,60);
    const bool queryMode = std::getenv("RETIREMENT_QUERY");
    const bool queryPressure = std::getenv("RETIREMENT_QUERY_PRESSURE");
    const bool closeMode = std::getenv("RETIREMENT_CLOSE");
    bgfx::ProgramHandle program = BGFX_INVALID_HANDLE;
    bgfx::VertexBufferHandle vertices = BGFX_INVALID_HANDLE;
    bgfx::UniformHandle color = BGFX_INVALID_HANDLE;
    bgfx::OcclusionQueryHandle query = BGFX_INVALID_HANDLE;
    std::vector<bgfx::OcclusionQueryHandle> additionalQueries;
    if (queryMode)
    {
        if (!(bgfx::getCaps()->supported & BGFX_CAPS_OCCLUSION_QUERY))
            return 6;
        constexpr float triangle[] = {-1, -1, 0, 3, -1, 0, -1, 3, 0};
        bgfx::VertexLayout layout;
        layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
        vertices = bgfx::createVertexBuffer(bgfx::copy(triangle, sizeof(triangle)), layout);
        color = bgfx::createUniform("u_probeColor", bgfx::UniformType::Vec4);
        program = bgfx::createProgram(loadShader("graphics-v.bin"), loadShader("graphics-f.bin"), true);
        query = bgfx::createOcclusionQuery();
        if (queryPressure)
        {
            for (int sample = 1; sample < 256; ++sample)
            {
                const auto extra = bgfx::createOcclusionQuery();
                if (!bgfx::isValid(extra))
                    return 7;
                additionalQueries.push_back(extra);
            }
        }
    }
#if defined(BGFX_HAS_WINDOW_FRAMEBUFFER_RESIZE)
    const bool apiResize=std::getenv("RETIREMENT_API_RESIZE");
    const uint32_t generation=bgfx::getWindowFrameBufferGeneration(a,(void*)windows[1]);
    if (apiResize && (0==generation
        || generation==bgfx::getWindowFrameBufferGeneration(b,(void*)windows[2])
        || bgfx::resizeWindowFrameBuffer(a,(void*)windows[2],100,110)))
        return 3;
#endif
    for (int f=-2;f<12;++f)
    {
        mark(f);
        if (closeMode && f == 5)
        {
            bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
            bgfx::destroy(a);
            a = BGFX_INVALID_HANDLE;
        }
        if ((replaceMode || reopenMode) && f == 6)
            a = bgfx::createFrameBuffer((void*)windows[replaceMode ? 3 : 1],80,60);
        if (std::getenv("RETIREMENT_REAL_RESIZE"))
        {
            if (f>=3 && f<=7) XResizeWindow(d,windows[1],80+3*f,60+f);
            if (f==5) XUnmapWindow(d,windows[1]);
            if (f==6) XMapWindow(d,windows[1]);
            XSync(d,False);
#if defined(BGFX_HAS_WINDOW_FRAMEBUFFER_RESIZE)
            if (apiResize && f>=3 && f<=7)
            {
                const auto width=uint16_t(f==5?0:80+3*f);
                const auto height=uint16_t(f==5?0:60+f);
                if (!bgfx::resizeWindowFrameBuffer(a,(void*)windows[1],81,61)
                ||  !bgfx::resizeWindowFrameBuffer(a,(void*)windows[1],width,height)
                ||  generation!=bgfx::getWindowFrameBufferGeneration(a,(void*)windows[1]))
                    return 4;
            }
#endif
        }
        for (int i=0;i<2;++i)
        {
            if (!i && !bgfx::isValid(a))
                continue;
            bgfx::setViewFrameBuffer(i, i ? b : a);
            bgfx::setViewRect(i,0,0,80,60);
            bgfx::setViewClear(i,BGFX_CLEAR_COLOR,queryMode ? 0x0000ffff : 0x436587ff + (f+2)*256);
            bgfx::touch(i);
        }
        if (queryMode)
        {
            if (f >= 0)
                std::fprintf(stderr, "RET query_frame=%d result=%d gpu=%u\n", f,
                    bgfx::getResult(query), bgfx::getStats()->gpuFrameNum);
            const auto submitQuery = [&](bgfx::OcclusionQueryHandle handle)
            {
                constexpr float rgba[] = {0.3f, 0.6f, 0.9f, 1.0f};
                bgfx::setUniform(color, rgba);
                bgfx::setVertexBuffer(0, vertices);
                bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                bgfx::submit(0, program, handle);
            };
            submitQuery(query);
            if (f >= 0 && f <= 3)
                for (const auto extra : additionalQueries)
                    submitQuery(extra);
            if (!queryPressure)
            {
                for (int side = 0; side < 2; ++side)
                {
                    const float rgba[] = {side == 0 ? 1.0f : 0.0f, side == 1 ? 1.0f : 0.0f, 0.0f, 1.0f};
                    bgfx::setScissor(uint16_t(side * 40), 0, 40, 60);
                    bgfx::setCondition(query, side == 0);
                    bgfx::setUniform(color, rgba);
                    bgfx::setVertexBuffer(0, vertices);
                    bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
                    bgfx::submit(1, program);
                }
            }
        }
        bgfx::frame();
        if (queryMode && !queryPressure && (f == 4 || f == 11))
            checkConditionalPixels(d, windows[2], f == 11);
    }
    mark(12);
    if (queryMode)
    {
        bgfx::destroy(query);
        for (const auto extra : additionalQueries)
            bgfx::destroy(extra);
        bgfx::destroy(program);
        bgfx::destroy(vertices);
        bgfx::destroy(color);
    }
    if (bgfx::isValid(a))
        bgfx::destroy(a);
#if defined(BGFX_HAS_WINDOW_FRAMEBUFFER_RESIZE)
    if (apiResize && (0!=bgfx::getWindowFrameBufferGeneration(a,(void*)windows[1])
        || bgfx::resizeWindowFrameBuffer(a,(void*)windows[1],80,60)))
        return 5;
#endif
    bgfx::destroy(b); bgfx::frame(); bgfx::frame();
    bgfx::shutdown();
    for(int i=0;i<windowCount;++i) XDestroyWindow(d,windows[i]);
    XCloseDisplay(d);
}
