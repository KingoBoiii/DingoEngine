// Reading Renderer3D's irradiance volumes from a fragment shader: include it with
// <DingoEngine/GlobalIllumination.glsl> after Brdf.glsl, Ibl.glsl and Renderer3DCamera.glsl, whose GIParams it
// takes. Renderer3D binds DE_GIVolumes, DE_GIProbes and u_GIVisibility0..3 to a material by name.
//
// Bindings: DE_GI_VOLUMES_BINDING (24), DE_GI_PROBES_BINDING (25), DE_GI_VISIBILITY_BINDING (26, the four
// atlases at 26..29) unless defined first. The atlases are read with DE_GI_SAMPLER, a clamp linear sampler the
// shader already declares (u_EnvironmentSampler unless defined).
//
// Call DE_SampleGlobalIllumination only inside the uniform branch GIParams.x > 0.5, so a scene without a volume
// fetches nothing. It reads with explicit LOD only, so it may sit in non-uniform flow.
//
// Defining DE_GI_NO_VISIBILITY first leaves out the atlases and DE_SampleGlobalIllumination: only
// DE_SampleGlobalIlluminationAmbient remains, for media that have no surface to test visibility from.

#include <DingoEngine/GlobalIlluminationMath.glsl>

#ifndef DE_GI_VOLUMES_BINDING
#define DE_GI_VOLUMES_BINDING 24
#endif
#ifndef DE_GI_PROBES_BINDING
#define DE_GI_PROBES_BINDING 25
#endif
#ifndef DE_GI_VISIBILITY_BINDING
#define DE_GI_VISIBILITY_BINDING 26
#endif
#ifndef DE_GI_SAMPLER
#define DE_GI_SAMPLER u_EnvironmentSampler
#endif

// Mirrors Internal::GI::VolumeRecord (GICompose.h).
struct DE_GIVolumeRecord
{
	vec4 Origin;  // xyz = world position of probe (0, 0, 0) before its offset, w = 1 / atlas width
	vec4 Spacing; // xyz = probe spacing, w = 1 / atlas height
	ivec4 Counts; // xyz = probes per axis, w = first probe in GIProbes
	vec4 Params;  // x = normal bias, y = view bias, z = atlas tiles per row
};

layout(std430, binding = DE_GI_VOLUMES_BINDING) readonly buffer DE_GIVolumes
{
	DE_GIVolumeRecord GIVolumes[4];
};

// k_GIProbeVec4s vec4 per probe: (L0 rgb, sky visibility or -1 when inactive), then SH L1 coefficients 1..3 with the
// probe's offset x, y, z in w, then (ZH3 coefficient of the L2 band, 0). Irradiance / pi in linear units.
layout(std430, binding = DE_GI_PROBES_BINDING) readonly buffer DE_GIProbes
{
	vec4 GIProbes[];
};

// 1 inside the probe grid's box, falling to 0 half a probe spacing outside it.
float DE_GIVolumeFade(DE_GIVolumeRecord volume, vec3 world)
{
	vec3 low = volume.Origin.xyz;
	vec3 high = low + vec3(volume.Counts.xyz - ivec3(1)) * volume.Spacing.xyz;
	vec3 outside = max(max(low - world, world - high), vec3(0.0));
	vec3 fade = clamp(vec3(1.0) - outside / (0.5 * volume.Spacing.xyz), vec3(0.0), vec3(1.0));
	return fade.x * fade.y * fade.z;
}

// The mean radiance (SH band 0) at a point, trilinear over the active probes without visibility, in rgb, and how
// much of the point the volumes cover in a. Volumes chain in GIVolumes order as in DE_SampleGlobalIllumination.
vec4 DE_SampleGlobalIlluminationAmbient(vec3 world)
{
	vec3 radiance = vec3(0.0);
	float remaining = 1.0;
	int volumeCount = min(int(GIParams.x + 0.5), 4);
	for (int v = 0; v < volumeCount; ++v)
	{
		DE_GIVolumeRecord volume = GIVolumes[v];
		float fade = DE_GIVolumeFade(volume, world);
		if (fade <= 0.0 || remaining <= 0.001)
			continue;

		ivec3 counts = volume.Counts.xyz;
		vec3 grid = (world - volume.Origin.xyz) / volume.Spacing.xyz;
		ivec3 base = DE_GICageBase(grid, counts);
		vec3 alpha = DE_GICageAlpha(grid, base, counts);

		vec3 sum = vec3(0.0);
		float total = 0.0;
		for (int corner = 0; corner < 8; ++corner)
		{
			vec4 c0 = GIProbes[(volume.Counts.w + DE_GIProbeIndex(DE_GICageCorner(base, corner, counts), counts)) * k_GIProbeVec4s];
			vec3 trilinear = DE_GICornerTrilinear(alpha, corner);
			float weight = trilinear.x * trilinear.y * trilinear.z;
			if (c0.w < 0.0 || !(weight > 0.0))
				continue;
			sum += weight * c0.rgb;
			total += weight;
		}
		if (!(total > 0.0))
			continue;

		float share = remaining * fade;
		radiance += share * (sum / total);
		remaining -= share;
	}

	float covered = 1.0 - remaining;
	return vec4(covered > 0.0 ? radiance * (DE_ShBasis(0, vec3(0.0, 0.0, 1.0)) / covered) : vec3(0.0), covered);
}

