#include <doctest/doctest.h>

#include <DingoEngine/Asset/AssetTypes.h>
#include <DingoEngine/Asset/Prefab.h>
#include <DingoEngine/Core/SaveData.h>
#include <DingoEngine/Core/LogLifecycle.h>
#include <DingoEngine/Log.h>
#include <DingoEngine/Scene/Components.h>
#include <DingoEngine/Scene/Entity.h>
#include <DingoEngine/Scene/Scene.h>
#include <DingoEngine/Scene/SceneSerializer.h>
#include <DingoEngine/Scene/ScriptableEntity.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace Dingo;

namespace
{

	SaveData Parse(const std::string& json)
	{
		std::string error;
		std::optional<SaveData> data = SaveData::FromJson(json, &error);
		REQUIRE_MESSAGE(data.has_value(), error);
		return *data;
	}

	std::string PrefabJson(const std::string& entities, int version = 1)
	{
		return "{\"Version\":" + std::to_string(version) + ",\"Entities\":[" + entities + "]}";
	}

	std::unique_ptr<Prefab> MakePrefab(const std::string& json, std::string name = "test")
	{
		std::string error;
		std::unique_ptr<Prefab> prefab(Prefab::Create(Parse(json), std::move(name), &error));
		REQUIRE_MESSAGE(prefab != nullptr, error);
		return prefab;
	}

	size_t Count(Scene& scene)
	{
		size_t count = 0;
		scene.ForEachEntity([&](Entity) { count++; });
		return count;
	}

	Entity ChildNamed(Entity parent, const std::string& name)
	{
		for (Entity child : parent.GetChildren())
		{
			if (child.GetName() == name)
				return child;
		}
		return Entity();
	}

	std::string LogText()
	{
		static const bool s_Opened = Internal::OpenLogFile(std::filesystem::temp_directory_path() / "DingoPrefabTests");
		REQUIRE(s_Opened);
		Log::Flush();
		std::ifstream stream(Log::GetFilePath(), std::ios::binary);
		std::ostringstream text;
		text << stream.rdbuf();
		return text.str();
	}

	size_t Occurrences(const std::string& text, const std::string& needle)
	{
		size_t count = 0;
		for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
			count++;
		return count;
	}

	std::vector<std::string> g_Events;
	Prefab* g_SpawnPrefab = nullptr;

	class TraceScript : public ScriptableEntity
	{
	public:
		void OnCreate() override
		{
			const Entity entity = GetEntity();
			g_Events.push_back("create:" + entity.GetName() + (entity.GetParent().IsValid() ? ":parented" : ":root"));
		}

		void OnStart() override { g_Events.push_back("start:" + GetEntity().GetName()); }
	};

	class SpawnScript : public ScriptableEntity
	{
	public:
		bool Spawned = false;

		void OnUpdate(float) override
		{
			if (Spawned)
				return;
			Spawned = true;
			PrefabPlacement placement;
			placement.Position = glm::vec3(1.0f, 2.0f, 3.0f);
			GetScene().Instantiate(*g_SpawnPrefab, placement);
		}
	};

	bool RegisterScripts()
	{
		static const bool s_Registered = SceneSerializer::RegisterScript<TraceScript>("PrefabTraceScript")
			&& SceneSerializer::RegisterScript<SpawnScript>("PrefabSpawnScript");
		return s_Registered;
	}

	struct PrefabLink
	{
		UUID Sibling;
		UUID Outside;
	};

	bool RegisterPrefabLink()
	{
		static const bool s_Registered = SceneSerializer::RegisterComponent<PrefabLink>("PrefabLink",
			[](const PrefabLink& link, SaveData& out)
			{
				out["Sibling"] = SceneSerializer::UuidToSaveData(link.Sibling);
				out["Outside"] = SceneSerializer::UuidToSaveData(link.Outside);
			},
			[](PrefabLink& link, const SaveData& in, const SceneReadContext& context)
			{
				link.Sibling = context.MapEntity(SceneSerializer::UuidFromSaveData(in.Find("Sibling")));
				link.Outside = context.MapEntity(SceneSerializer::UuidFromSaveData(in.Find("Outside")));
			});
		return s_Registered;
	}

