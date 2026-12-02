#pragma once

// Engine-internal: drives each entity's Animator and answers where its joints are, for rendering
// and for children parented to a joint. Lives under src/ so EnTT stays private.

#include "DingoEngine/Graphics/Animator.h"
#include "DingoEngine/Scene/AnimationDebug.h"

#include <entt/entt.hpp>
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Dingo
{

	class Skeleton;

	namespace Internal
	{

		class ScriptSystem;
		class PhysicsSync;
		class SkinnedVisibility;

		namespace AnimationSystem
		{

			// The animate pass's event queues, reused from frame to frame. Waiting holds events for
			// scripts that hadn't started yet, delivered once they have. Recent is a ring of the last
			// k_RecentEvents events across the scene's animators, scripted or not, for the F7 tab.
			struct EventScratch
			{
				struct RecentEvent
				{
					entt::entity Entity = entt::null;
					std::string Clip; // copied: the clip may be freed before the tab reads it
					std::string_view Name; // AnimationEvent::Name is interned, valid for the program's life
					AnimationEventType Type = AnimationEventType::Instant;
					float Time = 0.0f;
					uint32_t Layer = 0;
					uint64_t Sequence = 0; // engine-wide order, so rings of several scenes merge
				};

				static constexpr size_t k_RecentEvents = AnimationDebug::k_RecentEvents;

				std::vector<std::pair<entt::entity, AnimationEvent>> Deliveries;
				std::vector<std::pair<entt::entity, AnimationEvent>> Waiting;

				// The frame's events of entities with a ParticleEventComponent, for ParticleSync; and the
				// RangeEnds of an animator removed mid-range, which join the next frame's.
				std::vector<std::pair<entt::entity, AnimationEvent>> ParticleEvents;
				std::vector<std::pair<entt::entity, AnimationEvent>> ParticleWaiting;

				// The animators prepared for pass B, in the order pass A reached them.
				std::vector<Animator*> PendingEvaluate;

				// The renderers alive this pass, of those that drew the scene.
				std::vector<std::shared_ptr<const SkinnedVisibility>> Views;

				std::array<RecentEvent, k_RecentEvents> Recent;
				size_t RecentNext = 0;
				size_t RecentCount = 0;
			};

			// Registers the hook that frees an animator with its AnimatorComponent, queuing the RangeEnd
			// of its open ranges into scratch for the entity's script.
			void Connect(entt::registry& registry, EventScratch& scratch);

			// The animate pass: gives every AnimatorComponent on a skinned model its animator (playing
			// DefaultClip when PlayOnStart is set), rebinds one whose model changed, and advances the
			// enabled ones by deltaTime x Speed, moving each entity whose component applies root motion
			// by its animator's (through physics for a controller or kinematic body, so before the
			// step). Then hands each entity's events to its script, once every animator has moved; the
			// caller defers destroys around it. Pass A (state, events, root motion) runs entity by entity
			// on the calling thread; pass B then poses the animators it prepared across Internal::Jobs,
			// with the same result for any worker count. views are the renderers that drew the scene: an
			// animator whose palette none of them drew last frame is culled (AnimatorComponent::CullingMode),
			// and with none alive every animator counts as seen.
			void Update(entt::registry& registry, ScriptSystem& scripts, PhysicsSync& physics, EventScratch& scratch, float deltaTime,
				std::span<const std::weak_ptr<const SkinnedVisibility>> views);

			// Created on first use; nullptr without an AnimatorComponent and a skinned model.
			Animator* GetAnimator(entt::registry& registry, entt::entity handle);

			// Make the animators bodies may hang from before they are built, so a body on a joint
			// starts at DefaultClip's first frame rather than the rest pose: every entity's, and the
			// entity's ancestors' for a body built at runtime.
			void EnsureAnimators(entt::registry& registry);
			void EnsureAncestorAnimators(entt::registry& registry, entt::entity handle);

			// The palette to draw `skeleton` with: the entity's animator's while it is bound to that
			// skeleton, else the rest palette.
			std::span<const glm::mat4> Palette(const entt::registry& registry, entt::entity handle, const Skeleton& skeleton);

			// The joint's frame in the entity's model space, from its animator's pose (the rest pose
			// without one): the joint's position and rotation, its scale left out. False when the entity
			// has no skinned model or the model no such joint.
			bool JointFrame(const entt::registry& registry, entt::entity handle, std::string_view joint, glm::mat4& frame);

		}

	}

}
