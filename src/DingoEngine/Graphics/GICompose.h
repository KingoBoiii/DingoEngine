#pragma once
#include "DingoEngine/Graphics/IrradianceVolume.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace Dingo::Internal::GI
{

	constexpr uint32_t k_MaxVolumes = 4;
	constexpr uint32_t k_MaxChannels = 2 + IrradianceVolumeData::k_MaxSunChannels;
	constexpr float k_MinPathToleranceDegrees = 5.0f;

	// std430, mirrored by DE_GIVolumeRecord in GlobalIllumination.glsl.
	struct VolumeRecord
	{
		glm::vec4 Origin{ 0.0f };  // xyz = world position of probe (0, 0, 0) before its offset, w = 1 / atlas width
		glm::vec4 Spacing{ 0.0f }; // xyz = probe spacing, w = 1 / atlas height
		glm::ivec4 Counts{ 0 };    // xyz = probes per axis, w = the volume's first probe in DE_GIProbes
		glm::vec4 Params{ 0.0f };  // x = normal bias, y = view bias, z = atlas tiles per row
	};
	static_assert(sizeof(VolumeRecord) == 64, "VolumeRecord must match DE_GIVolumeRecord in GlobalIllumination.glsl");

	// std140, mirrored by GIComposeData in GlobalIlluminationCompose.glsl.
	struct ComposeData
	{
		glm::vec4 Sky{ 0.0f };     // x = 1: the sky channel scales by the environment's mean radiance (DE_EnvironmentSh) times y
		glm::vec4 Ambient{ 0.0f }; // rgb = the linear ambient that scales the sky channel without an environment
		glm::vec4 Scales[k_MaxVolumes * k_MaxChannels] = {}; // volume v, channel c at [v * k_MaxChannels + c]: rgb multiplier
	};
	static_assert(sizeof(ComposeData) == 32 + 16 * k_MaxVolumes * k_MaxChannels, "ComposeData must match GIComposeData in GlobalIlluminationCompose.glsl");

	// One combined probe: C0 = (L0 rgb, sky visibility or -1), C1..C3 = (L1 coefficient 1..3 rgb, offset x, y, z),
	// C4 = (the summed L2 band's zonal coefficient about the summed L1's axis, 0): the L1 + ZH3 record.
	struct ComposedProbe
	{
		glm::vec4 C[5];
	};
	static_assert(sizeof(ComposedProbe) == 80, "a composed probe is five vec4");

	// The piecewise sRGB decode of Brdf.glsl's SrgbToLinear, negatives clamped to 0.
	glm::vec3 SrgbToLinear(const glm::vec3& color);

	// Radians a light may lie off the path of `keys` (unit travel directions in path order) and still get
	// the whole of their bounce: `degrees` when positive, else half the mean angle between neighbouring
	// keys, at least k_MinPathToleranceDegrees.
	float ResolvePathTolerance(const glm::vec3* keys, uint32_t count, float degrees);

	struct SunMatch
	{
		uint32_t First = 0;  // the key before the light along the path
		float Blend = 0.0f;  // weight of key First + 1; key First gets 1 - Blend
		float Fade = 0.0f;   // 1 within the tolerance of the path, 0 past twice it
	};

	// Where the light travelling along `direction` (unit) lies on the path through `keys`: its two
	// neighbouring keys, weighted by angle along the great-circle arc between them, faded by its angle off
	// the nearest arc. Past either end of the path the end key takes it all.
	SunMatch MatchSunPath(const glm::vec3* keys, uint32_t count, const glm::vec3& direction, float tolerance);

	// The rgb multiplier of every channel of a volume: Sky = intensity (the shader also applies the live
	// sky), Static = intensity, Sun[k] = intensity x the decoded colours of the lights matched to key k.
	// `lightDirections`/`lightColors` are CameraData's (travel direction; colour x intensity, sRGB-encoded).
	void ComputeChannelScales(const IrradianceVolumeData& data, const GIVolumeSettings& settings, const glm::vec4* lightDirections,
		const glm::vec4* lightColors, uint32_t lightCount, glm::vec4* scales);

	// The record of a volume whose entity sits at `origin`, with its first probe at `probeBase`.
	VolumeRecord MakeVolumeRecord(const IrradianceVolumeData& data, const glm::vec3& origin, const GIVolumeSettings& settings, uint32_t probeBase);

	// The compose kernel on the CPU: probe `probe` of a source laid out as the GPU buffer (two ProbeState
	// words per probe, then ChannelSh), with channel c scaled by scales[c] (the sky scale included). The L2
	// channels add as full SH; only the sum is reduced to ZH3.
	ComposedProbe ComposeProbe(const uint32_t* source, uint32_t probeCount, uint32_t channelCount, uint32_t probe, const glm::vec3* scales);

	// The GPU source layout of `data`: two ProbeState words per probe, then ChannelSh.
	std::vector<uint32_t> BuildSourceWords(const IrradianceVolumeData& data);

}
