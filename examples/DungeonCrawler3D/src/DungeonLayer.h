#pragma once
#include <DingoEngine.h>

#include "DungeonResources.h"

namespace Dingo
{

	// A thin host for the 3D dungeon-crawler scene. The layer owns the SceneManager and the
	// DungeonResources, loads assets/scenes/dungeon.dscene (settings, camera, sun, the controller and
	// the HUD), binds the controller to the resources, and then only drives update / render and the
	// R-to-restart. Building the procedural dungeon from the prefabs, the player, enemies, treasure,
	// the follow camera and the HUD all live in ScriptableEntity scripts (see GameScripts.h).
	class DungeonLayer : public Layer
	{
	public:
		DungeonLayer() : Layer("DungeonCrawler3D") {}
		virtual ~DungeonLayer() = default;

		void OnAttach() override;
		void OnDetach() override;
		void OnUpdate(float deltaTime) override;

	private:
		bool LoadScene();
		void RestartScene(); // tear down + reload the scene file with a fresh controller (R key)

	private:
		DungeonResources m_Resources;
		SceneManager m_SceneManager;
		Scene* m_Scene = nullptr; // owned by m_SceneManager
		bool m_Ready = false;
		bool m_CheckMode = false;
		bool m_CheckDone = false;
		int m_Frames = 0;
	};

}
