// The scene's shadows for a fragment stage, from Renderer3D's shadow atlas: include it with
// <DingoEngine/Shadows.glsl>. Mirrors Renderer3D::ShadowData. The three resources are found by name
// (ShadowData, u_ShadowAtlas, u_ShadowSampler), so a custom shader can move them to bindings its own
// leave free by defining DE_SHADOW_DATA_BINDING (13 at most, D3D11's constant buffers),
// DE_SHADOW_ATLAS_BINDING and DE_SHADOW_SAMPLER_BINDING before including it. The sampler's binding stays
// at 15 or below (D3D11 has 16 sampler slots); the atlas is a shader resource and may sit higher. The lit
// shader takes 5, 6 and 7.
//
// DirectionalShadow(worldPosition, normal) is 1 where the shadowed directional light reaches the
// point and 0 where something stands between, ShadowStrength of the way; 1 when the scene casts no
// shadow (ShadowCounts.x == 0). LocalLightShadow(light, worldPosition, normal) is the same for point
// or spot light `light`, in the order CameraData lists them; 1 for a light without a shadow. Both filter as
// ShadowFilterParams.x says (Renderer3DShadowSettings::Filter); a shader that defines DE_SHADOW_PCF_ONLY before
// including this keeps PCF whatever it says, and needs no gl_FragCoord or samplerless texelFetch.
// Defining DE_SHADOW_LAYER_BINDING gives PCSS on the sun the second depth layer (u_ShadowLayer, a texture2D) at
// that binding: a caster hidden under a higher one then shades with its own penumbra.

#ifndef DE_SHADOW_DATA_BINDING
#define DE_SHADOW_DATA_BINDING 5
#endif
#ifndef DE_SHADOW_ATLAS_BINDING
#define DE_SHADOW_ATLAS_BINDING 6
#endif
#ifndef DE_SHADOW_SAMPLER_BINDING
#define DE_SHADOW_SAMPLER_BINDING 7
#endif

const int MAX_SHADOW_TILES = 100;
const int MAX_SHADOW_LOCAL_LIGHTS = 32;

struct ShadowTile
{
	mat4 ViewProjection; // world -> the tile's clip space: xy in -1..1 across it, z = depth 0..1
	vec4 AtlasRect;      // xy = the tile's top-left corner in atlas UV, zw = its size in atlas UV
	vec4 Params;         // x = a cascade's end depth along the view; y = one texel in world units, per unit of distance from the light when z = 1; w = a perspective tile's near plane
};

struct LocalShadow
{
	vec4 Record;   // x = the first tile (-1 none), y = 1 (a spot light's view) or 6 (cube faces +x -x +y -y +z -z), z = strength, w = source radius
	vec4 Position; // xyz = the light's position, w = its range (the tiles' far plane)
};

layout(std140, binding = DE_SHADOW_DATA_BINDING) uniform ShadowData
{
	ivec4 ShadowCounts;  // x = cascades, y = the directional light that casts them (-1 none), z = flags (1 cascade tint, 2 penumbra tint, 4 second layer drawn), w = shadowed local lights
	vec4 ShadowOrigin;   // xyz = where the view's depth is measured from (the camera)
	vec4 ShadowForward;  // xyz = the view direction, w = the blend band at a cascade's end, as a fraction of it
	vec4 ShadowParams;   // x = shadow strength, y = normal offset in texels, z = one atlas texel in UV, w = where shadows end
	vec4 ShadowFilterParams; // x = filter (0 PCF, 1 PCSS, 2 Hard), y = soft quality 0..2, z = the largest penumbra radius in world units, w = tan of half the sun's angle
	ShadowTile Tiles[MAX_SHADOW_TILES]; // the cascades first
	LocalShadow LocalShadows[MAX_SHADOW_LOCAL_LIGHTS];
};

layout(binding = DE_SHADOW_ATLAS_BINDING) uniform texture2D u_ShadowAtlas;
layout(binding = DE_SHADOW_SAMPLER_BINDING) uniform samplerShadow u_ShadowSampler;

// The second depth layer (Renderer3D_ShadowLayer.glsl), only for a shader that names a binding for it; without
// one PCSS reads layer 1 alone. ShadowCounts.z & 4 says this scene drew it. It shares the atlas's texel grid over
// the cascades, and 0 (or 1) in it is no caster.
#if defined(DE_SHADOW_LAYER_BINDING) && !defined(DE_SHADOW_PCF_ONLY)
#define DE_SHADOW_LAYERED
layout(binding = DE_SHADOW_LAYER_BINDING) uniform texture2D u_ShadowLayer;
#endif

