#include "ShadowTest.h"

#include "DingoEngine/Graphics/Renderer3DAccess.h"

#include <glm/gtc/color_space.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <limits>

namespace Dingo
{

	namespace
	{
		constexpr const char* k_FoxPath = "models/Fox/Fox.gltf";
		constexpr float k_FoxLength = 1.6f;

		const glm::vec3 k_SunDirection = glm::normalize(glm::vec3(-0.5f, -1.0f, -0.3f));
		// 10 degrees above the horizon: 80 degrees from the plane's normal.
		const glm::vec3 k_GrazingDirection = glm::normalize(glm::vec3(-1.0f, -std::tan(glm::radians(10.0f)), 0.0f));
		const glm::vec3 k_FoxSunDirection = glm::normalize(glm::vec3(-1.0f, -0.8f, 0.0f));
		// The grazed plane's positive control: a 0.4 m block in its far corner, whose shadow runs 2.3 m
		// towards -x, clear of the self-shadowing grid (z = -3..3).
		const glm::vec3 k_AcneBlock{ 3.5f, 0.2f, -3.5f };
		const glm::vec3 k_AcneBlockShadow{ 2.2f, 0.0f, -3.5f };

		const glm::vec4 k_FloorColor{ 0.6f, 0.6f, 0.6f, 1.0f };

		// PBR tiles lying in the box's sun shadow and in the open, and the floor beside the shaded one.
		const glm::vec3 k_TileShaded{ -0.8f, 0.0f, -0.48f };
		const glm::vec3 k_TileOpen{ 3.0f, 0.0f, -2.0f };
		const glm::vec3 k_TileBeside{ -1.2f, 0.0f, -0.7f };
		const glm::vec3 k_TileSize{ 0.4f, 0.02f, 0.4f };
		const glm::vec3 k_TileBase{ 0.9f, 0.5f, 0.2f };
		constexpr float k_TileAmbientFloor = 0.5f;

		// The sun scene: a 1 x 2 x 1 box at the origin, a pillar nearby and one 35 m away.
		const glm::vec3 k_BoxSize{ 1.0f, 2.0f, 1.0f };
		const glm::vec3 k_NearPillar{ 10.0f, 2.0f, 4.0f };
		const glm::vec3 k_FarPillar{ 20.0f, 2.0f, 24.0f };
		const glm::vec3 k_PillarSize{ 1.0f, 4.0f, 1.0f };

		const glm::vec3 k_SpotPosition{ -3.0f, 4.0f, 0.0f };
		const glm::vec3 k_SpotTarget{ 2.0f, 0.0f, 0.0f };
		const glm::vec3 k_PointPosition{ 0.0f, 2.0f, 0.0f };
		constexpr float k_PillarRing = 3.0f;
		constexpr int k_BudgetLights = 12;

		// Shadow probes: a row across the edge of the box's sun shadow, 5 cm above the floor, where it
		// crosses z = -0.3 at about x = -1.475; points behind each occluder and in the open.
		constexpr int k_SweepProbes = 64;
		constexpr uint64_t k_SweepKey = 1000;
		constexpr uint64_t k_SunBehindKey = 1;
		constexpr uint64_t k_SunOpenKey = 2;
		constexpr uint64_t k_SpotBehindKey = 10;
		constexpr uint64_t k_SpotOpenKey = 11;
		constexpr uint64_t k_UncastKey = 12;
		constexpr uint64_t k_SpotClearedKey = 13;
		constexpr uint64_t k_SpotGroupsKey = 14;
		constexpr uint64_t k_GlassBehindKey = 15;
		constexpr uint64_t k_GlassGroupsKey = 16;
		constexpr uint64_t k_PointBehindKey = 20;
		const glm::vec3 k_SunBehind{ -0.6f, 0.3f, -0.3f };
		const glm::vec3 k_SunOpen{ 3.0f, 0.3f, -2.0f };
		const glm::vec3 k_SpotBehind{ 0.9f, 0.2f, 0.0f };
		const glm::vec3 k_SpotOpen{ 2.5f, 0.3f, 1.5f };
		const glm::vec3 k_Uncast{ -6.0f, 0.5f, 3.0f };
		// A translucent slab in caster group 2, floating between the spot light and k_GlassBehind, off
		// every other probe's ray.
		const glm::vec3 k_GlassCenter{ -1.5f, 2.0f, -0.8f };
		const glm::vec3 k_GlassBehind{ -0.15f, 0.2f, -1.52f };
		const glm::vec3 k_PointBehind{ 4.5f, 0.3f, 0.0f };

		glm::vec3 SweepPoint(int i)
		{
			return { -1.75f + 0.5f * static_cast<float>(i) / static_cast<float>(k_SweepProbes - 1), 0.05f, -0.3f };
		}

		// Where on the floor the ray from a light at `light` through `occluder` lands.
		glm::vec3 ShadowFromLight(const glm::vec3& light, const glm::vec3& occluder)
		{
			return light + (occluder - light) * (light.y / (light.y - occluder.y));
		}

		// Where on the floor a point of a caster at `height` throws its shadow.
		glm::vec3 ShadowOnFloor(const glm::vec3& base, float height, const glm::vec3& light)
		{
			return base + glm::vec3(light.x, 0.0f, light.z) * (height / -light.y);
		}

		glm::mat4 Box(const glm::vec3& center, const glm::vec3& size)
		{
			return glm::scale(glm::translate(glm::mat4(1.0f), center), size);
		}

		Framebuffer* MakeTarget(const char* name)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(320))
				.SetHeight(static_cast<int32_t>(240))
				.SetEnableDepth(true)
				.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		glm::ivec2 ToPixel(const glm::mat4& viewProjection, const glm::vec3& point, uint32_t width, uint32_t height)
		{
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return { static_cast<int>((ndc.x * 0.5f + 0.5f) * width), static_cast<int>((0.5f - ndc.y * 0.5f) * height) };
		}

		constexpr int k_IntervalSteps = 29;
		constexpr int k_IntervalPicture = 16; // a still scene's picture, and the one three frames on
		constexpr int k_IntervalTeleport = 20;
		constexpr int k_IntervalPanFirst = 21;
		constexpr float k_IntervalPanStep = 0.03f;
		constexpr double k_IntervalPanTolerance = 0.01; // the share of bytes that may differ from a cache-off frame

		struct IntervalStep
		{
			uint32_t Interval = 1;
			float SphereShift = 0.0f;
			float CameraShift = 0.0f;
		};

		// 0-2 at an interval of 1, 3 switches to 4, 4-11 move the sphere, 12-19 hold it still, 20 moves the camera 40 m, 21-28 pan it.
		IntervalStep StepAt(int step)
		{
			return { step < 3 ? 1u : 4u, 0.05f * static_cast<float>((std::min)(step, 11)), step < k_IntervalTeleport ? 0.0f : 40.0f + k_IntervalPanStep * static_cast<float>(step - k_IntervalTeleport) };
		}

		glm::vec4 PixelAt(const TexturePixels& pixels, const glm::ivec2& pixel)
		{
			return pixels.GetPixel(static_cast<uint32_t>(std::clamp(pixel.x, 0, static_cast<int>(pixels.Width) - 1)),
				static_cast<uint32_t>(std::clamp(pixel.y, 0, static_cast<int>(pixels.Height) - 1)));
		}

		glm::vec4 PixelAt(const std::vector<uint8_t>& data, uint32_t width, const glm::ivec2& pixel)
		{
			TexturePixels pixels;
			pixels.Width = width;
			pixels.Height = static_cast<uint32_t>(data.size() / (static_cast<size_t>(width) * 4));
			pixels.Data = data;
			return PixelAt(pixels, pixel);
		}

		enum FilterImage : size_t
		{
			SunPcf, SunPcssNoAngle, SunPcss, SunHard, AcnePcss, EcsPcf, EcsPcssNoAngle, EcsPcss, CubePcf, CubePcss15, CubePcss8,
			SpotPcf, SpotPcssNoRadius, SpotPcss, PointPcf, PointPcssNoRadius, PointSeam,
			SpotCubePcf, SpotCubePcss, PointCubePcf, PointCubePcss, CornerPcf, CornerPcss, CornerOff, LedgePcf, LedgePcss,
			RailPcf, RailPcss
		};

		constexpr float k_FilterAngle = 8.0f;
		constexpr int k_FilterProbeFrames = 7;
		// Floor points on the box's shadow edge cast by its corner edge at x = -0.5, z = 0.5 (it lands at
		// -0.5 - 0.5h, 0.5 - 0.3h), 0.15 m and 1.3 m up the box: crossed along z.
		const glm::vec3 k_ContactEdge{ -0.575f, 0.0f, 0.455f };
		const glm::vec3 k_TipEdge{ -1.15f, 0.0f, 0.11f };
		const glm::vec3 k_CubeFoot{ 0.0f, 0.0f, 3.0f };
		constexpr float k_CubeHeight = 0.6f;
		constexpr float k_LocalFilterRadius = 0.5f;
		// The spot box's shadow edge on the floor runs z = (x + 3) / 7 from its contact with the base out to x = 1.67.
		const glm::vec3 k_SpotContactEdge{ 0.575f, 0.0f, 0.5107f };
		const glm::vec3 k_SpotTipEdge{ 1.5f, 0.0f, 0.6429f };
		// The point sheet's shadow starts at x = 2.1 on the floor and runs along z from 0 to 1, 0.1 m past the line
		// x = 2 where the -y and +x cube faces meet: a kernel on the -y side reaches into the +x face.
		// A floating 0.1 m cube 0.6 m up, and where its shadow lands on the floor.
		const glm::vec3 k_SpotCube{ 2.1f, 0.6f, 0.0f };
		const glm::vec3 k_SpotCubeShadow{ 3.0f, 0.0f, 0.0f };
		const glm::vec3 k_PointCube{ 0.7f, 0.6f, 0.56f };
		const glm::vec3 k_PointCubeShadow{ 1.0f, 0.0f, 0.8f };
		// Light radii that keep each cube's penumbra (R (d - b) / b at its shadow: 0.053 m and 0.026 m) under its shadow's half-width.
		constexpr float k_SpotCubeRadius = 0.3f;
		constexpr float k_PointCubeRadius = 0.06f;
		constexpr float k_SeamNear = 1.95f;
		constexpr float k_SeamLit = 1.75f;
		constexpr float k_SeamDarkening = 20.0f / 255.0f;
		// Dustlight's room corner at 15:00: its sun grazes the inside of the east wall (x = 0) at 84 degrees, and the 0.3 m
		// ceiling and south wall that meet that wall are all that shadow it. A 256-texel cascade gives the corner about
		// the texels per pixel Dustlight's frame has.
		const glm::vec3 k_CornerSunDirection = glm::normalize(glm::vec3(0.107f, -0.735f, 0.670f));
		constexpr float k_CornerSunIntensity = 5.0f;
		constexpr float k_CornerHeight = 5.0f;
		constexpr float k_CornerWall = 0.3f;
		constexpr uint32_t k_CornerCascadeResolution = 256;
		// Dustlight's alcove at 10:00 under an 8 degree sun: the roof edge of a 5.3 m block lies 7 m up the light from the
		// floor beside it, so its penumbra there is the full MaxPenumbraRadius wide, and the floor's tail of it is lit
		// only a few percent: where Low quality's 8 search taps all find the block, the 16-tap filter still sees sky.
		const glm::vec3 k_LedgeSunDirection = glm::normalize(glm::vec3(-0.107f, -0.735f, 0.670f));
		constexpr float k_LedgeHeight = 5.3f;
		// A 0.4 m rail along x in front of the block's penumbra, as Dustlight's 1 m alcove rail stands in front of its
		// roof edge's: the floor in its short shadow is dark, though the block alone would light it 40 to 90 percent.
		const glm::vec3 k_RailMin{ -1.8f, 0.0f, -3.0f };
		const glm::vec3 k_RailMax{ -0.5f, 0.4f, -2.9f };

		// The share of a sun of half-angle halfAngle (radians) that `point` sees past a long straight edge through
		// edgePoint along edgeDirection (the block's roof edge along z, the rail's top along x): the sun's disk cut by
		// the plane through the point and the edge.
		float SunPastEdge(const glm::vec3& edgePoint, const glm::vec3& edgeDirection, const glm::vec3& point, const glm::vec3& towardSun, float halfAngle)
		{
			const glm::vec3 open = -glm::normalize(glm::cross(edgePoint - point, edgeDirection));
			const float t = glm::clamp(std::asin(glm::dot(open, towardSun)) / halfAngle, -1.0f, 1.0f);
			return 0.5f + (t * std::sqrt(1.0f - t * t) + std::asin(t)) / glm::pi<float>();
		}

		struct EdgeProfile
		{
			int Between = 0;
			float Lo = 1.0f;
			float Hi = 0.0f;
			float Furthest = 0.0f; // the largest distance of any value from Lo or Hi
		};

		EdgeProfile ProfileEdge(const std::vector<uint8_t>& data, const glm::mat4& viewProjection, const glm::vec3& center, float halfLength)
		{
			constexpr uint32_t k_CheckWidth = 320;
			constexpr uint32_t k_CheckHeight = 240;
			std::vector<float> values;
			glm::ivec2 last{ -1 };
			for (int i = 0; i <= 600; ++i)
			{
				const glm::ivec2 pixel = ToPixel(viewProjection, center + glm::vec3(0.0f, 0.0f, halfLength * (2.0f * static_cast<float>(i) / 600.0f - 1.0f)), k_CheckWidth, k_CheckHeight);
				if (pixel == last)
					continue;
				last = pixel;
				values.push_back(PixelAt(data, k_CheckWidth, pixel).g);
			}
			EdgeProfile profile;
			for (float value : values)
			{
				profile.Lo = (std::min)(profile.Lo, value);
				profile.Hi = (std::max)(profile.Hi, value);
			}
			for (float value : values)
			{
				profile.Between += value > profile.Lo + 2.0f / 255.0f && value < profile.Hi - 2.0f / 255.0f ? 1 : 0;
				profile.Furthest = (std::max)(profile.Furthest, (std::min)(value - profile.Lo, profile.Hi - value));
			}
			return profile;
		}

