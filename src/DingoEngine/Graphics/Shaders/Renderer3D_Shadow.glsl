// Renderer3D's shadow-atlas pass: depth only, every shadow view of a scene (the cascades, then each
// shadowed local light's one or six) in one instanced draw per batch. Instance i takes view i: its
// matrix, orthographic or perspective, then a move into its tile of the atlas, with clip distances at
// the tile's edges so nothing spills into a neighbour. A view whose light leaves out the batch's
// caster groups clips every vertex away. Static vertices are in world
// space already; with DE_SKINNED they are skinned like the lit shader's (Skinning.glsl), and with
// DE_INSTANCED each copy of a mesh is placed from its record (Instancing.glsl), every copy drawn
// once per view. Mirrors Renderer3D::ShadowViews.

#type vertex
#version 450

const int MAX_SHADOW_VIEWS = 100;

struct ShadowView
{
	mat4 ViewProjection;
	vec4 Tile; // xy = the tile's centre in atlas clip space, zw = its scale
	uvec4 Casters; // x = the light's caster groups
};

layout(std140, binding = 0) uniform ShadowViews
{
	ShadowView Views[MAX_SHADOW_VIEWS];
};

#ifdef DE_SHADOW_CLEAR

// Instance i is a quad over view i's tile, writing the clear depth under an always-pass test: the
// atlas is cleared one dirty tile at a time, so the tiles the cache keeps stay as they are.
out gl_PerVertex
{
	vec4 gl_Position;
};

void main()
{
	const vec2 corners[6] = vec2[6](vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, -1.0), vec2(1.0, 1.0), vec2(-1.0, 1.0));
	vec4 tile = Views[gl_InstanceIndex].Tile;
	gl_Position = vec4(corners[gl_VertexIndex] * tile.zw + tile.xy, 1.0, 1.0);
}

#else

layout(std140, binding = 1) uniform ShadowCaster
{
	uvec4 Groups; // x = the batch's caster groups
};

layout(location = 0) in vec3 a_Position;

#ifdef DE_SKINNED
#define DE_SKIN_PALETTE
#include <DingoEngine/Skinning.glsl>
layout(location = 1) in uvec4 a_Joints;
layout(location = 2) in vec4 a_Weights;
#elif defined(DE_INSTANCED)
#define DE_INSTANCE_DRAW_PUSH
#include <DingoEngine/Instancing.glsl>
#endif

out gl_PerVertex
{
	vec4 gl_Position;
	float gl_ClipDistance[4];
};

// As in Renderer3D_Lit.glsl: written out under precise, so every variant projects to the same bits.
vec4 ProjectPosition(mat4 viewProjection, vec4 position)
{
	precise vec4 clip = (viewProjection[0] * position.x + viewProjection[1] * position.y) + (viewProjection[2] * position.z + viewProjection[3] * position.w);
	return clip;
}

void main()
{
#ifdef DE_SKINNED
	vec4 worldPosition = SkinModel() * (SkinMatrix(a_Joints, a_Weights) * vec4(a_Position, 1.0));
	uint viewIndex = uint(gl_InstanceIndex);
#elif defined(DE_INSTANCED)
	uint views = InstanceBase.y;
	vec4 worldPosition = vec4(InstanceWorldPosition(GetInstance(uint(gl_InstanceIndex) / views), a_Position), 1.0);
	uint viewIndex = uint(gl_InstanceIndex) % views;
#else
	vec4 worldPosition = vec4(a_Position, 1.0);
	uint viewIndex = uint(gl_InstanceIndex);
#endif

	ShadowView view = Views[viewIndex];
	vec4 clip = ProjectPosition(view.ViewProjection, worldPosition);

	gl_ClipDistance[0] = (view.Casters.x & Groups.x) != 0u ? clip.w + clip.x : -1.0;
	gl_ClipDistance[1] = clip.w - clip.x;
	gl_ClipDistance[2] = clip.w + clip.y;
	gl_ClipDistance[3] = clip.w - clip.y;
	precise vec2 tiled = clip.xy * view.Tile.zw + view.Tile.xy * clip.w;
	gl_Position = vec4(tiled, clip.z, clip.w);
}

#endif
