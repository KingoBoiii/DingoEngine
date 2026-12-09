#pragma once
#include "DingoEngine/Graphics/CommandList.h"
#include "DingoEngine/Graphics/Renderer.h"

namespace Dingo
{
	struct RendererData;
}

namespace Dingo::Internal
{

	// The engine's side of Renderer: the frame, the swap chain and the frame command list, which
	// the Application, ImGui and the backend classes drive and a game never touches.
	struct RendererBackend
	{
		static void Initialize(SwapChain* swapChain) { Renderer::Initialize(swapChain); }
		static void Shutdown() { Renderer::Shutdown(); }
		static void Destroy() { Renderer::Destroy(); }

		static void WaitForFrame() { Renderer::WaitForFrame(); }
		static void BeginFrame() { Renderer::BeginFrame(); }
		static void EndFrame() { Renderer::EndFrame(); }
		static void SkipFrame() { Renderer::SkipFrame(); }

		static void QueueResize(int32_t width, int32_t height) { Renderer::QueueResize(width, height); }
		static void QueueVSync(bool vsync) { Renderer::QueueVSync(vsync); }
		static void QueueHdrOutput(const HdrOutputSettings& settings) { Renderer::QueueHdrOutput(settings); }

		static CommandList* GetCommandList() { return Renderer::GetCommandList(); }
		static CommandList* TryGetRecordingCommandList() { return Renderer::TryGetRecordingCommandList(); }
		static bool IsSwapChainFramebuffer(const Framebuffer* framebuffer) { return Renderer::IsSwapChainFramebuffer(framebuffer); }
		static uint64_t GetSwapChainResizeGeneration() { return Renderer::GetSwapChainResizeGeneration(); }
		static SwapChain* GetSwapChain();
		static TextureFormat GetSwapChainColorFormat();

		// The back buffer the HDR output transform writes, under the composite that GetSwapChainFramebuffer
		// returns while HDR output is active.
		static Framebuffer* GetSwapChainBackBuffer();
		static bool IsHdrComposite(const Framebuffer* framebuffer);
		static uint64_t GetHdrOutputGeneration();
		// The HDR curves' top in the composite's encoding; 1 while there is no composite.
		static float GetHdrEncodedPeak();
		static void MarkHdrHeadroomUsed();
		static RendererData* GetData();
	};

}
