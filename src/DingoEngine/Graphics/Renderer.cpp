#include "depch.h"
#include "DingoEngine/Graphics/PbrShaders.h"
#include "DingoEngine/Graphics/EnvironmentShaders.h"
#include "DingoEngine/Graphics/VolumetricShaders.h"
#include "DingoEngine/Graphics/MaterialAccess.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Graphics/Material.h"
#include "DingoEngine/Graphics/SwapChain.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "DingoEngine/Graphics/GraphicsContext.h"
#include "DingoEngine/Graphics/GpuTimers.h"
#include "DingoEngine/Graphics/PostProcess.h"
#include "DingoEngine/Graphics/HdrOutputPass.h"
#include "DingoEngine/Graphics/HdrOutputAccess.h"
#include "DingoEngine/Graphics/DisplayHdrProbe.h"
#include "DingoEngine/Core/Profiler.h"
#include "DingoEngine/Core/Timer.h"
#include "DingoEngine/Core/CrashHandler.h"

#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>

namespace Dingo
{

	namespace
	{
		uint32_t ResolveIndexCount(GraphicsBuffer* indexBuffer, uint32_t indexCount, uint32_t firstIndex = 0)
		{
			return indexCount != 0 ? indexCount : Renderer::GetIndexCount(indexBuffer, firstIndex);
		}
	}

	struct RendererData
	{
		Internal::SwapChain*   SwapChain      = nullptr;
		Internal::CommandList* CommandList = nullptr;
		Framebuffer* RenderTarget   = nullptr; // null = use swap chain
		bool         HasViewport    = false;
		Viewport     ViewportOverride;
		uint64_t     FrameIndex     = 0;       // bumped per command-list Begin, so never 0 while recording
		bool         FrameSkipped   = false;   // main thread only: from SkipFrame, or a BeginFrame without an image, to the next BeginFrame

		std::thread             RenderThread;
		std::mutex              Mutex;
		std::condition_variable FrameReadyCV;
		std::condition_variable FrameConsumedCV;
		bool HasFrame        = false;
		bool FrameConsumed   = true;
		bool Running         = false;
		bool HasPendingFrame = false;

		// Written by the main thread (resize events), consumed by the render thread
		// between Present and the next AcquireNextImage, or by a BeginFrame without an image.
		// Guarded by Mutex.
		bool    HasPendingResize    = false;
		int32_t PendingResizeWidth  = 0;
		int32_t PendingResizeHeight = 0;
		bool    HasPendingVSync     = false;
		bool    PendingVSync        = false;
		bool    HasPendingHdr       = false;
		HdrOutputSettings        PendingHdr;
		Internal::DisplayHdrInfo PendingHdrDisplay;

		// Main thread only: run at the next BeginFrame or SkipFrame, or at Shutdown.
		std::vector<std::function<void()>> AfterFrame;
		// Main thread only: from BeginFrame or SkipFrame to EndFrame, and before the first frame, the
		// render thread is parked and the main thread may submit command lists of its own.
		bool RenderThreadParked = true;
		bool ShuttingDown = false;

		Texture* WhiteTexture = nullptr;
		Sampler* ClampSampler = nullptr;
		Sampler* PointSampler = nullptr;

		Internal::GpuTimers GpuTimers;
		PostProcessStack PostProcess;
		std::atomic<float> RenderThreadMs = 0.0f;

		// Main thread only. While HDR output is active (or simulated) every draw that targets the
		// screen lands in HdrComposite, which EndFrame's output transform encodes into the back buffer.
		Framebuffer* HdrComposite = nullptr;
		Framebuffer* SimulatedBackBuffer = nullptr;
		uint64_t HdrOutputGeneration = 0;
		Internal::HdrOutputFormat HdrActiveFormat = Internal::HdrOutputFormat::Sdr;
		Internal::HdrNits HdrNits;
		std::optional<Internal::HdrSimulation> HdrSimulation;
		bool HdrDither = true;
		bool HdrHeadroomUsedThisFrame = false;
		std::unique_ptr<Internal::HdrOutputPass> HdrOutput;

		// Main thread only: the latest request, the last probe and what BeginFrame found.
		HdrOutputSettings HdrRequest;
		Internal::DisplayHdrInfo HdrDisplay;
		Internal::DisplayHdrProbe HdrProbe;
		HdrOutputStatus HdrStatus;
		HdrOutputMode HdrLoggedMode = HdrOutputMode::Off;
		Internal::HdrOutputFormat HdrLoggedFormat = Internal::HdrOutputFormat::Sdr;
	};

	RendererData* Renderer::s_Data = nullptr;

	static void SyncHdrComposite(RendererData& data);
	static void RecordHdrOutput(RendererData& data);
	static void RefreshHdrStatus(RendererData& data, bool changePending);

	namespace
	{
		struct SwapChainChange
		{
			bool    Resize = false;
			int32_t Width  = 0;
			int32_t Height = 0;
			bool    HasVSync = false;
			bool    VSync    = false;
			bool    HasHdr   = false;
			HdrOutputSettings        Hdr;
			Internal::DisplayHdrInfo HdrDisplay;
		};

