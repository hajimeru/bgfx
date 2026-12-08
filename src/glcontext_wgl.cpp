/*
 * Copyright 2011-2026 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#include "bgfx_p.h"

#if (BGFX_CONFIG_RENDERER_OPENGLES|BGFX_CONFIG_RENDERER_OPENGL)
#	include "renderer_gl.h"

#	if BGFX_USE_WGL

namespace bgfx { namespace gl
{
	PFNWGLGETPROCADDRESSPROC wglGetProcAddress;
	PFNWGLMAKECURRENTPROC wglMakeCurrent;
	PFNWGLCREATECONTEXTPROC wglCreateContext;
	PFNWGLDELETECONTEXTPROC wglDeleteContext;
	PFNWGLGETEXTENSIONSSTRINGARBPROC wglGetExtensionsStringARB;
	PFNWGLCHOOSEPIXELFORMATARBPROC wglChoosePixelFormatARB;
	PFNWGLCREATECONTEXTATTRIBSARBPROC wglCreateContextAttribsARB;
	PFNWGLSWAPINTERVALEXTPROC wglSwapIntervalEXT;
	static decltype(&::wglGetCurrentContext) s_wglGetCurrentContext;
	static decltype(&::wglGetCurrentDC) s_wglGetCurrentDC;

#	define GL_IMPORT(_optional, _proto, _func, _import) _proto _func
#	include "glimports.h"
#	undef GL_IMPORT

	template<typename ProtoT>
	static ProtoT wglGetProc(const char* _name)
	{
		const PROC proc = wglGetProcAddress(_name);
		const intptr_t address = reinterpret_cast<intptr_t>(proc);
		return address == -1 || (address >= 0 && address <= 3) ? NULL : reinterpret_cast<ProtoT>(proc);
	}

	struct SwapChainGL
	{
		SwapChainGL(void* _nwh)
			: m_hwnd( (HWND)_nwh)
		{
			m_hdc = GetDC(m_hwnd);
		}

		~SwapChainGL()
		{
			if (NULL != m_context)
			{
				wglDeleteContext(m_context);
			}
			if (NULL != m_hdc)
			{
				ReleaseDC(m_hwnd, m_hdc);
			}
		}

		HWND  m_hwnd;
		HDC   m_hdc;
		HGLRC m_context = NULL;
		WglWindowState m_state;
	};

	static thread_local uint32_t s_wglFaultSerial;

	static void reportWglFailure(uint32_t& _fault, const char* _call, DWORD _error, HWND _window, HGLRC _expected
		, const bx::Location& _location = bx::Location::current() )
	{
		if (0 == _fault)
		{
			_fault = ++s_wglFaultSerial;
			bgfx::trace(_location.filePath, uint16_t(_location.line), "WGL fault #%u phase=window operation=%s error=0x%08lx native_window=%" PRIuPTR " actualContext=%p expectedContext=%p action=skip-operation\n"
				, _fault, _call, _error, uintptr_t(_window), NULL != s_wglGetCurrentContext ? s_wglGetCurrentContext() : NULL, _expected
				);
		}
	}

	static void reportWglRecovery(uint32_t& _fault, const char* _call, HWND _window, const bx::Location& _location = bx::Location::current() )
	{
		if (0 != _fault)
		{
			bgfx::trace(_location.filePath, uint16_t(_location.line), "WGL fault #%u phase=window operation=%s native_window=%" PRIuPTR " action=recovered\n"
				, _fault, _call, uintptr_t(_window)
				);
			_fault = 0;
		}
	}

	static bool startupFailure(const char* _stage, const char* _operation, DWORD _error)
	{
		recordOpenGLStartupFailure(_stage, _operation, uint32_t(_error));
		return false;
	}

	static bool setWindowPixelFormat(HDC _dc, const Resolution& _resolution,
		int& _pixelFormat, PIXELFORMATDESCRIPTOR& _pfd, const char* _stage)
	{
		const int existing = GetPixelFormat(_dc);
		if (0 != existing)
		{
			// Windows permits setting a window's pixel format only once.
			_pixelFormat = existing;
		}
		else if (0 == _pixelFormat)
		{
			const auto& color = bimg::getBlockInfo(bimg::TextureFormat::Enum(_resolution.formatColor) );
			const auto& depth = bimg::getBlockInfo(bimg::TextureFormat::Enum(_resolution.formatDepthStencil) );
			PIXELFORMATDESCRIPTOR request{};
			request.nSize = sizeof(request);
			request.nVersion = 1;
			request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
			request.iPixelType = PFD_TYPE_RGBA;
			request.cColorBits = color.bitsPerPixel;
			request.cAlphaBits = color.aBits;
			request.cDepthBits = depth.depthBits;
			request.cStencilBits = depth.stencilBits;
			request.iLayerType = PFD_MAIN_PLANE;
			_pixelFormat = ChoosePixelFormat(_dc, &request);
			if (0 == _pixelFormat)
			{
				return startupFailure(_stage, "ChoosePixelFormat", GetLastError() );
			}
		}

		if (0 == DescribePixelFormat(_dc, _pixelFormat, sizeof(_pfd), &_pfd) )
		{
			return startupFailure(_stage, "DescribePixelFormat", GetLastError() );
		}
		if (0 == existing && !SetPixelFormat(_dc, _pixelFormat, &_pfd) )
		{
			return startupFailure(_stage, "SetPixelFormat", GetLastError() );
		}
		BX_TRACE("WGL pixel format: stage=%s index=%d type=%u color=%u alpha=%u depth=%u stencil=%u"
			, _stage, _pixelFormat, _pfd.iPixelType, _pfd.cColorBits, _pfd.cAlphaBits, _pfd.cDepthBits, _pfd.cStencilBits
			);
		return true;
	}

	static void restoreWglBinding(HDC _dc, HGLRC _context)
	{
		if (s_wglGetCurrentContext() != _context || s_wglGetCurrentDC() != _dc)
		{
			const BOOL restored = wglMakeCurrent(_dc, _context);
			BX_WARN(restored, "WGL binding restoration failed: 0x%08lx.", GetLastError() );
		}
	}

	struct WglBootstrap
	{
		WglBootstrap(HDC _previousDc, HGLRC _previousContext)
			: previousDc(_previousDc)
			, previousContext(_previousContext)
		{
		}

		~WglBootstrap()
		{
			if (NULL != context)
			{
				if (s_wglGetCurrentContext() == context)
				{
					restoreWglBinding(previousDc, previousContext);
				}
				wglDeleteContext(context);
			}
			if (NULL != dc)
			{
				ReleaseDC(window, dc);
			}
			if (NULL != window)
			{
				DestroyWindow(window);
			}
		}

		HDC previousDc;
		HGLRC previousContext;
		HWND window = NULL;
		HDC dc = NULL;
		HGLRC context = NULL;
	};

	static HWND createDummyWindow()
	{
		// An application can only set the pixel format of a window one time.
		// Once a window's pixel format is set, it cannot be changed.
		// MSDN: https://web.archive.org/web/20190207230357/https://docs.microsoft.com/en-us/windows/desktop/api/wingdi/nf-wingdi-setpixelformat
		return CreateWindowA("STATIC"
			, ""
			, WS_POPUP|WS_DISABLED
			, -32000
			, -32000
			, 0
			, 0
			, NULL
			, NULL
			, GetModuleHandle(NULL)
			, 0
			);
	}

	void GlContext::create(const Resolution& _resolution)
	{
		if (!initialize(_resolution) )
		{
			destroy();
			return;
		}

		g_internalData.context = m_context;
	}

	bool GlContext::initialize(const Resolution& _resolution)
	{
		m_opengl32dll = LoadLibraryExA("opengl32.dll", NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
		if (NULL == m_opengl32dll)
		{
			return startupFailure("wgl-library", "LoadLibraryExA(opengl32.dll)", GetLastError() );
		}

#	define WGL_STARTUP_IMPORT(_func, _symbol)                                           \
		_func = bx::dlsym<decltype(_func)>(m_opengl32dll, _symbol);                        \
		if (NULL == _func)                                                                \
		{                                                                                 \
			return startupFailure("wgl-import", _symbol, GetLastError() );                  \
		}

		WGL_STARTUP_IMPORT(wglGetProcAddress, "wglGetProcAddress")
		WGL_STARTUP_IMPORT(wglMakeCurrent, "wglMakeCurrent")
		WGL_STARTUP_IMPORT(wglCreateContext, "wglCreateContext")
		WGL_STARTUP_IMPORT(wglDeleteContext, "wglDeleteContext")
		WGL_STARTUP_IMPORT(s_wglGetCurrentContext, "wglGetCurrentContext")
		WGL_STARTUP_IMPORT(s_wglGetCurrentDC, "wglGetCurrentDC")
#	undef WGL_STARTUP_IMPORT

		m_previousDc = s_wglGetCurrentDC();
		m_previousContext = s_wglGetCurrentContext();
		m_bindingCaptured = true;
		m_swapInterval = !!(_resolution.reset & BGFX_RESET_VSYNC) ? 1 : 0;
		m_mainWindow = {};

		wglGetExtensionsStringARB = NULL;
		wglChoosePixelFormatARB = NULL;
		wglCreateContextAttribsARB = NULL;
		wglSwapIntervalEXT = NULL;
		m_pixelFormat = 0;

		HWND window = (HWND)g_platformData.nwh;
		if (NULL == window && NULL == g_platformData.context)
		{
			m_dummyHwnd = createDummyWindow();
			if (NULL == m_dummyHwnd)
			{
				return startupFailure("wgl-window", "CreateWindowA", GetLastError() );
			}
			window = m_dummyHwnd;
		}

		if (NULL != window)
		{
			SetLastError(ERROR_SUCCESS);
			m_hdc = GetDC(window);
			if (NULL == m_hdc)
			{
				return startupFailure("wgl-window", "GetDC", GetLastError() );
			}
			m_dcWindow = window;
		}

		if (NULL != g_platformData.context)
		{
			m_context = (HGLRC)g_platformData.context;
			if (NULL == window)
			{
				if (m_previousContext != m_context || NULL == m_previousDc)
				{
					return startupFailure("wgl-external-context", "wglGetCurrentContext", ERROR_SUCCESS);
				}
				m_hdc = m_previousDc;
			}
			else if ( (m_previousContext != m_context || m_previousDc != m_hdc)
			&& !wglMakeCurrent(m_hdc, m_context) )
			{
				return startupFailure("wgl-external-context", "wglMakeCurrent", GetLastError() );
			}
		}
		else
		{
			WglBootstrap bootstrap(m_previousDc, m_previousContext);
			bootstrap.window = createDummyWindow();
			if (NULL == bootstrap.window)
			{
				return startupFailure("wgl-bootstrap-window", "CreateWindowA", GetLastError() );
			}
			SetLastError(ERROR_SUCCESS);
			bootstrap.dc = GetDC(bootstrap.window);
			if (NULL == bootstrap.dc)
			{
				return startupFailure("wgl-bootstrap-window", "GetDC", GetLastError() );
			}
			int bootstrapFormat = 0;
			PIXELFORMATDESCRIPTOR bootstrapPfd{};
			if (!setWindowPixelFormat(bootstrap.dc, _resolution, bootstrapFormat, bootstrapPfd, "wgl-bootstrap-pixel-format") )
			{
				return false;
			}
			bootstrap.context = wglCreateContext(bootstrap.dc);
			if (NULL == bootstrap.context)
			{
				return startupFailure("wgl-bootstrap-context", "wglCreateContext", GetLastError() );
			}
			if (!wglMakeCurrent(bootstrap.dc, bootstrap.context) )
			{
				return startupFailure("wgl-bootstrap-context", "wglMakeCurrent", GetLastError() );
			}

			wglGetExtensionsStringARB = wglGetProc<PFNWGLGETEXTENSIONSSTRINGARBPROC>("wglGetExtensionsStringARB");
			wglChoosePixelFormatARB = wglGetProc<PFNWGLCHOOSEPIXELFORMATARBPROC>("wglChoosePixelFormatARB");
			wglCreateContextAttribsARB = wglGetProc<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
			wglSwapIntervalEXT = wglGetProc<PFNWGLSWAPINTERVALEXTPROC>("wglSwapIntervalEXT");

			if (NULL != wglGetExtensionsStringARB)
			{
				const char* extensions = wglGetExtensionsStringARB(bootstrap.dc);
				if (NULL != extensions)
				{
					BX_TRACE("WGL extensions:");
					dumpExtensions(extensions);
				}
			}

			if (0 == GetPixelFormat(m_hdc) && NULL != wglChoosePixelFormatARB)
			{
				const auto& color = bimg::getBlockInfo(bimg::TextureFormat::Enum(_resolution.formatColor) );
				const auto& depth = bimg::getBlockInfo(bimg::TextureFormat::Enum(_resolution.formatDepthStencil) );
				const int attributes[] =
				{
					WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
					WGL_DOUBLE_BUFFER_ARB, GL_TRUE,
					WGL_DRAW_TO_WINDOW_ARB, GL_TRUE,
					WGL_SUPPORT_OPENGL_ARB, GL_TRUE,
					WGL_ALPHA_BITS_ARB, color.aBits,
					WGL_COLOR_BITS_ARB, color.bitsPerPixel,
					WGL_DEPTH_BITS_ARB, depth.depthBits,
					WGL_STENCIL_BITS_ARB, depth.stencilBits,
					WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB,
					WGL_SAMPLES_ARB, 0,
					WGL_SAMPLE_BUFFERS_ARB, GL_FALSE,
					0
				};

				UINT formats = 0;
				BOOL chosen = wglChoosePixelFormatARB(m_hdc, attributes, NULL, 1, &m_pixelFormat, &formats);
				if (!chosen || 0 == formats)
				{
					// Preserve the format requirements while relaxing the acceleration preference.
					formats = 0;
					chosen = wglChoosePixelFormatARB(m_hdc, attributes + 2, NULL, 1, &m_pixelFormat, &formats);
					if (!chosen)
					{
						return startupFailure("wgl-pixel-format", "wglChoosePixelFormatARB", GetLastError() );
					}
					if (0 == formats || 0 == m_pixelFormat)
					{
						return startupFailure("wgl-pixel-format", "wglChoosePixelFormatARB", ERROR_SUCCESS);
					}
				}
			}
			if (!setWindowPixelFormat(m_hdc, _resolution, m_pixelFormat, m_pfd, "wgl-pixel-format") )
			{
				return false;
			}

			if (NULL != wglCreateContextAttribsARB)
			{
				const int flags = BGFX_CONFIG_DEBUG ? WGL_CONTEXT_DEBUG_BIT_ARB : 0;
				int attributes[9] =
				{
#if BGFX_CONFIG_RENDERER_OPENGL >= 31
					WGL_CONTEXT_MAJOR_VERSION_ARB, BGFX_CONFIG_RENDERER_OPENGL / 10,
					WGL_CONTEXT_MINOR_VERSION_ARB, BGFX_CONFIG_RENDERER_OPENGL % 10,
					WGL_CONTEXT_FLAGS_ARB, flags,
					WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
#else
					WGL_CONTEXT_MAJOR_VERSION_ARB, 2,
					WGL_CONTEXT_MINOR_VERSION_ARB, 1,
					0, 0,
					0, 0,
#endif // BGFX_CONFIG_RENDERER_OPENGL >= 31
					0
				};
				BX_UNUSED(flags);

				m_context = wglCreateContextAttribsARB(m_hdc, NULL, attributes);
				if (NULL == m_context && WGL_CONTEXT_PROFILE_MASK_ARB == attributes[6])
				{
					// Some drivers reject an explicit profile request. The renderer validates
					// the profile reported by the resulting context.
					attributes[6] = 0;
					m_context = wglCreateContextAttribsARB(m_hdc, NULL, attributes);
				}
				if (NULL == m_context)
				{
					return startupFailure("wgl-context", "wglCreateContextAttribsARB", GetLastError() );
				}
				static_assert(sizeof(attributes) == sizeof(m_contextAttrs) );
				bx::memCopy(m_contextAttrs, attributes, sizeof(attributes) );
			}
			else
			{
				m_context = wglCreateContext(m_hdc);
				if (NULL == m_context)
				{
					return startupFailure("wgl-context", "wglCreateContext", GetLastError() );
				}
			}
			m_ownsContext = true;
			if (!wglMakeCurrent(m_hdc, m_context) )
			{
				return startupFailure("wgl-context", "wglMakeCurrent", GetLastError() );
			}
		}

		m_current = NULL;
		m_currentValid = true;
		makeCurrent(); // An optional swap interval failure does not invalidate the context.
		return import();
	}

	void GlContext::destroy()
	{
		m_current = NULL;
		m_currentValid = false;
		if (m_bindingCaptured)
		{
			const HGLRC current = s_wglGetCurrentContext();
			if (NULL == current || current == m_context)
			{
				restoreWglBinding(m_previousDc, m_previousContext);
			}
			m_bindingCaptured = false;
		}
		if (m_ownsContext)
		{
			wglDeleteContext(m_context);
			m_ownsContext = false;
		}
		if (g_internalData.context == m_context)
		{
			g_internalData.context = NULL;
		}
		m_context = NULL;

		if (NULL != m_dcWindow)
		{
			ReleaseDC(m_dcWindow, m_hdc);
			m_dcWindow = NULL;
		}
		m_hdc = NULL;

		if (NULL != m_dummyHwnd)
		{
			DestroyWindow(m_dummyHwnd);
			m_dummyHwnd = NULL;
		}

		bx::dlclose(m_opengl32dll);
		m_opengl32dll = NULL;
	}

	void GlContext::resize(const Resolution& _resolution)
	{
		const bool vsync = !!(_resolution.reset & BGFX_RESET_VSYNC);
		m_swapInterval = vsync ? 1 : 0;

		// Each secondary window applies the new interval when it becomes current.
		makeCurrent();
	}

	uint64_t GlContext::getCaps() const
	{
		return NULL != wglCreateContextAttribsARB && 0 != m_pixelFormat ? BGFX_CAPS_SWAP_CHAIN : 0;
	}

	SwapChainGL* GlContext::createSwapChain(void* _nwh, int32_t _width, int32_t _height)
	{
		BX_UNUSED(_width, _height);
		uint32_t fault;
		return createSwapChainStatus(_nwh, fault);
	}

	SwapChainGL* GlContext::createSwapChainStatus(void* _nwh, uint32_t& _fault)
	{
		_fault = 0;
		if (NULL == _nwh || 0 == getCaps() )
		{
			reportWglFailure(_fault, "createSwapChain", NULL == _nwh ? ERROR_INVALID_WINDOW_HANDLE : ERROR_NOT_SUPPORTED, (HWND)_nwh, m_context);
			return NULL;
		}

		SwapChainGL* swapChain = BX_NEW(g_allocator, SwapChainGL)(_nwh);
		const char* failedCall = NULL;
		DWORD error = ERROR_SUCCESS;
		if (NULL == swapChain->m_hdc)
		{
			error = GetLastError();
			failedCall = "GetDC";
		}
		else
		{
			const int currentPixelFormat = GetPixelFormat(swapChain->m_hdc);
			if (0 == currentPixelFormat && !SetPixelFormat(swapChain->m_hdc, m_pixelFormat, &m_pfd) )
			{
				error = GetLastError();
				failedCall = "SetPixelFormat";
			}
			else if (0 != currentPixelFormat && m_pixelFormat != currentPixelFormat)
			{
				error = ERROR_INVALID_PIXEL_FORMAT;
				failedCall = "GetPixelFormat";
			}
			else
			{
				swapChain->m_context = wglCreateContextAttribsARB(swapChain->m_hdc, m_context, m_contextAttrs);
				if (NULL == swapChain->m_context)
				{
					error = GetLastError();
					failedCall = "wglCreateContextAttribsARB";
				}
			}
		}

		if (NULL == failedCall)
		{
			SwapChainGL* previous = m_currentValid ? m_current : NULL;
			const bool bound = makeCurrent(swapChain);
			_fault = bindFault(swapChain);
			const bool restored = makeCurrent(previous);
			if (restored && bound)
			{
				return swapChain;
			}
			if (0 == _fault)
			{
				_fault = bindFault(previous);
			}
		}
		else
		{
			reportWglFailure(swapChain->m_state.m_bindFault, failedCall, error, swapChain->m_hwnd, m_context);
			_fault = bindFault(swapChain);
		}

		destroySwapChain(swapChain);
		return NULL;
	}

	uint32_t GlContext::bindFault(SwapChainGL* _swapChain) const
	{
		return NULL != _swapChain ? _swapChain->m_state.m_bindFault : m_mainWindow.m_bindFault;
	}

	void GlContext::destroySwapChain(SwapChainGL*  _swapChain)
	{
		if (m_currentValid && _swapChain == m_current)
		{
			makeCurrent();
		}
		bx::deleteObject(g_allocator, _swapChain);
	}

	bool wglClientExtentMatches(HWND _window, uint32_t _width, uint32_t _height)
	{
		RECT client;
		if (!GetClientRect(_window, &client)
		||  client.right <= client.left
		||  client.bottom <= client.top)
		{
			return false;
		}

		// A fractional device-pixel ratio can round the client extent by one pixel.
		const int32_t widthDelta = int32_t(client.right - client.left) - int32_t(_width);
		const int32_t heightDelta = int32_t(client.bottom - client.top) - int32_t(_height);
		return widthDelta >= -1 && widthDelta <= 1 && heightDelta >= -1 && heightDelta <= 1;
	}

	bool GlContext::swap(SwapChainGL* _swapChain, uint32_t _width, uint32_t _height)
	{
		if (!makeCurrent(_swapChain) )
		{
			return false;
		}

		const HWND window = NULL != _swapChain ? _swapChain->m_hwnd : (HWND)g_platformData.nwh;
		if (NULL == window)
		{
			return true;
		}

		const HDC dc = NULL != _swapChain ? _swapChain->m_hdc : m_hdc;
		WglWindowState& state = NULL != _swapChain ? _swapChain->m_state : m_mainWindow;
		// Binding can stall while the UI thread changes the native client size.
		if (NULL != _swapChain && 0 != _width && !wglClientExtentMatches(window, _width, _height) )
		{
			return false;
		}
		if (!SwapBuffers(dc) )
		{
			const DWORD error = GetLastError();
			const HGLRC expected = NULL != _swapChain ? _swapChain->m_context : m_context;
			reportWglFailure(state.m_presentFault, "SwapBuffers", error, window, expected);
			return false;
		}

		reportWglRecovery(state.m_presentFault, "SwapBuffers", window);
		return true;
	}

	bool GlContext::makeCurrent(SwapChainGL* _swapChain)
	{
		const HWND window = NULL != _swapChain ? _swapChain->m_hwnd : (HWND)g_platformData.nwh;
		const HGLRC context = NULL != _swapChain ? _swapChain->m_context : m_context;
		WglWindowState& state = NULL != _swapChain ? _swapChain->m_state : m_mainWindow;
		if (!m_currentValid || m_current != _swapChain)
		{
			const HDC dc = NULL != _swapChain ? _swapChain->m_hdc : m_hdc;
			if (!wglMakeCurrent(dc, context) )
			{
				const DWORD error = GetLastError();
				// WGL leaves the render thread without a current context after a failed call.
				m_current = NULL;
				m_currentValid = false;
				reportWglFailure(state.m_bindFault, "wglMakeCurrent", error, window, context);
				return false;
			}

			m_current = _swapChain;
			m_currentValid = true;
			reportWglRecovery(state.m_bindFault, "wglMakeCurrent", window);
		}

		if (NULL != wglSwapIntervalEXT && state.m_appliedInterval != m_swapInterval)
		{
			if (wglSwapIntervalEXT(m_swapInterval) )
			{
				state.m_appliedInterval = m_swapInterval;
				reportWglRecovery(state.m_intervalFault, "wglSwapIntervalEXT", window);
			}
			else
			{
				const DWORD error = GetLastError();
				reportWglFailure(state.m_intervalFault, "wglSwapIntervalEXT", error, window, context);
			}
		}
		return true;
	}

	bool GlContext::import()
	{
		BX_TRACE("Import:");

#	define GL_EXTENSION(_optional, _proto, _func, _import) _func = NULL
#	include "glimports.h"

#	define GL_EXTENSION(_optional, _proto, _func, _import)                                     \
		{                                                                                      \
			if (NULL == _func)                                                                 \
			{                                                                                  \
				DWORD error = ERROR_SUCCESS;                                                  \
				_func = wglGetProc<_proto>(#_import);                                          \
				if (NULL == _func)                                                             \
				{                                                                              \
					_func = bx::dlsym<_proto>(m_opengl32dll, #_import);                        \
					error = NULL == _func ? GetLastError() : ERROR_SUCCESS;                   \
					BX_TRACE("    %p " #_func " (" #_import ")", _func);                       \
				}                                                                              \
				else                                                                           \
				{                                                                              \
					BX_TRACE("wgl %p " #_func " (" #_import ")", _func);                       \
				}                                                                              \
				if (!BX_IGNORE_C4127(_optional) && NULL == _func)                              \
				{                                                                             \
					return startupFailure("wgl-gl-import", #_import, error);                   \
				}                                                                             \
			}                                                                                  \
		}

#	include "glimports.h"

		return true;
	}

} } // namespace bgfx

#	endif // BGFX_USE_WGL
#endif // (BGFX_CONFIG_RENDERER_OPENGLES|BGFX_CONFIG_RENDERER_OPENGL)
