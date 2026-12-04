// Auto exposure's shared maths: luma bins, the percentile window, the target exposure, the adaptation step and the
// multiplier the post passes apply. Include <DingoEngine/ToneMapping.glsl> first (FiniteColor). Every value is in
// encoded units: the scene target holds sRGB-encoded colour. The unit tests compile this file as C++ over GLM, so
// literals carry an f and nothing here is GLSL-only.

const uint DE_AE_BINS = 256u;
// Bin 0 is black (below the range); bins 1..255 split the range evenly.
const float DE_AE_BIN_SCALE = 254.999f;
const float DE_AE_WEIGHT_SCALE = 16.0f;

bool DE_AeFinite(float value)
{
	return !isnan(value) && !isinf(value);
}

float DE_AeLuma(vec3 color)
{
	return dot(FiniteColor(color), vec3(0.2126f, 0.7152f, 0.0722f));
}

uint DE_AeBin(float luma, float minEV, float maxEV)
{
	if (!(luma >= exp2(minEV)))
		return 0u;
	float t = clamp((log2(luma) - minEV) / (maxEV - minEV), 0.0f, 1.0f);
	return 1u + uint(floor(t * DE_AE_BIN_SCALE));
}

float DE_AeBinEV(uint bin, float minEV, float maxEV)
{
	return minEV + (float(bin) - 0.5f) / DE_AE_BIN_SCALE * (maxEV - minEV);
}

uint DE_AeWeight(vec2 uv, float centreWeight)
{
	vec2 d = uv * 2.0f - 1.0f;
	float weight = mix(1.0f, exp(-2.0f * dot(d, d)), centreWeight);
	return uint(weight * DE_AE_WEIGHT_SCALE + 0.5f);
}

// How much of a bin holding count samples, after before samples of darker bins, falls inside the kept
// window [low, high] of the cumulative count.
float DE_AeBinContribution(float before, float count, float low, float high)
{
	return max(min(before + count, high) - max(before, low), 0.0f);
}

float DE_AeTargetEV(float averageEV, float key, float minExposure, float maxExposure)
{
	return clamp(log2(key) - averageEV, minExposure, maxExposure);
}

// A falling exposure is adapting to a brighter scene.
float DE_AeAdapt(float current, float target, float dt, float toBright, float toDark)
{
	float speed = target < current ? toBright : toDark;
	return current + (target - current) * (1.0f - exp(-dt * speed));
}

// manual is computed on the CPU and never recomputed here: GPU exp2 isn't bit-equal to std::exp2, and with auto off
// the output must be.
float DE_ExposureMultiplier(float manual, float autoFlag, float adaptedEV)
{
	return manual * (autoFlag > 0.5f ? exp2(adaptedEV) : 1.0f);
}
