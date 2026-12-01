#include "depch.h"
#include "DingoEngine/Scene/SceneManager.h"
#include "DingoEngine/Scene/Scene.h"
#include "DingoEngine/Scene/SceneRenderer.h"

#include "DingoEngine/Runtime/Application.h"

namespace Dingo
{

	SceneManager::~SceneManager()
	{
		Clear();
	}

	Scene* SceneManager::CreateScene(const std::string& name)
	{
		return CreateScene(name, SceneParams());
	}

	Scene* SceneManager::CreateScene(const std::string& name, const SceneParams& params)
	{
		if (auto it = m_Scenes.find(name); it != m_Scenes.end())
		{
			DE_CORE_WARN("SceneManager: scene '{}' already exists; returning the existing scene.", name);
			return it->second;
		}

		Scene* scene = new Scene(name, params);
		m_Scenes[name] = scene;
		return scene;
	}

	Scene* SceneManager::GetScene(const std::string& name) const
	{
		auto it = m_Scenes.find(name);
		return it != m_Scenes.end() ? it->second : nullptr;
	}

	bool SceneManager::HasScene(const std::string& name) const
	{
		return m_Scenes.contains(name);
	}

	bool SceneManager::SetActiveScene(const std::string& name)
	{
		auto it = m_Scenes.find(name);
		if (it == m_Scenes.end())
		{
			DE_CORE_ERROR("SceneManager: cannot activate unknown scene '{}'.", name);
			return false;
		}

		Scene* target = it->second;
		if (target == m_ActiveScene)
			return true; // already active — no lifecycle churn

		if (m_ActiveScene)
			m_ActiveScene->OnStop();
		m_ActiveScene = target;
		m_ActiveSceneName = name;
		m_ActiveScene->OnStart();
		return true;
	}

	void SceneManager::OnUpdate(float deltaTime)
	{
		if (!m_ActiveScene)
			return;

		m_ActiveScene->OnUpdate(deltaTime);

		// A script may have called Scene::RequestSceneTransition this frame. Drain it
		// here (once per frame, after the scene it belongs to has updated) so a script
		// can trigger a Menu -> Game -> GameOver style switch without reaching this
		// SceneManager directly. SetActiveScene's OnStart clears the request on the
		// (now active) target scene, so no separate clear is needed for that side; the
		// outgoing scene's OnStop clears its own in case it wasn't consumed for some reason.
		if (m_ActiveScene->HasPendingSceneTransition())
		{
			const std::string requested = m_ActiveScene->GetPendingSceneTransition();
			m_ActiveScene->ClearPendingSceneTransition();
			SetActiveScene(requested);
		}
	}

	void SceneManager::OnRender()
	{
		if (m_ActiveScene && !Application::Get().IsHeadless())
			Application::Get().GetSceneRenderer().Render(*m_ActiveScene);
	}

	void SceneManager::Clear()
	{
		for (auto& [name, scene] : m_Scenes)
			delete scene;

		m_Scenes.clear();
		m_ActiveScene = nullptr;
		m_ActiveSceneName.clear();
	}

}
