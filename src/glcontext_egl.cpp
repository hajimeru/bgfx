/*
 * Copyright 2011-2026 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#include "bgfx_p.h"

#if (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
#	include "renderer_gl.h"

#	if BGFX_USE_EGL

#		if BX_PLATFORM_RPI
#			include <X11/Xlib.h>
#			include <bcm_host.h>
#		endif // BX_PLATFORM_RPI

#define _EGL_CHECK(_check, _call)                                   \
	BX_MACRO_BLOCK_BEGIN                                            \
		EGLBoolean success = _call;                                 \
		_check(success, #_call "; EGL error 0x%x", eglGetError() ); \
	BX_MACRO_BLOCK_END

#if BGFX_CONFIG_DEBUG
#	define EGL_CHECK(_call) _EGL_CHECK(BX_ASSERT, _call)
#else
#	define EGL_CHECK(_call) _call
#endif // BGFX_CONFIG_DEBUG

namespace bgfx { namespace gl
{
#ifndef EGL_CONTEXT_FLAG_NO_ERROR_BIT_KHR
#	define EGL_CONTEXT_FLAG_NO_ERROR_BIT_KHR 0x00000008
#endif // EGL_CONTEXT_FLAG_NO_ERROR_BIT_KHR

#if BGFX_USE_GL_DYNAMIC_LIB

#define EGL_IMPORT                                                            \
	EGL_IMPORT_FUNC(PFNEGLBINDAPIPROC,              eglBindAPI);              \
	EGL_IMPORT_FUNC(PFNEGLCHOOSECONFIGPROC,         eglChooseConfig);         \
	EGL_IMPORT_FUNC(PFNEGLCREATECONTEXTPROC,        eglCreateContext);        \
	EGL_IMPORT_FUNC(PFNEGLCREATEPBUFFERSURFACEPROC, eglCreatePbufferSurface); \
	EGL_IMPORT_FUNC(PFNEGLCREATEWINDOWSURFACEPROC,  eglCreateWindowSurface);  \
	EGL_IMPORT_FUNC(PFNEGLDESTROYCONTEXTPROC,       eglDestroyContext);       \
	EGL_IMPORT_FUNC(PFNEGLDESTROYSURFACEPROC,       eglDestroySurface);       \
	EGL_IMPORT_FUNC(PFNEGLGETCURRENTCONTEXTPROC,    eglGetCurrentContext);    \
	EGL_IMPORT_FUNC(PFNEGLGETCURRENTDISPLAYPROC,    eglGetCurrentDisplay);    \
	EGL_IMPORT_FUNC(PFNEGLGETCURRENTSURFACEPROC,    eglGetCurrentSurface);    \
	EGL_IMPORT_FUNC(PFNEGLGETDISPLAYPROC,           eglGetDisplay);           \
	EGL_IMPORT_FUNC(PFNEGLGETERRORPROC,             eglGetError);             \
	EGL_IMPORT_FUNC(PFNEGLGETPROCADDRESSPROC,       eglGetProcAddress);       \
	EGL_IMPORT_FUNC(PFNEGLINITIALIZEPROC,           eglInitialize);           \
	EGL_IMPORT_FUNC(PFNEGLMAKECURRENTPROC,          eglMakeCurrent);          \
	EGL_IMPORT_FUNC(PFNEGLSWAPBUFFERSPROC,          eglSwapBuffers);          \
	EGL_IMPORT_FUNC(PFNEGLSWAPINTERVALPROC,         eglSwapInterval);         \
	EGL_IMPORT_FUNC(PFNEGLTERMINATEPROC,            eglTerminate);            \
	EGL_IMPORT_FUNC(PFNEGLQUERYSTRINGPROC,          eglQueryString);          \
	EGL_IMPORT_FUNC(PFNEGLQUERYAPIPROC,             eglQueryAPI);             \
	EGL_IMPORT_FUNC(PFNEGLGETCONFIGSPROC,           eglGetConfigs);           \
	EGL_IMPORT_FUNC(PFNEGLGETCONFIGATTRIBPROC,      eglGetConfigAttrib);      \

#define EGL_IMPORT_FUNC(_proto, _func) _proto _func
EGL_IMPORT
#undef EGL_IMPORT_FUNC

	void eglClose(void* _handle);

	void* eglOpen()
	{
	    void* handle = bx::dlopen(
#if BX_PLATFORM_LINUX
			"libEGL.so.1"
#else
			"libEGL." BX_DL_EXT
#endif // BX_PLATFORM_*
			);

		if (NULL == handle)
		{
			recordOpenGLStartupFailure("egl_library", "dlopen(libEGL)", 0);
			return NULL;
		}

#define EGL_IMPORT_FUNC(_proto, _func)                         \
	_func = (_proto)bx::dlsym(handle, #_func);                  \
	BX_TRACE("%p " #_func, _func);                              \
	if (NULL == _func)                                        \
	{                                                         \
		recordOpenGLStartupFailure("egl_symbols", #_func, 0);  \
		eglClose(handle);                                     \
		return NULL;                                          \
	}
EGL_IMPORT
#undef EGL_IMPORT_FUNC

		return handle;
	}

	void eglClose(void* _handle)
	{
		if (NULL != _handle)
		{
			bx::dlclose(_handle);
		}

#define EGL_IMPORT_FUNC(_proto, _func) _func = NULL
EGL_IMPORT
#undef EGL_IMPORT_FUNC
	}

#else

	void* eglOpen()
	{
		return NULL;
	}

	void eglClose(void* /*_handle*/)
	{
	}
#endif // BGFX_USE_GL_DYNAMIC_LIB

#if BX_PLATFORM_LINUX
#	define WL_EGL_IMPORT                                                                            \
		WL_EGL_FUNC(struct wl_egl_window *, wl_egl_window_create, (struct wl_surface *, int, int) ) \
		WL_EGL_FUNC(void, wl_egl_window_destroy, (struct wl_egl_window *))                          \
		WL_EGL_FUNC(void, wl_egl_window_resize, (struct wl_egl_window *, int, int, int, int))       \

