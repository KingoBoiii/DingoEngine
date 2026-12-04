#include <doctest/doctest.h>

#include "DingoEngine/Core/Jobs.h"
#include "DingoEngine/Graphics/GIBaker.h"
#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/GIShaderMath.h"
#include "DingoEngine/Graphics/HalfFloat.h"
#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <glm/glm.hpp>
#include <glm/gtc/bitfield.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace GlslGiTest = GlslGi;

using namespace Dingo;
using namespace Dingo::Internal;

namespace
{
	using glm::vec3;

	void AddQuad(GI::BakeMesh& mesh, vec3 a, vec3 b, vec3 c, vec3 d)
	{
		const uint32_t base = static_cast<uint32_t>(mesh.Positions.size());
		mesh.Positions.insert(mesh.Positions.end(), { a, b, c, d });
		mesh.Indices.insert(mesh.Indices.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
	}

	// Faces point outwards, or inwards when inward is set.
	GI::BakeMesh Box(vec3 lo, vec3 hi, bool inward, vec3 albedo = vec3(0.8f))
	{
		GI::BakeMesh mesh;
		mesh.Albedo = albedo;
		const vec3 p[8] = {
			{ lo.x, lo.y, lo.z }, { hi.x, lo.y, lo.z }, { hi.x, hi.y, lo.z }, { lo.x, hi.y, lo.z },
			{ lo.x, lo.y, hi.z }, { hi.x, lo.y, hi.z }, { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z } };
		const int faces[6][4] = { { 0, 3, 2, 1 }, { 4, 5, 6, 7 }, { 0, 1, 5, 4 }, { 3, 7, 6, 2 }, { 0, 4, 7, 3 }, { 1, 2, 6, 5 } };
		for (const auto& f : faces)
		{
			if (inward)
				AddQuad(mesh, p[f[3]], p[f[2]], p[f[1]], p[f[0]]);
			else
				AddQuad(mesh, p[f[0]], p[f[1]], p[f[2]], p[f[3]]);
		}
		return mesh;
	}

	GI::BakeInput SmallInput(vec3 size, uint32_t rays = 64, uint32_t bounces = 1)
	{
		GI::BakeInput input;
		input.Size = size;
		input.Spacing = vec3(1.0f);
		input.Settings.RaysPerProbe = rays;
		input.Settings.Bounces = bounces;
		input.Settings.Seed = 7;
		return input;
	}

	IrradianceVolumeData Bake(const GI::BakeInput& input, GI::Baker& baker)
	{
		REQUIRE(baker.Begin(input));
		baker.Run();
		REQUIRE(baker.IsDone());
		REQUIRE(baker.GetResult().IsValid());
		return baker.GetResult();
	}

	vec3 Coefficient(const IrradianceVolumeData& data, uint32_t channel, uint32_t probe, int k)
	{
		const uint32_t* words = &data.ChannelSh[(static_cast<size_t>(channel) * data.GetProbeCount() + probe) * k_DgiShWords];
		vec3 c;
		for (int component = 0; component < 3; ++component)
		{
			const int half = k * 3 + component;
			c[component] = UnpackHalfWord(words[half / 2], half % 2);
		}
		return c;
	}

	vec3 Evaluate(const IrradianceVolumeData& data, uint32_t channel, uint32_t probe, vec3 n)
	{
		return GlslGiTest::DE_GIShL2IrradianceOverPi(Coefficient(data, channel, probe, 0), Coefficient(data, channel, probe, 1),
			Coefficient(data, channel, probe, 2), Coefficient(data, channel, probe, 3), Coefficient(data, channel, probe, 4),
			Coefficient(data, channel, probe, 5), Coefficient(data, channel, probe, 6), Coefficient(data, channel, probe, 7),
			Coefficient(data, channel, probe, 8), n);
	}

	float ProbeStateValue(const IrradianceVolumeData& data, uint32_t probe, int i)
	{
		return HalfToFloat(data.ProbeState[static_cast<size_t>(probe) * 4 + i]);
	}

	glm::vec2 AtlasTexel(const IrradianceVolumeData& data, int x, int y)
	{
		const size_t index = (static_cast<size_t>(y) * data.GetVisibilityWidth() + static_cast<size_t>(x)) * 2;
		return { HalfToFloat(data.Visibility[index]), HalfToFloat(data.Visibility[index + 1]) };
	}

	// What the sampling shader does: bilinear atlas fetch, 8-probe cage, DDGI weights, all from the quantised data.
	vec3 ShaderSample(const IrradianceVolumeData& data, uint32_t channel, vec3 world, vec3 normal, vec3 toCamera)
	{
		using namespace GlslGiTest;
		const vec3 biased = DE_GIBiasedPosition(world, normal, toCamera, data.NormalBias, data.ViewBias);
		const vec3 grid = (biased - data.LocalOrigin) / data.Spacing;
		const glm::ivec3 counts(data.Counts);
		const glm::ivec3 base = DE_GICageBase(grid, counts);
		const vec3 alpha = DE_GICageAlpha(grid, base, counts);

		vec3 sum(0.0f);
		float total = 0.0f;
		for (int corner = 0; corner < 8; ++corner)
		{
			const glm::ivec3 coords = DE_GICageCorner(base, corner, counts);
			const uint32_t probe = static_cast<uint32_t>(DE_GIProbeIndex(coords, counts));
			if (ProbeStateValue(data, probe, 3) < 0.0f)
				continue;
			const vec3 probePosition = data.LocalOrigin + vec3(coords) * data.Spacing
				+ vec3(ProbeStateValue(data, probe, 0), ProbeStateValue(data, probe, 1), ProbeStateValue(data, probe, 2));
			const vec3 direction = glm::normalize(biased - probePosition);
			const glm::vec2 texel = DE_GIAtlasTexel(direction, static_cast<int>(probe), static_cast<int>(data.VisibilityTilesPerRow)) - glm::vec2(0.5f);
			const int x0 = static_cast<int>(std::floor(texel.x));
			const int y0 = static_cast<int>(std::floor(texel.y));
			const float fx = texel.x - static_cast<float>(x0);
			const float fy = texel.y - static_cast<float>(y0);
			const glm::vec2 moments = glm::mix(glm::mix(AtlasTexel(data, x0, y0), AtlasTexel(data, x0 + 1, y0), fx),
				glm::mix(AtlasTexel(data, x0, y0 + 1), AtlasTexel(data, x0 + 1, y0 + 1), fx), fy);
			const float weight = DE_GIProbeWeight(world, normal, biased, probePosition, DE_GICornerTrilinear(alpha, corner), moments);
			sum += weight * Evaluate(data, channel, probe, normal);
			total += weight;
		}
		return total > 0.0f ? sum / total : vec3(0.0f);
	}

	GI::BakeInput RoomInput()
	{
		GI::BakeInput input = SmallInput(vec3(3.0f), 64, 2);
		GI::BakeMesh room = Box(vec3(-2.0f, -2.0f, -2.0f), vec3(2.0f, 2.0f, 2.0f), true);
		// An opening in the ceiling lets sky and sun in: drop the +y face (the fourth face, triangles 18..23).
		room.Indices.erase(room.Indices.begin() + 18, room.Indices.begin() + 24);
		input.Meshes.push_back(room);
		input.Meshes.push_back(Box(vec3(-0.3f, -2.0f, 0.4f), vec3(0.3f, 0.5f, 0.9f), false, vec3(0.2f, 0.7f, 0.2f)));
		GI::BakeMesh lamp = Box(vec3(1.5f, -1.9f, -1.9f), vec3(1.9f, -1.5f, -1.5f), false, vec3(0.5f));
		lamp.Emission = vec3(4.0f, 3.0f, 2.0f);
		input.Meshes.push_back(lamp);
		input.Settings.SunDirections = { glm::normalize(vec3(0.3f, -1.0f, 0.2f)), glm::normalize(vec3(-0.5f, -1.0f, 0.1f)) };
		return input;
	}
}

TEST_CASE("GI math: octahedral mapping round-trips and the tile border wraps")
{
	const vec3 directions[] = { glm::normalize(vec3(0.3f, 0.5f, 0.8f)), glm::normalize(vec3(-0.7f, 0.2f, -0.4f)),
		glm::normalize(vec3(0.1f, -0.9f, -0.35f)), vec3(0.0f, 0.0f, -1.0f), vec3(1.0f, 0.0f, 0.0f) };
	for (const vec3& d : directions)
	{
		const vec3 back = GlslGiTest::DE_GIOctDecode(GlslGiTest::DE_GIOctEncode(d));
		CHECK(glm::length(back - d) <= 1e-5f);
		const glm::vec2 texel = GlslGiTest::DE_GIVisibilityTexel(d);
		CHECK(texel.x >= 1.0f);
		CHECK(texel.x <= 9.0f);
		CHECK(texel.y >= 1.0f);
		CHECK(texel.y <= 9.0f);
	}
	for (int y = 0; y < 8; ++y)
		for (int x = 0; x < 8; ++x)
		{
			const vec3 d = GlslGiTest::DE_GIVisibilityTexelDirection(x, y);
			const glm::vec2 texel = GlslGiTest::DE_GIVisibilityTexel(d);
			CHECK(std::abs(texel.x - (static_cast<float>(x) + 1.5f)) <= 1e-4f);
			CHECK(std::abs(texel.y - (static_cast<float>(y) + 1.5f)) <= 1e-4f);
		}
}

TEST_CASE("GI baker: an empty scene sees a unit sky everywhere")
{
	GI::Baker baker;
	const IrradianceVolumeData data = Bake(SmallInput(vec3(2.0f)), baker);
	CHECK(data.Counts == glm::uvec3(3u));
	CHECK(data.Channels.size() == 2);
	for (uint32_t probe = 0; probe < data.GetProbeCount(); ++probe)
	{
		CHECK(ProbeStateValue(data, probe, 3) == doctest::Approx(1.0f));
		const vec3 l0 = Coefficient(data, 0, probe, 0) * 0.282095f;
		CHECK(l0.r == doctest::Approx(1.0f).epsilon(2e-3));
		CHECK(l0.g == doctest::Approx(1.0f).epsilon(2e-3));
		CHECK(glm::length(Evaluate(data, 1, probe, vec3(0.0f, 1.0f, 0.0f))) == 0.0f);
	}
	const vec3 sampled = baker.SampleField(0, vec3(0.2f, -0.3f, 0.4f), vec3(0.0f, 1.0f, 0.0f), vec3(0.0f, 1.0f, 0.0f));
	CHECK(sampled.r == doctest::Approx(1.0f).epsilon(0.05));
}

TEST_CASE("GI baker: a closed box gets no sky")
{
	GI::BakeInput input = SmallInput(vec3(2.0f), 64, 2);
	input.Meshes.push_back(Box(vec3(-3.0f), vec3(3.0f), true));
	GI::Baker baker;
	const IrradianceVolumeData data = Bake(input, baker);
	for (uint32_t probe = 0; probe < data.GetProbeCount(); ++probe)
	{
		CHECK(ProbeStateValue(data, probe, 3) == 0.0f);
		CHECK(glm::length(Coefficient(data, 0, probe, 0)) == 0.0f);
	}
}

TEST_CASE("GI baker: a sunlit red wall tints its Sun channel towards the wall")
{
	GI::BakeInput input = SmallInput(vec3(0.0f), 256, 0);
	GI::BakeMesh wall;
	wall.Albedo = vec3(0.9f, 0.1f, 0.1f);
	AddQuad(wall, vec3(1.0f, -5.0f, -5.0f), vec3(1.0f, -5.0f, 5.0f), vec3(1.0f, 5.0f, 5.0f), vec3(1.0f, 5.0f, -5.0f));
	input.Meshes.push_back(wall);
	input.Settings.SunDirections = { vec3(1.0f, 0.0f, 0.0f) };
	GI::Baker baker;
	const IrradianceVolumeData data = Bake(input, baker);
	REQUIRE(data.GetProbeCount() == 1);
	REQUIRE(data.Channels.size() == 3);
	CHECK(data.Channels[2].Kind == GIChannelKind::Sun);
	CHECK(ProbeStateValue(data, 0, 3) >= 0.0f);

	const vec3 l0 = Coefficient(data, 2, 0, 0);
	CHECK(l0.r > 0.1f);
	CHECK(l0.r > 5.0f * l0.g);
	const vec3 towards = Evaluate(data, 2, 0, vec3(1.0f, 0.0f, 0.0f));
	const vec3 away = Evaluate(data, 2, 0, vec3(-1.0f, 0.0f, 0.0f));
	CHECK(towards.r > 0.5f);
	CHECK(towards.r > 4.0f * away.r);
}

TEST_CASE("GI baker: probes lying on a closed room's faces are nudged inside and see no sky")
{
	GI::BakeInput input = SmallInput(vec3(2.0f), 64, 1);
	input.Meshes.push_back(Box(vec3(-1.0f), vec3(1.0f), true));
	GI::Baker baker;
	const IrradianceVolumeData data = Bake(input, baker);
	REQUIRE(data.Counts == glm::uvec3(3u));
	for (uint32_t probe = 0; probe < data.GetProbeCount(); ++probe)
	{
		CAPTURE(probe);
		CHECK(ProbeStateValue(data, probe, 3) == 0.0f);
		CHECK(glm::length(Coefficient(data, 0, probe, 0)) == 0.0f);
		const vec3 position = data.LocalOrigin + vec3(probe % 3, (probe / 3) % 3, probe / 9) * data.Spacing
			+ vec3(ProbeStateValue(data, probe, 0), ProbeStateValue(data, probe, 1), ProbeStateValue(data, probe, 2));
		CHECK(glm::all(glm::lessThan(glm::abs(position), vec3(0.999f))));
	}
	CHECK(data.NormalBias > 0.0f);
	CHECK(data.ViewBias > 0.0f);
}

TEST_CASE("GI baker: one thread and several give the same bytes")
{
	GI::BakeInput input = RoomInput();
	input.Spacing = vec3(1.0f);
	input.Size = vec3(3.0f);
	const uint32_t original = Jobs::GetWorkerCount();

	Jobs::SetWorkerCount(0);
	GI::Baker serial;
	const std::vector<uint8_t> serialBytes = EncodeIrradianceVolume(Bake(input, serial));

	Jobs::SetWorkerCount(3);
	const uint64_t dispatches = Jobs::DispatchCount();
	GI::Baker parallel;
	const std::vector<uint8_t> parallelBytes = EncodeIrradianceVolume(Bake(input, parallel));
	CHECK(Jobs::DispatchCount() > dispatches);

	Jobs::SetWorkerCount(original);
	CHECK(serialBytes == parallelBytes);
}

TEST_CASE("GI baker: a probe inside a wall is relocated out of a thin one and inactive in a thick one")
{
	const auto bakeSlab = [](float halfThickness) {
		GI::BakeInput input = SmallInput(vec3(2.0f, 0.0f, 0.0f), 128, 0);
		input.Meshes.push_back(Box(vec3(-halfThickness, -5.0f, -5.0f), vec3(halfThickness, 5.0f, 5.0f), false));
		GI::Baker baker;
		return Bake(input, baker);
	};

	const IrradianceVolumeData thin = bakeSlab(0.2f);
	REQUIRE(thin.GetProbeCount() == 3);
	CHECK(ProbeStateValue(thin, 1, 3) >= 0.0f);
	CHECK(std::abs(ProbeStateValue(thin, 1, 0)) > 0.2f);
	CHECK(std::abs(ProbeStateValue(thin, 1, 0)) <= 0.45f);

	const IrradianceVolumeData thick = bakeSlab(0.6f);
	CHECK(ProbeStateValue(thick, 1, 3) == -1.0f);
	CHECK(ProbeStateValue(thick, 0, 3) >= 0.0f);
	CHECK(ProbeStateValue(thick, 2, 3) >= 0.0f);
}

TEST_CASE("GI baker: the shader's sampling of the quantised data matches the baker's field")
{
	GI::Baker baker;
	const IrradianceVolumeData data = Bake(RoomInput(), baker);
	const vec3 points[] = { { 0.0f, -1.99f, 0.0f }, { -1.2f, -1.99f, -0.7f }, { 1.99f, 0.3f, 0.2f }, { 0.1f, 0.6f, -1.2f }, { -0.5f, 1.2f, 1.99f } };
	const vec3 normals[] = { { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, glm::normalize(vec3(0.3f, 0.8f, -0.5f)), { 0.0f, 0.0f, -1.0f } };
	const vec3 camera(0.0f, 0.0f, -1.5f);
	for (uint32_t channel = 0; channel < data.Channels.size(); ++channel)
	{
		for (int i = 0; i < 5; ++i)
		{
			const vec3 toCamera = glm::normalize(camera - points[i]);
			const vec3 expected = baker.SampleField(channel, points[i], normals[i], toCamera);
			const vec3 actual = ShaderSample(data, channel, points[i], normals[i], toCamera);
			CAPTURE(channel);
			CAPTURE(i);
			CHECK(glm::length(actual - expected) <= 1e-3f + 1e-2f * glm::length(expected));
		}
	}

	bool anyBounce = false;
	for (uint32_t probe = 0; probe < data.GetProbeCount(); ++probe)
		anyBounce = anyBounce || Coefficient(data, 1, probe, 0).r > 0.0f;
	CHECK(anyBounce);
}

TEST_CASE("GI baker: a volume over the probe cap is refused")
{
	GI::BakeInput input = SmallInput(vec3(100.0f, 100.0f, 10.0f));
	GI::Baker baker;
	std::string error;
	CHECK_FALSE(baker.Begin(input, &error));
	CHECK(error.find("probes") != std::string::npos);

	GI::BakeInput heavy = SmallInput(vec3(40.0f, 40.0f, 30.0f));
	heavy.Settings.RaysPerProbe = 4096;
	CHECK_FALSE(baker.Begin(heavy, &error));
	CHECK(error.find("RaysPerProbe") != std::string::npos);
}

TEST_CASE("GI math: ZH3 equals L2 for a zonal L2 band and falls back to +y")
{
	using namespace GlslGiTest;
	const vec3 axis = glm::normalize(vec3(0.3f, 0.8f, -0.5f));
	const vec3 l1Color(0.4f, 0.3f, 0.2f);
	const vec3 c0(1.0f, 0.8f, 0.6f);
	const vec3 c1 = l1Color * axis.y;
	const vec3 c2 = l1Color * axis.z;
	const vec3 c3 = l1Color * axis.x;
	const vec3 zonal(0.3f, -0.2f, 0.1f);
	vec3 band[5];
	for (int m = 0; m < 5; ++m)
		band[m] = zonal * (1.5853309f * DE_ShBasis(4 + m, axis));

	CHECK(glm::length(DE_GIZh3Axis(c1, c2, c3) - axis) <= 1e-5f);
	CHECK(glm::length(DE_GIZh3Coefficient(band[0], band[1], band[2], band[3], band[4], axis) - zonal) <= 1e-5f);

	const vec3 zh = DE_GIZh3Coefficient(band[0], band[1], band[2], band[3], band[4], axis);
	constexpr int k_Normals = 32;
	for (int i = 0; i < k_Normals; ++i)
	{
		const float y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / static_cast<float>(k_Normals);
		const float r = std::sqrt(1.0f - y * y);
		const float phi = static_cast<float>(i) * 2.39996323f;
		const vec3 n(r * std::cos(phi), y, r * std::sin(phi));
		const vec3 l2 = DE_ShIrradiance(c0, c1, c2, c3, band[0], band[1], band[2], band[3], band[4], n);
		const vec3 reduced = DE_GIShL1Zh3IrradianceOverPi(c0, c1, c2, c3, zh, n);
		CAPTURE(i);
		CHECK(glm::length(reduced - glm::max(l2, vec3(0.0f))) <= 1e-5f);
	}

	CHECK(DE_GIZh3Axis(vec3(0.0f), vec3(0.0f), vec3(0.0f)) == vec3(0.0f, 1.0f, 0.0f));
}

TEST_CASE("GI baker: a probe over a bright patch keeps its up-facing irradiance")
{
	constexpr float k_Ceiling = 0.2f;
	constexpr float k_Patch = 2.0f;
	GI::BakeInput input = SmallInput(vec3(0.0f), 1024, 0);

	GI::BakeMesh ceiling;
	ceiling.Albedo = vec3(0.0f);
	ceiling.Emission = vec3(k_Ceiling);
	AddQuad(ceiling, vec3(-50.0f, 0.6f, -50.0f), vec3(50.0f, 0.6f, -50.0f), vec3(50.0f, 0.6f, 50.0f), vec3(-50.0f, 0.6f, 50.0f));
	input.Meshes.push_back(ceiling);

	GI::BakeMesh patch;
	patch.Albedo = vec3(0.0f);
	patch.Emission = vec3(k_Patch);
	AddQuad(patch, vec3(-0.5f, -0.4f, -0.5f), vec3(-0.5f, -0.4f, 0.5f), vec3(0.5f, -0.4f, 0.5f), vec3(0.5f, -0.4f, -0.5f));
	input.Meshes.push_back(patch);

	GI::Baker baker;
	const IrradianceVolumeData data = Bake(input, baker);
	REQUIRE(data.GetProbeCount() == 1);
	REQUIRE(ProbeStateValue(data, 0, 3) >= 0.0f);

	const std::vector<uint32_t> source = GI::BuildSourceWords(data);
	const vec3 scales[2] = { vec3(0.0f), vec3(1.0f) };
	const GI::ComposedProbe probe = GI::ComposeProbe(source.data(), 1, 2, 0, scales);
	const auto evaluate = [&](vec3 n) {
		return GlslGiTest::DE_GIShL1Zh3IrradianceOverPi(vec3(probe.C[0]), vec3(probe.C[1]), vec3(probe.C[2]), vec3(probe.C[3]), vec3(probe.C[4]), n);
	};

	const vec3 up = evaluate(vec3(0.0f, 1.0f, 0.0f));
	CHECK(up.r >= 0.8f * k_Ceiling);
	CHECK(up.r <= 1.2f * k_Ceiling);

	constexpr float x = 1.25f;
	const float edge = x / std::sqrt(1.0f + x * x);
	const float formFactor = 4.0f / 3.14159265f * edge * std::atan(edge);
	const vec3 down = evaluate(vec3(0.0f, -1.0f, 0.0f));
	CHECK(down.r == doctest::Approx(k_Patch * formFactor).epsilon(0.05));

	const vec3 l1Up = vec3(probe.C[0]) * 0.282095f + vec3(probe.C[1]) * 0.488603f;
	CHECK(l1Up.r < 0.0f);
}

TEST_CASE("GI baker: probes on the edges of a room built from slab boxes stay inside it")
{
	constexpr float w = 2.0f, h = 3.0f, l = 2.0f, t = 0.3f;
	GI::BakeInput input = SmallInput(vec3(2.0f * w, h, 2.0f * l), 64, 1);
	const vec3 centre(0.0f, h * 0.5f, 0.0f);
	const auto slab = [&](vec3 lo, vec3 hi) { input.Meshes.push_back(Box(lo - centre, hi - centre, false)); };
	slab({ -w - t, -t, -l - t }, { w + t, 0.0f, l + t });
	slab({ -w - t, h, -l - t }, { w + t, h + t, l + t });
	slab({ w, 0.0f, -l - t }, { w + t, h, l + t });
	slab({ -w - t, 0.0f, -l - t }, { -w, h, l + t });
	slab({ -w - t, 0.0f, l }, { w + t, h, l + t });
	slab({ -w - t, 0.0f, -l - t }, { w + t, h, -l });
	GI::Baker baker;
	const IrradianceVolumeData data = Bake(input, baker);
	const glm::uvec3 n = data.Counts;
	uint32_t outside = 0, inactive = 0, sky = 0;
	for (uint32_t probe = 0; probe < data.GetProbeCount(); ++probe)
	{
		const vec3 position = data.LocalOrigin + vec3(probe % n.x, (probe / n.x) % n.y, probe / (n.x * n.y)) * data.Spacing
			+ vec3(ProbeStateValue(data, probe, 0), ProbeStateValue(data, probe, 1), ProbeStateValue(data, probe, 2));
		const bool in = std::abs(position.x) < w && std::abs(position.y) < h * 0.5f && std::abs(position.z) < l;
		outside += in ? 0 : 1;
		inactive += ProbeStateValue(data, probe, 3) < 0.0f ? 1 : 0;
		sky += ProbeStateValue(data, probe, 3) > 0.0f ? 1 : 0;
	}
	CHECK(outside == 0);
	CHECK(inactive == 0);
	CHECK(sky == 0);
}
