// HDR output maths: include it with <DingoEngine/HdrOutput.glsl>, after <DingoEngine/ToneMapping.glsl>.
// Colour here is encoded like the SDR back buffer (sRGB, 1.0 = paper white), extended above 1.0; the
// HDR curves end at the encoded peak E = LinearToSrgbExt(peak nits / paper-white nits) instead of 1.0.

vec3 SrgbToLinearExt(vec3 c)
{
	c = max(c, vec3(0.0f));
	vec3 low = c / 12.92f;
	vec3 high = pow((c + vec3(0.055f)) / 1.055f, vec3(2.4f));
	return mix(high, low, lessThanEqual(c, vec3(0.04045f)));
}

vec3 LinearToSrgbExt(vec3 c)
{
	c = max(c, vec3(0.0f));
	vec3 low = c * 12.92f;
	vec3 high = 1.055f * pow(c, vec3(1.0f / 2.4f)) - vec3(0.055f);
	return mix(high, low, lessThanEqual(c, vec3(0.0031308f)));
}

// BT.2087, built from columns: GLSL's mat3 constructor is column-major.
const mat3 k_Rec709ToRec2020 = mat3(
	vec3(0.627404f, 0.069097f, 0.016391f),
	vec3(0.329283f, 0.919540f, 0.088013f),
	vec3(0.043313f, 0.011362f, 0.895595f));

const mat3 k_Rec2020ToRec709 = mat3(
	vec3(1.660490f, -0.124550f, -0.018150f),
	vec3(-0.587641f, 1.132900f, -0.100579f),
	vec3(-0.072850f, -0.008349f, 1.118730f));

vec3 Rec709ToRec2020(vec3 c)
{
	return k_Rec709ToRec2020 * c;
}

vec3 Rec2020ToRec709(vec3 c)
{
	return k_Rec2020ToRec709 * c;
}

// SMPTE ST.2084. Both sides are normalised: y = nits / 10000, and the code value is 0..1.
const float PQ_M1 = 2610.0f / 16384.0f;
const float PQ_M2 = 2523.0f / 32.0f;
const float PQ_C1 = 3424.0f / 4096.0f;
const float PQ_C2 = 2413.0f / 128.0f;
const float PQ_C3 = 2392.0f / 128.0f;

vec3 PqEncode(vec3 y)
{
	vec3 p = pow(clamp(y, vec3(0.0f), vec3(1.0f)), vec3(PQ_M1));
	return pow((vec3(PQ_C1) + PQ_C2 * p) / (vec3(1.0f) + PQ_C3 * p), vec3(PQ_M2));
}

vec3 PqDecode(vec3 code)
{
	vec3 e = pow(clamp(code, vec3(0.0f), vec3(1.0f)), vec3(1.0f / PQ_M2));
	return pow(max(e - vec3(PQ_C1), vec3(0.0f)) / (vec3(PQ_C2) - PQ_C3 * e), vec3(1.0f / PQ_M1));
}

// Where Narkowicz's ACES fit reaches 0.8, and its slope there: the HDR shoulder starts here.
const float k_AcesJunction = 0.982353f;
const float k_AcesJunctionSlope = 0.218635f;

// ToneMapSoft with the target 1.0 replaced by E. A white point below E is treated as E, so the
// curve never runs brighter than its SDR self.
vec3 ToneMapSoftHdr(vec3 color, float knee, float white, float encodedPeak)
{
	float peak = max(color.r, max(color.g, color.b));
	if (peak <= knee)
		return color;

	float headroom = encodedPeak - knee;
	float u = (peak - knee) / headroom;
	float w = max(max(white - knee, 1e-4f) / headroom, 1.0f);
	float mapped = knee + headroom * min(u * (1.0f + u / (w * w)) / (1.0f + u), 1.0f);
	return color * (mapped / peak);
}

// Narkowicz up to the junction, then per channel a Reinhard shoulder that leaves it with the same
// slope and approaches E.
vec3 ToneMapAcesHdr(vec3 color, float encodedPeak)
{
	float range = max(encodedPeak - 0.8f, 1e-4f);
	vec3 t = k_AcesJunctionSlope * max(color - vec3(k_AcesJunction), vec3(0.0f)) / range;
	vec3 shoulder = vec3(0.8f) + range * t / (vec3(1.0f) + t);
	return mix(shoulder, ToneMapACES(color), lessThan(color, vec3(k_AcesJunction)));
}

// Khronos PBR Neutral with the target 1.0 replaced by E.
vec3 ToneMapNeutralHdr(vec3 color, float encodedPeak)
{
	const float startCompression = 0.8 - 0.04;
	const float desaturation = 0.15;

	float lowest = min(color.r, min(color.g, color.b));
	float offset = lowest < 0.08 ? lowest - 6.25 * lowest * lowest : 0.04;
	color -= offset;

	float peak = max(color.r, max(color.g, color.b));
	if (peak < startCompression)
		return color;

	float d = encodedPeak - startCompression;
	float newPeak = encodedPeak - d * d / (peak + d - startCompression);
	color *= newPeak / peak;

	float g = 1.0f - 1.0f / (desaturation * (peak - newPeak) + 1.0f);
	return mix(color, vec3(newPeak), g);
}

// ToneMap for an HDR target. None clips at paper white: only a curve may use the headroom.
vec3 ToneMapHdr(vec3 color, int op, float knee, float white, float encodedPeak)
{
	color = FiniteColor(color);
	if (op == TONEMAP_SOFT)
		return ToneMapSoftHdr(color, knee, white, encodedPeak);
	if (op == TONEMAP_ACES)
		return ToneMapAcesHdr(color, encodedPeak);
	if (op == TONEMAP_NEUTRAL)
		return ToneMapNeutralHdr(color, encodedPeak);
	return min(color, vec3(1.0f));
}
