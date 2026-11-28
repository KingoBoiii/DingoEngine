#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Renderer3D's scene lighting on a fixed set of pillars: the default light, coloured point and
	// spot lights over a dark ambient, and more point lights than the budget allows. The camera is
	// fixed and nothing moves unless Animate is on, so frames are repeatable; start a mode with
	// --lighting=default|lights|overbudget|materials. The same lights go either straight to
	// Renderer3D or, with "Lights as entities" (--entities), through light components and
	// Scene::SubmitLights, and both paths draw the same frame to within float rounding. The
	// materials mode shows lit materials instead: a row of spheres from smooth to rough, a glowing
	// lamp with a light inside it and a crate whose texture loads asynchronously, so it reaches a
	// material that has already drawn, with Specular (--specular=off) switching the highlights off.
	// On every start it also runs PASS/FAIL checks of the light bookkeeping (counts, culling, the
	// budget, the default light) on private Renderer3Ds, one scene per frame and apart from the
	// modes above, then checks GetLightAttenuation and the light components' ToLight. --post draws the
	// scene through the post chain's default Soft tone curve, so what clips without it rolls off, and
	// --bloom adds the default bloom (the materials mode's lamp glows) and --ao the default ambient
	// occlusion (the pillars' feet darken). --budget-fade[=band] fades the
	// overbudget mode's lights at the budget's edge (Renderer3DCapabilities::LightBudgetFade, 0.5 by
	// default) instead of cutting them. --fog (or the Fog checkbox) fogs every mode linearly into the
	// clear colour, through Renderer3D::SetFog or, with entities, a FogComponent; its checks render a
	// black wall into a small target under a white fog and read back the fog factor.
	class LightingTest : public GraphicsTest
	{
	public:
		LightingTest() = default;
		virtual ~LightingTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		enum class Mode : int
		{
			DefaultLight,
			PointAndSpot,
			OverBudget,
			Materials
		};

		struct Lighting
		{
			bool UsesDefaultLight = true;
			glm::vec3 AmbientColor{ 0.0f };
			float AmbientIntensity = 0.0f;
			std::vector<DirectionalLight> DirectionalLights;
			std::vector<PointLight> PointLights;
			std::vector<SpotLight> SpotLights;
		};

		Lighting DescribeLighting() const;
		void SubmitLights(Renderer3D& renderer, const Lighting& lighting) const;
		void DrawScene(Renderer3D& renderer) const;
		void DrawMaterialsScene(Renderer3D& renderer);

		void BuildScene();
		void BuildLightEntities(const Lighting& lighting);
		void UpdateLightEntities(const Lighting& lighting);

		Fog DescribeFog() const;
		void ReadFogProbe(Framebuffer* target, const glm::vec3& expected, const std::string& name);

		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }
		void BuildCheckSteps();
		void BuildFogCheckSteps();
		void RunNextCheckStep();

	private:
		PerspectiveCamera m_Camera;
		Mode m_Mode = Mode::PointAndSpot;
		bool m_Animate = false;
		bool m_PostProcess = false; // --post: the scene through the post chain's default Soft curve
		bool m_Bloom = false;       // --bloom: and the default bloom, which implies --post
		float m_BudgetFade = 0.0f;
		bool m_AmbientOcclusion = false; // --ao: the default ambient occlusion, which implies --post  // --budget-fade: the app renderer's LightBudgetFade while the test runs
		float m_Time = 0.0f;
		bool m_Fog = false; // --fog
		Entity m_FogEntity;

		static constexpr int k_RoughnessSteps = 5;
		Material* m_RowMaterials[k_RoughnessSteps] = {};
		Material* m_LampMaterial = nullptr;
		Material* m_CrateMaterial = nullptr;
		Material* m_FogGlowMaterials[2] = {}; // additive, multiply
		AssetHandle m_CrateTexture;
		bool m_Specular = true;
		float m_GroundCore = -1.0f; // --ground[=core]

		bool m_UseEntities = false;
		Scene* m_Scene = nullptr;
		Mode m_LightEntitiesMode = Mode::DefaultLight;
		bool m_LightEntitiesBuilt = false;
		std::vector<Entity> m_LightEntities;

		TestChecks m_Checks;

		// Each EndScene writes the renderer's volatile scene buffer and Vulkan only allows a few
		// writes per frame, so a frame runs one step and a step renders one scene.
		std::vector<std::function<void()>> m_CheckSteps;
		size_t m_NextCheckStep = 0;
		Renderer3D* m_CheckRenderer = nullptr;
		Renderer3D* m_BudgetCheckRenderer = nullptr;
		std::vector<Framebuffer*> m_FogTargets;
		std::shared_ptr<int> m_Alive;
	};

}
