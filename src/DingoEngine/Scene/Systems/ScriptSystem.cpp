#include "depch.h"
#include "DingoEngine/Scene/Systems/ScriptSystem.h"

#include "DingoEngine/Scene/Entity.h"
#include "DingoEngine/Scene/ScriptableEntity.h"
#include "DingoEngine/Scene/Systems/HierarchySystem.h"

#include <algorithm>

namespace Dingo
{

	namespace Internal
	{

		namespace
		{
			struct CallScope
			{
				uint32_t& Depth;
				explicit CallScope(uint32_t& depth) : Depth(depth) { ++Depth; }
				~CallScope() { --Depth; }
			};
		}

		struct ScriptSystem::IterScope
		{
			const ScriptSystem& System;
			explicit IterScope(const ScriptSystem& system) : System(system) { ++System.m_IterDepth; }
			~IterScope()
			{
				if (--System.m_IterDepth == 0)
					System.Compact();
			}
		};

		ScriptSystem::ScriptSystem(const entt::registry& registry)
			: m_Registry(registry)
		{
		}

		ScriptSystem::~ScriptSystem() = default;

		ScriptSystem::Slot* ScriptSystem::FindSlot(entt::entity handle) const
		{
			const auto key = entt::to_entity(handle);
			auto search = [&](auto first, auto last) -> Slot*
			{
				auto it = std::lower_bound(first, last, key,
					[](const Slot& slot, auto value) { return entt::to_entity(slot.Handle) < value; });
				for (; it != last && entt::to_entity(it->Handle) == key; ++it)
					if (it->Handle == handle && it->Script)
						return &*it;
				return nullptr;
			};

			auto sortedEnd = m_Scripts.begin() + m_SortedCount;
			if (Slot* found = search(m_Scripts.begin(), sortedEnd))
				return found;
			return search(sortedEnd, m_Scripts.end());
		}

		void ScriptSystem::Compact() const
		{
			if (!m_Dirty)
				return;
			m_Dirty = false;

			size_t kept = 0, keptSorted = 0;
			for (size_t i = 0; i < m_Scripts.size(); ++i)
			{
				if (!m_Scripts[i].Script)
					continue;
				if (kept != i)
					m_Scripts[kept] = std::move(m_Scripts[i]);
				++kept;
				if (i < m_SortedCount)
					++keptSorted;
			}
			m_Scripts.erase(m_Scripts.begin() + kept, m_Scripts.end());

			std::inplace_merge(m_Scripts.begin(), m_Scripts.begin() + keptSorted, m_Scripts.end(),
				[](const Slot& a, const Slot& b) { return entt::to_entity(a.Handle) < entt::to_entity(b.Handle); });
			m_SortedCount = m_Scripts.size();
		}

		void ScriptSystem::Attach(entt::entity handle, ScriptableEntity* instance, Entity owner)
		{
			if (FindSlot(handle))
			{
				DE_CORE_WARN("AddScript: '{}' already has a script, which is replaced (an entity holds one)", owner.GetName());
				while (FindSlot(handle))
					Detach(handle);
			}

			instance->m_Entity = owner;
			Slot slot{ handle, std::unique_ptr<ScriptableEntity>(instance) };
			const bool inPlace = m_IterDepth == 0;
			auto tail = inPlace ? m_Scripts.begin() : m_Scripts.begin() + m_SortedCount;
			auto at = std::upper_bound(tail, m_Scripts.end(), entt::to_entity(handle),
				[](auto value, const Slot& s) { return value < entt::to_entity(s.Handle); });
			m_Scripts.insert(at, std::move(slot));
			if (inPlace)
				m_SortedCount = m_Scripts.size();
			else
				m_Dirty = true;

			m_HasUnstarted = true;
			{
				CallScope scope(m_CallDepth);
				instance->OnCreate();
			}
		}

		ScriptableEntity* ScriptSystem::Find(entt::entity handle) const
		{
			Slot* slot = FindSlot(handle);
			return slot ? slot->Script.get() : nullptr;
		}

		void ScriptSystem::Detach(entt::entity handle)
		{
			Slot* slot = FindSlot(handle);
			if (!slot)
				return;

			m_Detached.push_back(std::move(slot->Script));
			m_Dirty = true;

			CallScope scope(m_CallDepth);
			m_Detached.back()->OnDestroy();
		}

