#pragma once

// Engine-internal: owns the ScriptableEntity instances attached to a scene's
// entities and drives their lifecycle hooks. Lives under src/ so EnTT stays a
// private implementation detail.

#include <entt/entt.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace Dingo
{

	class Entity;
	class ScriptableEntity;
	struct AnimationEvent;
	struct ConstraintBreak3D;

	namespace Internal
	{

		class ScriptSystem
		{
		public:
			explicit ScriptSystem(const entt::registry& registry);
			~ScriptSystem();

			// Binds the instance to its entity, registers it, and fires OnCreate. Takes
			// ownership. An existing script is detached first (OnDestroy).
			void Attach(entt::entity handle, ScriptableEntity* instance, Entity owner);

			ScriptableEntity* Find(entt::entity handle) const;

			// Unregisters the entity's script and *then* fires its OnDestroy. Detaching
			// first is what makes a DestroyEntity() call from inside OnDestroy safe: the
			// script is no longer reachable, so it can neither fire twice nor be erased
			// from under an in-flight iteration. No-op when the entity has no script.
			void Detach(entt::entity handle);

			// Fires OnStart on every script of an active entity that has not started yet.
			void StartPending();

			// The scripts of active entities that have started; Update starts the pending ones first.
			void FixedUpdate(float step);
			void Update(float deltaTime);

			// An entity became active: its script may still be waiting for OnStart.
			void MarkPending() { m_HasUnstarted = true; }

			// To the entity's script, if it has one that has started.
			void DeliverAnimationEvent(entt::entity handle, const AnimationEvent& event);
			// To the entity's script, if it has one that has started.
			void DeliverConstraintBroken(entt::entity handle, Entity other, const ConstraintBreak3D& info);
			// The entity has a script and its OnStart has run.
			bool IsStarted(entt::entity handle) const;

			void ForEach(const std::function<void(ScriptableEntity*)>& fn) const;

			// Detaches every script (each gets its OnDestroy) and empties the system.
			void DetachAll();

			// Frees the detached scripts unless a script callback is on the stack: a script may
			// detach itself (RemoveScript, AddScript, destroying its own entity).
			void FreeDetached();

			// True while any script callback is on the stack.
			bool InCallback() const { return m_CallDepth > 0; }

		private:
			bool IsActive(entt::entity handle) const;

			struct Slot
			{
				entt::entity Handle;
				std::unique_ptr<ScriptableEntity> Script;
			};

			struct IterScope;

			Slot* FindSlot(entt::entity handle) const;
			void Compact() const;

			const entt::registry& m_Registry;

			// Ordered by entity index, which is the update order. The first m_SortedCount
			// entries are the prefix; during an iteration a script attached by a callback is
			// inserted into a second sorted run after it (so the prefix indices stay valid and
			// it first runs next frame) and merged in when the outermost iteration ends.
			// Detach leaves a null Script as a tombstone, removed by Compact.
			mutable std::vector<Slot> m_Scripts;
			mutable size_t m_SortedCount = 0;
			mutable bool m_Dirty = false;
			mutable uint32_t m_IterDepth = 0;
			std::vector<std::unique_ptr<ScriptableEntity>> m_Detached;
			mutable uint32_t m_CallDepth = 0;

			// Set by Attach (the only thing that adds a script) and cleared by
			// StartPending, so the per-frame OnStart pass can skip the walk entirely once
			// everything has started.
			bool m_HasUnstarted = false;
		};

	}

}
