#pragma once
#include "DingoEngine/Graphics/SwapChain.h"
#include "DingoEngine/Graphics/NVRHI/DxgiHdrOutput.h"

#include <dxgi1_6.h>
#include <nvrhi/d3d12.h>

namespace Dingo
{

	class DirectX12SwapChain : public Internal::SwapChain
	{
	public:
		DirectX12SwapChain(const Internal::SwapChainParams& params);
		virtual ~DirectX12SwapChain();

	public:
		virtual void Initialize() override;
		virtual void Destroy() override;
		virtual void Resize(int32_t width, int32_t height) override;

		virtual void AcquireNextImage() override;
		virtual void Present() override;

		virtual void SetHdrRequest(const HdrOutputSettings& request, const Internal::DisplayHdrInfo& display) override;
		virtual TextureFormat GetColorFormat() const override { return Internal::GetDxgiOutputTextureFormat(m_Output); }
		virtual Internal::HdrOutputFormat GetOutputFormat() const override { return m_Output; }

		virtual Framebuffer* GetCurrentFramebuffer() const override
		{
			return GetFramebuffer(m_CurrentBackBufferIndex);
		}

		virtual uint32_t GetCurrentBackBufferIndex() const override
		{
			return m_CurrentBackBufferIndex;
		}

	private:
		void CreateSwapChainAndBuffers();
		void AcquireBackBuffers();
		void CreateFramebuffers();
		void DestroyBuffersAndFramebuffers();
		void RecreateBuffers();
		void ResizeBuffersForOutput(Internal::HdrOutputFormat wanted);
		Internal::HdrOutputFormat GetWantedOutput() const;
		void UpdateHdrMetadata();

	private:
		static constexpr uint32_t k_BufferCount = 3;

		IDXGISwapChain3* m_SwapChain = nullptr;
		IDXGISwapChain4* m_SwapChain4 = nullptr;
		Internal::HdrOutputFormat m_Output = Internal::HdrOutputFormat::Sdr;
		Internal::HdrOutputFormat m_BuiltForOutput = Internal::HdrOutputFormat::Sdr;
		Internal::DisplayHdrInfo m_BuiltForDisplay;
		DXGI_COLOR_SPACE_TYPE m_ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
		std::optional<std::array<float, 4>> m_HdrMetadataKey;
		uint32_t m_CurrentBackBufferIndex = 0;

		struct BackBuffer
		{
			ID3D12Resource* resource = nullptr;
			nvrhi::TextureHandle rhiHandle;
		};
		std::array<BackBuffer, k_BufferCount> m_BackBuffers;

		// Per-frame fence synchronization
		ID3D12Fence* m_Fence = nullptr;
		HANDLE m_FenceEvent = nullptr;
		std::array<uint64_t, k_BufferCount> m_FenceValues = {};
		uint64_t m_NextFenceValue = 1;
	};

}