// 4 taps one texel either side of the point, each a hardware bilinear 2 x 2 comparison: four blocks that
// tile 4 x 4 texels, kept inside the tile so a kernel at its edge never reads a neighbour's.
float SampleShadowTile(int tile, vec3 worldPosition)
{
	vec4 clip = Tiles[tile].ViewProjection * vec4(worldPosition, 1.0);
	if (clip.w <= 0.0)
		return 1.0;
	vec3 ndc = clip.xyz / clip.w;
	vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0 || ndc.z >= 1.0)
		return 1.0;

	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 atlasUV = rect.xy + uv * rect.zw;
	vec2 lowest = rect.xy + vec2(1.5 * texel);
	vec2 highest = rect.xy + rect.zw - vec2(1.5 * texel);

	float h = texel;
	float lit = 0.0;
	lit += textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(clamp(atlasUV + vec2(-h, -h), lowest, highest), ndc.z), 0.0);
	lit += textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(clamp(atlasUV + vec2(h, -h), lowest, highest), ndc.z), 0.0);
	lit += textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(clamp(atlasUV + vec2(-h, h), lowest, highest), ndc.z), 0.0);
	lit += textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(clamp(atlasUV + vec2(h, h), lowest, highest), ndc.z), 0.0);
	return lit * 0.25;
}

// The PCSS and Hard filters read raw depth with texelFetch, which a compute stage or a shader that must keep the
// PCF answer (the shadow probes) compiles out with DE_SHADOW_PCF_ONLY.
#ifndef DE_SHADOW_PCF_ONLY
#extension GL_EXT_samplerless_texture_functions : require

const int DE_SHADOW_MAX_BLOCKER_TAPS = 16;
const int DE_SHADOW_MAX_FILTER_TAPS = 32;

// Interleaved gradient noise, the same every frame: nothing temporal hides noise that moves.
float DE_ShadowNoise(vec2 offset)
{
	vec2 pixel = gl_FragCoord.xy + offset;
	return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715))));
}

vec2 DE_ShadowVogel(int i, int count, float rotation)
{
	float a = float(i) * 2.39996323 + rotation;
	return sqrt((float(i) + 0.5) / float(count)) * vec2(cos(a), sin(a));
}

bool DE_ShadowProject(int tile, vec3 worldPosition, out vec2 atlasUV, out float depth)
{
	atlasUV = vec2(0.0);
	depth = 0.0;
	vec4 clip = Tiles[tile].ViewProjection * vec4(worldPosition, 1.0);
	if (clip.w <= 0.0)
		return false;
	vec3 ndc = clip.xyz / clip.w;
	vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0 || ndc.z >= 1.0)
		return false;
	atlasUV = Tiles[tile].AtlasRect.xy + uv * Tiles[tile].AtlasRect.zw;
	depth = ndc.z;
	return true;
}

// One depth texel against the point: 0 or 1, no filtering at all (a comparison tap would still blend 2 x 2 texels).
float SampleShadowTileHard(int tile, vec3 worldPosition)
{
	vec2 atlasUV;
	float depth;
	if (!DE_ShadowProject(tile, worldPosition, atlasUV, depth))
		return 1.0;
	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 inside = clamp(atlasUV, rect.xy + vec2(0.5 * texel), rect.xy + rect.zw - vec2(0.5 * texel));
	float stored = texelFetch(u_ShadowAtlas, ivec2(inside / texel), 0).r;
	return depth < stored ? 1.0 : 0.0;
}

// The receiver's plane under a tap offset texels away, relative to the point: followed in full where it falls away from
// the light, but where it rises toward the light only past the first 1.5 texels. Those the normal offset and the
// shadow pass's slope bias clear at their defaults, about as they do for PCF; lowering the comparison there too
// would drop it behind a caster that meets the receiver in a corner and let light in along the join.
float DE_ShadowReceiverPlane(vec2 slope, vec2 offset)
{
	float plane = dot(slope, offset);
	return plane >= 0.0 ? plane : min(plane + 1.5 * length(slope), 0.0);
}

float DE_ShadowBlockerTaps()
{
	return ShadowFilterParams.y > 0.5 ? 16.0 : 8.0;
}

// Search tap i: its direction, and in reach its distance in texels.
vec2 DE_ShadowBlockerTap(int i, int blockerTaps, float searchTexels, out float reach)
{
	float a = float(i) * 2.39996323;
	reach = sqrt(float(i - 3) / float(blockerTaps - 3)) * searchTexels;
	if (i < 4)
	{
		a = float(i) * 2.09439510 + 0.52359878;
		reach = i == 0 ? 0.0 : min(2.0, searchTexels);
	}
	return vec2(cos(a), sin(a));
}

