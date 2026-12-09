#include "depch.h"
#include "DingoEngine/Graphics/RendererBackend.h"
#include "DingoEngine/Graphics/SwapChain.h"
#include "DingoEngine/Graphics/DisplayHdrProbe.h"
#include "DingoEngine/Windowing/WindowAccess.h"
#include "DingoEngine/Runtime/Application.h"
#include "DingoEngine/Core/FrameClock.h"
#include "DingoEngine/Core/Layer.h"
#include "DingoEngine/Core/CacheManager.h"
#include "DingoEngine/Core/LogLifecycle.h"
#include "DingoEngine/Core/CrashHandler.h"
#include "DingoEngine/Core/CrashReporter.h"
#include "DingoEngine/Core/CrashReportText.h"
#include "DingoEngine/Core/StopSignals.h"
#include "DingoEngine/Core/Platform.h"
#include "DingoEngine/Core/SaveDirectory.h"
#include "DingoEngine/Core/PathText.h"
#include "DingoEngine/Core/Jobs.h"
#include "DingoEngine/Core/LaunchFlags.h"
#include "DingoEngine/Runtime/Layers/EmptyLayer.h"
#include "DingoEngine/Core/Input.h"
#include "DingoEngine/Core/KeyCodes.h"
#include "DingoEngine/Core/Profiler.h"
#include "DingoEngine/Events/PostedEvents.h"
#include "DingoEngine/Runtime/Settings.h"
#include "DingoEngine/Runtime/DebugPanels.h"
#include "DingoEngine/Graphics/Renderer.h"
#include "DingoEngine/Audio/AudioEngine.h"
#include "DingoEngine/Audio/AudioAccess.h"
#include "DingoEngine/Scene/SceneServices.h"

#include "DingoEngine/Graphics/GraphicsContext.h"
#include "DingoEngine/ImGui/ImGuiLayer.h"
#include "DingoEngine/Core/InputBackend.h"
#include "DingoEngine/UI/DingoUI/DingoUIContext.h"
#include "DingoEngine/UI/DingoUI/DingoUILayer.h"
#include <DingoEngine/Graphics/NVRHI/NvrhiGraphicsContext.h>

#include <chrono>
#include <cstdlib>
#include <thread>

#ifdef DE_PLATFORM_WINDOWS
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")
#endif

namespace Dingo
{
	namespace
	{
		constexpr float k_PacedUpdateInterval = 1.0f / 60.0f;
		constexpr float k_PausedWaitTimeout = 0.1f;

		std::optional<HdrOutputMode> ParseHdrFlag(std::string_view value)
		{
			if (value == "off") return HdrOutputMode::Off;
			if (value == "auto") return HdrOutputMode::Auto;
			if (value == "hdr10") return HdrOutputMode::HDR10;
			if (value == "scrgb") return HdrOutputMode::ScRGB;
			return std::nullopt;
		}

#ifdef DE_PLATFORM_WINDOWS
		std::string ToAnsi(std::wstring_view text)
		{
			const int length = WideCharToMultiByte(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
			std::string narrow(static_cast<size_t>((std::max)(length, 0)), '\0');
			WideCharToMultiByte(CP_ACP, 0, text.data(), static_cast<int>(text.size()), narrow.data(), length, nullptr, nullptr);
			return narrow;
		}
#endif

		// `--name=<path>`, nullopt when absent or empty. Windows' narrow argv has already turned
		// every character outside the ANSI code page into '?', so the path comes from the wide
		// command line there, when the process's own argument is the one the game passed on.
		std::optional<std::filesystem::path> PathOption(const ApplicationCommandLineArgs& args, std::string_view name)
		{
			const std::optional<std::string_view> value = args.Get(name);
			if (!value || value->empty())
				return std::nullopt;
#ifdef DE_PLATFORM_WINDOWS
			int count = 0;
			if (LPWSTR* wide = CommandLineToArgvW(GetCommandLineW(), &count))
			{
				const std::wstring prefix = L"--" + std::wstring(name.begin(), name.end()) + L"=";
				std::optional<std::filesystem::path> found;
				for (int i = 1; i < count && !found; ++i)
				{
					const std::wstring_view argument = wide[i];
					if (argument.starts_with(prefix) && argument.size() > prefix.size() && ToAnsi(argument.substr(prefix.size())) == *value)
						found = std::filesystem::path(argument.substr(prefix.size()));
				}
				LocalFree(wide);
				if (found)
					return found;
			}
			// Arguments a game built itself: UTF-8 if valid, else the ANSI code page argv uses.
			try
			{
				return Internal::PathFromUtf8(*value);
			}
			catch (const std::exception&)
			{
				const int length = MultiByteToWideChar(CP_ACP, 0, value->data(), static_cast<int>(value->size()), nullptr, 0);
				std::wstring text(static_cast<size_t>((std::max)(length, 0)), L'\0');
				MultiByteToWideChar(CP_ACP, 0, value->data(), static_cast<int>(value->size()), text.data(), length);
				return std::filesystem::path(text);
			}
#else
			return Internal::PathFromUtf8(*value);
#endif
		}
	}

