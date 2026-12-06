#pragma once
#include "DingoEngine/Graphics/PostProcess.h"
#include "DingoEngine/Graphics/Enums/TextureFormat.h"
#include "DingoEngine/Graphics/Texture.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Dingo::Internal
{

	// Bits of ColourGradeUniform::Params.w: which steps of ColourGrading.glsl run. A step whose
	// parameter is neutral is skipped, so a neutral grade is bit-identical to none.
	enum ColourGradeFlags : uint32_t
	{
		ColourGradeWhiteBalance = 1u << 0,
		ColourGradeLiftGammaGain = 1u << 1,
		ColourGradeContrast = 1u << 2,
		ColourGradeSaturation = 1u << 3,
		// Applied after the tone curve, not by DE_ApplyGrade.
		ColourGradeLut = 1u << 4,
	};

	// std140, mirrored by the Grade* members of ToneMapData in PostToneMap.glsl.
	struct ColourGradeUniform
	{
		glm::vec4 WhiteBalance{ 1.0f, 1.0f, 1.0f, 0.0f }; // xyz = per-channel gains
		glm::vec4 Lift{ 0.0f }; // w = the LUT's texels a side while ColourGradeLut is set
		glm::vec4 InverseGamma{ 1.0f }; // xyz = 1 / Gamma
		glm::vec4 Gain{ 1.0f };
		glm::vec4 Params{ 1.0f, 1.0f, 0.0f, 0.0f }; // x = contrast, y = saturation, z = LUT strength, w = ColourGradeFlags
	};

	inline constexpr glm::vec3 k_Rec709Luma{ 0.2126f, 0.7152f, 0.0722f };

	// Per-channel gains for Temperature and Tint (each clamped to -1..1), scaled so a grey keeps its
	// Rec.709 luma. Exactly (1, 1, 1) at (0, 0).
	glm::vec3 BuildWhiteBalance(float temperature, float tint);

	inline constexpr uint32_t k_MinLutSize = 2;
	inline constexpr uint32_t k_MaxLutSize = 64;

	// Clamps every field, folds the neutral ones out and packs the rest; all flags clear when off.
	// lutSize is the texels a side of the usable LUT the caller bound, 0 for none.
	ColourGradeUniform PackColourGrade(const ColourGradeSettings& settings, uint32_t lutSize = 0);

	// Texels ready for a Size^3 Texture3D upload: red fastest, then green, then blue.
	struct LutData
	{
		uint32_t Size = 0;
		TextureFormat Format = TextureFormat::Unknown;
		std::vector<uint8_t> Texels;
	};

	// A .cube file's text into RGBA16F texels; nullopt with error set when it isn't a 0..1 3D LUT of 2 to 64.
	std::optional<LutData> ParseCubeLut(std::string_view text, std::string& error);
	// An RGBA8 strip (width = height^2, tile z = blue z, rows top to bottom = green) into RGBA16F texels.
	std::optional<LutData> SplitLutStrip(uint32_t width, uint32_t height, const uint8_t* rgba, std::string& error);
	// A .cube (by extension, any case) or a strip image, read through the VFS from an already resolved path.
	std::optional<LutData> ReadColourLutFile(const std::filesystem::path& path, std::string& error);
	// Params for a sampled Size^3 Texture3D; InitialData points into lut, which must outlive the Create or Reinitialize.
	TextureParams MakeColourLutParams(const LutData& lut, const std::string& debugName);

	inline uint32_t ColourGradeFlagsOf(const ColourGradeUniform& uniform)
	{
		return static_cast<uint32_t>(uniform.Params.w);
	}

}
