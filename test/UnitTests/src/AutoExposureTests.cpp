#include <doctest/doctest.h>

#include "DingoEngine/Graphics/AutoExposureParams.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

// The engine's own AutoExposureMath.glsl (and the FiniteColor it uses), compiled as C++ over GLM: the maths
// tested is the shader's text, not a copy.
namespace GlslAutoExposure
{
	using uint = uint32_t;
	using glm::vec2;
	using glm::vec3;
	using glm::clamp;
	using glm::dot;
	using glm::floor;
	using glm::isinf;
	using glm::isnan;
	using glm::max;
	using glm::min;
	using glm::mix;

	inline float exp(float x) { return std::exp(x); }
	inline float exp2(float x) { return std::exp2(x); }
	inline float log2(float x) { return std::log2(x); }
	// ToneMapping.glsl's double literals, as ToneMappingTests.cpp shims them.
	inline float max(float a, double b) { return (std::max)(a, static_cast<float>(b)); }
	inline vec3 operator*(double a, const vec3& v) { return static_cast<float>(a) * v; }
	inline vec3 operator+(const vec3& v, double a) { return v + static_cast<float>(a); }
	inline vec3 clamp(const vec3& v, double low, double high) { return glm::clamp(v, static_cast<float>(low), static_cast<float>(high)); }

#include "DingoEngine/Graphics/Shaders/ToneMapping.glsl"
#include "DingoEngine/Graphics/Shaders/AutoExposureMath.glsl"
}

using namespace GlslAutoExposure;

namespace
{
	constexpr float k_MinEV = -8.0f;
	constexpr float k_MaxEV = 5.0f;
	constexpr float k_HalfBin = 0.5f * (k_MaxEV - k_MinEV) / DE_AE_BIN_SCALE;

	struct Window
	{
		float Kept = 0.0f;
		float AverageEV = 0.0f;
	};

	// AutoExposure.glsl's adapt scan, over a histogram in C++.
	Window Scan(const std::array<uint32_t, 256>& bins, float lowPercentile, float highPercentile)
	{
		float total = 0.0f;
		for (uint i = 1; i < DE_AE_BINS; ++i)
			total += static_cast<float>(bins[i]);
		const float low = total * lowPercentile;
		const float high = total * highPercentile;
		float before = 0.0f;
		float weighted = 0.0f;
		Window window;
		for (uint i = 1; i < DE_AE_BINS; ++i)
		{
			const float count = static_cast<float>(bins[i]);
			const float part = DE_AeBinContribution(before, count, low, high);
			window.Kept += part;
			weighted += part * DE_AeBinEV(i, k_MinEV, k_MaxEV);
			before += count;
		}
		window.AverageEV = window.Kept > 0.0f ? weighted / window.Kept : 0.0f;
		return window;
	}
}