// The blocker search, fixed so the penumbra doesn't flicker: tap 0 is the receiver's own texel and taps 1 to 3 a ring
// 2 texels out, so a caster narrower than the outer taps' spacing still finds its umbra and the texels just outside
// its edge still find it; the rest are a Vogel disk of searchTexels. slope places the receiver's plane under each tap.
// x = the blockers' summed depth, y = their count, z = the depth of the centre and ring's blocker nearest the receiver,
// -1 if they found none. A perspective tile (farPlane > 0) uses planar distances from the light instead of depths.
// mask has a bit set for each tap that found a blocker.
vec3 DE_ShadowBlockers(int tile, vec2 atlasUV, float depth, vec2 slope, float searchTexels, float nearPlane, float farPlane, out uint mask)
{
	mask = 0u;
	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 lowest = rect.xy + vec2(1.5 * texel);
	vec2 highest = rect.xy + rect.zw - vec2(1.5 * texel);
	vec2 centre = atlasUV / texel;
	int blockerTaps = int(DE_ShadowBlockerTaps());
	vec3 result = vec3(0.0, 0.0, -1.0);
	for (int i = 0; i < DE_SHADOW_MAX_BLOCKER_TAPS; ++i)
	{
		if (i >= blockerTaps)
			break;
		float reach;
		vec2 direction = DE_ShadowBlockerTap(i, blockerTaps, searchTexels, reach);
		vec2 tap = clamp(atlasUV + reach * texel * direction, lowest, highest);
		vec2 texelPosition = floor(tap / texel);
		float stored = texelFetch(u_ShadowAtlas, ivec2(texelPosition), 0).r;
		if (stored < depth + DE_ShadowReceiverPlane(slope, texelPosition + 0.5 - centre))
		{
			float found = farPlane > 0.0 ? nearPlane * farPlane / (farPlane - stored * (farPlane - nearPlane)) : stored;
			result.x += found;
			result.y += 1.0;
			if (i < 4)
				result.z = max(result.z, found);
			mask |= 1u << uint(i);
		}
	}
	return result;
}

#ifdef DE_SHADOW_LAYERED
// The second layer under the search taps that found a blocker in the first (mask): a depth there that is a blocker
// too, and whose own penumbra (coneTexels per unit of depth below it, plus 2 texels) reaches the receiver, counts as
// DE_ShadowBlockers counts.
vec3 DE_ShadowHiddenBlockers(int tile, vec2 atlasUV, float depth, vec2 slope, float searchTexels, float coneTexels, uint mask)
{
	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 lowest = rect.xy + vec2(1.5 * texel);
	vec2 highest = rect.xy + rect.zw - vec2(1.5 * texel);
	vec2 centre = atlasUV / texel;
	int blockerTaps = int(DE_ShadowBlockerTaps());
	vec3 hidden = vec3(0.0, 0.0, -1.0);
	for (int i = 0; i < DE_SHADOW_MAX_BLOCKER_TAPS; ++i)
	{
		if (i >= blockerTaps)
			break;
		if ((mask & (1u << uint(i))) == 0u)
			continue;
		float reach;
		vec2 direction = DE_ShadowBlockerTap(i, blockerTaps, searchTexels, reach);
		vec2 tap = clamp(atlasUV + reach * texel * direction, lowest, highest);
		vec2 texelPosition = floor(tap / texel);
		float second = texelFetch(u_ShadowLayer, ivec2(texelPosition), 0).r;
		second = second > 0.0 ? second : 1.0;
		if (second < depth + DE_ShadowReceiverPlane(slope, texelPosition + 0.5 - centre) && reach <= coneTexels * (depth - second) + 2.0)
		{
			hidden.x += second;
			hidden.y += 1.0;
			if (i < 4)
				hidden.z = max(hidden.z, second);
		}
	}
	return hidden;
}
#endif

// The blocker the penumbra is measured from: the whole search's average, unless the centre and ring find one nearer the
// receiver, which covers the point itself. A low caster under the point beside a far caster's wide penumbra would
// otherwise take on the far caster's distance and open a filter wide enough to see light past its own short shadow.
// Never farther than the average: where the ring sees only a far caster and the outer taps a low one hidden under it
// at the point, the far caster alone would widen the filter further.
float DE_ShadowBlocker(vec3 blocker)
{
	return max(blocker.z, blocker.x / blocker.y);
}

// Whether to skip the filter as umbra: only when every search tap found a blocker and the filter is no wider than the
// search's centre and inner ring cover (PCF's kernel). A wider disk can still reach light between the sparse outer
// taps, and skipping it would cut a wide penumbra's tail off to black in texel-sized steps.
bool DE_ShadowUmbra(vec3 blocker, float radiusTexels)
{
	return blocker.y >= DE_ShadowBlockerTaps() && radiusTexels <= 1.5;
}

