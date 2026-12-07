#include "bgfx_p.h"
#include "renderer_d3d11.h"
#include "vs_clear.bin.h"
#include "fs_clear0.bin.h"
#include "../../examples/17-drawstress/vs_drawstress.bin.h"
#include "../../examples/17-drawstress/fs_drawstress.bin.h"
#include "../../examples/17-drawstress/vs_drawstress_tex.bin.h"
#include "../../examples/17-drawstress/fs_drawstress_tex.bin.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include "probe-qt.h"

namespace bgfx { namespace d3d11
{
	namespace
	{
		Dxgi::SwapChainI* firstChain;
		Dxgi::SwapChainI* secondChain;
		bool holdQueries;
		bool holdOcclusion;
		bool probePresentation;
		HRESULT nextPresent = S_OK;
		int reads;
		int forcedNotReady;
		int firstPresents;
		int secondPresents;
		bool failScreenshotMap;
		bool failWindowCreation;
		bool failResize;
		HWND mainMsaaWindow;
		bool rejectMainMsaaChain;
		bool rejectMainMsaaColor;
		bool rejectMainMsaaDepth;
		UINT msaaColorSamples;
		int mainMsaaCreates;
		int mainMsaaColorFailures;
		int mainMsaaDepthFailures;
		int mainMsaaPresents;
		int resizeCalls;
		int screenshotFailures;
		int readbackFailures;
		int retireNotifications;
		bool failReadbackMap;
		bool failReadbackCreate;
		uint32_t lastReadbackFault;
		int readbackMapCalls;
		bool failVertexShader;
		bool failVertexBuffer;
		bool failTexture;
		bool failTextureView;
		int textureFailures;
		int nullTextureViewCalls;
		ID3D11Resource* targetedTexture;
		int regularDraws;
		const void* expectedReadback;
		HWND rejectedWindow;
	}

	HRESULT probeGetData(ID3D11DeviceContext* context, ID3D11Asynchronous* query, void* data, UINT size, UINT flags)
	{
		++reads;
		if (reads < 5000 && (holdQueries || holdOcclusion) )
		{
			D3D11_QUERY_DESC desc{};
			static_cast<ID3D11Query*>(query)->GetDesc(&desc);
			if (holdOcclusion == (desc.Query == D3D11_QUERY_OCCLUSION))
			{
				++forcedNotReady;
				return S_FALSE;
			}
		}
		return context->GetData(query, data, size, flags);
	}

	HRESULT probePresent(Dxgi::SwapChainI* chain, UINT sync, UINT flags)
	{
		if (mainMsaaWindow)
		{
			HWND window = nullptr;
			if (SUCCEEDED(chain->GetHwnd(&window)) && window == mainMsaaWindow)
			{
				const HRESULT result = chain->Present(sync, flags);
				mainMsaaPresents += SUCCEEDED(result);
				return result;
			}
		}

		if (probePresentation)
		{
			if (!firstChain)
			{
				firstChain = chain;
			}
			if (chain == firstChain)
			{
				++firstPresents;
				if (S_OK != nextPresent)
				{
					HRESULT result = nextPresent;
					nextPresent = S_OK;
					return result;
				}
			}
			else
			{
				if (!secondChain)
				{
					secondChain = chain;
				}
				if (chain == secondChain)
				{
					++secondPresents;
				}
			}
		}
		return chain->Present(sync, flags);
	}

	HRESULT probeCreateSwapChain(Dxgi& dxgi, IUnknown* device, const SwapChainDesc& desc, Dxgi::SwapChainI** chain)
	{
		if (mainMsaaWindow && desc.nwh == mainMsaaWindow)
		{
			++mainMsaaCreates;
			std::printf("Main HWND CreateSwapChain requested_samples=%u injected=%d\n",
				desc.sampleDesc.Count, rejectMainMsaaChain);
			std::fflush(stdout);
			if (rejectMainMsaaChain)
			{
				return E_OUTOFMEMORY;
			}
		}

		if (failWindowCreation && desc.nwh == rejectedWindow)
		{
			failWindowCreation = false;
			return E_OUTOFMEMORY;
		}
		return dxgi.createSwapChain(device, desc, chain);
	}