	Application::Application(const ApplicationParams& params)
		: m_Params(params)
	{
		s_Instance = this;

		if (auto value = m_Params.CommandLineArgs.Get("graphics"))
		{
			const std::optional<GraphicsAPI> api = Internal::ParseGraphicsFlag(*value);
			if (!api)
				DE_CORE_WARN("Ignoring --graphics={} (expected vulkan, dx11, dx12 or headless).", *value);
#ifndef DE_PLATFORM_WINDOWS
			else if (*api == GraphicsAPI::DirectX11 || *api == GraphicsAPI::DirectX12)
				DE_CORE_WARN("Ignoring --graphics={}: DirectX runs only on Windows.", *value);
#endif
			else
				m_Params.Graphics.GraphicsAPI = *api;
		}

		if (s_PendingRestart)
		{
			m_Params.Graphics.GraphicsAPI = s_PendingRestartAPI;
			s_PendingRestart = false;
		}

		if (m_Params.Name.empty())
			m_Params.Name = Internal::PathToUtf8(Platform::GetExecutablePath().stem());

		std::filesystem::path logDirectory = m_Params.LogDirectory;
		if (std::optional<std::filesystem::path> directory = PathOption(m_Params.CommandLineArgs, "log-dir"))
			logDirectory = *directory;
		else if (m_Params.CommandLineArgs.Get("log-here"))
			logDirectory = std::filesystem::current_path();
		if (logDirectory.empty())
			logDirectory = Platform::GetUserDataDir(m_Params.Name) / "logs";

		if (std::optional<std::filesystem::path> directory = PathOption(m_Params.CommandLineArgs, "save-dir"))
			m_Params.SaveDirectory = *directory;
		if (m_Params.SaveDirectory.empty())
			m_Params.SaveDirectory = Platform::GetUserDataDir(m_Params.Name) / "saves";
		Internal::SetSaveDirectory(m_Params.SaveDirectory);

		Internal::OpenLogFile(logDirectory);
		Internal::CrashHandler::Install(Log::GetFilePath(), logDirectory, m_Params.Name);

		if (!Internal::CrashReporter::IsConfigured())
		{
			const CrashReportingParams& reporting = m_Params.CrashReporting;
			Internal::CrashReporter::Configure({
				.Dsn = reporting.Dsn,
				.Release = !reporting.Release.empty() ? reporting.Release
					: Internal::CrashReportText::MakeRelease(m_Params.Name, DE_ENGINE_VERSION_MAJOR, DE_ENGINE_VERSION_MINOR, DE_ENGINE_VERSION_PATCH, DE_ENGINE_VERSION_BUILD),
#ifdef DE_DEBUG
				.Environment = !reporting.Environment.empty() ? reporting.Environment : "development",
#else
				.Environment = !reporting.Environment.empty() ? reporting.Environment : "production",
#endif
				.SendAttachments = reporting.SendAttachments,
				.LogDirectory = Log::GetFilePath().empty() ? std::filesystem::path() : logDirectory,
				.LogFile = Log::GetFilePath(),
			});
			if (reporting.Enabled)
				SetCrashReportingEnabled(true);
		}
#ifndef DE_CRASH_REPORTING
		if (m_Params.CrashReporting.Enabled)
			DE_CORE_WARN("Crash reporting: enabled, but this Debug build has none (premake --crash-reporting adds it)");
#endif

		if (!m_Params.SettingsSlot.empty() && SaveSlots::Exists(m_Params.SettingsSlot))
		{
			if (const std::optional<SaveData> data = SaveSlots::Read(m_Params.SettingsSlot))
			{
				Settings defaults;
				defaults.Display.Mode = m_Params.Window.Mode;
				defaults.Display.Width = m_Params.Window.Width;
				defaults.Display.Height = m_Params.Window.Height;
				defaults.Display.FullscreenMode = m_Params.Window.FullscreenMode;
				defaults.Display.VSync = m_Params.Window.VSync;
				defaults.Display.HdrOutput = m_Params.Window.HdrOutput;
				defaults.Input.GamepadDeadzone = Input::GetGamepadDeadzone();
				const Settings settings = Settings::FromSaveData(*data, defaults);
				settings.ApplyTo(m_Params.Window);
				Input::SetGamepadDeadzone(settings.Input.GamepadDeadzone);
				m_StartupMasterVolume = settings.Audio.MasterVolume;
			}
		}

		if (auto value = m_Params.CommandLineArgs.Get("window"))
		{
			if (const std::optional<glm::ivec2> size = Internal::ParseWindowFlag(*value))
			{
				m_LaunchDisplayRequest = m_Params.Window;
				m_Params.Window.Width = size->x;
				m_Params.Window.Height = size->y;
				m_Params.Window.Mode = WindowMode::Windowed;
			}
			else
			{
				DE_CORE_WARN("Ignoring --window={} (expected WxH, from {}x{} to {}x{}).", *value, Internal::k_MinLaunchWindowSize.x, Internal::k_MinLaunchWindowSize.y,
					Internal::k_MaxLaunchWindowSize.x, Internal::k_MaxLaunchWindowSize.y);
			}
		}
	}

