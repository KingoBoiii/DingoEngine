#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Shadows (Renderer3DShadowSettings). Start a mode with --shadow=sun (a box, pillars receding to
	// 40 m and a sphere on a floor), acne (a plane the sun grazes at 80 degrees from its normal),
	// skinned (the Fox walking), spot (a spot light past a box), point (a point light among four
	// pillars), budget (twelve casting spot lights, four more than the shadow slots) or probe (the sun
	// scene with a row of shadow probes across the box's shadow edge, drawn as spheres from red, in
	// shadow, to green);
	// --shadow-cascades tints by cascade and --shadow-pan pans the camera slowly, for shimmer. The panel
	// switches the shadows, the cascades, the biases and the debug views.
	//
	// On start it checks by readback, each scene drawn twice, with its lights casting and without: the
	// floor behind a box and behind a pillar 35 m off (a far cascade) goes dark, the floor in the sun
	// is unchanged to the byte, a ShadowsOnly box through the ECS shadows the floor without being
	// drawn, the grazed plane doesn't shadow itself while a block on it casts, and the Fox casts onto
	// the floor, and of two PBR tiles in the box's shadow the one with an AmbientFloor stays readable while
	// the floor around it and a tile in the sun are unchanged to the byte; a spot light's
	// box and each of a point light's four pillars cast, the floor where nothing stands is unchanged
	// on every cube face and across their seams, eight of twelve lights get a shadow and two
	// consecutive frames of that scene are identical; and the budget fade dims the last light inside
	// the budget and lightens the shadow at the shadow slots' edge, read back. Over the next
	// frames it checks shadow probes: 0 behind an occluder (the sun's box, the spot light's box, a point
	// light's pillar, the ECS scene's ShadowsOnly box through Scene::GetLightVisibility), 1 in the
	// open and at once for a light without a shadow, and in between at the sun's PCF edge.
	//
	// The shadow tile cache is checked against the same scenes drawn with it off, to the pixel: the
	// first scene after a cache-off one redraws every tile and the same scene again keeps them all;
	// turning one of twelve budget spot lights redraws one tile and nudging a point light six; and
	// swapping the box a spot light shadows for a sphere, at the same transform, redraws its tile, as
	// does the same swap on a static ECS mesh. Then, over twenty-nine frames of the sun scene with a sphere
	// that moves every frame, CascadeUpdateInterval is checked: at 1 the cascades the sphere reaches are redrawn each frame,
	// at 4 the first is and the others take turns, the cascade ends are the same, a scene that has
	// stopped moving redraws nothing and draws the same picture, its shadows still darken the floor, and
	// moving the camera 40 m redraws every cascade, and a camera that then pans 3 cm a frame redraws at most two
	// cascades a frame and draws the picture a cache-off frame draws, within a small tolerance.
	//
	// Last, the shadow filters are checked with the sun's SourceAngle set per check: PCSS at an angle of 0 draws
	// the PCF picture to the byte, PCSS at 8 degrees has a narrower penumbra where the box's shadow meets
	// its base than at the far tip (and a wider one than PCF there), the grazed plane still doesn't shadow itself,
	// Hard has no values between lit and shadowed, the sun probes read the same under all three, and the
	// ECS DirectionalLightComponent's SourceAngle reaches the renderer. The spot and point lights get the same with SourceRadius:
	// radius 0 draws the PCF picture, a spot's penumbra is narrower at the base of its box's shadow than at the far end,
	// a floating 0.1 m cube keeps its shadow under both lights (PCSS at Low quality and a radius that keeps the penumbra under the shadow's half-width: umbra within 0.08 of PCF and
	// under 0.75 of lit, and at least as many penumbra pixels as PCF), and a point light's penumbra from a sheet whose shadow
	// starts 10 cm past the floor's -y/+x cube-face boundary reaches across it (the floor 5 cm short of the boundary is at least
	// 20/255 darker than 20 cm further out) and is continuous there (the change over the 4 cm around the boundary is at most the
	// 4 cm either side plus 4/255).
	class ShadowTest : public GraphicsTest
	{
	public:
		ShadowTest() = default;
		virtual ~ShadowTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		enum class Mode : int
		{
			Sun,
			Acne,
			Skinned,
			Spot,
			Point,
			Budget,
			Probe
		};

		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

		void DrawMode(Renderer3D& renderer, Mode mode, bool shadows, const std::vector<glm::mat4>* palette, bool probes = false) const;
		void DrawInto(Framebuffer* target, Mode mode, bool shadows, const PerspectiveCamera& camera, bool probes = false);
		PerspectiveCamera CameraFor(Mode mode, float aspect) const;
		void BuildEntityScene();
		void LoadFox();
		void RunChecks();
		void RunLocalChecks();
		void RunCacheChecks();
		void UpdateIntervalChecks();
		void UpdateProbeChecks();
		static constexpr size_t k_FilterImageCount = 28;
		void RunFilterChecks();
		void CheckFilterPixels(const std::array<std::vector<uint8_t>, k_FilterImageCount>& images);
		void UpdateFilterProbeChecks();
		void DrawBudgetSecondFrame();
		void CheckFadePixels();
		void DrawFloorTiles(Framebuffer* target, Material* material, const PerspectiveCamera& camera);

	private:
		TestChecks m_Checks;
		bool m_ChecksDone = false;
		std::shared_ptr<int> m_Alive;

		Mode m_Mode = Mode::Sun;
		bool m_Shadows = true;
		bool m_Pan = false;
		float m_Time = 0.0f;
		PerspectiveCamera m_Camera;
		Renderer3DShadowSettings m_DefaultSettings;

		Model* m_Fox = nullptr;
		Material* m_FoxMaterial = nullptr;
		Material* m_GlassMaterial = nullptr;
		glm::mat4 m_FoxTransform{ 1.0f };
		glm::vec3 m_FoxMin{ 0.0f };
		glm::vec3 m_FoxMax{ 0.0f };
		Animator m_FoxAnimator;
		std::vector<glm::mat4> m_FoxPalette;

		Scene* m_EntityScene = nullptr;
		Entity m_EntitySun;
		Entity m_EntityBox;

		// Frames the probe checks still issue probes for before they read the answers.
		int m_ProbeFramesLeft = 0;
		int m_ProbeAnswerFrame = -1;
		std::array<Framebuffer*, 3> m_ProbeTargets{};

		static constexpr uint32_t k_CheckWidth = 320;
		static constexpr uint32_t k_CheckHeight = 240;
		struct CheckPair
		{
			Framebuffer* On = nullptr;
			Framebuffer* Off = nullptr;
			std::vector<uint8_t> OffPixels;
		};
		CheckPair m_SunPair;
		CheckPair m_AcnePair;
		CheckPair m_FoxPair;
		CheckPair m_FloorPair; // On: the tiles with an AmbientFloor; Off: without
		Material* m_TileMaterials[2] = {}; // without, with an AmbientFloor
		CheckPair m_SpotPair;
		CheckPair m_PointPair;
		CheckPair m_BudgetPair; // the same casting scene twice: On and Off are both on
		bool m_BudgetSecondFramePending = false; // Off is drawn a frame after On

		// The budget fade's two frames, hard cut and band, read back, and where they are compared.
		std::vector<uint8_t> m_FadeHardPixels;
		std::vector<uint8_t> m_FadeBandPixels;
		glm::ivec2 m_FadeLastLitPixel{ 0 };
		glm::ivec2 m_FadeShadowPixel{ 0 };
		bool m_FadePixelsPending = false;
		Framebuffer* m_EntityTarget = nullptr;

		struct CacheVariant
		{
			int BudgetTurned = -1;
			bool BudgetSplit = false; // each box its own caster group, so its own shadow draw
			bool PointNudged = false;
			int SpotCaster = 0; // 0: the lit box; 1: a shadows-only box; 2: a shadows-only sphere
			float SphereShift = 0.0f; // the sun scene's sphere, moved along x
			bool Cube = false; // a floating 0.1 m cube in the sun scene
			bool PointSlab = false; // a thin sheet in the point scene whose shadow starts just past the floor's -y/+x cube-face boundary
			bool Corner = false; // Dustlight's room corner and its 15:00 sun in place of the sun scene
			bool Ledge = false; // a 5.3 m block, a low rail and the floor beside them under Dustlight's 10:00 sun, in place of the sun scene
			int Hidden = 0; // a slab over a rail under the same sun, in place of the sun scene: 1 the rail as it is, 2 mirrored, 3 in 8 instanced pieces
			float HiddenShift = 0.0f; // that rail, moved along x
		};
		CacheVariant m_Variant;
		float m_SunSourceAngle = 1.5f; // --shadow-angle=<degrees>, the sun's DirectionalLight::SourceAngle
		float m_LocalSourceRadius = 0.1f; // --shadow-radius=<m>, the casting spot's and point's SourceRadius
		std::vector<Framebuffer*> m_CacheTargets;

		// The cascade interval checks, a step a frame once the probe checks are done; -1 when not running.
		int m_IntervalStep = -1;
		std::vector<uint32_t> m_IntervalDrawn;
		std::vector<std::array<float, 4>> m_IntervalEnds;
		std::array<Framebuffer*, 5> m_IntervalTargets{}; // the still pair, the others, then the pan's last frame with the cache on and off
		std::array<std::vector<uint8_t>, 4> m_IntervalPixels;
		int m_IntervalRead = 0;
		int m_IntervalPanRead = 0;

		// The filter checks' probe phase: the sun probes issued under PCF, PCSS and Hard in turn.
		int m_FilterProbeLeft = 0;
		int m_FilterProbePhase = 0;
		Renderer3DShadowSettings m_FilterProbeSaved;
		float m_FilterProbeSavedAngle = 0.0f;
		std::array<std::vector<float>, 3> m_FilterProbeAnswers;

		// The second depth layer's checks, one frame after the filter probes.
		bool m_LayerChecksPending = false;
		void RunLayerChecks();
	};

}
