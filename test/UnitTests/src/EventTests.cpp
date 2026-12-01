#include <doctest/doctest.h>

#include "DingoEngine/Core/Layer.h"
#include "DingoEngine/Events/EventQueue.h"
#include "DingoEngine/Events/KeyEvents.h"
#include "DingoEngine/Events/WindowEvents.h"
#include "DingoEngine/Events/PostedEvents.h"

#include <string>
#include <thread>
#include <vector>

using namespace Dingo;

namespace
{
	class FirstTestEvent : public Event
	{
	public:
		explicit FirstTestEvent(int value) : Value(value) {}
		int Value;

		DE_CUSTOM_EVENT_CLASS(FirstTestEvent)
		DE_EVENT_CLASS_CATEGORY(None)
	};

	class SecondTestEvent : public Event
	{
	public:
		explicit SecondTestEvent(int value) : Value(value) {}
		int Value;

		DE_CUSTOM_EVENT_CLASS(SecondTestEvent)
		DE_EVENT_CLASS_CATEGORY(None)
	};

	class ThirdTestEvent : public Event
	{
	public:
		DE_CUSTOM_EVENT_CLASS(ThirdTestEvent)
		DE_EVENT_CLASS_CATEGORY(Window)
	};

	class RecordingLayer : public Layer
	{
	public:
		RecordingLayer(const std::string& name, std::vector<std::string>& log, bool handles)
			: Layer(name), m_Log(log), m_Handles(handles)
		{}

		void OnEvent(Event& e) override
		{
			EventDispatcher dispatcher(e);
			dispatcher.Dispatch<FirstTestEvent>([this](FirstTestEvent& event)
			{
				m_Log.push_back(GetName() + ":first" + std::to_string(event.Value));
				return m_Handles;
			});
			dispatcher.Dispatch<SecondTestEvent>([this](SecondTestEvent& event)
			{
				m_Log.push_back(GetName() + ":second" + std::to_string(event.Value));
				return m_Handles;
			});
		}

	private:
		std::vector<std::string>& m_Log;
		bool m_Handles;
	};

	struct EventTestReset
	{
		EventTestReset() { Internal::ClearPostedEvents(); Internal::ClearEventSubscriptions(); }
		~EventTestReset() { Internal::ClearPostedEvents(); Internal::ClearEventSubscriptions(); }
	};
}

