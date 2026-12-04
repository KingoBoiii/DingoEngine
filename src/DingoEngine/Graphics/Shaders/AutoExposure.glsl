// Auto exposure (PostProcessStack::End, between the MSAA resolve and bloom), one variant per define.
// DE_AE_HISTOGRAM: one thread per 2 x 2 scene pixels (a bilinear tap at the block centre) adds its weight to the
// view's 256 luma bins. DE_AE_ADAPT: one invocation reads and clears the bins, averages the kept percentile window,
// and steps the view's exposure state toward its target. Both read the same push block.

#type compute
#version 450

#include <DingoEngine/ToneMapping.glsl>
#include <DingoEngine/AutoExposureMath.glsl>

layout(push_constant) uniform PushData
{
	vec4 P_Range;  // x = min luma EV, y = max luma EV, z = low percentile, w = high percentile
	vec4 P_Adapt;  // x = key, y = min exposure, z = max exposure, w = centre weight
	vec4 P_Time;   // x = dt in seconds, y = speed toward bright, z = speed toward dark, w = 1 to snap
	uvec4 P_Size;  // xy = the scene's size in pixels
};

layout(std430, binding = 3) buffer Histogram
{
	uint Bins[DE_AE_BINS];
};

#if defined(DE_AE_HISTOGRAM)

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;
layout(binding = 1) uniform texture2D u_Scene;
layout(binding = 2) uniform sampler u_Sampler;

void main()
{
	uvec2 id = gl_GlobalInvocationID.xy;
	uvec2 blocks = (P_Size.xy + 1u) / 2u;
	if (id.x >= blocks.x || id.y >= blocks.y)
		return;

	vec2 uv = vec2(id * 2u + 1u) / vec2(P_Size.xy);
	// Compute has no derivatives: an explicit level.
	vec3 color = textureLod(sampler2D(u_Scene, u_Sampler), uv, 0.0).rgb;
	uint bin = DE_AeBin(DE_AeLuma(color), P_Range.x, P_Range.y);
	uint weight = DE_AeWeight(uv, P_Adapt.w);
	if (weight > 0u)
		atomicAdd(Bins[bin], weight);
}

#elif defined(DE_AE_ADAPT)

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(std430, binding = 4) buffer ExposureState
{
	float AdaptedEV;
	float TargetEV;
	float AverageEV;
	uint Initialised;
};

// One invocation, so the scan has nothing to race; reading a bin clears it, so no clear pass is needed.
void main()
{
	float total = 0.0;
	for (uint i = 1u; i < DE_AE_BINS; ++i)
		total += float(Bins[i]);

	float low = total * P_Range.z;
	float high = total * P_Range.w;
	float before = 0.0;
	float kept = 0.0;
	float weighted = 0.0;
	Bins[0] = 0u;
	for (uint i = 1u; i < DE_AE_BINS; ++i)
	{
		float count = float(Bins[i]);
		Bins[i] = 0u;
		float part = DE_AeBinContribution(before, count, low, high);
		kept += part;
		weighted += part * DE_AeBinEV(i, P_Range.x, P_Range.y);
		before += count;
	}

	float current = AdaptedEV;
	bool snap = P_Time.w > 0.5 || Initialised == 0u || !DE_AeFinite(current);
	float average = kept > 0.0 ? weighted / kept : 0.0;
	bool measured = kept > 0.0 && DE_AeFinite(average);
	if (!measured)
	{
		// All black, or nothing finite: hold, and snap on the first frame that measures.
		if (!DE_AeFinite(current))
			AdaptedEV = 0.0;
		if (P_Time.w > 0.5)
			Initialised = 0u;
		TargetEV = DE_AeFinite(current) ? current : 0.0;
		return;
	}

	float target = DE_AeTargetEV(average, P_Adapt.x, P_Adapt.y, P_Adapt.z);
	AdaptedEV = snap ? target : DE_AeAdapt(current, target, P_Time.x, P_Time.y, P_Time.z);
	TargetEV = target;
	AverageEV = average;
	Initialised = 1u;
}

#endif