		// Caller holds data.Mutex.
		SwapChainChange TakePendingSwapChainChange(RendererData& data)
		{
			SwapChainChange change;
			change.Resize   = data.HasPendingResize;
			change.Width    = data.PendingResizeWidth;
			change.Height   = data.PendingResizeHeight;
			change.HasVSync = data.HasPendingVSync;
			change.VSync    = data.PendingVSync;
			change.HasHdr     = data.HasPendingHdr;
			change.Hdr        = data.PendingHdr;
			change.HdrDisplay = data.PendingHdrDisplay;
			data.HasPendingResize = false;
			data.HasPendingVSync  = false;
			data.HasPendingHdr    = false;
			return change;
		}

		// One recreation at most: the flags go in first, so a resize or VSync recreation takes the
		// HDR request along, and SetHdrRequest then recreates only if the chain still differs.
		void ApplySwapChainChange(Internal::SwapChain& swapChain, const SwapChainChange& change)
		{
			if (change.HasHdr)
				swapChain.SetHdrRequestFlag(change.Hdr, change.HdrDisplay);

			if (change.Resize)
			{
				if (change.HasVSync)
					swapChain.SetVSyncFlag(change.VSync);
				swapChain.Resize(change.Width, change.Height);
			}
			else if (change.HasVSync)
			{
				swapChain.SetVSync(change.VSync);
			}

			if (change.HasHdr)
				swapChain.SetHdrRequest(change.Hdr, change.HdrDisplay);
		}
	}

	/**************************************************
	***		LIFECYCLE								***
	**************************************************/

	void Renderer::Initialize(Internal::SwapChain* swapChain)
	{
		s_Data = new RendererData();
		s_Data->SwapChain   = swapChain;
		s_Data->CommandList = Internal::CommandList::Create();

		uint32_t whiteTextureData = 0xffffffff;
		s_Data->WhiteTexture = Texture::CreateFromData(1, 1, &whiteTextureData, TextureFormat::RGBA, "White Texture");

		s_Data->ClampSampler = Sampler::Create(SamplerParams());

		s_Data->PointSampler = Sampler::Create(SamplerParams()
			.SetFilter(SamplerFilter::Nearest));

		s_Data->HdrRequest = swapChain->GetHdrRequest();
		if (s_Data->HdrRequest.Mode != HdrOutputMode::Off)
		{
			s_Data->HdrDisplay = s_Data->HdrProbe.Probe(swapChain->GetNativeWindowHandle());
			if (s_Data->HdrDisplay.Known)
				swapChain->SetHdrRequest(s_Data->HdrRequest, s_Data->HdrDisplay);
		}

		swapChain->AcquireNextImage();
		s_Data->Running      = true;
		s_Data->RenderThread = std::thread([] { Internal::CrashHandler::RunThread([](void*) { RenderThreadLoop(); }, nullptr); });
	}

	void Renderer::Shutdown()
	{
		if (!s_Data)
			return;

		{
			// The render thread takes the last frame and presents it before it reads the sentinel.
			// Executed below instead, that frame draws into a back buffer no present retires, and
			// WARP's D3D12 queue never idled behind it.
			std::unique_lock<std::mutex> lock(s_Data->Mutex);
			if (s_Data->RenderThread.joinable())
				s_Data->FrameConsumedCV.wait(lock, [] { return !s_Data->HasFrame; });
			s_Data->Running  = false;
			s_Data->HasFrame = true; // sentinel: wake the render thread
		}
		s_Data->FrameReadyCV.notify_one();

		if (s_Data->RenderThread.joinable())
			s_Data->RenderThread.join();
		s_Data->RenderThreadParked = true;

		// If the render thread exited before executing the last closed frame,
		// submit it now to break the NVRHI CommandList <-> TrackedCommandBuffer cycle.
		if (s_Data->HasPendingFrame)
			Execute();
		s_Data->ShuttingDown = true;
		RunPendingAfterFrame();

		DestroyAndDelete(s_Data->CommandList);
	}

	void Renderer::Destroy()
	{
		if (!s_Data)
			return;

		Internal::DestroyPbrShaders();
		Internal::DestroyEnvironmentShaders();
		Internal::DestroyVolumetricShaders();
		s_Data->PostProcess.Shutdown();
		s_Data->HdrOutput.reset();
		DestroyAndDelete(s_Data->HdrComposite);
		DestroyAndDelete(s_Data->SimulatedBackBuffer);
		DestroyAndDelete(s_Data->WhiteTexture);
		DestroyAndDelete(s_Data->ClampSampler);
		DestroyAndDelete(s_Data->PointSampler);

		delete s_Data;
		s_Data = nullptr;
	}

	/**************************************************
	***		FRAME MANAGEMENT						***
	**************************************************/

	void Renderer::WaitForFrame()
	{
		std::unique_lock<std::mutex> lock(s_Data->Mutex);
		s_Data->FrameConsumedCV.wait(lock, [] { return s_Data->FrameConsumed; });
	}

