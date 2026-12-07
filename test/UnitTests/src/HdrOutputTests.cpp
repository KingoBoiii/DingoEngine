#include <doctest/doctest.h>

#include <DingoEngine/Windowing/DisplayMode.h>
#include "DingoEngine/Graphics/HdrOutputMath.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

// HdrOutput.glsl and the ToneMapping.glsl it builds on, compiled as C++ over GLM (see ToneMappingTests.cpp).
namespace GlslHdrOutput
{
	using glm::vec3;
	using glm::mat3;
	using glm::clamp;
	using glm::isnan;
	using glm::lessThan;
	using glm::max;
	using glm::min;
	using glm::mix;
	using glm::pow;
	using glm::lessThanEqual;

	inline float max(float a, double b) { return (std::max)(a, static_cast<float>(b)); }
	inline vec3 operator*(double a, const vec3& v) { return static_cast<float>(a) * v; }
	inline vec3 operator+(const vec3& v, double a) { return v + static_cast<float>(a); }
	inline vec3 clamp(const vec3& v, double low, double high) { return glm::clamp(v, static_cast<float>(low), static_cast<float>(high)); }

#include "DingoEngine/Graphics/Shaders/ToneMapping.glsl"
#include "DingoEngine/Graphics/Shaders/HdrOutput.glsl"
}

using namespace GlslHdrOutput;
using Dingo::HdrOutputMode;
using Dingo::HdrOutputSettings;
using Dingo::Internal::ChooseHdrOutput;
using Dingo::Internal::DisplayHdrInfo;
using Dingo::Internal::EncodedPeak;
using Dingo::Internal::HdrOutputFormat;
using Dingo::Internal::ResolveHdrNits;

namespace
{
	constexpr float k_Knee = 0.8f;
	constexpr float k_White = 4.0f;
	const float k_E = EncodedPeak(1000.0f, 203.0f);

	float Pq(float nits)
	{
		return PqEncode(vec3(nits / 10000.0f)).r;
	}

	float Peak(const vec3& c)
	{
		return (std::max)(c.r, (std::max)(c.g, c.b));
	}

	bool Same(const vec3& a, const vec3& b)
	{
		return std::memcmp(&a, &b, sizeof(vec3)) == 0;
	}

	vec3 HdrCurve(int op, const vec3& c, float e)
	{
		return ToneMapHdr(c, op, k_Knee, k_White, e);
	}
}

