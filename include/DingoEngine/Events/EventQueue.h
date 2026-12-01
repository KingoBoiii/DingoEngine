#pragma once
#include "DingoEngine/Events/Event.h"

#include <memory>

namespace Dingo
{

	/// Queues event for every layer's OnEvent; callable from any thread. The main thread delivers
	/// queued events in posting order after AssetManager::Update and after the layers' OnUpdate,
	/// ignoring Event::Handled. An event posted while the queue is delivered waits for the next
	/// delivery. While the app is paused in the background the queue is delivered once per loop
	/// iteration. Events still queued when the Application shuts down are dropped.
	void PostEvent(std::unique_ptr<Event> event);

}
