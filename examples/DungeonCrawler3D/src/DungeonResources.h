#pragma once
#include <DingoEngine.h>

namespace Dingo
{

	// The prefabs the generator spawns, loaded through the AssetManager. A hot reload keeps each
	// pointer and swaps the tree inside it, so these stay valid for the life of the layer.
	struct DungeonPrefabs
	{
		Prefab* Floor = nullptr;
		Prefab* Wall = nullptr;
		Prefab* Player = nullptr;
		Prefab* Skeleton = nullptr;
		Prefab* Treasure = nullptr;
	};

	// What a scene file or a prefab refers to by name: the treasure glow material (registered as
	// "treasure-glow") and the prefab files. The layer owns one, and it outlives every scene
	// loaded through its SceneResources.
	class DungeonResources
	{
	public:
		DungeonResources() = default;
		~DungeonResources();
		DungeonResources(const DungeonResources&) = delete;
		DungeonResources& operator=(const DungeonResources&) = delete;

		// Builds the glow shader and material and the SceneResources that registers it.
		void Create();
		// False when a prefab file is missing or invalid (logged).
		bool LoadPrefabs();
		void Destroy();

		// 0..1: how far the treasure tint moves toward the glow colour.
		void SetGlowIntensity(float intensity);

		SceneResources& GetSceneResources() { return m_SceneResources; }
		const DungeonPrefabs& GetPrefabs() const { return m_Prefabs; }
		Material* GetGlowMaterial() const { return m_GlowMaterial; }

	private:
		SceneResources m_SceneResources;
		DungeonPrefabs m_Prefabs;
		Shader* m_GlowShader = nullptr;
		Material* m_GlowMaterial = nullptr;
	};

}
