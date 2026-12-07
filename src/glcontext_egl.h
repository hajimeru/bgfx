/*
 * Copyright 2011-2026 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#ifndef BGFX_GLCONTEXT_EGL_H_HEADER_GUARD
#define BGFX_GLCONTEXT_EGL_H_HEADER_GUARD

#if BGFX_USE_EGL

#if BGFX_USE_GL_DYNAMIC_LIB
#	define EGL_EGL_PROTOTYPES 0
#endif // BGFX_USE_GL_DYNAMIC_LIB

#include <EGL/egl.h>
#include <EGL/eglext.h>

struct wl_egl_window;

// EGL pulls X11 crap...
#if defined(None)
#	undef None
#endif // defined(None)

#if defined(Success)
#	undef Success
#endif // defined(Success)

#if defined(Status)
#	undef Status
#endif // defined(Status)

namespace bgfx { namespace gl
{
	struct SwapChainGL;

	struct GlContext
	{
		GlContext()
			: m_eglDll(NULL)
			, m_current(NULL)
			, m_context(NULL)
			, m_display(NULL)
			, m_surface(NULL)
#if BX_PLATFORM_WINDOWS
			, m_hdc(NULL)
#elif BX_PLATFORM_LINUX
			, m_waylandEglDll(NULL)
			, m_eglWindow(NULL)
#endif // BX_PLATFORM_*
			, m_msaaContext(false)
			, m_swapInterval(0)
		{
		}

		void create(const Resolution& _resolution);
		void destroy();
		int32_t resize(const Resolution& _resolution);
		int32_t applySwapInterval();

		uint64_t getCaps() const;
		SwapChainGL* createSwapChain(void* _nwh, int32_t _width, int32_t _height);
		void destroySwapChain(SwapChainGL*  _swapChain);
		void swap(SwapChainGL* _swapChain = NULL);
		void makeCurrent(SwapChainGL* _swapChain = NULL);
		int32_t makeCurrentStatus(SwapChainGL* _swapChain = NULL);

		const char* import();
#if BX_PLATFORM_LINUX
		int32_t swapStatus(SwapChainGL* _swapChain = NULL, const char** _operation = NULL);
		SwapChainGL* createSwapChainStatus(void* _nwh, int32_t _width, int32_t _height, int32_t& _result, const char*& _operation, bool& _restoreFailed);
		int32_t destroySwapChainStatus(SwapChainGL* _swapChain);
		void abandon(uint32_t _fault);
		bool m_contextLost = false;
		uint32_t m_contextLossFault = 0;
		SwapChainGL* m_retiringSwapChain = NULL;
		void* currentContext() const;
		void* contextFor(const SwapChainGL* _swapChain) const;
		uintptr_t nativeWindowFor(const SwapChainGL* _swapChain) const;
#endif

		bool isValid() const
		{
			return NULL != m_context;
		}

		void* m_eglDll;
		void* m_glDll = NULL;
		SwapChainGL* m_current;
		EGLConfig  m_config = NULL;
		EGLContext m_context;
		EGLDisplay m_display;
		EGLSurface m_surface;
		EGLDisplay m_previousDisplay = EGL_NO_DISPLAY;
		EGLSurface m_previousDraw = EGL_NO_SURFACE;
		EGLSurface m_previousRead = EGL_NO_SURFACE;
		EGLContext m_previousContext = EGL_NO_CONTEXT;
		EGLenum m_previousApi = EGL_NONE;
		bool m_ownsDisplay = false;
		bool m_ownsContext = false;
		bool m_boundApi = false;

#if BX_PLATFORM_WINDOWS
		HDC m_hdc;
#elif BX_PLATFORM_LINUX
		void*  m_waylandEglDll;
		struct wl_egl_window *m_eglWindow;
#endif // BX_PLATFORM_*

		bool m_msaaContext;
		int  m_swapInterval;
	};
} /* namespace gl */ } // namespace bgfx

#endif // BGFX_USE_EGL

#endif // BGFX_GLCONTEXT_EGL_H_HEADER_GUARD
