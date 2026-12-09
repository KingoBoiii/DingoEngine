#pragma once
#include <DingoEngine.h>

#include "Net/CoopMessages.h"

#include <map>
#include <vector>

namespace Dingo
{

	class FarmerAssets;

	// The other co-op farmers as puppets: no controller, eased toward the last pose heard, walking while they move.
	// GPU side: never constructed headless.
	class RemoteFarmers
	{
	public:
		RemoteFarmers(Scene& scene, const FarmerAssets* assets);
		~RemoteFarmers();

		RemoteFarmers(const RemoteFarmers&) = delete;
		RemoteFarmers& operator=(const RemoteFarmers&) = delete;

		// Adds a puppet for each new seat and removes those no longer listed.
		void Sync(const std::vector<FarmerPose>& farmers, float dt);
		void Clear();

	private:
		struct Puppet
		{
			Entity Root;
			glm::vec2 Feet{ 0.0f };
			float Yaw = 0.0f;
		};

		Puppet Spawn(const FarmerPose& pose);

	private:
		Scene& m_Scene;
		const FarmerAssets* m_Assets = nullptr;
		std::map<int, Puppet> m_Puppets;
	};

}