	Application::~Application()
	{
		// Destroy() tears down the layers, whose scenes reach back through
		// Application::Get() (e.g. to stop their sounds) — the instance must stay
		// valid until teardown has finished.
		Destroy();

		Internal::SetSaveDirectory({});
		s_Instance = nullptr;
	}

	void Application::Initialize()
	{
		// A headless app has no window, so the asset manager marks a finished Initialize().
		if (m_AssetManager)
			return;

		Internal::CacheManager::Initialize();

		if (!IsHeadless())
		{
			m_Window = Internal::WindowAccess::Create(m_Params.Window);
			Internal::WindowAccess::SetVSyncForcedOff(*m_Window, Internal::IsLaunchFlagOn(m_Params.CommandLineArgs.Get("no-vsync")));
			Internal::WindowAccess::SetDisplayRequest(*m_Window, m_LaunchDisplayRequest);
			Internal::WindowAccess::Initialize(*m_Window);
			Internal::WindowAccess::SetEventCallback(*m_Window, DE_BIND_EVENT_FN(Application::OnEvent));
			Internal::WindowAccess::SetVSyncCallback(*m_Window, [](bool vsync) { Internal::RendererBackend::QueueVSync(vsync); });
			std::optional<HdrOutputMode> launchHdrMode;
			if (auto value = m_Params.CommandLineArgs.Get("hdr"))
			{
				launchHdrMode = ParseHdrFlag(*value);
				if (!launchHdrMode)
					DE_CORE_WARN("Ignoring --hdr={} (expected off, auto, hdr10 or scrgb).", *value);
			}
			const auto withLaunchHdr = [launchHdrMode](HdrOutputSettings hdrOutput)
			{
				if (launchHdrMode)
					hdrOutput.Mode = *launchHdrMode;
				return hdrOutput;
			};
			Internal::WindowAccess::SetHdrOutputCallback(*m_Window, [withLaunchHdr](const HdrOutputSettings& hdrOutput) { Internal::RendererBackend::QueueHdrOutput(withLaunchHdr(hdrOutput)); });
			m_Focused = m_Window->IsFocused();

			GraphicsParams graphicsParams = m_Params.Graphics;
			if (const auto validation = m_Params.CommandLineArgs.Get("vulkan-validation"))
				graphicsParams.VulkanValidation = !(*validation == "off" || *validation == "false" || *validation == "0" || *validation == "no");
			m_GraphicsContext = GraphicsContext::Create(graphicsParams, Internal::WindowAccess::NativeHandle(*m_Window));
			if (!m_GraphicsContext)
				FatalError("No graphics device could be created. See the log for why.");
			m_GraphicsContext->Initialize();

			const HdrOutputSettings startHdr = withLaunchHdr(m_Params.Window.HdrOutput);
			Internal::DisplayHdrInfo startDisplay;
			if (startHdr.Mode != HdrOutputMode::Off)
				startDisplay = Internal::DisplayHdrProbe().Probe(Internal::WindowAccess::NativeHandle(*m_Window));

			m_SwapChain = Internal::SwapChain::Create(Internal::SwapChainParams()
				.SetNativeWindowHandle(Internal::WindowAccess::NativeHandle(*m_Window))
				.SetWidth(m_Window->GetWidth())
				.SetHeight(m_Window->GetHeight())
				.SetVSync(m_Params.Window.VSync && !Internal::WindowAccess::IsVSyncForcedOff(*m_Window))
				.SetHdrOutput(startHdr)
				.SetHdrDisplay(startDisplay));
			m_SwapChain->Initialize();

			Internal::RendererBackend::Initialize(m_SwapChain);

			m_Renderer2D = Renderer2D::Create(m_Params.Renderer2D);
			m_Renderer3D = Renderer3D::Create(m_Params.Renderer3D);
			m_SceneRenderer = new SceneRenderer(*m_Renderer2D, *m_Renderer3D);

			if (m_Params.DingoUI.Enabled)
				m_DingoUIContext = new Internal::DingoUIContext(m_Params.DingoUI);
		}

		// Audio is independent of the graphics/window stack (miniaudio owns its own
		// device thread); bring it up here so it's live before OnInitialize().
		m_AudioEngine = AudioEngine::Create();
		m_AudioEngine->Initialize();
		if (m_StartupMasterVolume)
			m_AudioEngine->SetMasterVolume(*m_StartupMasterVolume);
		if (Internal::IsLaunchFlagOn(m_Params.CommandLineArgs.Get("mute")))
			Internal::MuteAudioOutput(*m_AudioEngine);
		Internal::SetSceneServices({ .Audio = m_AudioEngine, .Renderer = m_SceneRenderer });

		// After audio (clips load through it), before OnInitialize() so layers can load
		// assets from OnAttach.
		m_AssetManager = new AssetManager(m_Params.Assets, m_AudioEngine);
		m_AssetManager->Initialize();

		OnInitialize();

		if (m_LayerStack.Empty())
		{
			// If no layers are pushed, we can push a default layer
			DE_CORE_ERROR("No layers pushed to the application. Pushing an empty layer.");
			PushLayer(new EmptyLayer());

			m_Params.EnableImGui = false; // Disable the UI layer if no layers are pushed
			return;
		}

		// Bring up the ImGui backend if the game wants UI, or if the engine's built-in
		// debug overlays are enabled -- so the renderer-stats window works even in
		// projects that use no UI of their own, in every build config (Distribution too).
		if (m_DingoUIContext)
			PushOverlay(new Internal::DingoUILayer(*m_DingoUIContext));

		bool enableImGui = !IsHeadless() && (m_Params.EnableImGui || m_Params.EnableDebugOverlays);
		if (enableImGui)
		{
			m_ImGuiLayer = new ImGuiLayer(Internal::WindowAccess::NativeHandle(*m_Window), m_Params.ImGui);
			PushOverlay(m_ImGuiLayer);
		}

		if (m_ImGuiLayer && m_Params.EnableDebugOverlays)
			DE_CORE_INFO("Debug window enabled - press F3 (engine), F4 (renderer), F5 (input), F6 (assets), F7 (animation), F8 (profiler) or F9 (scene) to open its tabs.");
	}

