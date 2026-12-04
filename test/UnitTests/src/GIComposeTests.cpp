#include <doctest/doctest.h>

#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/GIShaderMath.h"
#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <glm/gtc/constants.hpp>

#include <cmath>
#include <vector>

using namespace Dingo;
using namespace Dingo::Internal;

namespace
{
	// Travel direction of a sun at `degrees` along a vertical great circle (the xy plane).
	glm::vec3 Travel(float degrees)
	{
		const float radians = glm::radians(degrees);
		return -glm::vec3(std::cos(radians), std::sin(radians), 0.0f);
	}

	// Travel direction `offDegrees` out of the xy plane, at `degrees` along the circle.
	glm::vec3 TravelOff(float degrees, float offDegrees)
	{
		const float radians = glm::radians(degrees);
		const float off = glm::radians(offDegrees);
		return -glm::vec3(std::cos(radians) * std::cos(off), std::sin(radians) * std::cos(off), std::sin(off));
	}

	IrradianceVolumeData ChannelData(uint32_t suns)
	{
		IrradianceVolumeData data;
		data.Counts = glm::uvec3(2u, 1u, 1u);
		data.Channels.push_back({ GIChannelKind::Sky, glm::vec3(0.0f) });
		data.Channels.push_back({ GIChannelKind::Static, glm::vec3(0.0f) });
		for (uint32_t k = 0; k < suns; ++k)
			data.Channels.push_back({ GIChannelKind::Sun, Travel(30.0f + 30.0f * static_cast<float>(k)) });
		return data;
	}
}

TEST_CASE("GI compose: a light on the baked path blends its two neighbouring keys")
{
	const glm::vec3 keys[3] = { Travel(30.0f), Travel(60.0f), Travel(90.0f) };
	const float tolerance = GI::ResolvePathTolerance(keys, 3, 0.0f);
	CHECK(tolerance == doctest::Approx(glm::radians(15.0f)).epsilon(1e-4));

	GI::SunMatch match = GI::MatchSunPath(keys, 3, Travel(45.0f), tolerance);
	CHECK(match.First == 0);
	CHECK(match.Blend == doctest::Approx(0.5f).epsilon(1e-4));
	CHECK(match.Fade == doctest::Approx(1.0f));

	match = GI::MatchSunPath(keys, 3, Travel(80.0f), tolerance);
	CHECK(match.First == 1);
	CHECK(match.Blend == doctest::Approx(2.0f / 3.0f).epsilon(1e-4));

	match = GI::MatchSunPath(keys, 3, Travel(30.0f), tolerance);
	CHECK(match.First == 0);
	CHECK(match.Blend == doctest::Approx(0.0f).epsilon(1e-4));
	CHECK(match.Fade == doctest::Approx(1.0f));
}

TEST_CASE("GI compose: the bounce fades out between one and two tolerances off the path")
{
	const glm::vec3 keys[3] = { Travel(30.0f), Travel(60.0f), Travel(90.0f) };
	const float tolerance = glm::radians(10.0f);

	CHECK(GI::MatchSunPath(keys, 3, TravelOff(50.0f, 9.0f), tolerance).Fade == doctest::Approx(1.0f));
	CHECK(GI::MatchSunPath(keys, 3, TravelOff(50.0f, 15.0f), tolerance).Fade == doctest::Approx(0.5f).epsilon(1e-3));
	CHECK(GI::MatchSunPath(keys, 3, TravelOff(50.0f, 21.0f), tolerance).Fade == doctest::Approx(0.0f));

	// Past the end of the path the end key takes it all, faded by the angle to it.
	const GI::SunMatch beyond = GI::MatchSunPath(keys, 3, Travel(105.0f), tolerance);
	CHECK(beyond.First + (beyond.Blend > 0.5f ? 1u : 0u) == 2u);
	CHECK(beyond.Fade == doctest::Approx(0.5f).epsilon(1e-3));

	// The moon of a great-circle day path travels along -SunTravel, which is the sun's direction half a
	// turn later: on the same circle, so it matches the keys around it.
	const GI::SunMatch moon = GI::MatchSunPath(keys, 3, -Travel(210.0f), tolerance);
	CHECK(moon.Fade == doctest::Approx(1.0f));
	CHECK(moon.First == 0);
	CHECK(moon.Blend == doctest::Approx(0.0f).epsilon(1e-3));
}