	HRESULT probeResizeBuffers(Dxgi& dxgi, Dxgi::SwapChainI* chain, const SwapChainDesc& desc)
	{
		++resizeCalls;
		if (failResize)
		{
			failResize = false;
			return DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
		}
		return dxgi.resizeBuffers(chain, desc);
	}

	HRESULT probeScreenshotMap(ID3D11DeviceContext* deviceCtx, ID3D11Resource* texture, UINT subresource,
		D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
	{
		if (failScreenshotMap)
		{
			failScreenshotMap = false;
			return E_OUTOFMEMORY;
		}
		return deviceCtx->Map(texture, subresource, type, flags, mapped);
	}

	HRESULT probeReadbackMap(ID3D11DeviceContext* deviceCtx, ID3D11Resource* texture, UINT subresource,
		D3D11_MAP type, UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
	{
		++readbackMapCalls;
		if (failReadbackMap)
		{
			failReadbackMap = false;
			return E_OUTOFMEMORY;
		}
		return deviceCtx->Map(texture, subresource, type, flags, mapped);
	}

	HRESULT probeCreateVertexShader(ID3D11Device* device, const void* code, SIZE_T size,
		ID3D11ClassLinkage* linkage, ID3D11VertexShader** shader)
	{
		if (failVertexShader)
		{
			failVertexShader = false;
			return E_OUTOFMEMORY;
		}
		return device->CreateVertexShader(code, size, linkage, shader);
	}

	HRESULT probeCreateBuffer(ID3D11Device* device, const D3D11_BUFFER_DESC* desc,
		const D3D11_SUBRESOURCE_DATA* data, ID3D11Buffer** buffer)
	{
		if (failVertexBuffer && desc->Usage == D3D11_USAGE_IMMUTABLE && (desc->BindFlags & D3D11_BIND_VERTEX_BUFFER))
		{
			failVertexBuffer = false;
			return E_OUTOFMEMORY;
		}
		return device->CreateBuffer(desc, data, buffer);
	}

	HRESULT probeCreateTexture2D(ID3D11Device* device, const D3D11_TEXTURE2D_DESC* desc,
		const D3D11_SUBRESOURCE_DATA* data, ID3D11Texture2D** texture)
	{
		if (mainMsaaWindow && desc->Width == 96 && desc->Height == 96
		&&  1 < desc->SampleDesc.Count && D3D11_BIND_RENDER_TARGET == desc->BindFlags)
		{
			msaaColorSamples = desc->SampleDesc.Count;
			std::printf("Main MSAA color samples=%u injected=%d\n", msaaColorSamples, rejectMainMsaaColor);
			std::fflush(stdout);
			if (rejectMainMsaaColor)
			{
				++mainMsaaColorFailures;
				return E_OUTOFMEMORY;
			}
		}
		if (rejectMainMsaaDepth && desc->Width == 96 && desc->Height == 96
		&&  1 < desc->SampleDesc.Count && D3D11_BIND_DEPTH_STENCIL == desc->BindFlags)
		{
			++mainMsaaDepthFailures;
			std::puts("Injected main MSAA depth CreateTexture2D E_OUTOFMEMORY");
			std::fflush(stdout);
			return E_OUTOFMEMORY;
		}

		if (failReadbackCreate && 4 == desc->Width && 4 == desc->Height
		&&  D3D11_USAGE_STAGING == desc->Usage && D3D11_CPU_ACCESS_READ == desc->CPUAccessFlags)
		{
			failReadbackCreate = false;
			std::puts("Injected CreateTexture2D E_OUTOFMEMORY for 4x4 readback texture");
			std::fflush(stdout);
			return E_OUTOFMEMORY;
		}

		const bool target = desc->Width == 7 && desc->Height == 5 && desc->Usage == D3D11_USAGE_IMMUTABLE;
		if (failTexture && target)
		{
			failTexture = false;
			++textureFailures;
			std::puts("Injected CreateTexture2D E_OUTOFMEMORY for 7x5 texture");
			std::fflush(stdout);
			return E_OUTOFMEMORY;
		}
		const HRESULT hr = device->CreateTexture2D(desc, data, texture);
		if (failTextureView && target && SUCCEEDED(hr))
		{
			targetedTexture = *texture;
		}
		return hr;
	}

	HRESULT probeCreateTextureSrv(ID3D11Device* device, ID3D11Resource* texture,
		const D3D11_SHADER_RESOURCE_VIEW_DESC* desc, ID3D11ShaderResourceView** srv)
	{
		if (nullptr == texture)
		{
			++nullTextureViewCalls;
		}
		if (failTextureView && texture && texture == targetedTexture)
		{
			failTextureView = false;
			targetedTexture = nullptr;
			++textureFailures;
			std::puts("Injected CreateShaderResourceView E_OUTOFMEMORY for 7x5 texture");
			std::fflush(stdout);
			return E_OUTOFMEMORY;
		}
		return device->CreateShaderResourceView(texture, desc, srv);
	}

	void probeDraw(ID3D11DeviceContext* deviceCtx, UINT vertices, UINT startVertex)
	{
		if (vertices == 3)
		{
			++regularDraws;
		}
		deviceCtx->Draw(vertices, startVertex);
	}

	void onFault(const bgfx::OpenGLFault& fault, void*)
	{
		if (fault.action == bgfx::OpenGLFaultAction::FailScreenshot
		&&  fault.screenshot && 0 == std::strcmp(fault.screenshot, "failed-d3d11-shot"))
		{
			++screenshotFailures;
		}
		if (fault.action == bgfx::OpenGLFaultAction::FailReadback && fault.readback == expectedReadback)
		{
			++readbackFailures;
			lastReadbackFault = fault.id;
		}
		if (fault.action == bgfx::OpenGLFaultAction::RetireDevice && fault.id != 0)
		{
			++retireNotifications;
		}
	}

	bool checkPixel(const char* path, uint8_t r, uint8_t g, uint8_t b)
	{
		std::ifstream screenshot(path, std::ios::binary);
		uint8_t header[18] = {};
		screenshot.read(reinterpret_cast<char*>(header), sizeof(header));
		if (!screenshot || header[2] != 2 || header[12] != 96 || header[13] != 0
		||  header[14] != 96 || header[15] != 0 || header[16] != 32)
		{
			return false;
		}
		screenshot.seekg(18 + header[0] + (48 * 96 + 48) * 4);
		uint8_t pixel[4] = {};
		screenshot.read(reinterpret_cast<char*>(pixel), sizeof(pixel));
		std::printf("%s center=%u,%u,%u\n", path, pixel[2], pixel[1], pixel[0]);
		return bool(screenshot) && pixel[2] == r && pixel[1] == g && pixel[0] == b;
	}
} }

int main(int argc, char** argv)
{
	using namespace bgfx::d3d11;
	const bool queryTest = argc > 1 && 0 == std::strcmp(argv[1], "query");
	const bool occlusionTest = argc > 1 && 0 == std::strcmp(argv[1], "occlusion");
	const bool deviceLost = argc > 1 && 0 == std::strcmp(argv[1], "loss");
	const bool createTest = argc > 1 && 0 == std::strcmp(argv[1], "create");
	const bool resizeTest = argc > 1 && 0 == std::strcmp(argv[1], "resize");
	const bool mainMsaaControl = argc > 1 && 0 == std::strcmp(argv[1], "main-msaa-control");
	const bool mainMsaaChainTest = argc > 1 && 0 == std::strcmp(argv[1], "main-msaa-chain");
	const bool mainMsaaColorTest = argc > 1 && 0 == std::strcmp(argv[1], "main-msaa-color");
	const bool mainMsaaDepthTest = argc > 1 && 0 == std::strcmp(argv[1], "main-msaa-depth");
	const bool screenshotTest = argc > 1 && 0 == std::strcmp(argv[1], "screenshot");
	const bool readbackTest = argc > 1 && 0 == std::strcmp(argv[1], "readback");
	const bool readbackCreateTest = argc > 1 && 0 == std::strcmp(argv[1], "readback-create");
	const bool shaderTest = argc > 1 && 0 == std::strcmp(argv[1], "shader");
	const bool bufferTest = argc > 1 && 0 == std::strcmp(argv[1], "buffer");
	const bool textureTest = argc > 1 && 0 == std::strcmp(argv[1], "texture");
	const bool textureViewTest = argc > 1 && 0 == std::strcmp(argv[1], "texture-view");
	const bool textureControl = argc > 1 && 0 == std::strcmp(argv[1], "texture-control");
	int heartbeat = 0;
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
	const HWND mainWindow = reinterpret_cast<HWND>(windows[0].winId());
	const HWND windowA = reinterpret_cast<HWND>(windows[1].winId());
	const HWND windowB = reinterpret_cast<HWND>(windows[2].winId());
#else
	WNDCLASSW cls{};
	cls.lpfnWndProc = DefWindowProcW;
	cls.hInstance = GetModuleHandleW(nullptr);
	cls.lpszClassName = L"MxRenderD3D11Recovery";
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
#endif
	if (!mainWindow || !windowA || !windowB)
	{
		return 2;
	}

	bgfx::renderFrame();
	bgfx::setOpenGLFaultCallback(onFault);
	bgfx::Init init;
	init.type = bgfx::RendererType::Direct3D11;
	init.fallback = false;
	init.platformData.nwh = mainWindow;
	init.resolution.width = 96;
	init.resolution.height = 96;
	init.resolution.reset = BGFX_RESET_FLIP_AFTER_RENDER;
	if (!bgfx::init(init))
	{
		return 3;
	}

	rejectedWindow = windowA;
	failWindowCreation = createTest;
	auto handleA = bgfx::createFrameBuffer(windowA, 96, 96);
	const auto handleB = bgfx::createFrameBuffer(windowB, 96, 96);
	if (!bgfx::isValid(handleA) || !bgfx::isValid(handleB))
	{
		return 4;
	}
	bgfx::setViewFrameBuffer(0, handleA);
	bgfx::setViewFrameBuffer(1, handleB);
	bgfx::setViewRect(0, 0, 0, 96, 96);
	bgfx::setViewRect(1, 0, 0, 96, 96);
	bgfx::setViewClear(0, BGFX_CLEAR_COLOR, 0x30c040ff);
	bgfx::setViewClear(1, BGFX_CLEAR_COLOR, 0xe04010ff);
	auto render = [] {
		bgfx::touch(0);
		bgfx::touch(1);
		bgfx::frame();
#if defined(MXR_PROBE_QT)
		QCoreApplication::processEvents();
#endif
	};

	if (createTest)
	{
		probePresentation = true;
		render();
		render();
		if (failWindowCreation || !firstChain || secondChain)
		{
			return 6;
		}
		bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
		bgfx::destroy(handleA);
		bgfx::frame();
		handleA = bgfx::createFrameBuffer(windowA, 96, 96);
		bgfx::setViewFrameBuffer(0, handleA);
	}

	probePresentation = true;
	render();
	render();
	if (!firstChain || !secondChain || firstChain == secondChain)
	{
		return 5;
	}

	int maxReads = 0;
	bool independentB = false;
	bool recoveredA = false;
	bool retired = false;
	if (queryTest)
	{
		const int beforeB = secondPresents;
		holdQueries = true;
		for (uint32_t ii = 0; ii < BGFX_CONFIG_MAX_VIEWS*4 + 8; ++ii)
		{
			reads = 0;
			render();
			maxReads = maxReads < reads ? reads : maxReads;
			if (reads >= 5000)
			{
				break;
			}
		}
		holdQueries = false;
		independentB = secondPresents > beforeB;
		for (int ii = 0; ii < 8; ++ii)
		{
			render();
		}
		recoveredA = bgfx::getStats()->cpuTimeEnd > bgfx::getStats()->cpuTimeBegin;
	}
	else if (resizeTest)
	{
		const int beforeB = secondPresents;
		failResize = true;
#if defined(MXR_PROBE_QT)
		windows[0].resize(80, 80);
#else
		MoveWindow(mainWindow, 0, 0, 80, 80, FALSE);
#endif
		bgfx::reset(80, 80, BGFX_RESET_FLIP_AFTER_RENDER);
		bgfx::setViewFrameBuffer(0, handleA);
		bgfx::setViewFrameBuffer(1, handleB);
		render();
		render();
		independentB = secondPresents >= beforeB + 2;
		recoveredA = !failResize && resizeCalls == 2;
	}
	else if (mainMsaaControl || mainMsaaChainTest || mainMsaaColorTest || mainMsaaDepthTest)
	{
		const int beforeB = secondPresents;
		mainMsaaWindow = mainWindow;
		bgfx::setViewRect(2, 0, 0, 96, 96);
		bgfx::setViewClear(2, BGFX_CLEAR_COLOR | BGFX_CLEAR_DEPTH, 0x2070d0ff);
		bgfx::touch(2);
		render();
		const int beforeMain = mainMsaaPresents;
		rejectMainMsaaChain = mainMsaaChainTest;
		rejectMainMsaaColor = mainMsaaColorTest;
		rejectMainMsaaDepth = mainMsaaDepthTest;
		bgfx::reset(96, 96, BGFX_RESET_FLIP_AFTER_RENDER | BGFX_RESET_MSAA_X4);
		bgfx::setViewFrameBuffer(0, handleA);
		bgfx::setViewFrameBuffer(1, handleB);
		bgfx::requestScreenShot(BGFX_INVALID_HANDLE, "main-msaa-during");
		bgfx::touch(2);
		render();
		bgfx::touch(2);
		render();
		rejectMainMsaaColor = false;
		rejectMainMsaaDepth = false;
		bgfx::touch(2);
		render();
		bgfx::requestScreenShot(BGFX_INVALID_HANDLE, "main-msaa-activated");
		bgfx::requestScreenShot(handleB, "main-msaa-independent-b");
		bgfx::touch(2);
		render();
		bgfx::reset(96, 96, BGFX_RESET_FLIP_AFTER_RENDER);
		bgfx::setViewFrameBuffer(0, handleA);
		bgfx::setViewFrameBuffer(1, handleB);
		bgfx::requestScreenShot(BGFX_INVALID_HANDLE, "main-msaa-switch-back");
		bgfx::touch(2);
		render();
		independentB = secondPresents >= beforeB + 6 && checkPixel("main-msaa-independent-b.tga", 224, 64, 16);
		recoveredA = beforeMain > 0 && mainMsaaPresents >= beforeMain + 5 && 1 < msaaColorSamples
			&& (!mainMsaaChainTest || mainMsaaCreates == 0)
			&& (!mainMsaaColorTest || mainMsaaColorFailures == 2)
			&& (!mainMsaaDepthTest || mainMsaaDepthFailures == 2)
			&& checkPixel("main-msaa-during.tga", 32, 112, 208)
			&& checkPixel("main-msaa-activated.tga", 32, 112, 208)
			&& checkPixel("main-msaa-switch-back.tga", 32, 112, 208);
		std::printf("Main MSAA window=%p swapchain_creates=%d presents=%d color_samples=%u color_failures=%d depth_failures=%d\n",
			mainMsaaWindow, mainMsaaCreates, mainMsaaPresents, msaaColorSamples, mainMsaaColorFailures, mainMsaaDepthFailures);
	}
	else if (screenshotTest)
	{
		const int beforeB = secondPresents;
		failScreenshotMap = true;
		bgfx::requestScreenShot(handleA, "failed-d3d11-shot");
		render();
		bgfx::requestScreenShot(handleA, "recovered-d3d11-shot");
		render();
		independentB = secondPresents >= beforeB + 2;
		recoveredA = !failScreenshotMap && screenshotFailures == 1;
	}
	else if (readbackTest)
	{
		uint8_t pixels[4 * 4 * 4];
		std::memset(pixels, 0xc5, sizeof(pixels));
		expectedReadback = pixels;
		const auto texture = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_READ_BACK);
		const int beforeB = secondPresents;
		failReadbackMap = true;
		bgfx::readTexture(texture, pixels);
		render();
		bool untouched = true;
		for (const uint8_t value : pixels)
		{
			untouched &= value == 0xc5;
		}
		bgfx::readTexture(texture, pixels);
		render();
		bgfx::destroy(texture);
		independentB = secondPresents >= beforeB + 2;
		recoveredA = !failReadbackMap && readbackFailures == 1 && untouched;
	}
	else if (readbackCreateTest)
	{
		uint8_t pixels[4 * 4 * 4];
		std::memset(pixels, 0xc5, sizeof(pixels));
		expectedReadback = pixels;
		const int beforeB = secondPresents;
		const auto valid = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_READ_BACK);
		failReadbackMap = true;
		bgfx::readTexture(valid, pixels);
		render();
		const uint32_t initialFault = lastReadbackFault;
		const bool initialFailed = initialFault != 0 && readbackFailures == 1 && readbackMapCalls == 1;
		bgfx::destroy(valid);
		render();

