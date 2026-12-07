#pragma once
#include "DingoEngine/Graphics/SwapChain.h"
#include "DingoEngine/Graphics/NVRHI/Vulkan/VulkanFramebuffer.h"

#include <nvrhi/vulkan.h>
#include <vulkan/vulkan.hpp>

#include <array>
#include <optional>

namespace Dingo
{

	class VulkanSwapChain : public Internal::SwapChain
	{
	public:
		VulkanSwapChain(const Internal::SwapChainParams& options);
		virtual ~VulkanSwapChain();

	public:
		virtual void Initialize() override;
		virtual void Destroy() override;
		virtual void Resize(int32_t width, int32_t height) override;

		virtual void AcquireNextImage() override;
		virtual bool IsImageAcquired() const override { return m_ImageAcquired; }
		virtual void QueueImageWait() override;
		virtual void Present() override;
		virtual void SetVSync(bool vsync) override;
		virtual void SetHdrRequest(const HdrOutputSettings& request, const Internal::DisplayHdrInfo& display) override;

		virtual Framebuffer* GetCurrentFramebuffer() const override
		{
			return GetFramebuffer(m_SwapChainIndex);
		}

		virtual uint32_t GetCurrentBackBufferIndex() const override
		{
			return m_SwapChainIndex;
		}

		virtual TextureFormat GetColorFormat() const override
		{
			const bool unorm8 = m_SwapChainTextureFormat == nvrhi::Format::RGBA8_UNORM || m_SwapChainTextureFormat == nvrhi::Format::BGRA8_UNORM;
			if (unorm8)
				return TextureFormat::RGBA8_UNORM;
			return m_SwapChainTextureFormat == nvrhi::Format::RGBA16_FLOAT ? TextureFormat::RGBA16F : TextureFormat::Unknown;
		}

		virtual Internal::HdrOutputFormat GetOutputFormat() const override { return m_SwapChainOutput; }

	private:

		void CreateWindowSurface();
		void CreateSwapChain();
		void CreateFramebuffers();
		void CreateSynchronizationObjects();
		void DestroySwapChain();

		bool RecreateSwapChain();
		Internal::HdrOutputFormat GetWantedOutput() const;
		void UpdateHdrMetadata();
	private:
		vk::SurfaceKHR m_WindowSurface = nullptr;
		void* m_XcbConnection = nullptr;
		vk::SwapchainKHR m_SwapChain = nullptr;
		vk::SurfaceFormatKHR m_SwapChainFormat;
		nvrhi::Format m_SwapChainTextureFormat = nvrhi::Format::RGBA8_UNORM;
		vk::Extent2D m_SwapChainExtent = {};
		bool m_SwapChainVSync = false;
		Internal::HdrOutputFormat m_SwapChainOutput = Internal::HdrOutputFormat::Sdr;
		std::optional<std::array<float, 4>> m_HdrMetadataKey;
		bool m_ImageAcquired = false;
		bool m_ImageWaitPending = false;
		bool m_AcquireSignalPending = false;

		std::vector<vk::Semaphore> m_AcquireSemaphores;
		std::vector<vk::Semaphore> m_PresentSemaphores;
		uint32_t m_AcquireSemaphoreIndex = 0;
		uint32_t m_PresentSemaphoreIndex = 0;

		std::vector<vk::Fence> m_InFlightFences;

		struct SwapChainImage
		{
			vk::Image image;
			nvrhi::TextureHandle rhiHandle;
		};

		uint32_t m_SwapChainIndex = -1;
		std::vector<SwapChainImage> m_SwapChainImages;
	};

}