		void ScriptSystem::StartPending()
		{
			// Called every frame from Update, but only ever has work right after a script is
			// attached. Without this the walk (and its allocation) ran on every steady-state
			// frame just to find nothing.
			if (!m_HasUnstarted)
				return;

			// Cleared before the pass, not after: an OnStart that attaches more scripts sets
			// it again, and those run on a later pass since this pass cannot see them.
			m_HasUnstarted = false;

			IterScope iter(*this);
			const size_t count = m_SortedCount;
			for (size_t i = 0; i < count; ++i)
			{
				ScriptableEntity* script = m_Scripts[i].Script.get();
				if (!script || script->m_Started)
					continue;

				// Waits for its entity to become active, which marks it pending again.
				if (!IsActive(m_Scripts[i].Handle))
					continue;

				script->m_Started = true; // set first so a re-entrant spawn can't double-fire
				CallScope scope(m_CallDepth);
				script->OnStart();
			}
		}

		bool ScriptSystem::IsActive(entt::entity handle) const
		{
			return m_Registry.valid(handle) && !HierarchySystem::IsInactive(m_Registry, handle);
		}

		void ScriptSystem::FixedUpdate(float step)
		{
			IterScope iter(*this);
			const size_t count = m_SortedCount;
			for (size_t i = 0; i < count; ++i)
			{
				ScriptableEntity* script = m_Scripts[i].Script.get();
				if (script && script->m_Started && IsActive(m_Scripts[i].Handle))
				{
					CallScope scope(m_CallDepth);
					script->OnFixedUpdate(step);
				}
			}
		}

		void ScriptSystem::Update(float deltaTime)
		{
			// Scripts attached since the scene started (e.g. spawned at runtime) get OnStart
			// before their first OnUpdate.
			StartPending();

			// Scripts attached mid-update land past the sorted prefix and run next frame.
			IterScope iter(*this);
			const size_t count = m_SortedCount;
			for (size_t i = 0; i < count; ++i)
			{
				// A script whose entity another one activated during this pass starts next frame.
				ScriptableEntity* script = m_Scripts[i].Script.get();
				if (script && script->m_Started && IsActive(m_Scripts[i].Handle))
				{
					CallScope scope(m_CallDepth);
					script->OnUpdate(deltaTime);
				}
			}
		}

		void ScriptSystem::DeliverAnimationEvent(entt::entity handle, const AnimationEvent& event)
		{
			Slot* slot = FindSlot(handle);
			if (slot && slot->Script->m_Started)
			{
				CallScope scope(m_CallDepth);
				slot->Script->OnAnimationEvent(event);
			}
		}

		void ScriptSystem::DeliverConstraintBroken(entt::entity handle, Entity other, const ConstraintBreak3D& info)
		{
			Slot* slot = FindSlot(handle);
			if (slot && slot->Script->m_Started)
			{
				CallScope scope(m_CallDepth);
				slot->Script->OnConstraintBroken(other, info);
			}
		}

		bool ScriptSystem::IsStarted(entt::entity handle) const
		{
			Slot* slot = FindSlot(handle);
			return slot && slot->Script->m_Started;
		}

		void ScriptSystem::ForEach(const std::function<void(ScriptableEntity*)>& fn) const
		{
			// fn is client code and may attach or detach scripts, and this is reachable from
			// inside Update. Scripts attached during the walk are not visited.
			IterScope iter(*this);
			const size_t count = m_SortedCount;
			for (size_t i = 0; i < count; ++i)
			{
				ScriptableEntity* script = m_Scripts[i].Script.get();
				if (script)
				{
					CallScope scope(m_CallDepth);
					fn(script);
				}
			}
		}

		void ScriptSystem::FreeDetached()
		{
			if (m_CallDepth == 0)
			{
				m_Detached.clear();
				if (m_IterDepth == 0)
					Compact();
			}
		}

		void ScriptSystem::DetachAll()
		{
			// OnDestroy may call DestroyEntity, which detaches further scripts: hold the
			// iteration open so the slots stay put until the walk is done.
			IterScope iter(*this);
			const size_t count = m_SortedCount;
			for (size_t i = 0; i < count; ++i)
				if (m_Scripts[i].Script)
					Detach(m_Scripts[i].Handle);

			// Scripts an OnDestroy attached are dropped without a callback.
			for (size_t i = count; i < m_Scripts.size(); ++i)
				if (m_Scripts[i].Script)
					m_Detached.push_back(std::move(m_Scripts[i].Script));
			m_Dirty = true;

			m_HasUnstarted = false;
		}

	}

}
