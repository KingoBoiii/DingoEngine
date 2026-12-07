#pragma once
#include "DingoEngine/Windowing/DisplayMode.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Dingo::Internal
{

	enum class HdrOutputFormat : uint8_t { Sdr, Hdr10, ScRgb };

	struct DisplayHdrInfo
	{
		bool Known = false;
		bool HdrOn = false;
		float Peak = 0.0f;
		float Min = 0.0f;
		float FullFrame = 0.0f;
		float SdrWhite = 0.0f;
	};

	struct HdrNits
	{
		float Peak = 1000.0f;
		float PaperWhite = 203.0f;
	};

	inline constexpr float k_DefaultHdrPeakNits = 1000.0f;
	inline constexpr float k_DefaultPaperWhiteNits = 203.0f;
	inline constexpr float k_MinPaperWhiteNits = 80.0f;
	inline constexpr float k_MaxHdrNits = 10000.0f;

	inline HdrNits ResolveHdrNits(const HdrOutputSettings& settings, const DisplayHdrInfo& display)
	{
		auto pick = [](float requested, float reported, float fallback)
		{
			if (std::isfinite(requested) && requested > 0.0f)
				return requested;
			if (std::isfinite(reported) && reported > 0.0f)
				return reported;
			return fallback;
		};

		HdrNits nits;
		nits.Peak = std::clamp(pick(settings.PeakNits, display.Peak, k_DefaultHdrPeakNits), k_MinPaperWhiteNits, k_MaxHdrNits);
		nits.PaperWhite = std::clamp(pick(settings.PaperWhiteNits, display.SdrWhite, k_DefaultPaperWhiteNits), k_MinPaperWhiteNits, nits.Peak);
		return nits;
	}

	// The peak in the composite's encoding (extended sRGB, 1.0 = paper white): the tone curves' top.
	// Exactly 1 when there is no headroom, since the shaders take E > 1 as "HDR".
	inline float EncodedPeak(float peakNits, float paperWhiteNits)
	{
		const float ratio = peakNits / paperWhiteNits;
		if (!std::isfinite(ratio) || !(ratio > 1.0f))
			return 1.0f;
		return (std::max)(1.055f * std::pow(ratio, 1.0f / 2.4f) - 0.055f, 1.0f);
	}

	inline HdrOutputFormat ChooseHdrOutput(HdrOutputMode mode, bool displayHdrOn, bool hasHdr10, bool hasScRgb)
	{
		if (!displayHdrOn)
			return HdrOutputFormat::Sdr;

		switch (mode)
		{
			case HdrOutputMode::Auto:
			case HdrOutputMode::HDR10:
				return hasHdr10 ? HdrOutputFormat::Hdr10 : hasScRgb ? HdrOutputFormat::ScRgb : HdrOutputFormat::Sdr;
			case HdrOutputMode::ScRGB:
				return hasScRgb ? HdrOutputFormat::ScRgb : hasHdr10 ? HdrOutputFormat::Hdr10 : HdrOutputFormat::Sdr;
			case HdrOutputMode::Off:
				break;
		}
		return HdrOutputFormat::Sdr;
	}

}