	void Renderer::BeginFrame()
	{
		bool acquire = false;
		SwapChainChange change;
		{
			std::unique_lock<std::mutex> lock(s_Data->Mutex);
			s_Data->FrameConsumedCV.wait(lock, [] { return s_Data->FrameConsumed; });
			s_Data->FrameConsumed = false;
			s_Data->FrameSkipped = false;
			s_Data->RenderThreadParked = true;

			// The render thread acquires after each present, which gets no image while the window is
			// minimized. The first frame after the restore would draw into a stale one, so the resize
			// that restored the window is applied and an image acquired below, while that thread is parked.
			acquire = !s_Data->SwapChain->IsImageAcquired();
			if (acquire)
				change = TakePendingSwapChainChange(*s_Data);
		}

		GLFWwindow* window = s_Data->SwapChain->GetNativeWindowHandle();
		if (s_Data->HdrRequest.Mode != HdrOutputMode::Off && s_Data->HdrProbe.Changed(window))
		{
			s_Data->HdrDisplay = s_Data->HdrProbe.Probe(window);
			if (acquire)
			{
				change.HasHdr = true;
				change.Hdr = s_Data->HdrRequest;
				change.HdrDisplay = s_Data->HdrDisplay;
			}
			else
			{
				std::lock_guard<std::mutex> lock(s_Data->Mutex);
				s_Data->HasPendingHdr = true;
				s_Data->PendingHdr = s_Data->HdrRequest;
				s_Data->PendingHdrDisplay = s_Data->HdrDisplay;
			}
		}

		RunPendingAfterFrame();

		bool hdrChangePending = false;
		{
			std::lock_guard<std::mutex> lock(s_Data->Mutex);
			hdrChangePending = s_Data->HasPendingHdr;
		}

		if (acquire)
		{
			ApplySwapChainChange(*s_Data->SwapChain, change);
			s_Data->SwapChain->AcquireNextImage();
			s_Data->FrameSkipped = !s_Data->SwapChain->IsImageAcquired();
		}

		SyncHdrComposite(*s_Data);
		RefreshHdrStatus(*s_Data, hdrChangePending);

		Begin();
		s_Data->GpuTimers.BeginFrame(s_Data->FrameIndex);
		BeginGpuTimer("Frame");
	}

	void Renderer::SkipFrame()
	{
		{
			std::unique_lock<std::mutex> lock(s_Data->Mutex);
			s_Data->FrameConsumedCV.wait(lock, [] { return s_Data->FrameConsumed; });
			s_Data->RenderThreadParked = true;
		}
		RunPendingAfterFrame();
		s_Data->FrameSkipped = true;

		// The render thread collects after each present and stays parked until the next
		// EndFrame, so the uploads made meanwhile (async asset loads) are collected here.
		GraphicsContext::Get().RunGarbageCollection();
	}

	bool Renderer::IsFrameSkipped()
	{
		return s_Data && s_Data->FrameSkipped;
	}

	void Renderer::RunAfterFrame(std::function<void()> fn)
	{
		s_Data->AfterFrame.push_back(std::move(fn));
	}

	void Renderer::RunPendingAfterFrame()
	{
		// A callback may queue more for the frame after.
		std::vector<std::function<void()>> pending;
		pending.swap(s_Data->AfterFrame);
		for (std::function<void()>& fn : pending)
			fn();
	}

	static void SyncHdrComposite(RendererData& data)
	{
		data.HdrHeadroomUsedThisFrame = false;

		const Internal::HdrOutputFormat swapChainFormat = data.SwapChain->GetOutputFormat();
		Internal::HdrOutputFormat format = swapChainFormat;
		Internal::HdrNits nits = data.SwapChain->GetHdrNits();
		if (swapChainFormat == Internal::HdrOutputFormat::Sdr && data.HdrSimulation)
		{
			format = data.HdrSimulation->Format;
			nits = Internal::ResolveHdrNits(HdrOutputSettings{ HdrOutputMode::Auto, data.HdrSimulation->PaperWhiteNits, data.HdrSimulation->PeakNits }, {});
		}
		data.HdrActiveFormat = format;
		data.HdrNits = nits;

		const Framebuffer* backBuffer = data.SwapChain->GetCurrentFramebuffer();
		const bool simulated = format != Internal::HdrOutputFormat::Sdr && swapChainFormat == Internal::HdrOutputFormat::Sdr;
		const bool wanted = format != Internal::HdrOutputFormat::Sdr && backBuffer;
		if (!wanted)
		{
			if (data.HdrComposite || data.SimulatedBackBuffer)
				++data.HdrOutputGeneration;
			DestroyAndDelete(data.HdrComposite);
			DestroyAndDelete(data.SimulatedBackBuffer);
			return;
		}

		const uint32_t width = backBuffer->GetWidth();
		const uint32_t height = backBuffer->GetHeight();
		if (!data.HdrComposite)
		{
			data.HdrComposite = Framebuffer::Create(FramebufferParams()
				.SetDebugName("HDR composite")
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.SetEnableDepth(true)
				.AddAttachment({ TextureFormat::RGBA16F }));
			++data.HdrOutputGeneration;
		}
		else if (data.HdrComposite->GetWidth() != width || data.HdrComposite->GetHeight() != height)
		{
			data.HdrComposite->Resize(width, height);
		}

		if (!simulated)
		{
			if (data.SimulatedBackBuffer)
				++data.HdrOutputGeneration;
			DestroyAndDelete(data.SimulatedBackBuffer);
		}
		else if (!data.SimulatedBackBuffer)
		{
			data.SimulatedBackBuffer = Framebuffer::Create(FramebufferParams()
				.SetDebugName("HDR simulated back buffer")
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.AddAttachment({ TextureFormat::RGBA16F }));
			++data.HdrOutputGeneration;
		}
		else if (data.SimulatedBackBuffer->GetWidth() != width || data.SimulatedBackBuffer->GetHeight() != height)
		{
			data.SimulatedBackBuffer->Resize(width, height);
		}
	}

