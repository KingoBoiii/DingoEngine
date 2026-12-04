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
	//  7. a probe buffer that regrows between two scenes of two volumes composes both volumes' ranges and
	//     renders as a fresh frame does;
	//  6. the panel shows the room with GI on (left) and off (right) lit by sun A.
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
		Renderer3D::Statistics RenderScene(Renderer3D& renderer, Material* material, Framebuffer* target, const glm::vec3& sun, bool volume);
		Renderer3D::Statistics RenderVolumes(Renderer3D& renderer, Material* material, Framebuffer* target, const glm::vec3& sun, const VolumeList& volumes);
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
		void CheckCompose(size_t slot, const std::vector<uint8_t>& composeBytes, const std::string& label, uint32_t volumeSlot = 0, uint32_t firstProbe = 0, uint32_t totalProbes = 0);

	private:
		static constexpr size_t k_Targets = 9;

		TestChecks m_Checks;
		std::shared_ptr<int> m_Alive;
		uint32_t m_Frame = 0;
		size_t m_NextStep = 0;
		std::vector<std::function<void()>> m_Steps;

		Renderer3D* m_Renderer = nullptr;
		Renderer3D* m_View = nullptr;
		Material* m_Material = nullptr;
		Material* m_ViewMaterial = nullptr;
		Renderer3D* m_Regrow = nullptr;
		Material* m_RegrowMaterial = nullptr;
		IrradianceVolume* m_Volume2 = nullptr;
		IrradianceVolume* m_Big = nullptr;
		uint32_t m_BigProbes = 0;
		Mesh* m_Room = nullptr;
		IrradianceVolume* m_Volume = nullptr;
		IrradianceVolumeData m_Baked;
		Framebuffer* m_Targets[k_Targets] = {};
		Framebuffer* m_ViewOn = nullptr;
		Framebuffer* m_ViewOff = nullptr;

		TexturePixels m_Pixels[k_Targets];
		std::vector<uint8_t> m_Probes[3];
		std::vector<uint8_t> m_Compose[3];
		Renderer3D::Statistics m_Stats[12];
		glm::mat4 m_ViewProjection{ 1.0f };
		uint32_t m_ProbeCount = 0;
		double m_BakeMs = 0.0;
	};

}