TEST_SUITE("Events")
{
	TEST_CASE("every event class has its own type id")
	{
		const std::vector<EventTypeId> ids = {
			FirstTestEvent::GetStaticTypeId(), SecondTestEvent::GetStaticTypeId(), ThirdTestEvent::GetStaticTypeId(),
			WindowResizeEvent::GetStaticTypeId(), WindowCloseEvent::GetStaticTypeId(), WindowFocusEvent::GetStaticTypeId(),
			KeyPressedEvent::GetStaticTypeId(), KeyReleasedEvent::GetStaticTypeId(), KeyTypedEvent::GetStaticTypeId()
		};
		for (size_t i = 0; i < ids.size(); ++i)
		{
			CHECK(ids[i] != nullptr);
			for (size_t j = i + 1; j < ids.size(); ++j)
				CHECK(ids[i] != ids[j]);
		}

		FirstTestEvent first(1);
		const Event& base = first;
		CHECK(base.GetTypeId() == FirstTestEvent::GetStaticTypeId());
		CHECK(base.GetEventType() == EventType::Custom);
		CHECK(std::string(base.GetName()) == "FirstTestEvent");
		CHECK(WindowResizeEvent(1, 1).GetTypeId() == WindowResizeEvent::GetStaticTypeId());
		CHECK(ThirdTestEvent().IsInCategory(EventCategory::Window));
	}

	TEST_CASE("Dispatch matches only its own type")
	{
		FirstTestEvent first(7);
		int firstCalls = 0;
		int secondCalls = 0;
		int resizeCalls = 0;

		EventDispatcher dispatcher(first);
		CHECK(dispatcher.Dispatch<FirstTestEvent>([&](FirstTestEvent& e) { firstCalls += e.Value; return false; }));
		CHECK_FALSE(dispatcher.Dispatch<SecondTestEvent>([&](SecondTestEvent&) { ++secondCalls; return true; }));
		CHECK_FALSE(dispatcher.Dispatch<WindowResizeEvent>([&](WindowResizeEvent&) { ++resizeCalls; return true; }));
		CHECK(firstCalls == 7);
		CHECK(secondCalls == 0);
		CHECK(resizeCalls == 0);
		CHECK_FALSE(first.Handled);

		WindowResizeEvent resize(640, 480);
		EventDispatcher resizeDispatcher(resize);
		CHECK_FALSE(resizeDispatcher.Dispatch<FirstTestEvent>([&](FirstTestEvent&) { ++firstCalls; return true; }));
		CHECK_FALSE(resizeDispatcher.Dispatch<WindowCloseEvent>([&](WindowCloseEvent&) { return true; }));
		CHECK(resizeDispatcher.Dispatch<WindowResizeEvent>([&](WindowResizeEvent& e) { resizeCalls += int(e.GetWidth()); return true; }));
		CHECK(resizeCalls == 640);
		CHECK(firstCalls == 7);
		CHECK(resize.Handled);
	}

	TEST_CASE("a posted event reaches every layer and subscriber once, in order")
	{
		EventTestReset reset;
		std::vector<std::string> log;
		Internal::LayerStack layers;
		layers.PushLayer(new RecordingLayer("bottom", log, true));
		layers.PushOverlay(new RecordingLayer("top", log, true));

		const Internal::EventSubscription subscription = Internal::Subscribe<FirstTestEvent>([&](FirstTestEvent& e)
		{
			log.push_back("sub:first" + std::to_string(e.Value));
		});
		CHECK(subscription != 0);

		PostEvent(std::make_unique<FirstTestEvent>(1));
		PostEvent(std::make_unique<SecondTestEvent>(2));
		PostEvent(std::make_unique<FirstTestEvent>(3));
		Internal::DeliverPostedEvents(layers);

		const std::vector<std::string> expected = {
			"sub:first1", "top:first1", "bottom:first1",
			"top:second2", "bottom:second2",
			"sub:first3", "top:first3", "bottom:first3"
		};
		CHECK(log == expected);

		log.clear();
		Internal::DeliverPostedEvents(layers);
		CHECK(log.empty());

		Internal::Unsubscribe(subscription);
		PostEvent(std::make_unique<FirstTestEvent>(4));
		Internal::DeliverPostedEvents(layers);
		CHECK(log == std::vector<std::string>{ "top:first4", "bottom:first4" });

		layers.Clear();
	}

	TEST_CASE("an event posted during delivery waits for the next one")
	{
		EventTestReset reset;
		Internal::LayerStack layers;
		std::vector<int> seen;
		Internal::Subscribe<FirstTestEvent>([&](FirstTestEvent& e)
		{
			seen.push_back(e.Value);
			if (e.Value == 1)
				PostEvent(std::make_unique<FirstTestEvent>(2));
		});

		PostEvent(std::make_unique<FirstTestEvent>(1));
		Internal::DeliverPostedEvents(layers);
		CHECK(seen == std::vector<int>{ 1 });
		Internal::DeliverPostedEvents(layers);
		CHECK(seen == std::vector<int>{ 1, 2 });
	}

	TEST_CASE("an event posted from another thread arrives at the next delivery")
	{
		EventTestReset reset;
		Internal::LayerStack layers;
		std::vector<int> seen;
		Internal::Subscribe<SecondTestEvent>([&](SecondTestEvent& e) { seen.push_back(e.Value); });

		std::thread worker([]
		{
			for (int i = 0; i < 100; ++i)
				PostEvent(std::make_unique<SecondTestEvent>(i));
		});
		worker.join();
		CHECK(seen.empty());

		Internal::DeliverPostedEvents(layers);
		REQUIRE(seen.size() == 100);
		for (int i = 0; i < 100; ++i)
			CHECK(seen[i] == i);
	}

	TEST_CASE("clearing drops queued events and subscriptions")
	{
		EventTestReset reset;
		Internal::LayerStack layers;
		int calls = 0;
		Internal::Subscribe<FirstTestEvent>([&](FirstTestEvent&) { ++calls; });
		PostEvent(std::make_unique<FirstTestEvent>(1));
		Internal::ClearPostedEvents();
		Internal::DeliverPostedEvents(layers);
		CHECK(calls == 0);

		Internal::ClearEventSubscriptions();
		PostEvent(std::make_unique<FirstTestEvent>(2));
		Internal::DeliverPostedEvents(layers);
		CHECK(calls == 0);
	}

	TEST_CASE("a layer pushed during posted-event delivery does not break the walk")
	{
		EventTestReset reset;
		std::vector<std::string> log;
		Internal::LayerStack layers;

		class PushingLayer : public Layer
		{
		public:
			PushingLayer(Internal::LayerStack& stack, std::vector<std::string>& log)
				: Layer("pusher"), m_Stack(stack), m_Log(log)
			{}

			void OnEvent(Event& e) override
			{
				if (e.GetTypeId() != FirstTestEvent::GetStaticTypeId())
					return;
				m_Log.push_back("pusher");
				if (!m_Pushed)
				{
					m_Pushed = true;
					for (int i = 0; i < 64; ++i)
						m_Stack.PushLayer(new RecordingLayer("extra" + std::to_string(i), m_Log, false));
				}
			}

		private:
			Internal::LayerStack& m_Stack;
			std::vector<std::string>& m_Log;
			bool m_Pushed = false;
		};

		layers.PushLayer(new RecordingLayer("bottom", log, false));
		layers.PushOverlay(new PushingLayer(layers, log));

		PostEvent(std::make_unique<FirstTestEvent>(1));
		Internal::DeliverPostedEvents(layers);
		CHECK(log == std::vector<std::string>{ "pusher", "bottom:first1" });

		layers.Clear();
	}
}