#	define WL_EGL_FUNC(rt, fname, params)     \
		typedef rt(*PFNWLEGL_##fname) params; \
		PFNWLEGL_##fname fname;

WL_EGL_IMPORT

#	undef WL_EGL_FUNC

	void waylandEglClose(void* _handle);

	void* waylandEglOpen()
	{
		void* handle = bx::dlopen("libwayland-egl.so.1");
		if (!handle)
		{
			recordOpenGLStartupFailure("egl_library", "dlopen(libwayland-egl.so.1)", 0);
			return NULL;
		}

#	define WL_EGL_FUNC(rt, fname, params)                           \
		fname = (PFNWLEGL_##fname)bx::dlsym(handle, #fname);         \
		if (!fname)                                               \
		{                                                         \
			recordOpenGLStartupFailure("egl_symbols", #fname, 0);  \
			waylandEglClose(handle);                              \
			return NULL;                                          \
		}
		WL_EGL_IMPORT
#	undef WL_EGL_FUNC

		return handle;
	}

	void waylandEglClose(void* _handle)
	{
		bx::dlclose(_handle);

#	define WL_EGL_FUNC(rt, fname, params) fname = NULL;
		WL_EGL_IMPORT
#	undef WL_EGL_FUNC
	}
#endif // BX_PLATFORM_LINUX

#	define GL_IMPORT(_optional, _proto, _func, _import) _proto _func = NULL
#	include "glimports.h"

	static EGLint s_contextAttrs[16];

	struct SwapChainGL
	{
		SwapChainGL(EGLDisplay _display, EGLConfig _config, EGLContext _context, EGLNativeWindowType _nwh, int32_t _width, int32_t _height)
			: m_nwh(_nwh)
			, m_context(EGL_NO_CONTEXT)
			, m_display(_display)
			, m_surface(EGL_NO_SURFACE)
#	if BX_PLATFORM_LINUX
			, m_eglWindow(NULL)
#	endif
		{
			const EGLSurface previousDraw = eglGetCurrentSurface(EGL_DRAW);
			const EGLSurface previousRead = eglGetCurrentSurface(EGL_READ);
			const EGLContext previousContext = eglGetCurrentContext();

			BX_UNUSED(_width, _height);

			if (EGLNativeWindowType(0) == _nwh)
			{
				m_surface = eglCreatePbufferSurface(m_display, _config, NULL);
			}
			else
			{
#	if BX_PLATFORM_LINUX
				if (g_platformData.type == NativeWindowHandleType::Wayland)
				{
					// A wl_surface needs to be first wrapped in a wl_egl_window
					// before it can be used to create the EGLSurface.
					m_eglWindow = wl_egl_window_create( (wl_surface*)_nwh, _width, _height);
					if (NULL == m_eglWindow)
					{
						m_result = EGL_BAD_ALLOC;
						m_operation = "wl_egl_window_create";
						return;
					}
					_nwh = (EGLNativeWindowType) m_eglWindow;
				}
#	endif
				m_surface = eglCreateWindowSurface(m_display, _config, _nwh, NULL);
			}

#if BX_PLATFORM_LINUX
			if (EGL_NO_SURFACE == m_surface)
			{
				fail(EGLNativeWindowType(0) == _nwh ? "eglCreatePbufferSurface" : "eglCreateWindowSurface", EGL_BAD_SURFACE);
				return;
			}
			m_context = eglCreateContext(m_display, _config, _context, s_contextAttrs);
			if (EGL_NO_CONTEXT == m_context)
			{
				fail("eglCreateContext", EGL_BAD_CONTEXT);
				return;
			}
			if (EGL_TRUE != makeCurrent() )
			{
				fail("eglMakeCurrent", EGL_BAD_CONTEXT);
				return;
			}
			if (EGL_TRUE != eglMakeCurrent(m_display, previousDraw, previousRead, previousContext) )
			{
				fail("eglMakeCurrent (restore)", EGL_BAD_CONTEXT);
				m_restoreFailed = true;
			}
#else
			BGFX_FATAL(m_surface != EGL_NO_SURFACE, Fatal::UnableToInitialize, "Failed to create surface.");

			m_context = eglCreateContext(m_display, _config, _context, s_contextAttrs);
			BX_ASSERT(NULL != m_context, "Create swap chain failed: %x", eglGetError() );

			BGFX_FATAL(EGL_TRUE == makeCurrent(), Fatal::UnableToInitialize, "Failed to bind EGL swap chain: 0x%x", eglGetError() );
			GL_CHECK(glClearColor(0.0f, 0.0f, 0.0f, 0.0f) );
			GL_CHECK(glClear(GL_COLOR_BUFFER_BIT) );
			swapBuffers();

			GL_CHECK(glClear(GL_COLOR_BUFFER_BIT) );
			swapBuffers();

			BGFX_FATAL(EGL_TRUE == eglMakeCurrent(m_display, previousDraw, previousRead, previousContext)
				, Fatal::UnableToInitialize
				, "Failed to restore EGL context after creating a swap chain: 0x%x"
				, eglGetError()
				);
#endif
		}

		~SwapChainGL()
		{
#	if BX_PLATFORM_LINUX
			if (EGL_NO_CONTEXT != m_context && EGL_TRUE != eglDestroyContext(m_display, m_context))
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL operation=eglDestroyContext error=0x%x\n", eglGetError());
			}
			if (EGL_NO_SURFACE != m_surface && EGL_TRUE != eglDestroySurface(m_display, m_surface))
			{
				bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL operation=eglDestroySurface error=0x%x\n", eglGetError());
			}
			if (m_eglWindow)
			{
				wl_egl_window_destroy(m_eglWindow);
			}
#	else
			EGL_CHECK(eglDestroyContext(m_display, m_context) );
			EGL_CHECK(eglDestroySurface(m_display, m_surface) );
#	endif
		}

		EGLBoolean makeCurrent()
		{
			return eglMakeCurrent(m_display, m_surface, m_surface, m_context);
		}

		void swapBuffers()
		{
			EGL_CHECK(eglSwapBuffers(m_display, m_surface) );
		}

		EGLNativeWindowType m_nwh;
		EGLContext m_context;
		EGLDisplay m_display;
		EGLSurface m_surface;
#	if BX_PLATFORM_LINUX
		wl_egl_window *m_eglWindow;
		EGLint m_result = EGL_SUCCESS;
		const char* m_operation = NULL;
		bool m_restoreFailed = false;

		void fail(const char* _operation, EGLint _fallback)
		{
			const EGLint result = eglGetError();
			m_result = EGL_SUCCESS == result ? _fallback : result;
			m_operation = _operation;
		}
#	endif
	};

#	if BX_PLATFORM_RPI
	typedef uint32_t DISPMANX_ELEMENT_HANDLE_T;
	typedef struct {
		DISPMANX_ELEMENT_HANDLE_T element;
		int width;   /* This is necessary because dispmanx elements are not queriable. */
		int height;
		} EGL_DISPMANX_WINDOW_T;
	static EGL_DISPMANX_WINDOW_T s_dispmanWindow;
#	endif // BX_PLATFORM_RPI

	void GlContext::create(const Resolution& _resolution)
	{
#	if BX_PLATFORM_RPI
		bcm_host_init();
#	endif // BX_PLATFORM_RPI

		m_eglDll = eglOpen();
#if BGFX_USE_GL_DYNAMIC_LIB
		if (NULL == m_eglDll)
		{
			destroy();
			return;
		}
#endif

		const auto fail = [this](const char* _stage, const char* _operation, EGLint _error)
		{
			recordOpenGLStartupFailure(_stage, _operation, uint32_t(_error));
			destroy();
		};
		if (NULL == g_platformData.context)
		{
			m_previousContext = eglGetCurrentContext();
			m_previousDisplay = eglGetCurrentDisplay();
			m_previousDraw = eglGetCurrentSurface(EGL_DRAW);
			m_previousRead = eglGetCurrentSurface(EGL_READ);
			m_previousApi = eglQueryAPI();
#	if BX_PLATFORM_RPI
			g_platformData.ndt = EGL_DEFAULT_DISPLAY;
#	endif // BX_PLATFORM_RPI

			EGLNativeDisplayType ndt = (EGLNativeDisplayType)g_platformData.ndt;
			EGLNativeWindowType  nwh = (EGLNativeWindowType )g_platformData.nwh;

#	if BX_PLATFORM_WINDOWS
			if (NULL == g_platformData.ndt
			&&  NULL != nwh)
			{
				m_hdc = GetDC( (HWND)nwh);
				ndt   = m_hdc;
			}
#	endif // BX_PLATFORM_WINDOWS

			m_display = eglGetDisplay(NULL == ndt ? EGL_DEFAULT_DISPLAY : ndt);
			if (EGL_NO_DISPLAY == m_display)
			{
				fail("egl_display", "eglGetDisplay", eglGetError());
				return;
			}

			// A caller such as Qt may already have initialized this EGLDisplay.
			// eglInitialize does not retain it, and terminating it would affect the caller.
			const bool initializedAlready = m_previousDisplay == m_display
				|| NULL != eglQueryString(m_display, EGL_VERSION);
			if (!initializedAlready)
			{
				eglGetError();
			}
			EGLint major = 0;
			EGLint minor = 0;
			EGLBoolean success = eglInitialize(m_display, &major, &minor);
			if (!success)
			{
				fail("egl_initialize", "eglInitialize", eglGetError());
				return;
			}
			m_ownsDisplay = !initializedAlready;
			if (major < 1 || (1 == major && minor < 3))
			{
				fail("egl_initialize", "eglInitialize", EGL_SUCCESS);
				return;
			}

			BX_TRACE("EGL info:");
			const char* clientApis = eglQueryString(m_display, EGL_CLIENT_APIS);
			BX_TRACE("   APIs: %s", clientApis); BX_UNUSED(clientApis);

			const char* vendor = eglQueryString(m_display, EGL_VENDOR);
			BX_TRACE(" Vendor: %s", vendor); BX_UNUSED(vendor);

			const char* version = eglQueryString(m_display, EGL_VERSION);
			BX_TRACE("Version: %s", version); BX_UNUSED(version);

			const char* extensionString = eglQueryString(m_display, EGL_EXTENSIONS);
			const char* extensions = NULL != extensionString ? extensionString : "";
			BX_TRACE("Supported EGL extensions:");
			dumpExtensions(extensions);

			const EGLenum api = BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL)
				? EGL_OPENGL_API
				: EGL_OPENGL_ES_API;
			if (EGL_TRUE != eglBindAPI(api))
			{
				fail("egl_bind_api", "eglBindAPI", eglGetError());
				return;
			}
			m_boundApi = api != m_previousApi;

			const bool isAngle = NULL != version && !bx::findIdentifierMatch(version, "ANGLE").isEmpty();

			const bool hasEglAndroidRecordable = true
				&& !isAngle // Extension reports it exist with ANGLE, but initialization with it fails.
				&& !bx::findIdentifierMatch(extensions, "EGL_ANDROID_recordable").isEmpty()
				;

			const uint32_t glVersion = !!BGFX_CONFIG_RENDERER_OPENGL
				? BGFX_CONFIG_RENDERER_OPENGL
				: BGFX_CONFIG_RENDERER_OPENGLES
				;

			const uint32_t msaa = (_resolution.reset & BGFX_RESET_MSAA_MASK)>>BGFX_RESET_MSAA_SHIFT;
			uint32_t msaaSamples = 0 == msaa ? 0 : 1<<msaa;

			const bool headless = EGLNativeWindowType(0) == nwh;

			const bimg::ImageBlockInfo& colorBlockInfo       = bimg::getBlockInfo(bimg::TextureFormat::Enum(_resolution.formatColor) );
			const bimg::ImageBlockInfo& depthStecilBlockInfo = bimg::getBlockInfo(bimg::TextureFormat::Enum(_resolution.formatDepthStencil) );

			EGLint numConfigs = 0;
			EGLConfig configs[256];
			if (EGL_TRUE != eglGetConfigs(m_display, configs, BX_COUNTOF(configs), &numConfigs))
			{
				numConfigs = 0;
				eglGetError();
			}

			BX_TRACE("");
			BX_TRACE("Number of EGL configs %d:", numConfigs);
			BX_TRACE("\t  +---------------------------------------------------------------  Configuration number.");
			BX_TRACE("\t  |                                          Renderable type bits:");
			BX_TRACE("\t  |   +-----------------------------------------------------------   - EGL_OPENGL_BIT");
			BX_TRACE("\t  |   |+----------------------------------------------------------   - EGL_OPENGL_ES2_BIT");
			BX_TRACE("\t  |   ||+---------------------------------------------------------   - EGL_OPENGL_ES3_BIT_KHR");
			BX_TRACE("\t  |   |||                                       Surface type bits:");
			BX_TRACE("\t  |   |||    +----------------------------------------------------   - EGL_SWAP_BEHAVIOR_PRESERVED_BIT");
			BX_TRACE("\t  |   |||    |+---------------------------------------------------   - EGL_MULTISAMPLE_RESOLVE_BOX_BIT");
			BX_TRACE("\t  |   |||    ||+--------------------------------------------------   - EGL_PBUFFER_BIT");
			BX_TRACE("\t  |   |||    |||+-------------------------------------------------   - EGL_PIXMAP_BIT");
			BX_TRACE("\t  |   |||    ||||+------------------------------------------------   - EGL_WINDOW_BIT");
			BX_TRACE("\t  |   |||    |||||                                                ");
			BX_TRACE("\t  |   |||    |||||    +-------------------------------------------  R size.");
			BX_TRACE("\t  |   |||    |||||    |   +---------------------------------------  G size.");
			BX_TRACE("\t  |   |||    |||||    |   |   +-----------------------------------  B size.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   +-------------------------------  A size.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   +---------------------------  Depth size.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   +-----------------------  Stencil size.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |                       ");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   +-------------------  Min swap interval.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   |   +---------------  Max swap interval.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   |   |   +-----------  Samples");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   |   |   |   +-------  Sample buffers.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   |   |   |   |       ");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   |   |   |   |    +--  Config ID.");
			BX_TRACE("\t  |   |||    |||||    |   |   |   |   |   |   |   |   |   |    |  ");

			EGLint maxSamples = 0;

			for (EGLint ii = 0; ii < bx::min<EGLint>(numConfigs, BX_COUNTOF(configs)); ++ii)
			{
				char buffer[1024];
				bx::StaticMemoryBlockWriter smbw(buffer, sizeof(buffer)-1);

				int32_t total = 0;

				total += bx::write(&smbw, bx::ErrorAssert{}, "%3d: ", ii);

				EGLint renderableTypeBits = 0;
				eglGetConfigAttrib(m_display, configs[ii], EGL_RENDERABLE_TYPE, &renderableTypeBits);

				total += bx::write(&smbw, bx::ErrorAssert{}, "[%c%c%c]"
					, renderableTypeBits & EGL_OPENGL_BIT         ? 'x' : ' '
					, renderableTypeBits & EGL_OPENGL_ES2_BIT     ? 'x' : ' '
					, renderableTypeBits & EGL_OPENGL_ES3_BIT_KHR ? 'x' : ' '
					);

				EGLint surfaceTypeBits = 0;
				eglGetConfigAttrib(m_display, configs[ii], EGL_SURFACE_TYPE, &surfaceTypeBits);

				total += bx::write(&smbw, bx::ErrorAssert{}, ", [%c%c%c%c%c]"
					, surfaceTypeBits & EGL_MULTISAMPLE_RESOLVE_BOX_BIT ? 'x' : ' '
					, surfaceTypeBits & EGL_PBUFFER_BIT                 ? 'x' : ' '
					, surfaceTypeBits & EGL_PIXMAP_BIT                  ? 'x' : ' '
					, surfaceTypeBits & EGL_SWAP_BEHAVIOR_PRESERVED_BIT ? 'x' : ' '
					, surfaceTypeBits & EGL_WINDOW_BIT                  ? 'x' : ' '
					);

				EGLint samples = 0;
				eglGetConfigAttrib(m_display, configs[ii], EGL_SAMPLES, &samples);
				maxSamples = bx::max(maxSamples, samples);

#define GET_CONFIG_ATTRIB(_attrib, _format) \
	{ \
		EGLint attribValue = 0; \
		eglGetConfigAttrib(m_display, configs[ii], _attrib, &attribValue); \
		total += bx::write(&smbw, bx::ErrorAssert{}, _format, attribValue); \
	}

				GET_CONFIG_ATTRIB(EGL_RED_SIZE,          ", %2d");
				GET_CONFIG_ATTRIB(EGL_GREEN_SIZE,        ", %2d");
				GET_CONFIG_ATTRIB(EGL_BLUE_SIZE,         ", %2d");
				GET_CONFIG_ATTRIB(EGL_ALPHA_SIZE,        ", %2d");
				GET_CONFIG_ATTRIB(EGL_DEPTH_SIZE,        ", %2d");
				GET_CONFIG_ATTRIB(EGL_STENCIL_SIZE,      ", %2d");

				GET_CONFIG_ATTRIB(EGL_MIN_SWAP_INTERVAL, ", %2d");
				GET_CONFIG_ATTRIB(EGL_MAX_SWAP_INTERVAL, ", %2d");
				GET_CONFIG_ATTRIB(EGL_SAMPLES,           ", %2d");
				GET_CONFIG_ATTRIB(EGL_SAMPLE_BUFFERS,    ", %2d");

				GET_CONFIG_ATTRIB(EGL_CONFIG_ID,         ", %3d");

#undef GET_CONFIG_ATTRIB

				buffer[total] = '\0';

				BX_TRACE("\t%s", buffer);
			}

			EGLint configError = EGL_SUCCESS;
			for (uint32_t retry = 0; retry < 2; ++retry)
			{
				EGLint attrs[16*2 + 1];
				uint32_t numAttrs = 0;

				attrs[numAttrs++] = EGL_RENDERABLE_TYPE;
				attrs[numAttrs++] = !!BGFX_CONFIG_RENDERER_OPENGL
					? EGL_OPENGL_BIT
					: (glVersion >= 30) ? EGL_OPENGL_ES3_BIT_KHR : EGL_OPENGL_ES2_BIT
					;

				attrs[numAttrs++] = EGL_SURFACE_TYPE;
				attrs[numAttrs++] = headless ? EGL_PBUFFER_BIT : EGL_WINDOW_BIT;

				attrs[numAttrs++] = EGL_BLUE_SIZE;
				attrs[numAttrs++] = colorBlockInfo.bBits;

				attrs[numAttrs++] = EGL_GREEN_SIZE;
				attrs[numAttrs++] = colorBlockInfo.gBits;

				attrs[numAttrs++] = EGL_RED_SIZE;
				attrs[numAttrs++] = colorBlockInfo.rBits;

				attrs[numAttrs++] = EGL_ALPHA_SIZE;
				attrs[numAttrs++] = colorBlockInfo.aBits;

				attrs[numAttrs++] = EGL_DEPTH_SIZE;
				attrs[numAttrs++] = depthStecilBlockInfo.depthBits;

				attrs[numAttrs++] = EGL_STENCIL_SIZE;
				attrs[numAttrs++] = depthStecilBlockInfo.stencilBits;

				attrs[numAttrs++] = EGL_SAMPLES;
				attrs[numAttrs++] = (EGLint)bx::min(msaaSamples, maxSamples);

				if (hasEglAndroidRecordable)
				{
					attrs[numAttrs++] = EGL_RECORDABLE_ANDROID;
					attrs[numAttrs++] = 1;
				}

				attrs[numAttrs++] = EGL_NONE;

				BX_ASSERT(numAttrs < BX_COUNTOF(attrs), "Out-of-bounds (numAttrs %d, max %d)."
					, numAttrs
					, BX_COUNTOF(attrs)
					);

				numConfigs = 0;
				success = eglChooseConfig(m_display, attrs, &m_config, 1, &numConfigs);

				if (!success
				||  0 == numConfigs)
				{
					configError = success ? EGL_SUCCESS : eglGetError();
					msaaSamples = 0;
					continue;
				}

				break;
			}

			if (!success || 0 == numConfigs)
			{
				fail("egl_config", "eglChooseConfig", configError);
				return;
			}

			m_msaaContext = 1 < msaaSamples;

#	if BX_PLATFORM_ANDROID
			EGLint format;
			eglGetConfigAttrib(m_display, m_config, EGL_NATIVE_VISUAL_ID, &format);
			ANativeWindow_setBuffersGeometry(
				  (ANativeWindow*)g_platformData.nwh
				, _resolution.width
				, _resolution.height
				, format
				);

#	elif BX_PLATFORM_RPI
			DISPMANX_DISPLAY_HANDLE_T dispmanDisplay = vc_dispmanx_display_open(0);
			DISPMANX_UPDATE_HANDLE_T  dispmanUpdate  = vc_dispmanx_update_start(0);

			VC_RECT_T dstRect = { 0, 0, int32_t(_resolution.width),        int32_t(_resolution.height)       };
			VC_RECT_T srcRect = { 0, 0, int32_t(_resolution.width)  << 16, int32_t(_resolution.height) << 16 };

			DISPMANX_ELEMENT_HANDLE_T dispmanElement = vc_dispmanx_element_add(dispmanUpdate
				, dispmanDisplay
				, 0
				, &dstRect
				, 0
				, &srcRect
				, DISPMANX_PROTECTION_NONE
				, NULL
				, NULL
				, DISPMANX_NO_ROTATE
				);

			s_dispmanWindow.element = dispmanElement;
			s_dispmanWindow.width   = _resolution.width;
			s_dispmanWindow.height  = _resolution.height;
			nwh = (EGLNativeWindowType) &s_dispmanWindow;

			vc_dispmanx_update_submit_sync(dispmanUpdate);
#	endif // BX_PLATFORM_ANDROID

#	if BX_PLATFORM_LINUX
			if (g_platformData.type == NativeWindowHandleType::Wayland)
			{
				m_waylandEglDll = waylandEglOpen();
				if (NULL == m_waylandEglDll)
				{
					destroy();
					return;
				}
			}
#	endif // BX_PLATFORM_LINUX

			if (headless)
			{
				EGLint pbAttribs[] =
				{
					EGL_WIDTH,  EGLint(1),
					EGL_HEIGHT, EGLint(1),

					EGL_NONE
				};

				m_surface = eglCreatePbufferSurface(m_display, m_config, pbAttribs);
			}
			else
			{
#	if BX_PLATFORM_LINUX
				if (g_platformData.type == NativeWindowHandleType::Wayland)
				{
					// A wl_surface needs to be first wrapped in a wl_egl_window
					// before it can be used to create the EGLSurface.
					m_eglWindow = wl_egl_window_create(
						  (wl_surface*)nwh
						, _resolution.width
						, _resolution.height
						);
					if (NULL == m_eglWindow)
					{
						fail("egl_surface", "wl_egl_window_create", 0);
						return;
					}
					nwh = (EGLNativeWindowType) m_eglWindow;
				}
#	endif // BX_PLATFORM_LINUX

				m_surface = eglCreateWindowSurface(m_display, m_config, nwh, NULL);
			}

			if (EGL_NO_SURFACE == m_surface)
			{
				fail("egl_surface", headless ? "eglCreatePbufferSurface" : "eglCreateWindowSurface", eglGetError());
				return;
			}

			const bool hasEglKhrCreateContext = major > 1 || (1 == major && minor >= 5)
				|| !bx::findIdentifierMatch(extensions, "EGL_KHR_create_context").isEmpty();
			EGLint contextError = EGL_SUCCESS;

			for (uint32_t ii = 0; ii < 2; ++ii)
			{
				bx::StaticMemoryBlockWriter writer(s_contextAttrs, sizeof(s_contextAttrs) );

				EGLint flags = 0;

#	if BX_PLATFORM_RPI
				BX_UNUSED(hasEglKhrCreateContext);
#	else
				if (hasEglKhrCreateContext)
				{
					if (BX_ENABLED(BGFX_CONFIG_RENDERER_OPENGL) )
					{
						bx::write(&writer, EGLint(EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR), bx::ErrorAssert{});
						bx::write(&writer, EGLint(EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR), bx::ErrorAssert{});
					}

					bx::write(&writer, EGLint(EGL_CONTEXT_MAJOR_VERSION_KHR), bx::ErrorAssert{});
					bx::write(&writer, EGLint(glVersion / 10), bx::ErrorAssert{});

					bx::write(&writer, EGLint(EGL_CONTEXT_MINOR_VERSION_KHR), bx::ErrorAssert{});
					bx::write(&writer, EGLint(glVersion % 10), bx::ErrorAssert{});

					if (0 == ii)
					{
						flags |= BGFX_CONFIG_DEBUG ? 0
							| EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR
//							| EGL_OPENGL_ES3_BIT_KHR
							: 0
							;

						bx::write(&writer, EGLint(EGL_CONTEXT_FLAGS_KHR), bx::ErrorAssert{} );
						bx::write(&writer, flags, bx::ErrorAssert{});
					}
				}
				else
#	endif // BX_PLATFORM_RPI
				{
					bx::write(&writer, EGLint(EGL_CONTEXT_CLIENT_VERSION), bx::ErrorAssert{} );
					bx::write(&writer, EGLint(glVersion / 10), bx::ErrorAssert{} );
				}

				bx::write(&writer, EGLint(EGL_NONE), bx::ErrorAssert{} );

				m_context = eglCreateContext(m_display, m_config, EGL_NO_CONTEXT, s_contextAttrs);
				if (NULL != m_context)
				{
					break;
				}
				contextError = eglGetError();

				BX_TRACE("Failed to create EGL context with EGL_CONTEXT_FLAGS_KHR (%08x). Retrying without it!", flags);
			}

			if (EGL_NO_CONTEXT == m_context)
			{
				fail("egl_context", "eglCreateContext", contextError);
				return;
			}
			m_ownsContext = true;

			success = eglMakeCurrent(m_display, m_surface, m_surface, m_context);
			if (!success)
			{
				fail("egl_make_current", "eglMakeCurrent", eglGetError());
				return;
			}
			m_current = NULL;

			m_swapInterval = !!(_resolution.reset & BGFX_RESET_VSYNC) ? 1 : 0;
			const int32_t intervalError = applySwapInterval();
			if (EGL_SUCCESS != intervalError)
			{
				fail("egl_swap_interval", "eglSwapInterval", intervalError);
				return;
			}
		}
		else
		{
			m_context = (EGLContext)g_platformData.context;
			if (m_context != eglGetCurrentContext())
			{
				fail("egl_make_current", "eglGetCurrentContext", eglGetError());
				return;
			}
		}

		if (const char* missing = import(); NULL != missing)
		{
			fail("gl_symbols", missing, 0);
			return;
		}

		g_internalData.context = m_context;
	}

	void GlContext::destroy()
	{
		BX_TRACE("GLContext::destroy()");
		bool restorePreviousContext = false;
		if (EGL_NO_DISPLAY != m_display
		&&  (EGL_NO_SURFACE != m_surface || m_ownsContext) )
		{
			restorePreviousContext = m_ownsContext && m_context == eglGetCurrentContext();
#	if BX_PLATFORM_LINUX
			if (NULL != m_retiringSwapChain && m_retiringSwapChain->m_context == eglGetCurrentContext())
			{
				restorePreviousContext = true;
			}
#	endif
			if (restorePreviousContext)
			{
				eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
			}

#	if BX_PLATFORM_LINUX
			if (NULL != m_retiringSwapChain)
			{
				bx::deleteObject(g_allocator, m_retiringSwapChain);
				m_retiringSwapChain = NULL;
			}
#	endif
			if (m_ownsContext)
			{
				eglDestroyContext(m_display, m_context);
			}
			if (EGL_NO_SURFACE != m_surface)
			{
				eglDestroySurface(m_display, m_surface);
			}
		}

		if (m_boundApi && EGL_NONE != m_previousApi)
		{
			eglBindAPI(m_previousApi);
		}
		if (restorePreviousContext && EGL_NO_CONTEXT != m_previousContext)
		{
			eglMakeCurrent(m_previousDisplay, m_previousDraw, m_previousRead, m_previousContext);
		}

#	if BX_PLATFORM_LINUX
		if (NULL != m_eglWindow)
		{
			wl_egl_window_destroy(m_eglWindow);
			m_eglWindow = NULL;
		}
		if (NULL != m_waylandEglDll)
		{
			waylandEglClose(m_waylandEglDll);
			m_waylandEglDll = NULL;
		}
#	endif

		if (m_ownsDisplay)
		{
			eglTerminate(m_display);
		}
		if (g_internalData.context == m_context)
		{
			g_internalData.context = NULL;
		}
		m_context = EGL_NO_CONTEXT;
		m_surface = EGL_NO_SURFACE;
		m_display = EGL_NO_DISPLAY;
		m_config = NULL;
		m_current = NULL;
		m_previousDisplay = EGL_NO_DISPLAY;
		m_previousDraw = EGL_NO_SURFACE;
		m_previousRead = EGL_NO_SURFACE;
		m_previousContext = EGL_NO_CONTEXT;
		m_previousApi = EGL_NONE;
		m_ownsDisplay = false;
		m_ownsContext = false;
		m_boundApi = false;
		m_msaaContext = false;
		m_swapInterval = 0;

		if (NULL != m_glDll)
		{
			bx::dlclose(m_glDll);
			m_glDll = NULL;
		}
#	define GL_EXTENSION(_optional, _proto, _func, _import) _func = NULL
#	include "glimports.h"
#	undef GL_EXTENSION
		eglClose(m_eglDll);
		m_eglDll = NULL;

#	if BX_PLATFORM_WINDOWS
		if (NULL != m_hdc)
		{
			ReleaseDC( (HWND)g_platformData.nwh, m_hdc);
			m_hdc = NULL;
		}
#	endif // BX_PLATFORM_WINDOWS

#	if BX_PLATFORM_RPI
		bcm_host_deinit();
#	endif // BX_PLATFORM_RPI
	}

	int32_t GlContext::resize(const Resolution& _resolution)
	{
#	if BX_PLATFORM_ANDROID
		if (NULL != m_display)
		{
			EGLNativeWindowType nwh = (EGLNativeWindowType )g_platformData.nwh;
			eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
			eglDestroySurface(m_display, m_surface);

			m_surface = eglCreateWindowSurface(m_display, m_config, nwh, NULL);
			BGFX_FATAL(m_surface != EGL_NO_SURFACE, Fatal::UnableToInitialize, "Failed to create surface.");

			EGLBoolean success = eglMakeCurrent(m_display, m_surface, m_surface, m_context);
			BGFX_FATAL(success, Fatal::UnableToInitialize, "Failed to set context.");

			EGLint format;
			eglGetConfigAttrib(m_display, m_config, EGL_NATIVE_VISUAL_ID, &format);
			ANativeWindow_setBuffersGeometry(
				  (ANativeWindow*)g_platformData.nwh
				, _resolution.width
				, _resolution.height
				, format
				);
		}
#	elif BX_PLATFORM_EMSCRIPTEN
		EMSCRIPTEN_CHECK(emscripten_set_canvas_element_size(
			  HTML5_TARGET_CANVAS_SELECTOR
			, _resolution.width
			, _resolution.height
			)
			);
#	elif BX_PLATFORM_LINUX
		if (NULL != m_eglWindow)
		{
			wl_egl_window_resize(
				  m_eglWindow
				, _resolution.width
				, _resolution.height
				, 0
				, 0
				);
		}
#	endif // BX_PLATFORM_*

		if (NULL != m_display)
		{
			const bool vsync = !!(_resolution.reset & BGFX_RESET_VSYNC);
			m_swapInterval = vsync ? 1 : 0;
			// Apply to the currently-bound (main) surface. Secondary SwapChainGL surfaces
			// get the value applied lazily in makeCurrent() when they become current, since
			// eglSwapInterval is per-surface.
			return applySwapInterval();
		}
		return EGL_SUCCESS;
	}

	int32_t GlContext::applySwapInterval()
	{
		if (NULL != m_display && EGL_TRUE != eglSwapInterval(m_display, m_swapInterval) )
		{
			const EGLint error = eglGetError();
			bgfx::trace(__FILE__, uint16_t(__LINE__), "EGL operation=eglSwapInterval error=0x%x interval=%d\n", error, m_swapInterval);
			if (EGL_CONTEXT_LOST == error)
			{
				return error;
			}
			// The surface is already bound. A rejected interval only affects pacing.
		}
		return EGL_SUCCESS;
	}

	uint64_t GlContext::getCaps() const
	{
		return m_ownsContext && BX_ENABLED(0
			| BX_PLATFORM_LINUX
			| BX_PLATFORM_WINDOWS
			| BX_PLATFORM_ANDROID
			)
			? BGFX_CAPS_SWAP_CHAIN
			: 0
			;
	}

	SwapChainGL* GlContext::createSwapChain(void* _nwh, int32_t _width, int32_t _height)
	{
#if BX_PLATFORM_LINUX
		int32_t result;
		const char* operation;
		bool restoreFailed;
		return createSwapChainStatus(_nwh, _width, _height, result, operation, restoreFailed);
#else
		return BX_NEW(g_allocator, SwapChainGL)(m_display, m_config, m_context, (EGLNativeWindowType)_nwh, _width, _height);
#endif
	}

	void GlContext::destroySwapChain(SwapChainGL* _swapChain)
	{
#if BX_PLATFORM_LINUX
		destroySwapChainStatus(_swapChain);
#else
		if (m_current == _swapChain)
		{
			makeCurrent(NULL);
		}
		bx::deleteObject(g_allocator, _swapChain);
#endif
	}