// The filter: a disk of radiusTexels of hardware comparisons, rotated per pixel by static noise, each against the
// receiver's plane at the tap.
float DE_ShadowFilterDisk(int tile, vec2 atlasUV, float depth, vec2 slope, float radiusTexels)
{
	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 lowest = rect.xy + vec2(1.5 * texel);
	vec2 highest = rect.xy + rect.zw - vec2(1.5 * texel);
	vec2 centre = atlasUV / texel;
	int filterTaps = ShadowFilterParams.y < 0.5 ? 16 : (ShadowFilterParams.y < 1.5 ? 24 : 32);
	float rotation = DE_ShadowNoise(vec2(0.0)) * 6.28318531;
	float lit = 0.0;
	for (int i = 0; i < DE_SHADOW_MAX_FILTER_TAPS; ++i)
	{
		if (i >= filterTaps)
			break;
		vec2 tap = clamp(atlasUV + DE_ShadowVogel(i, filterTaps, rotation) * (radiusTexels * texel), lowest, highest);
		float reference = depth + DE_ShadowReceiverPlane(slope, tap / texel - centre);
		lit += textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(tap, reference), 0.0);
	}
	return lit / float(filterTaps);
}

#ifdef DE_SHADOW_LAYERED
// DE_ShadowFilterDisk on the second layer. Its empty texels hold 0, which a hardware comparison would read as a caster,
// so each tap blends the four texels' own comparisons.
float DE_ShadowFilterDiskLayer(int tile, vec2 atlasUV, float depth, vec2 slope, float radiusTexels)
{
	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 lowest = rect.xy + vec2(1.5 * texel);
	vec2 highest = rect.xy + rect.zw - vec2(1.5 * texel);
	vec2 centre = atlasUV / texel;
	int filterTaps = ShadowFilterParams.y < 0.5 ? 16 : (ShadowFilterParams.y < 1.5 ? 24 : 32);
	float rotation = DE_ShadowNoise(vec2(0.0)) * 6.28318531;
	float lit = 0.0;
	for (int i = 0; i < DE_SHADOW_MAX_FILTER_TAPS; ++i)
	{
		if (i >= filterTaps)
			break;
		vec2 tap = clamp(atlasUV + DE_ShadowVogel(i, filterTaps, rotation) * (radiusTexels * texel), lowest, highest);
		float reference = depth + DE_ShadowReceiverPlane(slope, tap / texel - centre);
		vec2 position = tap / texel - 0.5;
		ivec2 corner = ivec2(floor(position));
		vec2 f = position - vec2(corner);
		vec4 stored = vec4(texelFetch(u_ShadowLayer, corner + ivec2(0, 1), 0).r, texelFetch(u_ShadowLayer, corner + ivec2(1, 1), 0).r,
			texelFetch(u_ShadowLayer, corner + ivec2(1, 0), 0).r, texelFetch(u_ShadowLayer, corner, 0).r);
		vec4 seen = vec4(lessThanEqual(vec4(reference), stored)) + vec4(lessThanEqual(stored, vec4(0.0)));
		lit += mix(mix(min(seen.w, 1.0), min(seen.z, 1.0), f.x), mix(min(seen.x, 1.0), min(seen.y, 1.0), f.x), f.y);
	}
	return lit / float(filterTaps);
}
#endif