TEST_SUITE("AutoExposure")
{
	TEST_CASE("a luma maps to a bin whose centre is within half a bin of it")
	{
		for (float ev = k_MinEV + 0.01f; ev < k_MaxEV; ev += 0.37f)
		{
			const uint bin = DE_AeBin(std::exp2(ev), k_MinEV, k_MaxEV);
			REQUIRE(bin >= 1u);
			REQUIRE(bin <= 255u);
			CHECK(std::abs(DE_AeBinEV(bin, k_MinEV, k_MaxEV) - ev) <= k_HalfBin + 1e-4f);
		}
		CHECK(DE_AeBin(std::exp2(k_MinEV), k_MinEV, k_MaxEV) == 1u);
		CHECK(DE_AeBin(std::exp2(k_MaxEV), k_MinEV, k_MaxEV) == 255u);
		CHECK(DE_AeBin(1000.0f, k_MinEV, k_MaxEV) == 255u);
	}

	TEST_CASE("black, luma below the range and non-finite colour land in defined bins")
	{
		CHECK(DE_AeBin(0.0f, k_MinEV, k_MaxEV) == 0u);
		CHECK(DE_AeBin(std::exp2(k_MinEV) * 0.5f, k_MinEV, k_MaxEV) == 0u);
		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();
		CHECK(DE_AeLuma(vec3(nan)) == 0.0f);
		CHECK(DE_AeBin(DE_AeLuma(vec3(nan, nan, nan)), k_MinEV, k_MaxEV) == 0u);
		CHECK(DE_AeBin(DE_AeLuma(vec3(inf)), k_MinEV, k_MaxEV) == 255u);
		CHECK(DE_AeBin(DE_AeLuma(vec3(-1.0f)), k_MinEV, k_MaxEV) == 0u);
	}

	TEST_CASE("luma is Rec.709 over finite colour")
	{
		CHECK(DE_AeLuma(vec3(1.0f)) == doctest::Approx(1.0f));
		CHECK(DE_AeLuma(vec3(0.0f, 1.0f, 0.0f)) == doctest::Approx(0.7152f));
	}

	TEST_CASE("the centre weight is uniform at 0 and favours the centre at 1")
	{
		CHECK(DE_AeWeight(vec2(0.5f), 0.0f) == 16u);
		CHECK(DE_AeWeight(vec2(0.0f), 0.0f) == 16u);
		CHECK(DE_AeWeight(vec2(0.5f), 1.0f) == 16u);
		CHECK(DE_AeWeight(vec2(0.0f, 0.5f), 1.0f) < DE_AeWeight(vec2(0.25f, 0.5f), 1.0f));
		CHECK(DE_AeWeight(vec2(0.0f), 1.0f) == 0u);
	}

	TEST_CASE("bin contributions over the kept window sum to its width")
	{
		auto sum = [](const std::array<float, 4>& counts, float low, float high)
		{
			float before = 0.0f;
			float kept = 0.0f;
			for (float count : counts)
			{
				kept += DE_AeBinContribution(before, count, low, high);
				before += count;
			}
			return kept;
		};
		CHECK(sum({ 10.0f, 20.0f, 30.0f, 40.0f }, 0.0f, 100.0f) == doctest::Approx(100.0f));
		CHECK(sum({ 10.0f, 20.0f, 30.0f, 40.0f }, 10.0f, 90.0f) == doctest::Approx(80.0f));
		CHECK(sum({ 10.0f, 20.0f, 30.0f, 40.0f }, 50.0f, 50.0f) == 0.0f);
		CHECK(sum({ 0.0f, 100.0f, 0.0f, 0.0f }, 10.0f, 90.0f) == doctest::Approx(80.0f));
		CHECK(sum({ 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f) == 0.0f);
		CHECK(DE_AeBinContribution(10.0f, 20.0f, 15.0f, 25.0f) == doctest::Approx(10.0f));
	}

	TEST_CASE("the scan rejects a bright spike beyond the high percentile")
	{
		std::array<uint32_t, 256> bins = {};
		const uint field = DE_AeBin(0.2f, k_MinEV, k_MaxEV);
		bins[field] = 900;
		bins[255] = 100;
		const Window kept = Scan(bins, 0.1f, 0.9f);
		CHECK(kept.Kept == doctest::Approx(800.0f));
		CHECK(kept.AverageEV == doctest::Approx(DE_AeBinEV(field, k_MinEV, k_MaxEV)));

		const Window all = Scan(bins, 0.0f, 1.0f);
		const float expected = (900.0f * DE_AeBinEV(field, k_MinEV, k_MaxEV) + 100.0f * DE_AeBinEV(255, k_MinEV, k_MaxEV)) / 1000.0f;
		CHECK(all.AverageEV == doctest::Approx(expected));
		CHECK(all.AverageEV > kept.AverageEV + 0.6f);
	}

	TEST_CASE("a two-spike histogram averages to the closed form")
	{
		std::array<uint32_t, 256> bins = {};
		bins[40] = 300;
		bins[200] = 700;
		const Window window = Scan(bins, 0.1f, 0.9f);
		const float expected = (200.0f * DE_AeBinEV(40, k_MinEV, k_MaxEV) + 600.0f * DE_AeBinEV(200, k_MinEV, k_MaxEV)) / 800.0f;
		CHECK(window.Kept == doctest::Approx(800.0f));
		CHECK(window.AverageEV == doctest::Approx(expected));
	}

	TEST_CASE("the target exposure steers the average to the key, within its clamps")
	{
		CHECK(DE_AeTargetEV(std::log2(0.46f), 0.46f, -1.5f, 3.0f) == doctest::Approx(0.0f));
		CHECK(DE_AeTargetEV(std::log2(0.23f), 0.46f, -1.5f, 3.0f) == doctest::Approx(1.0f));
		CHECK(DE_AeTargetEV(std::log2(0.02f), 0.46f, -1.5f, 3.0f) == doctest::Approx(3.0f));
		CHECK(DE_AeTargetEV(std::log2(40.0f), 0.46f, -1.5f, 3.0f) == doctest::Approx(-1.5f));
		CHECK_FALSE(DE_AeFinite(std::numeric_limits<float>::quiet_NaN()));
		CHECK_FALSE(DE_AeFinite(std::numeric_limits<float>::infinity()));
		CHECK(DE_AeFinite(1.0f));
	}

	TEST_CASE("adaptation: no time no change, a long step arrives, speed picked by direction")
	{
		CHECK(DE_AeAdapt(1.0f, 3.0f, 0.0f, 3.0f, 1.0f) == 1.0f);
		CHECK(DE_AeAdapt(1.0f, 3.0f, 100.0f, 3.0f, 1.0f) == doctest::Approx(3.0f));
		const float towardBright = DE_AeAdapt(0.0f, -1.0f, 0.1f, 3.0f, 1.0f);
		const float towardDark = DE_AeAdapt(0.0f, 1.0f, 0.1f, 3.0f, 1.0f);
		CHECK(towardBright == doctest::Approx(-(1.0f - std::exp(-0.3f))));
		CHECK(towardDark == doctest::Approx(1.0f - std::exp(-0.1f)));
		CHECK(-towardBright > towardDark);
	}

	TEST_CASE("the exposure multiplier is the manual one exactly with auto off")
	{
		const float manual = std::exp2(1.37f);
		CHECK(DE_ExposureMultiplier(manual, 0.0f, 2.5f) == manual);
		CHECK(DE_ExposureMultiplier(manual, 1.0f, 2.0f) == doctest::Approx(manual * 4.0f));
	}
}

TEST_SUITE("AutoExposure settings")
{
	using Dingo::AutoExposureSettings;
	using namespace Dingo::Internal;

	TEST_CASE("defaults pass through unchanged")
	{
		const AutoExposureSettings defaults;
		const AutoExposureSettings out = SanitiseAutoExposure(defaults);
		CHECK(out.MinLuminanceEV == defaults.MinLuminanceEV);
		CHECK(out.MaxLuminanceEV == defaults.MaxLuminanceEV);
		CHECK(out.LowPercentile == defaults.LowPercentile);
		CHECK(out.HighPercentile == defaults.HighPercentile);
		CHECK(out.Key == defaults.Key);
		CHECK(out.MinExposure == defaults.MinExposure);
		CHECK(out.MaxExposure == defaults.MaxExposure);
		CHECK(out.AdaptToBrightSpeed == defaults.AdaptToBrightSpeed);
		CHECK(out.AdaptToDarkSpeed == defaults.AdaptToDarkSpeed);
	}

	TEST_CASE("non-finite values fall back and ranges stay usable")
	{
		const float nan = std::numeric_limits<float>::quiet_NaN();
		AutoExposureSettings in;
		in.Key = nan;
		in.MinLuminanceEV = 3.0f;
		in.MaxLuminanceEV = 2.0f;
		in.AdaptToBrightSpeed = 0.0f;
		in.AdaptToDarkSpeed = 1e9f;
		in.MinExposure = 2.0f;
		in.MaxExposure = -2.0f;
		in.CentreWeight = 5.0f;
		const AutoExposureSettings out = SanitiseAutoExposure(in);
		CHECK(out.Key == AutoExposureSettings().Key);
		CHECK(out.MaxLuminanceEV >= out.MinLuminanceEV + 1.0f);
		CHECK(out.AdaptToBrightSpeed == doctest::Approx(0.01f));
		CHECK(out.AdaptToDarkSpeed == 1000.0f);
		CHECK(out.MaxExposure >= out.MinExposure);
		CHECK(out.CentreWeight == 1.0f);
	}

	TEST_CASE("a collapsed percentile window becomes a narrow one around the midpoint")
	{
		AutoExposureSettings in;
		in.LowPercentile = 0.7f;
		in.HighPercentile = 0.3f;
		const AutoExposureSettings out = SanitiseAutoExposure(in);
		CHECK(out.HighPercentile - out.LowPercentile == doctest::Approx(k_AutoExposureMinWindow));
		CHECK(0.5f * (out.LowPercentile + out.HighPercentile) == doctest::Approx(0.5f));

		in.LowPercentile = 1.0f;
		in.HighPercentile = 1.0f;
		const AutoExposureSettings top = SanitiseAutoExposure(in);
		CHECK(top.HighPercentile == doctest::Approx(1.0f));
		CHECK(top.LowPercentile < top.HighPercentile);
	}

	TEST_CASE("the step is clamped and starts at zero")
	{
		CHECK(AutoExposureStep(5.0, -1.0) == 0.0f);
		CHECK(AutoExposureStep(5.0, 4.98) == doctest::Approx(0.02f));
		CHECK(AutoExposureStep(5.0, 1.0) == doctest::Approx(static_cast<float>(k_AutoExposureMaxStep)));
		CHECK(AutoExposureStep(5.0, 6.0) == 0.0f);
	}

	TEST_CASE("the push block carries the sanitised settings and the snap flag")
	{
		const AutoExposurePush push = MakeAutoExposurePush(AutoExposureSettings(), 0.05f, true, 640, 360);
		CHECK(sizeof(AutoExposurePush) == 64);
		CHECK(push.Range.x == -8.0f);
		CHECK(push.Adapt.x == doctest::Approx(0.46f));
		CHECK(push.Time.x == doctest::Approx(0.05f));
		CHECK(push.Time.w == 1.0f);
		CHECK(push.Size.x == 640u);
		CHECK(push.Size.y == 360u);
	}

	TEST_CASE("exposure keys: callers and ordinals separate views, the same inputs give the same key")
	{
		const uint64_t swapChain = MakeExposureKey(0, 0, 0);
		const uint64_t offscreen = MakeExposureKey(0, 7, 0);
		CHECK(swapChain != offscreen);
		CHECK(MakeExposureKey(0, 7, 0) == offscreen);
		CHECK(MakeExposureKey(0, 7, 1) != offscreen);
		CHECK(MakeExposureKey(0, 7, 1) != MakeExposureKey(0, 7, 2));
		CHECK(MakeExposureKey(42, 7, 0) != offscreen);
		CHECK(MakeExposureKey(42, 7, 0) != MakeExposureKey(43, 7, 0));
		CHECK(MakeExposureKey(42, 0, 0) != MakeExposureKey(0, 42, 0));
		CHECK(MakeExposureKey(1, 0, 0) != MakeExposureKey(0, 0, 1));
	}

	TEST_CASE("a view is idle only after more than the idle frames without a step")
	{
		CHECK_FALSE(IsExposureViewIdle(100, 100));
		CHECK_FALSE(IsExposureViewIdle(100 + k_ExposureViewMaxIdleFrames, 100));
		CHECK(IsExposureViewIdle(101 + k_ExposureViewMaxIdleFrames, 100));
		CHECK_FALSE(IsExposureViewIdle(5, 10));
	}
}
