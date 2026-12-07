#pragma once
#include "DingoEngine/Windowing/Window.h"

namespace Dingo::Internal
{

	struct WindowAccess
	{
		static Window* Create(const WindowParams& params) { return new Window(params); }
		static void Initialize(Window& window) { window.Initialize(); }
		static void Shutdown(Window& window) { window.Shutdown(); }
		static void Update(Window& window) { window.Update(); }
		static void WaitEvents(Window& window, double timeoutSeconds) { window.WaitEvents(timeoutSeconds); }
		static void SetEventCallback(Window& window, const Window::EventCallbackFn& callback) { window.SetEventCallback(callback); }
		static void SetVSyncCallback(Window& window, std::function<void(bool)> callback) { window.SetVSyncCallback(std::move(callback)); }
		static void SetHdrOutputCallback(Window& window, std::function<void(const HdrOutputSettings&)> callback) { window.SetHdrOutputCallback(std::move(callback)); }
		static GLFWwindow* NativeHandle(const Window& window) { return window.GetNativeWindowHandle(); }
		static void SetVSyncForcedOff(Window& window, bool forcedOff) { window.m_VSyncForcedOff = forcedOff; }
		static bool IsVSyncForcedOff(const Window& window) { return window.m_VSyncForcedOff; }
		static void SetDisplayRequest(Window& window, const std::optional<WindowParams>& request) { window.m_DisplayRequest = request; }
		static std::optional<WindowParams>& DisplayRequest(Window& window) { return window.m_DisplayRequest; }
		static const std::optional<WindowParams>& DisplayRequest(const Window& window) { return window.m_DisplayRequest; }
	};

}
