// Irradiance-probe terms shared by the GI baker, the compose pass and the lit shaders: octahedral mapping,
// SH L2 projection and evaluation, the L1 + ZH3 runtime reduction, and the DDGI probe weight. Include <DingoEngine/Ibl.glsl> first (DE_ShBasis,
// DE_ShLambertOverPi, DE_ShIrradiance). Stays in the GLSL subset that compiles as C++ over GLM, so the baker and
// GIBakerTests.cpp run this text.
//
// Stored SH coefficients are already convolved with the cosine lobe and divided by pi, so evaluating them
// gives irradiance / pi. A visibility tile is 10 x 10 texels: an 8 x 8 octahedral interior and a 1-texel border.

#ifndef DE_GI_MATH_GLSL
#define DE_GI_MATH_GLSL

const int k_GIVisibilityInterior = 8;
const int k_GIVisibilityTile = 10;

vec2 DE_GISignNotZero(vec2 v)
{
	return vec2(v.x >= 0.0f ? 1.0f : -1.0f, v.y >= 0.0f ? 1.0f : -1.0f);
}

// Unit direction to [-1, 1]^2; the -z hemisphere folds over the diagonals.
vec2 DE_GIOctEncode(vec3 n)
{
	float l1 = abs(n.x) + abs(n.y) + abs(n.z);
	vec2 p = vec2(n.x, n.y) * (1.0f / max(l1, 1e-20f));
	if (n.z < 0.0f)
		p = (vec2(1.0f) - abs(vec2(p.y, p.x))) * DE_GISignNotZero(p);
	return p;
}

vec3 DE_GIOctDecode(vec2 p)
{
	vec3 n = vec3(p.x, p.y, 1.0f - abs(p.x) - abs(p.y));
	if (n.z < 0.0f)
	{
		vec2 folded = (vec2(1.0f) - abs(vec2(n.y, n.x))) * DE_GISignNotZero(vec2(n.x, n.y));
		n.x = folded.x;
		n.y = folded.y;
	}
	return normalize(n);
}

// Continuous texel coordinate of a direction inside its tile, texel centres at i + 0.5: the interior spans [1, 9].
vec2 DE_GIVisibilityTexel(vec3 dir)
{
	return (DE_GIOctEncode(dir) * 0.5f + vec2(0.5f)) * float(k_GIVisibilityInterior) + vec2(1.0f);
}

// Direction at the centre of interior texel (x, y), each in [0, 8).
vec3 DE_GIVisibilityTexelDirection(int x, int y)
{
	vec2 uv = (vec2(float(x), float(y)) + vec2(0.5f)) * (1.0f / float(k_GIVisibilityInterior));
	return DE_GIOctDecode(uv * 2.0f - vec2(1.0f));
}

// Weight of a radiance sample along d for stored coefficient i (0..8) of an L2 projection.
float DE_GIShProjectionWeight(int i, vec3 d)
{
	return DE_ShBasis(i, d) * DE_ShLambertOverPi(i == 0 ? 0 : (i < 4 ? 1 : 2));
}

vec3 DE_GIShL1IrradianceOverPi(vec3 c0, vec3 c1, vec3 c2, vec3 c3, vec3 n)
{
	return max(c0 * DE_ShBasis(0, n) + c1 * DE_ShBasis(1, n) + c2 * DE_ShBasis(2, n) + c3 * DE_ShBasis(3, n), vec3(0.0f));
}

vec3 DE_GIShL2IrradianceOverPi(vec3 c0, vec3 c1, vec3 c2, vec3 c3, vec3 c4, vec3 c5, vec3 c6, vec3 c7, vec3 c8, vec3 n)
{
	return max(DE_ShIrradiance(c0, c1, c2, c3, c4, c5, c6, c7, c8, n), vec3(0.0f));
}

// A combined probe is k_GIProbeVec4s vec4s: C0..C3 as DE_GIShL1IrradianceOverPi's inputs (the w of each is probe
// state), C4 = (the L2 band's zonal coefficient about DE_GIZh3Axis of C1..C3, 0).
const int k_GIProbeVec4s = 5;

// The summed L1's dominant direction, Rec.709-luminance weighted per coefficient (x, y, z from SH order y, z, x); +y when L1 is zero.
vec3 DE_GIZh3Axis(vec3 c1, vec3 c2, vec3 c3)
{
	const vec3 w = vec3(0.2126f, 0.7152f, 0.0722f);
	vec3 a = vec3(dot(c3, w), dot(c1, w), dot(c2, w));
	float l2 = dot(a, a);
	return l2 > 1e-24f ? a * (1.0f / sqrt(l2)) : vec3(0.0f, 1.0f, 0.0f);
}