TEST_CASE("GI compose: an explicit tolerance wins, a single key or tight keys take the 5 degree floor")
{
	const glm::vec3 one[1] = { Travel(45.0f) };
	CHECK(GI::ResolvePathTolerance(one, 1, 0.0f) == doctest::Approx(glm::radians(5.0f)));
	const glm::vec3 tight[2] = { Travel(45.0f), Travel(47.0f) };
	CHECK(GI::ResolvePathTolerance(tight, 2, 0.0f) == doctest::Approx(glm::radians(5.0f)));
	CHECK(GI::ResolvePathTolerance(tight, 2, 20.0f) == doctest::Approx(glm::radians(20.0f)));

	const GI::SunMatch match = GI::MatchSunPath(one, 1, TravelOff(45.0f, 7.5f), glm::radians(5.0f));
	CHECK(match.First == 0);
	CHECK(match.Fade == doctest::Approx(0.5f).epsilon(1e-3));
}

TEST_CASE("GI compose: channel scales decode the light colours and carry the intensity")
{
	const IrradianceVolumeData data = ChannelData(3);
	GIVolumeSettings settings;
	settings.Intensity = 2.0f;

	const glm::vec4 directions[2] = { glm::vec4(Travel(45.0f), 0.0f), glm::vec4(Travel(170.0f), 0.0f) };
	const glm::vec4 colors[2] = { glm::vec4(1.0f, 0.5f, 0.0f, 0.0f), glm::vec4(1.0f) };
	glm::vec4 scales[GI::k_MaxChannels];
	GI::ComputeChannelScales(data, settings, directions, colors, 2, scales);

	const glm::vec3 decoded = GI::SrgbToLinear(glm::vec3(1.0f, 0.5f, 0.0f));
	CHECK(decoded.y == doctest::Approx(0.21404f).epsilon(1e-3));
	CHECK(glm::vec3(scales[0]) == glm::vec3(2.0f));
	CHECK(glm::vec3(scales[1]) == glm::vec3(2.0f));
	for (int c = 0; c < 3; ++c)
	{
		CHECK(scales[2][c] == doctest::Approx(decoded[c]).epsilon(1e-4));
		CHECK(scales[3][c] == doctest::Approx(decoded[c]).epsilon(1e-4));
		CHECK(scales[4][c] == doctest::Approx(0.0f));
	}
	for (uint32_t c = 5; c < GI::k_MaxChannels; ++c)
		CHECK(glm::vec3(scales[c]) == glm::vec3(0.0f));
}

