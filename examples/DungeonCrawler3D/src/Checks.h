#pragma once

#include <string>

namespace Dingo
{

	class Scene;
	class DungeonResources;

	// Self-test behind --check: loads the scene file and the prefabs into scratch scenes, checks the
	// live scene against the generator, then closes the application.
	class DungeonChecks
	{
	public:
		void Run(Scene& live, DungeonResources& resources);

	private:
		void CheckSceneFile(DungeonResources& resources);
		void CheckRoundTrip(DungeonResources& resources);
		void CheckPrefabs(DungeonResources& resources);
		void CheckGenerated(Scene& live);
		void Check(bool passed, const std::string& name);
		void Finish();

	private:
		int m_Passed = 0;
		int m_Failed = 0;
	};

}
