#include "Look/RemoteFarmers.h"
#include "GameTuning.h"
#include "Life/PlayerMath.h"
#include "Look/ArtRegistry.h"
#include "Look/FarmerAssets.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>

namespace Dingo
{

	namespace
	{
		// Poses come every few steps; easing hides the gaps without trailing far behind.
		constexpr float k_EaseRate = 12.0f;
		constexpr float k_SnapDistance = 6.0f;
		constexpr float k_WalkSpeed = 0.3f;
		constexpr float k_TurnSpeed = 12.0f;
	}

	RemoteFarmers::RemoteFarmers(Scene& scene, const FarmerAssets* assets)
		: m_Scene(scene), m_Assets(assets && assets->IsUsable() && assets->GetModelHeight() > 0.0f ? assets : nullptr)
	{}

	RemoteFarmers::~RemoteFarmers()
	{
		Clear();
	}

	void RemoteFarmers::Clear()
	{
		for (auto& [seat, puppet] : m_Puppets)
			m_Scene.DestroyEntity(puppet.Root);
		m_Puppets.clear();
	}

	RemoteFarmers::Puppet RemoteFarmers::Spawn(const FarmerPose& pose)
	{
		Puppet puppet;
		puppet.Feet = pose.Feet;
		puppet.Yaw = pose.Yaw;
		puppet.Root = m_Scene.CreateEntity("CoopFarmer");
		auto& transform = puppet.Root.AddComponent<Transform3DComponent>();
		transform.Position = glm::vec3(pose.Feet.x, GROUND_TOP, pose.Feet.y);
		transform.Rotation = glm::angleAxis(pose.Yaw, glm::vec3(0.0f, 1.0f, 0.0f));
		if (m_Assets)
		{
			transform.Scale = glm::vec3(PLAYER_MODEL_HEIGHT / m_Assets->GetModelHeight());
			puppet.Root.AddComponent<SkinnedMeshRendererComponent>(SkinnedMeshRendererComponent(m_Assets->GetModel())).Material = m_Assets->GetMaterial();
			AnimatorComponent animator;
			animator.PlayOnStart = false;
			puppet.Root.AddComponent<AnimatorComponent>(animator);
		}
		else if (const ArtEntry* body = Art::Find(Art::FARMER))
		{
			Entity visual = Art::Spawn(m_Scene, Art::FARMER, "CoopFarmerBody", glm::vec3(0.0f, 0.5f * body->Size.y, 0.0f));
			if (visual)
				visual.SetParent(puppet.Root, false);
		}
		return puppet;
	}

	void RemoteFarmers::Sync(const std::vector<FarmerPose>& farmers, float dt)
	{
		for (auto it = m_Puppets.begin(); it != m_Puppets.end();)
		{
			const bool listed = std::any_of(farmers.begin(), farmers.end(), [&](const FarmerPose& pose) { return pose.Seat == it->first; });
			if (listed)
				++it;
			else
			{
				m_Scene.DestroyEntity(it->second.Root);
				it = m_Puppets.erase(it);
			}
		}

		const float ease = 1.0f - std::exp(-k_EaseRate * dt);
		for (const FarmerPose& pose : farmers)
		{
			auto found = m_Puppets.find(pose.Seat);
			if (found == m_Puppets.end())
				found = m_Puppets.emplace(pose.Seat, Spawn(pose)).first;
			Puppet& puppet = found->second;

			const glm::vec2 previous = puppet.Feet;
			const glm::vec2 gap = pose.Feet - puppet.Feet;
			puppet.Feet = glm::length(gap) > k_SnapDistance ? pose.Feet : puppet.Feet + gap * ease;
			puppet.Yaw = PlayerMath::ApproachAngle(puppet.Yaw, pose.Yaw, k_TurnSpeed * dt);

			auto& transform = puppet.Root.GetComponent<Transform3DComponent>();
			transform.Position = glm::vec3(puppet.Feet.x, GROUND_TOP, puppet.Feet.y);
			transform.Rotation = glm::angleAxis(puppet.Yaw, glm::vec3(0.0f, 1.0f, 0.0f));

			if (!m_Assets)
				continue;
			Animator* animator = m_Scene.GetAnimator(puppet.Root);
			if (!animator)
				continue;
			const bool moving = dt > 0.0f && glm::length(puppet.Feet - previous) / dt > k_WalkSpeed;
			const AnimationClip* wanted = moving ? m_Assets->GetWalk() : m_Assets->GetIdle();
			if (animator->GetCurrentClip() != wanted)
				animator->Play(wanted, PLAYER_ANIM_FADE);
			puppet.Root.GetComponent<AnimatorComponent>().Speed = moving ? PLAYER_WALK_ANIM_SPEED : 1.0f;
		}
	}

}
