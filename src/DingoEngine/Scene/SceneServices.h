#pragma once

namespace Dingo
{
	class AudioEngine;
	class SceneRenderer;
}

namespace Dingo::Internal
{

	// Engine-internal. Scene sits below Runtime, so Application hands scenes its audio engine and
	// scene renderer through this slot: set once both exist, cleared before either is destroyed. A
	// scene that outlives the Application (a static-lifetime one) sees nulls. Main thread only.
	struct SceneServices
	{
		AudioEngine* Audio = nullptr;
		// Null while headless.
		SceneRenderer* Renderer = nullptr;
	};

	void SetSceneServices(const SceneServices& services);
	void ClearSceneServices();
	const SceneServices& GetSceneServices();

}