	const char* k_TreeJson =
		"{\"UUID\":\"10\",\"Name\":\"Root\"},"
		"{\"UUID\":\"11\",\"Name\":\"A\",\"Parent\":\"10\"},"
		"{\"UUID\":\"12\",\"Name\":\"B\",\"Parent\":\"10\",\"Components\":{\"Constraint3D\":{\"Other\":\"11\"}}},"
		"{\"UUID\":\"13\",\"Name\":\"Tether\",\"Parent\":\"11\",\"Components\":{\"Constraint3D\":{\"Other\":\"777\"}}},"
		"{\"UUID\":\"14\",\"Name\":\"Loose\",\"Parent\":\"11\",\"Active\":false,\"Components\":{\"Constraint3D\":{}}}";

}

TEST_SUITE("Prefabs")
{

	TEST_CASE("Prefab::Create refuses a tree that is not a prefab and reports why")
	{
		const char* bad[] = {
			"[]",
			"{\"Entities\":[{\"Name\":\"A\"}]}",
			"{\"Version\":0,\"Entities\":[{\"Name\":\"A\"}]}",
			"{\"Version\":\"1\",\"Entities\":[{\"Name\":\"A\"}]}",
			"{\"Version\":1}",
			"{\"Version\":1,\"Entities\":{}}",
			"{\"Version\":1,\"Entities\":[]}",
			"{\"Version\":1,\"Entities\":[3]}",
		};
		for (const char* json : bad)
		{
			std::string error;
			CHECK(Prefab::Create(Parse(json), "bad", &error) == nullptr);
			CHECK_FALSE(error.empty());
		}

		std::unique_ptr<Prefab> first = MakePrefab(PrefabJson("{\"Name\":\"A\"},{\"Name\":\"B\"}", 1), "crate.dprefab");
		std::unique_ptr<Prefab> second = MakePrefab(PrefabJson("{\"Name\":\"A\"}", 1));
		CHECK(first->GetEntityCount() == 2);
		CHECK(first->GetVersion() == 1);
		CHECK(first->GetName() == "crate.dprefab");
		CHECK(first->GetId() != second->GetId());
		CHECK(first->GetData().IsObject());
	}

	TEST_CASE("the .dprefab extension is a Prefab asset and a .dscene is not an asset")
	{
		CHECK(AssetTypeFromExtension(".dprefab") == AssetType::Prefab);
		CHECK(AssetTypeFromExtension(".DPREFAB") == AssetType::Prefab);
		CHECK(AssetTypeFromExtension(".dscene") == AssetType::None);
		CHECK(std::string(ToString(AssetType::Prefab)) == "Prefab");
	}

	TEST_CASE("every instance gets fresh UUIDs, its own internal references and the file's outside reference")
	{
		std::unique_ptr<Prefab> prefab = MakePrefab(PrefabJson(k_TreeJson));
		Scene scene("Instances");
		Entity anchor = scene.CreateEntityWithUUID(UUID(777), "Anchor");

		Entity a = scene.Instantiate(*prefab);
		Entity b = scene.Instantiate(*prefab);
		REQUIRE(a.IsValid());
		REQUIRE(b.IsValid());
		CHECK(Count(scene) == 11);
		CHECK(a.GetUUID() != b.GetUUID());
		CHECK(a.GetUUID() != UUID(10));
		CHECK_FALSE(a.GetParent().IsValid());
		CHECK(a.GetName() == "Root");

		for (Entity root : { a, b })
		{
			Entity first = ChildNamed(root, "A");
			Entity second = ChildNamed(root, "B");
			REQUIRE(first.IsValid());
			REQUIRE(second.IsValid());
			CHECK(root.GetChildren().size() == 2);
			CHECK(root.GetChildren()[0].GetName() == "A");
			CHECK(second.GetComponent<Constraint3DComponent>().Other == first.GetUUID());

			Entity tether = ChildNamed(first, "Tether");
			Entity loose = ChildNamed(first, "Loose");
			REQUIRE(tether.IsValid());
			REQUIRE(loose.IsValid());
			CHECK(tether.GetComponent<Constraint3DComponent>().Other == anchor.GetUUID());
			CHECK(loose.GetComponent<Constraint3DComponent>().Other == UUID());
			CHECK_FALSE(loose.IsActive());
			CHECK(tether.IsActive());
		}
		CHECK(ChildNamed(a, "B").GetComponent<Constraint3DComponent>().Other != ChildNamed(b, "A").GetUUID());
	}

	TEST_CASE("a registered component's MapEntity reference follows the instance and an outside one is kept")
	{
		REQUIRE(RegisterPrefabLink());
		std::unique_ptr<Prefab> prefab = MakePrefab(PrefabJson(
			"{\"UUID\":\"10\",\"Name\":\"Root\"},"
			"{\"UUID\":\"11\",\"Name\":\"Sibling\",\"Parent\":\"10\"},"
			"{\"UUID\":\"12\",\"Name\":\"Linker\",\"Parent\":\"10\",\"Components\":{\"PrefabLink\":{\"Sibling\":\"11\",\"Outside\":\"777\"}}}"));
		Scene scene("MapEntity");

		Entity a = scene.Instantiate(*prefab);
		Entity b = scene.Instantiate(*prefab);
		REQUIRE(a.IsValid());
		REQUIRE(b.IsValid());

		for (Entity root : { a, b })
		{
			Entity sibling = ChildNamed(root, "Sibling");
			Entity linker = ChildNamed(root, "Linker");
			REQUIRE(sibling.IsValid());
			REQUIRE(linker.IsValid());
			const PrefabLink& link = linker.GetComponent<PrefabLink>();
			CHECK(link.Sibling == sibling.GetUUID());
			CHECK(link.Sibling != UUID(11));
			CHECK(link.Outside == UUID(777));
		}
		CHECK(ChildNamed(a, "Linker").GetComponent<PrefabLink>().Sibling != ChildNamed(b, "Sibling").GetUUID());
	}

	TEST_CASE("a prefab's warning is logged once however many instances are spawned")
	{
		std::unique_ptr<Prefab> prefab = MakePrefab(PrefabJson(
			"{\"UUID\":\"1\",\"Name\":\"Root\",\"Components\":{\"Transform\":{\"ZzPrefabKey\":1}}},"
			"{\"UUID\":\"2\",\"Name\":\"Kid\",\"Parent\":\"1\",\"Components\":{\"Transform\":{\"ZzPrefabKey\":1}}}"));
		const std::string needle = "unknown key 'ZzPrefabKey' in Transform is ignored";
		const size_t before = Occurrences(LogText(), needle);

		Scene scene("WarnOnce");
		scene.Instantiate(*prefab);
		scene.Instantiate(*prefab);
		scene.Instantiate(*prefab);
		CHECK(Count(scene) == 6);
		CHECK(Occurrences(LogText(), needle) == before + 2);
	}

	TEST_CASE("a newer format version and a foreign parent refuse the instantiation and create nothing")
	{
		std::unique_ptr<Prefab> newer = MakePrefab(PrefabJson("{\"UUID\":\"1\",\"Name\":\"A\"}", 99));
		std::unique_ptr<Prefab> ok = MakePrefab(PrefabJson("{\"UUID\":\"1\",\"Name\":\"A\"}"));
		Scene scene("Refuse");
		Scene other("Other");
		Entity foreign = other.CreateEntity("Foreign");
		scene.CreateEntity("Existing");

		CHECK_FALSE(scene.Instantiate(*newer).IsValid());
		PrefabPlacement placement;
		placement.Parent = foreign;
		CHECK_FALSE(scene.Instantiate(*ok, placement).IsValid());
		CHECK(Count(scene) == 1);
		CHECK(Count(other) == 1);
	}

	TEST_CASE("the root's Parent is ignored, a second root joins the first and a duplicate UUID gets a new one")
	{
		std::unique_ptr<Prefab> prefab = MakePrefab(PrefabJson(
			"{\"UUID\":\"1\",\"Name\":\"Root\",\"Parent\":\"5\"},"
			"{\"UUID\":\"2\",\"Name\":\"Plain\"},"
			"{\"UUID\":\"2\",\"Name\":\"Twin\",\"Parent\":\"1\"},"
			"{\"UUID\":\"3\",\"Name\":\"Orphan\",\"Parent\":\"999\"},"
			"{\"UUID\":\"4\",\"Name\":\"Loop\",\"Parent\":\"4\"}"));
		Scene scene("Shape");
		Entity bystander = scene.CreateEntityWithUUID(UUID(5), "Bystander");

		Entity root = scene.Instantiate(*prefab);
		REQUIRE(root.IsValid());
		CHECK_FALSE(root.GetParent().IsValid());
		CHECK(bystander.GetChildren().empty());
		CHECK(Count(scene) == 6);
		REQUIRE(root.GetChildren().size() == 4);
		for (const char* name : { "Plain", "Twin", "Orphan", "Loop" })
			CHECK(ChildNamed(root, name).IsValid());
	}

	TEST_CASE("placement sets the root's parent and position, rotation and scale stay the file's")
	{
		std::unique_ptr<Prefab> flat = MakePrefab(PrefabJson(
			"{\"UUID\":\"1\",\"Name\":\"Flat\",\"Components\":{\"Transform\":{\"Position\":[1,1,1],\"Rotation\":15,\"Size\":[3,4]}}}"));
		std::unique_ptr<Prefab> solid = MakePrefab(PrefabJson(
			"{\"UUID\":\"1\",\"Name\":\"Solid\",\"Components\":{\"Transform3D\":{\"Position\":[1,1,1],\"Scale\":[2,2,2]}}}"));
		Scene scene("Placement");
		Entity mount = scene.CreateEntity("Mount");

		Entity untouched = scene.Instantiate(*flat);
		CHECK(untouched.GetComponent<TransformComponent>().Position == glm::vec3(1.0f));
		CHECK(untouched.GetComponent<TransformComponent>().Rotation == doctest::Approx(15.0f));

		PrefabPlacement placement;
		placement.Parent = mount;
		placement.Position = glm::vec3(5.0f, 6.0f, 7.0f);
		placement.Rotation2D = 90.0f;
		placement.Rotation = glm::quat(0.0f, 0.0f, 1.0f, 0.0f);
		Entity moved = scene.Instantiate(*flat, placement);
		REQUIRE(moved.IsValid());
		CHECK(moved.GetParent() == mount);
		CHECK(moved.GetComponent<TransformComponent>().Position == glm::vec3(5.0f, 6.0f, 7.0f));
		CHECK(moved.GetComponent<TransformComponent>().Rotation == doctest::Approx(90.0f));
		CHECK(moved.GetComponent<TransformComponent>().Size == glm::vec2(3.0f, 4.0f));

		Entity block = scene.Instantiate(*solid, placement);
		REQUIRE(block.IsValid());
		const Transform3DComponent& transform = block.GetComponent<Transform3DComponent>();
		CHECK(transform.Position == glm::vec3(5.0f, 6.0f, 7.0f));
		CHECK(transform.Rotation == glm::quat(0.0f, 0.0f, 1.0f, 0.0f));
		CHECK(transform.Scale == glm::vec3(2.0f));
	}

	TEST_CASE("SavePrefab leaves the root's Parent out, keeps its Active flag and warns once about an outside reference")
	{
		Scene scene("Save");
		Entity anchor = scene.CreateEntity("Anchor");
		Entity holder = scene.CreateEntity("Holder");
		holder.SetParent(anchor);
		holder.SetActive(false);
		Entity arm = scene.CreateEntity("Arm");
		arm.SetParent(holder);
		arm.AddComponent<Constraint3DComponent>(Constraint3DComponent(ConstraintType3D::Fixed, anchor.GetUUID()));
		Entity arm2 = scene.CreateEntity("Arm2");
		arm2.SetParent(holder);
		arm2.AddComponent<Constraint3DComponent>(Constraint3DComponent(ConstraintType3D::Fixed, anchor.GetUUID()));

		const std::string needle = "which is not in the prefab";
		const size_t before = Occurrences(LogText(), needle);
		std::string error;
		const SaveData data = SceneSerializer::ToPrefabData(holder, &error);
		REQUIRE_FALSE(data.IsNull());
		CHECK(Occurrences(LogText(), needle) == before + 1);

		const SaveData* entities = data.Find("Entities");
		REQUIRE(entities != nullptr);
		REQUIRE(entities->Size() == 3);
		CHECK(entities->At(0).Find("Parent") == nullptr);
		CHECK(entities->At(0).Get("Name", std::string()) == "Holder");
		CHECK_FALSE(entities->At(0).Get("Active", true));
		CHECK(entities->At(1).Find("Parent") != nullptr);
		CHECK(data.Find("Scene") == nullptr);

		std::string invalidError;
		CHECK(SceneSerializer::ToPrefabData(Entity(), &invalidError).IsNull());
		CHECK_FALSE(invalidError.empty());
	}

	TEST_CASE("a prefab written from an instance reads back to the same shape and components")
	{
		std::unique_ptr<Prefab> prefab = MakePrefab(PrefabJson(
			"{\"UUID\":\"1\",\"Name\":\"Root\",\"Components\":{\"Transform\":{\"Position\":[1,2,3]}}},"
			"{\"UUID\":\"2\",\"Name\":\"Kid\",\"Parent\":\"1\",\"Active\":false,\"Components\":{\"Transform\":{\"Position\":[4,5,6]}}}"));
		Scene scene("RoundTrip");
		Entity first = scene.Instantiate(*prefab);
		const SaveData once = SceneSerializer::ToPrefabData(first);

		const std::filesystem::path path = std::filesystem::temp_directory_path() / "DingoPrefabTests" / "roundtrip.dprefab";
		REQUIRE(SceneSerializer::SavePrefab(first, path));
		Scene loaded("Loaded");
		std::string error;
		REQUIRE_MESSAGE(SceneSerializer::Load(loaded, path, &error), error);
		CHECK(Count(loaded) == 2);

		std::unique_ptr<Prefab> reread(Prefab::Create(*SaveData::ReadFile(path), "reread", &error));
		REQUIRE_MESSAGE(reread != nullptr, error);
		Entity second = scene.Instantiate(*reread);
		const SaveData twice = SceneSerializer::ToPrefabData(second);

		const SaveData* a = once.Find("Entities");
		const SaveData* b = twice.Find("Entities");
		REQUIRE(a != nullptr);
		REQUIRE(b != nullptr);
		REQUIRE(a->Size() == b->Size());
		for (size_t i = 0; i < a->Size(); i++)
		{
			CHECK(a->At(i).Get("Name", std::string()) == b->At(i).Get("Name", std::string()));
			CHECK(a->At(i).Get("Active", true) == b->At(i).Get("Active", true));
			CHECK(a->At(i).Find("Components")->ToJson(false) == b->At(i).Find("Components")->ToJson(false));
		}
	}

	TEST_CASE("scripts attach parent first after the whole tree exists, and a spawn from OnUpdate works")
	{
		REQUIRE(RegisterScripts());
		std::unique_ptr<Prefab> prefab = MakePrefab(PrefabJson(
			"{\"UUID\":\"1\",\"Name\":\"Root\",\"Script\":\"PrefabTraceScript\"},"
			"{\"UUID\":\"3\",\"Name\":\"Leaf\",\"Parent\":\"2\",\"Script\":\"PrefabTraceScript\"},"
			"{\"UUID\":\"2\",\"Name\":\"Mid\",\"Parent\":\"1\",\"Script\":\"PrefabTraceScript\"}"));

		g_Events.clear();
		Scene scene("Scripts");
		Entity root = scene.Instantiate(*prefab);
		REQUIRE(root.IsValid());
		REQUIRE(g_Events.size() == 3);
		CHECK(g_Events[0] == "create:Root:root");
		CHECK(g_Events[1] == "create:Mid:parented");
		CHECK(g_Events[2] == "create:Leaf:parented");

		g_Events.clear();
		g_SpawnPrefab = prefab.get();
		Entity spawner = scene.CreateEntity("Spawner");
		spawner.AddScript<SpawnScript>();
		scene.OnStart();
		scene.OnUpdate(1.0f / 60.0f);
		CHECK(Count(scene) == 7);

		size_t created = 0;
		for (const std::string& event : g_Events)
			created += event.rfind("create:", 0) == 0 ? 1 : 0;
		CHECK(created == 3);
		scene.OnUpdate(1.0f / 60.0f);
		size_t started = 0;
		for (const std::string& event : g_Events)
			started += event.rfind("start:", 0) == 0 ? 1 : 0;
		CHECK(started == 6);
		scene.OnStop();
	}

}