#if BX_PLATFORM_LINUX
	SwapChainGL* GlContext::createSwapChainStatus(void* _nwh, int32_t _width, int32_t _height, int32_t& _result, const char*& _operation, bool& _restoreFailed)
	{
		SwapChainGL* candidate = BX_NEW(g_allocator, SwapChainGL)(m_display, m_config, m_context, (EGLNativeWindowType)_nwh, _width, _height);
		_result = candidate->m_result;
		_operation = candidate->m_operation;
		_restoreFailed = candidate->m_restoreFailed;
		if (EGL_SUCCESS == _result)
		{
			return candidate;
		}
		if (EGL_NO_CONTEXT != candidate->m_context && candidate->m_context == eglGetCurrentContext())
		{
			BX_ASSERT(NULL == m_retiringSwapChain, "A failed EGL window is already pending cleanup.");
			m_retiringSwapChain = candidate;
		}
		else
		{
			bx::deleteObject(g_allocator, candidate);
		}
		return NULL;
	}

	int32_t GlContext::destroySwapChainStatus(SwapChainGL* _swapChain)
	{
		int32_t result = EGL_SUCCESS;
		if (!m_contextLost && _swapChain->m_context == eglGetCurrentContext())
		{
			result = makeCurrentStatus(NULL);
			if (EGL_SUCCESS != result)
			{
				BX_ASSERT(NULL == m_retiringSwapChain, "A failed EGL window is already pending cleanup.");
				m_retiringSwapChain = _swapChain;
				m_current = NULL;
				return result;
			}
		}
		if (m_current == _swapChain)
		{
			m_current = NULL;
		}
		bx::deleteObject(g_allocator, _swapChain);
		return result;
	}
