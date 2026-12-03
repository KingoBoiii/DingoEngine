#include "AntiAliasingTest.h"

#include "DingoEngine/Graphics/FramebufferFormat.h"
#include "DingoEngine/Graphics/SampleCount.h"
#include "DingoEngine/Graphics/SceneTargetKey.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace Dingo
{

	namespace
	{
		constexpr uint32_t k_SceneWidth = 320;
		constexpr uint32_t k_SceneHeight = 240;
		constexpr uint32_t k_SplitSize = 96;
		constexpr uint32_t k_DepthSize = 32;
		constexpr uint32_t k_OverlaySize = 64;
		constexpr uint32_t k_RefusalSize = 16;
		constexpr float k_LineLuma = 50.0f;
		constexpr float k_LineThickness = 0.0172f; // one pixel at the line's distance on the scene target's height
		constexpr uint8_t k_StepLow = 128;
		constexpr uint8_t k_StepHigh = 136;
		constexpr const char* k_QualityNames[] = { "Low", "Medium", "High" };
		constexpr FxaaQuality k_Qualities[] = { FxaaQuality::Low, FxaaQuality::Medium, FxaaQuality::High };

		const glm::vec3 k_CameraPosition{ 0.0f, 0.0f, 7.0f };
		const glm::vec3 k_SunDirection{ -0.3f, -1.0f, -0.5f };
		constexpr float k_SunIntensity = 0.7f;
		constexpr float k_AmbientIntensity = 0.3f;

		Transform3DComponent BoxTransform(float extraDegrees)
		{
			Transform3DComponent transform({ -0.8f, 0.0f, 0.0f }, glm::vec3(2.2f));
			transform.SetRotationEuler({ 20.0f, 30.0f + extraDegrees, 25.0f });
			return transform;
		}

		Transform3DComponent SphereTransform()
		{
			return Transform3DComponent({ 2.4f, 0.3f, 0.0f }, glm::vec3(1.6f));
		}

		Framebuffer* MakeTarget(const char* name, uint32_t width, uint32_t height, bool depth)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.SetEnableDepth(depth)
				.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PostProcessSettings AntiAliasingOnly(FxaaQuality quality)
		{
			PostProcessSettings settings;
			settings.AntiAliasing.Mode = AntiAliasingMode::FXAA;
			settings.AntiAliasing.Fxaa = quality;
			return settings;
		}

		PostProcessSettings HdrChain(bool fxaa)
		{
			PostProcessSettings settings;
			settings.Enabled = true;
			settings.Tone.Operator = ToneMapOperator::None;
			if (fxaa)
				settings.AntiAliasing.Mode = AntiAliasingMode::FXAA;
			return settings;
		}

		PostProcessSettings Dithered(PostProcessSettings settings)
		{
			settings.Dither.Enabled = true;
			settings.Dither.Strength = 1.0f;
			return settings;
		}

		PostProcessSettings MsaaOnly(uint32_t samples)
		{
			PostProcessSettings settings;
			settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
			settings.AntiAliasing.MsaaSamples = samples;
			return settings;
		}

		PostProcessSettings MsaaHdr(uint32_t samples, float exposure = 0.0f)
		{
			PostProcessSettings settings = HdrChain(false);
			settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
			settings.AntiAliasing.MsaaSamples = samples;
			settings.Tone.Exposure = exposure;
			return settings;
		}

		constexpr float k_LineExposures[2] = { 3.0f, -2.0f };

		PerspectiveCamera RoomCamera(float aspect)
		{
			PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ 0.5f, 2.0f, 5.0f });
			camera.SetTarget({ 0.0f, 0.8f, -1.0f });
			return camera;
		}

		PerspectiveCamera SceneCamera(float aspect, float distance = 7.0f)
		{
			PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
			camera.SetPosition({ 0.0f, 0.0f, distance });
			camera.SetTarget({ 0.0f, 0.0f, 0.0f });
			return camera;
		}

		struct Comparison
		{
			uint32_t Flat = 0;         // pixels whose 3x3 neighbourhood is one colour in the plain image
			uint32_t FlatChanged = 0;  // of those, the ones the filtered image changed by more than the tolerance
			uint32_t Edge = 0;         // the pixels that aren't flat
			uint32_t EdgeFiltered = 0; // of those, the ones that changed by more than 4/255
			uint32_t AlphaChanged = 0;
			uint32_t FlatNoisy = 0;    // with flatFrom: of the flat pixels, the ones whose filtered colour isn't flatFrom's
			uint32_t OutOfRange = 0;   // pixels with a channel outside the min..max of the plain 3x3 neighbourhood (by the tolerance)
			bool Valid = false;
		};

		// flatFrom, when given, is the image whose 3x3 neighbourhoods decide which pixels are flat.
		Comparison Compare(const std::vector<uint8_t>& plain, const std::vector<uint8_t>& filtered, uint32_t width, int flatTolerance, int rangeTolerance = -1, const std::vector<uint8_t>* flatFrom = nullptr)
		{
			Comparison result;
			if (rangeTolerance < 0)
				rangeTolerance = flatTolerance;
			if (plain.empty() || plain.size() != filtered.size())
				return result;

			result.Valid = true;
			const uint32_t height = static_cast<uint32_t>(plain.size() / (static_cast<size_t>(width) * 4));
			auto at = [&](const std::vector<uint8_t>& data, uint32_t x, uint32_t y, int channel)
			{
				return static_cast<int>(data[(static_cast<size_t>(y) * width + x) * 4 + channel]);
			};

			for (uint32_t y = 1; y + 1 < height; ++y)
			{
				for (uint32_t x = 1; x + 1 < width; ++x)
				{
					bool flat = true;
					for (int dy = -1; dy <= 1 && flat; ++dy)
						for (int dx = -1; dx <= 1 && flat; ++dx)
							for (int c = 0; c < 4; ++c)
								flat = flat && at(flatFrom ? *flatFrom : plain, x + dx, y + dy, c) == at(flatFrom ? *flatFrom : plain, x, y, c);

					for (int c = 0; c < 4; ++c)
					{
						int low = 255;
						int high = 0;
						for (int dy = -1; dy <= 1; ++dy)
						{
							for (int dx = -1; dx <= 1; ++dx)
							{
								low = (std::min)(low, at(plain, x + dx, y + dy, c));
								high = (std::max)(high, at(plain, x + dx, y + dy, c));
							}
						}
						const int value = at(filtered, x, y, c);
						if (value < low - rangeTolerance || value > high + rangeTolerance)
						{
							++result.OutOfRange;
							break;
						}
					}

					int worst = 0;
					for (int c = 0; c < 4; ++c)
						worst = (std::max)(worst, std::abs(at(plain, x, y, c) - at(filtered, x, y, c)));
					result.AlphaChanged += at(plain, x, y, 3) != at(filtered, x, y, 3) ? 1 : 0;

					if (flat)
					{
						++result.Flat;
						result.FlatChanged += worst > flatTolerance ? 1 : 0;
						if (flatFrom)
						{
							for (int c = 0; c < 3; ++c)
							{
								if (at(filtered, x, y, c) != at(*flatFrom, x, y, c))
								{
									++result.FlatNoisy;
									break;
								}
							}
						}
					}
					else
					{
						++result.Edge;
						result.EdgeFiltered += worst > 4 ? 1 : 0;
					}
				}
			}
			return result;
		}

		uint32_t CountDiffering(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int tolerance)
		{
			if (a.empty() || a.size() != b.size())
				return (std::numeric_limits<uint32_t>::max)();
			uint32_t differing = 0;
			for (size_t i = 0; i + 3 < a.size(); i += 4)
			{
				int worst = 0;
				for (int c = 0; c < 4; ++c)
					worst = (std::max)(worst, std::abs(static_cast<int>(a[i + c]) - static_cast<int>(b[i + c])));
				differing += worst > tolerance ? 1 : 0;
			}
			return differing;
		}

		const glm::vec3 k_RoomFloorOpen{ 1.8f, 0.0f, 1.8f };
		const glm::vec3 k_RoomCrease{ 1.5f, 0.0f, -1.8f };

		glm::ivec2 ToPixel(const glm::mat4& viewProjection, const glm::vec3& point, uint32_t width, uint32_t height)
		{
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return { static_cast<int>((ndc.x * 0.5f + 0.5f) * width), static_cast<int>((0.5f - ndc.y * 0.5f) * height) };
		}

		glm::vec4 PixelAt(const std::vector<uint8_t>& data, uint32_t width, uint32_t x, uint32_t y)
		{
			const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
			if (offset + 3 >= data.size())
				return glm::vec4(0.0f);
			return glm::vec4(data[offset], data[offset + 1], data[offset + 2], data[offset + 3]) / 255.0f;
		}
	}

	void AntiAliasingTest::Initialize()
	{
		m_Checks.clear();
		m_ChecksDone = false;
		m_Alive = std::make_shared<int>(0);

		m_Settings = PostProcessSettings();
		m_Settings.AntiAliasing.Mode = AntiAliasingMode::FXAA;
		const ApplicationCommandLineArgs& args = Application::Get().GetCommandLineArgs();
		if (auto mode = args.Get("aa"))
		{
			if (*mode == "off")
				m_Settings.AntiAliasing.Mode = AntiAliasingMode::None;
			for (uint32_t samples = 2; samples <= 8; samples *= 2)
			{
				if (*mode == std::format("msaa{}", samples))
				{
					m_Settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
					m_Settings.AntiAliasing.MsaaSamples = samples;
				}
			}
		}
		if (args.Get("dither"))
		{
			m_Hdr = true;
			m_Settings.Dither.Enabled = true;
		}
		if (auto quality = args.Get("aa-quality"))
		{
			for (int i = 0; i < 3; ++i)
			{
				std::string name = k_QualityNames[i];
				std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (*quality == name)
					m_Settings.AntiAliasing.Fxaa = k_Qualities[i];
			}
		}

		m_Plain = MakeTarget("AntiAliasingTest plain", k_SceneWidth, k_SceneHeight, true);
		for (int i = 0; i < 3; ++i)
			m_Fxaa[i] = MakeTarget(std::format("AntiAliasingTest FXAA {}", k_QualityNames[i]).c_str(), k_SceneWidth, k_SceneHeight, true);
		m_NoneMode = MakeTarget("AntiAliasingTest mode None", k_SceneWidth, k_SceneHeight, true);
		m_HdrPlain = MakeTarget("AntiAliasingTest HDR plain", k_SceneWidth, k_SceneHeight, true);
		m_HdrFxaa = MakeTarget("AntiAliasingTest HDR FXAA", k_SceneWidth, k_SceneHeight, true);
		m_HdrDither = MakeTarget("AntiAliasingTest HDR dither", k_SceneWidth, k_SceneHeight, true);
		m_HdrDitherFxaa = MakeTarget("AntiAliasingTest HDR dither FXAA", k_SceneWidth, k_SceneHeight, true);
		m_FxaaDither = MakeTarget("AntiAliasingTest FXAA with dither set", k_SceneWidth, k_SceneHeight, true);
		m_MsaaDither = MakeTarget("AntiAliasingTest MSAA with dither set", k_SceneWidth, k_SceneHeight, true);
		m_SplitTarget = MakeTarget("AntiAliasingTest split", 2 * k_SplitSize, k_SplitSize, true);
		m_DepthTarget = MakeTarget("AntiAliasingTest caller depth", k_DepthSize, k_DepthSize, true);
		m_EcsPlain = MakeTarget("AntiAliasingTest ECS plain", k_SceneWidth, k_SceneHeight, true);
		m_EcsFxaa = MakeTarget("AntiAliasingTest ECS FXAA", k_SceneWidth, k_SceneHeight, true);
		m_Direct = MakeTarget("AntiAliasingTest direct", k_SceneWidth, k_SceneHeight, true);
		m_Overlay = MakeTarget("AntiAliasingTest overlay", k_OverlaySize, k_OverlaySize, true);
		m_Fractional = MakeTarget("AntiAliasingTest fractional viewport", 2 * k_SplitSize, k_SplitSize, true);
		for (int i = 0; i < 3; ++i)
			m_MsaaAa[i] = MakeTarget(std::format("AntiAliasingTest MSAA {}x", 2 << i).c_str(), k_SceneWidth, k_SceneHeight, true);
		m_MsaaHdr = MakeTarget("AntiAliasingTest HDR MSAA", k_SceneWidth, k_SceneHeight, true);
		m_MsaaSplit = MakeTarget("AntiAliasingTest MSAA split", 2 * k_SplitSize, k_SplitSize, true);
		m_MsaaHdrSplit = MakeTarget("AntiAliasingTest HDR MSAA split", 2 * k_SplitSize, k_SplitSize, true);
		m_MsaaDepthTarget = MakeTarget("AntiAliasingTest MSAA caller depth", k_DepthSize, k_DepthSize, true);
		m_MsaaHdrDepthTarget = MakeTarget("AntiAliasingTest HDR MSAA caller depth", k_DepthSize, k_DepthSize, true);
		m_MsaaOverlay = MakeTarget("AntiAliasingTest MSAA overlay", k_OverlaySize, k_OverlaySize, true);
		m_RoomMsaa = MakeTarget("AntiAliasingTest room MSAA", k_SceneWidth, k_SceneHeight, true);
		m_RoomMsaaOccluded = MakeTarget("AntiAliasingTest room MSAA occluded", k_SceneWidth, k_SceneHeight, true);
		m_Line = MakeTarget("AntiAliasingTest bright line", k_SceneWidth, k_SceneHeight, true);
		for (int i = 0; i < 2; ++i)
			m_LineExposure[i] = MakeTarget(std::format("AntiAliasingTest bright line at {:+.0f} EV", k_LineExposures[i]).c_str(), k_SceneWidth, k_SceneHeight, true);
		m_Refusal = MakeTarget("AntiAliasingTest refusal", k_RefusalSize, k_RefusalSize, false);
		if ((Internal::GetSupportedSampleCounts(TextureFormat::RGBA8_UNORM) & 4u) != 0)
		{
			m_Multisample = Internal::CreateMultisampleFramebuffer(FramebufferParams()
				.SetDebugName("AntiAliasingTest multisample")
				.SetWidth(k_RefusalSize)
				.SetHeight(k_RefusalSize)
				.AddAttachment({ TextureFormat::RGBA8_UNORM }), 4);
		}

		BuildEntityScene();
	}

	void AntiAliasingTest::BuildEntityScene()
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		m_EntityScene = new Scene("Antialiasing Test: entities");
		m_EntityScene->SetClearColor(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));

		m_EntityCamera = m_EntityScene->CreateEntity("Camera");
		m_EntityCamera.AddComponent<Transform3DComponent>(Transform3DComponent(k_CameraPosition));
		CameraComponent& camera = m_EntityCamera.AddComponent<CameraComponent>();
		camera.Type = CameraComponent::ProjectionType::Perspective;
		camera.FOV = 45.0f;
		camera.PerspNear = 0.1f;
		camera.PerspFar = 100.0f;
		PostProcessComponent& post = m_EntityCamera.AddComponent<PostProcessComponent>();
		post.Settings = AntiAliasingOnly(FxaaQuality::Medium);

		Entity sun = m_EntityScene->CreateEntity("Sun");
		DirectionalLightComponent& light = sun.AddComponent<DirectionalLightComponent>();
		light.Direction = k_SunDirection;
		light.Intensity = k_SunIntensity;
		sun.AddComponent<AmbientLightComponent>(AmbientLightComponent(glm::vec3(1.0f), k_AmbientIntensity));

		Entity box = m_EntityScene->CreateEntity("Box");
		box.AddComponent<Transform3DComponent>(BoxTransform(0.0f));
		box.AddComponent<MeshRendererComponent>(MeshRendererComponent(renderer.GetBoxMesh(), { 1.0f, 1.0f, 1.0f, 1.0f }));
		Entity sphere = m_EntityScene->CreateEntity("Sphere");
		sphere.AddComponent<Transform3DComponent>(SphereTransform());
		sphere.AddComponent<MeshRendererComponent>(MeshRendererComponent(renderer.GetSphereMesh(), { 1.0f, 0.6f, 0.2f, 1.0f }));
	}

	void AntiAliasingTest::DrawScene(Renderer3D& renderer) const
	{
		DirectionalLight sun;
		sun.Direction = k_SunDirection;
		sun.Intensity = k_SunIntensity;
		renderer.SubmitLight(sun);
		renderer.SetAmbientLight(glm::vec3(1.0f), k_AmbientIntensity);
		renderer.SubmitMesh(renderer.GetBoxMesh(), BoxTransform(m_Angle).GetTransform(), { 1.0f, 1.0f, 1.0f, 1.0f });
		renderer.SubmitMesh(renderer.GetSphereMesh(), SphereTransform().GetTransform(), { 1.0f, 0.6f, 0.2f, 1.0f });
	}

	void AntiAliasingTest::DrawInto(Framebuffer* target, const PostProcessSettings& settings)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);

		const PerspectiveCamera camera = SceneCamera(static_cast<float>(target->GetWidth()) / static_cast<float>(target->GetHeight()));
		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		DrawScene(renderer);
		renderer.EndScene();
		post.End();

		Renderer::SetRenderTarget(previous);
	}

	void AntiAliasingTest::DrawSplitCase(Framebuffer* target, const PostProcessSettings& settings, const char* prefix)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();

		Renderer::SetRenderTarget(target);
		Renderer::Clear(glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
		const Viewport half{ static_cast<float>(k_SplitSize), 0.0f, static_cast<float>(k_SplitSize), static_cast<float>(k_SplitSize) };
		Renderer::SetViewport(half);
		const PerspectiveCamera camera = SceneCamera(1.0f);
		post.Begin(settings, camera.GetProjectionMatrix());
		const uint32_t sceneWidth = post.GetSceneTarget() ? post.GetSceneTarget()->GetWidth() : 0;
		renderer.BeginScene(camera);
		renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		DrawScene(renderer);
		renderer.EndScene();
		post.End();
		const std::optional<Viewport> kept = Renderer::GetViewport();
		Renderer::SetRenderTarget(previous);
		Check(sceneWidth == k_SplitSize && kept && kept->X == half.X && kept->Width == half.Width,
			std::format("{}the stack inside a viewport renders at the viewport's size ({} px wide) and keeps the viewport", prefix, sceneWidth));
	}

	void AntiAliasingTest::DrawDepthCase(Framebuffer* target, const PostProcessSettings& settings)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();

		Renderer::SetRenderTarget(target);
		Renderer::Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		PerspectiveCamera camera(45.0f, 1.0f, 0.1f, 100.0f);
		camera.SetPosition({ 0.0f, 0.0f, 5.0f });
		camera.SetTarget({ 0.0f, 0.0f, 0.0f });
		auto box = [](const glm::vec3& center, const glm::vec3& size) { return glm::scale(glm::translate(glm::mat4(1.0f), center), size); };

		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		renderer.SetAmbientLight(glm::vec3(1.0f), 1.0f);
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.0f, 0.0f, 0.0f }, glm::vec3(1.0f)), { 1.0f, 0.0f, 0.0f, 1.0f });
		renderer.EndScene();
		post.End();

		renderer.BeginScene(camera);
		renderer.SetAmbientLight(glm::vec3(1.0f), 1.0f);
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.0f, 0.0f, -3.0f }, { 20.0f, 20.0f, 0.1f }), { 0.0f, 1.0f, 0.0f, 1.0f });
		renderer.EndScene();
		Renderer::SetRenderTarget(previous);
	}

	void AntiAliasingTest::DrawOverlayCase(Framebuffer* target, const PostProcessSettings& settings)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();

		Renderer::SetRenderTarget(target);
		const PerspectiveCamera camera = SceneCamera(1.0f);
		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		renderer.EndScene();
		post.End();

		Renderer2D& renderer2D = Application::Get().GetRenderer2D();
		renderer2D.BeginScene(glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f));
		renderer2D.DrawRotatedQuad({ 0.0f, 0.0f }, 30.0f, { 1.2f, 0.6f }, nullptr, glm::vec4(1.0f));
		renderer2D.EndScene();
		Renderer::SetRenderTarget(previous);
	}

	void AntiAliasingTest::DrawRoomInto(Framebuffer* target, const PostProcessSettings& settings)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();

		Renderer::SetRenderTarget(target);
		const PerspectiveCamera camera = RoomCamera(static_cast<float>(target->GetWidth()) / static_cast<float>(target->GetHeight()));
		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(glm::vec4(0.1f, 0.1f, 0.1f, 1.0f));

		DirectionalLight sun;
		sun.Direction = { -0.3f, -1.0f, -0.6f };
		sun.Intensity = 0.45f;
		renderer.SubmitLight(sun);
		renderer.SetAmbientLight(glm::vec3(1.0f), 0.35f);
		auto box = [](const glm::vec3& center, const glm::vec3& size) { return glm::scale(glm::translate(glm::mat4(1.0f), center), size); };
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.0f, -0.05f, 0.0f }, { 8.0f, 0.1f, 6.0f }), { 0.8f, 0.8f, 0.8f, 1.0f });
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.0f, 2.0f, -2.0f }, { 8.0f, 4.0f, 0.2f }), { 0.8f, 0.75f, 0.7f, 1.0f });
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.5f, 0.4f, 0.0f }, glm::vec3(0.8f)), { 0.6f, 0.7f, 0.9f, 1.0f });
		renderer.EndScene();
		post.End();
		Renderer::SetRenderTarget(previous);
	}

	void AntiAliasingTest::DrawLine(Framebuffer* target, const PostProcessSettings& settings)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();

		Renderer::SetRenderTarget(target);
		const PerspectiveCamera camera = SceneCamera(static_cast<float>(target->GetWidth()) / static_cast<float>(target->GetHeight()), 5.0f);
		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
		renderer.SetAmbientLight(glm::vec3(1.0f), k_LineLuma);
		Transform3DComponent line({ 0.0f, 0.0f, 0.0f }, { 4.0f, k_LineThickness, 0.1f });
		line.SetRotationEuler({ 0.0f, 0.0f, 15.0f });
		renderer.SubmitMesh(renderer.GetBoxMesh(), line.GetTransform(), { 1.0f, 1.0f, 1.0f, 1.0f });
		renderer.EndScene();
		post.End();
		Renderer::SetRenderTarget(previous);
	}

	void AntiAliasingTest::RunChecks()
	{
		const std::weak_ptr<int> alive = m_Alive;
		auto readBack = [alive](Framebuffer* target, std::function<void(const TexturePixels&)> check)
		{
			target->GetAttachment(0)->ReadPixels([alive, check = std::move(check)](const TexturePixels& pixels)
			{
				if (!alive.expired())
					check(pixels);
			});
		};

		readBack(m_Plain, [this](const TexturePixels& pixels) { m_PlainPixels = pixels.Data; });
		for (int i = 0; i < 3; ++i)
		{
			readBack(m_Fxaa[i], [this, i](const TexturePixels& pixels)
			{
				if (i == 1)
					m_FxaaMediumPixels = pixels.Data;
				const Comparison result = Compare(m_PlainPixels, pixels.Data, k_SceneWidth, 0);
				Check(result.Valid && result.Flat > 1000 && result.FlatChanged == 0 && result.EdgeFiltered > 50 && result.AlphaChanged == 0 && result.OutOfRange == 0,
					std::format("FXAA {} with the chain off leaves flat pixels exactly as they were and filters the edges within their neighbourhood range, alpha kept ({} of {} flat pixels changed, {} of {} edge pixels filtered, {} alpha changed, {} out of range)",
						k_QualityNames[i], result.FlatChanged, result.Flat, result.EdgeFiltered, result.Edge, result.AlphaChanged, result.OutOfRange));
			});
		}

		readBack(m_NoneMode, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_PlainPixels, "a Begin whose mode is None, with the chain off, draws exactly what drawing without the stack does");
		});

		readBack(m_HdrPlain, [this](const TexturePixels& pixels) { m_HdrPlainPixels = pixels.Data; });
		readBack(m_HdrFxaa, [this](const TexturePixels& pixels)
		{
			const Comparison result = Compare(m_HdrPlainPixels, pixels.Data, k_SceneWidth, 1);
			Check(result.Valid && result.Flat > 1000 && result.FlatChanged == 0 && result.EdgeFiltered > 50 && result.AlphaChanged == 0 && result.OutOfRange == 0,
				std::format("FXAA after the tone map leaves flat pixels within 1/255 of the chain without it and filters the edges ({} of {} flat pixels changed, {} of {} edge pixels filtered, {} out of range)",
					result.FlatChanged, result.Flat, result.EdgeFiltered, result.Edge, result.OutOfRange));
		});

		readBack(m_HdrDither, [this](const TexturePixels& pixels)
		{
			m_HdrDitherPixels = pixels.Data;
			int worst = 0;
			uint32_t differing = 0;
			const size_t count = (std::min)(pixels.Data.size(), m_HdrPlainPixels.size());
			for (size_t i = 0; i < count; ++i)
			{
				const int difference = std::abs(static_cast<int>(pixels.Data[i]) - static_cast<int>(m_HdrPlainPixels[i]));
				worst = (std::max)(worst, difference);
				differing += difference > 0 ? 1 : 0;
			}
			Check(count > 0 && count == m_HdrPlainPixels.size() && differing > 1000 && worst <= 2 && m_DitherScenes[0] == 1,
				std::format("dither in the HDR chain changes the lit pixels by at most 2/255 ({} channels differ, worst {}/255) and counts one dithered scene ({})", differing, worst, m_DitherScenes[0]));
		});
		readBack(m_HdrDitherFxaa, [this](const TexturePixels& pixels)
		{
			const Comparison result = Compare(m_HdrDitherPixels, pixels.Data, k_SceneWidth, 0, 1, &m_HdrPlainPixels);
			Check(result.Valid && result.Flat > 1000 && result.FlatChanged == 0 && result.FlatNoisy >= 5000 && result.EdgeFiltered > 50 && result.AlphaChanged == 0 && result.OutOfRange == 0 && m_DitherScenes[1] == 1,
				std::format("dither with FXAA after the tone map leaves flat pixels exactly as the dithered chain without FXAA has them, noise kept, and filters the edges ({} of {} flat pixels changed, {} of them carry noise, {} of {} edge pixels filtered, {} out of range, {} dithered scenes)",
					result.FlatChanged, result.Flat, result.FlatNoisy, result.EdgeFiltered, result.Edge, result.OutOfRange, m_DitherScenes[1]));
		});
		readBack(m_FxaaDither, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_FxaaMediumPixels && m_DitherScenes[2] == 0,
				std::format("FXAA alone ignores Dither.Enabled: the image is byte-identical to the same without it ({} dithered scenes)", m_DitherScenes[2]));
		});

		auto checkSplit = [this](const TexturePixels& pixels, const char* prefix)
		{
			const uint32_t width = 2 * k_SplitSize;
			const glm::vec4 left = PixelAt(pixels.Data, width, k_SplitSize / 4, k_SplitSize / 2);
			const glm::vec4 corner = PixelAt(pixels.Data, width, k_SplitSize + 2, 2);
			const glm::vec4 box = PixelAt(pixels.Data, width, k_SplitSize + k_SplitSize / 3, k_SplitSize / 2);
			Check(left.b > 0.99f && left.r < 0.01f && corner.r < 0.01f && corner.b < 0.01f && (box.r > 0.2f || box.g > 0.2f),
				std::format("{}inside a viewport the filter touches that viewport alone: the left half stays clear (blue {:.2f}), the right shows the scene (corner {:.2f}, box {:.2f})", prefix, left.b, corner.b, box.r));
		};
		auto checkDepth = [this](const TexturePixels& pixels, const char* prefix)
		{
			const glm::vec4 center = PixelAt(pixels.Data, k_DepthSize, k_DepthSize / 2, k_DepthSize / 2);
			const glm::vec4 corner = PixelAt(pixels.Data, k_DepthSize, 2, 2);
			Check(center.r > 0.9f && center.g < 0.1f && corner.g > 0.9f,
				std::format("{}a 3D draw after an anti-aliased scene depth-tests against it: the box stays in front (centre {:.2f}, {:.2f}), the wall fills the rest (corner green {:.2f})", prefix, center.r, center.g, corner.g));
		};
		auto checkOverlay = [this](const TexturePixels& pixels, const char* prefix)
		{
			uint32_t white = 0;
			uint32_t other = 0;
			for (size_t i = 0; i + 3 < pixels.Data.size(); i += 4)
			{
				const bool black = pixels.Data[i] == 0 && pixels.Data[i + 1] == 0 && pixels.Data[i + 2] == 0;
				const bool full = pixels.Data[i] == 255 && pixels.Data[i + 1] == 255 && pixels.Data[i + 2] == 255;
				white += full ? 1 : 0;
				other += (black || full) ? 0 : 1;
			}
			Check(white > 200 && other == 0,
				std::format("{}a 2D quad drawn after End stays unfiltered: a turned quad has hard edges, black or white ({} white pixels, {} in between)", prefix, white, other));
		};

		readBack(m_SplitTarget, [checkSplit](const TexturePixels& pixels) { checkSplit(pixels, ""); });
		readBack(m_DepthTarget, [checkDepth](const TexturePixels& pixels) { checkDepth(pixels, ""); });
		readBack(m_Overlay, [checkOverlay](const TexturePixels& pixels) { checkOverlay(pixels, ""); });

		readBack(m_EcsPlain, [this](const TexturePixels& pixels)
		{
			m_EcsPlainPixels = pixels.Data;
			m_EcsBaseline = CountDiffering(m_PlainPixels, pixels.Data, 4);
		});
		readBack(m_EcsFxaa, [this](const TexturePixels& pixels)
		{
			const Comparison result = Compare(m_EcsPlainPixels, pixels.Data, k_SceneWidth, 0);
			Check(result.Valid && result.Flat > 1000 && result.FlatChanged == 0 && result.EdgeFiltered > 50 && result.OutOfRange == 0,
				std::format("a camera's PostProcessComponent with the chain disabled and FXAA on filters the entity scene's edges alone ({} of {} flat pixels changed, {} of {} edge pixels filtered, {} out of range)",
					result.FlatChanged, result.Flat, result.EdgeFiltered, result.Edge, result.OutOfRange));
			m_FxaaPixels = pixels.Data;
		});
		readBack(m_Direct, [this](const TexturePixels& pixels)
		{
			const uint32_t differing = CountDiffering(pixels.Data, m_FxaaPixels, 4);
			const uint32_t allowed = m_EcsBaseline == 0 ? 0 : m_EcsBaseline + 8;
			Check(m_EcsBaseline != (std::numeric_limits<uint32_t>::max)() && differing <= allowed,
				std::format("the entity scene's FXAA image matches the same scene drawn through the stack directly: {} pixels differ by more than 4/255, where the two scenes without FXAA already differ in {} (allowed {})", differing, m_EcsBaseline, allowed));
		});

		readBack(m_Fractional, [this](const TexturePixels& pixels)
		{
			const uint32_t width = 2 * k_SplitSize;
			uint32_t low = 0;
			uint32_t high = 0;
			uint32_t other = 0;
			if (pixels.Data.size() == static_cast<size_t>(width) * k_SplitSize * 4)
			{
				for (uint32_t y = 1; y + 1 < k_SplitSize; ++y)
				{
					for (uint32_t x = k_SplitSize + 3; x + 3 < width; ++x)
					{
						const uint8_t* p = &pixels.Data[(static_cast<size_t>(y) * width + x) * 4];
						const bool isLow = p[0] == k_StepLow && p[1] == k_StepLow && p[2] == k_StepLow;
						const bool isHigh = p[0] == k_StepHigh && p[1] == k_StepHigh && p[2] == k_StepHigh;
						low += isLow ? 1 : 0;
						high += isHigh ? 1 : 0;
						other += (isLow || isHigh) ? 0 : 1;
					}
				}
			}
			Check(low > 200 && high > 200 && other == 0,
				std::format("a viewport on a half-pixel offset isn't blurred: a step below FXAA's threshold keeps its two colours ({} low, {} high, {} in between)", low, high, other));
		});

		const uint32_t colourMask = Internal::GetSupportedSampleCounts(TextureFormat::RGBA8_UNORM) & Internal::GetSupportedSampleCounts(TextureFormat::D32);
		bool fellBack = false;
		for (int i = 0; i < 3; ++i)
		{
			const uint32_t requested = 2u << i;
			const uint32_t expected = Internal::ChooseMsaaSamples(requested, colourMask);
			const uint32_t picked = m_MsaaPicked[i];
			fellBack = fellBack || expected != requested;
			Check(picked == expected, std::format("a request for {}x MSAA runs at {}x, the nearest count the device supports ({}x expected)", requested, picked, expected));
			if (picked < 2)
				continue;

			readBack(m_MsaaAa[i], [this, requested, picked](const TexturePixels& pixels)
			{
				const Comparison result = Compare(m_PlainPixels, pixels.Data, k_SceneWidth, 1, 6);
				Check(result.Valid && result.Flat > 1000 && result.FlatChanged == 0 && result.EdgeFiltered > 50 && result.AlphaChanged == 0 && result.OutOfRange == 0,
					std::format("MSAA {}x ({}x) with the chain off leaves flat pixels as they were and smooths the edges within their neighbourhood range ({} of {} flat pixels changed, {} of {} edge pixels filtered, {} alpha changed, {} out of range)",
						requested, picked, result.FlatChanged, result.Flat, result.EdgeFiltered, result.Edge, result.AlphaChanged, result.OutOfRange));
			});
		}
		if (m_MsaaPicked[1] >= 2)
		{
			readBack(m_MsaaAa[1], [this](const TexturePixels& pixels) { m_MsaaFourPixels = pixels.Data; });
			readBack(m_MsaaDither, [this](const TexturePixels& pixels)
			{
				Check(!pixels.Data.empty() && pixels.Data == m_MsaaFourPixels && m_DitherScenes[3] == 0,
					std::format("MSAA alone ignores Dither.Enabled: the image is byte-identical to the same without it ({} dithered scenes)", m_DitherScenes[3]));
			});
		}
		if (!fellBack)
			DE_INFO("MSAA fallback is not exercised: this device supports 2x, 4x and 8x for the scene formats");

		const uint32_t picked4 = m_MsaaPicked[1];
		if (picked4 >= 2)
		{
			readBack(m_MsaaSplit, [checkSplit](const TexturePixels& pixels) { checkSplit(pixels, "with MSAA, "); });
			readBack(m_MsaaDepthTarget, [checkDepth](const TexturePixels& pixels) { checkDepth(pixels, "with MSAA, "); });
			readBack(m_MsaaOverlay, [checkOverlay](const TexturePixels& pixels) { checkOverlay(pixels, "with MSAA, "); });
		}
		else
		{
			DE_INFO("MSAA checks on the 8-bit scene are skipped: the device has no multisampling for it");
		}

		if (m_MsaaHdrPicked >= 2)
		{
			readBack(m_MsaaHdr, [this](const TexturePixels& pixels)
			{
				const Comparison result = Compare(m_HdrPlainPixels, pixels.Data, k_SceneWidth, 1, 6);
				Check(result.Valid && result.Flat > 1000 && result.FlatChanged == 0 && result.EdgeFiltered > 50 && result.AlphaChanged == 0 && result.OutOfRange == 0,
					std::format("MSAA in the HDR chain leaves flat pixels within 1/255 of the chain without it and smooths the edges ({} of {} flat pixels changed, {} of {} edge pixels filtered, {} out of range)",
						result.FlatChanged, result.Flat, result.EdgeFiltered, result.Edge, result.OutOfRange));
			});
			readBack(m_MsaaHdrDepthTarget, [checkDepth](const TexturePixels& pixels) { checkDepth(pixels, "with MSAA in the HDR chain, "); });
			readBack(m_MsaaHdrSplit, [checkSplit](const TexturePixels& pixels) { checkSplit(pixels, "with MSAA in the HDR chain, "); });

			const glm::mat4 room = RoomCamera(static_cast<float>(k_SceneWidth) / static_cast<float>(k_SceneHeight)).GetViewProjectionMatrix();
			const glm::ivec2 open = ToPixel(room, k_RoomFloorOpen, k_SceneWidth, k_SceneHeight);
			const glm::ivec2 crease = ToPixel(room, k_RoomCrease, k_SceneWidth, k_SceneHeight);
			readBack(m_RoomMsaa, [this](const TexturePixels& pixels) { m_RoomMsaaPixels = pixels.Data; });
			readBack(m_RoomMsaaOccluded, [this, open, crease](const TexturePixels& pixels)
			{
				if (pixels.Data.size() != m_RoomMsaaPixels.size() || pixels.Data.empty())
				{
					Check(false, "the MSAA ambient occlusion room reads back");
					return;
				}
				auto at = [&](const std::vector<uint8_t>& data, glm::ivec2 pixel)
				{
					pixel = glm::clamp(pixel, glm::ivec2(0), glm::ivec2(static_cast<int>(k_SceneWidth) - 1, static_cast<int>(k_SceneHeight) - 1));
					return PixelAt(data, k_SceneWidth, static_cast<uint32_t>(pixel.x), static_cast<uint32_t>(pixel.y));
				};
				const glm::vec4 openOn = at(pixels.Data, open);
				const glm::vec4 openOff = at(m_RoomMsaaPixels, open);
				const glm::vec4 creaseOn = at(pixels.Data, crease);
				const glm::vec4 creaseOff = at(m_RoomMsaaPixels, crease);
				Check(creaseOn.g < 0.95f * creaseOff.g && std::abs(openOn.g - openOff.g) < 0.03f,
					std::format("ambient occlusion under MSAA darkens the crease where floor meets wall ({:.3f} against {:.3f}) and leaves the open floor alone ({:.3f} against {:.3f})", creaseOn.g, creaseOff.g, openOn.g, openOff.g));
			});

			auto checkLine = [this](const TexturePixels& pixels, const std::string& label)
			{
				if (pixels.Data.size() != static_cast<size_t>(k_SceneWidth) * k_SceneHeight * 4)
				{
					Check(false, std::format("the bright line{} reads back", label));
					return;
				}
				auto red = [&](uint32_t x, uint32_t y) { return static_cast<int>(pixels.Data[(static_cast<size_t>(y) * k_SceneWidth + x) * 4]); };
				uint32_t lit = 0;
				uint32_t between = 0;
				uint32_t halo = 0;
				for (uint32_t y = 1; y + 1 < k_SceneHeight; ++y)
				{
					for (uint32_t x = 60; x < 260; ++x)
					{
						const int value = red(x, y);
						lit += value > 20 ? 1 : 0;
						between += (value > 20 && value < 235) ? 1 : 0;
						halo += (value + 3 < red(x, y - 1) && value + 3 < red(x, y + 1)) ? 1 : 0;
						halo += (value + 3 < red(x - 1, y) && value + 3 < red(x + 1, y)) ? 1 : 0;
					}
				}
				Check(lit > 150 && halo == 0,
					std::format("a 1-pixel line {} times brighter than white{} shows no dark pixel between brighter neighbours after the resolve, a sanity check for resolve artefacts ({} lit pixels, {} dark halo pixels)", static_cast<int>(k_LineLuma), label, lit, halo));
				if (m_MsaaHdrPicked >= 4)
				{
					Check(between > 60,
						std::format("the weighted resolve keeps the bright line's edge pixels between black and white instead of saturating them{} ({} of {} lit pixels)", label, between, lit));
				}
				else
				{
					DE_INFO("the weighted resolve's edge check needs 4x or more; this device ran the HDR chain at {}x", m_MsaaHdrPicked);
				}
			};
			readBack(m_Line, [checkLine](const TexturePixels& pixels) { checkLine(pixels, ""); });
			for (int i = 0; i < 2; ++i)
			{
				const std::string label = std::format(" at {:+.0f} EV", k_LineExposures[i]);
				readBack(m_LineExposure[i], [checkLine, label](const TexturePixels& pixels) { checkLine(pixels, label); });
			}
		}
		else
		{
			DE_INFO("MSAA checks in the HDR chain are skipped: the device has no multisampling for it");
		}

		if (m_Multisample)
		{
			readBack(m_Refusal, [this](const TexturePixels& pixels)
			{
				const glm::vec4 center = PixelAt(pixels.Data, k_RefusalSize, k_RefusalSize / 2, k_RefusalSize / 2);
				const glm::vec4 corner = PixelAt(pixels.Data, k_RefusalSize, 0, 0);
				Check(center.r > 0.9f && center.g > 0.9f && center.b > 0.9f && corner.r < 0.1f,
					std::format("Renderer2D refuses a multisampled texture and draws the quad white (centre {:.2f}, corner {:.2f})", center.r, corner.r));
			});
		}
	}

	void AntiAliasingTest::Update(float deltaTime)
	{
		const bool runChecks = !m_ChecksDone && !Renderer::IsFrameSkipped();
		if (runChecks)
		{
			m_ChecksDone = true;
			const float spin = m_Angle;
			m_Angle = 0.0f;

			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer3D& renderer = Application::Get().GetRenderer3D();
			PostProcessStack& post = Renderer::GetPostProcessStack();

			DrawInto(m_Plain, PostProcessSettings());
			for (int i = 0; i < 3; ++i)
				DrawInto(m_Fxaa[i], AntiAliasingOnly(k_Qualities[i]));
			{
				const uint32_t scenes = post.GetStatistics().AntiAliasedScenes;
				Check(scenes >= 3 && post.GetStatistics().AntiAliasing == AntiAliasingMode::FXAA && !post.GetStatistics().HdrScene,
					std::format("the statistics count the anti-aliased scenes ({} so far) and report an LDR scene target", scenes));
			}
			PostProcessSettings noneMode;
			noneMode.AntiAliasing.Fxaa = FxaaQuality::High;
			DrawInto(m_NoneMode, noneMode);
			DrawInto(m_HdrPlain, HdrChain(false));
			DrawInto(m_HdrFxaa, HdrChain(true));
			{
				const uint32_t before = post.GetStatistics().DitheredScenes;
				DrawInto(m_HdrDither, Dithered(HdrChain(false)));
				m_DitherScenes[0] = post.GetStatistics().DitheredScenes - before;
				DrawInto(m_HdrDitherFxaa, Dithered(HdrChain(true)));
				m_DitherScenes[1] = post.GetStatistics().DitheredScenes - before - m_DitherScenes[0];
				DrawInto(m_FxaaDither, Dithered(AntiAliasingOnly(FxaaQuality::Medium)));
				m_DitherScenes[2] = post.GetStatistics().DitheredScenes - before - m_DitherScenes[0] - m_DitherScenes[1];
				DrawInto(m_MsaaDither, Dithered(MsaaOnly(4)));
				m_DitherScenes[3] = post.GetStatistics().DitheredScenes - before - m_DitherScenes[0] - m_DitherScenes[1] - m_DitherScenes[2];
			}

			DrawSplitCase(m_SplitTarget, AntiAliasingOnly(FxaaQuality::Medium), "");
			DrawDepthCase(m_DepthTarget, AntiAliasingOnly(FxaaQuality::Medium));
			DrawOverlayCase(m_Overlay, AntiAliasingOnly(FxaaQuality::Medium));

			{
				Renderer::SetRenderTarget(m_Fractional);
				Renderer::Clear(glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
				Renderer::SetViewport(Viewport{ static_cast<float>(k_SplitSize) + 0.5f, 0.0f, static_cast<float>(k_SplitSize - 1), static_cast<float>(k_SplitSize) });
				const PerspectiveCamera camera = SceneCamera(1.0f);
				post.Begin(AntiAliasingOnly(FxaaQuality::Medium), camera.GetProjectionMatrix());
				renderer.BeginScene(camera);
				const float low = static_cast<float>(k_StepLow) / 255.0f;
				renderer.Clear(glm::vec4(low, low, low, 1.0f));
				renderer.EndScene();

				Renderer2D& renderer2D = Application::Get().GetRenderer2D();
				const float high = static_cast<float>(k_StepHigh) / 255.0f;
				renderer2D.BeginScene(glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f));
				renderer2D.DrawQuad({ 0.3f, 0.0f }, { 1.0f, 2.0f }, glm::vec4(high, high, high, 1.0f));
				renderer2D.EndScene();
				post.End();
				Renderer::ResetViewport();
				Renderer::SetRenderTarget(previous);
			}

			PostProcessComponent& component = m_EntityCamera.GetComponent<PostProcessComponent>();
			SceneRenderer& sceneRenderer = Application::Get().GetSceneRenderer();
			const PostProcessSettings entitySettings = component.Settings;
			component.Settings = PostProcessSettings();
			sceneRenderer.Render(*m_EntityScene, m_EcsPlain);
			component.Settings = entitySettings;
			sceneRenderer.Render(*m_EntityScene, m_EcsFxaa);
			DrawInto(m_Direct, AntiAliasingOnly(FxaaQuality::Medium));

			for (int i = 0; i < 3; ++i)
			{
				DrawInto(m_MsaaAa[i], MsaaOnly(2u << i));
				m_MsaaPicked[i] = post.GetStatistics().MsaaSamples;
			}
			DrawInto(m_MsaaHdr, MsaaHdr(4));
			m_MsaaHdrPicked = post.GetStatistics().MsaaSamples;
			DrawSplitCase(m_MsaaSplit, MsaaOnly(4), "with MSAA, ");
			DrawDepthCase(m_MsaaDepthTarget, MsaaOnly(4));
			DrawDepthCase(m_MsaaHdrDepthTarget, MsaaHdr(4));
			DrawOverlayCase(m_MsaaOverlay, MsaaOnly(4));
			DrawRoomInto(m_RoomMsaa, MsaaHdr(4));
			PostProcessSettings occluded = MsaaHdr(4);
			occluded.AmbientOcclusion.Enabled = true;
			DrawRoomInto(m_RoomMsaaOccluded, occluded);
			DrawSplitCase(m_MsaaHdrSplit, MsaaHdr(4), "with MSAA in the HDR chain, ");
			DrawLine(m_Line, MsaaHdr(4));
			for (int i = 0; i < 2; ++i)
				DrawLine(m_LineExposure[i], MsaaHdr(4, k_LineExposures[i]));

			if (m_Multisample)
			{
				Renderer::SetRenderTarget(m_Refusal);
				Renderer::Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
				Renderer2D& renderer2D = Application::Get().GetRenderer2D();
				renderer2D.BeginScene(glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f, -1.0f, 1.0f));
				renderer2D.DrawQuad({ 0.0f, 0.0f }, { 1.0f, 1.0f }, m_Multisample->GetAttachment(0), glm::vec4(1.0f));
				renderer2D.EndScene();
				Renderer::SetRenderTarget(previous);
			}

			m_Angle = spin;
		}

		if (m_Spin)
			m_Angle = std::fmod(m_Angle + 12.0f * deltaTime, 360.0f);

		Framebuffer* output = Renderer::GetRenderTarget();
		const float width = static_cast<float>(output ? output->GetWidth() : m_Width);
		const float height = static_cast<float>(output ? output->GetHeight() : m_Height);
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();

		PostProcessSettings right = m_Settings;
		right.Enabled = m_Hdr;
		right.Tone.Operator = ToneMapOperator::None;
		PostProcessSettings left;
		left.Dither = m_Settings.Dither;
		left.Enabled = m_Hdr;
		left.Tone.Operator = ToneMapOperator::None;

		for (int side = 0; side < 2; ++side)
		{
			const Viewport viewport{ static_cast<float>(side) * width * 0.5f, 0.0f, width * 0.5f, height };
			Renderer::SetViewport(viewport);
			const PerspectiveCamera camera = SceneCamera(viewport.Width / viewport.Height, 16.0f);
			post.Begin(side == 0 ? left : right, camera.GetProjectionMatrix());
			renderer.BeginScene(camera);
			renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			DrawScene(renderer);
			renderer.EndScene();
			post.End();
		}
		Renderer::ResetViewport();

		if (runChecks)
			RunChecks();
	}

	void AntiAliasingTest::Cleanup()
	{
		m_Alive.reset();

		DestroyAndDelete(m_Plain);
		for (Framebuffer*& target : m_Fxaa)
			DestroyAndDelete(target);
		DestroyAndDelete(m_NoneMode);
		DestroyAndDelete(m_HdrPlain);
		DestroyAndDelete(m_HdrFxaa);
		DestroyAndDelete(m_HdrDither);
		DestroyAndDelete(m_HdrDitherFxaa);
		DestroyAndDelete(m_FxaaDither);
		DestroyAndDelete(m_MsaaDither);
		DestroyAndDelete(m_SplitTarget);
		DestroyAndDelete(m_DepthTarget);
		DestroyAndDelete(m_EcsPlain);
		DestroyAndDelete(m_EcsFxaa);
		DestroyAndDelete(m_Direct);
		DestroyAndDelete(m_Overlay);
		DestroyAndDelete(m_Fractional);
		for (Framebuffer*& target : m_MsaaAa)
			DestroyAndDelete(target);
		DestroyAndDelete(m_MsaaHdr);
		DestroyAndDelete(m_MsaaSplit);
		DestroyAndDelete(m_MsaaHdrSplit);
		DestroyAndDelete(m_MsaaDepthTarget);
		DestroyAndDelete(m_MsaaHdrDepthTarget);
		DestroyAndDelete(m_MsaaOverlay);
		DestroyAndDelete(m_RoomMsaa);
		DestroyAndDelete(m_RoomMsaaOccluded);
		DestroyAndDelete(m_Line);
		for (Framebuffer*& target : m_LineExposure)
			DestroyAndDelete(target);
		DestroyAndDelete(m_Refusal);
		DestroyAndDelete(m_Multisample);
		m_RoomMsaaPixels.clear();
		m_PlainPixels.clear();
		m_HdrPlainPixels.clear();
		m_EcsPlainPixels.clear();
		m_FxaaPixels.clear();
		m_HdrDitherPixels.clear();
		m_FxaaMediumPixels.clear();
		m_MsaaFourPixels.clear();
		delete m_EntityScene;
		m_EntityScene = nullptr;
		m_Checks.clear();
	}

	void AntiAliasingTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
		m_Width = width;
		m_Height = height;
	}

	void AntiAliasingTest::ImGuiRender()
	{
		static constexpr const char* k_ModeNames[] = { "Off", "FXAA", "MSAA 2x", "MSAA 4x", "MSAA 8x" };
		int mode = 0;
		if (m_Settings.AntiAliasing.Mode == AntiAliasingMode::FXAA)
			mode = 1;
		else if (m_Settings.AntiAliasing.Mode == AntiAliasingMode::MSAA)
			mode = m_Settings.AntiAliasing.MsaaSamples <= 2 ? 2 : (m_Settings.AntiAliasing.MsaaSamples <= 4 ? 3 : 4);
		if (ImGui::Combo("Anti-aliasing (right half)", &mode, k_ModeNames, 5))
		{
			m_Settings.AntiAliasing.Mode = mode == 0 ? AntiAliasingMode::None : (mode == 1 ? AntiAliasingMode::FXAA : AntiAliasingMode::MSAA);
			if (mode >= 2)
				m_Settings.AntiAliasing.MsaaSamples = 2u << (mode - 2);
		}
		int quality = 0;
		for (int i = 0; i < 3; ++i)
			quality = m_Settings.AntiAliasing.Fxaa == k_Qualities[i] ? i : quality;
		if (ImGui::Combo("Quality", &quality, k_QualityNames, 3))
			m_Settings.AntiAliasing.Fxaa = k_Qualities[quality];
		ImGui::Checkbox("HDR chain on (both halves)", &m_Hdr);
		ImGui::Checkbox("Dither (needs the HDR chain, both halves)", &m_Settings.Dither.Enabled);
		ImGui::Checkbox("Spin", &m_Spin);
		ImGui::TextWrapped("Left: no anti-aliasing. Right: the mode above.");

		const PostProcessStack::Statistics& stats = Renderer::GetPostProcessStack().GetStatistics();
		ImGui::Text("Chain: %u scenes last frame, %u anti-aliased, %u targets, %.1f MB, %ux samples", stats.Scenes, stats.AntiAliasedScenes, stats.SceneTargets, static_cast<double>(stats.TargetBytes) / (1024.0 * 1024.0), stats.MsaaSamples);

		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