	static void RefreshHdrStatus(RendererData& data, bool changePending)
	{
		const Internal::HdrOutputFormat format = data.SwapChain->GetOutputFormat();
		const Internal::DisplayHdrInfo& display = data.HdrDisplay;
		const Internal::HdrNits nits = data.SwapChain->GetHdrNits();
		const bool active = format != Internal::HdrOutputFormat::Sdr;

		HdrOutputStatus& status = data.HdrStatus;
		status.Active = format == Internal::HdrOutputFormat::Hdr10 ? HdrOutputMode::HDR10
			: format == Internal::HdrOutputFormat::ScRgb ? HdrOutputMode::ScRGB : HdrOutputMode::Off;
		const bool requested = data.HdrRequest.Mode != HdrOutputMode::Off;
		status.DisplayHdr = requested && (display.Known ? display.HdrOn : active);
		status.DisplayPeakNits = requested ? display.Peak : 0.0f;
		status.DisplaySdrWhiteNits = requested ? display.SdrWhite : 0.0f;
		status.PeakNits = active ? nits.Peak : 0.0f;
		status.PaperWhiteNits = active ? nits.PaperWhite : 0.0f;

		const HdrOutputMode mode = data.HdrRequest.Mode;
		if (changePending || (mode == data.HdrLoggedMode && format == data.HdrLoggedFormat))
			return;
		data.HdrLoggedMode = mode;
		data.HdrLoggedFormat = format;
		if (mode == HdrOutputMode::Off)
			return;

		if (!active)
			DE_CORE_INFO("HDR output {} requested, but the display or its swap chain offers no HDR output; using SDR.", ToString(mode));
		else if ((mode == HdrOutputMode::HDR10 && status.Active != HdrOutputMode::HDR10) || (mode == HdrOutputMode::ScRGB && status.Active != HdrOutputMode::ScRGB))
			DE_CORE_WARN("HDR output {} requested, but the swap chain offers only {}; using {}.", ToString(mode), ToString(status.Active), ToString(status.Active));
		else
			DE_CORE_INFO("HDR output {}: peak {:.0f} nits, paper white {:.0f} nits.", ToString(status.Active), nits.Peak, nits.PaperWhite);
	}

	static void RecordHdrOutput(RendererData& data)
	{
		if (data.FrameSkipped || !data.HdrComposite)
			return;
		if (!data.HdrOutput)
			data.HdrOutput = std::make_unique<Internal::HdrOutputPass>();

		Internal::HdrOutputParams params;
		params.PaperWhiteNits = data.HdrNits.PaperWhite;
		params.PeakNits = data.HdrNits.Peak;
		params.ClampMax = data.HdrHeadroomUsedThisFrame ? Internal::EncodedPeak(data.HdrNits.Peak, data.HdrNits.PaperWhite) : 1.0f;
		params.Dither = data.HdrDither;

		const Internal::HdrOutputEncoding encoding = data.HdrActiveFormat == Internal::HdrOutputFormat::ScRgb
			? Internal::HdrOutputEncoding::ScRgb : Internal::HdrOutputEncoding::Pq;
		Framebuffer* backBuffer = data.SwapChain->GetCurrentFramebuffer();

		Renderer::BeginGpuTimer("HDR output");
		if (data.SimulatedBackBuffer)
		{
			data.HdrOutput->Record(encoding, data.HdrComposite, data.SimulatedBackBuffer, params);
			data.HdrOutput->Record(Internal::HdrOutputEncoding::Preview, data.HdrComposite, backBuffer, params);
		}
		else
		{
			data.HdrOutput->Record(encoding, data.HdrComposite, backBuffer, params);
		}
		Renderer::EndGpuTimer();
	}

	void Renderer::EndFrame()
	{
		RecordHdrOutput(*s_Data);
		s_Data->GpuTimers.EndFrame(s_Data->FrameSkipped ? nullptr : s_Data->CommandList);
		Close();
		{
			std::lock_guard<std::mutex> lock(s_Data->Mutex);
			s_Data->HasFrame        = true;
			s_Data->HasPendingFrame = true;
			s_Data->RenderThreadParked = false;
		}
		s_Data->FrameReadyCV.notify_one();
	}