// PCSS on a cascade (an orthographic tile): a fixed blocker search over MaxPenumbraRadius, then a rotated disk
// of comparisons whose radius is tan(angle / 2) times the receiver's distance below the blocker (DE_ShadowBlocker),
// at least 1.5 texels. radiusWorld is that radius before the texel floor, 0 where no blocker was found.
float SampleShadowTileSoft(int tile, vec3 worldPosition, vec3 normal, out float radiusWorld)
{
	radiusWorld = 0.0;
	vec2 atlasUV;
	float depth;
	if (!DE_ShadowProject(tile, worldPosition, atlasUV, depth))
		return 1.0;

	mat4 m = Tiles[tile].ViewProjection;
	vec3 row0 = vec3(m[0][0], m[1][0], m[2][0]);
	vec3 row1 = vec3(m[0][1], m[1][1], m[2][1]);
	vec3 row2 = vec3(m[0][2], m[1][2], m[2][2]);
	float depthPerWorld = length(row2);
	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	float texelWorld = Tiles[tile].Params.y;

	// The receiver's plane in the tile: each tap compares against the surface's own depth there, not the centre's,
	// or a wide kernel on a slope finds the slope as its own blocker (DE_ShadowReceiverPlane). Limited to a slope of
	// 4. A receiver steeper than that would find itself past a few texels, so its kernel stays narrow.
	vec3 planeNormal = vec3(dot(row0, normal) / dot(row0, row0), dot(row1, normal) / dot(row1, row1), dot(row2, normal) / depthPerWorld / depthPerWorld);
	float nz = abs(planeNormal.z) < 1e-6 ? 1e-6 : planeNormal.z;
	float slopeLimit = 4.0 * texelWorld * depthPerWorld;
	vec2 fullSlope = -planeNormal.xy / nz * vec2(2.0, -2.0) * (texel / rect.z);
	vec2 slope = clamp(fullSlope, vec2(-slopeLimit), vec2(slopeLimit));
	bool steep = max(abs(fullSlope.x), abs(fullSlope.y)) > slopeLimit;

	// Every blocker lies between the tile's near plane (depth 0) and the receiver, so none can widen the penumbra past
	// tan(angle / 2) times that distance: the search covers no more, which keeps it dense for a small sun.
	float searchWorld = min(ShadowFilterParams.z, ShadowFilterParams.w * depth / depthPerWorld);
	float searchTexels = max(min(searchWorld / texelWorld, rect.z / texel / 16.0), 1.5);
	if (steep)
		searchTexels = min(searchTexels, 4.0);

	uint mask;
	vec3 blocker = DE_ShadowBlockers(tile, atlasUV, depth, slope, searchTexels, 0.0, 0.0, mask);
	if (blocker.y == 0.0)
		return 1.0;

	float distanceWorld = max(depth - DE_ShadowBlocker(blocker), 0.0) / depthPerWorld;
	radiusWorld = min(ShadowFilterParams.w * distanceWorld, ShadowFilterParams.z);
	float radiusTexels = clamp(radiusWorld / texelWorld, 1.5, searchTexels);
	if (DE_ShadowUmbra(blocker, radiusTexels))
		return 0.0;
	float lit = DE_ShadowFilterDisk(tile, atlasUV, depth, slope, radiusTexels);

#ifdef DE_SHADOW_LAYERED
	// A caster hidden under layer 1's adds its own, narrower penumbra, filtered on the second layer; the two are
	// taken as independent parts of the sun's disk. One about as high as layer 1's (a wall's top under a roof, a face
	// inside an overlapping box) adds no distinct penumbra and would only square the first, so one more than half as
	// far from the receiver as layer 1's is left out.
	if ((ShadowCounts.z & 4) == 0 || lit <= 0.0)
		return lit;
	vec3 hidden = DE_ShadowHiddenBlockers(tile, atlasUV, depth, slope, searchTexels, ShadowFilterParams.w / depthPerWorld / texelWorld, mask);
	if (hidden.y > 0.0)
	{
		float hiddenDistance = max(depth - DE_ShadowBlocker(hidden), 0.0);
		if (hiddenDistance <= 0.5 * max(depth - DE_ShadowBlocker(blocker), 0.0))
		{
			radiusWorld = min(ShadowFilterParams.w * hiddenDistance / depthPerWorld, ShadowFilterParams.z);
			lit *= DE_ShadowFilterDiskLayer(tile, atlasUV, depth, slope, clamp(radiusWorld / texelWorld, 1.5, searchTexels));
		}
	}
#endif
	return lit;
}

