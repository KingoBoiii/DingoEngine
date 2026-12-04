#pragma once
#include "DingoEngine/Graphics/PostProcess.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Dingo::Internal
{

	// Mirrored by PushData in AutoExposure.glsl.
	struct AutoExposurePush
	{
		glm::vec4 Range{ 0.0f };  // x = min luma EV, y = max luma EV, z = low percentile, w = high percentile
		glm::vec4 Adapt{ 0.0f };  // x = key, y = min exposure, z = max exposure, w = centre weight
		glm::vec4 Time{ 0.0f };   // x = dt, y = speed toward bright, z = speed toward dark, w = 1 to snap
		glm::uvec4 Size{ 0u };    // xy = the scene's size in pixels
	};

	// A step longer than this (a hitch, a pause, a view that skipped frames) adapts as this much, so
	// returning continues from where the eye was rather than jumping.
	constexpr double k_AutoExposureMaxStep = 0.1;

	// The minimum width of the percentile window when Low >= High collapses it around their midpoint.
	constexpr float k_AutoExposureMinWindow = 0.01f;

	inline float AutoExposureFinite(float value, float fallback)
	{
		return std::isfinite(value) ? value : fallback;
	}

	inline AutoExposureSettings SanitiseAutoExposure(const AutoExposureSettings& in)
	{
		const AutoExposureSettings defaults;
		AutoExposureSettings out = in;
		out.MinLuminanceEV = std::clamp(AutoExposureFinite(in.MinLuminanceEV, defaults.MinLuminanceEV), -20.0f, 19.0f);
		out.MaxLuminanceEV = std::clamp(AutoExposureFinite(in.MaxLuminanceEV, defaults.MaxLuminanceEV), out.MinLuminanceEV + 1.0f, 20.0f);

		float low = std::clamp(AutoExposureFinite(in.LowPercentile, defaults.LowPercentile), 0.0f, 1.0f);
		float high = std::clamp(AutoExposureFinite(in.HighPercentile, defaults.HighPercentile), 0.0f, 1.0f);
		if (high - low < k_AutoExposureMinWindow)
		{
			const float mid = std::clamp(0.5f * (low + high), 0.5f * k_AutoExposureMinWindow, 1.0f - 0.5f * k_AutoExposureMinWindow);
			low = mid - 0.5f * k_AutoExposureMinWindow;
			high = mid + 0.5f * k_AutoExposureMinWindow;
		}
		out.LowPercentile = low;
		out.HighPercentile = high;

		out.CentreWeight = std::clamp(AutoExposureFinite(in.CentreWeight, defaults.CentreWeight), 0.0f, 1.0f);
		out.Key = std::clamp(AutoExposureFinite(in.Key, defaults.Key), 1e-4f, 64.0f);
		out.MinExposure = std::clamp(AutoExposureFinite(in.MinExposure, defaults.MinExposure), -20.0f, 20.0f);
		out.MaxExposure = std::clamp(AutoExposureFinite(in.MaxExposure, defaults.MaxExposure), out.MinExposure, 20.0f);
		out.AdaptToBrightSpeed = std::clamp(AutoExposureFinite(in.AdaptToBrightSpeed, defaults.AdaptToBrightSpeed), 0.01f, 1000.0f);
		out.AdaptToDarkSpeed = std::clamp(AutoExposureFinite(in.AdaptToDarkSpeed, defaults.AdaptToDarkSpeed), 0.01f, 1000.0f);
		return out;
	}

	// The adaptation step in seconds between a view's previous step (negative: none yet) and now.
	inline float AutoExposureStep(double now, double previous)
	{
		if (previous < 0.0 || !(now > previous))
			return 0.0f;
		return static_cast<float>((std::min)(now - previous, k_AutoExposureMaxStep));
	}

	inline AutoExposurePush MakeAutoExposurePush(const AutoExposureSettings& settings, float dt, bool snap, uint32_t width, uint32_t height)
	{
		const AutoExposureSettings s = SanitiseAutoExposure(settings);
		AutoExposurePush push;
		push.Range = glm::vec4(s.MinLuminanceEV, s.MaxLuminanceEV, s.LowPercentile, s.HighPercentile);
		push.Adapt = glm::vec4(s.Key, s.MinExposure, s.MaxExposure, s.CentreWeight);
		push.Time = glm::vec4(dt, s.AdaptToBrightSpeed, s.AdaptToDarkSpeed, snap ? 1.0f : 0.0f);
		push.Size = glm::uvec4(width, height, 0u, 0u);
		return push;
	}

}
