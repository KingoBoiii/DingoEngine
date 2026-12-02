#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <string>

namespace Dingo
{

	// Saves a small crate (a root with a body, a lid, a hinge constraint, a particle emitter with an
	// event binding, a tether to an entity outside the prefab, and an inactive grandchild) as a
	// `.dprefab`, loads it through the AssetManager and instantiates it into a running Scene three
	// times (with a parent, with a rotation, and from a script's OnUpdate): fresh UUIDs, internal
	// references pointing at each copy, the outside reference kept, root overrides, bodies and
	// constraints built, script hooks, and a Reload and a hot reload that leave the existing instances alone. The
	// instances are drawn beside their entity trees; check results show in the Properties panel and the log.
	class PrefabsTest : public GraphicsTest
	{
	public:
		PrefabsTest() = default;
		virtual ~PrefabsTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

		Texture* GetResult() override { return Renderer::GetSwapChainFramebuffer()->GetAttachment(0); }

	private:
		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }
		void UpdateHotReload(float deltaTime);

	private:
		TestChecks m_Checks;

		Scene* m_Scene = nullptr;
		SceneResources* m_Resources = nullptr;
		Mesh*  m_BoxMesh = nullptr;
		Material*       m_Skin = nullptr;
		ParticleEffect* m_Effect = nullptr;
		std::string m_FilePath;
		AssetHandle m_PrefabHandle;
		bool m_PrefabLoaded = false;

		Prefab* m_HotPrefab = nullptr;
		Entity m_HotInstance;
		size_t m_HotInstanceSize = 0;
		size_t m_HotEntityCount = 0;
		uint64_t m_HotId = 0;
		float m_HotTimer = 0.0f;
		int m_HotStage = 0;
		bool m_HotReloadWas = false;
		int m_HotKeptWarnings = 0;

		PerspectiveCamera m_Camera;
	};

}