#ifndef DE_GI_NO_VISIBILITY

layout(binding = DE_GI_VISIBILITY_BINDING) uniform texture2D u_GIVisibility0;
layout(binding = DE_GI_VISIBILITY_BINDING + 1) uniform texture2D u_GIVisibility1;
layout(binding = DE_GI_VISIBILITY_BINDING + 2) uniform texture2D u_GIVisibility2;
layout(binding = DE_GI_VISIBILITY_BINDING + 3) uniform texture2D u_GIVisibility3;

struct DE_GISample
{
	vec3 IrradianceOverPi; // linear, already scaled by the live lights; valid where Weight > 0
	float SkyVisibility;   // fraction of the sky the point sees, 0..1
	float Weight;          // how much of the point the volumes cover, 0..1
};

vec2 DE_GIReadMoments(int slot, vec2 uv)
{
	switch (slot)
	{
	case 0: return textureLod(sampler2D(u_GIVisibility0, DE_GI_SAMPLER), uv, 0.0).rg;
	case 1: return textureLod(sampler2D(u_GIVisibility1, DE_GI_SAMPLER), uv, 0.0).rg;
	case 2: return textureLod(sampler2D(u_GIVisibility2, DE_GI_SAMPLER), uv, 0.0).rg;
	default: return textureLod(sampler2D(u_GIVisibility3, DE_GI_SAMPLER), uv, 0.0).rg;
	}
}


// The diffuse irradiance / pi at a surface point from the scene's volumes, in GIVolumes order (the renderer
// sorts by priority, then size); each covers what the ones before it left. normal evaluates the SH;
// geometricNormal biases the lookup and weighs the probes; toCamera is unit length.
DE_GISample DE_SampleGlobalIllumination(vec3 world, vec3 normal, vec3 geometricNormal, vec3 toCamera)
{
	DE_GISample result;
	result.IrradianceOverPi = vec3(0.0);
	result.SkyVisibility = 0.0;
	result.Weight = 0.0;

	float remaining = 1.0;
	int volumeCount = min(int(GIParams.x + 0.5), 4);
	for (int v = 0; v < volumeCount; ++v)
	{
		DE_GIVolumeRecord volume = GIVolumes[v];
		float fade = DE_GIVolumeFade(volume, world);
		if (fade <= 0.0 || remaining <= 0.001)
			continue;

		vec3 biased = DE_GIBiasedPosition(world, geometricNormal, toCamera, volume.Params.x, volume.Params.y);
		ivec3 counts = volume.Counts.xyz;
		vec3 grid = (biased - volume.Origin.xyz) / volume.Spacing.xyz;
		ivec3 base = DE_GICageBase(grid, counts);
		vec3 alpha = DE_GICageAlpha(grid, base, counts);
		int tilesPerRow = int(volume.Params.z + 0.5);
		vec2 atlasScale = vec2(volume.Origin.w, volume.Spacing.w);

		vec3 sum = vec3(0.0);
		float sky = 0.0;
		float total = 0.0;
		for (int corner = 0; corner < 8; ++corner)
		{
			ivec3 coords = DE_GICageCorner(base, corner, counts);
			int probe = DE_GIProbeIndex(coords, counts);
			int at = (volume.Counts.w + probe) * k_GIProbeVec4s;
			vec4 c0 = GIProbes[at];
			if (c0.w < 0.0)
				continue;
			vec4 c1 = GIProbes[at + 1];
			vec4 c2 = GIProbes[at + 2];
			vec4 c3 = GIProbes[at + 3];
			vec3 c4 = GIProbes[at + 4].rgb;

			vec3 probePosition = volume.Origin.xyz + vec3(coords) * volume.Spacing.xyz + vec3(c1.w, c2.w, c3.w);
			vec3 toBiased = biased - probePosition;
			float toBiasedLength = length(toBiased);
			vec3 direction = toBiasedLength > 1e-6 ? toBiased / toBiasedLength : geometricNormal;
			vec2 moments = DE_GIReadMoments(v, DE_GIAtlasTexel(direction, probe, tilesPerRow) * atlasScale);
			float weight = DE_GIProbeWeight(world, geometricNormal, biased, probePosition, DE_GICornerTrilinear(alpha, corner), moments);

			sum += weight * DE_GIShL1Zh3IrradianceOverPi(c0.rgb, c1.rgb, c2.rgb, c3.rgb, c4, normal);
			sky += weight * c0.w;
			total += weight;
		}
		if (!(total > 0.0))
			continue;

		float share = remaining * fade;
		result.IrradianceOverPi += share * (sum / total);
		result.SkyVisibility += share * (sky / total);
		remaining -= share;
	}

	result.Weight = 1.0 - remaining;
	if (result.Weight > 0.0)
	{
		result.IrradianceOverPi /= result.Weight;
		result.SkyVisibility /= result.Weight;
	}
	return result;
}

#endif
