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
	int presentA;
	int presentB;
	int createFailed;
	int attachA;
	int attachB;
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
		const BOOL success = ::SwapBuffers(dc);
		if (success)
		{
			const HWND window = WindowFromDC(dc);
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
	const bool flipBefore = argc > 1 && std::strcmp(argv[1], "draw-before") == 0;
	const bool invalidInput = argc > 1 && std::strcmp(argv[1], "api-input") == 0;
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
	frame(true);
	frame(true);
	bool faultIsolated;
	if (invalidInput)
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
	return injectedBinds == (invalidInput ? 0 : 1) && faultIsolated && recovered ? 0 : 10;
}