	bool Renderer::IsRenderThreadParked()
	{
		return !s_Data || s_Data->RenderThreadParked;
	}

	bool Renderer::IsShuttingDown()
	{
		return s_Data && s_Data->ShuttingDown;
	}

	void Renderer::QueueResize(int32_t width, int32_t height)
	{
		// A (0,0) size means the window is minimized -- nothing to recreate; the swap chain
		// keeps skipping presents until a real size arrives.
		if (!s_Data || width <= 0 || height <= 0)
			return;

		std::lock_guard<std::mutex> lock(s_Data->Mutex);
		s_Data->HasPendingResize    = true;
		s_Data->PendingResizeWidth  = width;
		s_Data->PendingResizeHeight = height;
	}

	void Renderer::QueueVSync(bool vsync)
	{
		if (!s_Data)
			return;

		std::lock_guard<std::mutex> lock(s_Data->Mutex);
		s_Data->HasPendingVSync = true;
		s_Data->PendingVSync    = vsync;
	}

	void Renderer::QueueHdrOutput(const HdrOutputSettings& settings)
	{
		if (!s_Data)
			return;

		if (settings.Mode != HdrOutputMode::Off && s_Data->HdrRequest.Mode == HdrOutputMode::Off)
			s_Data->HdrDisplay = s_Data->HdrProbe.Probe(s_Data->SwapChain->GetNativeWindowHandle());
		s_Data->HdrRequest = settings;

		std::lock_guard<std::mutex> lock(s_Data->Mutex);
		s_Data->HasPendingHdr     = true;
		s_Data->PendingHdr        = settings;
		s_Data->PendingHdrDisplay = s_Data->HdrDisplay;
	}

	HdrOutputStatus Renderer::GetHdrOutputStatus()
	{
		return s_Data ? s_Data->HdrStatus : HdrOutputStatus{};
	}

	void Renderer::RenderThreadLoop()
	{
		DE_PROFILE_THREAD("Render");

		while (true)
		{
			bool running;
			{
				std::unique_lock<std::mutex> lock(s_Data->Mutex);
				s_Data->FrameReadyCV.wait(lock, [] { return s_Data->HasFrame; });
				running          = s_Data->Running;
				s_Data->HasFrame = false;
			}

			if (!running)
				break;

			if (Internal::CrashHandler::ProbeFunction probe = Internal::CrashHandler::TakeProbe(Internal::CrashHandler::ProbeThread::Render))
				probe();

			Timer timer;
			{
				DE_PROFILE_SCOPE("Renderer::Execute");
				Execute();
			}
			{
				DE_PROFILE_SCOPE("SwapChain::Present");
				s_Data->SwapChain->Present();
			}
			s_Data->RenderThreadMs.store(timer.ElapsedMillis(), std::memory_order_relaxed);
			GraphicsContext::Get().RunGarbageCollection();

			// Apply a queued resize or VSync change here: the presented frame is complete and no
			// image is acquired yet, so the swap chain (and its framebuffers, which the main thread
			// records against) can be recreated without racing either thread.
			{
				SwapChainChange change;
				{
					std::lock_guard<std::mutex> lock(s_Data->Mutex);
					change = TakePendingSwapChainChange(*s_Data);
				}
				ApplySwapChainChange(*s_Data->SwapChain, change);
			}

			s_Data->SwapChain->AcquireNextImage();

			{
				std::lock_guard<std::mutex> lock(s_Data->Mutex);
				s_Data->FrameConsumed = true;
			}
			s_Data->FrameConsumedCV.notify_one();
		}
	}

	/**************************************************
	***		GPU TIMERS								***
	**************************************************/

	void Renderer::BeginGpuTimer(const char* name)
	{
		Internal::CommandList* list = s_Data->FrameSkipped ? nullptr : TryGetRecordingCommandList();
		s_Data->GpuTimers.Begin(list, name);
	}

	void Renderer::EndGpuTimer()
	{
		Internal::CommandList* list = s_Data->FrameSkipped ? nullptr : TryGetRecordingCommandList();
		s_Data->GpuTimers.End(list);
	}

	const std::vector<GpuTimerStats>& Renderer::GetGpuTimers()
	{
		return s_Data->GpuTimers.GetStats();
	}

	float Renderer::GetRenderThreadMilliseconds()
	{
		return s_Data ? s_Data->RenderThreadMs.load(std::memory_order_relaxed) : 0.0f;
	}

	/**************************************************
	***		COMMAND LIST MANAGEMENT					***
	**************************************************/

	void Renderer::Begin()
	{
		++s_Data->FrameIndex;
		s_Data->CommandList->Begin();
	}

	void Renderer::Close()
	{
		s_Data->CommandList->Close();
	}

	void Renderer::Execute()
	{
		s_Data->HasPendingFrame = false;
		s_Data->SwapChain->QueueImageWait();
		s_Data->CommandList->Execute();
	}

	/**************************************************
	***		RENDER TARGET OVERRIDE					***
	**************************************************/

