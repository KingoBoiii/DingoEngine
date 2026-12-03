// Renderer3D's second shadow depth layer for the sun's cascades: per texel, the lowest caster under the atlas's own
// (layer 1), so PCSS can size a hidden caster's penumbra from it (Shadows.glsl). Only surfaces that face the light
// count, judged by the vertex normals (a CPU batch's mirrored transform inverts the winding but not the normals).
// With DE_SHADOW_LAYER_FAR it draws the farthest of them, which is where the light lands: the receiver. Without, the
// farthest strictly between layer 1 and that one. Under a roof on walls over a rail, that is the rail's top, where the
// nearest surface behind layer 1 would be the walls' tops. Both are cleared to 0, which reads as no caster, and kept
// with a greater-than test.
// Drawn into depth targets over the cascades' square of the atlas, texel for texel: the view's Casters.y holds the
// atlas's size over the layer's, and the tile's clip position is scaled into the layer's from there.

#type vertex
#version 450

#include <DingoEngine/Renderer3D_ShadowView.glsl>

vec2 LayerPosition(vec2 tiled, float w, uint scale)
{
	float k = float(scale);
	precise vec2 layer = tiled * k + vec2(k - 1.0, 1.0 - k) * w;
	return layer;
}

#ifdef DE_SHADOW_CLEAR

out gl_PerVertex
{
	vec4 gl_Position;
};

void main()
{
	const vec2 corners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
	ShadowView view = Views[gl_InstanceIndex];
	gl_Position = vec4(LayerPosition(corners[gl_VertexIndex] * view.Tile.zw + view.Tile.xy, 1.0, view.Casters.y), 0.0, 1.0);
}

#else

layout(std140, binding = 1) uniform ShadowCaster
{
	uvec4 Groups;
};

layout(location = 0) in vec3 a_Position;
layout(location = 1) in vec3 a_Normal;

#ifdef DE_SKINNED
#define DE_SKIN_PALETTE
#include <DingoEngine/Skinning.glsl>
layout(location = 2) in uvec4 a_Joints;
layout(location = 3) in vec4 a_Weights;
#elif defined(DE_INSTANCED)
#define DE_INSTANCE_DRAW_PUSH
#include <DingoEngine/Instancing.glsl>
#endif

layout(location = 0) out float v_Facing;
layout(location = 1) flat out float v_DepthPerWorld;

out gl_PerVertex
{
	vec4 gl_Position;
	float gl_ClipDistance[4];
};

void main()
{
#ifdef DE_SKINNED
	mat4 skin = SkinMatrix(a_Joints, a_Weights);
	vec4 worldPosition = SkinModel() * (skin * vec4(a_Position, 1.0));
	vec3 worldNormal = SkinNormal(skin, a_Normal);
	uint viewIndex = uint(gl_InstanceIndex);
#elif defined(DE_INSTANCED)
	uint views = InstanceBase.y;
	InstanceRecord instance = GetInstance(uint(gl_InstanceIndex) / views);
	vec4 worldPosition = vec4(InstanceWorldPosition(instance, a_Position), 1.0);
	vec3 worldNormal = InstanceWorldNormal(instance, a_Normal);
	uint viewIndex = uint(gl_InstanceIndex) % views;
#else
	vec4 worldPosition = vec4(a_Position, 1.0);
	vec3 worldNormal = a_Normal;
	uint viewIndex = uint(gl_InstanceIndex);
#endif

	ShadowView view = Views[viewIndex];
	vec4 clip = ProjectPosition(view.ViewProjection, worldPosition);
	vec3 depthRow = vec3(view.ViewProjection[0][2], view.ViewProjection[1][2], view.ViewProjection[2][2]);
	v_Facing = dot(worldNormal, depthRow);
	v_DepthPerWorld = length(depthRow);

	gl_ClipDistance[0] = (view.Casters.x & Groups.x) != 0u ? clip.w + clip.x : -1.0;
	gl_ClipDistance[1] = clip.w - clip.x;
	gl_ClipDistance[2] = clip.w + clip.y;
	gl_ClipDistance[3] = clip.w - clip.y;
	precise vec2 tiled = clip.xy * view.Tile.zw + view.Tile.xy * clip.w;
	gl_Position = vec4(LayerPosition(tiled, clip.w, view.Casters.y), clip.z, clip.w);
}

#endif

#type fragment
#version 450

#ifdef DE_SHADOW_CLEAR

void main()
{
}

#else

layout(location = 0) in float v_Facing;
layout(location = 1) flat in float v_DepthPerWorld;

#ifdef DE_SHADOW_LAYER_FAR

void main()
{
	if (v_Facing >= 0.0)
		discard;
}

#else

#extension GL_EXT_samplerless_texture_functions : require

layout(binding = 2) uniform texture2D u_ShadowAtlas;
layout(binding = 3) uniform texture2D u_ShadowLayer; // the far pass's target

// Layer 1's own surface, and the receiver's, come back on the same depth bits as in their targets (the same
// projection and bias), or nearer if a backend leaves the bias out of the fragment's depth. The 2 cm merge
// near-coplanar duplicates such as overlapping box tops.
void main()
{
	float depth = gl_FragCoord.z;
	float slack = 2.0 * fwidth(depth) + 0.02 * v_DepthPerWorld;
	float first = texelFetch(u_ShadowAtlas, ivec2(gl_FragCoord.xy), 0).r;
	float last = texelFetch(u_ShadowLayer, ivec2(gl_FragCoord.xy), 0).r;
	if (v_Facing >= 0.0 || depth <= first + slack || depth >= last - slack)
		discard;
}

#endif

#endif
