#include "depch.h"
#include "DirectX11SwapChain.h"

#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include "DirectX11GraphicsContext.h"
#include "DingoEngine/Graphics/GraphicsContext.h"
#include "DingoEngine/Graphics/NVRHI/NvrhiGraphicsContext.h"
#include "DingoEngine/Graphics/NVRHI/NvrhiSwapChainFramebuffer.h"

#include <dxgidebug.h>

namespace Dingo
{

	namespace Utils
	{

		// Debug-layer diagnostics for ResizeBuffers failures: the DXGI info queue names the
		// object still holding a back-buffer reference. No-ops outside Debug (no debug layer).
		static void DumpDebugLayerMessages()
		{
			using PFN_DXGIGetDebugInterface = HRESULT(WINAPI*)(REFIID, void**);
			HMODULE dxgidebug = LoadLibraryA("dxgidebug.dll");
			if (!dxgidebug)
				return;

			auto getDebugInterface = (PFN_DXGIGetDebugInterface)GetProcAddress(dxgidebug, "DXGIGetDebugInterface");
			IDXGIInfoQueue* infoQueue = nullptr;
			if (getDebugInterface && SUCCEEDED(getDebugInterface(IID_PPV_ARGS(&infoQueue))))
			{
				const UINT64 count = infoQueue->GetNumStoredMessages(DXGI_DEBUG_ALL);
				for (UINT64 i = 0; i < count; i++)
				{
					SIZE_T length = 0;
					infoQueue->GetMessage(DXGI_DEBUG_ALL, i, nullptr, &length);
					std::vector<char> buffer(length);
					auto* message = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(buffer.data());
					if (SUCCEEDED(infoQueue->GetMessage(DXGI_DEBUG_ALL, i, message, &length)))
					{
						// DescriptionByteLength counts the trailing NUL.
						const size_t descLength = message->DescriptionByteLength > 0 ? message->DescriptionByteLength - 1 : 0;
						DE_CORE_ERROR("[DebugLayer] {}", std::string_view(message->pDescription, descLength));
					}
				}
				infoQueue->Release();
			}

			FreeLibrary(dxgidebug);
		}

	}

	DirectX11SwapChain::DirectX11SwapChain(const Internal::SwapChainParams& params)
		: Internal::SwapChain(params)
	{}

	DirectX11SwapChain::~DirectX11SwapChain()
	{}

	void DirectX11SwapChain::Initialize()
	{
		CreateSwapChainAndBuffer();
		CreateFramebuffer();
		UpdateHdrMetadata();
	}

	void DirectX11SwapChain::Destroy()
	{
		DestroyBufferAndFramebuffer();

		// As in Resize: the swap chain is only freed once nothing references its back buffer.
		if (m_SwapChain)
		{
			auto& ctx = GraphicsContext::Get().As<DirectX11GraphicsContext>();
			ctx.GetDeviceHandle()->waitForIdle();
			ctx.GetD3D11DeviceContext()->ClearState();
			ctx.GetDeviceHandle()->runGarbageCollection();
		}
		if (m_SwapChain4) { m_SwapChain4->Release(); m_SwapChain4 = nullptr; }
		if (m_SwapChain) { m_SwapChain->Release(); m_SwapChain = nullptr; }
	}

	void DirectX11SwapChain::Resize(int32_t width, int32_t height)
	{
		if (width == 0 || height == 0)
		{
			DE_CORE_WARN("Swap chain resize called with zero dimensions, ignoring.");
			return;
		}

		m_Params.Width = width;
		m_Params.Height = height;
		RecreateBuffers();
	}

	void DirectX11SwapChain::RecreateBuffers()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX11GraphicsContext>();

		DestroyBufferAndFramebuffer();

		// ResizeBuffers fails with DXGI_ERROR_INVALID_CALL while ANY reference to a back
		// buffer is still alive. Dropping our handles above is not enough: NVRHI keeps
		// deferred references for in-flight work, and the immediate context may still have
		// the back buffer bound as a render target. Idle the device, clear bound state and
		// collect the deferred references before resizing.
		ctx.GetDeviceHandle()->waitForIdle();
		ctx.GetD3D11DeviceContext()->ClearState();
		ctx.GetDeviceHandle()->runGarbageCollection();

		ResizeBuffersForOutput(GetWantedOutput());

