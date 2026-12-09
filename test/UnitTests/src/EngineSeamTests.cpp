#include <doctest/doctest.h>

#include <DingoEngine/Asset/Prefab.h>
#include <DingoEngine/Core/Layer.h>
#include <DingoEngine/Core/SaveData.h>
#include <DingoEngine/Physics/2D/Physics2D.h>
#include <DingoEngine/Physics/3D/Physics3D.h>
#include <DingoEngine/Scene/Entity.h>
#include <DingoEngine/Scene/Scene.h>
#include <DingoEngine/Scene/ScriptableEntity.h>
#include "DingoEngine/Events/PostedEvents.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace Dingo;

namespace
{

	std::unique_ptr<Prefab> MakeTreePrefab()
	{
		const std::string json =
			"{\"Version\":1,\"Entities\":["
			"{\"UUID\":\"10\",\"Name\":\"Root\"},"
			"{\"UUID\":\"11\",\"Name\":\"A\",\"Parent\":\"10\"},"
			"{\"UUID\":\"12\",\"Name\":\"B\",\"Parent\":\"10\"},"
			"{\"UUID\":\"13\",\"Name\":\"C\",\"Parent\":\"11\"}"
			"]}";
		std::string error;
		std::optional<SaveData> data = SaveData::FromJson(json, &error);
		REQUIRE_MESSAGE(data.has_value(), error);
		std::unique_ptr<Prefab> prefab(Prefab::Create(*data, "tree", &error));
		REQUIRE_MESSAGE(prefab != nullptr, error);
		return prefab;
	}

	struct DestroysOnDetach { UUID Target; };

	class DestroyTargetOnDestroy : public ScriptableEntity
	{
	public:
		void OnDestroy() override
		{
			if (Entity target = GetScene().GetEntityByUUID(GetEntity().GetComponent<DestroysOnDetach>().Target))
				target.Destroy();
		}
	};

	std::vector<std::pair<std::string, std::uint64_t>> NamesAndIds(Scene& scene)
	{
		std::vector<std::pair<std::string, std::uint64_t>> result;
		scene.ForEachEntity([&](Entity entity) { result.emplace_back(entity.GetName(), static_cast<std::uint64_t>(entity.GetUUID())); });
		std::sort(result.begin(), result.end());
		return result;
	}

	class OrderLayer : public Layer
	{
	public:
		OrderLayer(const std::string& name, std::vector<std::string>& log) : Layer(name), m_Log(log) {}
		void OnUpdate(float) override { m_Log.push_back("update:" + GetName()); }
		void OnLateUpdate(float deltaTime) override { m_Log.push_back("late:" + GetName() + ":" + std::to_string(deltaTime)); }

	private:
		std::vector<std::string>& m_Log;
	};

}

