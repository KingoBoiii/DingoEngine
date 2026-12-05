#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace Dingo
{

	// Irradiance volumes (Renderer3D::SubmitIrradianceVolume) in a 4 x 3 x 4 m room split by a wall into a
	// half with a ceiling opening and a closed half, baked in-process, one scene per frame on a 320 x 180 target:
	//  1. a scene with no volume and the same scene with the volume submitted but GI disabled read the same bytes;
	//  2. a floor point the sun does not reach, in the open half, is brighter with GI on than off;
	//  3. a floor point in the closed half is not brighter with GI on, and far darker than check 2's point;
	//  4. the composed probe buffer matches the CPU compose, inactive probes included;
	//  5. two scenes with different suns in one frame each recompose and render as they do alone, the probe
	//     buffer holds the second scene's compose, and a repeated scene recomposes nothing;
	//  6. the panel shows eight tiles, each rendered every frame: the PBR room with GI on and off, the lit room
	//     with GI on, the GI-only view of both materials, the probe spheres, and uniform fog over the room with GI on and off;
	//  7. a probe buffer that regrows between two scenes of two volumes composes both volumes' ranges and
	//     renders as a fresh frame does;
	//  8. a Scene with the room's static mesh under a GIVolumeComponent that is itself under an offset anchor
	//     bakes through GIBake to the direct baker's probes (a), is not stale until a baked mesh or the bake
	//     settings change (b: moving the volume with its room, a mesh far outside it or a last-bit float
	//     change keeps it fresh, and so does the same content created in another entity order), and Scene::SubmitLights composes and renders
	//     exactly what SubmitIrradianceVolume does at the volume's world position (c, d);
	//     e. a room with a textured PBR material bakes, across frames, to the direct baker's probes with the
	//        albedo and emission the gather formula gives;
	//     f. a room whose PBR material has no textures bakes inside one Run();
	//     g. a .dgi saved from check 8a loads through the AssetManager, is found again by FindHandle, round-trips
	//        through a scene file as an `asset:` reference, and Reload swaps its data in place;
	//  9. a lit material: no volume and a disabled GI render the same bytes (a), the open half's shadowed floor is
	//     brighter with GI than without (b), the closed half's floor is not and stays below half the open point (c);
	// 10. the GI-only view of a PBR (a-c) and a lit (d-f) material shows the irradiance alone: a sunlit floor point
	//     reads far below its normal render, the open half stays above the closed half, and with GI disabled or no
	//     volume the view is the flat ambient, byte for byte the same;
	// 11. the probe spheres add exactly one draw call and change the image at the probes' projected centres, an
	//     inactive probe is red, and the volume's debug record matches the bake;
	// 12. uniform fog over a black room: the open half's fog is brighter with GI on than off, the closed half's is
	//     darker, and a scene with no volume equals the one with GI disabled.
	class GlobalIlluminationTest : public GraphicsTest
	{
	public:
		GlobalIlluminationTest() = default;
		virtual ~GlobalIlluminationTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }
		using VolumeList = std::vector<std::pair<const IrradianceVolume*, glm::vec3>>;
		Renderer3D::Statistics RenderScene(Renderer3D& renderer, Material* material, Framebuffer* target, const glm::vec3& sun, bool volume, Material* casters = nullptr);
		Renderer3D::Statistics RenderVolumes(Renderer3D& renderer, Material* material, Framebuffer* target, const glm::vec3& sun, const VolumeList& volumes, Material* casters = nullptr);
		void ReadTarget(size_t slot, Framebuffer* target);
		void ReadProbes(size_t slot, uint32_t probes);
		void StepOff();
		void StepOn();
		void StepSecondSun();
		void StepTwoScenes();
		void StepRepeat();
		void StepRegrowB();
		void StepRegrowC();
		void StepRegrowD();
		void StepRegrowCheck();
		void StepFeatures();
		void StepFeaturesCheck();
		void CheckLit();
		void CheckGiView();
		void CheckProbes();
		void CheckFog();
		void RenderPanel();
		void StepScene();
		void StepSceneCheck();
		Renderer3D::Statistics RenderOffset(Framebuffer* target, bool viaScene);
		void CheckSceneBake();
		void CheckPlainPbr();
		void StepPbrBake();
		void CheckPbrBake();
		void CheckAssetVolume(const IrradianceVolumeData& second);
		void CheckCompose(size_t slot, const std::vector<uint8_t>& composeBytes, const std::string& label, uint32_t volumeSlot = 0, uint32_t firstProbe = 0, uint32_t totalProbes = 0);

	private:
		static constexpr size_t k_Targets = 25;
		static constexpr size_t k_Tiles = 8;

		TestChecks m_Checks;
		std::shared_ptr<int> m_Alive;
		uint32_t m_Frame = 0;
		size_t m_NextStep = 0;
		std::vector<std::function<void()>> m_Steps;

		Renderer3D* m_Renderer = nullptr;
		Renderer3D* m_View = nullptr;
		Material* m_Material = nullptr;
		Material* m_ViewMaterial = nullptr;
		Material* m_LitMaterial = nullptr;
		Material* m_ViewLit = nullptr;
		Renderer3D* m_Fog = nullptr;
		Material* m_FogBlack = nullptr;
		Material* m_FogView = nullptr;
		bool m_FogScene = false;
		Renderer3D* m_Regrow = nullptr;
		Material* m_RegrowMaterial = nullptr;
		IrradianceVolume* m_Volume2 = nullptr;
		IrradianceVolume* m_Big = nullptr;
		uint32_t m_BigProbes = 0;
		Mesh* m_Room = nullptr;
		Mesh* m_RoomFront = nullptr;
		Mesh* m_RoomBack = nullptr;
		IrradianceVolume* m_Volume = nullptr;
		IrradianceVolumeData m_Baked;
		Framebuffer* m_Targets[k_Targets] = {};
		Framebuffer* m_Tiles[k_Tiles] = {};

		TexturePixels m_Pixels[k_Targets];
		std::vector<uint8_t> m_Probes[3];
		std::vector<uint8_t> m_Compose[3];
		Renderer3D::Statistics m_Stats[22];
		uint32_t m_DebugCount = 0;
		uint32_t m_DebugProbes = 0;
		uint32_t m_DebugInactive = 0;
		uint32_t m_DebugSunChannels = 0;
		uint64_t m_DebugBytes = 0;
		glm::mat4 m_ViewProjection{ 1.0f };
		uint32_t m_ProbeCount = 0;
		double m_BakeMs = 0.0;

		std::unique_ptr<Scene> m_Scene;
		Entity m_SceneVolume;
		Entity m_SceneRoom;
		IrradianceVolume* m_SceneData = nullptr;
		std::vector<uint8_t> m_SceneCompose[2];
		Entity m_SceneAnchor;
		IrradianceVolumeData m_SceneBake;

		std::unique_ptr<Scene> m_PbrScene;
		Entity m_PbrVolume;
		GIBake m_PbrBake;
		Texture* m_AlbedoMap = nullptr;
		Texture* m_MetallicRoughnessMap = nullptr;
		Material* m_PbrMaterial = nullptr;
		Material* m_PlainMaterial = nullptr;
		uint32_t m_PbrFrames = 0;
		bool m_PbrPending = false;
	};

}