	Framebuffer* Renderer::GetCurrentTarget()
	{
		if (s_Data->RenderTarget)
			return s_Data->RenderTarget;
		return s_Data->HdrComposite ? s_Data->HdrComposite : s_Data->SwapChain->GetCurrentFramebuffer();
	}

	void Renderer::SetRenderTarget(Framebuffer* framebuffer)
	{
		s_Data->RenderTarget = framebuffer;
		s_Data->HasViewport = false;
	}

	void Renderer::ResetRenderTarget()
	{
		s_Data->RenderTarget = nullptr;
		s_Data->HasViewport = false;
	}

	void Renderer::SetViewport(const Viewport& viewport)
	{
		s_Data->ViewportOverride = viewport;
		s_Data->HasViewport = true;
	}

	void Renderer::ResetViewport()
	{
		s_Data->HasViewport = false;
	}

	std::optional<Viewport> Renderer::GetViewport()
	{
		if (!s_Data->HasViewport)
			return std::nullopt;
		return s_Data->ViewportOverride;
	}

	void Renderer::BindTarget(Framebuffer* target)
	{
		s_Data->CommandList->SetFramebuffer(target);
		if (s_Data->HasViewport)
			s_Data->CommandList->SetViewport(s_Data->ViewportOverride);
	}

	Framebuffer* Renderer::GetRenderTarget()
	{
		return s_Data->RenderTarget;
	}

	/**************************************************
	***		RESOURCE UPLOAD							***
	**************************************************/

	void Renderer::Upload(GraphicsBuffer* buffer)
	{
		if (s_Data->FrameSkipped)
			return;

		DE_CORE_ASSERT(buffer->GetData(), "Renderer::Upload(buffer) re-sends the data the buffer kept; a storage buffer keeps none.");
		s_Data->CommandList->UploadKeptData(buffer);
	}

	void Renderer::Upload(GraphicsBuffer* buffer, const void* data, uint64_t size, uint64_t offset)
	{
		if (s_Data->FrameSkipped)
			return;

		s_Data->CommandList->UploadBuffer(buffer, data, size, offset);
	}

	/**************************************************
	***		CLEAR									***
	**************************************************/

	void Renderer::Clear(Framebuffer* framebuffer, const glm::vec4& clearColor)
	{
		if (!s_Data || s_Data->FrameSkipped)
			return;

		s_Data->CommandList->Clear(framebuffer, 0, clearColor);
	}

	void Renderer::Clear(const glm::vec4& clearColor)
	{
		if (!s_Data || s_Data->FrameSkipped)
			return;

		Framebuffer* target = GetCurrentTarget();
		s_Data->CommandList->SetFramebuffer(target);
		s_Data->CommandList->Clear(target, 0, clearColor);
	}

	/**************************************************
	***		DRAW — explicit Pipeline				***
	**************************************************/

	void Renderer::Draw(Pipeline* pipeline, uint32_t vertexCount, uint32_t instanceCount)
	{
		if (s_Data->FrameSkipped)
			return;

		Framebuffer* target = GetCurrentTarget();
		if (!s_Data->CommandList->SetPipeline(pipeline))
			return;

		BindTarget(target);
		s_Data->CommandList->Draw(vertexCount, instanceCount);
	}

	void Renderer::Draw(Pipeline* pipeline, GraphicsBuffer* vertexBuffer, uint32_t vertexCount, uint32_t instanceCount)
	{
		if (s_Data->FrameSkipped)
			return;

		Framebuffer* target = GetCurrentTarget();
		if (!s_Data->CommandList->SetPipeline(pipeline))
			return;

		BindTarget(target);
		s_Data->CommandList->AddVertexBuffer(vertexBuffer, 0);
		s_Data->CommandList->Draw(vertexCount, instanceCount);
	}

	void Renderer::DrawIndexed(Pipeline* pipeline, GraphicsBuffer* vertexBuffer, GraphicsBuffer* indexBuffer, uint32_t indexCount)
	{
		if (s_Data->FrameSkipped)
			return;

		indexCount = ResolveIndexCount(indexBuffer, indexCount);

		Framebuffer* target = GetCurrentTarget();
		if (!s_Data->CommandList->SetPipeline(pipeline))
			return;

		BindTarget(target);
		s_Data->CommandList->AddVertexBuffer(vertexBuffer, 0);
		s_Data->CommandList->SetIndexBuffer(indexBuffer, 0);
		s_Data->CommandList->DrawIndexed(indexCount, 1);
	}

	/**************************************************
	***		DRAW — explicit RenderPass				***
	**************************************************/

	void Renderer::DrawIndexed(RenderPass* renderPass, GraphicsBuffer* vertexBuffer, GraphicsBuffer* indexBuffer, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex)
	{
		if (s_Data->FrameSkipped)
			return;

		indexCount = ResolveIndexCount(indexBuffer, indexCount, firstIndex);

		Framebuffer* target = GetCurrentTarget();
		if (!s_Data->CommandList->SetRenderPass(renderPass))
			return;

		BindTarget(target);
		s_Data->CommandList->AddVertexBuffer(vertexBuffer, 0);
		s_Data->CommandList->SetIndexBuffer(indexBuffer, 0);
		s_Data->CommandList->DrawIndexed(indexCount, instanceCount, firstIndex);
	}

