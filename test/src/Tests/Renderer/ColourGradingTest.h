#pragma once
#include "Tests/GraphicsTest.h"
#include "Tests/TestChecks.h"

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// Colour grading in the tone map pass. Strips of eight flat patches (greys 0.2, 0.46, 0.7, 0.6, 0.3,
	// black, white and an orange) go through the post chain with the None operator, one grade each, and
	// are read back. Off with every field set, and on with every field neutral, the bytes equal those of
	// no grade; saturation 0 greys the orange; contrast 1.5 darkens 0.2, brightens 0.7 and keeps 0.46;
	// warm, cool and magenta shift a grey the right way; gain 2 under Soft equals Soft on the patches
	// doubled (graded before the curve, so rolled off, not clipped); lift 0.1 raises black and keeps
	// white; gamma 2 lifts 0.46 to its square root; FXAA and a viewport change nothing away from edges
	// and leave the rest of the target alone; Statistics::ColourGradedScenes counts graded scenes only.
	// LUTs (test/assets/lut, from scripts/generate-test-luts.py): a 17^3 identity .cube and a 32-strip
	// identity PNG change nothing within 1/255; the inverted .cube gives 1 - x; LutStrength 0 is
	// byte-identical to no LUT and 0.5 is midway; under Soft a 2.1 patch comes out as the inverse of the
	// curve's value, not of a clip; a 2D texture as Lut and a cleared Lut render as no LUT; swapping
	// back to a LUT gives its bytes again; Statistics::LutSize and LutBytes report the bound LUT.
	// A .cube loaded through the AssetManager is a ColourLut asset: FindHandle finds it, a scene file
	// keeps it as an asset: reference, and rewriting the file plus Reload keeps the pointer and id
	// while the next frame renders the new LUT's bytes.
	// The window shows a ramp and the patches under the grade picked in the panel, or with
	// --grade=off|neutral|warm|cool|desat|contrast|lgg|faded|lut-identity|lut-invert|lut-half.
	class ColourGradingTest : public GraphicsTest
	{
	public:
		ColourGradingTest() = default;
		virtual ~ColourGradingTest() = default;

	public:
		void Initialize() override;
		void Update(float deltaTime) override;
		void Cleanup() override;
		void Resize(uint32_t width, uint32_t height) override;
		void ImGuiRender() override;

	private:
		void Check(bool condition, const std::string& name) { m_Checks.Check(condition, name); }

		void DrawStrip(Framebuffer* target, const PostProcessSettings& settings, float scale = 1.0f);
		uint32_t GradedScenes(Framebuffer* target, const PostProcessSettings& settings);
		void RunChecks();
		void LoadAssetLut();
		void ReloadAssetLut();
		void ReadBackAll();
		void ReadBack(Framebuffer* target, std::function<void(const std::vector<uint8_t>&)> use);
		void CheckStrips();
		void ApplyPreset(int preset);

	private:
		TestChecks m_Checks;
		std::shared_ptr<int> m_Alive;
		int m_ChecksStage = 0;

		Shader* m_PatchShader = nullptr;
		Material* m_PatchMaterial = nullptr;
		Shader* m_ChartShader = nullptr;
		Material* m_ChartMaterial = nullptr;

		enum Target
		{
			Plain, OffFields, Neutral, Desaturated, Contrast, Warm, Cool, Magenta,
			GainSoft, DoubledSoft, Lift, Gamma, Fxaa, Split,
			LutIdentityCube, LutInvert, LutIdentityStrip, LutZero, LutHalf, TripleSoft, LutAfterCurve, Lut2D, LutSwapBack, LutCleared,
			AssetLut,
			TargetCount
		};
		std::array<Framebuffer*, TargetCount> m_Targets{};
		std::array<std::vector<uint8_t>, TargetCount> m_Pixels{};
		uint32_t m_Pending = 0;
		uint32_t m_GradedPlain = 0;
		uint32_t m_GradedOff = 0;
		uint32_t m_GradedNeutral = 0;
		uint32_t m_GradedWarm = 0;
		uint32_t m_Graded2D = 0;
		uint32_t m_LutSize = 0;
		uint64_t m_LutBytes = 0;
		uint32_t m_LutSizeAfterClear = 0;

		Texture* m_IdentityCube = nullptr;
		Texture* m_InvertCube = nullptr;
		Texture* m_IdentityStrip = nullptr;
		Texture* m_Flat2D = nullptr;

		std::filesystem::path m_LutDirectory;
		AssetHandle m_LutAsset = k_InvalidAsset;
		Texture* m_AssetLut = nullptr;

		PostProcessSettings m_Settings;
		int m_Preset = 0;
	};

}
