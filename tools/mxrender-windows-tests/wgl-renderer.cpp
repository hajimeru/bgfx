#include "bgfx_p.h"
#include "renderer_gl.h"
#include "probe-qt.h"
#include "vs_clear.bin.h"
#include "fs_clear1.bin.h"

#include <cstdio>
#include <cstring>

namespace
{
	HWND windowA;
	HWND windowB;
	bgfx::gl::PFNWGLMAKECURRENTPROC realMakeCurrent;
	decltype(bgfx::gl::glDrawArraysInstanced) realDrawArraysInstanced;
	int triangleDraws;
	bool failBind;
	int injectedBinds;
	int swapCallsA;
	int presentA;
	int presentB;
	int createFailed;
	int attachA;
	int attachB;
	int initialAttachA;
	bool sampleResize;
	int sampledA;
	int sampledB;
	int shotFailed;
	int droppedA;
	uint32_t firstGeneration;
	uint32_t secondGeneration;
	uint32_t bGeneration;
	uint32_t failedId;
	uint32_t shotId;
	uint32_t dropId;

	void APIENTRY countDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances)
	{
		triangleDraws += mode == GL_TRIANGLES && first == 0 && count == 3;
		realDrawArraysInstanced(mode, first, count, instances);
	}

	BOOL WINAPI injectMakeCurrent(HDC dc, HGLRC context)
	{
		if (failBind && dc && WindowFromDC(dc) == windowA)
		{
			failBind = false;
			++injectedBinds;
			realMakeCurrent(nullptr, nullptr);
			SetLastError(ERROR_INVALID_HANDLE);
			return FALSE;
		}
		return realMakeCurrent(dc, context);
	}

	void onFault(const bgfx::OpenGLFault& fault, void*)
	{
		if (fault.action == bgfx::OpenGLFaultAction::FailScreenshot && fault.screenshot
		&&  std::strcmp(fault.screenshot, "failed-wgl-shot") == 0)
		{
			++shotFailed;
			shotId = fault.id;
		}
		if (fault.nativeWindow == uintptr_t(windowA))
		{
			if (fault.action == bgfx::OpenGLFaultAction::AttachWindow && fault.windowGeneration == firstGeneration)
			{
				++initialAttachA;
			}
			if (fault.action == bgfx::OpenGLFaultAction::DropWindow && fault.windowGeneration == firstGeneration)
			{
				++droppedA;
				dropId = fault.id;
			}
			if (fault.action == bgfx::OpenGLFaultAction::FailWindowCreation && fault.windowGeneration == firstGeneration)
			{
				++createFailed;
				failedId = fault.id;
			}
			if (fault.action == bgfx::OpenGLFaultAction::AttachWindow && fault.windowGeneration == secondGeneration)
			{
				++attachA;
			}
		}
		if (fault.nativeWindow == uintptr_t(windowB)
		&&  fault.action == bgfx::OpenGLFaultAction::AttachWindow
		&&  fault.windowGeneration == bGeneration)
		{
			++attachB;
		}
	}
}