	void Application::Destroy()
	{
		// Park the render thread first so the GPU is idle before any resources are freed.
		Internal::RendererBackend::Shutdown();

		// Detach layers while the renderer can still answer queries: OnDetach is where a
		// layer frees its GPU resources, and doing that legitimately involves asking for
		// the white texture, a sampler or the current framebuffer.
		Internal::ClearPostedEvents();
		m_LayerStack.Clear();

		// Only now drop the renderer's own resources and state.
		Internal::RendererBackend::Destroy();

		// Free managed assets after the layers that borrow them, but before the audio
		// engine: AudioClips must not outlive the engine that decoded them.
		if (m_AssetManager)
		{
			m_AssetManager->Shutdown();
			delete m_AssetManager;
			m_AssetManager = nullptr;
		}

		Internal::ClearSceneServices();
		Internal::Jobs::Shutdown();

		// Tear down audio after the layers (so their destructors can still stop sounds)
		// but independently of the graphics stack.
		if (m_AudioEngine)
		{
			m_AudioEngine->Shutdown();
			delete m_AudioEngine;
			m_AudioEngine = nullptr;
		}

		// Delete the SceneRenderer before the renderers it references.
		if (m_SceneRenderer)
		{
			delete m_SceneRenderer;
			m_SceneRenderer = nullptr;
		}

		if (m_Renderer3D)
		{
			m_Renderer3D->Shutdown();
			delete m_Renderer3D;
			m_Renderer3D = nullptr;
		}

		if (m_DingoUIContext)
		{
			delete m_DingoUIContext;
			m_DingoUIContext = nullptr;
		}
		// Input's statics survive RequestRestart, and so would a consumed key.
		Internal::InputBackend::ClearConsumed();

		if (m_Renderer2D)
		{
			m_Renderer2D->Shutdown();
			delete m_Renderer2D;
			m_Renderer2D = nullptr;
		}

		if (m_SwapChain)
		{
			m_SwapChain->Destroy();
			delete m_SwapChain;
			m_SwapChain = nullptr;
		}

		if (m_GraphicsContext)
		{
			m_GraphicsContext->Shutdown();
			delete m_GraphicsContext;
			m_GraphicsContext = nullptr;
		}

		// Last: glfwTerminate closes the X connection, which Mesa's X11 swap chain still
		// talks to while it is destroyed (X errors, crashes and hangs on close otherwise).
		if (m_Window)
		{
			Internal::WindowAccess::Shutdown(*m_Window);
			delete m_Window;
			m_Window = nullptr;
		}

		Internal::CacheManager::Shutdown();

		// Posted during OnDetach or by a subsystem's shutdown; a restarted app must not receive them.
		Internal::ClearPostedEvents();
		Internal::ClearEventSubscriptions();

		DE_CORE_INFO("Shut down.");
	}

