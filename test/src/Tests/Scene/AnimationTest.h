#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Dingo
{

	// Skinned meshes through a real Scene, with Fox.gltf: skinned on the GPU by a
	// SkinnedMeshRendererComponent, its rest pose drawn by a MeshRendererComponent to compare
	// against, a hand-posed Fox drawn with SubmitSkinnedMesh, a Fox played by an AnimatorComponent
	// with a box on its head joint, and a crowd for the skinned-draw budget and timing. Check
	// results show in the Properties panel and the log.
	//
	// --anim=events walks the Fox through the Speed blend and drops a footprint under each foot
	// as its step event (Fox.events) fires, with an event log in the Properties panel.
	//
	// --anim=root walks the Fox in a circle on a Walk whose hips travel and turn, with XZ root motion.
	//
	// --anim=bind|bindstatic|pose|clip|blend|layers|events|root|crowd, --anim-clip=Survey|Walk|Run (clip:
	// default Walk; crowd: animates every fox, out of step), --anim-time=S (clip, layers: freeze at
	// S seconds), --anim-speed=X (blend: the Speed parameter, Survey at 0, Walk at 1.5, Run at 4),
	// --anim-phase=F (blend: freeze at that fraction of the cycle), --anim-count=N (crowd size,
	// default 64), --anim-static (draw the crowd through MeshRendererComponent instead). Time the
	// crowd with the test app's --no-vsync. --anim-jobs=N sets the engine's animation worker threads (0 is
	// serial; default hardware threads minus one), to time a crowd serial against parallel.
	// --anim-parallel-repeats=N repeats the check that serial and parallel evaluation agree (default 2).
	//
	// --anim=clip --anim-reload plays a managed copy of the Fox with hot-reload on, and edits it on
	// disk: after 1 s Walk and Run trade names, then Fox.events gains a mark. Each reload is a check.
	//
	// --anim-skeleton (or the checkbox) draws every bone and joint as boxes inside a see-through
	// Fox. F7 opens the engine's Animation tab on the same animators. --anim-shadow lights the scene
	// with a casting sun, so the Fox shadows the floor.
	class AnimationTest : public GraphicsTest
	{
	public:
		AnimationTest() = default;
		virtual ~AnimationTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

		Texture* GetResult() override { return Renderer::GetSwapChainFramebuffer()->GetAttachment(0); }

	private:
		enum class Mode { Bind, BindStatic, Pose, Clip, Blend, Layers, Events, Root, Crowd };

		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }
		void RunLoadChecks();
		void RunAnimatorChecks();
		void RunBlendChecks();
		void RunEventChecks();
		void RecordEvent(Entity fox, const AnimationEvent& event);
		void RunRootMotionChecks();
		void RunSceneChecks();
		void RunParallelEvaluateChecks();
		void RunReloadChecks();
		void UpdateLiveReload();
		void RunDrawChecks(const Renderer3D::Statistics& stats);
		void BuildScene();
		void DestroyScene();
		void SubmitPosedFox(Renderer3D& renderer);
		void SubmitSkeleton(Renderer3D& renderer);
		void RunSkinnedMaterialCheck(Renderer3D& renderer);
		void RunCullingStep(Renderer3D& renderer);
		bool SkeletonShown() const { return m_ShowSkeleton && m_Mode != Mode::Crowd && m_Mode != Mode::Pose; }
		void TrackTiming(float deltaTime, double updateMs, double renderMs, double endSceneMs);

	private:
		TestChecks m_Checks;

		Model*    m_Fox = nullptr;
		Material* m_FoxMaterial = nullptr;
		Shader*   m_GhostShader = nullptr;
		Material* m_Ghost = nullptr;
		// The same ghost on the skin arena (Skinning.glsl with DE_SKIN_PALETTE), checked against it by readback.
		Shader*      m_PaletteGhostShader = nullptr;
		Material*    m_PaletteGhost = nullptr;
		Shader*      m_StaticGhostShader = nullptr;
		Material*    m_StaticGhost = nullptr;
		Framebuffer* m_GhostTargets[2] = {};
		std::unique_ptr<Model> m_GhostRig;
		std::vector<uint8_t> m_GhostPixels;
		std::shared_ptr<int> m_Alive = std::make_shared<int>(0);
		bool      m_SkinnedMaterialChecked = false;
		uint32_t  m_FrameInstancesBefore = 0; // the frame's skinned instances before the test's own scene

		// AnimatorComponent::CullingMode, over frames: foxes behind a camera of the check's own under
		// each mode, and one in front of it, drawn into a small target.
		Scene*       m_LodScene = nullptr;
		Framebuffer* m_LodTarget = nullptr;
		Entity       m_LodFoxes[4];
		// Two walkers with root motion, culled, and a box on the head socket of the first two foxes above.
		std::unique_ptr<AnimationClip> m_LodClip;
		Entity       m_LodRootFoxes[2];
		glm::vec3    m_LodRootStart[2]{};
		glm::vec3    m_LodRootEnd[2]{};
		Entity       m_LodSockets[2];
		glm::mat4    m_LodSocketWorld[2]{};
		uint32_t     m_LodSocketChanges[2] = {};
		uint32_t     m_LodRootPoseChanges[2] = {};
		std::vector<glm::mat4> m_LodRootPalettes[2];
		std::vector<glm::mat4> m_LodPalettes[4];
		uint32_t     m_LodChanges[4] = {};
		uint32_t     m_LodEvents[4] = {};
		uint32_t     m_LodReturned = 0;
		uint32_t     m_LodHeadless = 0;
		uint32_t     m_LodFrame = 0;
		bool         m_LodDone = false;
		Scene*    m_Scene = nullptr;
		// --anim=root: Walk carried forward and turning, so the Fox walks a circle by root motion.
		std::unique_ptr<AnimationClip> m_RootClip;

		Mode        m_Mode = Mode::Bind;
		uint32_t    m_CrowdCount = 64;
		uint32_t    m_ParallelRepeats = 2;
		std::optional<uint32_t> m_SavedWorkers;
		bool        m_CrowdStatic = false;
		std::string m_ClipName;
		float       m_FreezeTime = -1.0f;
		float       m_FreezePhase = -1.0f;
		float       m_BlendSpeed = 1.5f;
		float       m_LayerWeight = 1.0f;
		Entity      m_AnimatedFox;
		std::vector<Entity> m_Foxes; // all but a crowd's, for the skeleton overlay
		bool        m_ShowSkeleton = false;
		bool        m_CastShadows = false; // --anim-shadow: a sun that casts, so the Fox shadows the floor
		uint32_t    m_SkeletonBoxes = 0;

		float     m_FoxScale = 1.0f;
		glm::vec3 m_FoxOffset{ 0.0f };
		glm::vec3 m_FoxCenter{ 0.0f };
		float     m_FoxRadius = 1.0f;

		std::vector<glm::mat4> m_PosePalette;
		glm::mat4 m_PoseTransform{ 1.0f };

		struct LoggedEvent
		{
			std::string Clip;
			std::string Name;
			AnimationEventType Type;
			float Time;
			float At;
		};
		std::vector<LoggedEvent> m_EventLog;
		std::vector<glm::vec3> m_Footprints;

		// --anim-reload: the Fox is a managed copy, edited on disk while it plays.
		bool        m_LiveReload = false;
		AssetHandle m_FoxAsset = k_InvalidAsset;
		bool        m_HotReloadWas = false;
		uint32_t    m_ReloadStep = 0;
		uint32_t    m_ReloadGeneration = 0;
		float       m_ReloadStart = 0.0f;
		float       m_RunDuration = 0.0f;
		uint64_t    m_ReloadMeshId = 0;
		std::vector<JointPose> m_RunPose;

		bool m_ArgsRead = false;
		bool m_DrawChecksDone = false;

		float    m_Time = 0.0f;
		uint32_t m_TimedFrames = 0;
		double   m_FrameMs = 0.0;
		double   m_UpdateMs = 0.0;
		double   m_RenderMs = 0.0;
		double   m_EndSceneMs = 0.0;
		std::string m_TimingResult;

		Renderer3D::Statistics m_LastStats;

		PerspectiveCamera m_Camera;
	};

}
