#include "depch.h"
#include "DingoEngine/Events/PostedEvents.h"
#include "DingoEngine/Core/Layer.h"

#include <atomic>
#include <mutex>
#include <vector>

namespace Dingo
{

	namespace
	{
		struct Subscription
		{
			Internal::EventSubscription Id = 0;
			EventTypeId Type = nullptr;
			std::function<void(Event&)> Handler;
			std::atomic<bool> Active{ true };
		};

		struct EventQueueState
		{
			std::mutex QueueMutex;
			std::vector<std::unique_ptr<Event>> Queue;

			std::mutex SubscriptionMutex;
			std::vector<std::shared_ptr<Subscription>> Subscriptions;
			Internal::EventSubscription NextSubscription = 1;
		};

		EventQueueState& State()
		{
			static EventQueueState state;
			return state;
		}
	}

	void PostEvent(std::unique_ptr<Event> event)
	{
		if (!event)
			return;
		EventQueueState& state = State();
		std::lock_guard lock(state.QueueMutex);
		state.Queue.push_back(std::move(event));
	}

	namespace Internal
	{

		EventSubscription SubscribeEvent(EventTypeId type, std::function<void(Event&)> handler)
		{
			if (!type || !handler)
				return 0;
			auto subscription = std::make_shared<Subscription>();
			subscription->Type = type;
			subscription->Handler = std::move(handler);
			EventQueueState& state = State();
			std::lock_guard lock(state.SubscriptionMutex);
			subscription->Id = state.NextSubscription++;
			state.Subscriptions.push_back(subscription);
			return subscription->Id;
		}

		void Unsubscribe(EventSubscription subscription)
		{
			EventQueueState& state = State();
			std::lock_guard lock(state.SubscriptionMutex);
			std::erase_if(state.Subscriptions, [subscription](const std::shared_ptr<Subscription>& entry)
			{
				if (entry->Id != subscription)
					return false;
				entry->Active = false;
				return true;
			});
		}

		void DeliverPostedEvents(LayerStack& layers)
		{
			EventQueueState& state = State();
			std::vector<std::unique_ptr<Event>> draining;
			{
				std::lock_guard lock(state.QueueMutex);
				draining.swap(state.Queue);
			}
			if (draining.empty())
				return;

			// A snapshot, so a handler may subscribe or unsubscribe without invalidating the walk.
			std::vector<std::shared_ptr<Subscription>> subscriptions;
			{
				std::lock_guard lock(state.SubscriptionMutex);
				subscriptions = state.Subscriptions;
			}

			for (const std::unique_ptr<Event>& event : draining)
			{
				const EventTypeId type = event->GetTypeId();
				for (const std::shared_ptr<Subscription>& subscription : subscriptions)
				{
					if (subscription->Type == type && subscription->Active)
						subscription->Handler(*event);
				}

				for (auto it = layers.rbegin(); it != layers.rend(); ++it)
				{
					event->Handled = false;
					(*it)->OnEvent(*event);
				}
			}
		}

		void ClearPostedEvents()
		{
			std::vector<std::unique_ptr<Event>> dropped;
			EventQueueState& state = State();
			std::lock_guard lock(state.QueueMutex);
			dropped.swap(state.Queue);
		}

		void ClearEventSubscriptions()
		{
			EventQueueState& state = State();
			std::lock_guard lock(state.SubscriptionMutex);
			for (const std::shared_ptr<Subscription>& subscription : state.Subscriptions)
				subscription->Active = false;
			state.Subscriptions.clear();
		}

	}

}
