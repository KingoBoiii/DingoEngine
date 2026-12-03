#include "PostTest.h"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstdlib>
#include <format>

namespace Dingo
{

	namespace
	{
		constexpr const char* k_GradientShaderSource = R"(
#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
layout(location = 0) in vec2 v_TexCoord;
layout(std140, binding = 0) uniform GradientData { vec4 Base; }; // rgb = colour, w = the value at the right edge
layout(location = 0) out vec4 o_Color;
void main() { o_Color = vec4(Base.rgb * (v_TexCoord.x * Base.w), 1.0); }
)";

		// A square of Value, HalfSize across from the centre in UV, on black.
		constexpr const char* k_SpotShaderSource = R"(
#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
layout(location = 0) in vec2 v_TexCoord;
layout(std140, binding = 0) uniform SpotData { vec4 Spot; }; // x = half size in UV, y = value
layout(location = 0) out vec4 o_Color;
void main()
{
	bool inside = all(lessThan(abs(v_TexCoord - 0.5), vec2(Spot.x)));
	o_Color = vec4(vec3(inside ? Spot.y : 0.0), 1.0);
}
)";

		constexpr const char* k_OperatorNames[] = { "None", "Soft", "ACES", "Neutral" };
		constexpr uint32_t k_SpotSize = 64;
		constexpr float k_SpotHalfSize = 4.0f / 64.0f; // an 8 x 8 px square
		constexpr uint32_t k_SceneWidth = 320;
		constexpr uint32_t k_SceneHeight = 240;
		constexpr uint32_t k_SplitSize = 32;
		constexpr uint32_t k_RampWidth = 256;
		constexpr uint32_t k_RampHeight = 16;
		constexpr uint32_t k_RampBlock = 4;
		constexpr float k_RampLevels = 10.0f; // the ramp's right edge, in 1/255
		constexpr uint32_t k_EdgeSize = 32;

		Framebuffer* MakeTarget(const char* name, uint32_t width, uint32_t height, bool depth)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.SetEnableDepth(depth)
				.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PostProcessSettings WithOperator(PostProcessSettings settings, ToneMapOperator op)
		{
			settings.Enabled = true;
			settings.Tone.Operator = op;
			return settings;
		}

		const glm::vec3 k_RoomFloorOpen{ 1.8f, 0.0f, 1.8f };
		const glm::vec3 k_RoomWallFar{ -3.0f, 1.5f, -1.9f };
		const glm::vec3 k_RoomCrease{ 1.5f, 0.0f, -1.8f };
		// The resting box (0.5, 0.4, 0, size 0.8): its front face's middle, and its left edge at that height.
		const glm::vec3 k_RestingBoxFace{ 0.5f, 0.4f, 0.4f };
		const glm::vec3 k_RestingBoxEdge{ 0.1f, 0.4f, 0.4f };
		const glm::vec3 k_FloatingBox{ -1.5f, 1.5f, -0.9f };
		const glm::vec4 k_WallColor{ 0.8f, 0.75f, 0.7f, 1.0f };

		glm::ivec2 ToPixel(const glm::mat4& viewProjection, const glm::vec3& point, uint32_t width, uint32_t height)
		{
			const glm::vec4 clip = viewProjection * glm::vec4(point, 1.0f);
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			return { static_cast<int>((ndc.x * 0.5f + 0.5f) * width), static_cast<int>((0.5f - ndc.y * 0.5f) * height) };
		}

		glm::vec4 PixelAt(const std::vector<uint8_t>& data, uint32_t width, glm::ivec2 pixel)
		{
			const uint32_t height = static_cast<uint32_t>(data.size() / (static_cast<size_t>(width) * 4));
			pixel = glm::clamp(pixel, glm::ivec2(0), glm::ivec2(static_cast<int>(width) - 1, static_cast<int>(height) - 1));
			const size_t offset = (static_cast<size_t>(pixel.y) * width + pixel.x) * 4;
			return glm::vec4(data[offset], data[offset + 1], data[offset + 2], data[offset + 3]) / 255.0f;
		}

		// The value the gradient holds at the centre of column x.
		float GradientValue(uint32_t x, uint32_t width, float max)
		{
			return (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * max;
		}
	}

	void PostTest::Initialize()
	{
		m_Checks.clear();
		m_ChecksDone = false;
		m_Alive = std::make_shared<int>(0);

		m_Camera = PerspectiveCamera(45.0f, m_AspectRatio, 0.1f, 100.0f);
		m_Camera.SetPosition({ 0.0f, 3.0f, 9.0f });
		m_Camera.SetTarget({ 0.0f, 0.8f, 0.0f });

		m_Settings = PostProcessSettings();
		m_Settings.Enabled = true;

		const ApplicationCommandLineArgs& args = Application::Get().GetCommandLineArgs();
		if (auto op = args.Get("tonemap"))
		{
			for (int i = 0; i < k_OperatorCount; ++i)
			{
				std::string name = k_OperatorNames[i];
				std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (*op == name)
					m_Settings.Tone.Operator = static_cast<ToneMapOperator>(i);
			}
		}
		if (auto exposure = args.Get("exposure"))
			m_Settings.Tone.Exposure = std::strtof(std::string(*exposure).c_str(), nullptr);
		if (args.Get("post-off"))
			m_Settings.Enabled = false;
		if (auto dither = args.Get("dither"))
		{
			m_Settings.Dither.Enabled = true;
			if (!dither->empty())
				m_Settings.Dither.Strength = std::strtof(std::string(*dither).c_str(), nullptr);
		}
		if (auto mode = args.Get("post"); (mode && *mode == "bloom") || args.Get("bloom"))
			m_Settings.Bloom.Enabled = true;
		if (auto mode = args.Get("post"); mode && *mode == "ao")
		{
			m_ShowRoom = true;
			m_Settings.AmbientOcclusion.Enabled = true;
		}

		m_LampMaterial = Application::Get().GetRenderer3D().CreateLitMaterial(MaterialParams()
			.SetDebugName("PostTestLamp")
			.SetEmissiveColor({ 1.0f, 0.75f, 0.4f })
			.SetEmissiveStrength(3.0f));

		for (int i = 0; i < k_OperatorCount; ++i)
			m_Strips[i] = MakeTarget(std::format("PostTest strip {}", k_OperatorNames[i]).c_str(), k_StripWidth, 1, false);
		m_HueStrip = MakeTarget("PostTest hue strip", k_StripWidth, 1, false);

		m_GradientShader = Shader::CreateFromSource("PostTestGradient", k_GradientShaderSource);
		m_GradientMaterial = Material::Create(MaterialParams()
			.SetDebugName("PostTestGradient")
			.SetShader(m_GradientShader)
			.SetUniformWritesPerFrame(16)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));

		m_FlatBloom = MakeTarget("PostTest flat bloom", k_StripWidth, 1, false);
		m_FlatPlain = MakeTarget("PostTest flat plain", k_StripWidth, 1, false);
		m_SpotBloom = MakeTarget("PostTest spot bloom", k_SpotSize, k_SpotSize, false);
		m_SpotPlain = MakeTarget("PostTest spot plain", k_SpotSize, k_SpotSize, false);
		m_SpotShader = Shader::CreateFromSource("PostTestSpot", k_SpotShaderSource);
		m_SpotMaterial = Material::Create(MaterialParams()
			.SetDebugName("PostTestSpot")
			.SetShader(m_SpotShader)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
		m_SpotMaterial->SetUniform(glm::vec4(k_SpotHalfSize, 8.0f, 0.0f, 0.0f));
		m_InfiniteSpot = MakeTarget("PostTest spot infinite", k_SpotSize, k_SpotSize, false);
		m_InfiniteSpotMaterial = Material::Create(MaterialParams()
			.SetDebugName("PostTestSpotInfinite")
			.SetShader(m_SpotShader)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
		// Past RGBA16F's 65504, so the scene target holds +Inf.
		m_InfiniteSpotMaterial->SetUniform(glm::vec4(k_SpotHalfSize, 1.0e30f, 0.0f, 0.0f));

		m_SceneOff = MakeTarget("PostTest scene off", k_SceneWidth, k_SceneHeight, true);
		m_SceneNone = MakeTarget("PostTest scene None", k_SceneWidth, k_SceneHeight, true);
		m_SceneDisabled = MakeTarget("PostTest scene disabled", k_SceneWidth, k_SceneHeight, true);
		m_RoomPlain = MakeTarget("PostTest room plain", k_SceneWidth, k_SceneHeight, true);
		m_RoomOccluded = MakeTarget("PostTest room occluded", k_SceneWidth, k_SceneHeight, true);
		m_RoomFogged = MakeTarget("PostTest room fogged", k_SceneWidth, k_SceneHeight, true);
		m_RoomFoggedOccluded = MakeTarget("PostTest room fogged occluded", k_SceneWidth, k_SceneHeight, true);
		m_RoomHazed = MakeTarget("PostTest room hazed", k_SceneWidth, k_SceneHeight, true);
		m_RoomHazedOccluded = MakeTarget("PostTest room hazed occluded", k_SceneWidth, k_SceneHeight, true);
		m_SplitTarget = MakeTarget("PostTest split", 2 * k_SplitSize, k_SplitSize, false);
		m_DepthTarget = MakeTarget("PostTest caller depth", k_SplitSize, k_SplitSize, true);

		m_RampPlain = MakeTarget("PostTest dither ramp plain", k_RampWidth, k_RampHeight, false);
		m_RampDithered = MakeTarget("PostTest dither ramp dithered", k_RampWidth, k_RampHeight, false);
		m_RampAgain = MakeTarget("PostTest dither ramp again", k_RampWidth, k_RampHeight, false);
		m_RampZero = MakeTarget("PostTest dither ramp strength 0", k_RampWidth, k_RampHeight, false);
		m_RampOff = MakeTarget("PostTest dither ramp off", k_RampWidth, k_RampHeight, false);
		m_EdgeBlack = MakeTarget("PostTest dither black", k_EdgeSize, k_EdgeSize, false);
		m_EdgeWhite = MakeTarget("PostTest dither white", k_EdgeSize, k_EdgeSize, false);
		m_EdgeHalf = MakeTarget("PostTest dither half step", k_EdgeSize, k_EdgeSize, false);
		m_EdgeFloat = Framebuffer::Create(FramebufferParams()
			.SetDebugName("PostTest dither float")
			.SetWidth(static_cast<int32_t>(k_EdgeSize))
			.SetHeight(static_cast<int32_t>(k_EdgeSize))
			.SetEnableDepth(false)
			.AddAttachment({ TextureFormat::RGBA16F }));
		m_EdgeMaterial = Material::Create(MaterialParams()
			.SetDebugName("PostTestEdge")
			.SetShader(m_SpotShader)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
	}

	PerspectiveCamera PostTest::RoomCamera(float aspect) const
	{
		PerspectiveCamera camera(45.0f, aspect, 0.1f, 100.0f);
		camera.SetPosition({ 0.5f, 2.0f, 5.0f });
		camera.SetTarget({ 0.0f, 0.8f, -1.0f });
		return camera;
	}

	void PostTest::DrawRoom(Renderer3D& renderer) const
	{
		DirectionalLight sun;
		sun.Direction = { -0.3f, -1.0f, -0.6f };
		sun.Intensity = 0.45f;
		renderer.SubmitLight(sun);
		renderer.SetAmbientLight(glm::vec3(1.0f), 0.35f);

		auto box = [](const glm::vec3& center, const glm::vec3& size) { return glm::scale(glm::translate(glm::mat4(1.0f), center), size); };
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.0f, -0.05f, 0.0f }, { 8.0f, 0.1f, 6.0f }), { 0.8f, 0.8f, 0.8f, 1.0f });
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.0f, 2.0f, -2.0f }, { 8.0f, 4.0f, 0.2f }), k_WallColor);
		renderer.SubmitMesh(renderer.GetBoxMesh(), box({ 0.5f, 0.4f, 0.0f }, glm::vec3(0.8f)), { 0.6f, 0.7f, 0.9f, 1.0f });
		renderer.SubmitMesh(renderer.GetBoxMesh(), box(k_FloatingBox, glm::vec3(0.8f)), { 0.9f, 0.6f, 0.5f, 1.0f });
	}

	void PostTest::DrawRoomInto(Framebuffer* target, const PostProcessSettings& settings, const Fog* fog, const VolumetricFog* haze)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		Framebuffer* previous = Renderer::GetRenderTarget();
		if (target)
			Renderer::SetRenderTarget(target);

		const float aspect = target ? static_cast<float>(target->GetWidth()) / static_cast<float>(target->GetHeight()) : m_AspectRatio;
		const PerspectiveCamera camera = RoomCamera(aspect);
		PostProcessStack& post = Renderer::GetPostProcessStack();
		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(m_ClearColor);
		DrawRoom(renderer);
		if (fog)
			renderer.SetFog(*fog);
		const bool volumetrics = renderer.IsVolumetricsEnabled();
		if (haze)
		{
			renderer.SetVolumetricsEnabled(true);
			renderer.SetVolumetricFog(*haze);
		}
		renderer.EndScene();
		post.End();
		if (haze)
		{
			renderer.ClearVolumetricFog();
			renderer.SetVolumetricsEnabled(volumetrics);
		}

		if (target)
			Renderer::SetRenderTarget(previous);
	}

	void PostTest::DrawScene(Renderer3D& renderer) const
	{
		DirectionalLight sun;
		sun.Direction = { -0.3f, -1.0f, -0.5f };
		sun.Intensity = 0.7f;
		renderer.SubmitLight(sun);
		renderer.SetAmbientLight({ 0.6f, 0.7f, 1.0f }, 0.15f);

		const glm::vec3 lightColors[] = { { 1.0f, 0.5f, 0.2f }, { 0.3f, 0.6f, 1.0f }, { 0.4f, 1.0f, 0.4f } };
		for (int i = 0; i < 3; ++i)
		{
			PointLight light;
			light.Position = { (static_cast<float>(i) - 1.0f) * 3.0f, 1.2f, 1.2f };
			light.Color = lightColors[i];
			light.Intensity = 3.5f;
			light.Range = 5.0f;
			renderer.SubmitLight(light);
		}

		renderer.SubmitMesh(renderer.GetBoxMesh(), glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, -0.05f, 0.0f }), { 14.0f, 0.1f, 8.0f }), { 0.8f, 0.8f, 0.8f, 1.0f });
		for (int i = 0; i < 5; ++i)
		{
			const glm::mat4 pillar = glm::scale(glm::translate(glm::mat4(1.0f), { (static_cast<float>(i) - 2.0f) * 2.0f, 1.0f, -0.5f }), { 0.6f, 2.0f, 0.6f });
			renderer.SubmitMesh(renderer.GetBoxMesh(), pillar, { 0.9f, 0.85f, 0.8f, 1.0f });
		}
		renderer.SubmitMesh(renderer.GetSphereMesh(), glm::scale(glm::translate(glm::mat4(1.0f), { 0.0f, 2.6f, 1.5f }), glm::vec3(0.5f)), { 1.0f, 1.0f, 1.0f, 1.0f }, m_LampMaterial);
	}

	void PostTest::DrawSceneInto(Framebuffer* target, const PostProcessSettings& settings)
	{
		Renderer3D& renderer = Application::Get().GetRenderer3D();
		PostProcessStack& post = Renderer::GetPostProcessStack();

		Framebuffer* previous = Renderer::GetRenderTarget();
		if (target)
			Renderer::SetRenderTarget(target);

		PerspectiveCamera camera = m_Camera;
		if (target)
			camera.SetAspectRatio(static_cast<float>(target->GetWidth()) / static_cast<float>(target->GetHeight()));

		post.Begin(settings, camera.GetProjectionMatrix());
		renderer.BeginScene(camera);
		renderer.Clear(m_ClearColor);
		DrawScene(renderer);
		renderer.EndScene();
		post.End();

		if (target)
			Renderer::SetRenderTarget(previous);
	}

	void PostTest::DrawGradient(Framebuffer* target, const glm::vec3& base, float max, const PostProcessSettings& settings)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);

		post.Begin(settings);
		m_GradientMaterial->SetUniform(glm::vec4(base, max));
		Renderer::Draw(m_GradientMaterial, 3);
		post.End();

		Renderer::SetRenderTarget(previous);
	}

	void PostTest::DrawSpot(Framebuffer* target, const PostProcessSettings& settings, Material* material)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);

		post.Begin(settings);
		Renderer::Draw(material ? material : m_SpotMaterial, 3);
		post.End();

		Renderer::SetRenderTarget(previous);
	}

	void PostTest::DrawDitherCases()
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		PostProcessSettings base = WithOperator(PostProcessSettings(), ToneMapOperator::None);
		base.Tone.Exposure = 0.0f;
		PostProcessSettings dithered = base;
		dithered.Dither.Enabled = true;
		dithered.Dither.Strength = 1.0f;
		PostProcessSettings zero = dithered;
		zero.Dither.Strength = 0.0f;
		PostProcessSettings off = base;
		off.Dither.Enabled = false;
		off.Dither.Strength = 2.0f;
		PostProcessSettings strong = dithered;
		strong.Dither.Strength = 2.0f;

		auto ramp = [&](Framebuffer* target, const PostProcessSettings& settings)
		{
			const uint32_t before = post.GetStatistics().DitheredScenes;
			DrawGradient(target, glm::vec3(1.0f), k_RampLevels / 255.0f, settings);
			return post.GetStatistics().DitheredScenes - before;
		};
		auto patch = [&](Framebuffer* target, float value, const PostProcessSettings& settings)
		{
			const uint32_t before = post.GetStatistics().DitheredScenes;
			m_EdgeMaterial->SetUniform(glm::vec4(1.0f, value, 0.0f, 0.0f));
			DrawSpot(target, settings, m_EdgeMaterial);
			return post.GetStatistics().DitheredScenes - before;
		};

		const uint32_t withOff = ramp(m_RampPlain, base);
		const uint32_t withOn = ramp(m_RampDithered, dithered);
		ramp(m_RampAgain, dithered);
		ramp(m_RampZero, zero);
		const uint32_t withOffStrong = ramp(m_RampOff, off);
		patch(m_EdgeBlack, 0.0f, strong);
		patch(m_EdgeWhite, 1.0f, strong);
		patch(m_EdgeHalf, 0.5f / 255.0f, dithered);
		const uint32_t intoFloat = patch(m_EdgeFloat, 0.5f / 255.0f, dithered);

		Check(withOn == 1 && withOff == 0 && withOffStrong == 0 && intoFloat == 0,
			std::format("Statistics::DitheredScenes counts the dithered scene ({} with it on), not one with it off ({}, {} at strength 2) nor one rendered into an RGBA16F target ({})", withOn, withOff, withOffStrong, intoFloat));
	}

	void PostTest::CheckDither()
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

		readBack(m_RampPlain, [this](const TexturePixels& pixels) { m_RampPlainPixels = pixels.Data; });
		readBack(m_RampOff, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_RampPlainPixels, "Dither.Enabled false adds nothing at any strength: the ramp is byte-identical to the one without it");
		});
		readBack(m_RampDithered, [this](const TexturePixels& pixels)
		{
			m_RampDitherPixels = pixels.Data;
			const size_t expected = static_cast<size_t>(k_RampWidth) * k_RampHeight * 4;
			if (pixels.Data.size() != expected || m_RampPlainPixels.size() != expected)
			{
				Check(false, "the dither ramps read back");
				return;
			}
			auto value = [](const std::vector<uint8_t>& data, uint32_t x, uint32_t y, int channel)
			{
				return static_cast<float>(data[(static_cast<size_t>(y) * k_RampWidth + x) * 4 + channel]);
			};

			size_t plainLevels = 0;
			size_t ditheredLevels = 0;
			for (uint32_t y = 0; y < k_RampHeight; ++y)
			{
				std::bitset<256> plain, dithered;
				for (uint32_t x = 0; x < k_RampWidth; ++x)
				{
					plain.set(static_cast<size_t>(value(m_RampPlainPixels, x, y, 0)));
					dithered.set(static_cast<size_t>(value(pixels.Data, x, y, 0)));
				}
				plainLevels = (std::max)(plainLevels, plain.count());
				ditheredLevels = (std::max)(ditheredLevels, dithered.count());
			}
			Check(plainLevels >= 9 && plainLevels <= 11,
				std::format("the dark 0..{}/255 ramp without dither steps through {} levels a row, at most 11 (the dithered one uses {})", static_cast<int>(k_RampLevels), plainLevels, ditheredLevels));

			int blocks = 0, banded = 0, failing = 0;
			float worstTracked = 0.0f, worstPlain = 0.0f;
			for (uint32_t block = 0; block < k_RampWidth / k_RampBlock; ++block)
			{
				float exact = 0.0f;
				for (uint32_t x = block * k_RampBlock; x < (block + 1) * k_RampBlock; ++x)
					exact += (static_cast<float>(x) + 0.5f) / static_cast<float>(k_RampWidth) * k_RampLevels;
				exact /= static_cast<float>(k_RampBlock);

				for (int channel = 0; channel < 3; ++channel)
				{
					float plainSum = 0.0f, ditherSum = 0.0f;
					for (uint32_t y = 0; y < k_RampHeight; ++y)
					{
						for (uint32_t x = block * k_RampBlock; x < (block + 1) * k_RampBlock; ++x)
						{
							plainSum += value(m_RampPlainPixels, x, y, channel);
							ditherSum += value(pixels.Data, x, y, channel);
						}
					}
					const float samples = static_cast<float>(k_RampBlock * k_RampHeight);
					const float plainError = std::abs(plainSum / samples - exact);
					const float ditherError = std::abs(ditherSum / samples - exact);
					++blocks;
					worstPlain = (std::max)(worstPlain, plainError);
					if (plainError > 0.4f)
					{
						++banded;
						worstTracked = (std::max)(worstTracked, ditherError);
						failing += ditherError > 0.25f ? 1 : 0;
					}
				}
			}
			Check(banded >= 12 && failing == 0,
				std::format("dither removes the banding: where the undithered block mean is off the exact ramp by more than 0.4/255 ({} of {} channel blocks, worst {:.2f}) the dithered mean is within 0.25/255 ({} are not, worst {:.2f})",
					banded, blocks, worstPlain, failing, worstTracked));

			int worst = 0, differing = 0, alphaChanged = 0;
			for (size_t i = 0; i + 3 < expected; i += 4)
			{
				for (int channel = 0; channel < 3; ++channel)
				{
					const int difference = std::abs(static_cast<int>(pixels.Data[i + channel]) - static_cast<int>(m_RampPlainPixels[i + channel]));
					worst = (std::max)(worst, difference);
					differing += difference > 0 ? 1 : 0;
				}
				alphaChanged += pixels.Data[i + 3] != m_RampPlainPixels[i + 3] ? 1 : 0;
			}
			Check(differing > 0 && worst <= 2 && alphaChanged == 0,
				std::format("dither changes the ramp by at most 2/255 a channel and leaves alpha alone ({} channels changed, worst {}/255, {} alpha changed)", differing, worst, alphaChanged));
		});
		readBack(m_RampAgain, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_RampDitherPixels, "two renders with the same dither settings are byte-identical (a static pattern)");
		});
		readBack(m_RampZero, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_RampPlainPixels, "dither at strength 0 gives the undithered bytes exactly");
		});

		readBack(m_EdgeBlack, [this](const TexturePixels& pixels)
		{
			uint32_t off = 0;
			for (size_t i = 0; i + 3 < pixels.Data.size(); i += 4)
				off += (pixels.Data[i] != 0 || pixels.Data[i + 1] != 0 || pixels.Data[i + 2] != 0 || pixels.Data[i + 3] != 255) ? 1 : 0;
			Check(pixels.Data.size() == static_cast<size_t>(k_EdgeSize) * k_EdgeSize * 4 && off == 0,
				std::format("dither at strength 2 leaves flat black exactly 0 ({} of {} pixels moved)", off, k_EdgeSize * k_EdgeSize));
		});
		readBack(m_EdgeWhite, [this](const TexturePixels& pixels)
		{
			uint32_t off = 0;
			for (size_t i = 0; i + 3 < pixels.Data.size(); i += 4)
				off += (pixels.Data[i] != 255 || pixels.Data[i + 1] != 255 || pixels.Data[i + 2] != 255 || pixels.Data[i + 3] != 255) ? 1 : 0;
			Check(pixels.Data.size() == static_cast<size_t>(k_EdgeSize) * k_EdgeSize * 4 && off == 0,
				std::format("dither at strength 2 leaves flat white exactly 255 ({} of {} pixels moved)", off, k_EdgeSize * k_EdgeSize));
		});
		readBack(m_EdgeHalf, [this](const TexturePixels& pixels)
		{
			uint32_t zeros = 0, ones = 0;
			for (size_t i = 0; i + 3 < pixels.Data.size(); i += 4)
			{
				for (int channel = 0; channel < 3; ++channel)
				{
					zeros += pixels.Data[i + channel] == 0 ? 1 : 0;
					ones += pixels.Data[i + channel] == 1 ? 1 : 0;
				}
			}
			Check(zeros > 100 && ones > 100,
				std::format("a flat patch at half a step moves: dither rounds it to 0 in {} channels and to 1 in {}", zeros, ones));
		});
	}

	void PostTest::RunChecks()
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

		const PostProcessSettings defaults = PostProcessSettings();
		const float knee = defaults.Tone.Knee;
		const float white = defaults.Tone.WhitePoint;

		for (int op = 0; op < k_OperatorCount; ++op)
		{
			readBack(m_Strips[op], [this, op, knee, white](const TexturePixels& pixels)
			{
				bool rising = pixels.Width == k_StripWidth;
				for (uint32_t x = 1; x < pixels.Width && rising; ++x)
					rising = pixels.GetPixel(x, 0).r >= pixels.GetPixel(x - 1, 0).r;
				Check(rising, std::format("the {} curve rises from left to right across a 0..{} gradient", k_OperatorNames[op], k_GradientMax));

				float worst = 0.0f;
				bool reachesWhite = true;
				for (uint32_t x = 0; x < pixels.Width; ++x)
				{
					const float input = GradientValue(x, pixels.Width, k_GradientMax);
					const float output = pixels.GetPixel(x, 0).r;
					if (op == static_cast<int>(ToneMapOperator::None))
						worst = (std::max)(worst, std::abs(output - (std::min)(input, 1.0f)));
					else if (op == static_cast<int>(ToneMapOperator::Soft))
					{
						if (input <= knee)
							worst = (std::max)(worst, std::abs(output - input));
						else if (input >= white)
							reachesWhite = reachesWhite && output == 1.0f;
					}
				}

				if (op == static_cast<int>(ToneMapOperator::None))
					Check(worst <= 1.01f / 255.0f, std::format("None is the identity up to 1 and clips past it (worst {:.4f})", worst));
				else if (op == static_cast<int>(ToneMapOperator::Soft))
				{
					Check(worst <= 1.01f / 255.0f, std::format("Soft is the identity up to its knee {} (worst {:.4f}, at most 1/255)", knee, worst));
					Check(reachesWhite, std::format("Soft maps its white point {} and anything brighter to 1", white));
				}
			});
		}

		readBack(m_HueStrip, [this, knee](const TexturePixels& pixels)
		{
			float worst = 0.0f;
			for (uint32_t x = 0; x < pixels.Width; ++x)
			{
				const glm::vec4 color = pixels.GetPixel(x, 0);
				const float input = GradientValue(x, pixels.Width, k_GradientMax);
				if (input <= knee || color.r < 0.5f)
					continue;
				worst = (std::max)({ worst, std::abs(color.g / color.r - 0.5f), std::abs(color.b / color.r - 0.25f) });
			}
			Check(worst < 0.015f, std::format("Soft keeps an overbright (1, 0.5, 0.25) gradient's hue (worst ratio error {:.4f})", worst));
		});

		readBack(m_FlatPlain, [this](const TexturePixels& pixels) { m_FlatPlainPixels = pixels.Data; });
		readBack(m_FlatBloom, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_FlatPlainPixels, "bloom adds nothing to a gradient that stays inside 0..1 (the default threshold is 1)");
		});
		readBack(m_SpotPlain, [this](const TexturePixels& pixels)
		{
			const float outside = pixels.GetPixel(k_SpotSize / 2 + 12, k_SpotSize / 2).r;
			const float inside = pixels.GetPixel(k_SpotSize / 2, k_SpotSize / 2).r;
			Check(outside == 0.0f && inside == 1.0f, std::format("without bloom a square at 8 stays inside its edge ({:.3f} 8 px outside, {:.3f} inside)", outside, inside));
		});
		readBack(m_SpotBloom, [this](const TexturePixels& pixels)
		{
			const float nearGlow = pixels.GetPixel(k_SpotSize / 2 + 8, k_SpotSize / 2).r;
			const float farGlow = pixels.GetPixel(k_SpotSize / 2 + 12, k_SpotSize / 2).r;
			const float left = pixels.GetPixel(k_SpotSize / 2 - 13, k_SpotSize / 2).r;
			Check(nearGlow > 0.0f && farGlow > 0.0f && nearGlow >= farGlow && std::abs(farGlow - left) <= 2.0f / 255.0f,
				std::format("with bloom a square at 8 glows past its edge, fading with distance and alike on both sides ({:.3f} 4 px out, {:.3f} 8 px out, {:.3f} on the left)", nearGlow, farGlow, left));
		});

		readBack(m_InfiniteSpot, [this](const TexturePixels& pixels)
		{
			const float inside = pixels.GetPixel(k_SpotSize / 2, k_SpotSize / 2).r;
			const float nearGlow = pixels.GetPixel(k_SpotSize / 2 + 8, k_SpotSize / 2).r;
			Check(inside == 1.0f && nearGlow > 0.5f,
				std::format("a square past half floats' range (+Inf in the scene target) still maps to white and glows, not to NaN ({:.3f} inside, {:.3f} 4 px out)", inside, nearGlow));
		});

		readBack(m_SceneOff, [this](const TexturePixels& pixels) { m_SceneOffPixels = pixels.Data; });
		readBack(m_SceneNone, [this](const TexturePixels& pixels)
		{
			int worst = 0;
			uint32_t differing = 0;
			const size_t count = (std::min)(pixels.Data.size(), m_SceneOffPixels.size());
			for (size_t i = 0; i < count; ++i)
			{
				const int difference = std::abs(static_cast<int>(pixels.Data[i]) - static_cast<int>(m_SceneOffPixels[i]));
				worst = (std::max)(worst, difference);
				differing += difference > 0 ? 1 : 0;
			}
			Check(count > 0 && count == m_SceneOffPixels.size() && worst <= 1,
				std::format("the scene through the chain with None is within 1/255 of the scene without it (worst {}/255, {} channels differ)", worst, differing));
		});
		readBack(m_SceneDisabled, [this](const TexturePixels& pixels)
		{
			Check(!pixels.Data.empty() && pixels.Data == m_SceneOffPixels, "a Begin with the chain disabled draws exactly what drawing without it does");
		});

		readBack(m_RoomFogged, [this](const TexturePixels& pixels) { m_RoomFoggedPixels = pixels.Data; });
		readBack(m_RoomFoggedOccluded, [this](const TexturePixels& pixels)
		{
			int worst = 0;
			const size_t count = (std::min)(pixels.Data.size(), m_RoomFoggedPixels.size());
			for (size_t i = 0; i < count; ++i)
				worst = (std::max)(worst, std::abs(static_cast<int>(pixels.Data[i]) - static_cast<int>(m_RoomFoggedPixels[i])));
			Check(count > 0 && count == m_RoomFoggedPixels.size() && worst <= 2,
				std::format("ambient occlusion draws nothing into a room wholly fogged (worst {}/255 against the room without it)", worst));
		});
		readBack(m_RoomHazed, [this](const TexturePixels& pixels) { m_RoomHazedPixels = pixels.Data; });
		readBack(m_RoomHazedOccluded, [this](const TexturePixels& pixels)
		{
			int worst = 0;
			const size_t count = (std::min)(pixels.Data.size(), m_RoomHazedPixels.size());
			for (size_t i = 0; i < count; ++i)
				worst = (std::max)(worst, std::abs(static_cast<int>(pixels.Data[i]) - static_cast<int>(m_RoomHazedPixels[i])));
			Check(count > 0 && count == m_RoomHazedPixels.size() && worst <= 2,
				std::format("ambient occlusion leaves the in-scattered light of a froxel fog no surface shows through alone (worst {}/255 against the room without it)", worst));
		});

		const glm::mat4 room = RoomCamera(static_cast<float>(k_SceneWidth) / static_cast<float>(k_SceneHeight)).GetViewProjectionMatrix();
		const glm::ivec2 open = ToPixel(room, k_RoomFloorOpen, k_SceneWidth, k_SceneHeight);
		const glm::ivec2 crease = ToPixel(room, k_RoomCrease, k_SceneWidth, k_SceneHeight);
		const glm::ivec2 boxCenter = ToPixel(room, k_FloatingBox, k_SceneWidth, k_SceneHeight);
		const int wallStart = ToPixel(room, k_RoomWallFar, k_SceneWidth, k_SceneHeight).x;
		const glm::ivec2 restingFace = ToPixel(room, k_RestingBoxFace, k_SceneWidth, k_SceneHeight);
		const int restingEdge = ToPixel(room, k_RestingBoxEdge, k_SceneWidth, k_SceneHeight).x;
		readBack(m_RoomPlain, [this](const TexturePixels& pixels) { m_RoomPlainPixels = pixels.Data; });
		readBack(m_RoomOccluded, [this, open, crease, boxCenter, wallStart, restingFace, restingEdge](const TexturePixels& pixels)
		{
			if (pixels.Data.size() != m_RoomPlainPixels.size() || pixels.Data.empty())
			{
				Check(false, "the ambient occlusion room reads back");
				return;
			}

			const glm::vec4 openOn = PixelAt(pixels.Data, k_SceneWidth, open);
			const glm::vec4 openOff = PixelAt(m_RoomPlainPixels, k_SceneWidth, open);
			Check(glm::all(glm::lessThanEqual(glm::abs(openOn - openOff), glm::vec4(2.01f / 255.0f))),
				std::format("ambient occlusion leaves the open floor alone ({:.3f} against {:.3f})", openOn.g, openOff.g));

			const glm::vec4 creaseOn = PixelAt(pixels.Data, k_SceneWidth, crease);
			const glm::vec4 creaseOff = PixelAt(m_RoomPlainPixels, k_SceneWidth, crease);
			Check(creaseOn.g < 0.95f * creaseOff.g, std::format("ambient occlusion darkens the crease where floor meets wall ({:.3f} against {:.3f})", creaseOn.g, creaseOff.g));

			// Along the floating box's row, every pixel that shows the wall in the plain frame, right up to
			// the box's silhouette.
			const glm::vec4 wallReference = PixelAt(m_RoomPlainPixels, k_SceneWidth, { wallStart, boxCenter.y });
			int wallPixels = 0, darkened = 0;
			for (int x = wallStart; x < boxCenter.x; ++x)
			{
				const glm::vec4 off = PixelAt(m_RoomPlainPixels, k_SceneWidth, { x, boxCenter.y });
				if (glm::any(glm::greaterThan(glm::abs(off - wallReference), glm::vec4(4.0f / 255.0f))))
					break;
				++wallPixels;
				const glm::vec4 on = PixelAt(pixels.Data, k_SceneWidth, { x, boxCenter.y });
				darkened += on.g < off.g - 2.01f / 255.0f ? 1 : 0;
			}
			Check(wallPixels > 10 && darkened == 0,
				std::format("no halo: the wall beside a box floating before it isn't darkened, up to its silhouette ({} of {} pixels darker)", darkened, wallPixels));

			// The resting box's front face meets the floor beside the box on screen at its left edge; the
			// floor there is darkened by the box, the face at that height evenly. The face's first pixel
			// in the plain frame must darken no more than one well inside it.
			const glm::vec4 faceReference = PixelAt(m_RoomPlainPixels, k_SceneWidth, restingFace);
			int edge = -1;
			for (int x = restingEdge - 6; x <= restingFace.x; ++x)
			{
				if (glm::all(glm::lessThanEqual(glm::abs(PixelAt(m_RoomPlainPixels, k_SceneWidth, { x, restingFace.y }) - faceReference), glm::vec4(4.0f / 255.0f))))
				{
					edge = x;
					break;
				}
			}
			if (edge < 0 || edge + 6 > restingFace.x)
			{
				Check(false, "the resting box's front face is found along its row");
				return;
			}
			auto ratio = [this, &pixels, restingFace](int x)
			{
				const float off = PixelAt(m_RoomPlainPixels, k_SceneWidth, { x, restingFace.y }).g;
				return off > 0.0f ? PixelAt(pixels.Data, k_SceneWidth, { x, restingFace.y }).g / off : 1.0f;
			};
			const float atEdge = ratio(edge);
			const float inside = ratio(edge + 6);
			Check(atEdge >= inside - 0.03f,
				std::format("no bleed: the floor's contact darkness doesn't reach across the resting box's silhouette ({:.3f} of the plain frame at its edge, {:.3f} inside)", atEdge, inside));
		});

		// Two Begins of one size in one frame, bloom on in one and off in the other, each get a scene
		// target of their own.
		{
			PostProcessStack& post = Renderer::GetPostProcessStack();
			PostProcessSettings bloomed = WithOperator(defaults, ToneMapOperator::None);
			bloomed.Bloom.Enabled = true;
			const PostProcessSettings plain = WithOperator(defaults, ToneMapOperator::None);
			Framebuffer* targets[2] = {};
			for (int i = 0; i < 2; ++i)
			{
				Framebuffer* previous = Renderer::GetRenderTarget();
				Renderer::SetRenderTarget(m_SpotPlain);
				post.Begin(i == 0 ? bloomed : plain);
				targets[i] = post.GetSceneTarget();
				Renderer::Draw(m_SpotMaterial, 3);
				post.End();
				Renderer::SetRenderTarget(previous);
			}
			Check(targets[0] && targets[1] && targets[0] != targets[1], "two post-processed scenes of one size in a frame each get their own scene target");
		}

		// A red box through the chain, then, without it and without a clear, a green wall behind it: the
		// box's depth reached the caller's depth, so the wall shows only around the box.
		{
			Renderer3D& renderer = Application::Get().GetRenderer3D();
			PostProcessStack& post = Renderer::GetPostProcessStack();
			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer::SetRenderTarget(m_DepthTarget);
			Renderer::Clear(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
			PerspectiveCamera camera(45.0f, 1.0f, 0.1f, 100.0f);
			camera.SetPosition({ 0.0f, 0.0f, 5.0f });
			camera.SetTarget({ 0.0f, 0.0f, 0.0f });
			auto box = [](const glm::vec3& center, const glm::vec3& size) { return glm::scale(glm::translate(glm::mat4(1.0f), center), size); };

			post.Begin(WithOperator(defaults, ToneMapOperator::None), camera.GetProjectionMatrix());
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
		readBack(m_DepthTarget, [this](const TexturePixels& pixels)
		{
			const glm::vec4 center = PixelAt(pixels.Data, k_SplitSize, { static_cast<int>(k_SplitSize / 2), static_cast<int>(k_SplitSize / 2) });
			const glm::vec4 corner = PixelAt(pixels.Data, k_SplitSize, { 2, 2 });
			Check(center.r > 0.9f && center.g < 0.1f && corner.g > 0.9f,
				std::format("a 3D draw after a post-processed scene depth-tests against it: the box stays in front (centre {:.2f}, {:.2f}), the wall fills the rest (corner green {:.2f})", center.r, center.g, corner.g));
		});

		// Split screen: the chain inside the right half's viewport tone-maps into that half alone and
		// leaves the viewport set.
		{
			PostProcessStack& post = Renderer::GetPostProcessStack();
			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer::SetRenderTarget(m_SplitTarget);
			Renderer::Clear(glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
			const Viewport half{ static_cast<float>(k_SplitSize), 0.0f, static_cast<float>(k_SplitSize), static_cast<float>(k_SplitSize) };
			Renderer::SetViewport(half);
			post.Begin(WithOperator(defaults, ToneMapOperator::None));
			const uint32_t sceneWidth = post.GetSceneTarget() ? post.GetSceneTarget()->GetWidth() : 0;
			Renderer::Draw(m_SpotMaterial, 3);
			post.End();
			const std::optional<Viewport> kept = Renderer::GetViewport();
			Renderer::SetRenderTarget(previous);
			Check(sceneWidth == k_SplitSize && kept && kept->X == half.X && kept->Width == half.Width,
				std::format("the chain inside a viewport renders at the viewport's size ({} px wide) and keeps the viewport", sceneWidth));
		}
		readBack(m_SplitTarget, [this](const TexturePixels& pixels)
		{
			const glm::vec4 left = PixelAt(pixels.Data, 2 * k_SplitSize, { static_cast<int>(k_SplitSize / 2), static_cast<int>(k_SplitSize / 2) });
			const glm::vec4 spot = PixelAt(pixels.Data, 2 * k_SplitSize, { static_cast<int>(k_SplitSize + k_SplitSize / 2), static_cast<int>(k_SplitSize / 2) });
			const glm::vec4 corner = PixelAt(pixels.Data, 2 * k_SplitSize, { static_cast<int>(k_SplitSize + 2), 2 });
			Check(left.b > 0.99f && left.r < 0.01f && spot.r > 0.99f && corner.r < 0.01f && corner.b < 0.01f,
				std::format("and tone-maps into the viewport alone: the left half stays clear (blue {:.2f}), the right shows the scene (spot {:.2f}, corner {:.2f})", left.b, spot.r, corner.b));
		});
	}

	void PostTest::Update(float deltaTime)
	{
		const bool runChecks = !m_ChecksDone && !Renderer::IsFrameSkipped();
		if (runChecks)
		{
			m_ChecksDone = true;

			PostProcessSettings disabled;
			disabled.Enabled = false;
			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer::SetRenderTarget(m_SceneOff);
			{
				Renderer3D& renderer = Application::Get().GetRenderer3D();
				PerspectiveCamera camera = m_Camera;
				camera.SetAspectRatio(static_cast<float>(k_SceneWidth) / static_cast<float>(k_SceneHeight));
				renderer.BeginScene(camera);
				renderer.Clear(m_ClearColor);
				DrawScene(renderer);
				renderer.EndScene();
			}
			Renderer::SetRenderTarget(previous);
			DrawSceneInto(m_SceneNone, WithOperator(PostProcessSettings(), ToneMapOperator::None));
			DrawSceneInto(m_SceneDisabled, disabled);

			PostProcessSettings plain = WithOperator(PostProcessSettings(), ToneMapOperator::Soft);
			PostProcessSettings bloom = plain;
			bloom.Bloom.Enabled = true;
			DrawGradient(m_FlatPlain, glm::vec3(1.0f), 1.0f, plain);
			DrawGradient(m_FlatBloom, glm::vec3(1.0f), 1.0f, bloom);
			DrawSpot(m_SpotPlain, plain);
			DrawSpot(m_SpotBloom, bloom);
			DrawSpot(m_InfiniteSpot, bloom, m_InfiniteSpotMaterial);

			PostProcessSettings roomPlain = WithOperator(PostProcessSettings(), ToneMapOperator::None);
			PostProcessSettings roomOccluded = roomPlain;
			roomOccluded.AmbientOcclusion.Enabled = true;
			DrawRoomInto(m_RoomPlain, roomPlain);
			DrawRoomInto(m_RoomOccluded, roomOccluded);

			// Every surface of the room is past End, so it is the fog's colour alone.
			Fog fog;
			fog.Color = glm::vec3(0.5f);
			fog.Start = 0.5f;
			fog.End = 1.0f;
			DrawRoomInto(m_RoomFogged, roomPlain, &fog);
			DrawRoomInto(m_RoomFoggedOccluded, roomOccluded, &fog);

			// Transmittance e^-60 at the nearest surface: the room is the volume's in-scatter alone.
			VolumetricFog haze;
			haze.Density = 20.0f;
			haze.Anisotropy = 0.0f;
			haze.Temporal = false;
			DrawRoomInto(m_RoomHazed, roomPlain, nullptr, &haze);
			DrawRoomInto(m_RoomHazedOccluded, roomOccluded, nullptr, &haze);

			DrawDitherCases();
		}

		if (m_ShowRoom)
			DrawRoomInto(nullptr, m_Settings);
		else
			DrawSceneInto(nullptr, m_Settings);

		// The strips take the panel's exposure, knee and white point; the checks above them run on the
		// defaults, on the first frame.
		const PostProcessSettings stripSettings = runChecks ? PostProcessSettings() : m_Settings;
		for (int op = 0; op < k_OperatorCount; ++op)
			DrawGradient(m_Strips[op], glm::vec3(1.0f), k_GradientMax, WithOperator(stripSettings, static_cast<ToneMapOperator>(op)));
		DrawGradient(m_HueStrip, { 1.0f, 0.5f, 0.25f }, k_GradientMax, WithOperator(stripSettings, ToneMapOperator::Soft));

		if (runChecks)
		{
			RunChecks();
			CheckDither();
		}

		Renderer2D& renderer2D = Application::Get().GetRenderer2D();
		renderer2D.BeginScene(glm::ortho(-m_AspectRatio, m_AspectRatio, -1.0f, 1.0f, -1.0f, 1.0f));
		for (int i = 0; i <= k_OperatorCount; ++i)
		{
			Texture* strip = (i < k_OperatorCount ? m_Strips[i] : m_HueStrip)->GetAttachment(0);
			renderer2D.DrawQuad({ 0.0f, -0.62f - 0.075f * static_cast<float>(i) }, { 1.6f * m_AspectRatio, 0.06f }, strip);
		}
		for (int i = 0; i < 2; ++i)
			renderer2D.DrawQuad({ 0.0f, 0.93f - 0.075f * static_cast<float>(i) }, { 1.0f, 0.06f }, (i == 0 ? m_RampPlain : m_RampDithered)->GetAttachment(0));
		renderer2D.EndScene();
	}

	void PostTest::Cleanup()
	{
		m_Alive.reset();

		for (Framebuffer*& strip : m_Strips)
			DestroyAndDelete(strip);
		DestroyAndDelete(m_HueStrip);
		DestroyAndDelete(m_SceneOff);
		DestroyAndDelete(m_SceneNone);
		DestroyAndDelete(m_SceneDisabled);
		DestroyAndDelete(m_RoomPlain);
		DestroyAndDelete(m_RoomOccluded);
		DestroyAndDelete(m_RoomFogged);
		DestroyAndDelete(m_RoomFoggedOccluded);
		DestroyAndDelete(m_RoomHazed);
		DestroyAndDelete(m_RoomHazedOccluded);
		m_RoomFoggedPixels.clear();
		m_RoomHazedPixels.clear();
		DestroyAndDelete(m_SplitTarget);
		DestroyAndDelete(m_DepthTarget);
		m_RoomPlainPixels.clear();
		DestroyAndDelete(m_RampPlain);
		DestroyAndDelete(m_RampDithered);
		DestroyAndDelete(m_RampAgain);
		DestroyAndDelete(m_RampZero);
		DestroyAndDelete(m_RampOff);
		DestroyAndDelete(m_EdgeBlack);
		DestroyAndDelete(m_EdgeWhite);
		DestroyAndDelete(m_EdgeHalf);
		DestroyAndDelete(m_EdgeFloat);
		DestroyAndDelete(m_EdgeMaterial);
		m_RampPlainPixels.clear();
		m_RampDitherPixels.clear();
		DestroyAndDelete(m_GradientMaterial);
		DestroyAndDelete(m_GradientShader);
		DestroyAndDelete(m_FlatBloom);
		DestroyAndDelete(m_FlatPlain);
		DestroyAndDelete(m_SpotBloom);
		DestroyAndDelete(m_SpotPlain);
		DestroyAndDelete(m_SpotMaterial);
		DestroyAndDelete(m_InfiniteSpotMaterial);
		DestroyAndDelete(m_InfiniteSpot);
		DestroyAndDelete(m_SpotShader);
		m_FlatPlainPixels.clear();
		delete m_LampMaterial;
		m_LampMaterial = nullptr;
		m_SceneOffPixels.clear();
		m_Checks.clear();
	}

	void PostTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
		m_Camera.SetAspectRatio(m_AspectRatio);
	}

	void PostTest::ImGuiRender()
	{
		ImGui::Checkbox("Post chain", &m_Settings.Enabled);

		int op = static_cast<int>(m_Settings.Tone.Operator);
		ImGui::Combo("Operator", &op, k_OperatorNames, k_OperatorCount);
		m_Settings.Tone.Operator = static_cast<ToneMapOperator>(op);
		ImGui::SliderFloat("Exposure (EV)", &m_Settings.Tone.Exposure, -4.0f, 4.0f);
		ImGui::SliderFloat("Knee", &m_Settings.Tone.Knee, 0.0f, 0.99f);
		ImGui::SliderFloat("White point", &m_Settings.Tone.WhitePoint, 1.0f, 16.0f);
		ImGui::Checkbox("Bloom", &m_Settings.Bloom.Enabled);
		ImGui::SliderFloat("Bloom intensity", &m_Settings.Bloom.Intensity, 0.0f, 2.0f);
		ImGui::SliderFloat("Bloom threshold", &m_Settings.Bloom.Threshold, 0.0f, 4.0f);
		ImGui::SliderFloat("Bloom knee", &m_Settings.Bloom.Knee, 0.0f, 1.0f);
		ImGui::SliderFloat("Bloom radius", &m_Settings.Bloom.Radius, 0.0f, 4.0f);
		ImGui::Checkbox("Dither", &m_Settings.Dither.Enabled);
		ImGui::SliderFloat("Dither strength", &m_Settings.Dither.Strength, 0.0f, 2.0f);
		ImGui::Checkbox("Room (for ambient occlusion)", &m_ShowRoom);
		ImGui::Checkbox("Ambient occlusion", &m_Settings.AmbientOcclusion.Enabled);
		ImGui::SliderFloat("AO radius", &m_Settings.AmbientOcclusion.Radius, 0.05f, 2.0f);
		ImGui::SliderFloat("AO intensity", &m_Settings.AmbientOcclusion.Intensity, 0.0f, 4.0f);
		ImGui::SliderFloat("AO power", &m_Settings.AmbientOcclusion.Power, 0.5f, 4.0f);
		ImGui::SliderFloat("AO bias", &m_Settings.AmbientOcclusion.Bias, 0.0f, 0.2f);
		ImGui::Checkbox("AO at half resolution", &m_Settings.AmbientOcclusion.HalfResolution);
		ImGui::TextWrapped("Strips, top to bottom: None, Soft, ACES and Neutral on a white 0..8 gradient, then Soft on (1, 0.5, 0.25).");
		ImGui::TextWrapped("Top of the viewport: a 0..10/255 ramp, undithered over dithered (from the checks, the panel doesn't change them).");

		const PostProcessStack::Statistics& stats = Renderer::GetPostProcessStack().GetStatistics();
		ImGui::Text("Chain: %u scenes last frame, %u dithered, %u targets, %.1f MB", stats.Scenes, stats.DitheredScenes, stats.SceneTargets, static_cast<double>(stats.TargetBytes) / (1024.0 * 1024.0));

		GraphicsTest::ImGuiRender();

		ImGui::Separator();
		for (const CheckResult& check : m_Checks)
		{
			const ImVec4 color = check.Passed ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
			ImGui::TextColored(color, "%s %s", check.Passed ? "[PASS]" : "[FAIL]", check.Name.c_str());
		}
	}

}
