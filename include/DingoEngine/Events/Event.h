#pragma once
#include "DingoEngine/Common.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <sstream>

namespace Dingo
{

	/// Concrete type of a built-in window or input Event, returned by GetEventType(). Every event
	/// type declared outside the engine's Events folder returns Custom; tell those apart by
	/// Event::GetTypeId().
	enum class EventType
	{
		None = 0,
		WindowClose, WindowResize, WindowFocus,
		KeyPressed, KeyReleased,
		MouseButtonPressed, MouseButtonReleased,
		MouseMoved, MouseScrolled,
		GamepadConnected, GamepadDisconnected,
		KeyTyped,
		/// An event type declared with DE_CUSTOM_EVENT_CLASS, outside the built-in set.
		Custom
	};

	/// Identity of one event class, unique per class within a run; compare with ==. It is an
	/// address, so never store it or send it to another process.
	using EventTypeId = const void*;

	/// Bit flags that group event types; one event can be in several (see Event::IsInCategory).
	enum class EventCategory : uint32_t
	{
		None		= 0,
		Window		= DE_BIT(0),
		Input		= DE_BIT(1),
		Keyboard	= DE_BIT(2),
		Mouse		= DE_BIT(3),
		MouseButton	= DE_BIT(4),
		Gamepad		= DE_BIT(5)
	};

	/// Union of two category masks.
	constexpr EventCategory operator|(EventCategory a, EventCategory b) { return EventCategory(uint32_t(a) | uint32_t(b)); }
	/// Intersection of two category masks; compare against EventCategory::None.
	constexpr EventCategory operator&(EventCategory a, EventCategory b) { return EventCategory(uint32_t(a) & uint32_t(b)); }

// The tag is not const: the linker may merge identical read-only data (COMDAT folding), which
// would give two classes one id.
/// Declares GetStaticTypeId() and GetTypeId() for an Event subclass: one id per class, with no
/// list to register it in.
#define DE_EVENT_CLASS_ID() inline static char s_EventTypeTag = 0;\
								static ::Dingo::EventTypeId GetStaticTypeId() { return &s_EventTypeTag; }\
								virtual ::Dingo::EventTypeId GetTypeId() const override { return GetStaticTypeId(); }

/// Declares the type id, GetEventType() (EventType::Custom) and GetName() (the class name) for an
/// event type a layer or game adds; pair it with DE_EVENT_CLASS_CATEGORY.
#define DE_CUSTOM_EVENT_CLASS(name) DE_EVENT_CLASS_ID()\
								virtual ::Dingo::EventType GetEventType() const override { return ::Dingo::EventType::Custom; }\
								virtual const char* GetName() const override { return #name; }

/// Declares the type id, GetStaticType(), GetEventType() and GetName() for a built-in Event
/// subclass of that EventType.
#define DE_EVENT_CLASS_TYPE(type) DE_EVENT_CLASS_ID()\
								static ::Dingo::EventType GetStaticType() { return ::Dingo::EventType::type; }\
								virtual ::Dingo::EventType GetEventType() const override { return GetStaticType(); }\
								virtual const char* GetName() const override { return #type; }

/// Declares GetCategoryFlags() for an Event subclass; pass EventCategory names joined with |.
#define DE_EVENT_CLASS_CATEGORY(category) virtual ::Dingo::EventCategory GetCategoryFlags() const override { using enum ::Dingo::EventCategory; return category; }

	/// Base class of everything a Layer receives in OnEvent. The window raises its events on the main
	/// thread while polling; they reach the layers top-down (overlays first) until one is Handled.
	/// Events handed to PostEvent are queued and reach every layer at fixed points in the frame.
	/// An event only lives for the duration of the call, so copy what you need out of it. Its
	/// payload holds values or never-reused ids, never pointers: a posted event is delivered later,
	/// when what a pointer named may be gone.
	class Event
	{
	public:
		/// Frees the event through the base pointer.
		virtual ~Event() = default;

		/// True once a handler consumed the event; layers below it no longer receive it. A posted
		/// event ignores it and reaches every layer.
		bool Handled = false;

		/// The concrete built-in type, or EventType::Custom; compare with a class's GetStaticType()
		/// or use EventDispatcher.
		virtual EventType GetEventType() const = 0;
		/// The class's id from DE_EVENT_CLASS_TYPE or DE_CUSTOM_EVENT_CLASS; nullptr for a class
		/// declared without either.
		virtual EventTypeId GetTypeId() const { return nullptr; }
		/// The event type's name, e.g. "KeyPressed"; for logging.
		virtual const char* GetName() const = 0;
		/// The EventCategory bits this event belongs to, OR-ed together.
		virtual EventCategory GetCategoryFlags() const = 0;
		/// Text for logging; defaults to GetName() and most events add their payload.
		virtual std::string ToString() const { return GetName(); }

		/// True if the event has any of the bits in category.
		bool IsInCategory(EventCategory category) const
		{
			return (GetCategoryFlags() & category) != EventCategory::None;
		}
	};

	/// Routes one Event to a handler by type. Make one per OnEvent call and Dispatch each type you
	/// handle; it only holds a reference to the event.
	class EventDispatcher
	{
	public:
		/// Wraps the event to route; it must outlive the dispatcher.
		EventDispatcher(Event& event)
			: m_Event(event)
		{}

		/// Calls func(T&) when the event is a T and returns true; returns false (func not called)
		/// otherwise. func returns bool, and a true result sets Event::Handled. Never clears it.
		template<typename T, typename F>
		bool Dispatch(const F& func)
		{
			bool matches = false;
			if constexpr (requires { T::GetStaticTypeId(); })
				matches = m_Event.GetTypeId() == T::GetStaticTypeId();
			else
				matches = m_Event.GetEventType() == T::GetStaticType();
			if (matches)
			{
				m_Event.Handled |= func(static_cast<T&>(m_Event));
				return true;
			}
			return false;
		}
	private:
		Event& m_Event;
	};

	/// Writes Event::ToString().
	inline std::ostream& operator<<(std::ostream& os, const Event& e)
	{
		return os << e.ToString();
	}

}
