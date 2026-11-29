// Fast approximate anti-aliasing, the post chain's last pass: finds edges in the 8-bit image from
// its luma, walks along each to its ends, and moves the pixel's sample across the edge by how far
// it lies from the nearer end. The idea is Timothy Lottes' FXAA; this is written from its
// published description. A pixel with no edge returns its source texel untouched, and the alpha is
// always the source texel's. DE_FXAA_PRESET picks 10, 12 or 29, the cheapest to the longest search.

#type vertex
#version 450
#include <DingoEngine/Fullscreen.glsl>

#type fragment
#version 450

layout(binding = 1) uniform texture2D u_Source;
layout(binding = 2) uniform sampler u_SourceSampler;

layout(location = 0) in vec2 v_TexCoord;
layout(location = 0) out vec4 o_Color;

#ifndef DE_FXAA_PRESET
#define DE_FXAA_PRESET 12
#endif

#if DE_FXAA_PRESET == 10
#define FXAA_STEPS 3
const float k_StepLength[FXAA_STEPS] = float[](1.5, 3.0, 12.0);
const float k_EdgeThreshold = 0.166;
const float k_EdgeThresholdMin = 0.0833;
#elif DE_FXAA_PRESET == 29
#define FXAA_STEPS 12
const float k_StepLength[FXAA_STEPS] = float[](1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);
const float k_EdgeThreshold = 0.0625;
const float k_EdgeThresholdMin = 0.0312;
#else
#define FXAA_STEPS 5
const float k_StepLength[FXAA_STEPS] = float[](1.0, 1.5, 2.0, 4.0, 12.0);
const float k_EdgeThreshold = 0.125;
const float k_EdgeThresholdMin = 0.0625;
#endif

const float k_SubpixelAmount = 0.75;

float Luma(vec3 color)
{
	return dot(color, vec3(0.299, 0.587, 0.114));
}

float LumaAt(vec2 uv)
{
	return Luma(textureLod(sampler2D(u_Source, u_SourceSampler), uv, 0.0).rgb);
}

#define TAP(offset) Luma(textureLodOffset(sampler2D(u_Source, u_SourceSampler), uvCentre, 0.0, offset).rgb)

