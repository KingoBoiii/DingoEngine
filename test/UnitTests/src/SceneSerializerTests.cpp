#include <doctest/doctest.h>

#include <DingoEngine/Core/SaveData.h>
#include <DingoEngine/Core/VirtualFileSystem.h>
#include <DingoEngine/Log.h>
#include "DingoEngine/Core/LogLifecycle.h"
#include <DingoEngine/Graphics/Material.h>
#include <DingoEngine/Graphics/Mesh.h>
#include <DingoEngine/Scene/Components.h>
#include <DingoEngine/Scene/Entity.h>
#include <DingoEngine/Scene/Scene.h>
#include <DingoEngine/Scene/SceneResources.h>
#include <DingoEngine/Scene/SceneSerializer.h>
#include <DingoEngine/Scene/ScriptableEntity.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace Dingo;

namespace
{

	struct Marker { int Value = 0; };

	SaveData Parse(const std::string& json)
	{
		std::string error;
		std::optional<SaveData> data = SaveData::FromJson(json, &error);
		REQUIRE_MESSAGE(data.has_value(), error);
		return *data;
	}

	size_t Count(Scene& scene)
	{
		size_t count = 0;
		scene.ForEachEntity([&](Entity) { count++; });
		return count;
	}

	Entity ByName(Scene& scene, const std::string& name)
	{
		Entity found;
		scene.ForEachEntity([&](Entity entity) { if (entity.GetName() == name) found = entity; });
		return found;
	}

	std::string SceneJson(const std::string& entities)
	{
		return "{\"Version\":1,\"Entities\":[" + entities + "]}";
	}