#endif

	void GlContext::swap(SwapChainGL* _swapChain)
	{
		makeCurrent(_swapChain);

		if (NULL == _swapChain)
		{
			if (NULL != m_display)
			{
				EGL_CHECK(eglSwapBuffers(m_display, m_surface) );
			}
		}
		else
		{
			_swapChain->swapBuffers();
		}
	}

	void GlContext::makeCurrent(SwapChainGL* _swapChain)
	{
		const int32_t error = makeCurrentStatus(_swapChain);
		BGFX_FATAL(EGL_SUCCESS == error, Fatal::UnableToInitialize, "eglMakeCurrent failed: 0x%x", error);
	}

	int32_t GlContext::makeCurrentStatus(SwapChainGL* _swapChain)
	{
#if BX_PLATFORM_LINUX
		if (m_contextLost)
		{
			return EGL_CONTEXT_LOST;
		}
		const EGLSurface surface = NULL != _swapChain ? _swapChain->m_surface : m_surface;
		const bool actualMismatch = NULL != m_display && m_current == _swapChain
			&& (contextFor(_swapChain) != eglGetCurrentContext()
				|| surface != eglGetCurrentSurface(EGL_DRAW) || surface != eglGetCurrentSurface(EGL_READ));
#else
		const bool actualMismatch = false;
#endif
		if (m_current != _swapChain || actualMismatch)
		{
			EGLBoolean madeCurrent = EGL_TRUE;
			if (NULL != _swapChain)
			{
				madeCurrent = _swapChain->makeCurrent();
			}
			else if (NULL != m_display)
			{
				madeCurrent = eglMakeCurrent(m_display, m_surface, m_surface, m_context);
			}

			if (EGL_TRUE != madeCurrent)
			{
				const EGLint error = eglGetError();
				return EGL_SUCCESS != error ? error : EGL_BAD_CONTEXT;
			}

			m_current = _swapChain;
#if BX_PLATFORM_LINUX
			recordEglGlState("make-current", eglGetCurrentContext(), contextFor(_swapChain), 0);
			if (NULL != m_retiringSwapChain && eglGetCurrentContext() != m_retiringSwapChain->m_context)
			{
				bx::deleteObject(g_allocator, m_retiringSwapChain);
				m_retiringSwapChain = NULL;
			}
#endif

			// eglSwapInterval is per-surface and must follow the surface switch.
			return applySwapInterval();
		}
		return EGL_SUCCESS;
	}