// PCSS on a point or spot light's tile (a perspective one). Depths compare in the tile's own depth but are measured
// as planar distances from the light, d = n f / (f - z (f - n)); a texel at the receiver spans Params.y times its
// distance. A blocker at distance b from a light of radius R widens the penumbra to R (d - b) / b at the receiver.
float SampleShadowTileSoftLocal(int tile, vec3 worldPosition, vec3 normal, float sourceRadius, float farPlane, out float radiusWorld)
{
	radiusWorld = 0.0;
	mat4 m = Tiles[tile].ViewProjection;
	vec4 clip = m * vec4(worldPosition, 1.0);
	if (clip.w <= 0.0)
		return 1.0;
	vec3 ndc = clip.xyz / clip.w;
	vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0 || ndc.z >= 1.0)
		return 1.0;

	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 atlasUV = rect.xy + uv * rect.zw;
	float depth = ndc.z;
	float nearPlane = Tiles[tile].Params.w;
	float span = farPlane - nearPlane;
	float receiver = clip.w;
	float texelWorld = Tiles[tile].Params.y * receiver;
	float sizeTexels = rect.z / texel;

	// A projection keeps planes planar, so the receiver's depth is linear across the tile. Its gradient comes from
	// two tangents pushed through the projection's derivative at the point. The limits match the sun's: a slope of
	// 4 world units per world unit, a steep receiver's search held to 4 texels.
	vec3 helper = abs(normal.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
	vec3 t1 = cross(normal, helper);
	vec3 t2 = cross(normal, t1);
	vec4 c1 = m * vec4(t1, 0.0);
	vec4 c2 = m * vec4(t2, 0.0);
	vec3 d1 = (c1.xyz - ndc * c1.w) / clip.w;
	vec3 d2 = (c2.xyz - ndc * c2.w) / clip.w;
	float det = d1.x * d2.y - d1.y * d2.x;
	if (abs(det) < 1e-20)
		det = det < 0.0 ? -1e-20 : 1e-20;
	vec2 gradient = vec2(d1.z * d2.y - d2.z * d1.y, d1.x * d2.z - d2.x * d1.z) / det;
	vec2 fullSlope = gradient * vec2(2.0, -2.0) / sizeTexels;
	float depthPerWorld = nearPlane * farPlane / (span * receiver * receiver);
	float slopeLimit = 4.0 * texelWorld * depthPerWorld;
	vec2 slope = clamp(fullSlope, vec2(-slopeLimit), vec2(slopeLimit));
	bool steep = max(abs(fullSlope.x), abs(fullSlope.y)) > slopeLimit;

	// A blocker at the near plane widens the penumbra the most; that, MaxPenumbraRadius and a sixteenth of the tile
	// bound the search. The tile's guard band (Renderer3D) holds a kernel of that last size.
	float searchWorld = min(ShadowFilterParams.z, sourceRadius * max(receiver - nearPlane, 0.0) / nearPlane);
	float searchTexels = max(min(searchWorld / texelWorld, sizeTexels / 16.0), 1.5);
	if (steep)
		searchTexels = min(searchTexels, 4.0);

	uint mask;
	vec3 blocker = DE_ShadowBlockers(tile, atlasUV, depth, slope, searchTexels, nearPlane, farPlane, mask);
	if (blocker.y == 0.0)
		return 1.0;

	float blockerDistance = DE_ShadowBlocker(blocker);
	radiusWorld = min(sourceRadius * max(receiver - blockerDistance, 0.0) / blockerDistance, ShadowFilterParams.z);
	float radiusTexels = clamp(radiusWorld / texelWorld, 1.5, searchTexels);
	if (DE_ShadowUmbra(blocker, radiusTexels))
		return 0.0;
	return DE_ShadowFilterDisk(tile, atlasUV, depth, slope, radiusTexels);
}
#endif

float ShadowDepth(vec3 worldPosition)
{
	return dot(worldPosition - ShadowOrigin.xyz, ShadowForward.xyz);
}

int ShadowCascadeIndex(float depth)
{
	for (int i = 0; i < ShadowCounts.x; ++i)
	{
		if (depth <= Tiles[i].Params.x)
			return i;
	}
	return -1;
}

float DirectionalShadow(vec3 worldPosition, vec3 normal)
{
	if (ShadowCounts.x <= 0)
		return 1.0;

	float depth = ShadowDepth(worldPosition);
	int cascade = ShadowCascadeIndex(depth);
	if (cascade < 0)
		return 1.0;

#ifndef DE_SHADOW_PCF_ONLY
	// A sun without a size keeps PCF under PCSS. These filters take one cascade per pixel, dithered across the
	// blend band, instead of mixing two: half the cost there, and Hard stays 0 or 1.
	bool hard = ShadowFilterParams.x > 1.5;
	if (hard || (ShadowFilterParams.x > 0.5 && ShadowFilterParams.w > 0.0))
	{
		int chosen = cascade;
		float end = Tiles[cascade].Params.x;
		float start = cascade > 0 ? Tiles[cascade - 1].Params.x : 0.0;
		float band = (end - start) * ShadowForward.w;
		if (band > 0.0 && depth > end - band && DE_ShadowNoise(vec2(17.0, 59.0)) < (depth - (end - band)) / band)
			chosen = cascade + 1;
		if (chosen >= ShadowCounts.x)
			return 1.0;
		vec3 position = worldPosition + normal * (ShadowParams.y * Tiles[chosen].Params.y);
		float radius;
		float lit = hard ? SampleShadowTileHard(chosen, position) : SampleShadowTileSoft(chosen, position, normal, radius);
		return mix(1.0, lit, ShadowParams.x);
	}
#endif

	// Pushed off the surface by a few of the cascade's texels, which removes acne where slope bias
	// alone would need too much.
	vec3 offsetPosition = worldPosition + normal * (ShadowParams.y * Tiles[cascade].Params.y);
	float shadow = SampleShadowTile(cascade, offsetPosition);

	// Across the last part of a cascade, fade into the next one so the change of resolution has no seam.
	float end = Tiles[cascade].Params.x;
	float start = cascade > 0 ? Tiles[cascade - 1].Params.x : 0.0;
	float band = (end - start) * ShadowForward.w;
	if (band > 0.0 && depth > end - band)
	{
		float t = (depth - (end - band)) / band;
		float next = 1.0;
		if (cascade + 1 < ShadowCounts.x)
			next = SampleShadowTile(cascade + 1, worldPosition + normal * (ShadowParams.y * Tiles[cascade + 1].Params.y));
		shadow = mix(shadow, next, t);
	}

	return mix(1.0, shadow, ShadowParams.x);
}

