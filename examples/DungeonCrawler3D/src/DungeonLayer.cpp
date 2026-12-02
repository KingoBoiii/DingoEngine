#include "DungeonLayer.h"
#include "GameScripts.h"
#include "Checks.h"

#include <string>
#include <vector>

namespace
{
	constexpr const char* k_SceneName = "Dungeon Crawler 3D";
	constexpr const char* k_ScenePath = "scenes/dungeon.dscene";
	constexpr int k_CheckFrame = 5;
}

namespace Dingo
{

	void DungeonLayer::OnAttach()
	{
		RegisterGameScripts();
		m_Resources.Create();

		if (!m_Resources.LoadPrefabs())
		{
			DE_ERROR("Dungeon Crawler 3D: a prefab under prefabs/ is missing or invalid.");
			Application::Get().Close();
			return;
		}

		m_Scene = m_SceneManager.CreateScene(k_SceneName);
		if (!LoadScene())
		{
			Application::Get().Close();
			return;
		}

		m_CheckMode = Application::Get().GetCommandLineArgs().Get("check").has_value();
		m_SceneManager.SetActiveScene(k_SceneName); // starts it: the controller builds, then physics
		m_Ready = true;
	}

	void DungeonLayer::OnDetach()
	{
		if (m_Scene)
		{
			m_Scene->OnStop(); // explicit teardown (stops physics)
			m_Scene->Clear();  // entities hold the glow material the resources destroy next
		}
		m_Resources.Destroy();
	}

	void DungeonLayer::OnUpdate(float deltaTime)
	{
		if (!m_Ready)
			return;

		if (Input::IsKeyPressed(Key::Escape))
			Application::Get().Close();

		if (Input::IsKeyPressed(Key::R))
			RestartScene();

		m_SceneManager.OnUpdate(deltaTime); // scripts + physics
		m_SceneManager.OnRender();          // 3D world + 2D HUD overlay

		if (m_CheckMode && !m_CheckDone && ++m_Frames >= k_CheckFrame)
		{
			m_CheckDone = true;
			DungeonChecks().Run(*m_Scene, m_Resources);
		}
	}

	bool DungeonLayer::LoadScene()
	{
		std::string error;
		if (!SceneSerializer::Load(*m_Scene, k_ScenePath, m_Resources.GetSceneResources(), &error))
		{
			DE_ERROR("Dungeon Crawler 3D: could not load {}: {}", k_ScenePath, error);
			return false;
		}

		std::vector<DungeonControllerScript*> controllers;
		m_Scene->GetScriptsOfType(controllers);
		if (controllers.empty())
		{
			DE_ERROR("Dungeon Crawler 3D: {} has no DungeonController script.", k_ScenePath);
			return false;
		}

		controllers.front()->SetResources(&m_Resources);
		return true;
	}

	void DungeonLayer::RestartScene()
	{
		// Stop physics, destroy every entity, then reload the scene file: its controller's OnStart
		// rolls a fresh procedural dungeon and OnStart runs before physics restarts.
		m_Scene->OnStop();
		m_Scene->Clear();
		if (!LoadScene())
		{
			Application::Get().Close();
			return;
		}
		m_Scene->OnStart();
	}

}
