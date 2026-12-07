#include "bgfx_p.h"
#include "renderer_gl.h"

#include <cstdio>

using namespace bgfx::gl;

namespace
{
	PFNWGLMAKECURRENTPROC realMakeCurrent;
	HDC failedDc;
	HWND failedWindow;
	int failureCount;
	HDC failedSwapDc;
	int swapFailures;
	int swaps;
	PFNWGLSWAPINTERVALEXTPROC realSwapInterval;
	HDC failedIntervalDc;
	int intervalFailures;

	BOOL WINAPI injectMakeCurrent(HDC dc, HGLRC context)
	{
		if (failureCount > 0 && (dc == failedDc || (failedWindow && ::WindowFromDC(dc) == failedWindow)))
		{
			--failureCount;
			// WGL clears the render thread's current context on a failed bind.
			realMakeCurrent(nullptr, nullptr);
			SetLastError(ERROR_INVALID_HANDLE);
			return FALSE;
		}

		return realMakeCurrent(dc, context);
	}

	BOOL WINAPI injectSwapInterval(int interval)
	{
		if (intervalFailures > 0 && ::wglGetCurrentDC() == failedIntervalDc)
		{
			--intervalFailures;
			SetLastError(ERROR_NOT_SUPPORTED);
			return FALSE;
		}
		return realSwapInterval(interval);
	}
}

namespace bgfx { namespace gl
{
	extern PFNWGLSWAPINTERVALEXTPROC wglSwapIntervalEXT;

	BOOL probeSwapBuffers(HDC dc)
	{
		++swaps;
		if (dc == failedSwapDc && swapFailures > 0)
		{
			--swapFailures;
			SetLastError(ERROR_INVALID_HANDLE);
			return FALSE;
		}
		return ::SwapBuffers(dc);
	}
} }

int main()
{
	WNDCLASSW cls{};
	cls.lpfnWndProc = DefWindowProcW;
	cls.hInstance = GetModuleHandleW(nullptr);
	cls.lpszClassName = L"MxRenderWglBinding";
	if (!RegisterClassW(&cls))
	{
		return 1;
	}

	auto window = [&] {
		return CreateWindowW(cls.lpszClassName, L"", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
			0, 0, 96, 96, nullptr, nullptr, cls.hInstance, nullptr);
	};
	const HWND mainWindow = window();
	const HWND windowA = window();
	const HWND windowB = window();
	const HWND windowC = window();
	if (!mainWindow || !windowA || !windowB || !windowC)
	{
		return 2;
	}

	bgfx::renderFrame();
	bgfx::Init init;
	init.type = bgfx::RendererType::Noop;
	init.fallback = false;
	init.platformData.nwh = mainWindow;
	init.resolution.width = 96;
	init.resolution.height = 96;
	if (!bgfx::init(init))
	{
		return 3;
	}

	GlContext context;
	context.create(init.resolution);
	if (!context.isValid())
	{
		return 4;
	}

	auto* chainA = context.createSwapChain(windowA, 96, 96);
	auto* chainB = context.createSwapChain(windowB, 96, 96);
	if (!chainA || !chainB)
	{
		return 5;
	}

	context.makeCurrent(chainA);
	const HDC dcA = ::wglGetCurrentDC();
	context.makeCurrent(chainB);
	const HDC dcB = ::wglGetCurrentDC();
	if (!dcA || !dcB || dcA == dcB)
	{
		return 6;
	}

	realMakeCurrent = bgfx::gl::wglMakeCurrent;
	bgfx::gl::wglMakeCurrent = injectMakeCurrent;
	failedDc = dcA;
	failureCount = 1;
	context.makeCurrent(chainA);
	if (failureCount != 0 || ::wglGetCurrentContext() != nullptr)
	{
		return 7;
	}
	context.makeCurrent(chainA);
	const bool retryBoundA = ::wglGetCurrentDC() == dcA;
	context.makeCurrent(chainB);
	const bool independentB = ::wglGetCurrentDC() == dcB;

	failedDc = nullptr;
	failedWindow = windowC;
	failureCount = 1;
	auto* failedChain = context.createSwapChain(windowC, 96, 96);
	const bool rejectedCreation = failureCount == 0 && !failedChain;
	const bool restoredB = ::wglGetCurrentDC() == dcB;
	if (failedChain)
	{
		context.destroySwapChain(failedChain);
	}
	failureCount = 0;
	auto* chainC = context.createSwapChain(windowC, 96, 96);
	const bool recoveredCreation = nullptr != chainC;
	if (chainC)
	{
		context.destroySwapChain(chainC);
	}

	context.makeCurrent(chainB);
	failedDc = dcA;
	failedWindow = nullptr;
	failureCount = 1;
	const int beforeRejectedSwap = swaps;
	context.swap(chainA);
	const bool suppressedSwap = failureCount == 0 && swaps == beforeRejectedSwap;

	failedSwapDc = dcA;
	swapFailures = 1;
	const int beforeFailedPresent = swaps;
	context.swap(chainA);
	context.swap(chainB);
	context.swap(chainA);
	const bool recoveredPresent = swapFailures == 0 && swaps == beforeFailedPresent + 3;

	realSwapInterval = wglSwapIntervalEXT;
	bool optionalInterval = true;
	if (realSwapInterval)
	{
		wglSwapIntervalEXT = injectSwapInterval;
		failedIntervalDc = dcA;
		intervalFailures = 1;
		init.resolution.reset ^= BGFX_RESET_VSYNC;
		context.resize(init.resolution);
		const int beforeOptionalInterval = swaps;
		context.swap(chainA);
		context.swap(chainA);
		optionalInterval = intervalFailures == 0 && swaps == beforeOptionalInterval + 2;
		wglSwapIntervalEXT = realSwapInterval;
	}

	bgfx::gl::wglMakeCurrent = realMakeCurrent;
	context.makeCurrent();
	context.destroySwapChain(chainA);
	context.destroySwapChain(chainB);
	context.destroy();
	bgfx::shutdown();
	DestroyWindow(windowC);
	DestroyWindow(windowB);
	DestroyWindow(windowA);
	DestroyWindow(mainWindow);

	std::printf("WGL retry_bound_a=%d independent_b=%d rejected_creation=%d restored_b=%d recovered_creation=%d"
		" suppressed_swap=%d recovered_present=%d optional_interval=%d\n",
		retryBoundA, independentB, rejectedCreation, restoredB, recoveredCreation, suppressedSwap, recoveredPresent, optionalInterval);
	return retryBoundA && independentB && rejectedCreation && restoredB && recoveredCreation
		&& suppressedSwap && recoveredPresent && optionalInterval ? 0 : 10;
}