// One hardware comparison of the cascade the point lies in: no normal offset, no filter kernel and no
// blend into the next cascade, which suits a medium that has no surface to offset from. Same result as
// DirectionalShadow otherwise: 1 without a shadow, mixed toward the shadow by its strength. A point
// outside every cascade or outside the cascade's map gets outsideLight, which the last cascade's tail
// reaches smoothly over the same fraction the surface shadows blend over (ShadowForward.w).
float DE_DirectionalShadowVolume(vec3 worldPosition, float outsideLight)
{
	if (ShadowCounts.x <= 0)
		return 1.0;
	outsideLight = mix(1.0, outsideLight, ShadowParams.x);
	float depth = ShadowDepth(worldPosition);
	int cascade = ShadowCascadeIndex(depth);
	if (cascade < 0)
		return outsideLight;

	vec4 clip = Tiles[cascade].ViewProjection * vec4(worldPosition, 1.0);
	if (clip.w <= 0.0)
		return outsideLight;
	vec3 ndc = clip.xyz / clip.w;
	vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0 || ndc.z >= 1.0)
		return outsideLight;

	vec4 rect = Tiles[cascade].AtlasRect;
	float texel = ShadowParams.z;
	vec2 tap = clamp(rect.xy + uv * rect.zw, rect.xy + vec2(texel), rect.xy + rect.zw - vec2(texel));
	float lit = textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(tap, ndc.z), 0.0);
	float shadow = mix(1.0, lit, ShadowParams.x);

	if (cascade == ShadowCounts.x - 1)
	{
		float end = Tiles[cascade].Params.x;
		float start = cascade > 0 ? Tiles[cascade - 1].Params.x : 0.0;
		float band = (end - start) * ShadowForward.w;
		if (band > 0.0)
			shadow = mix(shadow, outsideLight, clamp((depth - (end - band)) / band, 0.0, 1.0));
	}
	return shadow;
}

// DE_DirectionalShadowVolume split for media that each have their own outside light: x = the shadow with the
// light's strength applied, y = the weight of the outside light, which is 1 outside every cascade and ramps up
// over the last cascade's tail. A medium's visibility is (1 - y) * x + y * (1 - S + S * outside), S being
// ShadowParams.x. Without a shadow it is (1, 0).
vec2 DE_DirectionalShadowVolumeParts(vec3 worldPosition)
{
	if (ShadowCounts.x <= 0)
		return vec2(1.0, 0.0);
	float depth = ShadowDepth(worldPosition);
	int cascade = ShadowCascadeIndex(depth);
	if (cascade < 0)
		return vec2(1.0, 1.0);

	vec4 clip = Tiles[cascade].ViewProjection * vec4(worldPosition, 1.0);
	if (clip.w <= 0.0)
		return vec2(1.0, 1.0);
	vec3 ndc = clip.xyz / clip.w;
	vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0 || ndc.z >= 1.0)
		return vec2(1.0, 1.0);

	vec4 rect = Tiles[cascade].AtlasRect;
	float texel = ShadowParams.z;
	vec2 tap = clamp(rect.xy + uv * rect.zw, rect.xy + vec2(texel), rect.xy + rect.zw - vec2(texel));
	float lit = textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(tap, ndc.z), 0.0);

	float outside = 0.0;
	if (cascade == ShadowCounts.x - 1)
	{
		float end = Tiles[cascade].Params.x;
		float start = cascade > 0 ? Tiles[cascade - 1].Params.x : 0.0;
		float band = (end - start) * ShadowForward.w;
		if (band > 0.0)
			outside = clamp((depth - (end - band)) / band, 0.0, 1.0);
	}
	return vec2(mix(1.0, lit, ShadowParams.x), outside);
}

