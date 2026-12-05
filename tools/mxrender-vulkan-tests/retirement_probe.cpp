#include <bgfx/bgfx.h>
#include <X11/Xlib.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstdlib>

int main()
{
    auto mark = reinterpret_cast<void(*)(int)>(dlsym(RTLD_DEFAULT, "retirement_frame"));
    Display* d = XOpenDisplay(nullptr);
    if (!mark || !d) return 1;
    Window windows[3];
    for (int i=0;i<3;++i)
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
    const auto a=bgfx::createFrameBuffer((void*)windows[1],80,60);
    const auto b=bgfx::createFrameBuffer((void*)windows[2],80,60);
    for (int f=-2;f<12;++f)
    {
        mark(f);
        if (std::getenv("RETIREMENT_REAL_RESIZE"))
        {
            if (f>=3 && f<=7) XResizeWindow(d,windows[1],80+3*f,60+f);
            if (f==5) XUnmapWindow(d,windows[1]);
            if (f==6) XMapWindow(d,windows[1]);
            XSync(d,False);
        }
        for (int i=0;i<2;++i)
        {
            bgfx::setViewFrameBuffer(i, i ? b : a);
            bgfx::setViewRect(i,0,0,80,60);
            bgfx::setViewClear(i,BGFX_CLEAR_COLOR,0x436587ff + (f+2)*256);
            bgfx::touch(i);
        }
        bgfx::frame();
    }
    mark(12);
    bgfx::destroy(a); bgfx::destroy(b); bgfx::frame(); bgfx::frame();
    bgfx::shutdown();
    for(auto w:windows) XDestroyWindow(d,w);
    XCloseDisplay(d);
}