TEST_SUITE("Engine seams (v1.6.0)")
{
	TEST_CASE("a destroy callback sees each destroyed entity once, children first, and stops after RemoveDestroyCallback")
	{
		Scene scene("DestroyCallbacks");
		Entity root = scene.CreateEntity("Root");
		Entity child = scene.CreateEntity("Child");
		Entity grandchild = scene.CreateEntity("Grandchild");
		child.SetParent(root);
		grandchild.SetParent(child);
		Entity other = scene.CreateEntity("Other");

		std::vector<std::string> seen;
		const DestroyCallbackId id = scene.AddDestroyCallback([&](Scene& s, Entity entity)
		{
			CHECK(&s == &scene);
			CHECK(s.IsValid(entity));
			seen.push_back(entity.GetName());
		});
		CHECK(id != 0);
		CHECK(scene.AddDestroyCallback({}) == 0);

		scene.DestroyEntity(root);
		CHECK(seen == std::vector<std::string>{ "Grandchild", "Child", "Root" });
		CHECK(scene.IsValid(other));

		scene.RemoveDestroyCallback(id);
		scene.RemoveDestroyCallback(id);
		scene.DestroyEntity(other);
		CHECK(seen.size() == 3);
	}

	TEST_CASE("a destroy callback removed by another during the same destroy is not called again")
	{
		Scene scene("DestroyCallbackRemoval");
		Entity root = scene.CreateEntity("Root");
		scene.CreateEntity("Child").SetParent(root);

		int secondCalls = 0;
		DestroyCallbackId second = 0;
		scene.AddDestroyCallback([&](Scene& s, Entity) { s.RemoveDestroyCallback(second); });
		second = scene.AddDestroyCallback([&](Scene&, Entity) { ++secondCalls; });

		scene.DestroyEntity(root);
		CHECK(secondCalls == 0);
	}

	TEST_CASE("Clear does not call destroy callbacks")
	{
		Scene scene("DestroyCallbackClear");
		scene.CreateEntity("A");
		int calls = 0;
		scene.AddDestroyCallback([&](Scene&, Entity) { ++calls; });
		scene.Clear();
		CHECK(calls == 0);
	}

	TEST_CASE("Clear does not call destroy callbacks for an entity a script's OnDestroy destroys")
	{
		Scene scene("DestroyCallbackClearScript");
		Entity victim = scene.CreateEntity("Victim");
		Entity killer = scene.CreateEntity("Killer");
		killer.AddComponent<DestroysOnDetach>(DestroysOnDetach{ victim.GetUUID() });
		killer.AddScript<DestroyTargetOnDestroy>();
		int calls = 0;
		scene.AddDestroyCallback([&](Scene&, Entity) { ++calls; });
		scene.Clear();
		CHECK(calls == 0);

		Entity again = scene.CreateEntity("After");
		scene.DestroyEntity(again);
		CHECK(calls == 1);
	}

	TEST_CASE("a RootId whose derived child UUID is already in use is refused")
	{
		std::unique_ptr<Prefab> prefab = MakeTreePrefab();
		PrefabPlacement placement;
		placement.RootId = UUID(0x42ull);

		Scene probe("RootIdProbe");
		REQUIRE(probe.Instantiate(*prefab, placement));
		std::uint64_t childId = 0;
		for (const auto& [name, id] : NamesAndIds(probe))
			if (name == "C")
				childId = id;
		REQUIRE(childId != 0);

		Scene scene("RootIdChildCollision");
		scene.CreateEntityWithUUID(UUID(childId), "Squatter");
		CHECK_FALSE(scene.Instantiate(*prefab, placement));
		CHECK(NamesAndIds(scene).size() == 1);
	}

	TEST_CASE("PrefabPlacement::RootId gives the same UUIDs in two scenes, and zero keeps random ones")
	{
		std::unique_ptr<Prefab> prefab = MakeTreePrefab();
		PrefabPlacement placement;
		placement.RootId = UUID(0x1234'5678'9ABC'DEF0ull);

		Scene first("RootIdFirst");
		Scene second("RootIdSecond");
		Entity firstRoot = first.Instantiate(*prefab, placement);
		Entity secondRoot = second.Instantiate(*prefab, placement);
		REQUIRE(firstRoot);
		REQUIRE(secondRoot);
		CHECK(static_cast<std::uint64_t>(firstRoot.GetUUID()) == 0x1234'5678'9ABC'DEF0ull);

		const auto firstIds = NamesAndIds(first);
		CHECK(firstIds.size() == 4);
		CHECK(firstIds == NamesAndIds(second));
		for (const auto& [name, id] : firstIds)
			CHECK(id != 0);

		CHECK_FALSE(first.Instantiate(*prefab, placement));
		CHECK(NamesAndIds(first).size() == 4);

		PrefabPlacement other;
		other.RootId = UUID(0x1234'5678'9ABC'DEF1ull);
		REQUIRE(first.Instantiate(*prefab, other));
		CHECK(NamesAndIds(first).size() == 8);

		Scene randomA("RootIdZeroA");
		Scene randomB("RootIdZeroB");
		REQUIRE(randomA.Instantiate(*prefab));
		REQUIRE(randomB.Instantiate(*prefab));
		CHECK(NamesAndIds(randomA) != NamesAndIds(randomB));
		REQUIRE(randomA.Instantiate(*prefab));
		CHECK(NamesAndIds(randomA).size() == 8);
	}

	TEST_CASE("SetBodyType in 3D: Kinematic stops falling and follows MoveKinematic, Dynamic falls again")
	{
		std::unique_ptr<Physics3D> world(Physics3D::Create());
		world->Initialize(Physics3DParams{});

		RigidBodyParams3D params;
		params.Type = BodyType3D::Dynamic;
		params.HalfExtents = glm::vec3(0.5f);
		params.Position = glm::vec3(0.0f, 10.0f, 0.0f);
		const PhysicsBodyId3D body = world->CreateBody(params);
		REQUIRE(body != k_InvalidBody3D);

		const float step = 1.0f / 60.0f;
		for (int i = 0; i < 10; ++i)
			world->Step(step, 1);
		CHECK(world->GetPosition(body).y < 10.0f);

		world->SetBodyType(body, BodyType3D::Kinematic);
		CHECK(world->GetLinearVelocity(body) == glm::vec3(0.0f));
		const glm::vec3 held = world->GetPosition(body);
		for (int i = 0; i < 30; ++i)
			world->Step(step, 1);
		CHECK(world->GetPosition(body).y == doctest::Approx(held.y));

		const glm::vec3 target = held + glm::vec3(1.0f, 0.0f, 0.0f);
		world->MoveKinematic(body, target, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), step);
		world->Step(step, 1);
		CHECK(world->GetPosition(body).x == doctest::Approx(target.x).epsilon(0.001));
		CHECK(world->GetPosition(body).y == doctest::Approx(held.y).epsilon(0.001));

		world->SetBodyType(body, BodyType3D::Dynamic);
		const float before = world->GetPosition(body).y;
		for (int i = 0; i < 10; ++i)
			world->Step(step, 1);
		CHECK(world->GetPosition(body).y < before);

		RigidBodyParams3D ground;
		ground.Type = BodyType3D::Static;
		const PhysicsBodyId3D floor = world->CreateBody(ground);
		world->SetBodyType(floor, BodyType3D::Dynamic);
		const glm::vec3 floorPosition = world->GetPosition(floor);
		world->Step(step, 1);
		CHECK(world->GetPosition(floor) == floorPosition);

		world->Shutdown();
	}

	TEST_CASE("SetBodyType in 2D: Kinematic stops falling and follows MoveKinematic, Dynamic falls again")
	{
		std::unique_ptr<Physics2D> world(Physics2D::Create());
		world->Initialize(glm::vec2(0.0f, -9.81f));

		RigidBodyParams2D params;
		params.Type = BodyType2D::Dynamic;
		params.Position = glm::vec2(0.0f, 10.0f);
		const PhysicsBodyId2D body = world->CreateBody(params);
		REQUIRE(body != 0);
		world->AddBoxShape(body, BoxShapeParams2D{});

		const float step = 1.0f / 60.0f;
		for (int i = 0; i < 10; ++i)
			world->Step(step, 4);
		CHECK(world->GetPosition(body).y < 10.0f);

		world->SetBodyType(body, BodyType2D::Kinematic);
		CHECK(world->GetLinearVelocity(body) == glm::vec2(0.0f));
		const glm::vec2 held = world->GetPosition(body);
		for (int i = 0; i < 30; ++i)
			world->Step(step, 4);
		CHECK(world->GetPosition(body).y == doctest::Approx(held.y));

		const glm::vec2 target = held + glm::vec2(1.0f, 0.0f);
		world->MoveKinematic(body, target, 0.0f, step);
		world->Step(step, 4);
		CHECK(world->GetPosition(body).x == doctest::Approx(target.x).epsilon(0.001));
		CHECK(world->GetPosition(body).y == doctest::Approx(held.y).epsilon(0.001));

		world->SetBodyType(body, BodyType2D::Dynamic);
		const float before = world->GetPosition(body).y;
		for (int i = 0; i < 10; ++i)
			world->Step(step, 4);
		CHECK(world->GetPosition(body).y < before);

		world->Shutdown();
	}

	TEST_CASE("OnLateUpdate runs after every layer's OnUpdate, in stack order, with the same deltaTime")
	{
		std::vector<std::string> log;
		Internal::LayerStack layers;
		layers.PushLayer(new OrderLayer("a", log));
		layers.PushLayer(new OrderLayer("b", log));
		layers.PushOverlay(new OrderLayer("top", log));

		Internal::UpdateLayers(layers, 0.5f);

		const std::string half = std::to_string(0.5f);
		const std::vector<std::string> expected = {
			"update:a", "update:b", "update:top",
			"late:a:" + half, "late:b:" + half, "late:top:" + half
		};
		CHECK(log == expected);

		layers.Clear();
	}
}
