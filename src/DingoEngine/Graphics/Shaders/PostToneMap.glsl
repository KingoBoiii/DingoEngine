// The post chain's last pass: the HDR scene, times the exposure, through the colour grade and the
// tone curve into the caller's target. Mirrors Dingo::Internal::PostProcessData.

#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
#include <DingoEngine/ToneMapping.glsl>
#include <DingoEngine/HdrOutput.glsl>
#include <DingoEngine/Dither.glsl>
#include <DingoEngine/AutoExposureMath.glsl>
#include <DingoEngine/ColourGrading.glsl>

layout(location = 0) in vec2 v_TexCoord;

layout(std140, binding = 0) uniform ToneMapData
{
	vec4 Tone;   // x = operator, y = exposure as a multiplier, z = knee, w = white point
	vec4 Bloom;  // x = intensity, 0 while bloom is off (u_Bloom is then black)
	vec4 Output; // x = dither amplitude, 0 for none; y = the HDR composite's encoded peak E, 0 in SDR
	vec4 Exposure; // x = 1 when ExposureState's adapted exposure applies
	vec4 GradeWb;  // xyz = white balance gains
	vec4 GradeLift; // w = the LUT's texels a side
	vec4 GradeInverseGamma;
	vec4 GradeGain;
	vec4 GradeParams; // x = contrast, y = saturation, z = LUT strength, w = DE_GRADE_* flags, 0 for no grade
};

// Auto exposure's state (AutoExposure.glsl), always bound: a neutral one while the view has none.
layout(std430, binding = 9) readonly buffer ExposureState
{
	float AdaptedEV;
	float TargetEV;
	float AverageEV;
	uint Initialised;
};

layout(binding = 1) uniform texture2D u_Scene;
layout(binding = 2) uniform sampler u_SceneSampler;
layout(binding = 3) uniform texture2D u_Bloom;
layout(binding = 4) uniform sampler u_BloomSampler;
// A 1x1x1 placeholder while the grade has no LUT; sampled only with DE_GRADE_LUT set.
layout(binding = 5) uniform texture3D u_Lut;
layout(binding = 6) uniform sampler u_LutSampler;

layout(location = 0) out vec4 o_Color;

void main()
{
	vec4 scene = texture(sampler2D(u_Scene, u_SceneSampler), v_TexCoord);
	vec3 light = scene.rgb + texture(sampler2D(u_Bloom, u_BloomSampler), v_TexCoord).rgb * Bloom.x;
	vec3 exposed = light * DE_ExposureMultiplier(Tone.y, Exposure.x, AdaptedEV);
	exposed = DE_ApplyGrade(exposed, GradeWb.xyz, GradeLift.xyz, GradeInverseGamma.xyz, GradeGain.xyz, GradeParams);
	vec3 color;
	if (Output.y > 1.0)
	{
		color = ToneMapHdr(exposed, int(Tone.x), Tone.z, Tone.w, Output.y);
		// The LUT's shift of the SDR value, added to the stretched shoulder: below the knee hdr == sdr, so this is the SDR mix.
		if ((uint(GradeParams.w) & DE_GRADE_LUT) != 0u)
		{
			vec3 sdr = clamp(ToneMap(exposed, int(Tone.x), Tone.z, Tone.w), 0.0, 1.0);
			vec3 graded = textureLod(sampler3D(u_Lut, u_LutSampler), DE_LutCoord(sdr, GradeLift.w), 0.0).rgb;
			color = max(color + GradeParams.z * (graded - sdr), 0.0);
		}
	}
	else
	{
		color = ToneMap(exposed, int(Tone.x), Tone.z, Tone.w);
		if ((uint(GradeParams.w) & DE_GRADE_LUT) != 0u)
			color = mix(color, textureLod(sampler3D(u_Lut, u_LutSampler), DE_LutCoord(color, GradeLift.w), 0.0).rgb, GradeParams.z);
	}
	// After every colour operation: noise added any earlier would be reshaped by the curve, not by the rounding it hides.
	o_Color = vec4(Dither(color, gl_FragCoord.xy, Output.x), scene.a);
}
