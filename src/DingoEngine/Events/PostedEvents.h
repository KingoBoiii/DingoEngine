#pragma once
#include "DingoEngine/Events/Event.h"
#include "DingoEngine/Events/EventQueue.h"
#include "DingoEngine/Core/LayerStack.h"

#include <cstdint>
#include <functional>

namespace Dingo::Internal
{

	// 0 is never a live subscription.
	using EventSubscription = uint64_t;

	// Handlers run on the main thread during DeliverPostedEvents, before the layers. Unsubscribe on
	// the main thread; once it returns the handler is not called again.
	EventSubscription SubscribeEvent(EventTypeId type, std::function<void(Event&)> handler);
	void Unsubscribe(EventSubscription subscription);

	template<typename T>
	EventSubscription Subscribe(std::function<void(T&)> handler)
	{
		return SubscribeEvent(T::GetStaticTypeId(), [handler = std::move(handler)](Event& e) { handler(static_cast<T&>(e)); });
	}

	// Main thread; the render thread may still be presenting (the paused-path drain skips BeginFrame). Delivers what was queued before the call; events posted
	// meanwhile wait for the next call.
	void DeliverPostedEvents(LayerStack& layers);

	// One frame's layer pass: every OnUpdate, DeliverPostedEvents, then every OnLateUpdate.
	void UpdateLayers(LayerStack& layers, float deltaTime);

	void ClearPostedEvents();
	void ClearEventSubscriptions();

}