	void Renderer::Draw(RenderPass* renderPass, uint32_t vertexCount, uint32_t instanceCount)
	{
		if (s_Data->FrameSkipped)
			return;

		Framebuffer* target = GetCurrentTarget();
		if (!s_Data->CommandList->SetRenderPass(renderPass))
			return;

		BindTarget(target);
		s_Data->CommandList->Draw(vertexCount, instanceCount);
	}

	/**************************************************
	***		DRAW — Material							***
	**************************************************/

	RenderPass* Renderer::PrepareMaterial(Material* material, const VertexLayout& layout, Framebuffer* target, CullMode cullMode)
	{
		// The UBO is volatile: it must be written into every frame that binds it, not only when it changed.
		if (Internal::MaterialAccess::GetUniformBuffer(material) && Internal::MaterialAccess::NeedsUniformUpload(material, s_Data->FrameIndex))
		{
			const auto& cpu = Internal::MaterialAccess::GetUniformCPUData(material);
			s_Data->CommandList->UploadBuffer(Internal::MaterialAccess::GetUniformBuffer(material), cpu.data(), cpu.size());
			Internal::MaterialAccess::MarkUniformUploaded(material, s_Data->FrameIndex);
		}

		RenderPass* renderPass = Internal::MaterialAccess::GetOrCreateRenderPass(material, layout, target, cullMode);
		if (!renderPass || !s_Data->CommandList->SetRenderPass(renderPass))
			return nullptr;

		s_Data->CommandList->SetPushConstants(Internal::MaterialAccess::GetPushConstantData(material), Shader::k_MaxPushConstantSize);
		return renderPass;
	}

	void Renderer::DrawIndexed(Material* material, const VertexLayout& layout, GraphicsBuffer* vertexBuffer, GraphicsBuffer* indexBuffer, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex)
	{
		DrawIndexed(material, material->GetParams().CullMode, layout, vertexBuffer, indexBuffer, indexCount, instanceCount, firstIndex);
	}

	void Renderer::DrawIndexed(Material* material, CullMode cullMode, const VertexLayout& layout, GraphicsBuffer* vertexBuffer, GraphicsBuffer* indexBuffer, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex)
	{
		if (s_Data->FrameSkipped)
			return;

		indexCount = ResolveIndexCount(indexBuffer, indexCount, firstIndex);

		Framebuffer* target = GetCurrentTarget();
		if (!PrepareMaterial(material, layout, target, cullMode))
			return;

		BindTarget(target);
		s_Data->CommandList->AddVertexBuffer(vertexBuffer, 0);
		s_Data->CommandList->SetIndexBuffer(indexBuffer, 0);
		s_Data->CommandList->DrawIndexed(indexCount, instanceCount, firstIndex);
	}

	void Renderer::Draw(Material* material, uint32_t vertexCount, uint32_t instanceCount)
	{
		if (s_Data->FrameSkipped)
			return;

		Framebuffer* target = GetCurrentTarget();
		if (!PrepareMaterial(material, VertexLayout(), target, material->GetParams().CullMode))
			return;

		BindTarget(target);
		s_Data->CommandList->Draw(vertexCount, instanceCount);
	}

	bool Renderer::Dispatch(ComputePass* pass, uint32_t groupsX, uint32_t groupsY, uint32_t groupsZ)
	{
		if (s_Data->FrameSkipped)
			return false;
		return s_Data->CommandList->Dispatch(pass, groupsX, groupsY, groupsZ);
	}

	/**************************************************
	***		QUERIES									***
	**************************************************/

	uint32_t Renderer::GetIndexCount(GraphicsBuffer* indexBuffer, uint32_t firstIndex)
	{
		if (!indexBuffer)
			return 0;

		// The stride has to come from the buffer's own format: assuming uint16 on a uint32 index buffer
		// asks for twice the indices that exist.
		const uint64_t stride = indexBuffer->GetIndexFormat() == IndexFormat::Uint32 ? sizeof(uint32_t) : sizeof(uint16_t);
		const uint64_t total = indexBuffer->GetByteSize() / stride;
		return total > firstIndex ? static_cast<uint32_t>(total - firstIndex) : 0;
	}

	Internal::CommandList* Renderer::GetCommandList()
	{
		DE_CORE_ASSERT(s_Data, "Renderer used after Renderer::Destroy()");
		return s_Data ? s_Data->CommandList : nullptr;
	}

	Internal::CommandList* Renderer::TryGetRecordingCommandList()
	{
		if (!s_Data || !s_Data->CommandList || !s_Data->CommandList->IsRecording())
			return nullptr;

		return s_Data->CommandList;
	}

	Internal::SwapChain* Internal::RendererBackend::GetSwapChain()
	{
		return Renderer::s_Data ? Renderer::s_Data->SwapChain : nullptr;
	}

