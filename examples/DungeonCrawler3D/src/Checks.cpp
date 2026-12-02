#include "Checks.h"
#include "DungeonGenerator.h"
#include "DungeonResources.h"
#include "GameScripts.h"

#include <DingoEngine.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

namespace
{
	constexpr const char* k_ScenePath = "scenes/dungeon.dscene";

	std::string ReadBytes(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}

	Dingo::Entity FindByName(Dingo::Scene& scene, const std::string& name)
	{
		Dingo::Entity found;
		scene.ForEachEntity([&](Dingo::Entity entity)
		{
			if (!found.IsValid() && entity.GetName() == name)
				found = entity;
		});
		return found;
	}

	int CountByName(Dingo::Scene& scene, const std::string& name)
	{
		int count = 0;
		scene.ForEachEntity([&](Dingo::Entity entity)
		{
			if (entity.GetName() == name)
				++count;
		});
		return count;
	}
}

namespace Dingo
{

	void DungeonChecks::Check(bool passed, const std::string& name)
	{
		if (passed)
		{
			++m_Passed;
			DE_INFO("[PASS] {}", name);
		}
		else
		{
			++m_Failed;
			DE_ERROR("[FAIL] {}", name);
		}
	}

	void DungeonChecks::Finish()
	{
		DE_INFO("DUNGEON CHECK: {} passed, {} failed", m_Passed, m_Failed);
		Application::Get().Close();
	}

	void DungeonChecks::Run(Scene& live, DungeonResources& resources)
	{
		CheckSceneFile(resources);
		CheckRoundTrip(resources);
		CheckPrefabs(resources);
		CheckGenerated(live);
		Finish();
	}

	void DungeonChecks::CheckSceneFile(DungeonResources& resources)
	{
		Scene scene("check-scene");
		std::string error;
		const bool loaded = SceneSerializer::Load(scene, k_ScenePath, resources.GetSceneResources(), &error);
		Check(loaded, "scene file: dungeon.dscene loads" + (loaded ? std::string() : " (" + error + ")"));
		if (!loaded)
			return;

		bool named = true;
		for (const char* name : { "Camera", "Sun", "GameController", "Hud" })
			named = named && FindByName(scene, name).IsValid();
		Check(named, "scene file: Camera, Sun, GameController and Hud are there");

		Check(scene.GetScriptsOfType<DungeonControllerScript>().size() == 1 && scene.GetScriptsOfType<HudScript>().size() == 1,
			"scene file: the controller and HUD scripts attach");

		Entity camera = FindByName(scene, "Camera");
		Check(camera.IsValid() && camera.HasComponent<CameraComponent>()
			&& camera.GetComponent<CameraComponent>().Primary
			&& camera.GetComponent<CameraComponent>().Type == CameraComponent::ProjectionType::Perspective,
			"scene file: the Camera is the primary perspective camera");

		Entity sun = FindByName(scene, "Sun");
		Check(sun.IsValid() && sun.HasComponent<DirectionalLightComponent>() && sun.HasComponent<AmbientLightComponent>(),
			"scene file: the Sun has a directional and an ambient light");
	}

	void DungeonChecks::CheckRoundTrip(DungeonResources& resources)
	{
		SceneResources& refs = resources.GetSceneResources();

		Scene scene("check-roundtrip");
		std::string error;
		if (!SceneSerializer::Load(scene, k_ScenePath, refs, &error))
		{
			Check(false, "round trip: dungeon.dscene loads (" + error + ")");
			return;
		}

		const SaveData first = SceneSerializer::ToSaveData(scene, refs);
		Scene reloaded("check-reloaded");
		const bool fromData = SceneSerializer::FromSaveData(reloaded, first, refs, &error);
		Check(fromData && SceneSerializer::ToSaveData(reloaded, refs) == first, "round trip: the saved tree survives a reload unchanged");

		std::error_code ec;
		const std::filesystem::path dir = std::filesystem::temp_directory_path() / "dingo-dungeon-check";
		std::filesystem::remove_all(dir, ec);
		const std::filesystem::path fileA = dir / "a.dscene";
		const std::filesystem::path fileB = dir / "b.dscene";

		bool bytesEqual = false;
		if (SceneSerializer::Save(scene, fileA, refs))
		{
			const auto data = SaveData::ReadFile(fileA, &error);
			Scene again("check-resave");
			if (data && SceneSerializer::FromSaveData(again, *data, refs, &error) && SceneSerializer::Save(again, fileB, refs))
			{
				const std::string a = ReadBytes(fileA);
				bytesEqual = !a.empty() && a == ReadBytes(fileB);
			}
		}
		Check(bytesEqual, "round trip: saving, loading and saving again gives the same bytes");
		std::filesystem::remove_all(dir, ec);
	}