		failReadbackCreate = true;
		const auto rejected = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_READ_BACK);
		bgfx::readTexture(rejected, pixels);
		render();
		const uint32_t rejectedFault = lastReadbackFault;
		bool untouched = true;
		for (uint8_t pixel : pixels)
		{
			untouched &= pixel == 0xc5;
		}
		const bool rejectedLocally = !failReadbackCreate && untouched && readbackFailures == 2 && readbackMapCalls == 1;
		bgfx::destroy(rejected);
		render();

		const auto rebuilt = bgfx::createTexture2D(4, 4, false, 1, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_READ_BACK);
		bgfx::readTexture(rebuilt, pixels);
		render();
		bgfx::destroy(rebuilt);
		independentB = secondPresents >= beforeB + 5;
		recoveredA = initialFailed && rejectedLocally && rejectedFault == initialFault + 1
			&& rebuilt.idx == rejected.idx && readbackFailures == 2 && readbackMapCalls == 2;
		std::printf("D3D11 initial_map_fault=%u rejected_readback_fault=%u readback_maps=%d untouched=%d slot_reused=%d\n",
			initialFault, rejectedFault, readbackMapCalls, untouched, rebuilt.idx == rejected.idx);
	}
	else if (textureTest || textureViewTest || textureControl)
	{
		const auto vs = bgfx::createShader(bgfx::makeRef(vs_drawstress_tex_dxbc, sizeof(vs_drawstress_tex_dxbc)));
		const auto fs = bgfx::createShader(bgfx::makeRef(fs_drawstress_tex_dxbc, sizeof(fs_drawstress_tex_dxbc)));
		const auto program = bgfx::createProgram(vs, fs, true);
		const auto sampler = bgfx::createUniform("s_texColor", bgfx::UniformType::Sampler);
		struct Vertex { float x, y, z; uint32_t color; float u, v; };
		const Vertex vertices[] = { { -1.0f, -1.0f, 0.0f, UINT32_MAX, 0.0f, 0.0f },
			{ 3.0f, -1.0f, 0.0f, UINT32_MAX, 1.0f, 0.0f }, { -1.0f, 3.0f, 0.0f, UINT32_MAX, 0.0f, 1.0f } };
		bgfx::VertexLayout layout;
		layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
			.add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
			.add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float).end();
		const auto buffer = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
		auto createTexture = [](uint16_t width, uint32_t rgba) {
			uint32_t pixels[7 * 5];
			for (uint32_t& pixel : pixels)
			{
				pixel = rgba;
			}
			return bgfx::createTexture2D(width, 5, false, 1, bgfx::TextureFormat::RGBA8, 0,
				bgfx::copy(pixels, width * 5 * sizeof(uint32_t)));
		};
		auto submit = [&](bgfx::ViewId view, bgfx::TextureHandle texture) {
			bgfx::setVertexBuffer(0, buffer);
			bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
			bgfx::setTexture(0, sampler, texture);
			bgfx::submit(view, program);
		};
		failTexture = textureTest;
		failTextureView = textureViewTest;
		const auto textureA = createTexture(7, 0xff3030ec);
		const auto textureB = createTexture(6, 0xffe0b020);
		const int beforeB = secondPresents;
		submit(0, textureA);
		submit(1, textureB);
		bgfx::requestScreenShot(handleA, "d3d11-texture-first-a");
		bgfx::requestScreenShot(handleB, "d3d11-texture-first-b");
		render();
		const bool discardedA = textureControl
			? regularDraws == 2 && checkPixel("d3d11-texture-first-a.tga", 236, 48, 48)
			: regularDraws == 1 && textureFailures == 1 && checkPixel("d3d11-texture-first-a.tga", 48, 192, 64);
		independentB = secondPresents > beforeB && checkPixel("d3d11-texture-first-b.tga", 32, 176, 224);
		const int beforeRecoveryDraws = regularDraws;
		bgfx::destroy(textureA);
		render();
		const auto replacement = createTexture(7, 0xff30ec30);
		submit(0, replacement);
		submit(1, textureB);
		bgfx::requestScreenShot(handleA, "d3d11-texture-recovered-a");
		render();
		recoveredA = discardedA && !failTexture && !failTextureView && nullTextureViewCalls == 0
			&& textureA.idx == replacement.idx && regularDraws == beforeRecoveryDraws + 2
			&& checkPixel("d3d11-texture-recovered-a.tga", 48, 236, 48);
		std::printf("D3D11 texture_failures=%d invalid_views=%d slot_reused=%d\n",
			textureFailures, nullTextureViewCalls, textureA.idx == replacement.idx);
		bgfx::destroy(replacement);
		bgfx::destroy(textureB);
		bgfx::destroy(buffer);
		bgfx::destroy(sampler);
		bgfx::destroy(program);
	}
	else if (shaderTest || bufferTest || occlusionTest)
	{
		auto createProgram = [](bool useDrawstress) {
			const auto vs = bgfx::createShader(useDrawstress
				? bgfx::makeRef(vs_drawstress_dxbc, sizeof(vs_drawstress_dxbc))
				: bgfx::makeRef(vs_clear_dxbc, sizeof(vs_clear_dxbc)));
			const auto fs = bgfx::createShader(useDrawstress
				? bgfx::makeRef(fs_drawstress_dxbc, sizeof(fs_drawstress_dxbc))
				: bgfx::makeRef(fs_clear0_dxbc, sizeof(fs_clear0_dxbc)));
			return bgfx::createProgram(vs, fs, true);
		};
		failVertexShader = shaderTest;
		const auto programA = createProgram(true);
		const auto programB = createProgram(false);
		struct Vertex { float x, y, z; uint32_t color; };
		const Vertex vertices[] = { { -0.5f, -0.5f, 0.0f, 0xffff0000 }, { 0.5f, -0.5f, 0.0f, 0xffff0000 },
			{ 0.0f, 0.5f, 0.0f, 0xffff0000 } };
		bgfx::VertexLayout layout;
		layout.begin().add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
			.add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true).end();
		failVertexBuffer = bufferTest;
		const auto bufferA = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
		const auto bufferB = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
		auto submit = [](bgfx::ViewId view, bgfx::ProgramHandle program, bgfx::VertexBufferHandle vertices) {
			bgfx::setVertexBuffer(0, vertices);
			bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
			bgfx::submit(view, program);
		};
		const int beforeB = secondPresents;
		bool discardedA = false;
		if (occlusionTest)
		{
			const auto query = bgfx::createOcclusionQuery();
			holdOcclusion = true;
			for (uint32_t ii = 0; ii < BGFX_CONFIG_MAX_OCCLUSION_QUERIES + 8; ++ii)
			{
				bgfx::setVertexBuffer(0, bufferA);
				bgfx::setState(BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A);
				bgfx::submit(0, programA, query);
				bgfx::setCondition(query, 0 != (ii % 2));
				submit(1, programB, bufferB);
				reads = 0;
				render();
				maxReads = maxReads < reads ? reads : maxReads;
				if (reads >= 5000)
				{
					break;
				}
			}
			holdOcclusion = false;
			discardedA = forcedNotReady > 0 && maxReads < 5000
				&& regularDraws == 2 * (BGFX_CONFIG_MAX_OCCLUSION_QUERIES + 8)
				&& bgfx::getResult(query) == bgfx::OcclusionQueryResult::NoResult;
			bgfx::destroy(query);
		}
		else
		{
			submit(0, programA, bufferA);
			submit(1, programB, bufferB);
			render();
			discardedA = regularDraws == 1 && !failVertexShader && !failVertexBuffer;
		}
		const int beforeRecoveryDraws = regularDraws;
		bgfx::destroy(programA);
		bgfx::destroy(bufferA);
		bgfx::frame();
		const auto replacementProgram = createProgram(true);
		const auto replacementBuffer = bgfx::createVertexBuffer(bgfx::copy(vertices, sizeof(vertices)), layout);
		submit(0, replacementProgram, replacementBuffer);
		submit(1, programB, bufferB);
		render();
		bgfx::destroy(replacementBuffer);
		bgfx::destroy(replacementProgram);
		bgfx::destroy(bufferB);
		bgfx::destroy(programB);
		independentB = secondPresents >= beforeB + 2;
		recoveredA = discardedA && regularDraws == beforeRecoveryDraws + 2;
	}
	else if (createTest)
	{
		independentB = firstPresents > 2;
		recoveredA = secondPresents > 0;
	}
	else
	{
		const int beforeB = secondPresents;
		nextPresent = deviceLost ? DXGI_ERROR_DEVICE_RESET : DXGI_ERROR_NOT_CURRENTLY_AVAILABLE;
		render();
		independentB = secondPresents > beforeB;
		const int beforeA = firstPresents;
		render();
		recoveredA = firstPresents > beforeA;
		retired = bgfx::getRendererType() == bgfx::RendererType::Noop;
	}

	bgfx::setViewFrameBuffer(0, BGFX_INVALID_HANDLE);
	bgfx::setViewFrameBuffer(1, BGFX_INVALID_HANDLE);
	bgfx::destroy(handleB);
	bgfx::destroy(handleA);
	bgfx::frame();
	bgfx::shutdown();
	bgfx::setOpenGLFaultCallback(nullptr);
#if !defined(MXR_PROBE_QT)
	DestroyWindow(windowB);
	DestroyWindow(windowA);
	DestroyWindow(mainWindow);
#endif

	std::printf("D3D11 max_get_data_calls=%d forced_not_ready=%d independent_b=%d recovered_a=%d retired=%d resize_calls=%d screenshot_failures=%d\n",
		maxReads, forcedNotReady, independentB, recoveredA, retired, resizeCalls, screenshotFailures);
	std::printf("D3D11 regular_draws=%d readback_failures=%d retire_notifications=%d qt_heartbeat=%d\n",
		regularDraws, readbackFailures, retireNotifications, heartbeat);
#if defined(MXR_PROBE_QT)
	if (heartbeat < 3)
	{
		return 13;
	}
#endif
	if (queryTest)
	{
		return forcedNotReady > 0 && maxReads < 5000 && independentB && recoveredA ? 0 : 10;
	}
	return deviceLost ? (retired && retireNotifications == 1 ? 0 : 11)
		: (independentB && recoveredA && !retired ? 0 : 12);
}
