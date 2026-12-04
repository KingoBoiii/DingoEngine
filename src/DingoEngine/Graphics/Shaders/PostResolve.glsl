// Resolves the post chain's multisampled scene target into a single-sample image. By default every
// one of DE_RESOLVE_SAMPLES samples of a texel is weighed by 1 / (1 + luma * exposure) before they
// are averaged (Brian Karis, "Tone mapping", 2013), so a sample far brighter than its neighbours
// can't outvote them and leave a hard edge once the tone map compresses it: the average of
// tone-mapped samples is what the resolve stands in for. The exposure is the tone map's, since it
// scales the luma the tone map sees. DE_RESOLVE_COPY instead copies a single-sample source
// texel for texel, for putting a resolved image into a swap chain or a viewport.

#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
#extension GL_EXT_samplerless_texture_functions : require
#include <DingoEngine/ToneMapping.glsl>
#include <DingoEngine/AutoExposureMath.glsl>

#ifdef DE_RESOLVE_COPY
layout(binding = 1) uniform texture2D u_Source;
#else
layout(std140, binding = 0) uniform ResolveData
{
	vec4 Params; // x = the tone map's manual exposure as a multiplier, y = 1 when ExposureState's adapted exposure applies
};
// Auto exposure's state (AutoExposure.glsl), always bound: a neutral one while the view has none.
layout(std430, binding = 9) readonly buffer ExposureState
{
	float AdaptedEV;
	float TargetEV;
	float AverageEV;
	uint Initialised;
};
layout(binding = 1) uniform texture2DMS u_Source;
#endif

layout(location = 0) in vec2 v_TexCoord;
layout(location = 0) out vec4 o_Color;

#ifndef DE_RESOLVE_SAMPLES
#define DE_RESOLVE_SAMPLES 4
#endif

void main()
{
	ivec2 size = textureSize(u_Source
#ifdef DE_RESOLVE_COPY
		, 0
#endif
	);
	ivec2 texel = min(ivec2(v_TexCoord * vec2(size)), size - 1);

#ifdef DE_RESOLVE_COPY
	o_Color = texelFetch(u_Source, texel, 0);
#else
	vec3 colorSum = vec3(0.0);
	float alphaSum = 0.0;
	float weightSum = 0.0;
	float exposure = DE_ExposureMultiplier(Params.x, Params.y, AdaptedEV);
	for (int i = 0; i < DE_RESOLVE_SAMPLES; ++i)
	{
		vec4 value = texelFetch(u_Source, texel, i);
		vec3 rgb = any(isnan(value.rgb)) ? vec3(0.0) : min(value.rgb, vec3(65504.0));
		float luma = clamp(dot(rgb, vec3(0.2126, 0.7152, 0.0722)), 0.0, 65504.0) * exposure;
		float weight = 1.0 / (1.0 + luma);
		colorSum += rgb * weight;
		alphaSum += value.a;
		weightSum += weight;
	}
	o_Color = vec4(colorSum / weightSum, alphaSum / float(DE_RESOLVE_SAMPLES));
#endif
}
