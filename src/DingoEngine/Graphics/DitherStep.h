#pragma once
#include "DingoEngine/Graphics/PostProcess.h"
#include "DingoEngine/Graphics/Enums/TextureFormat.h"

#include <algorithm>
#include <cmath>

namespace Dingo::Internal
{

	// One rounding step of the tone map's destination. 0 where dither has nothing to hide (float) or the
	// steps aren't even (Unknown, which an sRGB swap chain reports): a flat amplitude would be several
	// sRGB steps of noise in the dark tones dither is for.
	constexpr float GetDitherStep(TextureFormat format)
	{
		return format == TextureFormat::RGBA8_UNORM || format == TextureFormat::R8 ? 1.0f / 255.0f : 0.0f;
	}

	// The peak noise the tone map adds, in colour units; 0 means none.
	inline float GetDitherAmplitude(const DitherSettings& settings, float step)
	{
		if (!settings.Enabled || !(step > 0.0f) || !std::isfinite(step))
			return 0.0f;
		const float strength = std::isfinite(settings.Strength) ? settings.Strength : 1.0f;
		return std::clamp(strength, 0.0f, 2.0f) * step;
	}

}
