#include "ColourGradingTest.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>

namespace Dingo
{

	namespace
	{
		constexpr const char* k_PatchShaderSource = R"(
#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
layout(location = 0) in vec2 v_TexCoord;
layout(std140, binding = 0) uniform PatchData { vec4 Patches[8]; };
layout(location = 0) out vec4 o_Color;
void main() { o_Color = vec4(Patches[clamp(int(v_TexCoord.x * 8.0), 0, 7)].rgb, 1.0); }
)";

		// Top half a grey ramp from 0 to 1.5, bottom half the test's eight patches.
		constexpr const char* k_ChartShaderSource = R"(
#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
layout(location = 0) in vec2 v_TexCoord;
layout(std140, binding = 0) uniform PatchData { vec4 Patches[8]; };
layout(location = 0) out vec4 o_Color;
void main()
{
	vec3 color = v_TexCoord.y < 0.5 ? vec3(v_TexCoord.x * 1.5) : Patches[clamp(int(v_TexCoord.x * 8.0), 0, 7)].rgb;
	o_Color = vec4(color, 1.0);
}
)";

		constexpr uint32_t k_Columns = 8;
		constexpr uint32_t k_ColumnWidth = 16;
		constexpr uint32_t k_Width = k_Columns * k_ColumnWidth;
		constexpr uint32_t k_Height = 16;
		constexpr float k_Step = 1.0f / 255.0f;

		enum Patch { Grey02, Grey046, Grey07, Grey06, Grey03, Black, White, Orange };

		struct PatchData
		{
			glm::vec4 Patches[k_Columns];
		};

		PatchData MakePatches(float scale)
		{
			const glm::vec3 colours[k_Columns] = {
				glm::vec3(0.2f), glm::vec3(0.46f), glm::vec3(0.7f), glm::vec3(0.6f), glm::vec3(0.3f),
				glm::vec3(0.0f), glm::vec3(1.0f), glm::vec3(0.6f, 0.3f, 0.1f)
			};
			PatchData data;
			for (uint32_t i = 0; i < k_Columns; ++i)
				data.Patches[i] = glm::vec4(colours[i] * scale, 1.0f);
			return data;
		}

		const char* k_PresetNames[] = { "Off", "Neutral", "Warm", "Cool", "Desaturated", "Contrast", "Lift/gamma/gain", "Faded", "LUT identity", "LUT invert", "LUT invert at 0.5" };
		const char* k_PresetFlags[] = { "off", "neutral", "warm", "cool", "desat", "contrast", "lgg", "faded", "lut-identity", "lut-invert", "lut-half" };
		constexpr int k_PresetCount = static_cast<int>(sizeof(k_PresetNames) / sizeof(k_PresetNames[0]));

		Framebuffer* MakeTarget(const char* name, uint32_t width, uint32_t height)
		{
			return Framebuffer::Create(FramebufferParams()
				.SetDebugName(name)
				.SetWidth(static_cast<int32_t>(width))
				.SetHeight(static_cast<int32_t>(height))
				.SetEnableDepth(false)
				.AddAttachment({ TextureFormat::RGBA8_UNORM }));
		}

		PostProcessSettings Chain(ToneMapOperator op = ToneMapOperator::None)
		{
			PostProcessSettings settings;
			settings.Enabled = true;
			settings.Tone.Operator = op;
			settings.Tone.Exposure = 0.0f;
			return settings;
		}

		PostProcessSettings Graded(void (*edit)(ColourGradeSettings&), ToneMapOperator op = ToneMapOperator::None)
		{
			PostProcessSettings settings = Chain(op);
			settings.Grade.Enabled = true;
			edit(settings.Grade);
			return settings;
		}

		glm::vec3 At(const std::vector<uint8_t>& pixels, uint32_t width, uint32_t x, uint32_t y)
		{
			const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
			if (offset + 3 >= pixels.size())
				return glm::vec3(-1.0f);
			return glm::vec3(pixels[offset], pixels[offset + 1], pixels[offset + 2]) / 255.0f;
		}

		glm::vec3 Column(const std::vector<uint8_t>& pixels, uint32_t column, uint32_t row = k_Height / 2)
		{
			return At(pixels, k_Width, column * k_ColumnWidth + k_ColumnWidth / 2, row);
		}

		float MaxDifference(const glm::vec3& a, const glm::vec3& b)
		{
			const glm::vec3 d = glm::abs(a - b);
			return (std::max)({ d.r, d.g, d.b });
		}

		std::string Rgb(const glm::vec3& c)
		{
			return std::format("({:.3f}, {:.3f}, {:.3f})", c.r, c.g, c.b);
		}
	}

	void ColourGradingTest::Initialize()
	{
		m_Checks.clear();
		m_ChecksStage = 0;
		m_Alive = std::make_shared<int>(0);
		m_Pending = 0;

		m_PatchShader = Shader::CreateFromSource("ColourGradingPatches", k_PatchShaderSource);
		m_PatchMaterial = Material::Create(MaterialParams()
			.SetDebugName("ColourGradingPatches")
			.SetShader(m_PatchShader)
			.SetUniformWritesPerFrame(32)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
		m_ChartShader = Shader::CreateFromSource("ColourGradingChart", k_ChartShaderSource);
		m_ChartMaterial = Material::Create(MaterialParams()
			.SetDebugName("ColourGradingChart")
			.SetShader(m_ChartShader)
			.SetCullMode(CullMode::None)
			.SetDepthTest(false)
			.SetDepthWrite(false)
			.SetBlendMode(BlendMode::Opaque));
		m_ChartMaterial->SetUniform(MakePatches(1.0f));

		m_IdentityCube = Texture::CreateColourLutFromFile("assets/lut/identity17.cube", "ColourGradingTest identity cube");
		m_InvertCube = Texture::CreateColourLutFromFile("assets/lut/invert17.cube", "ColourGradingTest invert cube");
		m_IdentityStrip = Texture::CreateColourLutFromFile("assets/lut/identity32-strip.png", "ColourGradingTest identity strip");
		const uint32_t grey = 0xFF808080;
		m_Flat2D = Texture::CreateFromData(1, 1, &grey, TextureFormat::RGBA8_UNORM, "ColourGradingTest 2D as LUT");

		LoadAssetLut();

		for (int i = 0; i < TargetCount; ++i)
			m_Targets[i] = MakeTarget(std::format("ColourGradingTest strip {}", i).c_str(), k_Width, i == Split ? 2 * k_Height : k_Height);

		m_Preset = 2;
		const ApplicationCommandLineArgs& args = Application::Get().GetCommandLineArgs();
		if (auto grade = args.Get("grade"))
		{
			for (int i = 0; i < k_PresetCount; ++i)
			{
				if (*grade == k_PresetFlags[i])
					m_Preset = i;
			}
		}
		ApplyPreset(m_Preset);
	}

	void ColourGradingTest::ApplyPreset(int preset)
	{
		m_Settings = Chain(ToneMapOperator::Soft);
		ColourGradeSettings& grade = m_Settings.Grade;
		grade.Enabled = preset != 0;
		switch (preset)
		{
		case 2: grade.Temperature = 0.5f; grade.Tint = 0.1f; break;
		case 3: grade.Temperature = -0.5f; break;
		case 4: grade.Saturation = 0.3f; break;
		case 5: grade.Contrast = 1.5f; break;
		case 6: grade.Lift = glm::vec3(0.05f, 0.0f, 0.08f); grade.Gamma = glm::vec3(1.2f); grade.Gain = glm::vec3(1.1f, 1.0f, 0.9f); break;
		case 7: grade.Lift = glm::vec3(0.1f); grade.Contrast = 0.8f; grade.Saturation = 0.7f; break;
		case 8: grade.Lut = m_IdentityCube; break;
		case 9: grade.Lut = m_InvertCube; break;
		case 10: grade.Lut = m_InvertCube; grade.LutStrength = 0.5f; break;
		default: break;
		}
	}

	void ColourGradingTest::DrawStrip(Framebuffer* target, const PostProcessSettings& settings, float scale)
	{
		PostProcessStack& post = Renderer::GetPostProcessStack();
		Framebuffer* previous = Renderer::GetRenderTarget();
		Renderer::SetRenderTarget(target);

		post.Begin(settings);
		m_PatchMaterial->SetUniform(MakePatches(scale));
		Renderer::Draw(m_PatchMaterial, 3);
		post.End();

		Renderer::SetRenderTarget(previous);
	}

	uint32_t ColourGradingTest::GradedScenes(Framebuffer* target, const PostProcessSettings& settings)
	{
		const PostProcessStack& post = Renderer::GetPostProcessStack();
		const uint32_t before = post.GetStatistics().ColourGradedScenes;
		DrawStrip(target, settings);
		return post.GetStatistics().ColourGradedScenes - before;
	}

	void ColourGradingTest::RunChecks()
	{
		PostProcessSettings offFields = Chain();
		offFields.Grade.Contrast = 2.0f;
		offFields.Grade.Temperature = 1.0f;
		offFields.Grade.Lift = glm::vec3(0.2f);
		PostProcessSettings neutral = Chain();
		neutral.Grade.Enabled = true;
		const PostProcessSettings warm = Graded([](ColourGradeSettings& g) { g.Temperature = 1.0f; });

		m_GradedPlain = GradedScenes(m_Targets[Plain], Chain());
		m_GradedOff = GradedScenes(m_Targets[OffFields], offFields);
		m_GradedNeutral = GradedScenes(m_Targets[Neutral], neutral);
		m_GradedWarm = GradedScenes(m_Targets[Warm], warm);
		DrawStrip(m_Targets[Desaturated], Graded([](ColourGradeSettings& g) { g.Saturation = 0.0f; }));
		DrawStrip(m_Targets[Contrast], Graded([](ColourGradeSettings& g) { g.Contrast = 1.5f; }));
		DrawStrip(m_Targets[Cool], Graded([](ColourGradeSettings& g) { g.Temperature = -1.0f; }));
		DrawStrip(m_Targets[Magenta], Graded([](ColourGradeSettings& g) { g.Tint = 1.0f; }));
		DrawStrip(m_Targets[GainSoft], Graded([](ColourGradeSettings& g) { g.Gain = glm::vec3(2.0f); }, ToneMapOperator::Soft));
		DrawStrip(m_Targets[DoubledSoft], Chain(ToneMapOperator::Soft), 2.0f);
		DrawStrip(m_Targets[Lift], Graded([](ColourGradeSettings& g) { g.Lift = glm::vec3(0.1f); }));
		DrawStrip(m_Targets[Gamma], Graded([](ColourGradeSettings& g) { g.Gamma = glm::vec3(2.0f); }));

		PostProcessSettings fxaa = warm;
		fxaa.AntiAliasing.Mode = AntiAliasingMode::FXAA;
		DrawStrip(m_Targets[Fxaa], fxaa);

		{
			Framebuffer* previous = Renderer::GetRenderTarget();
			Renderer::SetRenderTarget(m_Targets[Split]);
			Renderer::Clear(glm::vec4(0.0f, 0.0f, 1.0f, 1.0f));
			Renderer::SetViewport(Viewport{ 0.0f, 0.0f, static_cast<float>(k_Width), static_cast<float>(k_Height) });
			PostProcessStack& post = Renderer::GetPostProcessStack();
			post.Begin(warm);
			m_PatchMaterial->SetUniform(MakePatches(1.0f));
			Renderer::Draw(m_PatchMaterial, 3);
			post.End();
			Renderer::SetRenderTarget(previous);
		}

		const auto withLut = [](Texture* lut, float strength = 1.0f, ToneMapOperator op = ToneMapOperator::None)
		{
			PostProcessSettings settings = Chain(op);
			settings.Grade.Enabled = true;
			settings.Grade.Lut = lut;
			settings.Grade.LutStrength = strength;
			return settings;
		};
		const PostProcessStack& stats = Renderer::GetPostProcessStack();
		DrawStrip(m_Targets[LutIdentityCube], withLut(m_IdentityCube));
		m_LutSize = stats.GetStatistics().LutSize;
		m_LutBytes = stats.GetStatistics().LutBytes;
		DrawStrip(m_Targets[LutInvert], withLut(m_InvertCube));
		DrawStrip(m_Targets[LutIdentityStrip], withLut(m_IdentityStrip));
		DrawStrip(m_Targets[LutZero], withLut(m_InvertCube, 0.0f));
		DrawStrip(m_Targets[LutHalf], withLut(m_InvertCube, 0.5f));
		DrawStrip(m_Targets[TripleSoft], Chain(ToneMapOperator::Soft), 3.0f);
		DrawStrip(m_Targets[LutAfterCurve], withLut(m_InvertCube, 1.0f, ToneMapOperator::Soft), 3.0f);
		m_Graded2D = GradedScenes(m_Targets[Lut2D], withLut(m_Flat2D));
		DrawStrip(m_Targets[LutSwapBack], withLut(m_IdentityCube));
		DrawStrip(m_Targets[LutCleared], withLut(nullptr));
		m_LutSizeAfterClear = stats.GetStatistics().LutSize;
		DrawStrip(m_Targets[AssetLut], withLut(m_AssetLut));

		Check(m_IdentityCube && m_InvertCube && m_IdentityStrip && m_IdentityCube->GetParams().Dimension == TextureDimension::Texture3D
			&& m_IdentityCube->GetWidth() == 17 && m_IdentityStrip->GetWidth() == 32 && m_IdentityStrip->GetParams().Depth == 32,
			"Texture::CreateColourLutFromFile loads the 17^3 .cube fixtures and the 32-strip PNG as cubic Texture3Ds");
		Check(m_LutSize == 17 && m_LutBytes == 17ull * 17 * 17 * 8 && m_LutSizeAfterClear == 0,
			std::format("Statistics::LutSize and LutBytes report the bound 17^3 RGBA16F LUT ({}, {} bytes) and 0 once it is cleared ({})", m_LutSize, m_LutBytes, m_LutSizeAfterClear));

		Check(m_GradedPlain == 0 && m_GradedOff == 0 && m_GradedNeutral == 0 && m_GradedWarm == 1,
			std::format("Statistics::ColourGradedScenes counts a graded scene ({} warm), not one without a grade ({}), off with fields set ({}) or on and neutral ({})", m_GradedWarm, m_GradedPlain, m_GradedOff, m_GradedNeutral));
	}

	namespace
	{
		bool CopyAsset(const char* from, const std::filesystem::path& to)
		{
			const std::optional<std::vector<uint8_t>> bytes = VirtualFileSystem::ReadBytes(FileSystem::PathFromUtf8(from));
			if (!bytes)
				return false;
			std::ofstream out(to, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
			return static_cast<bool>(out);
		}
	}

	void ColourGradingTest::LoadAssetLut()
	{
		AssetManager& assets = Application::Get().GetAssetManager();
		m_LutDirectory = TestTempDirectory("colour-lut");
		std::error_code ec;
		std::filesystem::create_directories(m_LutDirectory, ec);
		const std::filesystem::path cube = m_LutDirectory / FileSystem::PathFromUtf8("look.cube");
		const bool copied = CopyAsset("lut/identity17.cube", cube);
		m_LutAsset = copied ? assets.Load(cube) : k_InvalidAsset;
		m_AssetLut = IsValidAssetHandle(m_LutAsset) ? assets.GetColourLut(m_LutAsset) : nullptr;
		const AssetMetadata* metadata = assets.GetMetadata(m_LutAsset);
		Check(m_AssetLut && metadata && metadata->Type == AssetType::ColourLut && m_AssetLut->GetParams().Dimension == TextureDimension::Texture3D
			&& m_AssetLut->GetWidth() == 17 && assets.FindHandle<Texture>(m_AssetLut) == m_LutAsset && !assets.GetTexture(m_LutAsset),
			std::format("A .cube loads through the AssetManager as a 17^3 ColourLut, FindHandle<Texture> finds it and GetTexture does not serve it (copied {}, loaded {})", copied, m_AssetLut != nullptr));
		if (!m_AssetLut)
			return;

		const std::filesystem::path scenePath = m_LutDirectory / FileSystem::PathFromUtf8("scene.json");
		SceneResources resources(&assets, &Application::Get().GetAudioEngine());
		Scene source("ColourGradingTest asset scene");
		Entity camera = source.CreateEntity("Camera");
		PostProcessSettings& settings = camera.AddComponent<PostProcessComponent>().Settings;
		settings.Enabled = true;
		settings.Grade.Enabled = true;
		settings.Grade.Lut = m_AssetLut;
		Entity sprite = source.CreateEntity("Sprite");
		sprite.AddComponent<SpriteRendererComponent>().Texture = m_AssetLut;
		const bool written = SceneSerializer::Save(source, scenePath, resources);
		std::ostringstream text;
		text << std::ifstream(scenePath, std::ios::binary).rdbuf();
		const bool assetRef = text.str().find("asset:") != std::string::npos;
		Scene loaded("ColourGradingTest asset scene loaded");
		std::string error;
		const bool read = written && SceneSerializer::Load(loaded, scenePath, resources, &error);
		Entity loadedCamera = read ? loaded.GetEntityByUUID(camera.GetUUID()) : Entity();
		const Texture* loadedLut = loadedCamera && loadedCamera.HasComponent<PostProcessComponent>() ? loadedCamera.GetComponent<PostProcessComponent>().Settings.Grade.Lut : nullptr;
		Check(written && assetRef && read && loadedLut == m_AssetLut,
			std::format("A scene file keeps an asset LUT as an asset: reference and loads the same Texture (written {}, asset ref {}, read {}, same {}, error '{}')",
				written, assetRef, read, loadedLut == m_AssetLut, error));
		Entity loadedSprite = read ? loaded.GetEntityByUUID(sprite.GetUUID()) : Entity();
		Check(loadedSprite && loadedSprite.HasComponent<SpriteRendererComponent>() && !loadedSprite.GetComponent<SpriteRendererComponent>().Texture,
			"A LUT in a sprite's texture is saved as null: only a Lut field takes a 3D texture");

		const uint32_t white = 0xFFFFFFFFu;
		Texture* flat = Texture::CreateFromData(1, 1, &white, TextureFormat::RGBA8_UNORM, "ColourGradingTest flat");
		SceneResources flatResources(&assets, &Application::Get().GetAudioEngine());
		flatResources.Add("look", flat);
		SceneResources lutResources(&assets, &Application::Get().GetAudioEngine());
		lutResources.Add("look", m_AssetLut);
		const std::filesystem::path resPath = m_LutDirectory / FileSystem::PathFromUtf8("res-scene.json");
		Scene resSource("ColourGradingTest res scene");
		Entity resSprite = resSource.CreateEntity("Sprite");
		resSprite.AddComponent<SpriteRendererComponent>().Texture = flat;
		const bool resWritten = flat && SceneSerializer::Save(resSource, resPath, flatResources);
		Scene resLoaded("ColourGradingTest res scene loaded");
		const bool resRead = resWritten && SceneSerializer::Load(resLoaded, resPath, lutResources, &error);
		Entity resLoadedSprite = resRead ? resLoaded.GetEntityByUUID(resSprite.GetUUID()) : Entity();
		Check(resLoadedSprite && resLoadedSprite.HasComponent<SpriteRendererComponent>() && !resLoadedSprite.GetComponent<SpriteRendererComponent>().Texture,
			std::format("A res: name that resolves to a LUT loads as null in a sprite's texture (written {}, read {})", resWritten, resRead));
		delete flat;
	}

	void ColourGradingTest::ReloadAssetLut()
	{
		if (m_AssetLut)
		{
			AssetManager& assets = Application::Get().GetAssetManager();
			const uint64_t id = m_AssetLut->GetId();
			const uint32_t generation = m_AssetLut->GetGeneration();
			const bool copied = CopyAsset("lut/invert17.cube", m_LutDirectory / FileSystem::PathFromUtf8("look.cube"));
			const bool reloaded = copied && assets.Reload(m_LutAsset);
			Check(reloaded && assets.GetColourLut(m_LutAsset) == m_AssetLut && m_AssetLut->GetId() == id && m_AssetLut->GetGeneration() != generation,
				std::format("Reload of a rewritten .cube keeps the LUT's pointer and id and bumps its generation (copied {}, reloaded {}, generation {} to {})",
					copied, reloaded, generation, m_AssetLut->GetGeneration()));

			PostProcessSettings settings = Chain();
			settings.Grade.Enabled = true;
			settings.Grade.Lut = m_AssetLut;
			DrawStrip(m_Targets[AssetLut], settings);
		}
		ReadBackAll();
	}

	void ColourGradingTest::ReadBackAll()
	{
		for (int i = 0; i < TargetCount; ++i)
		{
			++m_Pending;
			ReadBack(m_Targets[i], [this, i](const std::vector<uint8_t>& pixels)
			{
				m_Pixels[i] = pixels;
				if (--m_Pending == 0)
					CheckStrips();
			});
		}
	}

	void ColourGradingTest::ReadBack(Framebuffer* target, std::function<void(const std::vector<uint8_t>&)> use)
	{
		const std::weak_ptr<int> alive = m_Alive;
		target->GetAttachment(0)->ReadPixels([alive, use = std::move(use)](const TexturePixels& pixels)
		{
			if (!alive.expired())
				use(pixels.Data);
		});
	}

	void ColourGradingTest::CheckStrips()
	{
		const std::vector<uint8_t>& plain = m_Pixels[Plain];
		const size_t expected = static_cast<size_t>(k_Width) * k_Height * 4;
		bool complete = true;
		for (uint32_t i = 0; i < TargetCount; ++i)
			complete = complete && m_Pixels[i].size() == (i == Split ? 2 * expected : expected);
		if (!complete)
		{
			Check(false, "the colour grading strips read back");
			return;
		}

		Check(m_Pixels[OffFields] == plain, "Grade.Enabled false with Contrast, Temperature and Lift set: the strip is byte-identical to one without a grade");
		Check(m_Pixels[Neutral] == plain, "Grade.Enabled with every field neutral: the strip is byte-identical to one without a grade");

		const glm::vec3 grey = Column(m_Pixels[Desaturated], Orange);
		Check(MaxDifference(grey, glm::vec3(grey.g)) <= k_Step && Column(plain, Orange).r - Column(plain, Orange).b > 0.3f,
			std::format("Saturation 0 turns the orange patch {} grey: {}", Rgb(Column(plain, Orange)), Rgb(grey)));

		{
			const glm::vec3 dark = Column(m_Pixels[Contrast], Grey02), mid = Column(m_Pixels[Contrast], Grey046), light = Column(m_Pixels[Contrast], Grey07);
			Check(dark.r < Column(plain, Grey02).r - 2.0f * k_Step && light.r > Column(plain, Grey07).r + 2.0f * k_Step && MaxDifference(mid, Column(plain, Grey046)) <= k_Step,
				std::format("Contrast 1.5 darkens 0.2 ({:.3f} from {:.3f}), brightens 0.7 ({:.3f} from {:.3f}) and keeps the 0.46 pivot ({:.3f} from {:.3f})",
					dark.r, Column(plain, Grey02).r, light.r, Column(plain, Grey07).r, mid.r, Column(plain, Grey046).r));
		}

		{
			const glm::vec3 warm = Column(m_Pixels[Warm], Grey07), cool = Column(m_Pixels[Cool], Grey07), magenta = Column(m_Pixels[Magenta], Grey07);
			Check(warm.r > warm.b + 4.0f * k_Step && cool.b > cool.r + 4.0f * k_Step,
				std::format("Temperature +1 warms a 0.7 grey {} and -1 cools it {}", Rgb(warm), Rgb(cool)));
			Check(magenta.g < magenta.r - 2.0f * k_Step && magenta.g < magenta.b - 2.0f * k_Step,
				std::format("Tint +1 turns a 0.7 grey magenta (green below red and blue): {}", Rgb(magenta)));
		}

		{
			float worst = 0.0f;
			for (uint32_t i = 0; i < k_Columns; ++i)
				worst = (std::max)(worst, MaxDifference(Column(m_Pixels[GainSoft], i), Column(m_Pixels[DoubledSoft], i)));
			const float rolled = Column(m_Pixels[GainSoft], Grey06).r;
			Check(worst <= k_Step && rolled < 0.99f && rolled > Column(plain, Grey06).r + 0.1f,
				std::format("Gain 2 under Soft equals Soft on every patch doubled (worst {:.0f}/255), so 0.6 becomes the curve's 1.2 ({:.3f}, rolled off below 1, not clipped)", worst * 255.0f, rolled));
		}

		{
			const glm::vec3 black = Column(m_Pixels[Lift], Black), white = Column(m_Pixels[Lift], White);
			Check(std::abs(black.r - 0.1f) <= 2.0f * k_Step && MaxDifference(white, Column(plain, White)) <= k_Step,
				std::format("Lift 0.1 raises black to {:.3f} and leaves white at {:.3f}", black.r, white.r));
			const float mid = Column(m_Pixels[Gamma], Grey046).r;
			Check(std::abs(mid - std::sqrt(0.46f)) <= 2.0f * k_Step && MaxDifference(Column(m_Pixels[Gamma], White), Column(plain, White)) <= k_Step,
				std::format("Gamma 2 lifts 0.46 to its square root ({:.3f}, expected {:.3f}) and keeps white", mid, std::sqrt(0.46f)));
		}

		{
			float fxaa = 0.0f, split = 0.0f;
			bool untouched = true;
			for (uint32_t i = 0; i < k_Columns; ++i)
			{
				fxaa = (std::max)(fxaa, MaxDifference(Column(m_Pixels[Fxaa], i), Column(m_Pixels[Warm], i)));
				split = (std::max)(split, MaxDifference(Column(m_Pixels[Split], i), Column(m_Pixels[Warm], i)));
				const glm::vec3 below = Column(m_Pixels[Split], i, k_Height + k_Height / 2);
				untouched = untouched && MaxDifference(below, glm::vec3(0.0f, 0.0f, 1.0f)) <= k_Step;
			}
			Check(fxaa <= k_Step, std::format("A grade with FXAA equals the same grade without it inside each patch (worst {:.0f}/255)", fxaa * 255.0f));
			Check(split <= k_Step && untouched,
				std::format("A grade inside a viewport equals the full-target grade (worst {:.0f}/255) and leaves the rest of the target clear ({})", split * 255.0f, untouched ? "yes" : "no"));
		}

		{
			float cube = 0.0f, strip = 0.0f, invert = 0.0f, half = 0.0f, curve = 0.0f;
			for (uint32_t i = 0; i < k_Columns; ++i)
			{
				const glm::vec3 source = Column(plain, i);
				cube = (std::max)(cube, MaxDifference(Column(m_Pixels[LutIdentityCube], i), source));
				strip = (std::max)(strip, MaxDifference(Column(m_Pixels[LutIdentityStrip], i), source));
				invert = (std::max)(invert, MaxDifference(Column(m_Pixels[LutInvert], i), glm::vec3(1.0f) - source));
				half = (std::max)(half, MaxDifference(Column(m_Pixels[LutHalf], i), glm::vec3(0.5f)));
				curve = (std::max)(curve, MaxDifference(Column(m_Pixels[LutAfterCurve], i), glm::vec3(1.0f) - Column(m_Pixels[TripleSoft], i)));
			}
			Check(cube <= k_Step && strip <= k_Step,
				std::format("An identity LUT changes nothing: the 17^3 .cube by {:.0f}/255 at worst, the 32-strip PNG by {:.0f}/255", cube * 255.0f, strip * 255.0f));
			Check(invert <= 2.0f * k_Step, std::format("The inverted .cube gives 1 - x on every patch (worst {:.0f}/255)", invert * 255.0f));
			Check(m_Pixels[LutZero] == plain && half <= 2.0f * k_Step,
				std::format("LutStrength 0 is byte-identical to no LUT ({}) and 0.5 of the inverse is midway, 0.5 (worst {:.0f}/255)", m_Pixels[LutZero] == plain ? "yes" : "no", half * 255.0f));
			const float curved = Column(m_Pixels[TripleSoft], Grey07).r;
			const float inverted = Column(m_Pixels[LutAfterCurve], Grey07).r;
			Check(curve <= 2.0f * k_Step && curved < 0.99f && inverted > 2.0f * k_Step,
				std::format("The LUT runs after the curve: under Soft a 2.1 patch (0.7 x 3) comes out as 1 - Soft(2.1) ({:.3f} from {:.3f}), not 1 - 1, on every patch (worst {:.0f}/255)", inverted, curved, curve * 255.0f));
			Check(m_Pixels[Lut2D] == plain && m_Graded2D == 0,
				std::format("A 2D texture as Lut is ignored: byte-identical to no grade ({}) and not counted as graded ({})", m_Pixels[Lut2D] == plain ? "yes" : "no", m_Graded2D));
			Check(m_Pixels[LutSwapBack] == m_Pixels[LutIdentityCube] && m_Pixels[LutCleared] == plain,
				std::format("Swapping LUTs on one target: back to the identity .cube gives its bytes again ({}) and clearing Lut gives no-grade bytes ({})",
					m_Pixels[LutSwapBack] == m_Pixels[LutIdentityCube] ? "yes" : "no", m_Pixels[LutCleared] == plain ? "yes" : "no"));
			Check(m_AssetLut && m_Pixels[AssetLut] == m_Pixels[LutInvert],
				std::format("The frame after the reload, the asset LUT renders the inverted .cube's bytes on the same target ({})", m_Pixels[AssetLut] == m_Pixels[LutInvert] ? "yes" : "no"));
		}
	}

	void ColourGradingTest::Update(float deltaTime)
	{
		if (m_ChecksStage < 2 && !Renderer::IsFrameSkipped())
		{
			if (m_ChecksStage++ == 0)
				RunChecks();
			else
				ReloadAssetLut();
		}

		PostProcessStack& post = Renderer::GetPostProcessStack();
		post.Begin(m_Settings);
		Renderer::Draw(m_ChartMaterial, 3);
		post.End();
	}

	void ColourGradingTest::Cleanup()
	{
		m_Alive.reset();
		for (Framebuffer*& target : m_Targets)
			DestroyAndDelete(target);
		for (std::vector<uint8_t>& pixels : m_Pixels)
			pixels.clear();
		DestroyAndDelete(m_PatchMaterial);
		DestroyAndDelete(m_PatchShader);
		DestroyAndDelete(m_ChartMaterial);
		DestroyAndDelete(m_ChartShader);
		DestroyAndDelete(m_IdentityCube);
		DestroyAndDelete(m_InvertCube);
		DestroyAndDelete(m_IdentityStrip);
		DestroyAndDelete(m_Flat2D);
		if (IsValidAssetHandle(m_LutAsset))
			Application::Get().GetAssetManager().Remove(m_LutAsset);
		m_LutAsset = k_InvalidAsset;
		m_AssetLut = nullptr;
		std::error_code ec;
		if (!m_LutDirectory.empty())
			std::filesystem::remove_all(m_LutDirectory, ec);
		m_Checks.clear();
	}

	void ColourGradingTest::Resize(uint32_t width, uint32_t height)
	{
		m_AspectRatio = static_cast<float>(width) / static_cast<float>(height);
	}

	void ColourGradingTest::ImGuiRender()
	{
		if (ImGui::Combo("Preset", &m_Preset, k_PresetNames, k_PresetCount))
			ApplyPreset(m_Preset);

		ColourGradeSettings& grade = m_Settings.Grade;
		ImGui::Checkbox("Grade", &grade.Enabled);
		ImGui::SliderFloat("Temperature", &grade.Temperature, -1.0f, 1.0f);
		ImGui::SliderFloat("Tint", &grade.Tint, -1.0f, 1.0f);
		ImGui::SliderFloat("Contrast", &grade.Contrast, 0.5f, 2.0f);
		ImGui::SliderFloat("Saturation", &grade.Saturation, 0.0f, 2.0f);
		ImGui::SliderFloat3("Lift", &grade.Lift.x, -0.5f, 0.5f);
		ImGui::SliderFloat3("Gamma", &grade.Gamma.x, 0.2f, 5.0f);
		ImGui::SliderFloat3("Gain", &grade.Gain.x, 0.0f, 4.0f);
		ImGui::SliderFloat("LUT strength", &grade.LutStrength, 0.0f, 1.0f);
		ImGui::TextWrapped("Top: a grey ramp from 0 to 1.5 under Soft. Bottom: the checks' eight patches.");
		ImGui::Text("Graded scenes last frame: %u", Renderer::GetPostProcessStack().GetStatistics().ColourGradedScenes);

		GraphicsTest::ImGuiRender();
	}

}
