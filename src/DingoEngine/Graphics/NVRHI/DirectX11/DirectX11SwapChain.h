#pragma once
#include "DingoEngine/Graphics/SwapChain.h"
#include "DingoEngine/Graphics/NVRHI/DxgiHdrOutput.h"

#include <dxgi1_6.h>
#include <nvrhi/d3d11.h>

namespace Dingo
{

	class DirectX11SwapChain : public Internal::SwapChain
	{
	public:
		DirectX11SwapChain(const Internal::SwapChainParams& params);
		virtual ~DirectX11SwapChain();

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
			return GetFramebuffer(0);
		}

		virtual uint32_t GetCurrentBackBufferIndex() const override
		{
			return 0;
		}

	private:
		void CreateSwapChainAndBuffer();
		void AcquireBackBuffer();
		void CreateFramebuffer();
		void DestroyBufferAndFramebuffer();
		void RecreateBuffers();
		void ResizeBuffersForOutput(Internal::HdrOutputFormat wanted);
		Internal::HdrOutputFormat GetWantedOutput() const;
		void UpdateHdrMetadata();

	private:
		IDXGISwapChain1* m_SwapChain = nullptr;
		IDXGISwapChain4* m_SwapChain4 = nullptr;
		Internal::HdrOutputFormat m_Output = Internal::HdrOutputFormat::Sdr;
		Internal::HdrOutputFormat m_BuiltForOutput = Internal::HdrOutputFormat::Sdr;
		Internal::DisplayHdrInfo m_BuiltForDisplay;
		DXGI_COLOR_SPACE_TYPE m_ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
		std::optional<std::array<float, 4>> m_HdrMetadataKey;
		ID3D11Texture2D* m_BackBuffer = nullptr;
		nvrhi::TextureHandle m_BackBufferHandle;
	};

}