	std::string LogText()
	{
		static const bool s_Opened = Internal::OpenLogFile(std::filesystem::temp_directory_path() / "DingoSceneSerializerTests");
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

	bool g_CallbackLoadResult = true;

	class StartReloader : public ScriptableEntity
	{
	public:
		void OnStart() override
		{
			g_CallbackLoadResult = SceneSerializer::FromSaveData(GetScene(), Parse(SceneJson("")), nullptr);
		}
	};

	class DestroyReloader : public ScriptableEntity
	{
	public:
		void OnDestroy() override
		{
			g_CallbackLoadResult = SceneSerializer::FromSaveData(GetScene(), Parse(SceneJson("")), nullptr);
		}
	};

	class Reloader : public ScriptableEntity
	{
	public:
		bool Result = true;
		std::string Error;

		void OnUpdate(float) override
		{
			SaveData data = Parse(SceneJson(""));
			Result = SceneSerializer::FromSaveData(GetScene(), data, &Error);
		}
	};

}

TEST_SUITE("SceneSerializer")
{

	TEST_CASE("a bad version or shape is refused and leaves the scene untouched")
	{
		Scene scene("Strict");
		scene.CreateEntity("Survivor");

		const char* bad[] = {
			"[]",
			"{\"Entities\":[]}",
			"{\"Version\":\"1\",\"Entities\":[]}",
			"{\"Version\":0,\"Entities\":[]}",
			"{\"Version\":2,\"Entities\":[]}",
			"{\"Version\":1}",
			"{\"Version\":1,\"Entities\":{}}",
		};
		for (const char* json : bad)
		{
			std::string error;
			CHECK_FALSE(SceneSerializer::FromSaveData(scene, Parse(json), &error));
			CHECK_FALSE(error.empty());
			CHECK(Count(scene) == 1);
		}
	}

	TEST_CASE("a missing field keeps its default")
	{
		Scene scene("Defaults");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"11\",\"Name\":\"A\",\"Components\":{\"Transform\":{\"Position\":[1,2,3]},\"RigidBody3D\":{}}}")), nullptr));

		Entity a = scene.GetEntityByUUID(UUID(11));
		REQUIRE(a.IsValid());
		const TransformComponent& transform = a.GetComponent<TransformComponent>();
		CHECK(transform.Position == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(transform.Rotation == 0.0f);
		CHECK(transform.Size == glm::vec2(1.0f));
		const RigidBody3DComponent defaults;
		CHECK(a.GetComponent<RigidBody3DComponent>().Type == defaults.Type);
		CHECK(a.GetComponent<RigidBody3DComponent>().CollisionGroup == defaults.CollisionGroup);
	}

	TEST_CASE("unknown fields and components are ignored")
	{
		Scene scene("Unknown");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(
			"{\"Version\":1,\"Future\":true,\"Entities\":[{\"UUID\":\"5\",\"Name\":\"A\",\"Extra\":1,"
			"\"Components\":{\"Transform\":{\"Position\":[4,5,6],\"Wobble\":2},\"Hologram\":{\"X\":1}}}]}"), nullptr));

		Entity a = scene.GetEntityByUUID(UUID(5));
		REQUIRE(a.IsValid());
		CHECK(a.GetComponent<TransformComponent>().Position == glm::vec3(4.0f, 5.0f, 6.0f));
		CHECK(Count(scene) == 1);
	}

	TEST_CASE("an unknown enum name keeps the default")
	{
		Scene scene("Enum");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"7\",\"Name\":\"A\",\"Components\":{\"RigidBody3D\":{\"Type\":\"Phantom\",\"IsSensor\":true}}}")), nullptr));

		Entity a = scene.GetEntityByUUID(UUID(7));
		REQUIRE(a.IsValid());
		const RigidBody3DComponent defaults;
		CHECK(a.GetComponent<RigidBody3DComponent>().Type == defaults.Type);
		CHECK(a.GetComponent<RigidBody3DComponent>().IsSensor);
	}

	TEST_CASE("a zero or duplicate UUID gets a new one and every entity loads")
	{
		Scene scene("Uuids");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"9\",\"Name\":\"A\"},{\"UUID\":\"9\",\"Name\":\"B\"},{\"UUID\":\"0\",\"Name\":\"C\"},{\"Name\":\"D\"}")), nullptr));

		CHECK(Count(scene) == 4);
		CHECK(scene.GetEntityByUUID(UUID(9)).GetName() == "A");
		scene.ForEachEntity([](Entity entity) { CHECK(static_cast<uint64_t>(entity.GetUUID()) != 0); });
	}

	TEST_CASE("a UUID as a string or an integer is accepted")
	{
		Scene scene("UuidForms");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"123456789\",\"Name\":\"S\"},{\"UUID\":987,\"Name\":\"I\"}")), nullptr));

		CHECK(scene.GetEntityByUUID(UUID(123456789)).GetName() == "S");
		CHECK(scene.GetEntityByUUID(UUID(987)).GetName() == "I");
	}

	TEST_CASE("parents resolve in file order and children keep their order")
	{
		Scene scene("Parents");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"Root\"},{\"UUID\":\"2\",\"Name\":\"X\",\"Parent\":\"1\"},{\"UUID\":\"3\",\"Name\":\"Y\",\"Parent\":\"1\",\"Active\":false}")), nullptr));

		Entity root = scene.GetEntityByUUID(UUID(1));
		const std::vector<Entity> children = root.GetChildren();
		REQUIRE(children.size() == 2);
		CHECK(children[0].GetName() == "X");
		CHECK(children[1].GetName() == "Y");
		CHECK(children[0].IsActive());
		CHECK_FALSE(children[1].IsActive());
	}

	TEST_CASE("a parent cycle, a self parent and a missing parent leave roots")
	{
		Scene scene("Cycles");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"A\",\"Parent\":\"2\"},{\"UUID\":\"2\",\"Name\":\"B\",\"Parent\":\"1\"},"
			"{\"UUID\":\"3\",\"Name\":\"Self\",\"Parent\":\"3\"},{\"UUID\":\"4\",\"Name\":\"Orphan\",\"Parent\":\"999\"}")), nullptr));

		CHECK(Count(scene) == 4);
		const bool aIsRoot = !scene.GetEntityByUUID(UUID(1)).GetParent().IsValid();
		const bool bIsRoot = !scene.GetEntityByUUID(UUID(2)).GetParent().IsValid();
		CHECK((aIsRoot || bIsRoot));
		CHECK_FALSE(scene.GetEntityByUUID(UUID(3)).GetParent().IsValid());
		CHECK_FALSE(scene.GetEntityByUUID(UUID(4)).GetParent().IsValid());
	}

	TEST_CASE("a scene inside an Each is refused and untouched")
	{
		Scene scene("Each");
		scene.CreateEntity("Survivor").AddComponent<Marker>();

		bool refused = false;
		std::string error;
		scene.Each<Marker>([&](Entity, Marker&) { refused = !SceneSerializer::FromSaveData(scene, Parse(SceneJson("")), &error); });
		CHECK(refused);
		CHECK_FALSE(error.empty());
		CHECK(Count(scene) == 1);
	}

	TEST_CASE("a scene that is updating is refused and untouched")
	{
		Scene scene("Updating");
		Entity host = scene.CreateEntity("Host");
		Reloader& reloader = host.AddScript<Reloader>();
		scene.OnStart();
		scene.OnUpdate(1.0f / 60.0f);
		scene.OnStop();

		CHECK_FALSE(reloader.Result);
		CHECK_FALSE(reloader.Error.empty());
		CHECK(Count(scene) == 1);
	}

	TEST_CASE("a script's OnStart and OnDestroy cannot load a scene")
	{
		Scene scene("Callbacks");
		scene.CreateEntity("Starter").AddScript<StartReloader>();
		g_CallbackLoadResult = true;
		scene.OnStart();
		CHECK_FALSE(g_CallbackLoadResult);
		CHECK(Count(scene) == 1);
		scene.OnStop();

		Entity victim = scene.CreateEntity("Victim");
		victim.AddScript<DestroyReloader>();
		g_CallbackLoadResult = true;
		scene.DestroyEntity(victim);
		CHECK_FALSE(g_CallbackLoadResult);
		CHECK(Count(scene) == 1);
	}

	TEST_CASE("an unknown key warns once with its component and path, and the load still works")
	{
		Scene scene("UnknownKeys");
		CHECK(SceneSerializer::FromSaveData(scene, Parse(
			"{\"Version\":1,\"Scene\":{\"ZzSceneKey\":1},\"Entities\":[{\"UUID\":\"5\",\"Name\":\"A\","
			"\"Components\":{\"Transform\":{\"Position\":[4,5,6],\"ZzTransformKey\":2},"
			"\"PostProcess\":{\"Settings\":{\"Enabled\":true,\"Bloom\":{\"ZzBloomKey\":3}}}}}]}"), nullptr));

		Entity a = scene.GetEntityByUUID(UUID(5));
		REQUIRE(a.IsValid());
		CHECK(a.GetComponent<TransformComponent>().Position == glm::vec3(4.0f, 5.0f, 6.0f));
		CHECK(a.GetComponent<PostProcessComponent>().Settings.Enabled);

		const std::string log = LogText();
		CHECK(log.find("unknown key 'ZzTransformKey' in Transform is ignored") != std::string::npos);
		CHECK(log.find("unknown key 'ZzBloomKey' in PostProcess.Settings.Bloom is ignored") != std::string::npos);
		CHECK(log.find("unknown key 'ZzSceneKey' in Scene is ignored") != std::string::npos);
	}

	TEST_CASE("a value that cannot be written warns instead of vanishing silently")
	{
		Scene scene("Unwritable");
		Entity a = scene.CreateEntity("A");
		a.GetComponent<TransformComponent>().Position = { std::numeric_limits<float>::quiet_NaN(), 2.0f, 3.0f };
		RigidBody3DComponent body;
		body.Type = static_cast<BodyType3D>(99);
		a.AddComponent<RigidBody3DComponent>(body);

		const SaveData tree = SceneSerializer::ToSaveData(scene);
		const std::string json = tree.ToJson(false);
		CHECK(json.find("\"Type\"") == std::string::npos);

		const std::string log = LogText();
		CHECK(log.find("'Position' in Transform has a non-finite number") != std::string::npos);
		CHECK(log.find("'Type' in RigidBody3D has a non-finite number or an enum value with no name") != std::string::npos);
	}

	TEST_CASE("loading resets the scene settings to the Scene defaults before reading the Scene block")
	{
		const Scene fresh("Fresh");

		Scene scene("Settings");
		scene.SetClearColor({ 0.5f, 0.5f, 0.5f, 1.0f });
		scene.SetGravity(glm::vec2(1.0f, 2.0f));
		scene.SetGravity(glm::vec3(3.0f, 4.0f, 5.0f));
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson("")), nullptr));
		CHECK(scene.GetClearColor() == fresh.GetClearColor());
		CHECK(scene.GetGravity2D() == fresh.GetGravity2D());
		CHECK(scene.GetGravity3D() == fresh.GetGravity3D());

		scene.SetClearColor({ 0.5f, 0.5f, 0.5f, 1.0f });
		scene.SetGravity(glm::vec3(3.0f, 4.0f, 5.0f));
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(
			"{\"Version\":1,\"Scene\":{\"Gravity2D\":[0,-1]},\"Entities\":[]}"), nullptr));
		CHECK(scene.GetClearColor() == fresh.GetClearColor());
		CHECK(scene.GetGravity2D() == glm::vec2(0.0f, -1.0f));
		CHECK(scene.GetGravity3D() == fresh.GetGravity3D());
	}

	TEST_CASE("floats are written as the shortest text that reads back")
	{
		Scene scene("Floats");
		Entity a = scene.CreateEntity("A");
		a.GetComponent<TransformComponent>().Position = { 0.1f, 1.0f / 3.0f, 100000.5f };

		const SaveData tree = SceneSerializer::ToSaveData(scene);
		const std::string json = tree.ToJson(false);
		CHECK(json.find("0.1,") != std::string::npos);
		CHECK(json.find("0.10000000149") == std::string::npos);

		Scene back("Back");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, nullptr));
		Entity b = back.GetEntityByUUID(a.GetUUID());
		REQUIRE(b.IsValid());
		CHECK(b.GetComponent<TransformComponent>().Position == a.GetComponent<TransformComponent>().Position);
		CHECK(SceneSerializer::ToSaveData(back).ToJson(false) == json);
	}

	TEST_CASE("primitive meshes are written by their parameters and read back as shared meshes owned by SceneResources")
	{
		std::unique_ptr<Mesh> box(Mesh::CreateBox(1.0f, 2.0f, 3.0f));
		std::unique_ptr<Mesh> sphere(Mesh::CreateSphere(0.5f, 8, 16));
		REQUIRE(box);
		REQUIRE(sphere);

		Scene scene("Primitives");
		scene.CreateEntity("Box").AddComponent<MeshRendererComponent>(box.get());
		scene.CreateEntity("Sphere").AddComponent<MeshRendererComponent>(sphere.get());
		scene.CreateEntity("BoxAgain").AddComponent<MeshRendererComponent>(box.get());

		SceneResources resources;
		const SaveData tree = SceneSerializer::ToSaveData(scene, resources);
		const std::string json = tree.ToJson(false);
		CHECK(json.find("\"Mesh\":\"box:1,2,3\"") != std::string::npos);
		CHECK(json.find("\"Mesh\":\"sphere:0.5,8,16\"") != std::string::npos);
		CHECK(SceneSerializer::ToSaveData(scene).ToJson(false) == json);

		Scene back("PrimitivesBack");
		SceneResources loadResources;
		REQUIRE(SceneSerializer::FromSaveData(back, tree, loadResources, nullptr));

		Mesh* readBox = back.GetEntityByUUID(ByName(scene, "Box").GetUUID()).GetComponent<MeshRendererComponent>().Mesh;
		Mesh* readSphere = back.GetEntityByUUID(ByName(scene, "Sphere").GetUUID()).GetComponent<MeshRendererComponent>().Mesh;
		Mesh* readBoxAgain = back.GetEntityByUUID(ByName(scene, "BoxAgain").GetUUID()).GetComponent<MeshRendererComponent>().Mesh;
		REQUIRE(readBox);
		REQUIRE(readSphere);
		CHECK(readBox == readBoxAgain);
		CHECK(readBox == loadResources.GetBox(1.0f, 2.0f, 3.0f));
		CHECK(readSphere == loadResources.GetSphere(0.5f, 8, 16));
		CHECK(readBox->GetPrimitive().Type == MeshPrimitiveKind::Box);
		CHECK(readBox->GetPrimitive().B == 2.0f);
		CHECK(readSphere->GetPrimitive().Rings == 8);
		CHECK(SceneSerializer::ToSaveData(back, loadResources).ToJson(false) == json);
	}

	TEST_CASE("a registered resource is written by name, and the name wins over the primitive form")
	{
		std::unique_ptr<Mesh> named(Mesh::CreateBox(2.0f, 2.0f, 2.0f));

		Scene scene("Named");
		scene.CreateEntity("A").AddComponent<MeshRendererComponent>(named.get());

		SceneResources resources;
		REQUIRE(resources.Add("crate", named.get()));
		CHECK(resources.Find<Mesh>("crate") == named.get());
		const std::string* name = resources.NameOf<Mesh>(named.get());
		REQUIRE(name);
		CHECK(*name == "crate");

		const SaveData tree = SceneSerializer::ToSaveData(scene, resources);
		CHECK(tree.ToJson(false).find("\"Mesh\":\"res:crate\"") != std::string::npos);

		Scene back("NamedBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, resources, nullptr));
		CHECK(back.GetEntityByUUID(ByName(scene, "A").GetUUID()).GetComponent<MeshRendererComponent>().Mesh == named.get());

		CHECK(resources.Remove<Mesh>("crate"));
		CHECK_FALSE(resources.Remove<Mesh>("crate"));
		CHECK(resources.Find<Mesh>("crate") == nullptr);
		CHECK(SceneSerializer::ToSaveData(scene, resources).ToJson(false).find("\"Mesh\":\"box:2,2,2\"") != std::string::npos);
	}

	TEST_CASE("SceneResources refuses an empty name, a reused name, a null pointer and an object that already has a name")
	{
		std::unique_ptr<Mesh> a(Mesh::CreateBox());
		std::unique_ptr<Mesh> b(Mesh::CreateBox());

		SceneResources resources;
		CHECK_FALSE(resources.Add("", a.get()));
		CHECK_FALSE(resources.Add("a", static_cast<Mesh*>(nullptr)));
		REQUIRE(resources.Add("a", a.get()));
		CHECK_FALSE(resources.Add("a", b.get()));
		CHECK_FALSE(resources.Add("another", a.get()));
		CHECK(resources.Add("b", b.get()));
		CHECK(resources.NameOf<Mesh>(nullptr) == nullptr);

		CHECK(resources.GetBox(1.0f, 1.0f, 1.0f) == resources.GetBox(1.0f, 1.0f, 1.0f));
		CHECK(resources.GetBox(1.0f, 1.0f, 1.0f) != resources.GetBox(1.0f, 1.0f, 2.0f));
		CHECK(resources.GetBox(0.0f, 1.0f, 1.0f) == nullptr);
		CHECK(resources.GetBox(1.0f, -1.0f, 1.0f) == nullptr);
		CHECK(resources.GetBox(1.0f, 1.0f, std::numeric_limits<float>::infinity()) == nullptr);
		CHECK(resources.GetSphere(0.0f, 8, 8) == nullptr);
		CHECK(resources.GetSphere(1.0f, 1, 1) == resources.GetSphere(1.0f, 2, 3));
	}

	TEST_CASE("a mesh that is neither registered nor a primitive warns once, naming the field, and is left out")
	{
		std::unique_ptr<Mesh> custom(Mesh::Create({ MeshVertex{}, MeshVertex{}, MeshVertex{} }, { 0, 1, 2 }));
		REQUIRE(custom);

		Scene scene("UnwritableMesh");
		scene.CreateEntity("ZzCustom").AddComponent<MeshRendererComponent>(custom.get());
		scene.CreateEntity("ZzCustom2").AddComponent<MeshRendererComponent>(custom.get());

		SceneResources resources;
		const SaveData tree = SceneSerializer::ToSaveData(scene, resources);
		CHECK(tree.ToJson(false).find("\"Mesh\"") == std::string::npos);

		const std::string log = LogText();
		const std::string warning = "'Mesh' in MeshRenderer holds a mesh that is neither an asset nor registered";
		CHECK(log.find(warning) != std::string::npos);
		CHECK(Occurrences(log, "(register it with SceneResources::Add) [entity 'ZzCustom' ") == 1);
		CHECK(Occurrences(log, "(register it with SceneResources::Add) [entity 'ZzCustom2' ") == 1);

		Scene back("UnwritableMeshBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, resources, nullptr));
		REQUIRE(back.GetEntityByUUID(ByName(scene, "ZzCustom").GetUUID()).IsValid());
		REQUIRE(back.GetEntityByUUID(ByName(scene, "ZzCustom").GetUUID()).HasComponent<MeshRendererComponent>());
		CHECK(back.GetEntityByUUID(ByName(scene, "ZzCustom").GetUUID()).GetComponent<MeshRendererComponent>().Mesh == nullptr);
	}

	TEST_CASE("one unregistered mesh warns exactly once and reads back as null")
	{
		std::unique_ptr<Mesh> custom(Mesh::Create({ MeshVertex{}, MeshVertex{}, MeshVertex{} }, { 0, 1, 2 }));
		REQUIRE(custom);

		Scene scene("LoneMesh");
		scene.CreateEntity("ZzLoneMesh").AddComponent<MeshRendererComponent>(custom.get());

		SceneResources resources;
		const SaveData tree = SceneSerializer::ToSaveData(scene, resources);
		CHECK(Occurrences(LogText(), "[entity 'ZzLoneMesh' ") == 1);

		Scene back("LoneMeshBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, resources, nullptr));
		CHECK(back.GetEntityByUUID(ByName(scene, "ZzLoneMesh").GetUUID()).GetComponent<MeshRendererComponent>().Mesh == nullptr);
		CHECK(Occurrences(LogText(), "[entity 'ZzLoneMesh' ") == 1);
	}

	TEST_CASE("a material that the loading SceneResources does not know reads as null with a warning")
	{
		std::unique_ptr<Material> skin(Material::Create(MaterialParams()));

		SceneResources saving;
		REQUIRE(saving.Add("zzskin", skin.get()));

		Scene scene("MaterialSource");
		MeshRendererComponent renderer;
		renderer.Material = skin.get();
		scene.CreateEntity("ZzMaterialOwner").AddComponent<MeshRendererComponent>(renderer);
		const SaveData tree = SceneSerializer::ToSaveData(scene, saving);
		CHECK(tree.ToJson(false).find("\"Material\":\"res:zzskin\"") != std::string::npos);

		SceneResources loading;
		Scene back("MaterialBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, loading, nullptr));
		Entity owner = back.GetEntityByUUID(ByName(scene, "ZzMaterialOwner").GetUUID());
		REQUIRE(owner.HasComponent<MeshRendererComponent>());
		CHECK(owner.GetComponent<MeshRendererComponent>().Material == nullptr);
		CHECK(Occurrences(LogText(), "no material is registered as 'zzskin'; it stays null [entity 'ZzMaterialOwner' ") == 1);

		REQUIRE(loading.Add("zzskin", skin.get()));
		Scene again("MaterialAgain");
		REQUIRE(SceneSerializer::FromSaveData(again, tree, loading, nullptr));
		CHECK(again.GetEntityByUUID(ByName(scene, "ZzMaterialOwner").GetUUID()).GetComponent<MeshRendererComponent>().Material == skin.get());
	}

	TEST_CASE("primitive sizes and divisions are capped, in SceneResources and in a scene file")
	{
		const float limit = SceneResources::k_MaxPrimitiveExtent;
		const uint32_t divisions = SceneResources::k_MaxSphereDivisions;

		SceneResources resources;
		CHECK(resources.GetBox(limit, 1.0f, 1.0f) != nullptr);
		CHECK(resources.GetBox(limit * 2.0f, 1.0f, 1.0f) == nullptr);
		CHECK(resources.GetBox(1.0f, std::numeric_limits<float>::quiet_NaN(), 1.0f) == nullptr);
		CHECK(resources.GetSphere(limit * 2.0f, 8, 8) == nullptr);
		CHECK(resources.GetSphere(1.0f, divisions + 1, 8) == nullptr);
		CHECK(resources.GetSphere(1.0f, 8, divisions + 1) == nullptr);
		CHECK(resources.GetSphere(1.0f, 4294967295u, 4294967295u) == nullptr);
		CHECK(resources.GetSphere(1.0f, divisions, 3) != nullptr);

		Scene scene("CappedRefs");
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"ZzCapA\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"sphere:1,100000,100000\"}}},"
			"{\"UUID\":\"2\",\"Name\":\"ZzCapB\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"sphere:1,8,1025\"}}},"
			"{\"UUID\":\"3\",\"Name\":\"ZzCapC\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"box:1e30,1,1\"}}},"
			"{\"UUID\":\"4\",\"Name\":\"ZzCapD\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"box:inf,1,1\"}}},"
			"{\"UUID\":\"5\",\"Name\":\"ZzCapE\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"sphere:1e9,8,8\"}}},"
			"{\"UUID\":\"6\",\"Name\":\"ZzCapF\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"box:2,2,2\"}}}")), resources, nullptr));

		for (uint64_t id = 1; id <= 5; id++)
		{
			Entity entity = scene.GetEntityByUUID(UUID(id));
			REQUIRE(entity.HasComponent<MeshRendererComponent>());
			CHECK(entity.GetComponent<MeshRendererComponent>().Mesh == nullptr);
		}
		CHECK(scene.GetEntityByUUID(UUID(6)).GetComponent<MeshRendererComponent>().Mesh != nullptr);

		const std::string log = LogText();
		CHECK(Occurrences(log, "'sphere:1,100000,100000' is not sphere:radius,rings,segments") == 1);
		CHECK(Occurrences(log, "'sphere:1,8,1025' is not sphere:radius,rings,segments") == 1);
		CHECK(Occurrences(log, "'box:1e30,1,1' is not box:width,height,depth") == 1);
		CHECK(Occurrences(log, "'box:inf,1,1' is not box:width,height,depth") == 1);
		CHECK(Occurrences(log, "'sphere:1e9,8,8' is not sphere:radius,rings,segments") == 1);

		std::unique_ptr<Mesh> huge(Mesh::CreateBox(limit * 2.0f, 1.0f, 1.0f));
		Scene big("HugeBox");
		big.CreateEntity("ZzHugeBox").AddComponent<MeshRendererComponent>(huge.get());
		CHECK(SceneSerializer::ToSaveData(big, resources).ToJson(false).find("\"Mesh\"") == std::string::npos);
		CHECK(Occurrences(LogText(), "[entity 'ZzHugeBox' ") == 1);
	}

	TEST_CASE("a moved-from SceneResources is empty and a scene still saves and loads through it")
	{
		std::unique_ptr<Mesh> mesh(Mesh::CreateBox(2.0f, 2.0f, 2.0f));
		std::unique_ptr<Mesh> other(Mesh::CreateBox(3.0f, 3.0f, 3.0f));

		SceneResources first;
		REQUIRE(first.Add("zzmoved", mesh.get()));
		SceneResources second(std::move(first));
		CHECK(second.Find<Mesh>("zzmoved") == mesh.get());

		CHECK(first.Find<Mesh>("zzmoved") == nullptr);
		CHECK(first.FindAudioClip("zzmoved") == nullptr);
		CHECK(first.NameOf<Mesh>(mesh.get()) == nullptr);
		CHECK_FALSE(first.Add("zzother", other.get()));
		CHECK_FALSE(first.Remove<Mesh>("zzmoved"));
		CHECK(first.GetBox(1.0f, 1.0f, 1.0f) == nullptr);
		CHECK(first.GetSphere(1.0f, 8, 8) == nullptr);
		CHECK(first.GetAssets() == nullptr);
		CHECK(first.GetAudio() == nullptr);

		Scene scene("MovedFrom");
		scene.CreateEntity("ZzMovedFromBox").AddComponent<MeshRendererComponent>(mesh.get());
		const SaveData tree = SceneSerializer::ToSaveData(scene, first);
		CHECK(tree.ToJson(false).find("\"Mesh\":\"box:2,2,2\"") != std::string::npos);

		Scene back("MovedFromBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, first, nullptr));
		Entity entity = back.GetEntityByUUID(ByName(scene, "ZzMovedFromBox").GetUUID());
		REQUIRE(entity.HasComponent<MeshRendererComponent>());
		CHECK(entity.GetComponent<MeshRendererComponent>().Mesh == nullptr);
		CHECK(Occurrences(LogText(), "(the SceneResources was moved from); it stays null [entity 'ZzMovedFromBox' ") == 1);

		SceneResources third;
		third = std::move(second);
		CHECK(third.Find<Mesh>("zzmoved") == mesh.get());
		CHECK(second.Find<Mesh>("zzmoved") == nullptr);
	}

	TEST_CASE("an unresolvable reference reads as null with one warning and the component is still added")
	{
		Scene scene("BadRefs");
		SceneResources resources;
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"A\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"res:zzmissing\",\"Visible\":false}}},"
			"{\"UUID\":\"2\",\"Name\":\"B\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"zzcrate\"}}},"
			"{\"UUID\":\"3\",\"Name\":\"C\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"box:1,2\"}}},"
			"{\"UUID\":\"4\",\"Name\":\"D\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"sphere:0,8,8\"}}},"
			"{\"UUID\":\"5\",\"Name\":\"E\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"asset:zz.glb#0\"},\"Skybox\":{\"Environment\":\"asset:zz.hdr\"}}},"
			"{\"UUID\":\"6\",\"Name\":\"F\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"zzfoo:1\"}}}")), resources, nullptr));

		for (uint64_t id = 1; id <= 6; id++)
		{
			Entity entity = scene.GetEntityByUUID(UUID(id));
			REQUIRE(entity.IsValid());
			REQUIRE(entity.HasComponent<MeshRendererComponent>());
			CHECK(entity.GetComponent<MeshRendererComponent>().Mesh == nullptr);
		}
		CHECK_FALSE(scene.GetEntityByUUID(UUID(1)).GetComponent<MeshRendererComponent>().Visible);
		CHECK(scene.GetEntityByUUID(UUID(5)).GetComponent<SkyboxComponent>().Environment == nullptr);

		const std::string log = LogText();
		CHECK(log.find("no mesh is registered as 'zzmissing'") != std::string::npos);
		CHECK(log.find("the reference 'zzcrate' has no prefix") != std::string::npos);
		CHECK(log.find("'box:1,2' is not box:width,height,depth") != std::string::npos);
		CHECK(log.find("'sphere:0,8,8' is not sphere:radius,rings,segments") != std::string::npos);
		CHECK(log.find("'asset:zz.glb#0' needs a SceneResources with an AssetManager") != std::string::npos);
		CHECK(log.find("'asset:zz.hdr' needs a SceneResources with an AssetManager") != std::string::npos);
		CHECK(log.find("the prefix 'zzfoo:' is not asset:, box:, sphere: or res:") != std::string::npos);
	}

	TEST_CASE("a primitive reference without a SceneResources reads as null with a warning")
	{
		Scene scene("NoResources");
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"A\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"box:9,9,9\"}}}")), nullptr));
		CHECK(scene.GetEntityByUUID(UUID(1)).GetComponent<MeshRendererComponent>().Mesh == nullptr);
		CHECK(LogText().find("'box:9,9,9' needs a SceneResources") != std::string::npos);
	}

	TEST_CASE("a mesh reference to a model needs a submesh index, the others take none")
	{
		Scene scene("Submesh");
		SceneResources resources;
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"A\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"asset:zzmodel.glb\"}}},"
			"{\"UUID\":\"2\",\"Name\":\"B\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"asset:zzmodel.glb#x\"}}}")), resources, nullptr));
		const std::string log = LogText();
		CHECK(log.find("the mesh reference 'asset:zzmodel.glb' needs a #submesh index") != std::string::npos);
		CHECK(log.find("the mesh reference 'asset:zzmodel.glb#x' needs a #submesh index") != std::string::npos);
	}

	TEST_CASE("a mesh reference to a path that contains a # splits at the last one")
	{
		Scene scene("HashPath");
		SceneResources resources;
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"ZzHashA\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"asset:zz#dir/model.glb#3\"}}},"
			"{\"UUID\":\"2\",\"Name\":\"ZzHashB\",\"Components\":{\"MeshRenderer\":{\"Mesh\":\"asset:zz#dir/model.glb\"}}}")), resources, nullptr));
		const std::string log = LogText();
		CHECK(log.find("'asset:zz#dir/model.glb#3' needs a SceneResources with an AssetManager") != std::string::npos);
		CHECK(log.find("the mesh reference 'asset:zz#dir/model.glb#3' needs a #submesh index") == std::string::npos);
		CHECK(log.find("the mesh reference 'asset:zz#dir/model.glb' needs a #submesh index") != std::string::npos);
	}

	TEST_CASE("surface override and sound attenuation round trip, and a default renderer has none")
	{
		Scene scene("Nested");
		Entity a = scene.CreateEntity("A");
		MeshRendererComponent renderer;
		renderer.Shadows = ShadowCasting::ShadowsOnly;
		renderer.ShadowGroups = 6;
		renderer.CullDistance = 25.0f;
		renderer.Static = true;
		renderer.SetSurface(SurfaceOverride().SetEmissiveColor({ 1.0f, 0.5f, 0.25f }).SetEmissiveStrength(3.0f).SetRoughness(0.75f).SetMetallic(1.0f));
		a.AddComponent<MeshRendererComponent>(renderer);

		Entity b = scene.CreateEntity("B");
		b.AddComponent<MeshRendererComponent>();

		Entity c = scene.CreateEntity("C");
		AudioSourceComponent source;
		source.Volume = 0.5f;
		source.Looping = true;
		SoundAttenuation attenuation;
		attenuation.Model = AudioAttenuationModel::Linear;
		attenuation.MaxDistance = 40.0f;
		attenuation.MinGain = 0.25f;
		source.Attenuation = attenuation;
		c.AddComponent<AudioSourceComponent>(source);

		const SaveData tree = SceneSerializer::ToSaveData(scene);
		Scene back("NestedBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, nullptr));

		const MeshRendererComponent& readA = back.GetEntityByUUID(a.GetUUID()).GetComponent<MeshRendererComponent>();
		CHECK(readA.Shadows == ShadowCasting::ShadowsOnly);
		CHECK(readA.ShadowGroups == 6);
		CHECK(readA.CullDistance == 25.0f);
		CHECK(readA.Static);
		REQUIRE(readA.Surface.has_value());
		CHECK(readA.Surface->EmissiveColor == glm::vec3(1.0f, 0.5f, 0.25f));
		CHECK(readA.Surface->EmissiveStrength == 3.0f);
		CHECK(readA.Surface->Roughness == 0.75f);
		CHECK(readA.Surface->Metallic == 1.0f);
		CHECK_FALSE(back.GetEntityByUUID(b.GetUUID()).GetComponent<MeshRendererComponent>().Surface.has_value());

		const AudioSourceComponent& readC = back.GetEntityByUUID(c.GetUUID()).GetComponent<AudioSourceComponent>();
		CHECK(readC.Volume == 0.5f);
		CHECK(readC.Looping);
		CHECK(readC.Clip == nullptr);
		CHECK(readC.Bus == k_MasterBus);
		REQUIRE(readC.Attenuation.has_value());
		CHECK(readC.Attenuation->Model == AudioAttenuationModel::Linear);
		CHECK(readC.Attenuation->MaxDistance == 40.0f);
		CHECK(readC.Attenuation->MinGain == 0.25f);
		CHECK(SceneSerializer::ToSaveData(back).ToJson(false) == tree.ToJson(false));
	}

	TEST_CASE("an audio bus that does not exist reads as the master bus with a warning")
	{
		Scene scene("BadBus");
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"1\",\"Name\":\"A\",\"Components\":{\"AudioSource\":{\"Bus\":\"ZzMusic\",\"Volume\":0.5}}}")), nullptr));
		const AudioSourceComponent& source = scene.GetEntityByUUID(UUID(1)).GetComponent<AudioSourceComponent>();
		CHECK(source.Bus == k_MasterBus);
		CHECK(source.Volume == 0.5f);
		CHECK(LogText().find("the bus 'ZzMusic' in AudioSource does not exist") != std::string::npos);
	}

	TEST_CASE("every component that holds a resource round trips its plain fields")
	{
		std::unique_ptr<Mesh> box(Mesh::CreateBox(1.0f, 1.0f, 1.0f));

		Scene scene("Plain");
		Entity a = scene.CreateEntity("A");
		a.AddComponent<SpriteRendererComponent>(glm::vec4(0.1f, 0.2f, 0.3f, 0.4f));
		TextComponent text;
		text.Text = "Hello";
		text.Size = 2.5f;
		text.Centered = true;
		text.Color = { 1.0f, 0.0f, 0.0f, 1.0f };
		a.AddComponent<TextComponent>(text);
		SkinnedMeshRendererComponent skinned;
		skinned.Visible = false;
		skinned.ShadowGroups = 3;
		a.AddComponent<SkinnedMeshRendererComponent>(skinned);
		ParticleEmitterComponent emitter;
		emitter.Playing = false;
		emitter.RateScale = 2.0f;
		emitter.WorldSpace = false;
		a.AddComponent<ParticleEmitterComponent>(emitter);
		MeshCollider3DComponent collider(box.get(), true);
		collider.Friction = 0.9f;
		a.AddComponent<MeshCollider3DComponent>(collider);
		SkyboxComponent sky;
		sky.Intensity = 2.0f;
		sky.Rotation = 1.5f;
		sky.FollowSun = false;
		sky.Enabled = false;
		a.AddComponent<SkyboxComponent>(sky);

		SceneResources resources;
		const SaveData tree = SceneSerializer::ToSaveData(scene, resources);
		Scene back("PlainBack");
		SceneResources loadResources;
		REQUIRE(SceneSerializer::FromSaveData(back, tree, loadResources, nullptr));

		Entity b = back.GetEntityByUUID(a.GetUUID());
		REQUIRE(b.IsValid());
		CHECK(b.GetComponent<SpriteRendererComponent>().Color == glm::vec4(0.1f, 0.2f, 0.3f, 0.4f));
		CHECK(b.GetComponent<TextComponent>().Text == "Hello");
		CHECK(b.GetComponent<TextComponent>().Size == 2.5f);
		CHECK(b.GetComponent<TextComponent>().Centered);
		CHECK(b.GetComponent<TextComponent>().Font == nullptr);
		CHECK_FALSE(b.GetComponent<SkinnedMeshRendererComponent>().Visible);
		CHECK(b.GetComponent<SkinnedMeshRendererComponent>().ShadowGroups == 3);
		CHECK_FALSE(b.GetComponent<ParticleEmitterComponent>().Playing);
		CHECK(b.GetComponent<ParticleEmitterComponent>().RateScale == 2.0f);
		CHECK_FALSE(b.GetComponent<ParticleEmitterComponent>().WorldSpace);
		CHECK(b.GetComponent<MeshCollider3DComponent>().Convex);
		CHECK(b.GetComponent<MeshCollider3DComponent>().Friction == 0.9f);
		CHECK(b.GetComponent<MeshCollider3DComponent>().Mesh == loadResources.GetBox(1.0f, 1.0f, 1.0f));
		CHECK(b.GetComponent<SkyboxComponent>().Intensity == 2.0f);
		CHECK(b.GetComponent<SkyboxComponent>().Rotation == 1.5f);
		CHECK_FALSE(b.GetComponent<SkyboxComponent>().FollowSun);
		CHECK_FALSE(b.GetComponent<SkyboxComponent>().Enabled);
	}

	struct Ledger
	{
		int Total = 0;
		UUID Owner;
	};

	struct Orphan { int Value = 0; };
	struct Rejected { int Value = 0; };

	int g_LedgerCreated = 0;
	int g_LedgerStarted = 0;
	bool g_LedgerSawFinishedScene = false;

	class LedgerScript : public ScriptableEntity
	{
	public:
		void OnCreate() override
		{
			g_LedgerCreated++;
			Entity entity = GetEntity();
			g_LedgerSawFinishedScene = entity.HasComponent<Ledger>() && entity.GetParent().IsValid() && !entity.IsActive();
		}

		void OnStart() override { g_LedgerStarted++; }
	};

	class OrphanScript : public ScriptableEntity {};

	bool RegisterLedger()
	{
		static const bool s_Registered = SceneSerializer::RegisterComponent<Ledger>("Ledger",
			[](const Ledger& ledger, SaveData& out)
			{
				out["Total"] = ledger.Total;
				out["Owner"] = SceneSerializer::UuidToSaveData(ledger.Owner);
			},
			[](Ledger& ledger, const SaveData& in, const SceneReadContext& context)
			{
				ledger.Total = in.Get("Total", 5);
				ledger.Owner = context.MapEntity(SceneSerializer::UuidFromSaveData(in.Find("Owner")));
			}) && SceneSerializer::RegisterScript<LedgerScript>("LedgerScript");
		return s_Registered;
	}

	TEST_CASE("a registered game component round trips and a missing field keeps the default")
	{
		REQUIRE(RegisterLedger());

		Scene scene("Ledger");
		Entity a = scene.CreateEntity("A");
		Entity b = scene.CreateEntity("B");
		b.AddComponent<Ledger>(Ledger{ 42, a.GetUUID() });
		const SaveData tree = SceneSerializer::ToSaveData(scene);
		const std::string json = tree.ToJson(false);
		CHECK(json.find("\"Ledger\"") != std::string::npos);

		Scene back("LedgerBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, nullptr));
		Entity backB = back.GetEntityByUUID(b.GetUUID());
		REQUIRE(backB.HasComponent<Ledger>());
		CHECK(backB.GetComponent<Ledger>().Total == 42);
		CHECK(backB.GetComponent<Ledger>().Owner == a.GetUUID());
		CHECK_FALSE(back.GetEntityByUUID(a.GetUUID()).HasComponent<Ledger>());

		Scene sparse("LedgerSparse");
		REQUIRE(SceneSerializer::FromSaveData(sparse, Parse(SceneJson("{\"UUID\":\"9\",\"Name\":\"S\",\"Components\":{\"Ledger\":{}}}")), nullptr));
		CHECK(sparse.GetEntityByUUID(UUID(9)).GetComponent<Ledger>().Total == 5);
	}

	TEST_CASE("component registration rejects built-in names, duplicates, empty names and empty callbacks")
	{
		REQUIRE(RegisterLedger());
		const auto write = [](const Rejected&, SaveData&) {};
		const auto read = [](Rejected&, const SaveData&, const SceneReadContext&) {};

		CHECK_FALSE(SceneSerializer::RegisterComponent<Rejected>("Transform3D", write, read));
		CHECK_FALSE(SceneSerializer::RegisterComponent<Rejected>("ID", write, read));
		CHECK_FALSE(SceneSerializer::RegisterComponent<Rejected>("Ledger", write, read));
		CHECK_FALSE(SceneSerializer::RegisterComponent<Rejected>("", write, read));
		CHECK_FALSE(SceneSerializer::RegisterComponent<Rejected>("NoRead", write, nullptr));
		CHECK_FALSE(SceneSerializer::RegisterComponent<Ledger>("LedgerAgain", [](const Ledger&, SaveData&) {}, [](Ledger&, const SaveData&, const SceneReadContext&) {}));

		Scene scene("Rejected");
		scene.CreateEntity("R").AddComponent<Rejected>();
		CHECK(SceneSerializer::ToSaveData(scene).ToJson(false).find("NoRead") == std::string::npos);
	}

	TEST_CASE("an unregistered game component is skipped on save with one warning per type")
	{
		REQUIRE(RegisterLedger());
		const std::string needle = "has no SceneSerializer::RegisterComponent registration";
		const size_t before = Occurrences(LogText(), needle);

		Scene scene("Orphans");
		scene.CreateEntity("One").AddComponent<Orphan>();
		scene.CreateEntity("Two").AddComponent<Orphan>();
		const SaveData tree = SceneSerializer::ToSaveData(scene);
		CHECK(tree.ToJson(false).find("Orphan") == std::string::npos);
		CHECK(Occurrences(LogText(), needle) == before + 1);

		Scene back("OrphansBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, nullptr));
		CHECK(Count(back) == 2);
	}

	TEST_CASE("an unknown component name in a file warns once per entity and the entity still loads")
	{
		Scene scene("UnknownGame");
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson("{\"UUID\":\"1\",\"Name\":\"U\",\"Components\":{\"NobodyRegisteredThis\":{\"X\":1}}}")), nullptr));
		CHECK(Count(scene) == 1);
		CHECK(LogText().find("unknown component 'NobodyRegisteredThis'") != std::string::npos);
	}

	TEST_CASE("MapEntity is the identity in a scene load")
	{
		REQUIRE(RegisterLedger());
		Scene scene("MapIdentity");
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson(
			"{\"UUID\":\"100\",\"Name\":\"A\"},{\"UUID\":\"101\",\"Name\":\"B\",\"Components\":{\"Ledger\":{\"Total\":1,\"Owner\":\"100\"}}},"
			"{\"UUID\":\"102\",\"Name\":\"C\",\"Components\":{\"Ledger\":{\"Total\":2,\"Owner\":777}}}")), nullptr));
		CHECK(scene.GetEntityByUUID(UUID(101)).GetComponent<Ledger>().Owner == UUID(100));
		CHECK(scene.GetEntityByUUID(UUID(102)).GetComponent<Ledger>().Owner == UUID(777));
		CHECK(SceneSerializer::UuidFromSaveData(nullptr) == UUID());
		CHECK(SceneSerializer::UuidToSaveData(UUID()).IsNull());
	}

	TEST_CASE("a registered script saves its name and attaches after the scene is built, then starts with the scene")
	{
		REQUIRE(RegisterLedger());
		Scene scene("ScriptSave");
		Entity parent = scene.CreateEntity("Parent");
		Entity child = scene.CreateEntity("Child");
		child.SetParent(parent);
		child.AddComponent<Ledger>(Ledger{ 3, parent.GetUUID() });
		child.SetActive(false);
		child.AddScript<LedgerScript>();
		const SaveData tree = SceneSerializer::ToSaveData(scene);
		CHECK(tree.ToJson(false).find("\"LedgerScript\"") != std::string::npos);

		g_LedgerCreated = 0;
		g_LedgerStarted = 0;
		Scene back("ScriptBack");
		REQUIRE(SceneSerializer::FromSaveData(back, tree, nullptr));
		CHECK(g_LedgerCreated == 1);
		CHECK(g_LedgerSawFinishedScene);
		CHECK(g_LedgerStarted == 0);
		CHECK(back.GetEntityByUUID(child.GetUUID()).HasScript<LedgerScript>());
		CHECK_FALSE(back.GetEntityByUUID(parent.GetUUID()).HasScript<LedgerScript>());

		back.GetEntityByUUID(child.GetUUID()).SetActive(true);
		back.OnStart();
		back.OnUpdate(1.0f / 60.0f);
		CHECK(g_LedgerStarted == 1);
		back.OnStop();
	}

	TEST_CASE("an unknown script name warns and an unregistered script type is skipped on save with one warning")
	{
		Scene scene("ScriptUnknown");
		REQUIRE(SceneSerializer::FromSaveData(scene, Parse(SceneJson("{\"UUID\":\"1\",\"Name\":\"A\",\"Script\":\"NoSuchScript\"},{\"UUID\":\"2\",\"Name\":\"B\",\"Script\":\"NoSuchScript\"}")), nullptr));
		CHECK(Count(scene) == 2);
		CHECK_FALSE(ByName(scene, "A").GetScript<ScriptableEntity>());
		CHECK(Occurrences(LogText(), "script 'NoSuchScript' has no SceneSerializer::RegisterScript registration") >= 1);

		const std::string needle = "OrphanScript has no SceneSerializer::RegisterScript registration";
		const size_t before = Occurrences(LogText(), needle);
		Scene orphans("ScriptOrphans");
		orphans.CreateEntity("X").AddScript<OrphanScript>();
		orphans.CreateEntity("Y").AddScript<OrphanScript>();
		const SaveData tree = SceneSerializer::ToSaveData(orphans);
		CHECK(tree.ToJson(false).find("\"Script\"") == std::string::npos);
		CHECK(Occurrences(LogText(), needle) == before + 1);
	}

	TEST_CASE("script registration rejects an empty name, a duplicate name and a duplicate type")
	{
		REQUIRE(RegisterLedger());
		CHECK_FALSE(SceneSerializer::RegisterScript<OrphanScript>(""));
		CHECK_FALSE(SceneSerializer::RegisterScript<OrphanScript>("LedgerScript"));
		CHECK_FALSE(SceneSerializer::RegisterScript<LedgerScript>("LedgerScriptTwo"));
	}

	TEST_CASE("Load reads an absolute path from disk, recovers a missing or corrupt file from .bak")
	{
		const std::filesystem::path directory = std::filesystem::temp_directory_path() / "DingoSceneLoadFallback";
		std::filesystem::remove_all(directory);
		const std::filesystem::path file = directory / "level.dscene";

		Scene source("Source");
		source.CreateEntity("Kept");
		REQUIRE(SceneSerializer::Save(source, file));
		source.CreateEntity("Second");
		REQUIRE(SceneSerializer::Save(source, file));

		Scene loaded("Loaded");
		std::string error;
		REQUIRE(SceneSerializer::Load(loaded, file, &error));
		CHECK(Count(loaded) == 2);

		std::filesystem::remove(file);
		Scene recovered("Recovered");
		REQUIRE(SceneSerializer::Load(recovered, file, &error));
		CHECK(Count(recovered) == 1);
		CHECK(ByName(recovered, "Kept").IsValid());

		{
			std::ofstream broken(file, std::ios::binary | std::ios::trunc);
			broken << "{ not json";
		}
		Scene fromBackup("FromBackup");
		REQUIRE(SceneSerializer::Load(fromBackup, file, &error));
		CHECK(ByName(fromBackup, "Kept").IsValid());

		std::filesystem::remove(directory / "level.dscene.bak");
		Scene untouched("Untouched");
		untouched.CreateEntity("Survivor");
		error.clear();
		CHECK_FALSE(SceneSerializer::Load(untouched, file, &error));
		CHECK_FALSE(error.empty());
		CHECK(Count(untouched) == 1);

		std::filesystem::remove_all(directory);
	}

	TEST_CASE("Load recovers a relative path that only has its .bak left from the VFS root")
	{
		const std::filesystem::path directory = std::filesystem::temp_directory_path() / "DingoSceneLoadRooted";
		std::filesystem::remove_all(directory);
		const std::filesystem::path file = directory / "level.dscene";

		Scene source("Source");
		source.CreateEntity("Kept");
		REQUIRE(SceneSerializer::Save(source, file));
		REQUIRE(SceneSerializer::Save(source, file));
		std::filesystem::remove(file);

		const std::filesystem::path previousRoot = VirtualFileSystem::GetRoot();
		VirtualFileSystem::SetRoot(directory);

		Scene recovered("Recovered");
		std::string error;
		const bool loaded = SceneSerializer::Load(recovered, "level.dscene", &error);
		VirtualFileSystem::SetRoot(previousRoot);

		REQUIRE(loaded);
		CHECK(ByName(recovered, "Kept").IsValid());
		std::filesystem::remove_all(directory);
	}

}
