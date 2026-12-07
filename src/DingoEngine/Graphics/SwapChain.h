#pragma once
#include "DingoEngine/Graphics/Framebuffer.h"
#include "DingoEngine/Graphics/HdrOutputMath.h"

struct GLFWwindow;

namespace vk
{
	class SurfaceKHR;
}

namespace Dingo::Internal
{

	struct SwapChainParams
	{
		GLFWwindow* NativeWindowHandle = nullptr;
		int32_t Width = 0;
		int32_t Height = 0;
		bool VSync = true;
		HdrOutputSettings HdrOutput;
		DisplayHdrInfo HdrDisplay;

		vk::SurfaceKHR* VulkanSurface = nullptr; // Used for Vulkan (ImGui multiple viewports)

		SwapChainParams& SetNativeWindowHandle(GLFWwindow* handle)
		{
			NativeWindowHandle = handle;
			return *this;
		}

		SwapChainParams& SetWidth(int32_t width)
		{
			Width = width;
			return *this;
		}

		SwapChainParams& SetHeight(int32_t height)
		{
			Height = height;
			return *this;
		}

		SwapChainParams& SetVSync(bool vsync)
		{
			VSync = vsync;
			return *this;
		}

		SwapChainParams& SetHdrOutput(const HdrOutputSettings& hdrOutput)
		{
			HdrOutput = hdrOutput;
			return *this;
		}

		SwapChainParams& SetHdrDisplay(const DisplayHdrInfo& hdrDisplay)
		{
			HdrDisplay = hdrDisplay;
			return *this;
		}
	};

	class SwapChain
	{
	public:
		static SwapChain* Create(const SwapChainParams& params = {});

	public:
		SwapChain(const SwapChainParams& params = {});
		virtual ~SwapChain() = default;

	public:
		virtual void Initialize() = 0;
		virtual void Destroy() = 0;
		virtual void Resize(int32_t width, int32_t height) = 0;

		virtual void AcquireNextImage() = 0;
		// False after an acquire that got no image (a minimized window on Vulkan), when
		// GetCurrentFramebuffer() is a stale image and Present() skips the frame.
		virtual bool IsImageAcquired() const { return true; }
		// Orders the next command-list execution after the image AcquireNextImage acquired; call it
		// just before executing the commands that draw into GetCurrentFramebuffer(). On Vulkan the
		// wait joins whatever is submitted next, so queued any earlier, an unrelated upload takes it.
		virtual void QueueImageWait() {}
		virtual void Present() = 0;

		// Only where a resize may run: the render thread after Present, or the main thread while
		// that thread is parked. Renderer::QueueVSync gets there from anywhere. D3D reads the flag
		// on every Present; Vulkan bakes it into the present mode, so it recreates the swap chain.
		virtual void SetVSync(bool vsync) { m_Params.VSync = vsync; }
		// Renderer only: stores the flag without recreating anything, for a Resize that follows at
		// once. Read the setting through Window::IsVSync(); this flag belongs to the render thread.
		void SetVSyncFlag(bool vsync) { m_Params.VSync = vsync; }

		// Same threading as SetVSync. A backend with HDR swap chains recreates when the chosen output
		// format changes and otherwise only refreshes the HDR metadata; the default stays SDR.
		virtual void SetHdrRequest(const HdrOutputSettings& request, const DisplayHdrInfo& display)
		{
			SetHdrRequestFlag(request, display);
		}
		void SetHdrRequestFlag(const HdrOutputSettings& request, const DisplayHdrInfo& display)
		{
			m_Params.HdrOutput = request;
			m_Params.HdrDisplay = display;
		}
		const HdrOutputSettings& GetHdrRequest() const { return m_Params.HdrOutput; }
		const DisplayHdrInfo& GetHdrDisplay() const { return m_Params.HdrDisplay; }
		HdrNits GetHdrNits() const { return ResolveHdrNits(m_Params.HdrOutput, m_Params.HdrDisplay); }
		GLFWwindow* GetNativeWindowHandle() const { return m_Params.NativeWindowHandle; }

		Framebuffer* GetFramebuffer(uint32_t index) const;
		virtual Framebuffer* GetCurrentFramebuffer() const = 0;
		virtual uint32_t GetCurrentBackBufferIndex() const = 0;
		// The images' real colour format; Unknown for one TextureFormat can't name (an sRGB surface).
		virtual TextureFormat GetColorFormat() const { return TextureFormat::RGBA8_UNORM; }
		virtual HdrOutputFormat GetOutputFormat() const { return HdrOutputFormat::Sdr; }

		// Whether this swap chain currently owns `framebuffer`. Pointer identity only —
		// safe to ask with a pointer that may already have been freed by a resize.
		bool OwnsFramebuffer(const Framebuffer* framebuffer) const;

		// Bumped every time the swap chain (and thus its framebuffers) is recreated.
		// Anything caching objects derived from a swap-chain framebuffer must compare
		// generations instead of holding references: on D3D11/D3D12, a stale reference
		// to a back buffer makes ResizeBuffers fail.
		uint64_t GetResizeGeneration() const { return m_ResizeGeneration; }

	protected:
		SwapChainParams m_Params;
		std::vector<Framebuffer*> m_SwapChainFramebuffers;
		uint64_t m_ResizeGeneration = 0;
	};

}
