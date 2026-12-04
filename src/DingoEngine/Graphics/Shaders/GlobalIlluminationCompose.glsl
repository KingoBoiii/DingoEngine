// Combines one irradiance volume's baked channels into the probes Renderer3D's lit shaders sample, once per
// volume (push constants x = slot, y = probe count, z = channel count, w = first output probe). Channel c of
// slot s is scaled by Scales[s * 18 + c]; the sky channel also by the live sky's mean radiance, or the linear
// ambient without an environment. Output per probe: (L0, sky visibility or -1), then L1 1..3 with the offset's
// x, y, z in w. Mirrors Internal::GI::ComposeProbe (GICompose.cpp) and ComposeData (GICompose.h).

#type compute
#version 450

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

void main()
{
	uint probe = gl_GlobalInvocationID.x;
	uint probeCount = P.y;
	if (probe >= probeCount)
		return;

	vec3 skyRadiance = Sky.x > 0.5 ? max(Sh[0].rgb * (0.282095 * Sky.y), vec3(0.0)) : Ambient.rgb;
	vec3 c0 = vec3(0.0);
	vec3 c1 = vec3(0.0);
	vec3 c2 = vec3(0.0);
	vec3 c3 = vec3(0.0);
	for (uint channel = 0u; channel < P.z; ++channel)
	{
		vec3 scale = Scales[P.x * 18u + channel].rgb;
		if (channel == 0u)
			scale *= skyRadiance;
		if (scale == vec3(0.0))
			continue;
		uint at = probeCount * 2u + (channel * probeCount + probe) * 6u;
		vec2 h0 = unpackHalf2x16(Source[at]);
		vec2 h1 = unpackHalf2x16(Source[at + 1u]);
		vec2 h2 = unpackHalf2x16(Source[at + 2u]);
		vec2 h3 = unpackHalf2x16(Source[at + 3u]);
		vec2 h4 = unpackHalf2x16(Source[at + 4u]);
		vec2 h5 = unpackHalf2x16(Source[at + 5u]);
		c0 += scale * vec3(h0.x, h0.y, h1.x);
		c1 += scale * vec3(h1.y, h2.x, h2.y);
		c2 += scale * vec3(h3.x, h3.y, h4.x);
		c3 += scale * vec3(h4.y, h5.x, h5.y);
	}

	vec2 offsetXY = unpackHalf2x16(Source[probe * 2u]);
	vec2 offsetZSky = unpackHalf2x16(Source[probe * 2u + 1u]);
	uint out0 = (P.w + probe) * 4u;
	Probes[out0] = vec4(c0, offsetZSky.y);
	Probes[out0 + 1u] = vec4(c1, offsetXY.x);
	Probes[out0 + 2u] = vec4(c2, offsetXY.y);
	Probes[out0 + 3u] = vec4(c3, offsetZSky.x);
}