// The L2 band's zonal part about the unit axis: sqrt(4 pi / 5) * sum of c_m Y2m(axis), so the band
// contributes z * Y20(dot(n, axis)) = z * 0.315392 * (3 t^2 - 1).
vec3 DE_GIZh3Coefficient(vec3 c4, vec3 c5, vec3 c6, vec3 c7, vec3 c8, vec3 axis)
{
	return (c4 * DE_ShBasis(4, axis) + c5 * DE_ShBasis(5, axis) + c6 * DE_ShBasis(6, axis)
		+ c7 * DE_ShBasis(7, axis) + c8 * DE_ShBasis(8, axis)) * 1.5853309f;
}

vec3 DE_GIShL1Zh3IrradianceOverPi(vec3 c0, vec3 c1, vec3 c2, vec3 c3, vec3 zh, vec3 n)
{
	vec3 axis = DE_GIZh3Axis(c1, c2, c3);
	float t = dot(n, axis);
	return max(c0 * DE_ShBasis(0, n) + c1 * DE_ShBasis(1, n) + c2 * DE_ShBasis(2, n) + c3 * DE_ShBasis(3, n)
		+ zh * (0.315392f * (3.0f * t * t - 1.0f)), vec3(0.0f));
}

// The cage is the 8 probes around a point: grid is (biased position - local origin) / spacing.
ivec3 DE_GICageBase(vec3 grid, ivec3 counts)
{
	return clamp(ivec3(floor(grid)), ivec3(0), max(counts - ivec3(2), ivec3(0)));
}

// Zero along an axis with one probe, so its duplicate corner gets no trilinear weight.
vec3 DE_GICageAlpha(vec3 grid, ivec3 base, ivec3 counts)
{
	return clamp(grid - vec3(base), vec3(0.0f), vec3(1.0f)) * min(vec3(counts - ivec3(1)), vec3(1.0f));
}

ivec3 DE_GICageCorner(ivec3 base, int corner, ivec3 counts)
{
	return min(base + ivec3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1), counts - ivec3(1));
}

vec3 DE_GICornerTrilinear(vec3 alpha, int corner)
{
	vec3 offset = vec3(float(corner & 1), float((corner >> 1) & 1), float((corner >> 2) & 1));
	return mix(vec3(1.0f) - alpha, alpha, offset);
}

int DE_GIProbeIndex(ivec3 coords, ivec3 counts)
{
	return coords.x + coords.y * counts.x + coords.z * counts.x * counts.y;
}

// Continuous atlas texel coordinate (texel centres at i + 0.5) of a direction in a probe's visibility tile.
vec2 DE_GIAtlasTexel(vec3 dir, int probe, int tilesPerRow)
{
	vec2 tile = vec2(float(probe % tilesPerRow), float(probe / tilesPerRow)) * float(k_GIVisibilityTile);
	return tile + DE_GIVisibilityTexel(dir);
}

vec3 DE_GIBiasedPosition(vec3 world, vec3 normal, vec3 toCamera, float normalBias, float viewBias)
{
	return world + normal * normalBias + toCamera * viewBias;
}

// Unnormalised DDGI weight of one cage probe. trilinear is the per-axis trilinear weight of this corner;
// moments is the probe's filtered (mean distance, mean squared distance) towards the biased point.
float DE_GIProbeWeight(vec3 world, vec3 normal, vec3 biasedWorld, vec3 probePosition, vec3 trilinear, vec2 moments)
{
	vec3 toWorld = probePosition - world;
	vec3 toProbe = toWorld * (1.0f / max(length(toWorld), 1e-6f));
	float wrap = (dot(toProbe, normal) + 1.0f) * 0.5f;
	float weight = wrap * wrap + 0.2f;

	float distanceToProbe = length(probePosition - biasedWorld);
	float mean = moments.x;
	float variance = abs(mean * mean - moments.y);
	float chebyshev = 1.0f;
	if (distanceToProbe > mean)
	{
		float v = distanceToProbe - mean;
		chebyshev = variance / max(variance + v * v, 1e-12f);
		chebyshev = max(chebyshev * chebyshev * chebyshev, 0.0f);
	}
	weight *= max(0.05f, chebyshev);
	weight = max(0.000001f, weight);

	float crush = 0.2f;
	if (weight < crush)
		weight *= weight * weight * (1.0f / (crush * crush));

	return weight * max(0.001f, trilinear.x * trilinear.y * trilinear.z);
}

#endif
