// Combines one irradiance volume's baked channels into the probes Renderer3D's lit shaders sample, once per
// volume (push constants x = slot, y = probe count, z = channel count, w = first output probe). Channel c of
// slot s is scaled by Scales[s * 18 + c]; the sky channel also by the live sky's mean radiance, or the linear
// ambient without an environment. Each channel is SH L2 (nine RGB coefficients); the sums are reduced to L1 + ZH3.
// Output per probe: (L0, sky visibility or -1), then L1 1..3 with the offset's x, y, z in w, then (the L2 band's
// zonal coefficient, 0). Mirrors Internal::GI::ComposeProbe (GICompose.cpp) and ComposeData (GICompose.h).

#type compute
#version 450

#include <DingoEngine/Brdf.glsl>
#include <DingoEngine/Ibl.glsl>
#include <DingoEngine/GlobalIlluminationMath.glsl>

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(push_constant) uniform PushData { uvec4 P; };

layout(std140, binding = 0) uniform GIComposeData
{
	vec4 Sky;     // x = 1: scale the sky channel by the environment, y = its intensity
	vec4 Ambient; // rgb = the linear ambient used without an environment
	vec4 Scales[72];
};

layout(std430, binding = 1) readonly buffer DE_GISource
{
	uint Source[];
};

layout(std430, binding = 2) readonly buffer DE_EnvironmentSh
{
	vec4 Sh[9];
};

layout(std430, binding = 3) buffer DE_GIProbesOut
{
	vec4 Probes[];
};

float SourceHalf(uint at, uint h)
{
	return unpackHalf2x16(Source[at + (h >> 1u)])[h & 1u];
}

void main()
{
	uint probe = gl_GlobalInvocationID.x;
	uint probeCount = P.y;
	if (probe >= probeCount)
		return;

	vec3 skyRadiance = Sky.x > 0.5 ? max(Sh[0].rgb * (0.282095 * Sky.y), vec3(0.0)) : Ambient.rgb;
	vec3 sh[9];
	for (int k = 0; k < 9; ++k)
		sh[k] = vec3(0.0);
	for (uint channel = 0u; channel < P.z; ++channel)
	{
		vec3 scale = Scales[P.x * 18u + channel].rgb;
		if (channel == 0u)
			scale *= skyRadiance;
		if (scale == vec3(0.0))
			continue;
		uint at = probeCount * 2u + (channel * probeCount + probe) * 14u;
		for (uint k = 0u; k < 9u; ++k)
			sh[k] += scale * vec3(SourceHalf(at, 3u * k), SourceHalf(at, 3u * k + 1u), SourceHalf(at, 3u * k + 2u));
	}

	vec3 zh = DE_GIZh3Coefficient(sh[4], sh[5], sh[6], sh[7], sh[8], DE_GIZh3Axis(sh[1], sh[2], sh[3]));

	vec2 offsetXY = unpackHalf2x16(Source[probe * 2u]);
	vec2 offsetZSky = unpackHalf2x16(Source[probe * 2u + 1u]);
	uint out0 = (P.w + probe) * 5u;
	Probes[out0] = vec4(sh[0], offsetZSky.y);
	Probes[out0 + 1u] = vec4(sh[1], offsetXY.x);
	Probes[out0 + 2u] = vec4(sh[2], offsetXY.y);
	Probes[out0 + 3u] = vec4(sh[3], offsetZSky.x);
	Probes[out0 + 4u] = vec4(zh, 0.0);
}