	void Application::OnEvent(Event& e)
	{
		EventDispatcher dispatcher(e);

		dispatcher.Dispatch<WindowCloseEvent>(DE_BIND_EVENT_FN(Application::OnWindowCloseEvent));
		dispatcher.Dispatch<WindowResizeEvent>(DE_BIND_EVENT_FN(Application::OnWindowResizeEvent));
		dispatcher.Dispatch<WindowFocusEvent>(DE_BIND_EVENT_FN(Application::OnWindowFocusEvent));

		const std::vector<Layer*> layers(m_LayerStack.rbegin(), m_LayerStack.rend());
		for (Layer* layer : layers)
		{
			if (e.Handled)
				break;
			layer->OnEvent(e);
		}
	}

	void Application::Run()
	{
		if (IsHeadless())
			RunHeadless();
		else
			RunWindowed();

		DE_CORE_INFO("Shutting down.");

		// Here rather than in Destroy(): that runs from ~Application, where the derived
		// class is already gone and the call would reach only the empty base hook.
		OnDestroy();
	}

	void Application::RunHeadless()
	{
		const Internal::FrameClock timer;
		auto next = std::chrono::steady_clock::now();
		const Internal::StopSignalGuard signals;

		DE_PROFILE_THREAD("Main");

		while (m_IsRunning)
		{
			if (const char* stop = signals.StopRequest())
			{
				DE_CORE_INFO("Stop requested by {}; closing.", stop);
				Close();
				break;
			}

			DE_PROFILE_FRAME();
			DE_PROFILE_SCOPE("Application::Run");

			const double frameStart = timer.Seconds();
			m_DeltaTime = static_cast<float>(frameStart - m_LastFrameTime);
			m_LastFrameTime = frameStart;

			if (m_AudioEngine)
				m_AudioEngine->Update();

			if (m_AssetManager)
			{
				DE_PROFILE_SCOPE("AssetManager::Update");
				m_AssetManager->Update(m_DeltaTime);
			}
			Internal::DeliverPostedEvents(m_LayerStack);

			Internal::UpdateLayers(m_LayerStack, m_DeltaTime);

			m_FrameTimings = {};
			m_FrameTimings.FrameMs = m_DeltaTime * 1000.0f;
			m_FrameTimings.UpdateMs = static_cast<float>((timer.Seconds() - frameStart) * 1000.0);

			RunPostExecutionCallbacks();

			// Nothing presents, so nothing paces the loop: sleep to a running deadline instead of
			// spinning, so the coarse Windows timer evens out to the target rate on average.
			next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float>(k_PacedUpdateInterval));
			const auto now = std::chrono::steady_clock::now();
			if (next < now)
				next = now;
			else if (m_IsRunning)
				std::this_thread::sleep_until(next);
		}
	}