		m_ResizeGeneration++;
		AcquireBackBuffer();
		CreateFramebuffer();
		UpdateHdrMetadata();
	}

	void DirectX11SwapChain::ResizeBuffersForOutput(Internal::HdrOutputFormat wanted)
	{
		const int32_t width = m_Params.Width;
		const int32_t height = m_Params.Height;
		m_BuiltForOutput = wanted;
		m_BuiltForDisplay = m_Params.HdrDisplay;

		for (const Internal::HdrOutputFormat candidate : Internal::GetDxgiOutputCandidates(wanted))
		{
			const bool sdr = candidate == Internal::HdrOutputFormat::Sdr;
			const Internal::DxgiOutput output = Internal::GetDxgiOutput(candidate);
			HRESULT hr = m_SwapChain->ResizeBuffers(2, (UINT)width, (UINT)height, output.Format, 0);
			if (FAILED(hr))
			{
				DE_CORE_ERROR("ResizeBuffers({}x{}, format {}) failed, hr=0x{:08X}", width, height, (uint32_t)output.Format, (uint32_t)hr);
				Utils::DumpDebugLayerMessages();
				if (!sdr)
					continue;
				DE_CORE_ASSERT(false, "Failed to resize D3D11 swap chain buffers.");
			}
			else if (!sdr && !Internal::CanPresentColorSpace(m_SwapChain4, output.ColorSpace))
			{
				continue;
			}

			// An SDR-only chain never sets a colour space; one that has left SDR sets it after every resize.
			if (SUCCEEDED(hr) && m_SwapChain4 && (!sdr || output.ColorSpace != m_ColorSpace))
			{
				hr = m_SwapChain4->SetColorSpace1(output.ColorSpace);
				if (FAILED(hr))
				{
					DE_CORE_ERROR("SetColorSpace1({}) failed, hr=0x{:08X}", (uint32_t)output.ColorSpace, (uint32_t)hr);
					if (!sdr)
						continue;
				}
				else
				{
					m_ColorSpace = output.ColorSpace;
				}
			}

			if (!sdr && candidate != m_Output)
				m_HdrMetadataKey.reset();
			m_Output = candidate;
			return;
		}
	}

	Internal::HdrOutputFormat DirectX11SwapChain::GetWantedOutput() const
	{
		return Internal::ChooseDxgiOutput(m_Params.HdrOutput, m_Params.HdrDisplay, m_SwapChain4 != nullptr);
	}

	void DirectX11SwapChain::SetHdrRequest(const HdrOutputSettings& request, const Internal::DisplayHdrInfo& display)
	{
		SetHdrRequestFlag(request, display);
		if (!m_SwapChain)
			return;

		const Internal::HdrOutputFormat wanted = GetWantedOutput();
		if (wanted != m_BuiltForOutput || (wanted != m_Output && !Internal::SameDisplay(display, m_BuiltForDisplay)))
		{
			RecreateBuffers();
			return;
		}
		UpdateHdrMetadata();
	}

	void DirectX11SwapChain::UpdateHdrMetadata()
	{
		Internal::UpdateDxgiHdrMetadata(m_SwapChain4, m_Output, GetHdrNits(), m_Params.HdrDisplay, m_HdrMetadataKey);
	}

	void DirectX11SwapChain::AcquireNextImage()
	{
		// D3D11 flip-model swap chains expose buffer 0 as the current back buffer always
	}

	void DirectX11SwapChain::Present()
	{
		UINT syncInterval = m_Params.VSync ? 1 : 0;
		HRESULT hr = m_SwapChain->Present(syncInterval, 0);
		DE_CORE_ASSERT(SUCCEEDED(hr), "D3D11 swap chain Present failed.");
	}

	void DirectX11SwapChain::CreateSwapChainAndBuffer()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX11GraphicsContext>();

		HWND hwnd = glfwGetWin32Window(m_Params.NativeWindowHandle);
		DE_CORE_ASSERT(hwnd, "Failed to get Win32 window handle from GLFW.");

		DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
		swapChainDesc.Width = (UINT)m_Params.Width;
		swapChainDesc.Height = (UINT)m_Params.Height;
		swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		swapChainDesc.SampleDesc.Count = 1;
		swapChainDesc.SampleDesc.Quality = 0;
		swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		swapChainDesc.BufferCount = 2;
		swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		swapChainDesc.Flags = 0;

		HRESULT hr = ctx.GetDXGIFactory()->CreateSwapChainForHwnd(
			ctx.GetD3D11Device(), hwnd,
			&swapChainDesc, nullptr, nullptr, &m_SwapChain
		);
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to create DXGI swap chain for D3D11.");

		// Disable DXGI's own Alt+Enter exclusive fullscreen; the engine offers borderless
		// fullscreen through Window::SetFullscreen instead, uniformly across back-ends.
		ctx.GetDXGIFactory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

		if (FAILED(m_SwapChain->QueryInterface(IID_PPV_ARGS(&m_SwapChain4))))
			m_SwapChain4 = nullptr;

		const Internal::HdrOutputFormat wanted = GetWantedOutput();
		if (wanted != Internal::HdrOutputFormat::Sdr)
			ResizeBuffersForOutput(wanted);

		AcquireBackBuffer();
	}

	void DirectX11SwapChain::AcquireBackBuffer()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX11GraphicsContext>();

		HRESULT hr = m_SwapChain->GetBuffer(0, IID_PPV_ARGS(&m_BackBuffer));
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to get D3D11 swap chain back buffer.");

		nvrhi::TextureDesc textureDesc;
		textureDesc.width = m_Params.Width;
		textureDesc.height = m_Params.Height;
		textureDesc.format = Internal::GetDxgiOutput(m_Output).RhiFormat;
		textureDesc.initialState = nvrhi::ResourceStates::Present;
		textureDesc.keepInitialState = true;
		textureDesc.isRenderTarget = true;
		textureDesc.debugName = "Swap chain image";

		m_BackBufferHandle = ctx.GetDeviceHandle()->createHandleForNativeTexture(
			nvrhi::ObjectTypes::D3D11_Resource,
			nvrhi::Object(static_cast<ID3D11Resource*>(m_BackBuffer)),
			textureDesc
		);
	}

	void DirectX11SwapChain::CreateFramebuffer()
	{
		FramebufferParams framebufferParams = FramebufferParams()
			.SetWidth(m_Params.Width)
			.SetHeight(m_Params.Height)
			.SetEnableDepth(true); // match the Vulkan swap chain so 3D passes have depth

		m_SwapChainFramebuffers.resize(1);
		m_SwapChainFramebuffers[0] = NvrhiSwapChainFramebuffer::Create(m_BackBufferHandle, framebufferParams);
	}

	void DirectX11SwapChain::DestroyBufferAndFramebuffer()
	{
		if (!m_SwapChainFramebuffers.empty())
		{
			if (m_SwapChainFramebuffers[0])
			{
				m_SwapChainFramebuffers[0]->Destroy();
				delete m_SwapChainFramebuffers[0];
			}
			m_SwapChainFramebuffers.clear();
		}

		m_BackBufferHandle = nullptr;
		if (m_BackBuffer) { m_BackBuffer->Release(); m_BackBuffer = nullptr; }
	}

}
