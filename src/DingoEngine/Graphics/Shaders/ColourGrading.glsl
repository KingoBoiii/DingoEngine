// The colour grade the tone map applies before its curve, on the exposed, display-referred colour.
// Mirrors Dingo::Internal::PackColourGrade: each step runs only when its flag is set, so a neutral
// grade returns its input bit for bit.

#include <DingoEngine/ToneMapping.glsl>

const uint DE_GRADE_WHITE_BALANCE = 1u;
const uint DE_GRADE_LIFT_GAMMA_GAIN = 2u;
const uint DE_GRADE_CONTRAST = 4u;
const uint DE_GRADE_SATURATION = 8u;
const uint DE_GRADE_LUT = 16u;
const uint DE_GRADE_BEFORE_CURVE = 15u;

// Linear 0.18 in the sRGB-encoded values the scene target holds.
const float DE_GRADE_PIVOT = 0.46;
const vec3 DE_GRADE_LUMA = vec3(0.2126, 0.7152, 0.0722);

vec3 DE_ApplyGrade(vec3 c, vec3 whiteBalance, vec3 lift, vec3 inverseGamma, vec3 gain, vec4 params)
{
	uint flags = uint(params.w);
	if ((flags & DE_GRADE_BEFORE_CURVE) == 0u)
		return c;

	c = FiniteColor(c);
	if ((flags & DE_GRADE_WHITE_BALANCE) != 0u)
		c *= whiteBalance;
	if ((flags & DE_GRADE_LIFT_GAMMA_GAIN) != 0u)
	{
		c = max(c * gain + lift * (1.0 - min(c, vec3(1.0))), vec3(0.0));
		c = min(pow(c, inverseGamma), vec3(65000.0));
	}
	if ((flags & DE_GRADE_CONTRAST) != 0u)
		c = min(DE_GRADE_PIVOT * pow(c / DE_GRADE_PIVOT, vec3(params.x)), vec3(65000.0));
	if ((flags & DE_GRADE_SATURATION) != 0u)
		c = max(mix(vec3(dot(c, DE_GRADE_LUMA)), c, params.y), vec3(0.0));
	return c;
}

// Where a tone-mapped 0..1 colour samples an N-texel LUT: texel centres, so an identity LUT is one.
vec3 DE_LutCoord(vec3 c, float size)
{
	return clamp(c, 0.0, 1.0) * ((size - 1.0) / size) + 0.5 / size;
}