	void Application::RunWindowed()
	{
		const Internal::FrameClock timer;
		double lastWaitEnd = 0.0;
		bool snapshotInput = true;
		bool renderedOnce = false;
		uint32_t minimizedUpdates = 0;
		float minimizedTime = 0.0f;

		// The first frame renders even without focus, so a window that opens unfocused isn't blank.
		const auto shouldUpdate = [&]()
		{
			return (!renderedOnce && !m_Minimized) || m_Params.UpdateInBackground || (!m_Minimized && m_Focused);
		};

		const Internal::StopSignalGuard signals;

		DE_PROFILE_THREAD("Main");

		while (m_IsRunning)
		{
			if (const char* stop = signals.StopRequest())
			{
				DE_CORE_INFO("Stop requested by {}; closing.", stop);
				Close();
				break;
			}

			DE_PROFILE_FRAME();
			DE_PROFILE_SCOPE("Application::Run");

			const double time = timer.Seconds();
			m_DeltaTime = static_cast<float>(time - m_LastFrameTime);
			m_LastFrameTime = time;

			const bool resuming = !snapshotInput;

			// On the update path the wait for the render thread comes before the poll, not in BeginFrame
			// after it, so a frame's input isn't stale by the length of that wait.
			double earlyWait = 0.0;
			if (shouldUpdate() && !m_Minimized)
			{
				DE_PROFILE_SCOPE("Renderer::WaitForFrame");
				const double earlyWaitStart = timer.Seconds();
				Internal::RendererBackend::WaitForFrame();
				earlyWait = timer.Seconds() - earlyWaitStart;
			}

			// Snapshotted once after each round of OnUpdate, before the next poll, so every edge
			// reaches exactly one OnUpdate: the first one after a pause sees what changed during it.
			if (snapshotInput)
				Input::Update();
			Input::UpdateRumble();

			if (!shouldUpdate())
			{
				Internal::WindowAccess::WaitEvents(*m_Window, k_PausedWaitTimeout);
			}
			else if (m_Minimized)
			{
				// No swap-chain image to render into: pace the updates instead of spinning, often
				// enough that a game's networking keeps answering.
				Internal::WindowAccess::WaitEvents(*m_Window, k_PacedUpdateInterval - (timer.Seconds() - lastWaitEnd));
				lastWaitEnd = timer.Seconds();
			}
			else
			{
				Internal::WindowAccess::Update(*m_Window);
			}

			if (m_AudioEngine)
				m_AudioEngine->Update(); // reap finished one-shots

			snapshotInput = shouldUpdate();
			if (!snapshotInput)
			{
				m_FrameTimings = {};
				m_LastFrameTime = timer.Seconds(); // a paused stretch is not a frame delta
				Internal::DeliverPostedEvents(m_LayerStack);
				RunPostExecutionCallbacks();
				continue;
			}

			if (resuming)
			{
				m_LastFrameTime = timer.Seconds(); // nor is the wait for the event that ended it
				Input::Resume();
			}

			const bool render = !m_Minimized;
			const double waitStart = timer.Seconds();
			{
				DE_PROFILE_SCOPE("Renderer::BeginFrame");
				if (render)
					Internal::RendererBackend::BeginFrame();
				else
					Internal::RendererBackend::SkipFrame();
			}
			const double updateStart = timer.Seconds();

			if (render && minimizedUpdates > 0)
			{
				DE_CORE_INFO("Window restored: layers updated {} times over {:.1f} s while it was minimized.", minimizedUpdates, minimizedTime);
				minimizedUpdates = 0;
				minimizedTime = 0.0f;
			}

			// After BeginFrame or SkipFrame: the render thread is parked until the next EndFrame,
			// so the GPU work in here (texture uploads, shader recompiles) can't race its
			// garbage-collection/present pass on the NVRHI device.
			if (m_AssetManager)
			{
				DE_PROFILE_SCOPE("AssetManager::Update");
				m_AssetManager->Update(m_DeltaTime); // finalize async loads, poll hot-reload
			}
			Internal::DeliverPostedEvents(m_LayerStack);

			const double dingoUIBeginStart = timer.Seconds();
			BeginDingoUIFrame();
			const double dingoUIBeginMs = (timer.Seconds() - dingoUIBeginStart) * 1000.0;

			Internal::UpdateLayers(m_LayerStack, m_DeltaTime);

			const double dingoUIStart = timer.Seconds();
			if (m_DingoUIContext)
				m_DingoUIContext->EndFrame(render);
			const double uiStart = timer.Seconds();

			if (render)
			{
				if (m_ImGuiLayer)
				{
					DE_PROFILE_SCOPE("ImGui");
					Renderer::BeginGpuTimer("ImGui");
					m_ImGuiLayer->Begin();

					if (m_Params.EnableImGui)
					{
						for (Layer* layer : m_LayerStack)
						{
							DE_PROFILE_SCOPE_TEXT("Layer::OnImGuiRender", layer->GetName());
							layer->OnImGuiRender();
						}
					}

					if (m_Params.EnableDebugOverlays)
						RenderDebugOverlays();

					m_ImGuiLayer->End();
					Renderer::EndGpuTimer();
				}

				DE_PROFILE_SCOPE("Renderer::EndFrame");
				Internal::RendererBackend::EndFrame();
				renderedOnce = true;
			}
			else
			{
				++minimizedUpdates;
				minimizedTime += m_DeltaTime;
			}

			const double frameEnd = timer.Seconds();
			m_FrameTimings.FrameMs = m_DeltaTime * 1000.0f;
			m_FrameTimings.WaitMs = static_cast<float>((earlyWait + updateStart - waitStart) * 1000.0);
			m_FrameTimings.DingoUIMs = static_cast<float>(dingoUIBeginMs + (uiStart - dingoUIStart) * 1000.0);
			m_FrameTimings.UpdateMs = static_cast<float>((dingoUIStart - updateStart) * 1000.0 - dingoUIBeginMs);
			m_FrameTimings.UIMs = static_cast<float>((frameEnd - uiStart) * 1000.0);

			RunPostExecutionCallbacks();
		}
	}