#if BX_PLATFORM_LINUX
	void GlContext::abandon(uint32_t _fault)
	{
		m_contextLost = true;
		m_contextLossFault = _fault;
		m_current = NULL;
	}
	int32_t GlContext::swapStatus(SwapChainGL* _swapChain, const char** _operation)
	{
		if (NULL != _operation)
		{
			*_operation = "eglMakeCurrent";
		}
		const int32_t bindError = makeCurrentStatus(_swapChain);
		if (EGL_SUCCESS != bindError)
		{
			return bindError;
		}
		if (NULL == m_display)
		{
			return EGL_SUCCESS;
		}
		if (NULL != _operation)
		{
			*_operation = "eglSwapBuffers";
		}
		const EGLSurface surface = NULL == _swapChain ? m_surface : _swapChain->m_surface;
		if (EGL_TRUE == eglSwapBuffers(m_display, surface) )
		{
			return EGL_SUCCESS;
		}
		const EGLint error = eglGetError();
		return EGL_SUCCESS != error ? error : EGL_BAD_SURFACE;
	}

	void* GlContext::currentContext() const
	{
		return eglGetCurrentContext();
	}

	void* GlContext::contextFor(const SwapChainGL* _swapChain) const
	{
		return NULL == _swapChain ? m_context : _swapChain->m_context;
	}

	uintptr_t GlContext::nativeWindowFor(const SwapChainGL* _swapChain) const
	{
		return NULL == _swapChain ? 0 : uintptr_t(_swapChain->m_nwh);
	}