	TextureFormat Internal::RendererBackend::GetSwapChainColorFormat()
	{
		if (Renderer::s_Data && Renderer::s_Data->HdrComposite)
			return TextureFormat::RGBA16F;
		const SwapChain* swapChain = GetSwapChain();
		return swapChain ? swapChain->GetColorFormat() : TextureFormat::Unknown;
	}

	Framebuffer* Internal::RendererBackend::GetSwapChainBackBuffer()
	{
		return Renderer::s_Data && Renderer::s_Data->SwapChain ? Renderer::s_Data->SwapChain->GetCurrentFramebuffer() : nullptr;
	}

	bool Internal::RendererBackend::IsHdrComposite(const Framebuffer* framebuffer)
	{
		return Renderer::s_Data && framebuffer && framebuffer == Renderer::s_Data->HdrComposite;
	}

	uint64_t Internal::RendererBackend::GetHdrOutputGeneration()
	{
		return Renderer::s_Data ? Renderer::s_Data->HdrOutputGeneration : 0;
	}

	float Internal::RendererBackend::GetHdrEncodedPeak()
	{
		const RendererData* data = Renderer::s_Data;
		return data && data->HdrComposite ? Internal::EncodedPeak(data->HdrNits.Peak, data->HdrNits.PaperWhite) : 1.0f;
	}

	void Internal::RendererBackend::MarkHdrHeadroomUsed()
	{
		if (Renderer::s_Data)
			Renderer::s_Data->HdrHeadroomUsedThisFrame = true;
	}

	void Internal::HdrOutputAccess::Simulate(std::optional<HdrSimulation> simulation)
	{
		if (RendererData* data = RendererBackend::GetData())
			data->HdrSimulation = simulation && simulation->Format != HdrOutputFormat::Sdr ? simulation : std::nullopt;
	}

	void Internal::HdrOutputAccess::SetDither(bool enabled)
	{
		if (RendererData* data = RendererBackend::GetData())
			data->HdrDither = enabled;
	}

	Internal::HdrOutputFormat Internal::HdrOutputAccess::GetActiveFormat()
	{
		const RendererData* data = RendererBackend::GetData();
		return data ? data->HdrActiveFormat : HdrOutputFormat::Sdr;
	}

	Internal::HdrNits Internal::HdrOutputAccess::GetNits()
	{
		const RendererData* data = RendererBackend::GetData();
		return data ? data->HdrNits : HdrNits{};
	}

	Framebuffer* Internal::HdrOutputAccess::GetComposite()
	{
		const RendererData* data = RendererBackend::GetData();
		return data ? data->HdrComposite : nullptr;
	}

	Framebuffer* Internal::HdrOutputAccess::GetSimulatedBackBuffer()
	{
		const RendererData* data = RendererBackend::GetData();
		return data ? data->SimulatedBackBuffer : nullptr;
	}

	uint64_t Internal::HdrOutputAccess::GetGeneration()
	{
		return RendererBackend::GetHdrOutputGeneration();
	}

	bool Internal::HdrOutputAccess::IsHeadroomUsedThisFrame()
	{
		const RendererData* data = RendererBackend::GetData();
		return data && data->HdrHeadroomUsedThisFrame;
	}

	RendererData* Internal::RendererBackend::GetData()
	{
		return Renderer::s_Data;
	}

	Framebuffer* Renderer::GetSwapChainFramebuffer()
	{
		DE_CORE_ASSERT(s_Data, "Renderer used after Renderer::Destroy()");
		if (!s_Data)
			return nullptr;
		return s_Data->HdrComposite ? s_Data->HdrComposite : s_Data->SwapChain->GetCurrentFramebuffer();
	}

	bool Renderer::IsSwapChainFramebuffer(const Framebuffer* framebuffer)
	{
		if (!s_Data || !framebuffer)
			return false;
		return framebuffer == s_Data->HdrComposite || (s_Data->SwapChain && s_Data->SwapChain->OwnsFramebuffer(framebuffer));
	}

	uint64_t Renderer::GetSwapChainResizeGeneration()
	{
		if (!s_Data || !s_Data->SwapChain)
			return 0;
		return s_Data->SwapChain->GetResizeGeneration() + s_Data->HdrOutputGeneration;
	}

	uint64_t Renderer::GetFrameIndex()
	{
		return s_Data ? s_Data->FrameIndex : 0;
	}

	/**************************************************
	***		STATIC RESOURCES						***
	**************************************************/

	Texture* Renderer::GetWhiteTexture()
	{
		return s_Data ? s_Data->WhiteTexture : nullptr;
	}

	Sampler* Renderer::GetClampSampler()
	{
		DE_CORE_ASSERT(s_Data, "Renderer used after Renderer::Destroy()");
		return s_Data ? s_Data->ClampSampler : nullptr;
	}

	Sampler* Renderer::GetPointSampler()
	{
		DE_CORE_ASSERT(s_Data, "Renderer used after Renderer::Destroy()");
		return s_Data ? s_Data->PointSampler : nullptr;
	}

	PostProcessStack& Renderer::GetPostProcessStack()
	{
		DE_CORE_ASSERT(s_Data, "Renderer used after Renderer::Destroy()");
		return s_Data->PostProcess;
	}

}