TEST_SUITE("HdrOutput")
{
	TEST_CASE("PQ: reference points, round trip, strictly increasing")
	{
		CHECK(Pq(0.0f) == doctest::Approx(7.31e-7).epsilon(0.01).scale(0.0));
		CHECK(Pq(100.0f) == doctest::Approx(0.5081).epsilon(1e-4));
		CHECK(Pq(203.0f) == doctest::Approx(0.5807).epsilon(1e-4));
		CHECK(std::lround(Pq(203.0f) * 1023.0f) == 594);
		CHECK(Pq(1000.0f) == doctest::Approx(0.7518).epsilon(1e-4));
		CHECK(Pq(10000.0f) == doctest::Approx(1.0).epsilon(1e-4));

		float previous = -1.0f;
		for (float nits = 0.0f; nits <= 10000.0f; nits += 7.0f)
		{
			const float code = Pq(nits);
			CHECK(code > previous);
			previous = code;
			const float back = PqDecode(vec3(code)).r * 10000.0f;
			CHECK(back == doctest::Approx(nits).epsilon(2e-3).scale(1e-2));
		}
	}

	TEST_CASE("Rec.709 to Rec.2020: rows, white, inverse")
	{
		const vec3 white = Rec709ToRec2020(vec3(1.0f));
		CHECK(white.r == doctest::Approx(1.0).epsilon(1e-5));
		CHECK(white.g == doctest::Approx(1.0).epsilon(1e-5));
		CHECK(white.b == doctest::Approx(1.0).epsilon(1e-5));

		const vec3 red = Rec709ToRec2020(vec3(1.0f, 0.0f, 0.0f));
		CHECK(red.r == doctest::Approx(0.6274).epsilon(1e-4));
		CHECK(red.g == doctest::Approx(0.0691).epsilon(1e-3));
		CHECK(red.b == doctest::Approx(0.0164).epsilon(1e-3));

		for (const vec3& c : { vec3(1.0f, 0.0f, 0.0f), vec3(0.0f, 1.0f, 0.0f), vec3(0.0f, 0.0f, 1.0f), vec3(0.3f, 2.0f, 0.7f) })
		{
			const vec3 back = Rec2020ToRec709(Rec709ToRec2020(c));
			CHECK(back.r == doctest::Approx(c.r).scale(1.0).epsilon(1e-5));
			CHECK(back.g == doctest::Approx(c.g).scale(1.0).epsilon(1e-5));
			CHECK(back.b == doctest::Approx(c.b).scale(1.0).epsilon(1e-5));
		}
	}

	TEST_CASE("extended sRGB round-trips past 1 and gives the encoded peak")
	{
		for (float x = 0.0f; x <= 8.0f; x += 0.01f)
			CHECK(SrgbToLinearExt(LinearToSrgbExt(vec3(x))).r == doctest::Approx(x).epsilon(1e-5).scale(1.0));
		CHECK(LinearToSrgbExt(vec3(4.92611f)).r == doctest::Approx(1.9951).epsilon(1e-4));
		CHECK(k_E == doctest::Approx(1.995).epsilon(1e-3));
		CHECK(LinearToSrgbExt(vec3(-1.0f)).r == 0.0f);
	}

	TEST_CASE("Soft: the SDR curve under the knee and at E = 1, E at max(white, E)")
	{
		const vec3 below(0.1f, 0.5f, 0.79f);
		CHECK(Same(ToneMapSoftHdr(below, k_Knee, k_White, k_E), ToneMapSoft(below, k_Knee, k_White)));

		for (float x = 0.0f; x <= 20.0f; x += 0.05f)
		{
			const vec3 c(x, 0.5f * x, 0.25f * x);
			const vec3 sdr = ToneMapSoft(c, k_Knee, k_White);
			const vec3 hdr = ToneMapSoftHdr(c, k_Knee, k_White, 1.0f);
			CHECK(hdr.r == doctest::Approx(sdr.r).epsilon(1e-6).scale(1.0));
		}

		CHECK(Peak(ToneMapSoftHdr(vec3(k_White), k_Knee, k_White, k_E)) == doctest::Approx(k_E));
		CHECK(Peak(ToneMapSoftHdr(vec3(1.5f), k_Knee, 1.5f, k_E)) < k_E);
		CHECK(Peak(ToneMapSoftHdr(vec3(k_E), k_Knee, 1.5f, k_E)) == doctest::Approx(k_E));
	}

	TEST_CASE("Neutral and ACES: the SDR curve below their junctions")
	{
		for (float x = 0.0f; x < 0.76f; x += 0.01f)
		{
			const vec3 c(x, 0.6f * x, 0.2f * x);
			CHECK(Same(ToneMapNeutralHdr(c, k_E), ToneMapNeutral(c)));
		}
		for (float x = 0.0f; x < k_AcesJunction; x += 0.01f)
		{
			const vec3 c(x, 0.6f * x, 0.2f * x);
			CHECK(Same(ToneMapAcesHdr(c, k_E), ToneMapACES(c)));
		}

		CHECK(ToneMapACES(vec3(k_AcesJunction)).r == doctest::Approx(0.8).epsilon(1e-5));
		const float h = 1e-3f;
		const float slope = (ToneMapACES(vec3(k_AcesJunction + h)).r - ToneMapACES(vec3(k_AcesJunction - h)).r) / (2.0f * h);
		CHECK(slope == doctest::Approx(k_AcesJunctionSlope).epsilon(1e-3));
	}

	TEST_CASE("every HDR curve rises, stays at most E and is C1 at its junction")
	{
		for (float e : { 1.0f, 1.3f, k_E, 3.5f })
		{
			for (int op : { TONEMAP_SOFT, TONEMAP_ACES, TONEMAP_NEUTRAL })
			{
				CAPTURE(e);
				CAPTURE(op);
				float previous = -1.0f;
				bool rises = true;
				bool bounded = true;
				for (float x = 0.0f; x <= 64.0f; x += 0.01f)
				{
					const float y = HdrCurve(op, vec3(x), e).r;
					rises = rises && y >= previous - 1e-6f;
					bounded = bounded && y <= e + 1e-5f;
					previous = y;
				}
				CHECK(rises);
				CHECK(bounded);
			}

			// Second-order one-sided quotients: a first-order one would read the shoulder's curvature as a kink.
			auto checkC1 = [&](int op, float junction)
			{
				CAPTURE(op);
				const float h = 1e-3f;
				auto f = [&](float x) { return HdrCurve(op, vec3(x), e).r; };
				const float left = (3.0f * f(junction) - 4.0f * f(junction - h) + f(junction - 2.0f * h)) / (2.0f * h);
				const float right = (-3.0f * f(junction) + 4.0f * f(junction + h) - f(junction + 2.0f * h)) / (2.0f * h);
				CHECK(std::abs(left - right) < 1e-3f);
			};
			checkC1(TONEMAP_SOFT, k_Knee);
			checkC1(TONEMAP_ACES, k_AcesJunction);
			checkC1(TONEMAP_NEUTRAL, 0.76f + 0.04f);
		}
	}

	TEST_CASE("None clips at paper white, and non-finite input turns finite")
	{
		CHECK(Same(HdrCurve(TONEMAP_NONE, vec3(2.0f, 0.5f, 7.0f), k_E), vec3(1.0f, 0.5f, 1.0f)));

		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();
		for (int op : { TONEMAP_NONE, TONEMAP_SOFT, TONEMAP_ACES, TONEMAP_NEUTRAL })
		{
			const vec3 mapped = HdrCurve(op, vec3(nan, inf, 2.0f), k_E);
			CHECK(std::isfinite(mapped.r));
			CHECK(std::isfinite(mapped.g));
			CHECK(std::isfinite(mapped.b));
			CHECK(Peak(mapped) <= k_E + 1e-5f);
		}
	}

	TEST_CASE("ChooseHdrOutput over every mode, display state and format list")
	{
		using F = HdrOutputFormat;
		const HdrOutputMode modes[] = { HdrOutputMode::Off, HdrOutputMode::Auto, HdrOutputMode::HDR10, HdrOutputMode::ScRGB, static_cast<HdrOutputMode>(200) };
		for (HdrOutputMode mode : modes)
			for (bool hdr10 : { false, true })
				for (bool scRgb : { false, true })
				{
					CHECK(ChooseHdrOutput(mode, false, hdr10, scRgb) == F::Sdr);

					F expected = F::Sdr;
					if (mode == HdrOutputMode::Auto || mode == HdrOutputMode::HDR10)
						expected = hdr10 ? F::Hdr10 : scRgb ? F::ScRgb : F::Sdr;
					else if (mode == HdrOutputMode::ScRGB)
						expected = scRgb ? F::ScRgb : hdr10 ? F::Hdr10 : F::Sdr;
					CHECK(ChooseHdrOutput(mode, true, hdr10, scRgb) == expected);
				}
	}

	TEST_CASE("ResolveHdrNits: request, then the display, then 1000 / 203, clamped")
	{
		const DisplayHdrInfo unknown;
		DisplayHdrInfo display;
		display.Known = true;
		display.HdrOn = true;
		display.Peak = 600.0f;
		display.SdrWhite = 240.0f;

		auto nits = ResolveHdrNits({}, unknown);
		CHECK(nits.Peak == 1000.0f);
		CHECK(nits.PaperWhite == 203.0f);

		nits = ResolveHdrNits({}, display);
		CHECK(nits.Peak == 600.0f);
		CHECK(nits.PaperWhite == 240.0f);

		nits = ResolveHdrNits({ HdrOutputMode::Auto, 300.0f, 1500.0f }, display);
		CHECK(nits.Peak == 1500.0f);
		CHECK(nits.PaperWhite == 300.0f);

		nits = ResolveHdrNits({ HdrOutputMode::Auto, 10.0f, 50000.0f }, unknown);
		CHECK(nits.Peak == 10000.0f);
		CHECK(nits.PaperWhite == 80.0f);

		nits = ResolveHdrNits({ HdrOutputMode::Auto, 400.0f, 100.0f }, unknown);
		CHECK(nits.Peak == 100.0f);
		CHECK(nits.PaperWhite == 100.0f);

		const float nan = std::numeric_limits<float>::quiet_NaN();
		const float inf = std::numeric_limits<float>::infinity();
		nits = ResolveHdrNits({ HdrOutputMode::Auto, nan, inf }, unknown);
		CHECK(nits.Peak == 1000.0f);
		CHECK(nits.PaperWhite == 203.0f);

		CHECK(EncodedPeak(100.0f, 203.0f) == 1.0f);
		CHECK(EncodedPeak(nan, 203.0f) == 1.0f);
	}

	TEST_CASE("HdrOutputMode names")
	{
		CHECK(std::strcmp(Dingo::ToString(HdrOutputMode::Off), "Off") == 0);
		CHECK(std::strcmp(Dingo::ToString(HdrOutputMode::Auto), "Auto") == 0);
		CHECK(std::strcmp(Dingo::ToString(HdrOutputMode::HDR10), "HDR10") == 0);
		CHECK(std::strcmp(Dingo::ToString(HdrOutputMode::ScRGB), "ScRGB") == 0);
		CHECK(HdrOutputSettings{} == HdrOutputSettings{ HdrOutputMode::Off, 0.0f, 0.0f });
	}
}