#endif

	const char* GlContext::import()
	{
		BX_TRACE("Import:");

#	if BX_PLATFORM_WINDOWS || BX_PLATFORM_LINUX
#		if BX_PLATFORM_WINDOWS
#			if BGFX_CONFIG_RENDERER_OPENGL
#				define LIBRARY_NAME "libGL.dll"
#			else
#				define LIBRARY_NAME "libGLESv2.dll"
#			endif // BGFX_CONFIG_RENDERER_OPENGL
#		elif BX_PLATFORM_LINUX
#			if BGFX_CONFIG_RENDERER_OPENGL
#				define LIBRARY_NAME "libGL.so.1"
#			else
#				define LIBRARY_NAME "libGLESv2.so.2"
#			endif // BGFX_CONFIG_RENDERER_OPENGL
#		endif

		m_glDll = bx::dlopen(LIBRARY_NAME);

#		define GL_EXTENSION(_optional, _proto, _func, _import)                           \
			{                                                                            \
				if (NULL == _func)                                                       \
				{                                                                        \
					if (NULL != m_glDll)                                                \
					{                                                                    \
						_func = bx::dlsym<_proto>(m_glDll, #_import);                    \
					}                                                                    \
					if (NULL == _func && !_optional)                                    \
					{                                                                    \
						_func = reinterpret_cast<_proto>(eglGetProcAddress(#_import));  \
					}                                                                    \
					BX_TRACE("\t%p " #_func " (" #_import ")", _func);                   \
					if (!_optional && NULL == _func)                                    \
					{                                                                    \
						return #_import;                                                 \
					}                                                                    \
				}                                                                        \
			}
#	else
#		define GL_EXTENSION(_optional, _proto, _func, _import)                           \
			{                                                                            \
				if (NULL == _func)                                                       \
				{                                                                        \
					_func = reinterpret_cast<_proto>(eglGetProcAddress(#_import) );      \
					BX_TRACE("\t%p " #_func " (" #_import ")", _func);                   \
					if (!_optional && NULL == _func)                                    \
					{                                                                    \
						return #_import;                                                 \
					}                                                                    \
				}                                                                        \
			}

#	endif // BX_PLATFORM_

#	include "glimports.h"

#	undef GL_EXTENSION
		return NULL;
	}

} /* namespace gl */ } // namespace bgfx

#	endif // BGFX_USE_EGL
#endif // (BGFX_CONFIG_RENDERER_OPENGLES || BGFX_CONFIG_RENDERER_OPENGL)