	void DungeonChecks::CheckPrefabs(DungeonResources& resources)
	{
		const DungeonPrefabs& prefabs = resources.GetPrefabs();
		Scene scene("check-prefabs");

		const auto instantiate = [&](const char* name, const Prefab* prefab) -> Entity
		{
			Entity entity;
			if (prefab)
				entity = scene.Instantiate(*prefab, resources.GetSceneResources());
			Check(entity.IsValid(), std::string("prefab: ") + name + " loads and instantiates");
			return entity;
		};

		Entity floor = instantiate("floor", prefabs.Floor);
		Check(floor.IsValid() && floor.GetComponent<MeshRendererComponent>().Mesh != nullptr, "prefab: floor resolves its box mesh");

		Entity wall = instantiate("wall", prefabs.Wall);
		Check(wall.IsValid() && wall.GetComponent<MeshRendererComponent>().Mesh != nullptr, "prefab: wall resolves its box mesh");

		Entity player = instantiate("player", prefabs.Player);
		Check(player.IsValid() && scene.GetScriptsOfType<PlayerScript>().size() == 1, "prefab: player resolves its script");

		Entity skeleton = instantiate("skeleton", prefabs.Skeleton);
		Check(skeleton.IsValid() && scene.GetScriptsOfType<EnemyScript>().size() == 1, "prefab: skeleton resolves its script");

		Entity treasure = instantiate("treasure", prefabs.Treasure);
		Check(treasure.IsValid() && scene.GetScriptsOfType<TreasureScript>().size() == 1, "prefab: treasure resolves its script");
		Check(treasure.IsValid() && resources.GetGlowMaterial() != nullptr
			&& treasure.GetComponent<MeshRendererComponent>().Material == resources.GetGlowMaterial(),
			"prefab: treasure resolves res:treasure-glow");
	}

	void DungeonChecks::CheckGenerated(Scene& live)
	{
		std::vector<DungeonControllerScript*> controllers;
		live.GetScriptsOfType(controllers);
		Check(controllers.size() == 1, "generated: the live scene has one controller");
		if (controllers.size() != 1)
			return;

		const GameContext& context = controllers.front()->GetContext();
		DungeonParams params;
		params.Seed = context.Seed;
		const GeneratedDungeon dungeon = GenerateDungeon(params);

		int walls = 0;
		for (const std::string& row : dungeon.Map)
			for (const char cell : row)
				walls += (cell == '#') ? 1 : 0;

		const int liveWalls = CountByName(live, "Wall");
		const int liveEnemies = static_cast<int>(live.GetScriptsOfType<EnemyScript>().size());
		const int liveTreasure = static_cast<int>(live.GetScriptsOfType<TreasureScript>().size());
		DE_INFO("dungeon seed {}: {} walls, {} enemies, {} treasures", context.Seed, liveWalls, liveEnemies, liveTreasure);

		Check(liveWalls == walls, "generated: the wall count matches the generator");
		Check(liveEnemies == static_cast<int>(dungeon.EnemySpawns.size()), "generated: the enemy count matches the generator");
		Check(liveTreasure == static_cast<int>(dungeon.TreasureSpawns.size()) && context.TotalTreasure == liveTreasure,
			"generated: the treasure count matches the generator");
		Check(context.Player.IsValid(), "generated: the player spawned");
	}

}
