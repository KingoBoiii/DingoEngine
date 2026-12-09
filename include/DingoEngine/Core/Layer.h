#pragma once

#include "DingoEngine/Events/Event.h"

namespace Dingo
{

	/// Where game code lives: subclass it, override the hooks you need and hand it to
	/// Application::PushLayer or PushOverlay. The Application owns the layer from then on and
	/// deletes it at teardown. Layers update in push order, overlays after them; events go the
	/// other way, overlays first. All hooks run on the main thread.
	class Layer
	{
	public:
		/// name is a debug name only; the profiler shows it beside the layer's zones.
		Layer(const std::string& name);
		/// Deleted by the Application after OnDetach; never delete a pushed layer yourself.
		virtual ~Layer() = default;

	public:
		/// Called inside PushLayer or PushOverlay, once the layer is on the stack. Push from
		/// Application::OnInitialize, when the window, renderers, audio and assets are live.
		virtual void OnAttach() {}
		/// Called once when the Application shuts down, before the layer is deleted and while the
		/// renderer still answers queries. Free GPU resources here, not in the destructor.
		virtual void OnDetach() {}
		/// Called once per frame with the seconds since the previous frame. Not called while the
		/// app is paused in the background (see ApplicationParams::UpdateInBackground).
		virtual void OnUpdate(float deltaTime) {}
		/// Called once per frame after every layer's and overlay's OnUpdate, in the same order, with
		/// the same deltaTime. Use it for work that needs this frame's updates done, such as flushing
		/// network sends (layers pushed after the flushing one send from OnUpdate, or they leave a frame
		/// late). Not called while the app is paused in the background.
		virtual void OnLateUpdate(float deltaTime) {}
		/// Receives window, key, mouse and gamepad events, and the events handed to PostEvent. Set
		/// e.Handled to stop a window or input event from reaching the layers below (posted events
		/// reach every layer); EventDispatcher routes by type.
		virtual void OnEvent(Event& e) {}
		/// Draw immediate-mode UI (DingoEngine/UI/UI.h) here. EnableImGui must be enabled for this
		/// to be called.
		virtual void OnImGuiRender() {}

		/// The debug name given at construction.
		const std::string& GetName() const { return m_Name; }

	private:
		std::string m_Name;
	};

}
