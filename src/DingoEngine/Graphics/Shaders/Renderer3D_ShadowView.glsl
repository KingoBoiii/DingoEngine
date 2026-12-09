// The shadow views of a scene, for the vertex stages of Renderer3D's shadow passes (Renderer3D_Shadow.glsl,
// Renderer3D_ShadowLayer.glsl). Mirrors Renderer3D::ShadowViews. Both passes project through ProjectPosition so a
// surface lands on the same depth bits in each, which the second layer's peel relies on.

const int MAX_SHADOW_VIEWS = 100;

struct ShadowView
{
	mat4 ViewProjection;
	vec4 Tile; // xy = the tile's centre in atlas clip space, zw = its scale
	uvec4 Casters; // x = the light's caster groups, y = the atlas's size over the second layer's (cascades, while it draws)
};

layout(std140, binding = 0) uniform ShadowViews
{
	ShadowView Views[MAX_SHADOW_VIEWS];
	uvec4 ViewLists[256]; // one byte per entry: a slot of Views; an atlas draw's instances read their run of it
};

// Byte entry of ViewLists. The components are picked by branches, not an index, so FXC needs no dynamic cbuffer indexing.
uint ShadowListView(uint entry)
{
	uvec4 words = ViewLists[entry >> 4u];
	uint word = (entry & 8u) != 0u ? ((entry & 4u) != 0u ? words.w : words.z) : ((entry & 4u) != 0u ? words.y : words.x);
	return (word >> ((entry & 3u) << 3u)) & 0xFFu;
}

// As in Renderer3D_Lit.glsl: written out under precise, so every variant projects to the same bits.
vec4 ProjectPosition(mat4 viewProjection, vec4 position)
{
	precise vec4 clip = (viewProjection[0] * position.x + viewProjection[1] * position.y) + (viewProjection[2] * position.z + viewProjection[3] * position.w);
	return clip;
}