namespace bgfx { namespace gl
{
	BOOL probeSwapBuffers(HDC dc)
	{
		const HWND window = WindowFromDC(dc);
		swapCallsA += window == windowA;
		if (sampleResize && (window == windowA || window == windowB))
		{
			RECT client{};
			GetClientRect(window, &client);
			uint8_t rgba[4]{};
			glReadPixels(client.right - 4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
			if (window == windowA)
			{
				sampledA += rgba[0] == 0x30 && rgba[1] == 0xc0 && rgba[2] == 0x40;
			}
			else
			{
				sampledB += rgba[0] == 0xe0 && rgba[1] == 0x40 && rgba[2] == 0x10;
			}
		}
		const BOOL success = ::SwapBuffers(dc);
		if (success)
		{
			presentA += window == windowA;
			presentB += window == windowB;
		}
		return success;
	}
} }

int main(int argc, char** argv)
{
	const bool create = argc > 1 && std::strcmp(argv[1], "create") == 0;
	const bool screenshot = argc > 1 && std::strcmp(argv[1], "screenshot") == 0;
	const bool stale = argc > 1 && std::strcmp(argv[1], "stale-swap") == 0;
	const bool flipBefore = stale || (argc > 1 && std::strcmp(argv[1], "draw-before") == 0);
	const bool invalidInput = argc > 1 && std::strcmp(argv[1], "api-input") == 0;
	const bool resize = argc > 1 && std::strcmp(argv[1], "resize") == 0;
	int heartbeat = 0;
	HWND mainWindow;
#if defined(MXR_PROBE_QT)
	QApplication app(argc, argv);
	QTimer timer;
	QObject::connect(&timer, &QTimer::timeout, [&] { ++heartbeat; });
	timer.start(0);
	QWidget windows[3];
	for (QWidget& widget : windows)
	{
		widget.setAttribute(Qt::WA_NativeWindow);
		if (resize || stale)
		{
			widget.setWindowFlag(Qt::FramelessWindowHint);
		}
		widget.resize(96, 96);
	}
	mainWindow = reinterpret_cast<HWND>(windows[0].winId());
	windowA = reinterpret_cast<HWND>(windows[1].winId());
	windowB = reinterpret_cast<HWND>(windows[2].winId());
#else
	WNDCLASSW cls{};
	cls.lpfnWndProc = DefWindowProcW;
	cls.hInstance = GetModuleHandleW(nullptr);
	cls.lpszClassName = L"MxRenderWglRenderer";
	if (!RegisterClassW(&cls))
	{
		return 1;
	}
	auto window = [&] {
		return CreateWindowW(cls.lpszClassName, L"", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
			0, 0, 96, 96, nullptr, nullptr, cls.hInstance, nullptr);
	};
	mainWindow = window();
	windowA = window();
	windowB = window();
#endif
	if (!mainWindow || !windowA || !windowB)
	{
		return 2;
	}
	if (resize || stale)
	{
		SetWindowPos(windowA, nullptr, 100, 100, 96, 96, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		// The stale-swap case keeps B as a deliberate fixed-size framebuffer.
		const int windowSizeB = stale ? 112 : 96;
		SetWindowPos(windowB, nullptr, 360, 100, windowSizeB, windowSizeB, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
	}

	bgfx::renderFrame();
	bgfx::setOpenGLFaultCallback(onFault);
	bgfx::Init init;
	init.type = bgfx::RendererType::OpenGL;
	init.fallback = false;
	init.platformData.nwh = mainWindow;
	init.resolution.width = 96;
	init.resolution.height = 96;
	init.resolution.reset = flipBefore ? BGFX_RESET_NONE : BGFX_RESET_FLIP_AFTER_RENDER;
	if (!bgfx::init(init))
	{
		return 3;
	}
	realMakeCurrent = bgfx::gl::wglMakeCurrent;
	bgfx::gl::wglMakeCurrent = injectMakeCurrent;
	auto handleA = bgfx::createFrameBuffer(windowA, 96, 96);
	firstGeneration = bgfx::getWindowFrameBufferGeneration(handleA, windowA);
	const auto handleB = bgfx::createFrameBuffer(windowB, 96, 96);
	bGeneration = bgfx::getWindowFrameBufferGeneration(handleB, windowB);
	if (!bgfx::isValid(handleA) || !bgfx::isValid(handleB) || !firstGeneration || !bGeneration)
	{
		return 4;
	}

	bgfx::setViewFrameBuffer(0, handleA);
	bgfx::setViewFrameBuffer(1, handleB);
	bgfx::setViewFrameBuffer(2, handleA);
	for (bgfx::ViewId view = 0; view < 3; ++view)
	{
		bgfx::setViewRect(view, 0, 0, 96, 96);
		bgfx::setViewClear(view, BGFX_CLEAR_COLOR, view == 1 ? 0xe04010ff : 0x30c040ff);
	}
	auto frame = [](bool drawA, bool repeatA = false) {
		if (drawA)
		{
			bgfx::touch(0);
		}
		bgfx::touch(1);
		if (repeatA)
		{
			bgfx::touch(2);
		}
		bgfx::frame();
#if defined(MXR_PROBE_QT)
		QCoreApplication::processEvents();
#endif
	};

	failBind = create;
	if (!resize)
	{
		frame(true);
		frame(true);
	}
	bool faultIsolated;
	if (stale)
	{
		constexpr UINT positionFlags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
		const bool baseline = presentA > 0 && presentB > 0;
		const int beforeA = swapCallsA;
		const int beforeB = presentB;
		const bool nativeResized = SetWindowPos(windowA, nullptr, 0, 0, 134, 118, positionFlags);
		frame(false);
		const bool skipped = swapCallsA == beforeA && presentB > beforeB;

		const bool accepted = bgfx::resizeWindowFrameBuffer(handleA, windowA, 134, 118);
		bgfx::setViewRect(0, 0, 0, 134, 118);
		frame(true);
		sampleResize = true;
		frame(false);
		sampleResize = false;
		const bool latestFrame = swapCallsA == beforeA + int(!skipped) + 1 && sampledA == 1;
		const bool stable = bgfx::getWindowFrameBufferGeneration(handleA, windowA) == firstGeneration
			&& initialAttachA == 1 && attachB == 1 && !droppedA && !createFailed;

		const bool nativeRounded = SetWindowPos(windowA, nullptr, 0, 0, 135, 119, positionFlags);
		frame(true);
		const int beforeRounded = presentA;
		frame(false);
		const bool roundedFrame = presentA == beforeRounded + 1;
		std::printf("WGL stale_swap initial_swap=%d skipped=%d latest_frame=%d stable=%d rounded_frame=%d\n",
			baseline, skipped, latestFrame, stable, roundedFrame);
		faultIsolated = baseline && nativeResized && skipped && accepted && latestFrame && stable
			&& nativeRounded && roundedFrame;
	}
	else if (resize)
	{
		constexpr UINT positionFlags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
		unsigned rejected = 0;
		auto requestSize = [&](uint16_t width, uint16_t height) {
			RECT client{};
			const bool correctSize = SetWindowPos(windowA, nullptr, 0, 0, width, height, positionFlags)
				&& GetClientRect(windowA, &client) && client.right == width && client.bottom == height;
			const bool accepted = bgfx::resizeWindowFrameBuffer(handleA, windowA, width, height);
			rejected += !accepted;
			bgfx::setViewRect(0, 0, 0, width, height);
			return correctSize && accepted;
		};
		sampleResize = true;
		// Queue one resize before the first attach and two before the next frame.
		const bool pending = requestSize(134, 118);
		frame(true);
		const bool firstFrame = sampledA == 1 && sampledB == 1 && presentA == 1 && presentB == 1;
		const bool intermediate = requestSize(152, 128);
		const bool latest = requestSize(192, 144);
		frame(true);
		const bool nextFrame = sampledA == 2 && sampledB == 2 && presentA == 2 && presentB == 2;
		sampleResize = false;

		const auto offscreen = bgfx::createFrameBuffer(4, 4, bgfx::TextureFormat::RGBA8);
		const bool invalidRejected =
			!bgfx::resizeWindowFrameBuffer(BGFX_INVALID_HANDLE, windowA, 96, 96)
			&& !bgfx::resizeWindowFrameBuffer(offscreen, windowA, 96, 96)
			&& !bgfx::resizeWindowFrameBuffer(handleA, windowB, 96, 96)
			&& !bgfx::resizeWindowFrameBuffer(handleA, windowA, 0, 96)
			&& !bgfx::resizeWindowFrameBuffer(handleA, windowA, 96, 0);
		bgfx::destroy(offscreen);
		const bool stable = bgfx::getWindowFrameBufferGeneration(handleA, windowA) == firstGeneration
			&& initialAttachA == 1 && attachB == 1 && !droppedA && !createFailed;

		// Retire A with a resize queued, then attach a new generation to the same HWND.
		const bool queuedBeforeRetire = bgfx::resizeWindowFrameBuffer(handleA, windowA, 200, 160);
		bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
		bgfx::setViewFrameBuffer(2, BGFX_INVALID_HANDLE);
		bgfx::destroy(handleA);
		frame(false);
		const bool retiredRejected = !bgfx::resizeWindowFrameBuffer(handleA, windowA, 200, 160);
		handleA = bgfx::createFrameBuffer(windowA, 192, 144);
		secondGeneration = bgfx::getWindowFrameBufferGeneration(handleA, windowA);
		bgfx::setViewFrameBuffer(0, handleA);
		bgfx::setViewFrameBuffer(2, handleA);
		sampleResize = true;
		frame(true);
		sampleResize = false;
		const bool recreated = secondGeneration != firstGeneration && attachA == 1 && sampledA == 3 && sampledB == 3;
		std::printf("WGL resize rejected=%u first_frame=%d next_frame=%d invalid_rejected=%d stable=%d recreated=%d sampled_a=%d sampled_b=%d\n",
			rejected, firstFrame, nextFrame, invalidRejected, stable, recreated, sampledA, sampledB);
		faultIsolated = pending && intermediate && latest && firstFrame && nextFrame && invalidRejected && stable
			&& queuedBeforeRetire && retiredRejected && recreated;
	}
	else if (invalidInput)
	{
		const float positions[] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
		bgfx::VertexLayout layout;
		layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float).end();
		const auto buffer = bgfx::createVertexBuffer(bgfx::copy(positions, sizeof(positions)), layout);
		const auto sampler = bgfx::createUniform("s_probeTexture", bgfx::UniformType::Sampler);
		const auto texture = bgfx::createTexture2D(1, 1, false, 1, bgfx::TextureFormat::RGBA8);
		const auto vertex = bgfx::createShader(bgfx::copy(vs_clear_glsl, sizeof(vs_clear_glsl)));
		const auto fragment = bgfx::createShader(bgfx::copy(fs_clear1_glsl, sizeof(fs_clear1_glsl)));
		const auto program = bgfx::createProgram(vertex, fragment, true);
		auto draw = [&] {
			bgfx::setVertexBuffer(0, buffer);
			bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
			bgfx::submit(0, program);
		};
		frame(true);
		realDrawArraysInstanced = bgfx::gl::glDrawArraysInstanced;
		bgfx::gl::glDrawArraysInstanced = countDrawArraysInstanced;
		const int beforeA = presentA;
		const int beforeB = presentB;
		bgfx::setTexture(0, sampler, texture, 0, 1, 1, 1);
		draw();
		frame(true);
		faultIsolated = triangleDraws == 0 && presentA > beforeA && presentB > beforeB;
		draw();
		frame(true);
		faultIsolated &= triangleDraws == 1;
		bgfx::gl::glDrawArraysInstanced = realDrawArraysInstanced;
		bgfx::destroy(program);
		bgfx::destroy(texture);
		bgfx::destroy(sampler);
		bgfx::destroy(buffer);
	}
	else if (create)
	{
		faultIsolated = createFailed == 1 && failedId != 0 && attachA == 0 && attachB == 1 && presentA == 0 && presentB > 0;
		bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
		bgfx::setViewFrameBuffer(2, BGFX_INVALID_HANDLE);
		bgfx::destroy(handleA);
		frame(false);
		handleA = bgfx::createFrameBuffer(windowA, 96, 96);
		secondGeneration = bgfx::getWindowFrameBufferGeneration(handleA, windowA);
		bgfx::setViewFrameBuffer(0, handleA);
		bgfx::setViewFrameBuffer(2, handleA);
	}
	else
	{
		// Drain before arming when presentation occurs at the start of the next frame.
		if (flipBefore)
		{
			frame(false);
		}
		const int beforeA = presentA;
		const int beforeB = presentB;
		failBind = true;
		if (screenshot)
		{
			bgfx::requestScreenShot(handleA, "failed-wgl-shot");
			frame(false);
			faultIsolated = shotFailed == 1 && shotId != 0 && presentA == beforeA && presentB > beforeB;
		}
		else
		{
			bgfx::requestScreenShot(handleA, "failed-wgl-shot");
			frame(true, true);
			if (flipBefore)
			{
				frame(false);
			}
			faultIsolated = presentA == beforeA && presentB > beforeB
				&& shotFailed == 1 && droppedA == 1 && dropId != 0 && shotId == dropId;
		}
	}
	const int beforeRecovery = presentA;
	frame(true);
	bgfx::requestScreenShot(handleA, "recovered-wgl-shot");
	frame(true);
	const bool recovered = presentA > beforeRecovery
		&& (!create || (attachA == 1 && secondGeneration != firstGeneration));

	bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
	bgfx::setViewFrameBuffer(1, BGFX_INVALID_HANDLE);
	bgfx::setViewFrameBuffer(2, BGFX_INVALID_HANDLE);
	bgfx::destroy(handleB);
	bgfx::destroy(handleA);
	bgfx::frame();
	bgfx::gl::wglMakeCurrent = realMakeCurrent;
	bgfx::shutdown();
	bgfx::setOpenGLFaultCallback(nullptr);
#if !defined(MXR_PROBE_QT)
	DestroyWindow(windowB);
	DestroyWindow(windowA);
	DestroyWindow(mainWindow);
#endif
	std::printf("WGL injected=%d isolated=%d recovered=%d present_a=%d present_b=%d creation_failed=%d attached_a=%d attached_b=%d recovered_generation=%u failed_screenshot=%d drop_fault=%u screenshot_fault=%u heartbeat=%d\n",
		injectedBinds, faultIsolated, recovered, presentA, presentB, createFailed, attachA, attachB, secondGeneration, shotFailed, dropId, shotId, heartbeat);
#if defined(MXR_PROBE_QT)
	if (heartbeat < 4)
	{
		return 5;
	}
#endif
	return injectedBinds == (resize || stale || invalidInput ? 0 : 1) && faultIsolated && recovered ? 0 : 10;
}
