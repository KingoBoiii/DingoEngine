// Output dither: include it with <DingoEngine/Dither.glsl> in the pass that writes a float colour into
// a quantised target, as the last colour operation. Mirrors Dingo::DitherSettings.

uint DitherHash(uint x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

// Uniform in [0, 1), from the pixel and a salt; 24 bits so the float is exact.
float DitherUniform(uvec2 pixel, uint salt)
{
	return float(DitherHash(pixel.x ^ DitherHash(pixel.y ^ DitherHash(salt))) >> 8) * (1.0 / 16777216.0);
}

// Triangular noise of up to +-amplitude per channel, keyed on the pixel so the pattern is static. It
// fades out within one amplitude of 0 and 1, so black and white stay exact.
vec3 Dither(vec3 color, vec2 fragCoord, float amplitude)
{
	if (amplitude <= 0.0)
		return color;
	uvec2 pixel = uvec2(fragCoord);
	vec3 noise = vec3(
		DitherUniform(pixel, 0u) + DitherUniform(pixel, 1u),
		DitherUniform(pixel, 2u) + DitherUniform(pixel, 3u),
		DitherUniform(pixel, 4u) + DitherUniform(pixel, 5u)) - 1.0;
	vec3 edge = clamp(min(color, 1.0 - color) / amplitude, 0.0, 1.0);
	return color + amplitude * noise * edge;
}
