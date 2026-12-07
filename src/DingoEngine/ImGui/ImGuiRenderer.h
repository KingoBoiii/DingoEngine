#pragma once
#include "DingoEngine/Graphics/Shader.h"
#include "DingoEngine/UI/ImGuiParams.h"

#include <imgui.h>

#include <nvrhi/nvrhi.h>

namespace Dingo
{

	namespace Internal
	{
		class SwapChain;
	}
	class Framebuffer;

	class ImGuiRenderer
	{
	public:
		ImGuiRenderer() = default;
		virtual ~ImGuiRenderer() = default;

		void Initialize();
		void Shutdown();

		void UpdateFontTexture();
		bool Render(ImGuiViewport* viewport, nvrhi::GraphicsPipelineHandle pipeline, nvrhi::FramebufferHandle framebuffer, nvrhi::ICommandList* sharedCmdList = nullptr);
		bool RenderToSwapchain(ImGuiViewport* viewport, Internal::SwapChain* swapchain, nvrhi::ICommandList* sharedCmdList = nullptr);

	private:
		bool ReallocateBuffer(nvrhi::BufferHandle& buffer, size_t requiredSize, size_t reallocateSize, bool isIndexBuffer);
		bool UpdateGeometry(ImDrawData* drawData, nvrhi::ICommandList* commandList);

		nvrhi::GraphicsPipelineHandle GetOrCreatePipeline(Internal::SwapChain* swapchain);
		static Framebuffer* GetDrawTarget(Internal::SwapChain* swapchain);
		nvrhi::IBindingSet* GetBindingSet(nvrhi::ITexture* texture);
		void EvictUnusedBindingSets();

	private:
		Shader* m_Shader = nullptr;

		nvrhi::InputLayoutHandle m_ShaderAttribLayout;
		nvrhi::BindingLayoutHandle m_BindingLayout;
		nvrhi::GraphicsPipelineDesc m_BasePSODesc;

		nvrhi::BufferHandle m_VertexBuffer;
		nvrhi::BufferHandle m_IndexBuffer;

		std::vector<ImDrawVert> m_VertexBufferData;
		std::vector<ImDrawIdx> m_IndexBufferData;

		nvrhi::TextureHandle m_FontTexture;
		nvrhi::SamplerHandle m_FontSampler;

		// Keyed by the swap chain's resize generation, NOT by framebuffer handle: caching a
		// FramebufferHandle would keep a back-buffer reference alive across resizes, which
		// makes IDXGISwapChain::ResizeBuffers fail on D3D11/D3D12. Pipelines are safe to
		// cache (they reference only state objects/shaders, never framebuffer attachments).
		struct SwapchainPipelineCache
		{
			uint64_t ResizeGeneration = ~0ull;
			std::vector<nvrhi::GraphicsPipelineHandle> Pipelines;
		};

		std::map<Internal::SwapChain*, SwapchainPipelineCache> m_PipelineCache;

		// Each set holds its texture, so an entry the last Render didn't draw is dropped there;
		// a command list still recording or executing it keeps its own reference.
		struct CachedBindingSet
		{
			nvrhi::BindingSetHandle BindingSet;
			uint64_t LastUsedRender = 0;
		};

		std::unordered_map<nvrhi::ITexture*, CachedBindingSet> m_BindingsCache;
		uint64_t m_RenderSerial = 0;
	};
}
