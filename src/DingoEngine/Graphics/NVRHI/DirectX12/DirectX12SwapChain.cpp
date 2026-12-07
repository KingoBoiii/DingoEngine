#include "depch.h"
#include "DirectX12SwapChain.h"

#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>

#include "DirectX12GraphicsContext.h"
#include "DingoEngine/Graphics/GraphicsContext.h"
#include "DingoEngine/Graphics/NVRHI/NvrhiGraphicsContext.h"
#include "DingoEngine/Graphics/NVRHI/NvrhiSwapChainFramebuffer.h"

namespace Dingo
{

	DirectX12SwapChain::DirectX12SwapChain(const Internal::SwapChainParams& params)
		: Internal::SwapChain(params)
	{}

	DirectX12SwapChain::~DirectX12SwapChain()
	{}

	void DirectX12SwapChain::Initialize()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX12GraphicsContext>();

		// Fence for per-frame CPU/GPU synchronization
		HRESULT hr = ctx.GetD3D12Device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_Fence));
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to create D3D12 fence.");

		m_FenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		DE_CORE_ASSERT(m_FenceEvent, "Failed to create fence event.");

		m_FenceValues.fill(0);
		m_NextFenceValue = 1;

		CreateSwapChainAndBuffers();
		CreateFramebuffers();
		UpdateHdrMetadata();
	}

	void DirectX12SwapChain::Destroy()
	{
		if (m_Fence)
		{
			// Wait for all in-flight frames to complete
			uint64_t maxPending = *std::max_element(m_FenceValues.begin(), m_FenceValues.end());
			if (m_Fence->GetCompletedValue() < maxPending)
			{
				m_Fence->SetEventOnCompletion(maxPending, m_FenceEvent);
				WaitForSingleObject(m_FenceEvent, INFINITE);
			}

			// As in Resize: work NVRHI submitted after the last present may still draw into a back buffer.
			auto& ctx = GraphicsContext::Get().As<DirectX12GraphicsContext>();
			ctx.GetDeviceHandle()->waitForIdle();
			ctx.GetDeviceHandle()->runGarbageCollection();
		}

		DestroyBuffersAndFramebuffers();

		if (m_FenceEvent) { CloseHandle(m_FenceEvent); m_FenceEvent = nullptr; }
		if (m_Fence) { m_Fence->Release(); m_Fence = nullptr; }
		if (m_SwapChain4) { m_SwapChain4->Release(); m_SwapChain4 = nullptr; }
		if (m_SwapChain) { m_SwapChain->Release(); m_SwapChain = nullptr; }
	}

	void DirectX12SwapChain::Resize(int32_t width, int32_t height)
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

	void DirectX12SwapChain::RecreateBuffers()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX12GraphicsContext>();

		// Wait for all in-flight frames before resizing
		uint64_t maxPending = *std::max_element(m_FenceValues.begin(), m_FenceValues.end());
		if (m_Fence->GetCompletedValue() < maxPending)
		{
			m_Fence->SetEventOnCompletion(maxPending, m_FenceEvent);
			WaitForSingleObject(m_FenceEvent, INFINITE);
		}

		DestroyBuffersAndFramebuffers();

		// The present-fence wait above only covers OUR submissions; NVRHI still holds
		// deferred references to the back buffers for command lists it tracked. ResizeBuffers
		// fails while any such reference is alive, so idle NVRHI's queues and collect them.
		ctx.GetDeviceHandle()->waitForIdle();
		ctx.GetDeviceHandle()->runGarbageCollection();

		ResizeBuffersForOutput(GetWantedOutput());

		m_CurrentBackBufferIndex = m_SwapChain->GetCurrentBackBufferIndex();
		m_FenceValues.fill(0);

		m_ResizeGeneration++;
		AcquireBackBuffers();
		CreateFramebuffers();
		UpdateHdrMetadata();
	}

	void DirectX12SwapChain::ResizeBuffersForOutput(Internal::HdrOutputFormat wanted)
	{
		const int32_t width = m_Params.Width;
		const int32_t height = m_Params.Height;
		m_BuiltForOutput = wanted;
		m_BuiltForDisplay = m_Params.HdrDisplay;

		for (const Internal::HdrOutputFormat candidate : Internal::GetDxgiOutputCandidates(wanted))
		{
			const bool sdr = candidate == Internal::HdrOutputFormat::Sdr;
			const Internal::DxgiOutput output = Internal::GetDxgiOutput(candidate);
			HRESULT hr = m_SwapChain->ResizeBuffers(k_BufferCount, (UINT)width, (UINT)height, output.Format, 0);
			if (FAILED(hr))
			{
				DE_CORE_ERROR("ResizeBuffers({}x{}, format {}) failed, hr=0x{:08X}", width, height, (uint32_t)output.Format, (uint32_t)hr);
				if (!sdr)
					continue;
				DE_CORE_ASSERT(false, "Failed to resize D3D12 swap chain buffers.");
			}
			else if (!sdr && !Internal::CanPresentColorSpace(m_SwapChain, output.ColorSpace))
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

	Internal::HdrOutputFormat DirectX12SwapChain::GetWantedOutput() const
	{
		return Internal::ChooseDxgiOutput(m_Params.HdrOutput, m_Params.HdrDisplay, m_SwapChain4 != nullptr);
	}

	void DirectX12SwapChain::SetHdrRequest(const HdrOutputSettings& request, const Internal::DisplayHdrInfo& display)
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

	void DirectX12SwapChain::UpdateHdrMetadata()
	{
		Internal::UpdateDxgiHdrMetadata(m_SwapChain4, m_Output, GetHdrNits(), m_Params.HdrDisplay, m_HdrMetadataKey);
	}

	void DirectX12SwapChain::AcquireNextImage()
	{
		m_CurrentBackBufferIndex = m_SwapChain->GetCurrentBackBufferIndex();

		uint64_t pendingValue = m_FenceValues[m_CurrentBackBufferIndex];
		if (pendingValue != 0 && m_Fence->GetCompletedValue() < pendingValue)
		{
			m_Fence->SetEventOnCompletion(pendingValue, m_FenceEvent);
			WaitForSingleObject(m_FenceEvent, INFINITE);
		}
	}

	void DirectX12SwapChain::Present()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX12GraphicsContext>();

		UINT syncInterval = m_Params.VSync ? 1 : 0;
		HRESULT hr = m_SwapChain->Present(syncInterval, 0);
		DE_CORE_ASSERT(SUCCEEDED(hr), "D3D12 swap chain Present failed.");

		// Signal fence for the buffer we just presented
		uint64_t fenceValue = m_NextFenceValue++;
		ctx.GetGraphicsQueue()->Signal(m_Fence, fenceValue);
		m_FenceValues[m_CurrentBackBufferIndex] = fenceValue;
	}

	void DirectX12SwapChain::CreateSwapChainAndBuffers()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX12GraphicsContext>();

		HWND hwnd = glfwGetWin32Window(m_Params.NativeWindowHandle);
		DE_CORE_ASSERT(hwnd, "Failed to get Win32 window handle from GLFW.");

		DXGI_SWAP_CHAIN_DESC1 swapChainDesc = {};
		swapChainDesc.Width = (UINT)m_Params.Width;
		swapChainDesc.Height = (UINT)m_Params.Height;
		swapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		swapChainDesc.SampleDesc.Count = 1;
		swapChainDesc.SampleDesc.Quality = 0;
		swapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
		swapChainDesc.BufferCount = k_BufferCount;
		swapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
		swapChainDesc.Flags = 0;

		IDXGISwapChain1* swapChain1 = nullptr;
		HRESULT hr = ctx.GetDXGIFactory()->CreateSwapChainForHwnd(
			ctx.GetGraphicsQueue(), hwnd,
			&swapChainDesc, nullptr, nullptr, &swapChain1
		);
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to create DXGI swap chain for D3D12.");

		// Disable DXGI's own Alt+Enter exclusive fullscreen; the engine offers borderless
		// fullscreen through Window::SetFullscreen instead, uniformly across back-ends.
		ctx.GetDXGIFactory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

		hr = swapChain1->QueryInterface(IID_PPV_ARGS(&m_SwapChain));
		swapChain1->Release();
		DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to query IDXGISwapChain3.");

		if (FAILED(m_SwapChain->QueryInterface(IID_PPV_ARGS(&m_SwapChain4))))
			m_SwapChain4 = nullptr;

		const Internal::HdrOutputFormat wanted = GetWantedOutput();
		if (wanted != Internal::HdrOutputFormat::Sdr)
			ResizeBuffersForOutput(wanted);

		m_CurrentBackBufferIndex = m_SwapChain->GetCurrentBackBufferIndex();

		AcquireBackBuffers();
	}

	void DirectX12SwapChain::AcquireBackBuffers()
	{
		auto& ctx = GraphicsContext::Get().As<DirectX12GraphicsContext>();

		// Acquire each back buffer and wrap it in an NVRHI texture handle
		for (uint32_t i = 0; i < k_BufferCount; ++i)
		{
			HRESULT hr = m_SwapChain->GetBuffer(i, IID_PPV_ARGS(&m_BackBuffers[i].resource));
			DE_CORE_ASSERT(SUCCEEDED(hr), "Failed to get D3D12 swap chain buffer.");

			nvrhi::TextureDesc textureDesc;
			textureDesc.width = m_Params.Width;
			textureDesc.height = m_Params.Height;
			textureDesc.format = Internal::GetDxgiOutput(m_Output).RhiFormat;
			textureDesc.initialState = nvrhi::ResourceStates::Present;
			textureDesc.keepInitialState = true;
			textureDesc.isRenderTarget = true;
			textureDesc.debugName = "Swap chain image";

			m_BackBuffers[i].rhiHandle = ctx.GetDeviceHandle()->createHandleForNativeTexture(
				nvrhi::ObjectTypes::D3D12_Resource,
				nvrhi::Object(m_BackBuffers[i].resource),
				textureDesc
			);
		}
	}

	void DirectX12SwapChain::CreateFramebuffers()
	{
		m_SwapChainFramebuffers.resize(k_BufferCount);
		for (uint32_t i = 0; i < k_BufferCount; ++i)
		{
			FramebufferParams framebufferParams = FramebufferParams()
				.SetWidth(m_Params.Width)
				.SetHeight(m_Params.Height)
				.SetEnableDepth(true); // match the Vulkan swap chain so 3D passes have depth

			m_SwapChainFramebuffers[i] = NvrhiSwapChainFramebuffer::Create(m_BackBuffers[i].rhiHandle, framebufferParams);
		}
	}

	void DirectX12SwapChain::DestroyBuffersAndFramebuffers()
	{
		for (auto& fb : m_SwapChainFramebuffers)
		{
			if (fb) { fb->Destroy(); delete fb; }
		}
		m_SwapChainFramebuffers.clear();

		for (auto& buf : m_BackBuffers)
		{
			buf.rhiHandle = nullptr;
			if (buf.resource) { buf.resource->Release(); buf.resource = nullptr; }
		}
	}

}
