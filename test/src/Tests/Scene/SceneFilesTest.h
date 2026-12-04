#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include "DingoEngine/Graphics/IrradianceVolume.h"

#include <string>

namespace Dingo
{

	// Saves a Scene holding every serialisable built-in component at non-default values, with its
	// meshes, material, texture, font, model, sky, particle effect, audio clip and bus referenced
	// through a SceneResources, to a JSON scene file and loads it into a second Scene: exact field
	// equality, the references each field reads back as, names, parents, joints, child order and
	// active flags, a byte-stable re-save, then the loaded scene is started, simulated and drawn
	// (3D, then its sprite and text), and a load into a running scene is checked. The loaded scene
	// is shown beside its entity tree; check results show in the Properties panel and the log.
	class SceneFilesTest : public GraphicsTest
	{
	public:
		SceneFilesTest() = default;
		virtual ~SceneFilesTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

		Texture* GetResult() override { return Renderer::GetSwapChainFramebuffer()->GetAttachment(0); }

	private:
		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

	private:
		TestChecks m_Checks;

		Scene* m_Scene = nullptr;
		SceneResources* m_Resources = nullptr;
		Mesh*  m_BoxMesh = nullptr;
		Mesh*  m_SphereMesh = nullptr;
		Material*       m_Skin = nullptr;
		Environment*    m_Sky = nullptr;
		IrradianceVolume* m_GIVolume = nullptr;
		ParticleEffect* m_Effect = nullptr;
		AudioBusId      m_Bus = k_InvalidBus;
		std::string m_FilePath;

		PerspectiveCamera m_Camera;
	};

}