	void Application::BeginDingoUIFrame()
	{
		const bool imguiBlocks = m_ImGuiLayer && m_ImGuiLayer->BlocksGameInput();
		const bool imguiMouse = imguiBlocks && m_ImGuiLayer->WantsMouse();
		const bool imguiKeyboard = imguiBlocks && m_ImGuiLayer->WantsKeyboard();
		// ImGui's capture flags come from its last NewFrame, a frame behind these presses; the
		// events were already marked Handled, and this hides the polled state from the game too.
		if (imguiMouse || imguiKeyboard)
			Internal::InputBackend::ConsumeNewPresses(imguiMouse, imguiKeyboard);

		if (!m_DingoUIContext)
			return;

		Internal::UIInputState input;
		input.ViewportSize = { static_cast<float>(m_Window->GetWidth()), static_cast<float>(m_Window->GetHeight()) };
		input.PointerPosition = Input::GetMousePosition();
		input.Scroll = Input::GetMouseScrollDelta();
		for (uint32_t button = 0; button < Internal::UIInputState::k_PointerButtonCount; ++button)
		{
			const MouseButton mouseButton = static_cast<MouseButton>(button);
			// A press the UI took reads as up to Input until released, yet the UI follows it to the end.
			input.PointerDown[button] = Internal::InputBackend::IsMouseButtonDownUnconsumed(mouseButton);
			input.PointerPressed[button] = Input::IsMouseButtonPressed(mouseButton);
			input.PointerReleased[button] = Internal::InputBackend::IsMouseButtonReleasedUnconsumed(mouseButton);
		}
		input.PointerAvailable = !imguiMouse && Input::GetCursorMode() != CursorMode::Locked;
		input.KeyboardAvailable = !imguiKeyboard;
		if (m_Params.DingoUI.Nav.Enabled)
			Internal::ReadNavInput(input.Nav, input.KeyboardAvailable, m_Params.DingoUI.Nav, Internal::FindNavGamepad());
		if (input.KeyboardAvailable)
			Internal::ReadTextInput(input);
		input.DeltaTime = m_DeltaTime;
		m_DingoUIContext->BeginFrame(input);
	}

