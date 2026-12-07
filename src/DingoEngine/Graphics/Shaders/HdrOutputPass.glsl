// The HDR output transform: the composite (sRGB-encoded, 1.0 = paper white, extended above it) into
// the back buffer. DE_HDR_OUTPUT_PQ writes HDR10 codes (Rec.2020, ST.2084), DE_HDR_OUTPUT_SCRGB linear
// Rec.709 at 80 nits = 1.0, and DE_HDR_OUTPUT_PREVIEW the composite clipped to SDR. Mirrors
// Dingo::Internal::HdrOutputData.

#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450
#include <DingoEngine/ToneMapping.glsl>
#include <DingoEngine/HdrOutput.glsl>
#include <DingoEngine/Dither.glsl>

layout(location = 0) in vec2 v_TexCoord;

layout(std140, binding = 0) uniform HdrOutputData
{
	vec4 Nits; // x = paper white, y = peak, z = the clamp in composite units, w = dither amplitude in PQ codes
};

layout(binding = 1) uniform texture2D u_Composite;
layout(binding = 2) uniform sampler u_CompositeSampler;

layout(location = 0) out vec4 o_Color;

void main()
{
	vec3 encoded = min(FiniteColor(texture(sampler2D(u_Composite, u_CompositeSampler), v_TexCoord).rgb), vec3(Nits.z));
#if defined(DE_HDR_OUTPUT_PREVIEW)
	o_Color = vec4(clamp(encoded, 0.0, 1.0), 1.0);
#elif defined(DE_HDR_OUTPUT_PQ)
	vec3 nits = Rec709ToRec2020(SrgbToLinearExt(encoded)) * Nits.x;
	vec3 code = PqEncode(nits / 10000.0);
	o_Color = vec4(Dither(code, gl_FragCoord.xy, Nits.w), 1.0);
#else
	o_Color = vec4(SrgbToLinearExt(encoded) * (Nits.x / 80.0), 1.0);
#endif
}