void main()
{
	vec2 size = vec2(textureSize(sampler2D(u_Source, u_SourceSampler), 0));
	vec2 texel = 1.0 / size;
	// A viewport on a fractional offset or size puts this pixel between texels, which would blur the
	// whole view; the neighbourhood is read from the texel it falls in.
	vec2 uvCentre = (floor(v_TexCoord * size) + 0.5) * texel;
	vec4 centre = textureLod(sampler2D(u_Source, u_SourceSampler), uvCentre, 0.0);
	float lumaM = Luma(centre.rgb);
	float lumaN = TAP(ivec2(0, -1));
	float lumaS = TAP(ivec2(0, 1));
	float lumaW = TAP(ivec2(-1, 0));
	float lumaE = TAP(ivec2(1, 0));

	float lumaMax = max(max(lumaN, lumaS), max(max(lumaW, lumaE), lumaM));
	float lumaMin = min(min(lumaN, lumaS), min(min(lumaW, lumaE), lumaM));
	float range = lumaMax - lumaMin;
	if (range < max(k_EdgeThresholdMin, lumaMax * k_EdgeThreshold))
	{
		o_Color = centre;
		return;
	}

	float lumaNW = TAP(ivec2(-1, -1));
	float lumaNE = TAP(ivec2(1, -1));
	float lumaSW = TAP(ivec2(-1, 1));
	float lumaSE = TAP(ivec2(1, 1));

	// Second differences across each direction, summed over the three rows or columns: the larger
	// says which way the edge runs.
	float edgeHorizontal = abs(lumaNW - 2.0 * lumaW + lumaSW) + 2.0 * abs(lumaN - 2.0 * lumaM + lumaS) + abs(lumaNE - 2.0 * lumaE + lumaSE);
	float edgeVertical = abs(lumaNW - 2.0 * lumaN + lumaNE) + 2.0 * abs(lumaW - 2.0 * lumaM + lumaE) + abs(lumaSW - 2.0 * lumaS + lumaSE);
	bool horizontal = edgeHorizontal >= edgeVertical;

	float lumaNegative = horizontal ? lumaN : lumaW;
	float lumaPositive = horizontal ? lumaS : lumaE;
	float perpendicular = horizontal ? texel.y : texel.x;
	vec2 along = horizontal ? vec2(texel.x, 0.0) : vec2(0.0, texel.y);

	float gradientNegative = lumaNegative - lumaM;
	float gradientPositive = lumaPositive - lumaM;
	bool towardNegative = abs(gradientNegative) >= abs(gradientPositive);
	float gradient = max(abs(gradientNegative), abs(gradientPositive));
	float lumaAcross = towardNegative ? lumaNegative : lumaPositive;
	if (towardNegative)
		perpendicular = -perpendicular;

	// The line between this pixel and its steeper neighbour, and the luma halfway across it.
	vec2 edgeUv = uvCentre + (horizontal ? vec2(0.0, perpendicular * 0.5) : vec2(perpendicular * 0.5, 0.0));
	float lumaEdge = 0.5 * (lumaM + lumaAcross);
	float gradientEnd = gradient * 0.25;

	float stepLength = k_StepLength[0];
	vec2 uvNegative = edgeUv - along * stepLength;
	vec2 uvPositive = edgeUv + along * stepLength;
	float endNegative = LumaAt(uvNegative) - lumaEdge;
	float endPositive = LumaAt(uvPositive) - lumaEdge;
	bool doneNegative = abs(endNegative) >= gradientEnd;
	bool donePositive = abs(endPositive) >= gradientEnd;
	for (int i = 1; i < FXAA_STEPS; ++i)
	{
		if (doneNegative && donePositive)
			break;
		stepLength = k_StepLength[i];
		if (!doneNegative)
		{
			uvNegative -= along * stepLength;
			endNegative = LumaAt(uvNegative) - lumaEdge;
			doneNegative = abs(endNegative) >= gradientEnd;
		}
		if (!donePositive)
		{
			uvPositive += along * stepLength;
			endPositive = LumaAt(uvPositive) - lumaEdge;
			donePositive = abs(endPositive) >= gradientEnd;
		}
	}

	float distanceNegative = horizontal ? uvCentre.x - uvNegative.x : uvCentre.y - uvNegative.y;
	float distancePositive = horizontal ? uvPositive.x - uvCentre.x : uvPositive.y - uvCentre.y;
	bool nearerNegative = distanceNegative < distancePositive;
	float nearest = min(distanceNegative, distancePositive);
	float spanLength = distanceNegative + distancePositive;

	// The edge only continues to this end if the luma there lies on the far side of the edge's
	// middle from this pixel's.
	bool pixelBelow = lumaM - lumaEdge < 0.0;
	bool goodEnd = ((nearerNegative ? endNegative : endPositive) < 0.0) != pixelBelow;
	float edgeShift = goodEnd ? 0.5 - nearest / spanLength : 0.0;

	// A lone bright or dark pixel has no edge to follow: blend it toward its neighbours instead.
	float lumaLowPass = (2.0 * (lumaN + lumaS + lumaW + lumaE) + (lumaNW + lumaNE + lumaSW + lumaSE)) / 12.0;
	float subpixel = clamp(abs(lumaLowPass - lumaM) / range, 0.0, 1.0);
	subpixel = subpixel * subpixel * (3.0 - 2.0 * subpixel);
	subpixel = subpixel * subpixel * k_SubpixelAmount;

	float shift = max(edgeShift, subpixel) * perpendicular;
	vec2 uv = uvCentre + (horizontal ? vec2(0.0, shift) : vec2(shift, 0.0));
	o_Color = vec4(textureLod(sampler2D(u_Source, u_SourceSampler), uv, 0.0).rgb, centre.a);
}
