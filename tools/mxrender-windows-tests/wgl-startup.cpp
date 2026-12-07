#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bgfx/bgfx.h>
#include <cstdio>
#include <cstring>

static bool start(HWND window, HGLRC context = nullptr)
{
    bgfx::Init init;
    init.type = bgfx::RendererType::OpenGL;
    init.fallback = false;
    init.platformData.nwh = window;
    init.platformData.context = context;
    init.resolution.width = 64;
    init.resolution.height = 64;
    return bgfx::init(init);
}

static int rejectedWindowThenRetry()
{
    const HWND dead = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 64, 64,
                                    nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
    if (!dead || !DestroyWindow(dead))
        return 1;
    if (start(dead))
    {
        bgfx::shutdown();
        return 2;
    }
#if defined(BGFX_HAS_OPENGL_STARTUP_INFO)
    bgfx::OpenGLStartupInfo failed{};
    if (!bgfx::getOpenGLStartupInfo(failed) || BGFX_OPENGL_STARTUP_FAILED != failed.state ||
        std::strcmp(failed.stage, "wgl-window") || std::strcmp(failed.operation, "GetDC"))
        return 5;
#endif

    const HWND live = CreateWindowA("STATIC", "", WS_POPUP, 0, 0, 64, 64,
                                    nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
    if (!live || !start(live))
        return 3;
#if defined(BGFX_HAS_OPENGL_STARTUP_INFO)
    bgfx::OpenGLStartupInfo ready{};
    if (!bgfx::getOpenGLStartupInfo(ready) || BGFX_OPENGL_STARTUP_READY != ready.state ||
        BGFX_OPENGL_STARTUP_API_DESKTOP != ready.api || ready.attempt == failed.attempt ||
        (ready.major < 3 || (ready.major == 3 && ready.minor < 3)) || !(ready.profileMask & 1))
        return 6;
#endif
    bgfx::setViewRect(0, 0, 0, 64, 64);
    bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x3080d0ff);
    bgfx::touch(0);
    bgfx::frame();
    bgfx::shutdown();
#if defined(BGFX_HAS_OPENGL_STARTUP_INFO)
    if (bgfx::getOpenGLStartupInfo(ready))
        return 7;
#endif
    if (!IsWindow(live) || !DestroyWindow(live))
        return 4;
    std::puts("WGL startup rejected the invalid HWND and recovered on the next init");
    return 0;
}

static int borrowedContext()
{
    WNDCLASSA wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.lpszClassName = "MxRenderWglStartup";
    if (!RegisterClassA(&wc))
        return 10;
    const HWND window = CreateWindowA(wc.lpszClassName, "", WS_POPUP, 0, 0, 64, 64,
                                      nullptr, nullptr, wc.hInstance, nullptr);
    const HDC dc = window ? GetDC(window) : nullptr;
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    const int format = dc ? ChoosePixelFormat(dc, &pfd) : 0;
    if (!format || !SetPixelFormat(dc, format, &pfd))
        return 11;
    const HGLRC bootstrap = wglCreateContext(dc);
    if (!bootstrap || !wglMakeCurrent(dc, bootstrap))
        return 12;
    using CreateCore = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
    const auto createCore = reinterpret_cast<CreateCore>(wglGetProcAddress("wglCreateContextAttribsARB"));
    const auto entry = reinterpret_cast<intptr_t>(createCore);
    const int attributes[] = {0x2091, 3, 0x2092, 3, 0x9126, 1, 0};
    const HGLRC external = entry != -1 && (entry < 0 || entry > 3)
                         ? createCore(dc, nullptr, attributes) : nullptr;
    if (!external || !wglMakeCurrent(dc, external) || !wglDeleteContext(bootstrap))
        return 13;

    bgfx::renderFrame();
    if (!start(nullptr, external) || bgfx::getInternalData()->context != external)
        return 14;
    bgfx::shutdown();
    if (wglGetCurrentContext() != external || wglGetCurrentDC() != dc || !IsWindow(window))
        return 15;

    const HWND ownedWindow = CreateWindowA(wc.lpszClassName, "", WS_POPUP, 0, 0, 64, 64,
                                           nullptr, nullptr, wc.hInstance, nullptr);
    if (!ownedWindow || !start(ownedWindow))
        return 16;
    bgfx::shutdown();
    if (wglGetCurrentContext() != external || wglGetCurrentDC() != dc)
        return 17;
    if (!wglMakeCurrent(nullptr, nullptr) || !wglDeleteContext(external))
        return 18;
    ReleaseDC(window, dc);
    if (!DestroyWindow(ownedWindow) || !DestroyWindow(window))
        return 19;
    std::puts("WGL preserved the caller's context, DC and HWND across both startup paths");
    return 0;
}

int main(int argc, char** argv)
{
    return argc > 1 && std::strcmp(argv[1], "borrowed") == 0
         ? borrowedContext() : rejectedWindowThenRetry();
}