// LocalLightShadow for a medium: one hardware comparison, no normal offset and no filter kernel.
float DE_LocalLightShadowVolume(int light, vec3 worldPosition)
{
	if (ShadowCounts.w <= 0)
		return 1.0;
	vec4 record = LocalShadows[light].Record;
	if (record.x < 0.0)
		return 1.0;

	vec3 fromLight = worldPosition - LocalShadows[light].Position.xyz;
	int tile = int(record.x);
	if (record.y > 1.5)
	{
		vec3 a = abs(fromLight);
		if (a.x >= a.y && a.x >= a.z)
			tile += fromLight.x > 0.0 ? 0 : 1;
		else if (a.y >= a.z)
			tile += fromLight.y > 0.0 ? 2 : 3;
		else
			tile += fromLight.z > 0.0 ? 4 : 5;
	}

	vec4 clip = Tiles[tile].ViewProjection * vec4(worldPosition, 1.0);
	if (clip.w <= 0.0)
		return 1.0;
	vec3 ndc = clip.xyz / clip.w;
	vec2 uv = vec2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
	if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0 || ndc.z >= 1.0)
		return 1.0;

	vec4 rect = Tiles[tile].AtlasRect;
	float texel = ShadowParams.z;
	vec2 tap = clamp(rect.xy + uv * rect.zw, rect.xy + vec2(texel), rect.xy + rect.zw - vec2(texel));
	float lit = textureLod(sampler2DShadow(u_ShadowAtlas, u_ShadowSampler), vec3(tap, ndc.z), 0.0);
	return mix(1.0, lit, record.z);
}

float LocalLightShadow(int light, vec3 worldPosition, vec3 normal)
{
	if (ShadowCounts.w <= 0)
		return 1.0;
	vec4 record = LocalShadows[light].Record;
	if (record.x < 0.0)
		return 1.0;

	vec3 fromLight = worldPosition - LocalShadows[light].Position.xyz;
	int tile = int(record.x);
	if (record.y > 1.5)
	{
		// The cube face the point lies in front of: the axis it is farthest along.
		vec3 a = abs(fromLight);
		if (a.x >= a.y && a.x >= a.z)
			tile += fromLight.x > 0.0 ? 0 : 1;
		else if (a.y >= a.z)
			tile += fromLight.y > 0.0 ? 2 : 3;
		else
			tile += fromLight.z > 0.0 ? 4 : 5;
	}

	// A perspective texel grows with the distance from the light.
	float texel = Tiles[tile].Params.y * length(fromLight);
	vec3 position = worldPosition + normal * (ShadowParams.y * texel);
#ifndef DE_SHADOW_PCF_ONLY
	if (ShadowFilterParams.x > 1.5)
		return mix(1.0, SampleShadowTileHard(tile, position), record.z);
	if (ShadowFilterParams.x > 0.5 && record.w > 0.0)
	{
		float radius;
		return mix(1.0, SampleShadowTileSoftLocal(tile, position, normal, record.w, LocalShadows[light].Position.w, radius), record.z);
	}
#endif
	float shadow = SampleShadowTile(tile, position);
	return mix(1.0, shadow, record.z);
}

#ifndef DE_SHADOW_PCF_ONLY
// For the penumbra debug view: blue where PCSS filters a shadow at its narrowest, red at MaxPenumbraRadius, white
// where no blocker was found or PCSS is off.
vec3 ShadowPenumbraTint(vec3 worldPosition, vec3 normal)
{
	if (ShadowCounts.x <= 0 || ShadowFilterParams.x < 0.5 || ShadowFilterParams.x > 1.5 || ShadowFilterParams.w <= 0.0)
		return vec3(1.0);
	int cascade = ShadowCascadeIndex(ShadowDepth(worldPosition));
	if (cascade < 0)
		return vec3(1.0);
	float radius;
	SampleShadowTileSoft(cascade, worldPosition + normal * (ShadowParams.y * Tiles[cascade].Params.y), normal, radius);
	if (radius <= 0.0)
		return vec3(1.0);
	return mix(vec3(0.45, 0.65, 1.0), vec3(1.0, 0.4, 0.25), clamp(radius / ShadowFilterParams.z, 0.0, 1.0));
}
#endif

// Red, green, blue and yellow by cascade, for the debug view.
vec3 ShadowCascadeTint(vec3 worldPosition)
{
	int cascade = ShadowCascadeIndex(ShadowDepth(worldPosition));
	if (cascade == 0) return vec3(1.0, 0.6, 0.6);
	if (cascade == 1) return vec3(0.6, 1.0, 0.6);
	if (cascade == 2) return vec3(0.6, 0.6, 1.0);
	if (cascade == 3) return vec3(1.0, 1.0, 0.6);
	return vec3(1.0);
}