	void Application::RunPostExecutionCallbacks()
	{
		// Drain into a local: a callback is free to SubmitPostExecution (RequestRestart
		// already is one), which would push into the vector being iterated - dangling the
		// iterator on a reallocation - and the clear() would then drop the new entry
		// anyway. Whatever a callback submits runs on the next frame instead.
		m_DrainingPostExecution.swap(m_PostExecutionCallbacks);
		for (const auto& callback : m_DrainingPostExecution)
		{
			callback();
		}
		m_DrainingPostExecution.clear();
	}

	void Application::RenderDebugOverlays()
	{
		// One tabbed debug window: F3 = Engine, F4 = Renderer, F5 = Input, F6 = Assets,
		// F7 = Animation, F8 = Profiler, F9 = Scene.
		// A key opens the window on its tab (or switches to it); the active tab's key
		// closes it.
		Internal::DebugTab request = Internal::DebugTab::None;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F3))
			request = Internal::DebugTab::Engine;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F4))
			request = Internal::DebugTab::Renderer;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F5))
			request = Internal::DebugTab::Input;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F6))
			request = Internal::DebugTab::Assets;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F7))
			request = Internal::DebugTab::Animation;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F8))
			request = Internal::DebugTab::Profiler;
		if (Internal::InputBackend::IsKeyPressedUnconsumed(Key::F9))
			request = Internal::DebugTab::Scene;

		if (request != Internal::DebugTab::None)
		{
			if (m_ShowDebugWindow && m_ActiveDebugTab == request)
			{
				m_ShowDebugWindow = false;
				m_PendingDebugTab = Internal::DebugTab::None;
			}
			else
			{
				m_ShowDebugWindow = true;
				m_PendingDebugTab = request;
			}
		}

		if (m_ShowDebugWindow)
		{
			// Keep requesting the pending tab until the window reports it active --
			// ImGui applies a programmatic tab selection one frame late.
			m_ActiveDebugTab = Internal::DebugWindow(&m_ShowDebugWindow, m_PendingDebugTab);
			if (m_ActiveDebugTab == m_PendingDebugTab)
				m_PendingDebugTab = Internal::DebugTab::None;
		}
	}

	void Application::PushLayer(Layer* layer)
	{
		m_LayerStack.PushLayer(layer);
		layer->OnAttach();
	}

	void Application::PushOverlay(Layer* overlay)
	{
		m_LayerStack.PushOverlay(overlay);
		overlay->OnAttach();
	}

	bool Application::IsCrashReportingAvailable()
	{
#ifdef DE_CRASH_REPORTING
		return true;
#else
		return false;
#endif
	}

	bool Application::SetCrashReportingEnabled(bool enabled)
	{
		return Internal::CrashReporter::SetEnabled(enabled);
	}

	bool Application::IsCrashReportingEnabled()
	{
		return Internal::CrashReporter::IsEnabled();
	}

	void Application::Close()
	{
		m_IsRunning = false;
	}

	void Application::RequestRestart(GraphicsAPI api)
	{
		s_PendingRestart = true;
		s_PendingRestartAPI = api;
		SubmitPostExecution([]() { Application::Get().Close(); });
	}

	bool Application::OnWindowCloseEvent(WindowCloseEvent& e)
	{
		DE_CORE_INFO("Window close requested.");
		m_IsRunning = false; // Stop the application loop
		return true;
	}

	bool Application::OnWindowResizeEvent(WindowResizeEvent& e)
	{
		// This runs on the main thread while the render thread may be presenting; the
		// actual swap-chain recreation happens on the render thread at a safe point.
		m_Minimized = e.GetWidth() == 0 || e.GetHeight() == 0;
		Internal::RendererBackend::QueueResize(e.GetWidth(), e.GetHeight());
		return false; // let layers react to the new size too
	}

	bool Application::OnWindowFocusEvent(WindowFocusEvent& e)
	{
		m_Focused = e.IsFocused();
		return false;
	}

}