		PerspectiveCamera LedgeCamera(float aspect)
		{
			PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ -3.0f, 3.0f, 2.5f });
			camera.SetTarget({ -0.8f, 0.0f, 0.0f });
			return camera;
		}

		PerspectiveCamera RailCamera(float aspect)
		{
			PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ -1.0f, 1.8f, -1.0f });
			camera.SetTarget({ -1.0f, 0.0f, -2.7f });
			return camera;
		}

		// A 0.4 m slab whose top is 7 m up the 10:00 sun from the floor, and a 1 m rail wholly under it in the light's view, as
		// Dustlight's alcove rail is under its ceiling: the rail's shadow ends 0.15 m inside the slab shadow's edge, so the
		// slab's 0.5 m penumbra, measured from the slab alone, would light the floor in the rail's umbra.
		const glm::vec3 k_HiddenSlabMin{ -8.0f, 4.75f, -12.0f };
		const glm::vec3 k_HiddenSlabMax{ 8.0f, 5.15f, -3.0f };
		const glm::vec3 k_HiddenRailMin{ -1.5f, 0.0f, 0.535f };
		const glm::vec3 k_HiddenRailMax{ 1.5f, 1.0f, 0.635f };

		enum LayerImage : size_t
		{
			HiddenPcf, HiddenOff, HiddenOn, HiddenAgain, HiddenMoved, HiddenMirrored, HiddenInstanced, HiddenCacheOff, ReceiverOff, ReceiverOn, ReceiverCacheOff,
			PairLedgeOff, PairLedgeOn, PairRailOff, PairRailOn, PairCornerOff, PairCornerOn, LayerImageCount
		};

		PerspectiveCamera HiddenCamera(float aspect)
		{
			PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ 0.0f, 2.0f, 3.6f });
			camera.SetTarget({ 0.0f, 0.0f, 1.3f });
			return camera;
		}

		PerspectiveCamera CornerCamera(float aspect)
		{
			PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ -12.0f, 2.5f, 7.0f });
			camera.SetTarget({ 0.0f, 3.5f, 1.0f });
			return camera;
		}
	}

	void ShadowTest::Initialize()
	{
		m_Checks.clear();
		m_ChecksDone = false;
		m_Alive = std::make_shared<int>(0);
		m_Time = 0.0f;

		const ApplicationCommandLineArgs& args = Application::Get().GetCommandLineArgs();
		if (auto mode = args.Get("shadow"))
		{
			if (*mode == "acne")
				m_Mode = Mode::Acne;
			else if (*mode == "skinned")
				m_Mode = Mode::Skinned;
			else if (*mode == "spot")
				m_Mode = Mode::Spot;
			else if (*mode == "point")
				m_Mode = Mode::Point;
			else if (*mode == "budget")
				m_Mode = Mode::Budget;
			else if (*mode == "probe")
				m_Mode = Mode::Probe;
			else
				m_Mode = Mode::Sun;
		}
		m_Pan = args.Get("shadow-pan").has_value();

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		m_DefaultSettings = renderer.GetShadowSettings();
		Renderer3DShadowSettings settings = m_DefaultSettings;
		settings.DebugCascades = args.Get("shadow-cascades").has_value();
		if (auto filter = args.Get("shadow-filter"))
			settings.Filter = *filter == "pcss" ? ShadowFilter::PCSS : (*filter == "hard" ? ShadowFilter::Hard : ShadowFilter::PCF);
		settings.DebugPenumbra = args.Get("shadow-penumbra").has_value();
		if (settings.DebugPenumbra)
			settings.Filter = ShadowFilter::PCSS;
		if (auto angle = args.Get("shadow-angle"))
			m_SunSourceAngle = std::strtof(std::string(*angle).c_str(), nullptr);
		if (auto radius = args.Get("shadow-radius"))
			m_LocalSourceRadius = std::strtof(std::string(*radius).c_str(), nullptr);
		renderer.SetShadowSettings(settings);

		m_Camera = CameraFor(m_Mode, m_AspectRatio);

		LoadFox();
		m_GlassMaterial = renderer.CreateLitMaterial(MaterialParams().SetDebugName("ShadowTestGlass").SetTranslucent(true));
		BuildEntityScene();

		m_SunPair = { MakeTarget("ShadowTest sun on"), MakeTarget("ShadowTest sun off") };
		m_AcnePair = { MakeTarget("ShadowTest acne on"), MakeTarget("ShadowTest acne off") };
		m_FoxPair = { MakeTarget("ShadowTest fox on"), MakeTarget("ShadowTest fox off") };
		m_FloorPair = { MakeTarget("ShadowTest ambient floor on"), MakeTarget("ShadowTest ambient floor off"), {} };
		for (int i = 0; i < 2; ++i)
		{
			m_TileMaterials[i] = renderer.CreatePbrMaterial(PbrMaterialParams()
				.SetMaterial(MaterialParams().SetDebugName(i ? "ShadowTestTileFloor" : "ShadowTestTile"))
				.SetBaseColor(glm::vec4(k_TileBase, 1.0f))
				.SetRoughness(1.0f)
				.SetAmbientFloor(glm::vec3(i ? k_TileAmbientFloor : 0.0f)));
		}
		m_SpotPair = { MakeTarget("ShadowTest spot on"), MakeTarget("ShadowTest spot off") };
		m_PointPair = { MakeTarget("ShadowTest point on"), MakeTarget("ShadowTest point off") };
		m_BudgetPair = { MakeTarget("ShadowTest budget first"), MakeTarget("ShadowTest budget second") };
		m_ProbeTargets = { MakeTarget("ShadowTest probes sun"), MakeTarget("ShadowTest probes spot"), MakeTarget("ShadowTest probes point") };
		m_ProbeFramesLeft = 0;
		m_BudgetSecondFramePending = false;
		m_FadePixelsPending = false;
		m_FadeHardPixels.clear();
		m_FadeBandPixels.clear();
		m_EntityTarget = MakeTarget("ShadowTest entities");
	}

	void ShadowTest::LoadFox()
	{
		m_Fox = Model::LoadFromFile(k_FoxPath);
		if (!m_Fox || !m_Fox->IsSkinned())
			return;

		glm::vec3 low((std::numeric_limits<float>::max)());
		glm::vec3 high((std::numeric_limits<float>::lowest)());
		for (const SubMesh& submesh : m_Fox->GetSubMeshes())
		{
			for (const MeshVertex& vertex : submesh.Mesh->GetVertices())
			{
				low = (glm::min)(low, vertex.Position);
				high = (glm::max)(high, vertex.Position);
			}
		}

		// Standing on the floor at the origin, its length along z, so the low sun from +x throws its
		// shadow sideways where the camera can see it.
		const glm::vec3 extent = high - low;
		const float scale = k_FoxLength / (std::max)({ extent.x, extent.y, extent.z });
		const glm::vec3 center = 0.5f * (low + high);
		const bool alongX = extent.x > extent.z;
		m_FoxTransform = glm::rotate(glm::mat4(1.0f), alongX ? glm::radians(90.0f) : 0.0f, glm::vec3(0.0f, 1.0f, 0.0f))
			* glm::scale(glm::mat4(1.0f), glm::vec3(scale))
			* glm::translate(glm::mat4(1.0f), -glm::vec3(center.x, low.y, center.z));

		m_FoxMin = glm::vec3((std::numeric_limits<float>::max)());
		m_FoxMax = glm::vec3((std::numeric_limits<float>::lowest)());
		for (int corner = 0; corner < 8; ++corner)
		{
			const glm::vec3 local((corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y, (corner & 4) ? high.z : low.z);
			const glm::vec3 world = glm::vec3(m_FoxTransform * glm::vec4(local, 1.0f));
			m_FoxMin = (glm::min)(m_FoxMin, world);
			m_FoxMax = (glm::max)(m_FoxMax, world);
		}

		m_FoxMaterial = Application::Get().GetRenderer3D().CreateLitMaterial(MaterialParams().SetDebugName("ShadowTestFox"));
		for (const SubMesh& submesh : m_Fox->GetSubMeshes())
		{
			if (submesh.DiffuseTexture)
			{
				m_FoxMaterial->SetTexture(0, submesh.DiffuseTexture);
				break;
			}
		}

		m_FoxAnimator = Animator(m_Fox->GetSkeleton());
		if (const AnimationClip* walk = m_Fox->FindAnimation("Walk"))
			m_FoxAnimator.Play(walk);
		m_FoxPalette.assign(m_Fox->GetSkeleton()->GetRestPalette().begin(), m_Fox->GetSkeleton()->GetRestPalette().end());
	}

	void ShadowTest::BuildEntityScene()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		m_EntityScene = new Scene("Shadow Test: entities");
		m_EntityScene->SetClearColor(m_ClearColor);

		const PerspectiveCamera camera = CameraFor(Mode::Sun, 1.0f);
		Entity cameraEntity = m_EntityScene->CreateEntity("Camera");
		Transform3DComponent& cameraTransform = cameraEntity.AddComponent<Transform3DComponent>();
		cameraTransform.Position = camera.GetPosition();
		cameraTransform.Rotation = glm::quatLookAt(glm::normalize(glm::vec3(2.0f, 0.0f, 3.0f) - camera.GetPosition()), glm::vec3(0.0f, 1.0f, 0.0f));
		CameraComponent& cameraComponent = cameraEntity.AddComponent<CameraComponent>();
		cameraComponent.Type = CameraComponent::ProjectionType::Perspective;
		cameraComponent.FOV = 45.0f;
		cameraComponent.PerspNear = 0.1f;
		cameraComponent.PerspFar = 100.0f;

		m_EntitySun = m_EntityScene->CreateEntity("Sun");
		DirectionalLightComponent& sun = m_EntitySun.AddComponent<DirectionalLightComponent>();
		sun.Direction = k_SunDirection;
		sun.Intensity = 1.0f * (1.0f - 0.3f);
		sun.CastShadows = true;
		m_EntitySun.AddComponent<AmbientLightComponent>(AmbientLightComponent(glm::vec3(1.0f), 0.3f));

		Entity floor = m_EntityScene->CreateEntity("Floor");
		floor.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, -0.05f, 0.0f }, { 60.0f, 0.1f, 60.0f }));
		floor.AddComponent<MeshRendererComponent>(MeshRendererComponent(renderer.GetBoxMesh(), k_FloorColor));

		Entity box = m_EntityScene->CreateEntity("Hidden box");
		box.AddComponent<Transform3DComponent>(Transform3DComponent({ 0.0f, 1.0f, 0.0f }, k_BoxSize));
		MeshRendererComponent& boxRenderer = box.AddComponent<MeshRendererComponent>(MeshRendererComponent(renderer.GetBoxMesh(), { 1.0f, 0.0f, 0.0f, 1.0f }));
		boxRenderer.Shadows = ShadowCasting::ShadowsOnly;
		m_EntityBox = box;
	}

	PerspectiveCamera ShadowTest::CameraFor(Mode mode, float aspect) const
	{
		PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
		switch (mode)
		{
			case Mode::Acne:
				camera.SetPosition({ 0.0f, 6.0f, 6.0f });
				camera.SetTarget({ 0.0f, 0.0f, 0.0f });
				break;
			case Mode::Skinned:
				camera.SetPosition({ -3.0f, 4.0f, 0.5f });
				camera.SetTarget({ -0.4f, 0.0f, 0.0f });
				break;
			case Mode::Spot:
				camera.SetPosition({ 2.0f, 7.0f, 9.0f });
				camera.SetTarget({ 0.5f, 0.0f, 0.0f });
				break;
			case Mode::Point:
				camera.SetPosition({ 0.0f, 17.0f, 4.0f });
				camera.SetTarget({ 0.0f, 0.0f, 0.0f });
				break;
			case Mode::Budget:
				camera.SetPosition({ 0.0f, 12.0f, 14.0f });
				camera.SetTarget({ 0.0f, 0.0f, 0.0f });
				break;
			case Mode::Sun:
			case Mode::Probe:
			default:
				camera.SetPosition({ -5.0f, 4.0f, -6.0f });
				camera.SetTarget({ 2.0f, 0.0f, 3.0f });
				break;
		}
		return camera;
	}

	void ShadowTest::DrawMode(Renderer3D& renderer, Mode mode, bool shadows, const std::vector<glm::mat4>* palette, bool probes) const
	{
		Mesh* box = renderer.GetBoxMesh();
		if (mode == Mode::Spot || mode == Mode::Point || mode == Mode::Budget)
		{
			renderer.SetAmbientLight(glm::vec3(1.0f), 0.15f);
			renderer.SubmitMesh(box, Box({ 0.0f, -0.05f, 0.0f }, { 30.0f, 0.1f, 30.0f }), k_FloorColor);
			if (mode == Mode::Spot)
			{
				SpotLight spot;
				spot.Position = k_SpotPosition;
				spot.Direction = k_SpotTarget - k_SpotPosition;
				spot.Intensity = 1.5f;
				spot.Range = 15.0f;
				spot.InnerConeAngle = 25.0f;
				spot.OuterConeAngle = 40.0f;
				spot.CastShadows = shadows;
				spot.SourceRadius = m_LocalSourceRadius;
				renderer.SubmitLight(spot);
				const ShadowProbeLight spotLight = renderer.GetLastSubmittedLight();
				if (m_Variant.Cube)
					renderer.SubmitMesh(box, Box(k_SpotCube, glm::vec3(0.1f)), { 0.8f, 0.8f, 0.8f, 1.0f });
				renderer.SubmitMesh(m_Variant.SpotCaster == 2 ? renderer.GetSphereMesh() : box, Box({ 0.0f, 0.5f, 0.0f }, glm::vec3(1.0f)), { 0.8f, 0.4f, 0.3f, 1.0f }, nullptr, m_Variant.SpotCaster == 0 ? ShadowCasting::On : ShadowCasting::ShadowsOnly);
				if (probes)
				{
					renderer.AddShadowProbe(spotLight, k_SpotBehind, k_SpotBehindKey);
					renderer.AddShadowProbe(spotLight, k_SpotOpen, k_SpotOpenKey);
					renderer.AddShadowProbe(spotLight, k_SpotBehind, k_SpotClearedKey, glm::length(k_SpotPosition - k_SpotBehind) - 0.5f);
					SpotLight skipsBox = spot;
					skipsBox.Intensity = 0.1f;
					skipsBox.ShadowCasterGroups = ~1u;
					renderer.SubmitLight(skipsBox);
					renderer.AddShadowProbe(renderer.GetLastSubmittedLight(), k_SpotBehind, k_SpotGroupsKey);
					renderer.SubmitMesh(box, Box(k_GlassCenter, glm::vec3(0.6f)), { 0.5f, 0.8f, 1.0f, 0.4f }, m_GlassMaterial, ShadowCasting::On, 2u);
					renderer.AddShadowProbe(spotLight, k_GlassBehind, k_GlassBehindKey);
					SpotLight skipsGlass = skipsBox;
					skipsGlass.ShadowCasterGroups = ~2u;
					renderer.SubmitLight(skipsGlass);
					renderer.AddShadowProbe(renderer.GetLastSubmittedLight(), k_GlassBehind, k_GlassGroupsKey);
					PointLight uncast;
					uncast.Position = k_Uncast + glm::vec3(0.0f, 0.5f, 0.0f);
					uncast.Range = 2.0f;
					renderer.SubmitLight(uncast);
					renderer.AddShadowProbe(renderer.GetLastSubmittedLight(), k_Uncast, k_UncastKey);
				}
			}
			else if (mode == Mode::Point)
			{
				PointLight point;
				point.Position = k_PointPosition + (m_Variant.PointNudged ? glm::vec3(0.15f, 0.0f, 0.0f) : glm::vec3(0.0f));
				point.Intensity = 1.5f;
				point.Range = 12.0f;
				point.CastShadows = shadows;
				point.SourceRadius = m_LocalSourceRadius;
				renderer.SubmitLight(point);
				if (probes)
					renderer.AddShadowProbe(renderer.GetLastSubmittedLight(), k_PointBehind, k_PointBehindKey);
				for (const glm::vec2 offset : { glm::vec2(1, 0), glm::vec2(-1, 0), glm::vec2(0, 1), glm::vec2(0, -1) })
					renderer.SubmitMesh(box, Box({ offset.x * k_PillarRing, 0.6f, offset.y * k_PillarRing }, { 0.6f, 1.2f, 0.6f }), { 0.4f, 0.5f, 0.8f, 1.0f });
				if (m_Variant.Cube)
					renderer.SubmitMesh(box, Box(k_PointCube, glm::vec3(0.1f)), { 0.8f, 0.8f, 0.8f, 1.0f });
				if (m_Variant.PointSlab)
					renderer.SubmitMesh(box, Box({ 1.25f, 0.975f, 0.25f }, { 0.3f, 0.05f, 0.5f }), { 0.4f, 0.5f, 0.8f, 1.0f });
				renderer.SubmitMesh(renderer.GetSphereMesh(), Box(k_PointPosition, glm::vec3(0.2f)), glm::vec4(1.0f), nullptr, ShadowCasting::Off);
			}
			else
			{
				for (int i = 0; i < k_BudgetLights; ++i)
				{
					const float x = -11.0f + 2.0f * static_cast<float>(i);
					SpotLight spot;
					spot.Position = { x, 3.0f, -1.5f };
					spot.Direction = { i == m_Variant.BudgetTurned ? 0.35f : 0.0f, -1.0f, 0.6f };
					spot.Intensity = 0.8f;
					spot.Range = 8.0f;
					spot.OuterConeAngle = 35.0f;
					spot.CastShadows = shadows;
					renderer.SubmitLight(spot);
					renderer.SubmitMesh(box, Box({ x, 0.3f, 0.0f }, glm::vec3(0.6f)), { 0.8f, 0.4f, 0.3f, 1.0f }, nullptr, ShadowCasting::On, m_Variant.BudgetSplit ? 2u << i : 1u);
					// Enough copies under the middle spots to instance their batches, whose lists then start past the first.
					for (int copy = 0; m_Variant.BudgetSplit && (i == 5 || i == 6) && copy < 8; ++copy)
						renderer.SubmitMesh(box, Box({ x - 0.45f + 0.3f * static_cast<float>(copy % 4), 0.1f, 0.8f + 0.3f * static_cast<float>(copy / 4) }, glm::vec3(0.15f)), { 0.8f, 0.4f, 0.3f, 1.0f }, nullptr, ShadowCasting::On, 2u << i);
				}
			}
			return;
		}

		DirectionalLight sun;
		sun.Intensity = m_Variant.Corner ? k_CornerSunIntensity : 1.0f;
		sun.CastShadows = shadows;
		sun.SourceAngle = m_SunSourceAngle;
		sun.Direction = m_Variant.Ledge || m_Variant.Hidden != 0 ? k_LedgeSunDirection : m_Variant.Corner ? k_CornerSunDirection : mode == Mode::Acne ? k_GrazingDirection : mode == Mode::Skinned ? k_FoxSunDirection : k_SunDirection;
		renderer.SubmitLight(sun);
		renderer.SetAmbientLight(glm::vec3(1.0f), 0.3f);

		if (mode == Mode::Probe || probes)
		{
			const ShadowProbeLight sunLight = renderer.GetLastSubmittedLight();
			renderer.AddShadowProbe(sunLight, k_SunBehind, k_SunBehindKey);
			renderer.AddShadowProbe(sunLight, k_SunOpen, k_SunOpenKey);
			for (int i = 0; i < k_SweepProbes; ++i)
			{
				renderer.AddShadowProbe(sunLight, SweepPoint(i), k_SweepKey + i);
				if (mode == Mode::Probe)
				{
					// Red in shadow, green lit; the spheres themselves cast nothing.
					const float lit = renderer.GetShadowProbeResult(k_SweepKey + i).value_or(1.0f);
					renderer.SubmitMesh(renderer.GetSphereMesh(), Box(SweepPoint(i) + glm::vec3(0.0f, 0.4f, 0.0f), glm::vec3(0.02f)),
						{ 1.0f - lit, lit, 0.1f, 1.0f }, nullptr, ShadowCasting::Off);
				}
			}
		}

		switch (mode)
		{
			case Mode::Acne:
				renderer.SubmitMesh(box, Box({ 0.0f, -0.025f, 0.0f }, { 8.0f, 0.05f, 8.0f }), k_FloorColor);
				renderer.SubmitMesh(box, Box(k_AcneBlock, glm::vec3(0.4f)), { 0.8f, 0.4f, 0.3f, 1.0f });
				break;

			case Mode::Skinned:
				renderer.SubmitMesh(box, Box({ 0.0f, -0.05f, 0.0f }, { 20.0f, 0.1f, 20.0f }), k_FloorColor);
				if (m_Fox && palette)
				{
					for (const SubMesh& submesh : m_Fox->GetSubMeshes())
					{
						if (submesh.Mesh->HasSkin())
							renderer.SubmitSkinnedMesh(submesh.Mesh, m_FoxTransform, *palette, glm::vec4(1.0f), m_FoxMaterial);
					}
				}
				break;

			case Mode::Sun:
			default:
				if (m_Variant.Hidden != 0)
				{
					renderer.SubmitMesh(box, Box({ 0.0f, -0.05f, -2.0f }, { 16.0f, 0.1f, 20.0f }), k_FloorColor, nullptr, m_Variant.Hidden == 4 ? ShadowCasting::Off : ShadowCasting::On);
					renderer.SubmitMesh(box, Box(0.5f * (k_HiddenSlabMin + k_HiddenSlabMax), k_HiddenSlabMax - k_HiddenSlabMin), k_FloorColor);
					const glm::vec3 shift{ m_Variant.HiddenShift, 0.0f, 0.0f };
					const glm::vec3 size = k_HiddenRailMax - k_HiddenRailMin;
					const glm::vec3 center = 0.5f * (k_HiddenRailMin + k_HiddenRailMax) + shift;
					if (m_Variant.Hidden == 3)
					{
						const glm::vec3 piece{ size.x / 8.0f, size.y, size.z };
						for (int i = 0; i < 8; ++i)
							renderer.SubmitMesh(box, Box({ k_HiddenRailMin.x + shift.x + piece.x * (static_cast<float>(i) + 0.5f), center.y, center.z }, piece), k_FloorColor);
					}
					else
					{
						const glm::mat4 mirror = m_Variant.Hidden == 2 ? glm::scale(glm::mat4(1.0f), { -1.0f, 1.0f, 1.0f }) : glm::mat4(1.0f);
						renderer.SubmitMesh(box, Box(center, size) * mirror, k_FloorColor);
					}
					break;
				}
				if (m_Variant.Ledge)
				{
					renderer.SubmitMesh(box, Box({ 3.0f, 0.5f * k_LedgeHeight, 0.0f }, { 6.0f, k_LedgeHeight, 16.0f }), k_FloorColor);
					renderer.SubmitMesh(box, Box({ 1.0f, -0.05f, 0.0f }, { 10.0f, 0.1f, 16.0f }), k_FloorColor);
					renderer.SubmitMesh(box, Box(0.5f * (k_RailMin + k_RailMax), k_RailMax - k_RailMin), k_FloorColor);
					break;
				}
				if (m_Variant.Corner)
				{
					// The east wall, the ceiling over it, the south wall at z = 0 and the floor; open to the west and north.
					constexpr float h = k_CornerHeight;
					constexpr float t = k_CornerWall;
					const glm::vec3 boxes[4][2] = {
						{ { 0.0f, 0.0f, -t }, { t, h, 8.0f } },
						{ { -6.0f, h, -t }, { t, h + t, 8.0f } },
						{ { -6.0f, 0.0f, -t }, { t, h, 0.0f } },
						{ { -6.0f, -t, -t }, { t, 0.0f, 8.0f } },
					};
					for (const auto& [lo, hi] : boxes)
						renderer.SubmitMesh(box, Box((lo + hi) * 0.5f, hi - lo), k_FloorColor);
					break;
				}
				renderer.SubmitMesh(box, Box({ 0.0f, -0.05f, 0.0f }, { 60.0f, 0.1f, 60.0f }), k_FloorColor);
				renderer.SubmitMesh(box, Box({ 0.0f, 1.0f, 0.0f }, k_BoxSize), { 0.8f, 0.4f, 0.3f, 1.0f });
				renderer.SubmitMesh(box, Box(k_NearPillar, k_PillarSize), { 0.4f, 0.5f, 0.8f, 1.0f });
				renderer.SubmitMesh(box, Box(k_FarPillar, k_PillarSize), { 0.4f, 0.8f, 0.5f, 1.0f });
				if (m_Variant.Cube)
					renderer.SubmitMesh(box, Box({ k_CubeFoot.x, k_CubeHeight, k_CubeFoot.z }, glm::vec3(0.1f)), { 0.8f, 0.8f, 0.8f, 1.0f });
				renderer.SubmitMesh(renderer.GetSphereMesh(), Box({ 2.5f + m_Variant.SphereShift, 0.6f, -1.0f }, glm::vec3(1.2f)), { 0.9f, 0.9f, 0.4f, 1.0f });
				break;
		}
	}

	void ShadowTest::DrawInto(Framebuffer* target, Mode mode, bool shadows, const PerspectiveCamera& camera, bool probes)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Framebuffer* previous = Renderer::GetRenderTarget();
		if (target)
			Renderer::SetRenderTarget(target);

		renderer.BeginScene(camera);
		renderer.Clear(m_ClearColor);
		DrawMode(renderer, mode, shadows, &m_FoxPalette, probes);
		renderer.EndScene();

		if (target)
			Renderer::SetRenderTarget(previous);
	}

	void ShadowTest::DrawFloorTiles(Framebuffer* target, Material* material, const PerspectiveCamera& camera)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);
		renderer.BeginScene(camera);
		renderer.Clear(m_ClearColor);
		DrawMode(renderer, Mode::Sun, true, nullptr);
		for (const glm::vec3& tile : { k_TileShaded, k_TileOpen })
			renderer.SubmitMesh(renderer.GetBoxMesh(), Box(tile + glm::vec3(0.0f, 0.5f * k_TileSize.y, 0.0f), k_TileSize), glm::vec4(1.0f), material, ShadowCasting::Off);
		renderer.EndScene();
		Renderer::SetRenderTarget(previous);
	}

	void ShadowTest::RunChecks()
	{
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const PerspectiveCamera sunCamera = CameraFor(Mode::Sun, aspect);
		const PerspectiveCamera acneCamera = CameraFor(Mode::Acne, aspect);
		const PerspectiveCamera foxCamera = CameraFor(Mode::Skinned, aspect);

		DrawInto(m_SunPair.On, Mode::Sun, true, sunCamera);
		const Renderer3D::Statistics sunStats = Application::Get().GetRenderer3D().GetStatistics();
		DrawInto(m_SunPair.Off, Mode::Sun, false, sunCamera);
		DrawInto(m_AcnePair.On, Mode::Acne, true, acneCamera);
		DrawInto(m_AcnePair.Off, Mode::Acne, false, acneCamera);
		if (m_Fox)
		{
			DrawInto(m_FoxPair.On, Mode::Skinned, true, foxCamera);
			DrawInto(m_FoxPair.Off, Mode::Skinned, false, foxCamera);
		}
		Application::Get().GetSceneRenderer().Render(*m_EntityScene, m_EntityTarget);
		if (m_TileMaterials[0] && m_TileMaterials[1])
		{
			DrawFloorTiles(m_FloorPair.On, m_TileMaterials[1], sunCamera);
			DrawFloorTiles(m_FloorPair.Off, m_TileMaterials[0], sunCamera);
		}
		else
		{
			Check(false, "the PBR tiles for the ambient floor check are created");
		}

		Check(sunStats.ShadowViews == m_DefaultSettings.CascadeCount && sunStats.ShadowDrawCalls > 0,
			std::format("a casting sun renders {} cascades into the atlas ({} views, {} instanced draws)", m_DefaultSettings.CascadeCount, sunStats.ShadowViews, sunStats.ShadowDrawCalls));

		const std::weak_ptr<int> alive = m_Alive;
		auto readBack = [alive](Framebuffer* target, std::function<void(const TexturePixels&)> check)
		{
			target->GetAttachment(0)->ReadPixels([alive, check = std::move(check)](const TexturePixels& pixels)
			{
				if (!alive.expired())
					check(pixels);
			});
		};

		const glm::mat4 sunViewProjection = sunCamera.GetViewProjectionMatrix();
		const glm::ivec2 behindBox = ToPixel(sunViewProjection, ShadowOnFloor({ 0.0f, 0.0f, 0.0f }, 0.8f * k_BoxSize.y, k_SunDirection), k_CheckWidth, k_CheckHeight);
		const glm::ivec2 behindFarPillar = ToPixel(sunViewProjection, ShadowOnFloor({ k_FarPillar.x, 0.0f, k_FarPillar.z }, 0.8f * k_PillarSize.y, k_SunDirection), k_CheckWidth, k_CheckHeight);
		const glm::ivec2 inSun = ToPixel(sunViewProjection, { 3.0f, 0.0f, -2.0f }, k_CheckWidth, k_CheckHeight);

		readBack(m_SunPair.Off, [this](const TexturePixels& pixels) { m_SunPair.OffPixels = pixels.Data; });
		readBack(m_SunPair.On, [this, behindBox, behindFarPillar, inSun](const TexturePixels& pixels)
		{
			const glm::vec4 shadowOn = PixelAt(pixels, behindBox);
			const glm::vec4 shadowOff = PixelAt(m_SunPair.OffPixels, k_CheckWidth, behindBox);
			Check(shadowOn.g < 0.75f * shadowOff.g, std::format("the floor behind a box goes dark when the sun casts ({:.3f} against {:.3f})", shadowOn.g, shadowOff.g));

			const glm::vec4 farOn = PixelAt(pixels, behindFarPillar);
			const glm::vec4 farOff = PixelAt(m_SunPair.OffPixels, k_CheckWidth, behindFarPillar);
			Check(farOn.g < 0.75f * farOff.g, std::format("so does the floor behind a pillar 35 m off, in a far cascade ({:.3f} against {:.3f})", farOn.g, farOff.g));

			const glm::vec4 sunOn = PixelAt(pixels, inSun);
			const glm::vec4 sunOff = PixelAt(m_SunPair.OffPixels, k_CheckWidth, inSun);
			Check(sunOn == sunOff, std::format("the floor in the sun is unchanged by shadows ({:.3f} against {:.3f})", sunOn.g, sunOff.g));
		});

		readBack(m_EntityTarget, [this, behindBox, inSun](const TexturePixels& pixels)
		{
			// The entity scene's camera matches the sun scene's, at the target's aspect.
			const glm::vec4 hidden = PixelAt(pixels, ToPixel(CameraFor(Mode::Sun, static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight)).GetViewProjectionMatrix(), { 0.0f, 1.0f, 0.0f }, k_CheckWidth, k_CheckHeight));
			const glm::vec4 shadow = PixelAt(pixels, behindBox);
			const glm::vec4 sun = PixelAt(pixels, inSun);
			Check(std::abs(hidden.r - hidden.g) < 0.05f && shadow.g < 0.75f * sun.g,
				std::format("a ShadowsOnly box through the ECS isn't drawn but shadows the floor (where it stands {:.2f}/{:.2f}; shadow {:.3f}, sun {:.3f})", hidden.r, hidden.g, shadow.g, sun.g));
		});

		if (m_TileMaterials[0] && m_TileMaterials[1])
		{
			const glm::vec3 top{ 0.0f, k_TileSize.y, 0.0f };
			const glm::ivec2 shaded = ToPixel(sunViewProjection, k_TileShaded + top, k_CheckWidth, k_CheckHeight);
			const glm::ivec2 open = ToPixel(sunViewProjection, k_TileOpen + top, k_CheckWidth, k_CheckHeight);
			const glm::ivec2 beside = ToPixel(sunViewProjection, k_TileBeside, k_CheckWidth, k_CheckHeight);
			readBack(m_FloorPair.Off, [this](const TexturePixels& pixels) { m_FloorPair.OffPixels = pixels.Data; });
			readBack(m_FloorPair.On, [this, shaded, open, beside](const TexturePixels& pixels)
			{
				const glm::vec4 shadedOn = PixelAt(pixels, shaded);
				const glm::vec4 shadedOff = PixelAt(m_FloorPair.OffPixels, k_CheckWidth, shaded);
				const glm::vec3 expected = glm::convertLinearToSRGB(k_TileAmbientFloor * k_TileBase);
				const glm::vec3 delta = glm::abs(glm::vec3(shadedOn) - expected);
				Check((std::max)({ delta.r, delta.g, delta.b }) <= 4.0f / 255.0f && shadedOn.g > 1.5f * shadedOff.g,
					std::format("a PBR tile with an AmbientFloor in the box's shadow reads floor x base colour ({:.3f} {:.3f} {:.3f}, expected {:.3f} {:.3f} {:.3f}; {:.3f} without the floor)",
						shadedOn.r, shadedOn.g, shadedOn.b, expected.r, expected.g, expected.b, shadedOff.g));

				const glm::vec4 besideOn = PixelAt(pixels, beside);
				const glm::vec4 besideOff = PixelAt(m_FloorPair.OffPixels, k_CheckWidth, beside);
				Check(besideOn == besideOff, std::format("the shadowed floor beside it stays as dark ({:.3f} against {:.3f})", besideOn.g, besideOff.g));

				const glm::vec4 openOn = PixelAt(pixels, open);
				const glm::vec4 openOff = PixelAt(m_FloorPair.OffPixels, k_CheckWidth, open);
				Check(openOn == openOff, std::format("a tile in the sun, lit above its floor, is unchanged by it ({:.3f} against {:.3f})", openOn.g, openOff.g));
			});
		}

		const glm::mat4 acneViewProjection = acneCamera.GetViewProjectionMatrix();
		readBack(m_AcnePair.Off, [this](const TexturePixels& pixels) { m_AcnePair.OffPixels = pixels.Data; });
		const glm::ivec2 acneBlockShadow = ToPixel(acneViewProjection, k_AcneBlockShadow, k_CheckWidth, k_CheckHeight);
		readBack(m_AcnePair.On, [this, acneViewProjection, acneBlockShadow](const TexturePixels& pixels)
		{
			const glm::vec4 blockOn = PixelAt(pixels, acneBlockShadow);
			const glm::vec4 blockOff = PixelAt(m_AcnePair.OffPixels, k_CheckWidth, acneBlockShadow);
			Check(blockOn.g < 0.75f * blockOff.g, std::format("the grazing sun's shadows do draw: a block on the plane casts its long shadow ({:.3f} against {:.3f})", blockOn.g, blockOff.g));

			int samples = 0, darker = 0;
			for (int z = -3; z <= 3; ++z)
			{
				for (int x = -3; x <= 3; ++x)
				{
					const glm::ivec2 pixel = ToPixel(acneViewProjection, { static_cast<float>(x), 0.0f, static_cast<float>(z) }, k_CheckWidth, k_CheckHeight);
					const glm::vec4 on = PixelAt(pixels, pixel);
					const glm::vec4 off = PixelAt(m_AcnePair.OffPixels, k_CheckWidth, pixel);
					++samples;
					darker += on.g < off.g - 2.0f / 255.0f ? 1 : 0;
				}
			}
			Check(darker == 0, std::format("a plane the sun grazes at 80 degrees doesn't shadow itself ({} of {} points darker)", darker, samples));
		});

		if (m_Fox)
		{
			const glm::vec3 foxCenter = 0.5f * (m_FoxMin + m_FoxMax);
			const float torso = 0.6f * (m_FoxMax.y - m_FoxMin.y);
			const glm::vec3 shadowPoint = ShadowOnFloor({ foxCenter.x, 0.0f, foxCenter.z }, torso, k_FoxSunDirection);
			const glm::ivec2 pixel = ToPixel(foxCamera.GetViewProjectionMatrix(), shadowPoint, k_CheckWidth, k_CheckHeight);
			readBack(m_FoxPair.Off, [this](const TexturePixels& pixels) { m_FoxPair.OffPixels = pixels.Data; });
			readBack(m_FoxPair.On, [this, pixel](const TexturePixels& pixels)
			{
				const glm::vec4 on = PixelAt(pixels, pixel);
				const glm::vec4 off = PixelAt(m_FoxPair.OffPixels, k_CheckWidth, pixel);
				Check(on.g < 0.85f * off.g, std::format("the skinned Fox casts onto the floor beside it ({:.3f} against {:.3f})", on.g, off.g));
			});
		}
		else
		{
			Check(false, "Fox.gltf loads for the skinned shadow check");
		}

		RunLocalChecks();
		RunCacheChecks();
	}

	void ShadowTest::RunCacheChecks()
	{
		using Access = Internal::Renderer3DAccess;
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const std::weak_ptr<int> alive = m_Alive;

		auto makeTarget = [this]()
		{
			m_CacheTargets.push_back(MakeTarget("ShadowTest cache"));
			return m_CacheTargets.back();
		};
		auto draw = [&](Mode mode, Framebuffer* target, bool cache)
		{
			Access::SetShadowCacheEnabled(renderer, cache);
			DrawInto(target, mode, true, CameraFor(mode, aspect));
			return renderer.GetStatistics();
		};
		auto drawEntities = [&](Framebuffer* target, bool cache)
		{
			Access::SetShadowCacheEnabled(renderer, cache);
			Application::Get().GetSceneRenderer().Render(*m_EntityScene, target);
			return renderer.GetStatistics();
		};
		// Reads each target once, and calls done with their bytes when the last one is in.
		auto readAll = [alive](std::vector<Framebuffer*> targets, std::function<void(const std::vector<std::vector<uint8_t>>&)> done)
		{
			struct Pending
			{
				std::vector<std::vector<uint8_t>> Pixels;
				size_t Left = 0;
				std::function<void(const std::vector<std::vector<uint8_t>>&)> Done;
			};
			auto pending = std::make_shared<Pending>();
			pending->Pixels.resize(targets.size());
			pending->Left = targets.size();
			pending->Done = std::move(done);
			for (size_t i = 0; i < targets.size(); ++i)
			{
				targets[i]->GetAttachment(0)->ReadPixels([alive, pending, i](const TexturePixels& pixels)
				{
					if (alive.expired())
						return;
					pending->Pixels[i] = pixels.Data;
					if (--pending->Left == 0)
						pending->Done(pending->Pixels);
				});
			}
		};
		auto differing = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
		{
			if (a.size() != b.size())
				return (std::max)(a.size(), b.size());
			size_t count = 0;
			for (size_t i = 0; i < a.size(); ++i)
				count += a[i] != b[i] ? 1 : 0;
			return count;
		};

		const bool foxLoaded = m_Fox != nullptr;
		struct ModeCase
		{
			Mode SceneMode;
			const char* Name;
		};
		for (const ModeCase& testCase : { ModeCase{ Mode::Sun, "sun" }, ModeCase{ Mode::Spot, "spot light" }, ModeCase{ Mode::Point, "point light" },
			ModeCase{ Mode::Budget, "budget" }, ModeCase{ Mode::Skinned, "skinned Fox" } })
		{
			if (testCase.SceneMode == Mode::Skinned && !foxLoaded)
				continue;
			Framebuffer* off = makeTarget();
			Framebuffer* first = makeTarget();
			Framebuffer* again = makeTarget();
			draw(testCase.SceneMode, off, false);
			const Renderer3D::Statistics firstStats = draw(testCase.SceneMode, first, true);
			const Renderer3D::Statistics againStats = draw(testCase.SceneMode, again, true);
			Check(firstStats.ShadowViews > 0 && firstStats.ShadowViewsDrawn == firstStats.ShadowViews && againStats.ShadowViewsDrawn == 0 && againStats.ShadowTilesCached == againStats.ShadowViews,
				std::format("the {} scene redraws all {} tiles after a cache-off one ({} drawn) and keeps them all when drawn again ({} drawn, {} cached)",
					testCase.Name, firstStats.ShadowViews, firstStats.ShadowViewsDrawn, againStats.ShadowViewsDrawn, againStats.ShadowTilesCached));
			const std::string name = testCase.Name;
			readAll({ off, first, again }, [this, name, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t first = differing(pixels[0], pixels[1]);
				const size_t again = differing(pixels[0], pixels[2]);
				Check(!pixels[0].empty() && first == 0 && again == 0,
					std::format("the {} scene is the same picture to the byte with the tile cache off, on and on again ({} and {} bytes differ)", name, first, again));
			});
		}

		{
			Framebuffer* reference = makeTarget();
			Framebuffer* turned = makeTarget();
			draw(Mode::Budget, makeTarget(), true);
			m_Variant.BudgetTurned = 6;
			const Renderer3D::Statistics stats = draw(Mode::Budget, turned, true);
			draw(Mode::Budget, reference, false);
			m_Variant.BudgetTurned = -1;
			Check(stats.ShadowViewsDrawn == 1 && stats.ShadowTilesCached + 1 == stats.ShadowViews,
				std::format("turning one of the budget's twelve spot lights redraws one of its {} tiles ({} drawn, {} cached)", stats.ShadowViews, stats.ShadowViewsDrawn, stats.ShadowTilesCached));
			readAll({ reference, turned }, [this, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t count = differing(pixels[0], pixels[1]);
				Check(!pixels[0].empty() && count == 0, std::format("and the picture matches the cache-off one to the byte ({} bytes differ)", count));
			});
		}

		{
			Framebuffer* reference = makeTarget();
			Framebuffer* nudged = makeTarget();
			draw(Mode::Point, makeTarget(), true);
			m_Variant.PointNudged = true;
			const Renderer3D::Statistics stats = draw(Mode::Point, nudged, true);
			draw(Mode::Point, reference, false);
			m_Variant.PointNudged = false;
			Check(stats.ShadowViews == 6 && stats.ShadowViewsDrawn == 6,
				std::format("nudging a point light redraws its six faces ({} of {} drawn)", stats.ShadowViewsDrawn, stats.ShadowViews));
			readAll({ reference, nudged }, [this, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t count = differing(pixels[0], pixels[1]);
				Check(!pixels[0].empty() && count == 0, std::format("and the picture matches the cache-off one to the byte ({} bytes differ)", count));
			});
		}

		{
			Framebuffer* boxShadow = makeTarget();
			Framebuffer* sphereShadow = makeTarget();
			Framebuffer* reference = makeTarget();
			m_Variant.SpotCaster = 1;
			draw(Mode::Spot, boxShadow, true);
			m_Variant.SpotCaster = 2;
			const Renderer3D::Statistics stats = draw(Mode::Spot, sphereShadow, true);
			draw(Mode::Spot, reference, false);
			m_Variant.SpotCaster = 0;
			Check(stats.ShadowViews == 1 && stats.ShadowViewsDrawn == 1,
				std::format("swapping the box a spot light shadows for a sphere, at the same transform, redraws its tile ({} of {} drawn)", stats.ShadowViewsDrawn, stats.ShadowViews));
			readAll({ boxShadow, sphereShadow, reference }, [this, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t stale = differing(pixels[2], pixels[1]);
				const size_t changed = differing(pixels[0], pixels[1]);
				Check(!pixels[0].empty() && stale == 0 && changed > 0,
					std::format("and the shadow changes ({} bytes) and matches the cache-off one to the byte ({} bytes differ)", changed, stale));
			});
		}

		if (foxLoaded)
		{
			Framebuffer* before = makeTarget();
			Framebuffer* after = makeTarget();
			Framebuffer* reference = makeTarget();
			draw(Mode::Skinned, before, true);
			const std::vector<glm::mat4> savedPalette = m_FoxPalette;
			m_FoxAnimator.Update(0.4f);
			const std::span<const glm::mat4> posed = m_FoxAnimator.GetSkinningPalette();
			if (!posed.empty())
				m_FoxPalette.assign(posed.begin(), posed.end());
			const bool posesDiffer = m_FoxPalette != savedPalette;
			const Renderer3D::Statistics stats = draw(Mode::Skinned, after, true);
			draw(Mode::Skinned, reference, false);
			m_FoxPalette = savedPalette;
			Check(posesDiffer && stats.ShadowViewsDrawn > 0,
				std::format("a new pose of the skinned Fox redraws the tiles it reaches ({} of {} drawn, poses {})", stats.ShadowViewsDrawn, stats.ShadowViews, posesDiffer ? "differ" : "match"));
			readAll({ before, after, reference }, [this, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t stale = differing(pixels[2], pixels[1]);
				const size_t changed = differing(pixels[0], pixels[1]);
				Check(!pixels[0].empty() && stale == 0 && changed > 0,
					std::format("and the Fox's shadow changes ({} bytes) and matches the cache-off one to the byte ({} bytes differ)", changed, stale));
			});
		}

		if (m_EntityBox.IsValid())
		{
			MeshRendererComponent& boxRenderer = m_EntityBox.GetComponent<MeshRendererComponent>();
			Mesh* const original = boxRenderer.Mesh;
			Framebuffer* boxShadow = makeTarget();
			Framebuffer* sphereShadow = makeTarget();
			Framebuffer* reference = makeTarget();
			boxRenderer.Static = true;
			drawEntities(makeTarget(), true);
			drawEntities(boxShadow, true);
			boxRenderer.Mesh = renderer.GetSphereMesh();
			const Renderer3D::Statistics stats = drawEntities(sphereShadow, true);
			drawEntities(reference, false);
			boxRenderer.Mesh = original;
			boxRenderer.Static = false;
			Check(stats.ShadowViews == 4 && stats.ShadowViewsDrawn == 3,
				std::format("swapping the mesh of a static ShadowsOnly entity redraws the 3 cascades it touches and keeps the fourth ({} of {} drawn)", stats.ShadowViewsDrawn, stats.ShadowViews));
			readAll({ boxShadow, sphereShadow, reference }, [this, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t stale = differing(pixels[2], pixels[1]);
				const size_t changed = differing(pixels[0], pixels[1]);
				Check(!pixels[0].empty() && stale == 0 && changed > 0,
					std::format("and the entity's shadow changes ({} bytes) and matches the cache-off one to the byte ({} bytes differ)", changed, stale));
			});
		}
		else
		{
			Check(false, "the entity scene's box exists for the static mesh swap check");
		}

		struct ListCase
		{
			Mode SceneMode;
			const char* Name;
			bool Split;
		};
		for (const ListCase& testCase : { ListCase{ Mode::Sun, "sun", false }, ListCase{ Mode::Point, "point light", false }, ListCase{ Mode::Budget, "budget", false },
			ListCase{ Mode::Budget, "split budget", true }, ListCase{ Mode::Skinned, "skinned Fox", false } })
		{
			if (testCase.SceneMode == Mode::Skinned && !foxLoaded)
				continue;
			Framebuffer* every = makeTarget();
			Framebuffer* listed = makeTarget();
			m_Variant.BudgetSplit = testCase.Split;
			Access::SetShadowViewListsEnabled(renderer, false);
			draw(testCase.SceneMode, every, false);
			const uint32_t everyInstances = Access::ShadowInstancesDrawn(renderer);
			Access::SetShadowViewListsEnabled(renderer, true);
			const Renderer3D::Statistics listedStats = draw(testCase.SceneMode, listed, false);
			const uint32_t listedInstances = Access::ShadowInstancesDrawn(renderer);
			m_Variant.BudgetSplit = false;
			// Only the split boxes are separate draws; elsewhere one batch reaches every view.
			const bool fewer = testCase.Split ? listedInstances * 2 < everyInstances && listedStats.InstancedShadowDraws >= 2 : listedInstances <= everyInstances;
			Check(listedInstances > 0 && fewer,
				std::format("the {} scene draws each caster only into the views it reaches ({} atlas instances, {} into every view)", testCase.Name, listedInstances, everyInstances));
			const std::string name = testCase.Name;
			readAll({ every, listed }, [this, name, differing](const std::vector<std::vector<uint8_t>>& pixels)
			{
				const size_t count = differing(pixels[0], pixels[1]);
				Check(!pixels[0].empty() && count == 0, std::format("and the {} picture matches drawing into every view to the byte ({} bytes differ)", name, count));
			});
		}

		Access::SetShadowCacheEnabled(renderer, true);
	}

	void ShadowTest::RunLocalChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const PerspectiveCamera spotCamera = CameraFor(Mode::Spot, aspect);
		const PerspectiveCamera pointCamera = CameraFor(Mode::Point, aspect);
		const PerspectiveCamera budgetCamera = CameraFor(Mode::Budget, aspect);

		DrawInto(m_SpotPair.On, Mode::Spot, true, spotCamera);
		const Renderer3D::Statistics spotStats = renderer.GetStatistics();
		DrawInto(m_SpotPair.Off, Mode::Spot, false, spotCamera);
		DrawInto(m_PointPair.On, Mode::Point, true, pointCamera);
		const Renderer3D::Statistics pointStats = renderer.GetStatistics();
		DrawInto(m_PointPair.Off, Mode::Point, false, pointCamera);
		DrawInto(m_BudgetPair.On, Mode::Budget, true, budgetCamera);
		const Renderer3D::Statistics budgetStats = renderer.GetStatistics();
		m_BudgetSecondFramePending = true;

		Check(spotStats.ShadowViews == 1 && spotStats.ShadowedLights == 1 && spotStats.ShadowCascades == 0,
			std::format("a casting spot light renders one tile ({} tiles, {} shadowed lights)", spotStats.ShadowViews, spotStats.ShadowedLights));
		Check(pointStats.ShadowViews == 6 && pointStats.ShadowedLights == 1,
			std::format("a casting point light renders six cube faces ({} tiles)", pointStats.ShadowViews));
		const uint32_t cap = (std::min)(renderer.GetCapabilities().MaxShadowedLocalLights, Renderer3D::k_MaxShadowedLocalLights);
		Check(budgetStats.ShadowedLights == cap && budgetStats.UnshadowedLights == k_BudgetLights - cap && budgetStats.LocalLights == static_cast<uint32_t>(k_BudgetLights),
			std::format("{} casting spot lights, {} shadow slots: the rest light unshadowed ({} shadowed, {} unshadowed)", k_BudgetLights, cap, budgetStats.ShadowedLights, budgetStats.UnshadowedLights));

		{
			const SpotLightComponent component;
			SpotLightComponent casting = component;
			casting.CastShadows = true;
			casting.ShadowStrength = 0.5f;
			casting.ShadowCasterGroups = 6u;
			const SpotLight light = casting.ToLight(Transform3DComponent());
			Check(light.CastShadows && light.ShadowStrength == 0.5f && light.ShadowCasterGroups == 6u && !component.ToLight(Transform3DComponent()).CastShadows,
				"SpotLightComponent::ToLight carries CastShadows, ShadowStrength and ShadowCasterGroups");
			casting.SourceRadius = 0.37f;
			PointLightComponent pointCasting;
			pointCasting.SourceRadius = 0.21f;
			Check(casting.ToLight(Transform3DComponent()).SourceRadius == 0.37f && pointCasting.ToLight(Transform3DComponent()).SourceRadius == 0.21f
					&& component.ToLight(Transform3DComponent()).SourceRadius == SpotLight().SourceRadius,
				"SpotLightComponent::ToLight and PointLightComponent::ToLight carry SourceRadius");
		}

		// Shadow slots go by rank even when every light fits the budget: ten casting spot lights in a
		// row away from the camera, submitted farthest first. The two farthest light unshadowed, and
		// a probe of an unshadowed light answers at once while a shadowed one waits for the GPU.
		{
			Renderer3D* rankRenderer = Renderer3D::Create();
			PerspectiveCamera camera(60.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ 0.0f, 4.0f, 6.0f });
			camera.SetTarget({ 0.0f, 0.0f, -6.0f });
			constexpr int k_RankLights = 10;
			constexpr uint64_t k_RankKey = 7000;
			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer::SetRenderTarget(m_EntityTarget);
			const Viewport inset{ 0.0f, 0.0f, static_cast<float>(k_CheckWidth / 2), static_cast<float>(k_CheckHeight / 2) };
			Renderer::SetViewport(inset);
			rankRenderer->BeginScene(camera);
			rankRenderer->Clear({ 0.0f, 0.0f, 0.0f, 1.0f });
			for (int i = 0; i < k_RankLights; ++i)
			{
				const float z = -3.0f * static_cast<float>(k_RankLights - 1 - i);
				SpotLight spot;
				spot.Position = { 0.0f, 3.0f, z };
				spot.Direction = { 0.0f, -1.0f, 0.0f };
				spot.Range = 4.0f;
				spot.OuterConeAngle = 35.0f;
				spot.CastShadows = true;
				rankRenderer->SubmitLight(spot);
				rankRenderer->AddShadowProbe(rankRenderer->GetLastSubmittedLight(), { 0.0f, 1.0f, z }, k_RankKey + i);
			}
			rankRenderer->SubmitMesh(rankRenderer->GetBoxMesh(), Box({ 0.0f, -0.05f, -12.0f }, { 4.0f, 0.1f, 32.0f }), glm::vec4(1.0f));
			rankRenderer->EndScene();
			const std::optional<Viewport> kept = Renderer::GetViewport();
			Renderer::SetRenderTarget(previous);
			Check(kept && kept->Width == inset.Width && kept->Height == inset.Height,
				"a scene with shadows and probes keeps the viewport it was drawn in");

			const uint32_t slots = (std::min)(rankRenderer->GetCapabilities().MaxShadowedLocalLights, Renderer3D::k_MaxShadowedLocalLights);
			std::string unshadowed;
			for (int i = 0; i < k_RankLights; ++i)
				if (rankRenderer->GetShadowProbeResult(k_RankKey + i).has_value())
					unshadowed += std::format("{}{}", unshadowed.empty() ? "" : ", ", i);
			std::string expected;
			for (int i = 0; i < k_RankLights - static_cast<int>(slots); ++i)
				expected += std::format("{}{}", expected.empty() ? "" : ", ", i);
			const Renderer3D::Statistics stats = rankRenderer->GetStatistics();
			rankRenderer->Shutdown();
			delete rankRenderer;
			Check(stats.LocalLights == static_cast<uint32_t>(k_RankLights) && stats.ShadowedLights == slots && unshadowed == expected,
				std::format("with every light inside the budget, the shadow slots go to the {} nearest (unshadowed: submissions [{}], expected [{}])", slots, unshadowed, expected));
		}

		// The budget fade, on its own renderer: four light slots and two shadow slots, six casting point
		// lights in a row away from the camera, each with a block beside it. Drawn with a hard cut and
		// with a band, read back after each: the band dims the last drawn light, and the second
		// shadowed light's shadow, at the shadow slots' edge, lightens. Each light's priority is about
		// 1.5 to 1.7 times the next one's, so a band narrower than that fades nothing.
		{
			Renderer3DParams params;
			params.Capabilities.MaxLocalLights = 4;
			params.Capabilities.MaxShadowedLocalLights = 2;
			Renderer3D* fadeRenderer = Renderer3D::Create(params);
			PerspectiveCamera fadeCamera(45.0f, aspect, 0.1f, 100.0f);
			fadeCamera.SetPosition({ 0.0f, 8.0f, 4.0f });
			fadeCamera.SetTarget({ 0.0f, 0.0f, -6.0f });
			auto lightZ = [](int i) { return -2.0f - 2.5f * static_cast<float>(i); };
			const std::weak_ptr<int> fadeAlive = m_Alive;
			auto drawLights = [&](float band, std::vector<uint8_t>* pixelsOut)
			{
				fadeRenderer->SetLightBudgetFade(band);
				Framebuffer* previous = Renderer::GetRenderTarget();
				Renderer::SetRenderTarget(m_EntityTarget);
				fadeRenderer->BeginScene(fadeCamera);
				fadeRenderer->Clear({ 0.0f, 0.0f, 0.0f, 1.0f });
				fadeRenderer->SetAmbientLight(glm::vec3(1.0f), 0.05f);
				for (int i = 0; i < 6; ++i)
				{
					PointLight light;
					light.Position = { 0.0f, 1.0f, lightZ(i) };
					light.Range = 2.0f;
					light.CastShadows = true;
					fadeRenderer->SubmitLight(light);
					fadeRenderer->SubmitMesh(fadeRenderer->GetBoxMesh(), Box({ 0.35f, 0.2f, lightZ(i) }, glm::vec3(0.4f)), glm::vec4(1.0f));
				}
				fadeRenderer->SubmitMesh(fadeRenderer->GetBoxMesh(), Box({ 0.0f, -0.05f, -8.0f }, { 30.0f, 0.1f, 40.0f }), glm::vec4(1.0f));
				fadeRenderer->EndScene();
				m_EntityTarget->GetAttachment(0)->ReadPixels([fadeAlive, pixelsOut](const TexturePixels& pixels)
				{
					if (!fadeAlive.expired())
						*pixelsOut = pixels.Data;
				});
				Renderer::SetRenderTarget(previous);
				return fadeRenderer->GetStatistics();
			};
			const Renderer3D::Statistics hard = drawLights(0.0f, &m_FadeHardPixels);
			const Renderer3D::Statistics faded = drawLights(2.0f, &m_FadeBandPixels);
			fadeRenderer->Shutdown();
			delete fadeRenderer;
			Check(hard.LocalLights == 4 && hard.FadedLights == 0 && faded.LocalLights == 4 && faded.FadedLights > 0 && hard.ShadowedLights == 2 && faded.ShadowedLights == 2,
				std::format("past the light budget, a fade band dims the lights at its edge (hard cut {} faded, band 2 {} faded; {} and {} shadowed)", hard.FadedLights, faded.FadedLights, hard.ShadowedLights, faded.ShadowedLights));

			const glm::mat4 fadeViewProjection = fadeCamera.GetViewProjectionMatrix();
			m_FadeLastLitPixel = ToPixel(fadeViewProjection, { -0.5f, 0.0f, lightZ(3) }, k_CheckWidth, k_CheckHeight);
			m_FadeShadowPixel = ToPixel(fadeViewProjection, ShadowFromLight({ 0.0f, 1.0f, lightZ(1) }, { 0.45f, 0.4f, lightZ(1) }), k_CheckWidth, k_CheckHeight);
			m_FadePixelsPending = true;
		}

		const std::weak_ptr<int> alive = m_Alive;
		auto readBack = [alive](Framebuffer* target, std::function<void(const TexturePixels&)> check)
		{
			target->GetAttachment(0)->ReadPixels([alive, check = std::move(check)](const TexturePixels& pixels)
			{
				if (!alive.expired())
					check(pixels);
			});
		};

		const glm::mat4 spotViewProjection = spotCamera.GetViewProjectionMatrix();
		const glm::ivec2 behindSpotBox = ToPixel(spotViewProjection, ShadowFromLight(k_SpotPosition, { 0.2f, 0.6f, 0.0f }), k_CheckWidth, k_CheckHeight);
		const glm::ivec2 spotLit = ToPixel(spotViewProjection, { 2.5f, 0.0f, 1.5f }, k_CheckWidth, k_CheckHeight);
		readBack(m_SpotPair.Off, [this](const TexturePixels& pixels) { m_SpotPair.OffPixels = pixels.Data; });
		readBack(m_SpotPair.On, [this, behindSpotBox, spotLit](const TexturePixels& pixels)
		{
			const glm::vec4 on = PixelAt(pixels, behindSpotBox);
			const glm::vec4 off = PixelAt(m_SpotPair.OffPixels, k_CheckWidth, behindSpotBox);
			Check(on.g < 0.75f * off.g, std::format("the floor behind a box goes dark when a spot light casts ({:.3f} against {:.3f})", on.g, off.g));
			const glm::vec4 litOn = PixelAt(pixels, spotLit);
			const glm::vec4 litOff = PixelAt(m_SpotPair.OffPixels, k_CheckWidth, spotLit);
			Check(litOn == litOff && litOff.g > 0.3f, std::format("the floor in the spot light's cone is unchanged where nothing stands ({:.3f} against {:.3f})", litOn.g, litOff.g));
		});

		const glm::mat4 pointViewProjection = pointCamera.GetViewProjectionMatrix();
		std::vector<glm::ivec2> behindPillars, openFloor;
		for (const glm::vec2 offset : { glm::vec2(1, 0), glm::vec2(-1, 0), glm::vec2(0, 1), glm::vec2(0, -1) })
		{
			const glm::vec3 occluder(offset.x * k_PillarRing, 0.6f, offset.y * k_PillarRing);
			behindPillars.push_back(ToPixel(pointViewProjection, ShadowFromLight(k_PointPosition, occluder), k_CheckWidth, k_CheckHeight));
		}
		// The diagonals lie on the seams between cube faces, and close to the light the floor is on the
		// -y face.
		for (const glm::vec3 point : { glm::vec3(2, 0, 2), glm::vec3(-2, 0, 2), glm::vec3(2, 0, -2), glm::vec3(-2, 0, -2),
			glm::vec3(4, 0, 4), glm::vec3(-4, 0, -4), glm::vec3(1, 0, 0.5f), glm::vec3(-0.5f, 0, -1) })
			openFloor.push_back(ToPixel(pointViewProjection, point, k_CheckWidth, k_CheckHeight));

		readBack(m_PointPair.Off, [this](const TexturePixels& pixels) { m_PointPair.OffPixels = pixels.Data; });
		readBack(m_PointPair.On, [this, behindPillars, openFloor](const TexturePixels& pixels)
		{
			int dark = 0;
			for (const glm::ivec2& pixel : behindPillars)
				dark += PixelAt(pixels, pixel).g < 0.75f * PixelAt(m_PointPair.OffPixels, k_CheckWidth, pixel).g ? 1 : 0;
			Check(dark == 4, std::format("a point light's four pillars cast on the +x, -x, +z and -z faces ({} of 4 dark)", dark));

			int changed = 0;
			for (const glm::ivec2& pixel : openFloor)
				changed += PixelAt(pixels, pixel) != PixelAt(m_PointPair.OffPixels, k_CheckWidth, pixel) ? 1 : 0;
			Check(changed == 0, std::format("the open floor around a point light is unchanged, across the cube's seams and on its -y face ({} of {} changed)", changed, openFloor.size()));
		});

		readBack(m_BudgetPair.On, [this](const TexturePixels& pixels) { m_BudgetPair.OffPixels = pixels.Data; });

		// Answers come back a frame or two later, so the probe checks issue probes for a few frames.
		m_ProbeFramesLeft = 8;
		m_ProbeAnswerFrame = -1;
		UpdateProbeChecks();
	}

	// The budget scene again, a frame after the first: tiers, cascades and the versioned buffers must
	// give the same picture frame to frame, not only twice in one frame.
	void ShadowTest::DrawBudgetSecondFrame()
	{
		m_BudgetSecondFramePending = false;
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		DrawInto(m_BudgetPair.Off, Mode::Budget, true, CameraFor(Mode::Budget, aspect));
		const std::weak_ptr<int> alive = m_Alive;
		m_BudgetPair.Off->GetAttachment(0)->ReadPixels([this, alive](const TexturePixels& pixels)
		{
			if (!alive.expired())
				Check(!pixels.Data.empty() && pixels.Data == m_BudgetPair.OffPixels, "a still scene of twelve casting lights draws the same picture in two consecutive frames");
		});
	}

	void ShadowTest::CheckFadePixels()
	{
		m_FadePixelsPending = false;
		const glm::vec4 litHard = PixelAt(m_FadeHardPixels, k_CheckWidth, m_FadeLastLitPixel);
		const glm::vec4 litBand = PixelAt(m_FadeBandPixels, k_CheckWidth, m_FadeLastLitPixel);
		Check(litHard.g > 0.1f && litBand.g < 0.85f * litHard.g,
			std::format("the band visibly dims the last light inside the budget ({:.3f} against {:.3f} with a hard cut)", litBand.g, litHard.g));
		const glm::vec4 shadowHard = PixelAt(m_FadeHardPixels, k_CheckWidth, m_FadeShadowPixel);
		const glm::vec4 shadowBand = PixelAt(m_FadeBandPixels, k_CheckWidth, m_FadeShadowPixel);
		Check(shadowBand.g > shadowHard.g + 0.02f,
			std::format("and hands the last shadow slot over: that light's shadow lightens ({:.3f} against {:.3f} with a hard cut)", shadowBand.g, shadowHard.g));
	}

	void ShadowTest::UpdateProbeChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);

		// A light without a shadow answers at once, before the GPU is asked anything.
		const bool firstFrame = m_ProbeFramesLeft == 8;
		DrawInto(m_ProbeTargets[0], Mode::Sun, true, CameraFor(Mode::Sun, aspect), true);
		DrawInto(m_ProbeTargets[1], Mode::Spot, true, CameraFor(Mode::Spot, aspect), true);
		if (firstFrame)
		{
			const std::optional<float> uncast = renderer.GetShadowProbeResult(k_UncastKey);
			Check(uncast && *uncast == 1.0f, std::format("a probe of a light without a shadow answers 1 at once ({})", uncast ? std::format("{:.3f}", *uncast) : "no answer"));
		}
		DrawInto(m_ProbeTargets[2], Mode::Point, true, CameraFor(Mode::Point, aspect), true);
		const float entityVisibility = m_EntityScene->GetLightVisibility(m_EntitySun, k_SunBehind);
		Application::Get().GetSceneRenderer().Render(*m_EntityScene, m_EntityTarget);
		if (m_ProbeAnswerFrame < 0 && renderer.GetShadowProbeResult(k_SunBehindKey))
			m_ProbeAnswerFrame = 8 - m_ProbeFramesLeft;

		if (--m_ProbeFramesLeft > 0)
			return;

		if (m_FadePixelsPending)
			Check(false, "the budget fade's two frames read back");

		Check(m_ProbeAnswerFrame >= 1 && m_ProbeAnswerFrame <= 4,
			std::format("the GPU's probe answers arrive within four frames ({} frames)", m_ProbeAnswerFrame));

		auto answer = [&renderer](uint64_t key) { return renderer.GetShadowProbeResult(key).value_or(-1.0f); };
		const float sunBehind = answer(k_SunBehindKey);
		const float sunOpen = answer(k_SunOpenKey);
		Check(sunBehind >= 0.0f && sunBehind < 0.05f && sunOpen == 1.0f,
			std::format("a sun probe behind the box reads 0 and one in the open 1 ({:.3f}, {:.3f})", sunBehind, sunOpen));

		const float spotBehind = answer(k_SpotBehindKey);
		const float spotOpen = answer(k_SpotOpenKey);
		Check(spotBehind >= 0.0f && spotBehind < 0.05f && spotOpen == 1.0f,
			std::format("a spot light's probe behind its box reads 0 and one in its cone 1 ({:.3f}, {:.3f})", spotBehind, spotOpen));

		const float spotCleared = answer(k_SpotClearedKey);
		Check(spotCleared > 0.95f, std::format("a probe behind the box with a clearance past it reads 1 ({:.3f})", spotCleared));
		const float spotGroups = answer(k_SpotGroupsKey);
		Check(spotGroups > 0.95f, std::format("a spot light whose caster groups leave out the box's isn't shadowed by it ({:.3f})", spotGroups));
		const float glassBehind = answer(k_GlassBehindKey);
		const float glassGroups = answer(k_GlassGroupsKey);
		Check(glassBehind >= 0.0f && glassBehind < 0.05f && glassGroups > 0.95f,
			std::format("a translucent caster shadows a spot light that shares its group and not one that leaves it out ({:.3f}, {:.3f})", glassBehind, glassGroups));

		const float pointBehind = answer(k_PointBehindKey);
		Check(pointBehind >= 0.0f && pointBehind < 0.05f, std::format("a point light's probe behind a pillar reads 0 ({:.3f})", pointBehind));

		int inBetween = 0;
		const float first = answer(k_SweepKey);
		const float last = answer(k_SweepKey + k_SweepProbes - 1);
		for (int i = 0; i < k_SweepProbes; ++i)
		{
			const float value = answer(k_SweepKey + i);
			inBetween += value > 0.05f && value < 0.95f ? 1 : 0;
		}
		Check(first == 1.0f && last >= 0.0f && last < 0.05f && inBetween > 0,
			std::format("probes across the sun shadow's edge go from 1 to 0 through the PCF edge ({:.3f} .. {:.3f}, {} in between)", first, last, inBetween));

		Check(entityVisibility >= 0.0f && entityVisibility < 0.05f,
			std::format("Scene::GetLightVisibility of the sun behind a ShadowsOnly box reads 0 ({:.3f})", entityVisibility));

		m_IntervalStep = 0;
		m_IntervalDrawn.assign(k_IntervalSteps, 0);
		m_IntervalEnds.assign(k_IntervalSteps, {});
		m_IntervalRead = 0;
		m_IntervalPanRead = 0;
		for (Framebuffer*& target : m_IntervalTargets)
		{
			m_CacheTargets.push_back(MakeTarget("ShadowTest interval"));
			target = m_CacheTargets.back();
		}
	}

	void ShadowTest::RunFilterChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const PerspectiveCamera sunCamera = CameraFor(Mode::Sun, aspect);
		const PerspectiveCamera acneCamera = CameraFor(Mode::Acne, aspect);

		const Renderer3DShadowSettings original = renderer.GetShadowSettings();
		const float originalAngle = m_SunSourceAngle;
		const float originalRadius = m_LocalSourceRadius;
		DirectionalLightComponent& component = m_EntitySun.GetComponent<DirectionalLightComponent>();
		const float originalComponentAngle = component.SourceAngle;

		auto setFilter = [&renderer](ShadowFilter filter)
		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.Filter = filter;
			settings.DebugPenumbra = false;
			renderer.SetShadowSettings(settings);
		};

		std::array<Framebuffer*, k_FilterImageCount> targets{};
		for (Framebuffer*& target : targets)
		{
			m_CacheTargets.push_back(MakeTarget("ShadowTest filters"));
			target = m_CacheTargets.back();
		}

		auto drawSun = [&](FilterImage image, ShadowFilter filter, float angle)
		{
			setFilter(filter);
			m_SunSourceAngle = angle;
			DrawInto(targets[image], Mode::Sun, true, sunCamera);
		};
		drawSun(SunPcf, ShadowFilter::PCF, 0.0f);
		drawSun(SunPcssNoAngle, ShadowFilter::PCSS, 0.0f);
		drawSun(SunPcss, ShadowFilter::PCSS, k_FilterAngle);
		drawSun(SunHard, ShadowFilter::Hard, k_FilterAngle);

		m_Variant.Cube = true;
		drawSun(CubePcf, ShadowFilter::PCF, 0.0f);
		drawSun(CubePcss15, ShadowFilter::PCSS, 1.5f);
		drawSun(CubePcss8, ShadowFilter::PCSS, k_FilterAngle);
		m_Variant.Cube = false;

		setFilter(ShadowFilter::PCSS);
		m_SunSourceAngle = k_FilterAngle;
		DrawInto(targets[AcnePcss], Mode::Acne, true, acneCamera);

		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.CascadeResolution = k_CornerCascadeResolution;
			renderer.SetShadowSettings(settings);
		}
		const PerspectiveCamera cornerCamera = CornerCamera(aspect);
		m_Variant.Corner = true;
		auto drawCorner = [&](FilterImage image, ShadowFilter filter, bool shadows)
		{
			setFilter(filter);
			m_SunSourceAngle = 1.5f;
			DrawInto(targets[image], Mode::Sun, shadows, cornerCamera);
		};
		drawCorner(CornerPcf, ShadowFilter::PCF, true);
		drawCorner(CornerPcss, ShadowFilter::PCSS, true);
		drawCorner(CornerOff, ShadowFilter::PCF, false);
		m_Variant.Corner = false;
		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.CascadeResolution = original.CascadeResolution;
			settings.SoftQuality = ShadowSoftQuality::Low;
			settings.MaxPenumbraRadius = 0.5f;
			renderer.SetShadowSettings(settings);
		}
		const PerspectiveCamera ledgeCamera = LedgeCamera(aspect);
		m_Variant.Ledge = true;
		m_SunSourceAngle = k_FilterAngle;
		setFilter(ShadowFilter::PCF);
		DrawInto(targets[LedgePcf], Mode::Sun, true, ledgeCamera);
		setFilter(ShadowFilter::PCSS);
		DrawInto(targets[LedgePcss], Mode::Sun, true, ledgeCamera);
		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.SoftQuality = ShadowSoftQuality::High;
			renderer.SetShadowSettings(settings);
		}
		const PerspectiveCamera railCamera = RailCamera(aspect);
		setFilter(ShadowFilter::PCF);
		DrawInto(targets[RailPcf], Mode::Sun, true, railCamera);
		setFilter(ShadowFilter::PCSS);
		DrawInto(targets[RailPcss], Mode::Sun, true, railCamera);
		m_Variant.Ledge = false;
		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.SoftQuality = original.SoftQuality;
			settings.MaxPenumbraRadius = original.MaxPenumbraRadius;
			renderer.SetShadowSettings(settings);
		}

		const PerspectiveCamera spotCamera = CameraFor(Mode::Spot, aspect);
		const PerspectiveCamera pointCamera = CameraFor(Mode::Point, aspect);
		auto drawLocal = [&](FilterImage image, Mode mode, ShadowFilter filter, float radius)
		{
			setFilter(filter);
			m_LocalSourceRadius = radius;
			DrawInto(targets[image], mode, true, mode == Mode::Spot ? spotCamera : pointCamera);
		};
		drawLocal(SpotPcf, Mode::Spot, ShadowFilter::PCF, 0.0f);
		drawLocal(SpotPcssNoRadius, Mode::Spot, ShadowFilter::PCSS, 0.0f);
		drawLocal(SpotPcss, Mode::Spot, ShadowFilter::PCSS, k_LocalFilterRadius);
		drawLocal(PointPcf, Mode::Point, ShadowFilter::PCF, 0.0f);
		drawLocal(PointPcssNoRadius, Mode::Point, ShadowFilter::PCSS, 0.0f);
		m_Variant.PointSlab = true;
		drawLocal(PointSeam, Mode::Point, ShadowFilter::PCSS, k_LocalFilterRadius);
		m_Variant.PointSlab = false;

		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.SoftQuality = ShadowSoftQuality::Low;
			settings.MaxPenumbraRadius = 0.5f;
			renderer.SetShadowSettings(settings);
		}
		m_Variant.Cube = true;
		drawLocal(SpotCubePcf, Mode::Spot, ShadowFilter::PCF, 0.0f);
		drawLocal(SpotCubePcss, Mode::Spot, ShadowFilter::PCSS, k_SpotCubeRadius);
		drawLocal(PointCubePcf, Mode::Point, ShadowFilter::PCF, 0.0f);
		drawLocal(PointCubePcss, Mode::Point, ShadowFilter::PCSS, k_PointCubeRadius);
		m_Variant.Cube = false;
		m_LocalSourceRadius = originalRadius;
		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.SoftQuality = original.SoftQuality;
			settings.MaxPenumbraRadius = original.MaxPenumbraRadius;
			renderer.SetShadowSettings(settings);
		}

		auto drawEntities = [&](FilterImage image, ShadowFilter filter, float angle)
		{
			setFilter(filter);
			component.SourceAngle = angle;
			Application::Get().GetSceneRenderer().Render(*m_EntityScene, targets[image]);
		};
		drawEntities(EcsPcf, ShadowFilter::PCF, 0.0f);
		drawEntities(EcsPcssNoAngle, ShadowFilter::PCSS, 0.0f);
		drawEntities(EcsPcss, ShadowFilter::PCSS, k_FilterAngle);

		component.SourceAngle = originalComponentAngle;
		m_SunSourceAngle = originalAngle;
		renderer.SetShadowSettings(original);

		struct Reads
		{
			std::array<std::vector<uint8_t>, k_FilterImageCount> Images;
			int Pending = static_cast<int>(k_FilterImageCount);
		};
		const auto reads = std::make_shared<Reads>();
		const std::weak_ptr<int> alive = m_Alive;
		for (size_t i = 0; i < targets.size(); ++i)
		{
			targets[i]->GetAttachment(0)->ReadPixels([this, alive, reads, i](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				reads->Images[i] = pixels.Data;
				if (--reads->Pending == 0)
					CheckFilterPixels(reads->Images);
			});
		}

		m_FilterProbeSaved = original;
		m_FilterProbeSavedAngle = originalAngle;
		m_FilterProbePhase = 0;
		m_FilterProbeLeft = k_FilterProbeFrames;
		for (std::vector<float>& answers : m_FilterProbeAnswers)
			answers.clear();
	}

	void ShadowTest::CheckFilterPixels(const std::array<std::vector<uint8_t>, k_FilterImageCount>& images)
	{
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const glm::mat4 sunViewProjection = CameraFor(Mode::Sun, aspect).GetViewProjectionMatrix();
		const glm::mat4 acneViewProjection = CameraFor(Mode::Acne, aspect).GetViewProjectionMatrix();
		const glm::mat4 spotViewProjection = CameraFor(Mode::Spot, aspect).GetViewProjectionMatrix();
		const glm::mat4 pointViewProjection = CameraFor(Mode::Point, aspect).GetViewProjectionMatrix();

		Check(!images[SunPcf].empty() && images[SunPcf] == images[SunPcssNoAngle],
			"PCSS with a sun SourceAngle of 0 draws the PCF picture to the byte");

		const EdgeProfile pcfTip = ProfileEdge(images[SunPcf], sunViewProjection, k_TipEdge, 0.35f);
		const EdgeProfile contact = ProfileEdge(images[SunPcss], sunViewProjection, k_ContactEdge, 0.3f);
		const EdgeProfile tip = ProfileEdge(images[SunPcss], sunViewProjection, k_TipEdge, 0.35f);
		Check(contact.Hi - contact.Lo > 0.1f && tip.Hi - tip.Lo > 0.1f && contact.Between + 2 <= tip.Between && tip.Between >= pcfTip.Between + 2,
			std::format("PCSS contact hardening: the penumbra is {} pixels where the box's shadow meets its base and {} at its far tip (PCF {} there)",
				contact.Between, tip.Between, pcfTip.Between));

		const EdgeProfile hardContact = ProfileEdge(images[SunHard], sunViewProjection, k_ContactEdge, 0.3f);
		const EdgeProfile hardTip = ProfileEdge(images[SunHard], sunViewProjection, k_TipEdge, 0.35f);
		Check(hardContact.Hi - hardContact.Lo > 0.1f && hardTip.Hi - hardTip.Lo > 0.1f && hardContact.Lo < 0.75f * hardContact.Hi
				&& hardContact.Furthest <= 3.0f / 255.0f && hardTip.Furthest <= 3.0f / 255.0f,
			std::format("Hard shadows have no values between lit and shadowed across the box's shadow edge ({:.3f} at most away from lit or shadowed, {} between; lit {:.3f}, shadowed {:.3f})",
				(std::max)(hardContact.Furthest, hardTip.Furthest), hardContact.Between + hardTip.Between, hardTip.Hi, hardTip.Lo));

		{
			const glm::vec4 lit = PixelAt(images[CubePcf], k_CheckWidth, ToPixel(sunViewProjection, { 3.0f, 0.0f, -2.0f }, k_CheckWidth, k_CheckHeight));
			float umbra[3] = {};
			const FilterImage cubeImages[3] = { CubePcf, CubePcss15, CubePcss8 };
			const glm::ivec2 center = ToPixel(sunViewProjection, ShadowOnFloor(k_CubeFoot, k_CubeHeight, k_SunDirection), k_CheckWidth, k_CheckHeight);
			for (int image = 0; image < 3; ++image)
			{
				float darkest = 1.0f;
				for (int dy = -1; dy <= 1; ++dy)
					for (int dx = -1; dx <= 1; ++dx)
						darkest = (std::min)(darkest, PixelAt(images[cubeImages[image]], k_CheckWidth, center + glm::ivec2(dx, dy)).g);
				umbra[image] = darkest;
			}
			Check(umbra[0] < 0.75f * lit.g && umbra[1] < 0.75f * lit.g && umbra[2] < 0.75f * lit.g
					&& std::abs(umbra[1] - umbra[0]) <= 0.08f && std::abs(umbra[2] - umbra[0]) <= 0.08f,
				std::format("PCSS keeps the shadow of a floating 0.1 m cube: umbra {:.3f} at 1.5 degrees and {:.3f} at 8, PCF {:.3f}, lit floor {:.3f} (each under 0.75 of lit, within 0.08 of PCF)",
					umbra[1], umbra[2], umbra[0], lit.g));
		}

		Check(!images[SpotPcf].empty() && images[SpotPcf] == images[SpotPcssNoRadius],
			"PCSS with a spot light SourceRadius of 0 draws the PCF picture to the byte");
		Check(!images[PointPcf].empty() && images[PointPcf] == images[PointPcssNoRadius],
			"PCSS with a point light SourceRadius of 0 draws the PCF picture to the byte");

		{
			const EdgeProfile pcfTip = ProfileEdge(images[SpotPcf], spotViewProjection, k_SpotTipEdge, 0.35f);
			const EdgeProfile contact = ProfileEdge(images[SpotPcss], spotViewProjection, k_SpotContactEdge, 0.3f);
			const EdgeProfile tip = ProfileEdge(images[SpotPcss], spotViewProjection, k_SpotTipEdge, 0.35f);
			Check(contact.Hi - contact.Lo > 0.1f && tip.Hi - tip.Lo > 0.1f && contact.Between + 2 <= tip.Between && tip.Between >= pcfTip.Between + 2,
				std::format("spot PCSS contact hardening: the penumbra is {} pixels where the box's shadow meets its base and {} at its far end (PCF {} there)",
					contact.Between, tip.Between, pcfTip.Between));
		}

		{
			const auto floorAt = [&](float x, float z)
			{
				return PixelAt(images[PointSeam], k_CheckWidth, ToPixel(pointViewProjection, { x, 0.0f, z }, k_CheckWidth, k_CheckHeight)).g;
			};
			float darkening = 0.0f;
			for (const float z : { 0.3f, 0.5f, 0.7f })
				darkening += (floorAt(k_SeamLit, z) - floorAt(k_SeamNear, z)) / 3.0f;
			const float shadowed = floorAt(2.4f, 0.5f);
			const float lit = floorAt(k_SeamLit, 0.5f);
			Check(shadowed < 0.75f * lit && darkening >= k_SeamDarkening,
				std::format("PCSS point penumbra reaches across the -y/+x cube-face boundary: the floor 5 cm short of it is {:.3f} darker than 20 cm further out, at least {:.3f} (shadowed {:.3f}, lit {:.3f})",
					darkening, k_SeamDarkening, shadowed, lit));

			float across = 0.0f, left = 0.0f, right = 0.0f;
			for (const float z : { 0.3f, 0.5f, 0.7f })
			{
				across += std::abs(floorAt(1.98f, z) - floorAt(2.02f, z)) / 3.0f;
				left += std::abs(floorAt(1.94f, z) - floorAt(1.98f, z)) / 3.0f;
				right += std::abs(floorAt(2.02f, z) - floorAt(2.06f, z)) / 3.0f;
			}
			Check(across <= (std::max)(left, right) + 4.0f / 255.0f,
				std::format("PCSS point penumbra is continuous across the -y/+x cube-face boundary: the change over the 4 cm around it is {:.3f}, at most the 4 cm either side ({:.3f}, {:.3f}) plus 4/255",
					across, left, right));
		}

		const auto checkCube = [&](const char* name, float radius, FilterImage pcf, FilterImage pcss, const glm::mat4& viewProjection, const glm::vec3& shadow)
		{
			const auto umbra = [&](FilterImage image)
			{
				const glm::ivec2 center = ToPixel(viewProjection, shadow, k_CheckWidth, k_CheckHeight);
				float darkest = 1.0f;
				for (int dy = -1; dy <= 1; ++dy)
					for (int dx = -1; dx <= 1; ++dx)
						darkest = (std::min)(darkest, PixelAt(images[image], k_CheckWidth, center + glm::ivec2(dx, dy)).g);
				return darkest;
			};
			const float lit = PixelAt(images[pcf], k_CheckWidth, ToPixel(viewProjection, shadow + glm::vec3(0.0f, 0.0f, 0.7f), k_CheckWidth, k_CheckHeight)).g;
			const float umbraPcf = umbra(pcf);
			const float umbraPcss = umbra(pcss);
			const EdgeProfile pcfEdge = ProfileEdge(images[pcf], viewProjection, shadow, 0.25f);
			const EdgeProfile pcssEdge = ProfileEdge(images[pcss], viewProjection, shadow, 0.25f);
			Check(umbraPcss < 0.75f * lit && std::abs(umbraPcss - umbraPcf) <= 0.08f && pcssEdge.Between >= pcfEdge.Between,
				std::format("PCSS keeps the shadow of a floating 0.1 m cube under a {} light (Low quality, radius {}): umbra {:.3f}, PCF {:.3f}, lit {:.3f}; {} edge pixels between lit and shadowed, PCF {}",
					name, radius, umbraPcss, umbraPcf, lit, pcssEdge.Between, pcfEdge.Between));
		};
		checkCube("spot", k_SpotCubeRadius, SpotCubePcf, SpotCubePcss, spotViewProjection, k_SpotCubeShadow);
		checkCube("point", k_PointCubeRadius, PointCubePcf, PointCubePcss, pointViewProjection, k_PointCubeShadow);

		const glm::ivec2 block = ToPixel(acneViewProjection, k_AcneBlockShadow, k_CheckWidth, k_CheckHeight);
		const std::vector<uint8_t>& acneOff = m_AcnePair.OffPixels;
		if (acneOff.size() == images[AcnePcss].size() && !acneOff.empty())
		{
			int samples = 0, darker = 0;
			for (int z = -3; z <= 3; ++z)
			{
				for (int x = -3; x <= 3; ++x)
				{
					const glm::ivec2 pixel = ToPixel(acneViewProjection, { static_cast<float>(x), 0.0f, static_cast<float>(z) }, k_CheckWidth, k_CheckHeight);
					++samples;
					darker += PixelAt(images[AcnePcss], k_CheckWidth, pixel).g < PixelAt(acneOff, k_CheckWidth, pixel).g - 2.0f / 255.0f ? 1 : 0;
				}
			}
			const glm::vec4 blockOn = PixelAt(images[AcnePcss], k_CheckWidth, block);
			const glm::vec4 blockOff = PixelAt(acneOff, k_CheckWidth, block);
			Check(darker == 0 && blockOn.g < 0.75f * blockOff.g,
				std::format("PCSS on the plane the sun grazes at 80 degrees doesn't shadow it ({} of {} points darker) and the block's shadow still darkens ({:.3f} against {:.3f})",
					darker, samples, blockOn.g, blockOff.g));
		}
		else
		{
			Check(false, "the grazed plane's cache-off picture is available for the PCSS check");
		}

		{
			// Floor points past the block's roof edge that the 8 degree sun still lights 8 to 30 percent; PCF has them in
			// the umbra, so its value there is the umbra's.
			const glm::mat4 ledgeViewProjection = LedgeCamera(aspect).GetViewProjectionMatrix();
			const glm::vec3 towardSun = -k_LedgeSunDirection;
			const float halfAngle = glm::radians(0.5f * k_FilterAngle);
			int points = 0, black = 0;
			float umbra = 1.0f, lit = 0.0f;
			for (int zi = -3; zi <= 3; ++zi)
			{
				for (int xi = 0; xi <= 30; ++xi)
				{
					const glm::vec3 point{ -0.8f + 0.02f * static_cast<float>(xi), 0.0f, 0.1f * static_cast<float>(zi) };
					const float sun = SunPastEdge({ 0.0f, k_LedgeHeight, 0.0f }, { 0.0f, 0.0f, 1.0f }, point, towardSun, halfAngle);
					const glm::ivec2 pixel = ToPixel(ledgeViewProjection, point, k_CheckWidth, k_CheckHeight);
					const float pcf = PixelAt(images[LedgePcf], k_CheckWidth, pixel).g;
					lit = (std::max)(lit, pcf);
					if (sun < 0.08f || sun > 0.3f)
						continue;
					umbra = (std::min)(umbra, pcf);
					++points;
					black += PixelAt(images[LedgePcss], k_CheckWidth, pixel).g <= pcf + 1.0f / 255.0f ? 1 : 0;
				}
			}
			Check(points >= 20 && black == 0 && umbra < 0.5f * lit,
				std::format("PCSS keeps the faint tail of a wide penumbra (Low quality): of {} floor points an 8 degree sun still lights 8 to 30 percent past a 5.3 m block's roof edge, {} read as dark as PCF's umbra ({:.3f}; lit {:.3f})",
					points, black, umbra, lit));
		}

		{
			// Floor points in the rail's umbra (none of the sun past its top edge) that the block alone would leave 40 to
			// 90 percent lit: the search finds the block's far roof as well as the rail, and their average opens a filter
			// wide enough to reach the lit floor past the rail's 0.4 m shadow. PCF has the points in the rail's umbra.
			const glm::mat4 railViewProjection = RailCamera(aspect).GetViewProjectionMatrix();
			const glm::vec3 towardSun = -k_LedgeSunDirection;
			const float halfAngle = glm::radians(0.5f * k_FilterAngle);
			const glm::vec3 railEdge{ 0.0f, k_RailMax.y, k_RailMax.z };
			int points = 0, brighter = 0;
			float most = 0.0f, umbra = 1.0f, lit = 0.0f;
			for (int zi = 0; zi < 6; ++zi)
			{
				for (int xi = 0; xi < 8; ++xi)
				{
					const glm::vec3 point{ -1.15f + 0.05f * static_cast<float>(xi), 0.0f, k_RailMax.z + 0.04f + 0.04f * static_cast<float>(zi) };
					const glm::ivec2 pixel = ToPixel(railViewProjection, point, k_CheckWidth, k_CheckHeight);
					const float pcf = PixelAt(images[RailPcf], k_CheckWidth, pixel).g;
					const float blockSun = SunPastEdge({ 0.0f, k_LedgeHeight, 0.0f }, { 0.0f, 0.0f, 1.0f }, point, towardSun, halfAngle);
					if (SunPastEdge(railEdge, { 1.0f, 0.0f, 0.0f }, point, towardSun, halfAngle) > 0.001f || blockSun < 0.4f || blockSun > 0.9f)
						continue;
					++points;
					umbra = (std::min)(umbra, pcf);
					const float over = PixelAt(images[RailPcss], k_CheckWidth, pixel).g - pcf;
					most = (std::max)(most, over);
					brighter += over > 2.0f / 255.0f ? 1 : 0;
				}
			}
			for (int xi = 0; xi < 8; ++xi)
				lit = (std::max)(lit, PixelAt(images[RailPcf], k_CheckWidth, ToPixel(railViewProjection, { -1.6f + 0.05f * static_cast<float>(xi), 0.0f, -2.2f }, k_CheckWidth, k_CheckHeight)).g);
			Check(points >= 20 && brighter == 0 && umbra < 0.5f * lit,
				std::format("PCSS lets no light past a low caster's short shadow into a far caster's wide penumbra: of {} floor points in a 0.4 m rail's umbra that a 5.3 m block alone would leave 40 to 90 percent lit, {} brighter than PCF (most {:+.3f}; PCF {:.3f}, lit {:.3f})",
					points, brighter, most, umbra, lit));
		}

		{
			// The east wall's inside 5 to 45 cm under the ceiling, and 10 to 40 cm out from the south wall.
			const glm::mat4 cornerViewProjection = CornerCamera(aspect).GetViewProjectionMatrix();
			std::vector<glm::vec3> points;
			for (int z = 1; z <= 5; ++z)
				for (int row = 0; row < 5; ++row)
					points.push_back({ 0.0f, k_CornerHeight - 0.05f - 0.1f * static_cast<float>(row), static_cast<float>(z) });
			for (int y = 1; y <= 4; ++y)
				for (int column = 1; column <= 4; ++column)
					points.push_back({ 0.0f, static_cast<float>(y), 0.1f * static_cast<float>(column) });
			int brighter = 0;
			float shade = 1.0f;
			for (const glm::vec3& point : points)
			{
				const glm::ivec2 pixel = ToPixel(cornerViewProjection, point, k_CheckWidth, k_CheckHeight);
				const float pcf = PixelAt(images[CornerPcf], k_CheckWidth, pixel).g;
				brighter += PixelAt(images[CornerPcss], k_CheckWidth, pixel).g > pcf + 2.0f / 255.0f ? 1 : 0;
				shade = (std::min)(shade, PixelAt(images[CornerOff], k_CheckWidth, pixel).g - pcf);
			}
			Check(brighter == 0 && shade > 0.1f,
				std::format("PCSS lets no light into the corner where the 0.3 m ceiling and south wall meet a wall the sun grazes (Dustlight at 15:00): {} of {} points brighter than PCF, which is at least {:.3f} darker than unshadowed there",
					brighter, points.size(), shade));
		}

		size_t differing = 0;
		if (images[EcsPcss].size() == images[EcsPcssNoAngle].size())
		{
			for (size_t i = 0; i < images[EcsPcss].size(); ++i)
				differing += images[EcsPcss][i] != images[EcsPcssNoAngle][i] ? 1 : 0;
		}
		Check(!images[EcsPcf].empty() && images[EcsPcf] == images[EcsPcssNoAngle] && differing > 0,
			std::format("a DirectionalLightComponent's SourceAngle reaches the renderer: 8 degrees under PCSS changes the picture ({} bytes), 0 matches PCF to the byte", differing));
	}

	void ShadowTest::UpdateFilterProbeChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		constexpr ShadowFilter filters[3] = { ShadowFilter::PCF, ShadowFilter::PCSS, ShadowFilter::Hard };

		if (m_FilterProbeLeft == k_FilterProbeFrames)
		{
			Renderer3DShadowSettings settings = renderer.GetShadowSettings();
			settings.Filter = filters[m_FilterProbePhase];
			settings.DebugPenumbra = false;
			renderer.SetShadowSettings(settings);
			m_SunSourceAngle = k_FilterAngle;
		}
		DrawInto(m_ProbeTargets[0], Mode::Sun, true, CameraFor(Mode::Sun, aspect), true);
		if (--m_FilterProbeLeft > 0)
			return;

		std::vector<float>& answers = m_FilterProbeAnswers[m_FilterProbePhase];
		answers.push_back(renderer.GetShadowProbeResult(k_SunBehindKey).value_or(-1.0f));
		answers.push_back(renderer.GetShadowProbeResult(k_SunOpenKey).value_or(-1.0f));
		for (int i = 0; i < k_SweepProbes; ++i)
			answers.push_back(renderer.GetShadowProbeResult(k_SweepKey + i).value_or(-1.0f));

		if (m_FilterProbePhase < 2)
		{
			++m_FilterProbePhase;
			m_FilterProbeLeft = k_FilterProbeFrames;
			return;
		}

		renderer.SetShadowSettings(m_FilterProbeSaved);
		m_SunSourceAngle = m_FilterProbeSavedAngle;
		m_LayerChecksPending = true;

		const std::vector<float>& pcf = m_FilterProbeAnswers[0];
		int inBetween = 0;
		for (size_t i = 2; i < pcf.size(); ++i)
			inBetween += pcf[i] > 0.05f && pcf[i] < 0.95f ? 1 : 0;
		for (int phase = 1; phase < 3; ++phase)
		{
			const std::vector<float>& other = m_FilterProbeAnswers[phase];
			float largest = 0.0f;
			for (size_t i = 0; i < pcf.size(); ++i)
				largest = (std::max)(largest, std::abs(other[i] - pcf[i]));
			Check(inBetween > 0 && pcf[0] >= 0.0f && pcf[0] < 0.05f && pcf[1] == 1.0f && largest <= 1e-4f,
				std::format("the sun probes read the same under {} as under PCF: behind the box {:.3f}, in the open {:.3f}, the {} edge values {} within {:.5f}",
					phase == 1 ? "PCSS at 8 degrees" : "Hard", other[0], other[1], pcf.size() - 2, inBetween > 0 ? "PCF" : "(no PCF in-between)", largest));
		}
	}

	void ShadowTest::RunLayerChecks()
	{
		using Access = Internal::Renderer3DAccess;
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const Renderer3DShadowSettings original = renderer.GetShadowSettings();
		const float originalAngle = m_SunSourceAngle;

		std::array<Framebuffer*, LayerImageCount> targets{};
		for (Framebuffer*& target : targets)
		{
			m_CacheTargets.push_back(MakeTarget("ShadowTest layer"));
			target = m_CacheTargets.back();
		}

		auto configure = [&renderer, &original](ShadowFilter filter, ShadowSoftQuality quality, uint32_t cascadeResolution)
		{
			Renderer3DShadowSettings settings = original;
			settings.Filter = filter;
			settings.SoftQuality = quality;
			settings.MaxPenumbraRadius = 0.5f;
			settings.DebugPenumbra = false;
			settings.SecondDepthLayer = true;
			settings.CascadeResolution = cascadeResolution;
			renderer.SetShadowSettings(settings);
		};
		const PerspectiveCamera hiddenCamera = HiddenCamera(aspect);
		auto drawHidden = [&](LayerImage image, int variant, bool layer)
		{
			m_Variant.Hidden = variant;
			Access::SetShadowLayerEnabled(renderer, layer);
			DrawInto(targets[image], Mode::Sun, true, hiddenCamera);
			return renderer.GetStatistics();
		};

		m_SunSourceAngle = k_FilterAngle;
		configure(ShadowFilter::PCF, ShadowSoftQuality::High, original.CascadeResolution);
		const Renderer3D::Statistics pcfStats = drawHidden(HiddenPcf, 1, true);
		configure(ShadowFilter::PCSS, ShadowSoftQuality::High, original.CascadeResolution);
		const Renderer3D::Statistics offStats = drawHidden(HiddenOff, 1, false);
		const Renderer3D::Statistics onStats = drawHidden(HiddenOn, 1, true);
		const Renderer3D::Statistics againStats = drawHidden(HiddenAgain, 1, true);
		m_Variant.HiddenShift = 0.3f;
		const Renderer3D::Statistics movedStats = drawHidden(HiddenMoved, 1, true);
		m_Variant.HiddenShift = 0.0f;
		drawHidden(HiddenMirrored, 2, true);
		const Renderer3D::Statistics instancedStats = drawHidden(HiddenInstanced, 3, true);
		Access::SetShadowCacheEnabled(renderer, false);
		drawHidden(HiddenCacheOff, 1, true);
		Access::SetShadowCacheEnabled(renderer, true);
		drawHidden(ReceiverOff, 4, false);
		drawHidden(ReceiverOn, 4, true);
		Access::SetShadowCacheEnabled(renderer, false);
		drawHidden(ReceiverCacheOff, 4, true);
		Access::SetShadowCacheEnabled(renderer, true);
		m_Variant.Hidden = 0;

		auto drawPair = [&](LayerImage off, LayerImage on, const PerspectiveCamera& camera)
		{
			Access::SetShadowLayerEnabled(renderer, false);
			DrawInto(targets[off], Mode::Sun, true, camera);
			Access::SetShadowLayerEnabled(renderer, true);
			DrawInto(targets[on], Mode::Sun, true, camera);
		};
		m_Variant.Ledge = true;
		configure(ShadowFilter::PCSS, ShadowSoftQuality::Low, original.CascadeResolution);
		drawPair(PairLedgeOff, PairLedgeOn, LedgeCamera(aspect));
		configure(ShadowFilter::PCSS, ShadowSoftQuality::High, original.CascadeResolution);
		drawPair(PairRailOff, PairRailOn, RailCamera(aspect));
		m_Variant.Ledge = false;
		m_Variant.Corner = true;
		m_SunSourceAngle = 1.5f;
		configure(ShadowFilter::PCSS, original.SoftQuality, k_CornerCascadeResolution);
		drawPair(PairCornerOff, PairCornerOn, CornerCamera(aspect));
		m_Variant.Corner = false;

		renderer.SetShadowSettings(original);
		m_SunSourceAngle = originalAngle;

		const uint32_t cascades = onStats.ShadowCascades;
		Check(pcfStats.ShadowLayerViewsDrawn == 0 && offStats.ShadowLayerViewsDrawn == 0 && cascades > 0 && onStats.ShadowLayerViewsDrawn == cascades,
			std::format("the second depth layer draws only under PCSS: PCF {} views, PCSS with the layer off {}, on {} of {} cascades",
				pcfStats.ShadowLayerViewsDrawn, offStats.ShadowLayerViewsDrawn, onStats.ShadowLayerViewsDrawn, cascades));
		Check(againStats.ShadowLayerViewsDrawn == 0 && movedStats.ShadowLayerViewsDrawn > 0 && movedStats.ShadowLayerViewsDrawn == movedStats.ShadowViewsDrawn,
			std::format("the second layer follows the cache: an unchanged scene redraws {} of its views, moving the hidden rail {} (with {} of the first layer's)",
				againStats.ShadowLayerViewsDrawn, movedStats.ShadowLayerViewsDrawn, movedStats.ShadowViewsDrawn));
		Check(instancedStats.InstancedShadowDraws > 0, std::format("the rail in pieces draws instanced ({} instanced shadow draws)", instancedStats.InstancedShadowDraws));

		struct Reads
		{
			std::array<std::vector<uint8_t>, LayerImageCount> Images;
			int Pending = static_cast<int>(LayerImageCount);
		};
		const auto reads = std::make_shared<Reads>();
		const std::weak_ptr<int> alive = m_Alive;
		for (size_t i = 0; i < targets.size(); ++i)
		{
			targets[i]->GetAttachment(0)->ReadPixels([this, alive, reads, i, aspect](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				reads->Images[i] = pixels.Data;
				if (--reads->Pending > 0)
					return;

				const auto& images = reads->Images;
				const glm::mat4 viewProjection = HiddenCamera(aspect).GetViewProjectionMatrix();
				const glm::vec3 towardSun = -k_LedgeSunDirection;
				const float halfAngle = glm::radians(0.5f * k_FilterAngle);
				const glm::vec3 railEdge{ 0.0f, k_HiddenRailMax.y, k_HiddenRailMax.z };
				const glm::vec3 slabEdge{ 0.0f, k_HiddenSlabMax.y, k_HiddenSlabMax.z };
				// Floor points in the rail's umbra that the slab alone would leave 8 to 60 percent lit.
				std::vector<glm::ivec2> umbraPixels;
				for (int zi = 0; zi < 24; ++zi)
				{
					for (int xi = 0; xi <= 20; ++xi)
					{
						const glm::vec3 point{ -1.0f + 0.1f * static_cast<float>(xi), 0.0f, 1.15f + 0.02f * static_cast<float>(zi) };
						const float slabSun = SunPastEdge(slabEdge, { 1.0f, 0.0f, 0.0f }, point, towardSun, halfAngle);
						if (SunPastEdge(railEdge, { 1.0f, 0.0f, 0.0f }, point, towardSun, halfAngle) > 0.001f || slabSun < 0.08f || slabSun > 0.6f)
							continue;
						umbraPixels.push_back(ToPixel(viewProjection, point, k_CheckWidth, k_CheckHeight));
					}
				}
				const float lit = PixelAt(images[HiddenPcf], k_CheckWidth, ToPixel(viewProjection, { 0.0f, 0.0f, 3.0f }, k_CheckWidth, k_CheckHeight)).g;
				float umbra = 0.0f;
				for (const glm::ivec2& pixel : umbraPixels)
					umbra = (std::max)(umbra, PixelAt(images[HiddenPcf], k_CheckWidth, pixel).g);
				auto brighter = [&](LayerImage image, float margin, float& most)
				{
					int count = 0;
					most = -1.0f;
					for (const glm::ivec2& pixel : umbraPixels)
					{
						const float over = PixelAt(images[image], k_CheckWidth, pixel).g - PixelAt(images[HiddenPcf], k_CheckWidth, pixel).g;
						most = (std::max)(most, over);
						count += over > margin ? 1 : 0;
					}
					return count;
				};
				const size_t points = umbraPixels.size();
				float most = 0.0f;
				const int leaking = brighter(HiddenOff, 8.0f / 255.0f, most);
				Check(points >= 20 && umbra < 0.5f * lit && static_cast<size_t>(leaking) * 4 >= points,
					std::format("the hidden-rail scene reproduces the single layer's leak: of {} floor points in a 1 m rail's umbra under a slab 7 m up the 8 degree sun, {} read at least 8/255 brighter than PCF without the second layer (most {:+.3f}; PCF at most {:.3f}, lit {:.3f})",
						points, leaking, most, umbra, lit));
				for (const auto& [image, name] : { std::pair{ HiddenOn, "as it is" }, std::pair{ HiddenMirrored, "mirrored (negative x scale)" }, std::pair{ HiddenInstanced, "in 8 instanced pieces" } })
				{
					const int over = brighter(image, 1.0f / 255.0f, most);
					Check(points >= 20 && over == 0,
						std::format("with the second layer no light leaks past the hidden rail ({}): {} of {} points brighter than PCF (most {:+.3f})", name, over, points, most));
				}

				const EdgeProfile edge = ProfileEdge(images[HiddenOn], viewProjection, { 0.0f, 0.0f, 1.5466f }, 0.12f);
				Check(edge.Between >= 2 && edge.Hi - edge.Lo > 0.05f,
					std::format("the hidden rail's shadow edge inside the slab's penumbra is soft: {} in-between pixels from {:.3f} to {:.3f}", edge.Between, edge.Lo, edge.Hi));
				Check(!images[HiddenOn].empty() && images[HiddenOn] == images[HiddenCacheOff] && images[HiddenAgain] == images[HiddenCacheOff],
					"the second layer draws the same picture redrawn, kept by the cache and with the cache off, to the byte");
				{
					int lighter = 0;
					const size_t size = (std::min)(images[ReceiverOn].size(), images[ReceiverOff].size());
					for (size_t b = 1; b < size; b += 4)
						lighter += images[ReceiverOn][b] > images[ReceiverOff][b] + 1 ? 1 : 0;
					Check(size > 0 && lighter == 0,
						std::format("with a floor that casts no shadow (ShadowCasting::Off) the second layer never lightens the hidden-rail scene: {} pixels lighter", lighter));
					const int offLeaking = brighter(ReceiverOff, 8.0f / 255.0f, most);
					const int onOver = brighter(ReceiverOn, 1.0f / 255.0f, most);
					int apart = 0;
					for (const glm::ivec2& pixel : umbraPixels)
						apart += std::abs(PixelAt(images[ReceiverOn], k_CheckWidth, pixel).g - PixelAt(images[HiddenOn], k_CheckWidth, pixel).g) > 2.0f / 255.0f ? 1 : 0;
					Check(points >= 20 && static_cast<size_t>(offLeaking) * 4 >= points && onOver == 0 && apart == 0 && images[ReceiverOn] == images[ReceiverCacheOff],
						std::format("a floor that casts no shadow still bounds the second layer: of {} points in the rail's umbra {} leak without the layer, {} are brighter than PCF with it (most {:+.3f}), {} differ from the casting floor's by more than 2/255; cache on and off {}",
							points, offLeaking, onOver, most, apart, images[ReceiverOn] == images[ReceiverCacheOff] ? "match to the byte" : "differ"));
				}
				Check(!images[PairCornerOn].empty() && images[PairCornerOn] == images[PairCornerOff],
					"the second layer leaves the room corner to the byte: the wall's top under the ceiling is about as high as the ceiling, so it adds no penumbra of its own");
				// The rail's east end (x > -0.7) is under the block's roof in the light's view, so the layer may darken the floor
				// behind it there, but never lighten anything.
				for (const auto& [off, on, name] : { std::tuple{ PairLedgeOff, PairLedgeOn, "ledge" }, std::tuple{ PairRailOff, PairRailOn, "rail" } })
				{
					int lighter = 0, darker = 0;
					const size_t size = (std::min)(images[on].size(), images[off].size());
					for (size_t b = 1; b < size; b += 4)
					{
						lighter += images[on][b] > images[off][b] + 1 ? 1 : 0;
						darker += images[on][b] + 1 < images[off][b] ? 1 : 0;
					}
					Check(size > 0 && lighter == 0,
						std::format("the second layer only darkens the {} scene, where the rail's end hides under the block: {} pixels lighter, {} darker", name, lighter, darker));
				}
			});
		}
	}

	void ShadowTest::UpdateIntervalChecks()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		const float aspect = static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight);
		const int step = m_IntervalStep;
		const IntervalStep plan = StepAt(step);

		Renderer3DShadowSettings settings = renderer.GetShadowSettings();
		settings.CascadeUpdateInterval = plan.Interval;
		renderer.SetShadowSettings(settings);
		m_Variant.SphereShift = plan.SphereShift;

		PerspectiveCamera camera = CameraFor(Mode::Sun, aspect);
		camera.SetPosition(camera.GetPosition() + glm::vec3(plan.CameraShift, 0.0f, 0.0f));
		camera.SetTarget(glm::vec3(2.0f + plan.CameraShift, 0.0f, 3.0f));

		const bool picture = step == k_IntervalPicture || step == k_IntervalPicture + 3;
		const bool lastPan = step == k_IntervalSteps - 1;
		Framebuffer* target = picture ? m_IntervalTargets[step == k_IntervalPicture ? 0 : 1] : lastPan ? m_IntervalTargets[3] : m_IntervalTargets[2];
		DrawInto(target, Mode::Sun, true, camera);
		const Renderer3D::Statistics stats = renderer.GetStatistics();
		m_IntervalDrawn[step] = stats.ShadowViewsDrawn;
		for (size_t i = 0; i < 4; ++i)
			m_IntervalEnds[step][i] = stats.ShadowCascadeEnds[i];

		if (lastPan)
		{
			using Access = Internal::Renderer3DAccess;
			Access::SetShadowCacheEnabled(renderer, false);
			DrawInto(m_IntervalTargets[4], Mode::Sun, true, camera);
			Access::SetShadowCacheEnabled(renderer, true);
			const std::weak_ptr<int> panAlive = m_Alive;
			for (int slot = 0; slot < 2; ++slot)
			{
				m_IntervalTargets[3 + slot]->GetAttachment(0)->ReadPixels([this, panAlive, slot](const TexturePixels& pixels)
				{
					if (panAlive.expired())
						return;
					m_IntervalPixels[2 + slot] = pixels.Data;
					if (++m_IntervalPanRead < 2)
						return;

					const std::vector<uint8_t>& on = m_IntervalPixels[2];
					const std::vector<uint8_t>& off = m_IntervalPixels[3];
					size_t differing = on.size() == off.size() ? 0 : (std::max)(on.size(), off.size());
					for (size_t i = 0; i < (std::min)(on.size(), off.size()); ++i)
						differing += on[i] != off[i] ? 1 : 0;
					const double share = on.empty() ? 1.0 : static_cast<double>(differing) / static_cast<double>(on.size());
					Check(!on.empty() && share <= k_IntervalPanTolerance,
						std::format("a panning camera at an interval of 4 draws the picture a cache-off frame draws, within {:.0f}% of the bytes ({} of {} differ, {:.3f}%)",
							100.0 * k_IntervalPanTolerance, differing, on.size(), 100.0 * share));
				});
			}
		}

		const std::weak_ptr<int> alive = m_Alive;
		if (picture)
		{
			const int slot = step == k_IntervalPicture ? 0 : 1;
			target->GetAttachment(0)->ReadPixels([this, alive, slot](const TexturePixels& pixels)
			{
				if (alive.expired())
					return;
				m_IntervalPixels[slot] = pixels.Data;
				if (++m_IntervalRead < 2)
					return;

				const std::vector<uint8_t>& a = m_IntervalPixels[0];
				const std::vector<uint8_t>& b = m_IntervalPixels[1];
				size_t differing = a.size() == b.size() ? 0 : (std::max)(a.size(), b.size());
				for (size_t i = 0; i < (std::min)(a.size(), b.size()); ++i)
					differing += a[i] != b[i] ? 1 : 0;
				Check(!a.empty() && differing == 0,
					std::format("a scene that has stopped moving draws the same picture four frames apart at an interval of 4 ({} bytes differ)", differing));

				const PerspectiveCamera still = CameraFor(Mode::Sun, static_cast<float>(k_CheckWidth) / static_cast<float>(k_CheckHeight));
				const glm::mat4 viewProjection = still.GetViewProjectionMatrix();
				const glm::ivec2 behindBox = ToPixel(viewProjection, ShadowOnFloor({ 0.0f, 0.0f, 0.0f }, 0.8f * k_BoxSize.y, k_SunDirection), k_CheckWidth, k_CheckHeight);
				const glm::ivec2 behindFarPillar = ToPixel(viewProjection, ShadowOnFloor({ k_FarPillar.x, 0.0f, k_FarPillar.z }, 0.8f * k_PillarSize.y, k_SunDirection), k_CheckWidth, k_CheckHeight);
				const glm::vec4 boxOn = PixelAt(b, k_CheckWidth, behindBox);
				const glm::vec4 boxOff = PixelAt(m_SunPair.OffPixels, k_CheckWidth, behindBox);
				const glm::vec4 farOn = PixelAt(b, k_CheckWidth, behindFarPillar);
				const glm::vec4 farOff = PixelAt(m_SunPair.OffPixels, k_CheckWidth, behindFarPillar);
				Check(boxOn.g < 0.75f * boxOff.g && farOn.g < 0.75f * farOff.g,
					std::format("the floor behind the box and behind the far pillar is still dark at an interval of 4 ({:.3f} against {:.3f}, {:.3f} against {:.3f})", boxOn.g, boxOff.g, farOn.g, farOff.g));
			});
		}

		if (step < k_IntervalSteps - 1)
		{
			++m_IntervalStep;
			return;
		}

		const uint32_t cascades = stats.ShadowCascades;
		const uint32_t perFrame = m_IntervalDrawn[1];
		Check(cascades > 1 && perFrame > 1 && m_IntervalDrawn[2] == perFrame,
			std::format("at an interval of 1 a moving caster redraws the {} cascades it reaches each frame ({}, {})", perFrame, m_IntervalDrawn[1], m_IntervalDrawn[2]));

		uint32_t total = 0;
		bool inRange = true;
		for (int i = 4; i <= 11; ++i)
		{
			total += m_IntervalDrawn[i];
			inRange = inRange && m_IntervalDrawn[i] <= 2;
		}
		Check(inRange && total > 0 && total < 8 * perFrame, std::format("at 4 it redraws the first cascade and at most one other each frame: {} views in eight frames against {}", total, 8 * perFrame));
		Check(m_IntervalEnds[2] == m_IntervalEnds[11], "the cascade ends are the same at an interval of 1 and 4");

		uint32_t still = 0;
		for (int i = k_IntervalPicture; i <= k_IntervalPicture + 3; ++i)
			still += m_IntervalDrawn[i];
		Check(still == 0, std::format("a scene that has stopped moving redraws nothing ({} views in four frames)", still));
		Check(m_IntervalDrawn[k_IntervalTeleport] == cascades,
			std::format("moving the camera 40 m redraws every cascade ({} of {})", m_IntervalDrawn[k_IntervalTeleport], cascades));

		uint32_t panMost = 0;
		uint32_t panTotal = 0;
		for (int i = k_IntervalPanFirst; i < k_IntervalSteps; ++i)
		{
			panMost = (std::max)(panMost, m_IntervalDrawn[i]);
			panTotal += m_IntervalDrawn[i];
		}
		const uint32_t panFrames = static_cast<uint32_t>(k_IntervalSteps - k_IntervalPanFirst);
		Check(panMost <= 2 && panTotal < panFrames * perFrame,
			std::format("a camera panning 3 cm a frame at an interval of 4 redraws at most two cascades a frame ({} at most, {} views in {} frames against {})",
				panMost, panTotal, panFrames, panFrames * perFrame));

		settings.CascadeUpdateInterval = m_DefaultSettings.CascadeUpdateInterval;
		renderer.SetShadowSettings(settings);
		m_Variant.SphereShift = 0.0f;
		m_IntervalStep = -1;
		RunFilterChecks();
	}


	void ShadowTest::Update(float deltaTime)
	{
		m_Time += deltaTime;
		bool intervalFrame = false;

		if (!m_ChecksDone && !Renderer::IsFrameSkipped())
		{
			m_ChecksDone = true;
			RunChecks();
		}
		else if (m_ProbeFramesLeft > 0 && !Renderer::IsFrameSkipped())
		{
			if (m_BudgetSecondFramePending)
				DrawBudgetSecondFrame();
			if (m_FadePixelsPending && !m_FadeHardPixels.empty() && !m_FadeBandPixels.empty())
				CheckFadePixels();
			UpdateProbeChecks();
		}
		else if (m_IntervalStep >= 0 && !Renderer::IsFrameSkipped())
		{
			UpdateIntervalChecks();
			intervalFrame = true;
		}
		else if (m_FilterProbeLeft > 0 && !Renderer::IsFrameSkipped())
		{
			UpdateFilterProbeChecks();
		}
		else if (m_LayerChecksPending && !Renderer::IsFrameSkipped())
		{
			m_LayerChecksPending = false;
			RunLayerChecks();
		}

		if (m_Fox && m_Mode == Mode::Skinned)
		{
			m_FoxAnimator.Update(deltaTime);
			const std::span<const glm::mat4> palette = m_FoxAnimator.GetSkinningPalette();
			if (!palette.empty())
				m_FoxPalette.assign(palette.begin(), palette.end());
		}

		PerspectiveCamera camera = CameraFor(m_Mode, m_AspectRatio);
		if (m_Pan)
		{
			const glm::vec3 drift(0.25f * std::sin(0.2f * m_Time), 0.0f, 0.25f * std::cos(0.2f * m_Time));
			camera.SetPosition(camera.GetPosition() + drift);
		}
		m_Camera = camera;
		if (!intervalFrame)
			DrawInto(nullptr, m_Mode, m_Shadows, m_Camera);
	}

	void ShadowTest::Cleanup()
	{
		m_Alive.reset();
		Application::Get().GetRenderer3D().SetShadowSettings(m_DefaultSettings);
		Internal::Renderer3DAccess::SetShadowCacheEnabled(Application::Get().GetRenderer3D(), true);
		Internal::Renderer3DAccess::SetShadowLayerEnabled(Application::Get().GetRenderer3D(), true);
		m_Variant = {};
		for (Framebuffer* target : m_CacheTargets)
			DestroyAndDelete(target);
		m_CacheTargets.clear();

		for (Material*& material : m_TileMaterials)
		{
			delete material;
			material = nullptr;
		}
		for (CheckPair* pair : { &m_SunPair, &m_AcnePair, &m_FoxPair, &m_FloorPair, &m_SpotPair, &m_PointPair, &m_BudgetPair })
		{
			DestroyAndDelete(pair->On);
			DestroyAndDelete(pair->Off);
			pair->OffPixels.clear();
		}
		DestroyAndDelete(m_EntityTarget);
		for (Framebuffer*& target : m_ProbeTargets)
			DestroyAndDelete(target);
		m_ProbeFramesLeft = 0;
		m_FilterProbeLeft = 0;
		m_LayerChecksPending = false;
		m_EntitySun = {};
		m_EntityBox = {};

		delete m_EntityScene;
		m_EntityScene = nullptr;
		delete m_FoxMaterial;
		m_FoxMaterial = nullptr;
		delete m_GlassMaterial;
		m_GlassMaterial = nullptr;
		m_FoxAnimator = Animator();
		m_FoxPalette.clear();
		delete m_Fox;
		m_Fox = nullptr;
		m_Checks.clear();
	}

	void ShadowTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
	}

	void ShadowTest::ImGuiRender()
	{
		int mode = static_cast<int>(m_Mode);
		ImGui::RadioButton("Sun", &mode, static_cast<int>(Mode::Sun));
		ImGui::SameLine();
		ImGui::RadioButton("Grazing plane", &mode, static_cast<int>(Mode::Acne));
		ImGui::SameLine();
		ImGui::RadioButton("Fox", &mode, static_cast<int>(Mode::Skinned));
		ImGui::RadioButton("Spot", &mode, static_cast<int>(Mode::Spot));
		ImGui::SameLine();
		ImGui::RadioButton("Point", &mode, static_cast<int>(Mode::Point));
		ImGui::SameLine();
		ImGui::RadioButton("Budget", &mode, static_cast<int>(Mode::Budget));
		ImGui::SameLine();
		ImGui::RadioButton("Probes", &mode, static_cast<int>(Mode::Probe));
		m_Mode = static_cast<Mode>(mode);

		ImGui::Checkbox("Lights cast shadows", &m_Shadows);
		ImGui::Checkbox("Pan slowly (shimmer)", &m_Pan);

		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Renderer3DShadowSettings settings = renderer.GetShadowSettings();
		bool changed = false;
		int cascades = static_cast<int>(settings.CascadeCount);
		changed |= ImGui::SliderInt("Cascades", &cascades, 1, static_cast<int>(Renderer3D::k_MaxShadowCascades));
		settings.CascadeCount = static_cast<uint32_t>(cascades);
		changed |= ImGui::SliderFloat("Max distance", &settings.MaxDistance, 5.0f, 150.0f);
		changed |= ImGui::SliderFloat("Split lambda", &settings.SplitLambda, 0.0f, 1.0f);
		changed |= ImGui::SliderFloat("Cascade blend", &settings.CascadeBlend, 0.0f, 0.5f);
		changed |= ImGui::SliderInt("Depth bias", &settings.DepthBias, 0, 64);
		changed |= ImGui::SliderFloat("Slope bias", &settings.SlopeBias, 0.0f, 8.0f);
		changed |= ImGui::SliderFloat("Normal bias (texels)", &settings.NormalBias, 0.0f, 6.0f);
		int localResolution = static_cast<int>(settings.LocalShadowResolution);
		changed |= ImGui::SliderInt("Local light tile", &localResolution, 128, 2048);
		settings.LocalShadowResolution = static_cast<uint32_t>(localResolution);
		changed |= ImGui::Checkbox("Tint by cascade", &settings.DebugCascades);
		int filter = static_cast<int>(settings.Filter);
		if (ImGui::Combo("Filter", &filter, "PCF\0PCSS\0Hard\0"))
		{
			settings.Filter = static_cast<ShadowFilter>(filter);
			changed = true;
		}
		int quality = static_cast<int>(settings.SoftQuality);
		if (ImGui::Combo("Soft quality", &quality, "Low\0Medium\0High\0"))
		{
			settings.SoftQuality = static_cast<ShadowSoftQuality>(quality);
			changed = true;
		}
		changed |= ImGui::SliderFloat("Max penumbra radius", &settings.MaxPenumbraRadius, 0.01f, 4.0f);
		changed |= ImGui::Checkbox("Tint by penumbra", &settings.DebugPenumbra);
		changed |= ImGui::Checkbox("Second depth layer", &settings.SecondDepthLayer);
		ImGui::SliderFloat("Sun angle (degrees)", &m_SunSourceAngle, 0.0f, 20.0f);
		ImGui::SliderFloat("Light radius (m)", &m_LocalSourceRadius, 0.0f, 1.0f);
		if (changed)
			renderer.SetShadowSettings(settings);

		const Renderer3D::Statistics& stats = renderer.GetStatistics();
		ImGui::Text("Tiles %u (%u cascades), casters %u, atlas draws %u", stats.ShadowViews, stats.ShadowCascades, stats.ShadowCasters, stats.ShadowDrawCalls);
		ImGui::Text("Local lights %u shadowed, %u unshadowed", stats.ShadowedLights, stats.UnshadowedLights);

		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