TEST_CASE("GI compose: the CPU compose sums the scaled channels, copies the probe state and reduces L2 to ZH3")
{
	IrradianceVolumeData data = ChannelData(1);
	const uint32_t probes = data.GetProbeCount();
	data.ProbeState = { FloatToSignedHalf(0.25f), FloatToSignedHalf(-0.5f), FloatToSignedHalf(0.125f), FloatToSignedHalf(0.75f),
		0, 0, 0, FloatToSignedHalf(-1.0f) };
	data.ChannelSh.resize(static_cast<size_t>(probes) * 3 * k_DgiShWords);
	for (uint32_t channel = 0; channel < 3; ++channel)
	{
		for (uint32_t probe = 0; probe < probes; ++probe)
		{
			uint32_t* words = data.ChannelSh.data() + (static_cast<size_t>(channel) * probes + probe) * k_DgiShWords;
			for (uint32_t w = 0; w < k_DgiShWords; ++w)
			{
				const float low = static_cast<float>(channel + 1) * 0.5f + static_cast<float>(w) * 0.125f;
				words[w] = PackHalf2(low, -low);
			}
		}
	}

	const std::vector<uint32_t> source = GI::BuildSourceWords(data);
	const glm::vec3 scales[3] = { glm::vec3(1.0f, 0.0f, 2.0f), glm::vec3(0.5f), glm::vec3(0.0f) };
	const GI::ComposedProbe probe0 = GI::ComposeProbe(source.data(), probes, 3, 0, scales);
	CHECK(probe0.C[0].w == doctest::Approx(0.75f));
	CHECK(probe0.C[1].w == doctest::Approx(0.25f));
	CHECK(probe0.C[2].w == doctest::Approx(-0.5f));
	CHECK(probe0.C[3].w == doctest::Approx(0.125f));
	// Half k of a channel is word k / 2 (low first); coefficient i takes halves 3i..3i+2.
	glm::vec3 summed[k_DgiShCoefficients] = {};
	for (uint32_t i = 0; i < k_DgiShCoefficients; ++i)
	{
		for (int component = 0; component < 3; ++component)
		{
			const uint32_t half = i * 3 + static_cast<uint32_t>(component);
			float expected = 0.0f;
			for (uint32_t channel = 0; channel < 3; ++channel)
			{
				const float low = static_cast<float>(channel + 1) * 0.5f + static_cast<float>(half / 2) * 0.125f;
				expected += scales[channel][component] * (half % 2 == 0 ? low : -low);
			}
			summed[i][component] = expected;
			if (i < 4)
				CHECK(probe0.C[i][component] == doctest::Approx(expected));
		}
	}

	const glm::vec3 axis = GlslGi::DE_GIZh3Axis(summed[1], summed[2], summed[3]);
	const glm::vec3 zh = GlslGi::DE_GIZh3Coefficient(summed[4], summed[5], summed[6], summed[7], summed[8], axis);
	for (int component = 0; component < 3; ++component)
		CHECK(probe0.C[4][component] == doctest::Approx(zh[component]).epsilon(1e-4));
	CHECK(probe0.C[4].w == 0.0f);

	const GI::ComposedProbe probe1 = GI::ComposeProbe(source.data(), probes, 3, 1, scales);
	CHECK(probe1.C[0].w == doctest::Approx(-1.0f));
}

TEST_CASE("GI compose: channels with orthogonal L1 axes reduce to ZH3 after the sum, not before")
{
	const auto pack = [](const glm::vec3 (&c)[k_DgiShCoefficients], uint32_t* words) {
		float halves[2 * k_DgiShWords] = {};
		for (uint32_t k = 0; k < k_DgiShCoefficients; ++k)
			for (int component = 0; component < 3; ++component)
				halves[k * 3 + component] = c[k][component];
		for (uint32_t w = 0; w < k_DgiShWords; ++w)
			words[w] = PackHalf2(halves[w * 2], halves[w * 2 + 1]);
	};

	glm::vec3 alongX[k_DgiShCoefficients] = {};
	alongX[3] = glm::vec3(1.0f);
	alongX[8] = glm::vec3(0.5f);
	glm::vec3 alongZ[k_DgiShCoefficients] = {};
	alongZ[2] = glm::vec3(1.0f);
	alongZ[6] = glm::vec3(0.5f);

	std::vector<uint32_t> source(2 + 2 * k_DgiShWords, 0u);
	pack(alongX, source.data() + 2);
	pack(alongZ, source.data() + 2 + k_DgiShWords);

	const glm::vec3 both[2] = { glm::vec3(1.0f), glm::vec3(1.0f) };
	const glm::vec3 onlyX[2] = { glm::vec3(1.0f), glm::vec3(0.0f) };
	const glm::vec3 onlyZ[2] = { glm::vec3(0.0f), glm::vec3(1.0f) };
	const GI::ComposedProbe sum = GI::ComposeProbe(source.data(), 1, 2, 0, both);
	const GI::ComposedProbe x = GI::ComposeProbe(source.data(), 1, 2, 0, onlyX);
	const GI::ComposedProbe z = GI::ComposeProbe(source.data(), 1, 2, 0, onlyZ);

	CHECK(glm::length(sum.C[4] - (x.C[4] + z.C[4])) > 0.1f);
	const glm::vec3 axis = GlslGi::DE_GIZh3Axis(glm::vec3(sum.C[1]), glm::vec3(sum.C[2]), glm::vec3(sum.C[3]));
	const glm::vec3 expected = GlslGi::DE_GIZh3Coefficient(alongX[4] + alongZ[4], alongX[5] + alongZ[5], alongX[6] + alongZ[6],
		alongX[7] + alongZ[7], alongX[8] + alongZ[8], axis);
	CHECK(glm::length(glm::vec3(sum.C[4]) - expected) <= 1e-3f);
}
