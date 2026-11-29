#include "AntiAliasingTest.h"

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
			uint32_t OutOfRange = 0;   // pixels with a channel outside the min..max of the plain 3x3 neighbourhood (by the tolerance)
			bool Valid = false;
		};

		Comparison Compare(const std::vector<uint8_t>& plain, const std::vector<uint8_t>& filtered, uint32_t width, int flatTolerance)
		{
			Comparison result;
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
								flat = flat && at(plain, x + dx, y + dy, c) == at(plain, x, y, c);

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
						if (value < low - flatTolerance || value > high + flatTolerance)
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
		if (auto mode = args.Get("aa"); mode && *mode == "off")
			m_Settings.AntiAliasing.Mode = AntiAliasingMode::None;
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
		m_SplitTarget = MakeTarget("AntiAliasingTest split", 2 * k_SplitSize, k_SplitSize, true);
		m_DepthTarget = MakeTarget("AntiAliasingTest caller depth", k_DepthSize, k_DepthSize, true);
		m_EcsPlain = MakeTarget("AntiAliasingTest ECS plain", k_SceneWidth, k_SceneHeight, true);
		m_EcsFxaa = MakeTarget("AntiAliasingTest ECS FXAA", k_SceneWidth, k_SceneHeight, true);
		m_Direct = MakeTarget("AntiAliasingTest direct", k_SceneWidth, k_SceneHeight, true);
		m_Overlay = MakeTarget("AntiAliasingTest overlay", k_OverlaySize, k_OverlaySize, true);
		m_Fractional = MakeTarget("AntiAliasingTest fractional viewport", 2 * k_SplitSize, k_SplitSize, true);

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

		readBack(m_SplitTarget, [this](const TexturePixels& pixels)
		{
			const uint32_t width = 2 * k_SplitSize;
			const glm::vec4 left = PixelAt(pixels.Data, width, k_SplitSize / 4, k_SplitSize / 2);
			const glm::vec4 corner = PixelAt(pixels.Data, width, k_SplitSize + 2, 2);
			const glm::vec4 box = PixelAt(pixels.Data, width, k_SplitSize + k_SplitSize / 3, k_SplitSize / 2);
			Check(left.b > 0.99f && left.r < 0.01f && corner.r < 0.01f && corner.b < 0.01f && (box.r > 0.2f || box.g > 0.2f),
				std::format("inside a viewport the filter touches that viewport alone: the left half stays clear (blue {:.2f}), the right shows the scene (corner {:.2f}, box {:.2f})", left.b, corner.b, box.r));
		});

		readBack(m_DepthTarget, [this](const TexturePixels& pixels)
		{
			const glm::vec4 center = PixelAt(pixels.Data, k_DepthSize, k_DepthSize / 2, k_DepthSize / 2);
			const glm::vec4 corner = PixelAt(pixels.Data, k_DepthSize, 2, 2);
			Check(center.r > 0.9f && center.g < 0.1f && corner.g > 0.9f,
				std::format("a 3D draw after an anti-aliased scene depth-tests against it: the box stays in front (centre {:.2f}, {:.2f}), the wall fills the rest (corner green {:.2f})", center.r, center.g, corner.g));
		});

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

		readBack(m_Overlay, [this](const TexturePixels& pixels)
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
				std::format("a 2D quad drawn after End stays unfiltered: a turned quad has hard edges, black or white ({} white pixels, {} in between)", white, other));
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
				Renderer::SetRenderTarget(m_SplitTarget);
				Renderer::Clear(glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
				const Viewport half{ static_cast<float>(k_SplitSize), 0.0f, static_cast<float>(k_SplitSize), static_cast<float>(k_SplitSize) };
				Renderer::SetViewport(half);
				const PerspectiveCamera camera = SceneCamera(1.0f);
				post.Begin(AntiAliasingOnly(FxaaQuality::Medium), camera.GetProjectionMatrix());
				const uint32_t sceneWidth = post.GetSceneTarget() ? post.GetSceneTarget()->GetWidth() : 0;
				renderer.BeginScene(camera);
				renderer.Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
				DrawScene(renderer);
				renderer.EndScene();
				post.End();
				const std::optional<Viewport> kept = Renderer::GetViewport();
				Renderer::SetRenderTarget(previous);
				Check(sceneWidth == k_SplitSize && kept && kept->X == half.X && kept->Width == half.Width,
					std::format("the stack inside a viewport renders at the viewport's size ({} px wide) and keeps the viewport", sceneWidth));
			}

			{
				Renderer::SetRenderTarget(m_DepthTarget);
				Renderer::Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
				PerspectiveCamera camera(45.0f, 1.0f, 0.1f, 100.0f);
				camera.SetPosition({ 0.0f, 0.0f, 5.0f });
				camera.SetTarget({ 0.0f, 0.0f, 0.0f });
				auto box = [](const glm::vec3& center, const glm::vec3& size) { return glm::scale(glm::translate(glm::mat4(1.0f), center), size); };

				post.Begin(AntiAliasingOnly(FxaaQuality::Medium), camera.GetProjectionMatrix());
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

			{
				Renderer::SetRenderTarget(m_Overlay);
				const PerspectiveCamera camera = SceneCamera(1.0f);
				post.Begin(AntiAliasingOnly(FxaaQuality::Medium), camera.GetProjectionMatrix());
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
		DestroyAndDelete(m_SplitTarget);
		DestroyAndDelete(m_DepthTarget);
		DestroyAndDelete(m_EcsPlain);
		DestroyAndDelete(m_EcsFxaa);
		DestroyAndDelete(m_Direct);
		DestroyAndDelete(m_Overlay);
		DestroyAndDelete(m_Fractional);
		m_PlainPixels.clear();
		m_HdrPlainPixels.clear();
		m_EcsPlainPixels.clear();
		m_FxaaPixels.clear();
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
		bool fxaa = m_Settings.AntiAliasing.Mode == AntiAliasingMode::FXAA;
		if (ImGui::Checkbox("FXAA (right half)", &fxaa))
			m_Settings.AntiAliasing.Mode = fxaa ? AntiAliasingMode::FXAA : AntiAliasingMode::None;
		int quality = 0;
		for (int i = 0; i < 3; ++i)
			quality = m_Settings.AntiAliasing.Fxaa == k_Qualities[i] ? i : quality;
		if (ImGui::Combo("Quality", &quality, k_QualityNames, 3))
			m_Settings.AntiAliasing.Fxaa = k_Qualities[quality];
		ImGui::Checkbox("HDR chain on (both halves)", &m_Hdr);
		ImGui::Checkbox("Spin", &m_Spin);
		ImGui::TextWrapped("Left: no anti-aliasing. Right: the mode above.");

		const PostProcessStack::Statistics& stats = Renderer::GetPostProcessStack().GetStatistics();
		ImGui::Text("Chain: %u scenes last frame, %u anti-aliased, %u targets, %.1f MB", stats.Scenes, stats.AntiAliasedScenes, stats.SceneTargets, static_cast<double>(stats.TargetBytes) / (1024.0 * 1024.0));

		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
