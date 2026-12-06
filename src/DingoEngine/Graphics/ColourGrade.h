#pragma once
#include "DingoEngine/Graphics/PostProcess.h"

#include <glm/glm.hpp>

#include <cstdint>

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
	};

	// std140, mirrored by the Grade* members of ToneMapData in PostToneMap.glsl.
	struct ColourGradeUniform
	{
		glm::vec4 WhiteBalance{ 1.0f, 1.0f, 1.0f, 0.0f }; // xyz = per-channel gains
		glm::vec4 Lift{ 0.0f };
		glm::vec4 InverseGamma{ 1.0f }; // xyz = 1 / Gamma
		glm::vec4 Gain{ 1.0f };
		glm::vec4 Params{ 1.0f, 1.0f, 0.0f, 0.0f }; // x = contrast, y = saturation, w = ColourGradeFlags
	};

	inline constexpr glm::vec3 k_Rec709Luma{ 0.2126f, 0.7152f, 0.0722f };

	// Per-channel gains for Temperature and Tint (each clamped to -1..1), scaled so a grey keeps its
	// Rec.709 luma. Exactly (1, 1, 1) at (0, 0).
	glm::vec3 BuildWhiteBalance(float temperature, float tint);

	// Clamps every field, folds the neutral ones out and packs the rest; all flags clear when off.
	ColourGradeUniform PackColourGrade(const ColourGradeSettings& settings);

	inline uint32_t ColourGradeFlagsOf(const ColourGradeUniform& uniform)
	{
		return static_cast<uint32_t>(uniform.Params.w);
	}

}
