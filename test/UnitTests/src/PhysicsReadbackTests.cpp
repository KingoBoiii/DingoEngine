#include <doctest/doctest.h>

#include <DingoEngine/Physics/3D/Physics3D.h>

#include <memory>
#include <vector>

using namespace Dingo;

TEST_SUITE("Physics3D read-back")
{
	TEST_CASE("GetPositionAndRotation is bit-identical to GetPosition plus GetRotation (1000 bodies, half resting, half falling)")
	{
		std::unique_ptr<Physics3D> world(Physics3D::Create());
		Physics3DParams params;
		world->Initialize(params);

		RigidBodyParams3D floor;
		floor.Type = BodyType3D::Static;
		floor.HalfExtents = glm::vec3(400.0f, 0.5f, 400.0f);
		floor.Position = glm::vec3(0.0f, -0.5f, 0.0f);
		world->CreateBody(floor);

		constexpr int k_Count = 1000;
		std::vector<PhysicsBodyId3D> bodies;
		for (int i = 0; i < k_Count; ++i)
		{
			RigidBodyParams3D box;
			box.Type = BodyType3D::Dynamic;
			box.HalfExtents = glm::vec3(0.5f);
			const float x = static_cast<float>(i / 2 % 25) * 3.0f - 36.0f;
			const float z = static_cast<float>(i / 50) * 3.0f - 30.0f;
			box.Position = glm::vec3(x, i % 2 == 0 ? 0.5f : 1.0e5f, z);
			bodies.push_back(world->CreateBody(box));
		}

		bool identical = true;
		for (int step = 0; step < 150; ++step)
		{
			world->Step(1.0f / 60.0f, 1);

			for (int i = 0; i < k_Count; ++i)
			{
				glm::vec3 position;
				glm::quat rotation;
				world->GetPositionAndRotation(bodies[i], position, rotation);
				identical = identical && position == world->GetPosition(bodies[i]) && rotation == world->GetRotation(bodies[i]);
			}
		}

		CHECK(identical);
	}
}
