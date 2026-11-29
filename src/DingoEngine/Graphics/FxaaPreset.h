#pragma once
#include "DingoEngine/Graphics/PostProcess.h"

#include <cstdint>

namespace Dingo::Internal
{

	// The DE_FXAA_PRESET PostFxaa.glsl is built with: FXAA 3.11's own preset numbers, 10 the cheapest.
	constexpr uint32_t GetFxaaPreset(FxaaQuality quality)
	{
		switch (quality)
		{
		case FxaaQuality::Low: return 10;
		case FxaaQuality::High: return 29;
		case FxaaQuality::Medium: break;
		}
		return 12;
	}

	constexpr uint32_t k_FxaaPresetCount = 3;

	// Index into the stack's per-preset shader and material arrays; always below k_FxaaPresetCount.
	constexpr uint32_t GetFxaaPresetIndex(FxaaQuality quality)
	{
		switch (quality)
		{
		case FxaaQuality::Low: return 0;
		case FxaaQuality::High: return 2;
		case FxaaQuality::Medium: break;
		}
		return 1;
	}

}
