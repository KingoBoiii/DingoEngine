#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Renderer3D's throughput through a Scene, the yardstick of v1.0's performance work. Every
	// renderable is an entity, drawn by Scene::RenderEntities3D in the test's own pass (BeginScene,
	// Clear, SubmitLights, RenderEntities3D, EndScene, as SceneRenderer does), so both halves are
	// timed apart.
	//
	// --throughput=static|repeat|mixed|skinned|shadow, --count=N (default 10000; skinned 64),
	// --seed=S. static: N meshes in a grid, each its own Mesh of distinct geometry, so nothing could
	// ever be instanced. repeat: N copies of five props. mixed: rooms of both, the camera flying a
	// fixed lap so about a tenth is in view. skinned: N walking Foxes. shadow: mixed under a casting
	// sun and 8 casting point lights.
	//
	// The layout comes from the seed and the camera from the frame index, never the clock, so two
	// runs draw the same frames. --perf logs one [PERF] line after 120 warm-up frames, the means of
	// the next 600; time it with the test app's --no-vsync. --frame=N holds the camera where frame N puts it.
	// --instancing=off turns Renderer3D's instancing off while the test runs. --static sets
	// MeshRendererComponent::Static on every mesh, so the scene draws from its baked static geometry.
	// --cascade-interval=N sets the shadow mode's sun ShadowCascadeUpdateInterval.
	//
	// The first frame draws its view with the props' depth test Less and LessEqual and checks that no visible
	// fragments tie in depth: a tie a GPU breaks either way would make the exact comparisons flake.
	// It also draws its view twice more, with Renderer3D's culling off and on, and checks by
	// readback that the two match and that the view culled something; mixed and shadow must cull at least
	// 85% of their meshes. Then twice with instancing off and on: static must match exactly, the others
	// within the instancing tolerance
	// (no channel off by more than 2/255, at most 0.1% of pixels off, no geometry missing or added), and
	// repeat must take at most 15 draws. Then, with instancing off, the view through the scene's static
	// geometry and without it must match exactly, again after one entity in view moves (its cell alone
	// rebaking), and a hot-reloaded model's static entity must rebake. That entity's colour, surface,
	// shadows, visibility, active flag and its parent's active flag and movement each rebake its cell
	// and leave the view as SubmitMesh draws it. The next frame draws a small scene of edge cases with
	// culling off and on: an orthographic view, mirrored boxes, a material that opts out of culling,
	// a CullDistance, the far plane and translucency.
	class ThroughputTest : public GraphicsTest
	{
	public:
		ThroughputTest() = default;
		virtual ~ThroughputTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	public:
		enum class Mode : int { Static, Repeat, Mixed, Skinned, Shadow };

		struct Prism
		{
			uint32_t Sides = 0;
			float BottomRadius = 0.0f;
			float TopRadius = 0.0f;
			float Height = 0.0f;
			float Twist = 0.0f;
		};

		struct Placement
		{
			glm::vec3 Position{ 0.0f };
			float Yaw = 0.0f;
			glm::vec3 Scale{ 1.0f };
			glm::vec4 Color{ 1.0f };
			int32_t Prop = -1;   // one of the repeated props, or -1 for Prisms[Unique]
			uint32_t Unique = 0;
		};

		struct Layout
		{
			std::vector<Placement> Placements;
			std::vector<Prism> Prisms;
		};

	private:
		void ReadArgs();
		void BuildScene();
		void PlaceCamera(PerspectiveCamera& camera, uint64_t frame) const;
		Transform3DComponent MakeTransform(const Placement& placement) const;
		float EstimateVisiblePercent() const;
		void RunChecks(const Renderer3D::Statistics& stats);
		// The frame command list's Internal::CommandList::GetUploadPassBreaks, 0 outside a frame.
		static uint64_t UploadPassBreaks();
		void RunDepthTieCheck();
		void RunCullingChecks();
		void RunCullingEdgeChecks();
		void RunSceneMemoChecks();
		void RunInstancingChecks();
		void RunStaticChecks();
		void RunStaticChangeChecks(Entity moving, const PerspectiveCamera& camera);
		void CheckStaticChange(const std::string& what, Entity entity, const PerspectiveCamera& camera, uint32_t meshes, uint32_t maxCells,
			const std::function<void()>& apply, const std::function<void()>& restore);
		void SetStatic(bool isStatic);
		Renderer3D::Statistics RenderView(Framebuffer* target, const PerspectiveCamera& camera);
		void RecordPerf(float deltaTime, double updateMs, double renderEntitiesMs, double endSceneMs, const Renderer3D::Statistics& stats);

		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

	private:
		TestChecks m_Checks;

		Mode     m_Mode = Mode::Static;
		uint32_t m_Count = 0;
		uint64_t m_Seed = 1;
		bool     m_Perf = false;
		bool     m_Instancing = true;     // --instancing=off batches every mesh on the CPU, the forced-CPU baseline
		bool     m_WasInstancing = true;
		bool     m_Static = false;         // --static
		uint32_t m_CascadeInterval = 0;    // --cascade-interval=N: the shadow mode's sun updates its far cascades every N frames
		bool     m_FoxRow = false;         // --fox-row: skinned, the camera among the foxes looking along a row
		AnimatorCullingMode m_AnimatorCulling = AnimatorCullingMode::AlwaysAnimate; // --animator-culling=always|pause|reduce
		bool     m_ArgsRead = false;
		int64_t  m_HeldFrame = -1; // --frame=N: the camera stays where frame N puts it
		int64_t  m_CullFreezeFrame = -1; // --cull-freeze=N: culling keeps frame N's view while the camera flies on

		Layout m_Layout;
		std::vector<Mesh*> m_Props;
		std::vector<Mesh*> m_UniqueMeshes;
		std::vector<Entity> m_Renderables;
		Model*    m_Fox = nullptr;
		Material* m_FoxMaterial = nullptr;
		Material* m_PropMaterial = nullptr;
		float     m_FoxScale = 1.0f;
		glm::vec3 m_FoxOffset{ 0.0f };
		uint32_t  m_FoxSubMeshes = 0;
		Scene*    m_Scene = nullptr;
		float     m_Extent = 1.0f; // the layout's side in metres
		uint64_t  m_LayoutHash = 0;

		PerspectiveCamera m_Camera;
		uint64_t m_Frame = 0;
		bool     m_ChecksDone = false;
		bool     m_EdgeChecksDone = false;

		Renderer3D::Statistics m_LastStats;
		uint64_t m_PassBreaks = 0; // the last EndScene's, see UploadPassBreaks
		Framebuffer* m_TieTargets[2] = {}; // Less, LessEqual
		Material* m_TieMaterial = nullptr; // m_PropMaterial with LessEqual
		std::vector<uint8_t> m_LessPixels;
		Framebuffer* m_CullTargets[2] = {}; // culling off, on
		std::vector<uint8_t> m_CullOffPixels;
		Framebuffer* m_InstanceTargets[2] = {}; // instancing off, on
		std::vector<uint8_t> m_InstanceOffPixels;
		Framebuffer* m_StaticTargets[5] = {}; // dynamic, static, moved static, moved dynamic, static with culling off
		Framebuffer* m_EdgeTargets[5] = {}; // perspective: culling off, on, off without the mesh past its CullDistance; orthographic: off, on
		Material* m_EdgeMaterials[4] = {}; // not FrustumCulled, LessOrEqual, no depth test, translucent
		Model* m_Duck = nullptr;
		std::shared_ptr<int> m_Alive = std::make_shared<int>(0);
		double m_RollingFrameMs = 0.0;
		double m_RollingRenderMs = 0.0;
		double m_RollingEndSceneMs = 0.0;

		uint32_t m_PerfFrames = 0;
		bool     m_PerfDone = false;
		double   m_PerfFrameMs = 0.0;
		double   m_PerfUpdateMs = 0.0;
		double   m_PerfRenderEntitiesMs = 0.0;
		double   m_PerfEndSceneMs = 0.0;
		double   m_PerfDraws = 0.0;
		double   m_PerfVertices = 0.0;
		double   m_PerfCulled = 0.0;
		uint32_t m_PerfDropped = 0;
		std::map<std::string, double> m_PerfGpuMs;
		std::string m_PerfResult;
	};

}
