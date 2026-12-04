// Renderer3D's irradiance probe spheres (F4 "Renderer3D global illumination"): one instance per composed probe across
// the scene's volumes, a 96-vertex sphere built from gl_VertexIndex, shaded with the probe's SH L1 + ZH3 irradiance / pi by
// normal, or red where the bake marked the probe inactive. CameraData at 0, DE_GIVolumes at 1, DE_GIProbes at 2.

#type vertex
#version 450

#include <DingoEngine/Renderer3DCamera.glsl>
#include <DingoEngine/Brdf.glsl>
#include <DingoEngine/Ibl.glsl>
#define DE_GI_VOLUMES_BINDING 1
#define DE_GI_PROBES_BINDING 2
#define DE_GI_NO_VISIBILITY
#include <DingoEngine/GlobalIllumination.glsl>

layout(location = 0) out vec3 v_Color;

out gl_PerVertex
{
	vec4 gl_Position;
};

// Three latitude bands of eight segments: 8 cap triangles, 16 band triangles, 8 cap triangles.
vec3 ProbeSpherePoint(int ring, int segment)
{
	float theta = float(ring) * (3.14159265 / 3.0);
	float phi = float(segment & 7) * (3.14159265 / 4.0);
	return vec3(sin(theta) * cos(phi), cos(theta), sin(theta) * sin(phi));
}

vec3 ProbeSphereVertex(int vertexIndex)
{
	int triangle = vertexIndex / 3;
	int corner = vertexIndex % 3;
	if (triangle < 8)
	{
		if (corner == 0)
			return vec3(0.0, 1.0, 0.0);
		return ProbeSpherePoint(1, triangle + corner - 1);
	}
	if (triangle >= 24)
	{
		int segment = triangle - 24;
		if (corner == 1)
			return vec3(0.0, -1.0, 0.0);
		return ProbeSpherePoint(2, segment + (corner == 2 ? 1 : 0));
	}
	int quad = (triangle - 8) / 2;
	if (((triangle - 8) & 1) == 0)
		return corner == 0 ? ProbeSpherePoint(1, quad) : ProbeSpherePoint(2, quad + corner - 1);
	return corner == 0 ? ProbeSpherePoint(1, quad) : (corner == 1 ? ProbeSpherePoint(2, quad + 1) : ProbeSpherePoint(1, quad + 1));
}

void main()
{
	int probe = gl_InstanceIndex;
	int volumeCount = min(int(GIParams.x + 0.5), 4);
	int slot = -1;
	for (int v = 0; v < volumeCount; ++v)
	{
		ivec4 counts = GIVolumes[v].Counts;
		if (probe >= counts.w && probe < counts.w + counts.x * counts.y * counts.z)
			slot = v;
	}
	if (slot < 0)
	{
		gl_Position = vec4(0.0, 0.0, 2.0, 1.0);
		v_Color = vec3(0.0);
		return;
	}

	DE_GIVolumeRecord volume = GIVolumes[slot];
	ivec3 counts = volume.Counts.xyz;
	int local = probe - volume.Counts.w;
	ivec3 coords = ivec3(local % counts.x, (local / counts.x) % counts.y, local / (counts.x * counts.y));
	vec4 c0 = GIProbes[probe * k_GIProbeVec4s];
	vec4 c1 = GIProbes[probe * k_GIProbeVec4s + 1];
	vec4 c2 = GIProbes[probe * k_GIProbeVec4s + 2];
	vec4 c3 = GIProbes[probe * k_GIProbeVec4s + 3];
	vec3 c4 = GIProbes[probe * k_GIProbeVec4s + 4].rgb;
	vec3 center = volume.Origin.xyz + vec3(coords) * volume.Spacing.xyz + vec3(c1.w, c2.w, c3.w);
	float radius = 0.12 * min(volume.Spacing.x, min(volume.Spacing.y, volume.Spacing.z));

	vec3 normal = ProbeSphereVertex(gl_VertexIndex);
	gl_Position = ViewProjection * vec4(center + normal * radius, 1.0);
	v_Color = c0.w < 0.0 ? vec3(1.0, 0.0, 0.0) : LinearToSrgb(DE_GIShL1Zh3IrradianceOverPi(c0.rgb, c1.rgb, c2.rgb, c3.rgb, c4, normal));
}

#type fragment
#version 450

layout(location = 0) in vec3 v_Color;
layout(location = 0) out vec4 o_Color;

void main()
{
	o_Color = vec4(v_Color, 1.0);
}
