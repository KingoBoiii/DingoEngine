#include "depch.h"
#include "DingoEngine/Graphics/GICompose.h"
#include "DingoEngine/Graphics/GIShaderMath.h"
#include "DingoEngine/Graphics/IrradianceVolumeFormat.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Dingo::Internal::GI
{

	static_assert(sizeof(ComposedProbe) == 16 * GlslGi::k_GIProbeVec4s);

	namespace
	{
		float AngleBetween(const glm::vec3& a, const glm::vec3& b)
		{
			return std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f));
		}

		float SrgbChannelToLinear(float c)
		{
			c = (std::max)(c, 0.0f);
			return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}
	}

	glm::vec3 SrgbToLinear(const glm::vec3& color)
	{
		return glm::vec3(SrgbChannelToLinear(color.x), SrgbChannelToLinear(color.y), SrgbChannelToLinear(color.z));
	}

	float ResolvePathTolerance(const glm::vec3* keys, uint32_t count, float degrees)
	{
		if (degrees > 0.0f)
			return glm::radians(degrees);
		const float minimum = glm::radians(k_MinPathToleranceDegrees);
		if (count < 2)
			return minimum;
		float total = 0.0f;
		for (uint32_t k = 0; k + 1 < count; ++k)
			total += AngleBetween(keys[k], keys[k + 1]);
		return (std::max)(0.5f * total / static_cast<float>(count - 1), minimum);
	}

	SunMatch MatchSunPath(const glm::vec3* keys, uint32_t count, const glm::vec3& direction, float tolerance)
	{
		SunMatch best;
		if (count == 0 || !(tolerance > 0.0f))
			return best;

		float bestOff = std::numeric_limits<float>::infinity();
		const auto consider = [&](float off, uint32_t first, float blend)
		{
			if (off < bestOff)
			{
				bestOff = off;
				best.First = first;
				best.Blend = blend;
			}
		};

		if (count == 1)
			consider(AngleBetween(direction, keys[0]), 0, 0.0f);
		for (uint32_t k = 0; k + 1 < count; ++k)
		{
			const glm::vec3& a = keys[k];
			const glm::vec3& b = keys[k + 1];
			glm::vec3 normal = glm::cross(a, b);
			const float normalLength = glm::length(normal);
			bool onArc = false;
			if (normalLength > 1e-6f)
			{
				normal /= normalLength;
				glm::vec3 projected = direction - normal * glm::dot(direction, normal);
				const float projectedLength = glm::length(projected);
				if (projectedLength > 1e-6f)
				{
					projected /= projectedLength;
					const float arc = AngleBetween(a, b);
					const float along = std::atan2(glm::dot(glm::cross(a, projected), normal), glm::dot(a, projected));
					if (along >= 0.0f && along <= arc)
					{
						consider(AngleBetween(direction, projected), k, arc > 0.0f ? along / arc : 0.0f);
						onArc = true;
					}
				}
			}
			if (!onArc)
			{
				consider(AngleBetween(direction, a), k, 0.0f);
				consider(AngleBetween(direction, b), k, 1.0f);
			}
		}

		best.Fade = std::clamp((2.0f * tolerance - bestOff) / tolerance, 0.0f, 1.0f);
		return best;
	}

	void ComputeChannelScales(const IrradianceVolumeData& data, const GIVolumeSettings& settings, const glm::vec4* lightDirections,
		const glm::vec4* lightColors, uint32_t lightCount, glm::vec4* scales)
	{
		for (uint32_t c = 0; c < k_MaxChannels; ++c)
			scales[c] = glm::vec4(0.0f);

		const uint32_t channels = (std::min)(static_cast<uint32_t>(data.Channels.size()), k_MaxChannels);
		glm::vec3 keys[IrradianceVolumeData::k_MaxSunChannels];
		uint32_t keyCount = 0;
		for (uint32_t c = 2; c < channels; ++c)
			keys[keyCount++] = data.Channels[c].Direction;

		const float tolerance = ResolvePathTolerance(keys, keyCount, settings.PathTolerance);
		for (uint32_t i = 0; i < lightCount && keyCount > 0; ++i)
		{
			const glm::vec3 direction(lightDirections[i]);
			const float length = glm::length(direction);
			if (!(length > 1e-6f))
				continue;
			const SunMatch match = MatchSunPath(keys, keyCount, direction / length, tolerance);
			if (match.Fade <= 0.0f)
				continue;
			const glm::vec3 color = SrgbToLinear(glm::vec3(lightColors[i])) * match.Fade;
			scales[2 + match.First] += glm::vec4(color * (1.0f - match.Blend), 0.0f);
			if (match.Blend > 0.0f)
				scales[2 + match.First + 1] += glm::vec4(color * match.Blend, 0.0f);
		}

		if (channels > 0)
			scales[0] = glm::vec4(1.0f);
		if (channels > 1)
			scales[1] = glm::vec4(1.0f);
		for (uint32_t c = 0; c < channels; ++c)
			scales[c] *= settings.Intensity;
	}

	VolumeRecord MakeVolumeRecord(const IrradianceVolumeData& data, const glm::vec3& origin, const GIVolumeSettings& settings, uint32_t probeBase)
	{
		VolumeRecord record;
		record.Origin = glm::vec4(origin + data.LocalOrigin, 1.0f / static_cast<float>(data.GetVisibilityWidth()));
		record.Spacing = glm::vec4(data.Spacing, 1.0f / static_cast<float>(data.GetVisibilityHeight()));
		record.Counts = glm::ivec4(glm::ivec3(data.Counts), static_cast<int32_t>(probeBase));
		record.Params = glm::vec4(settings.NormalBias >= 0.0f ? settings.NormalBias : data.NormalBias,
			settings.ViewBias >= 0.0f ? settings.ViewBias : data.ViewBias, static_cast<float>(data.VisibilityTilesPerRow), 0.0f);
		return record;
	}

	ComposedProbe ComposeProbe(const uint32_t* source, uint32_t probeCount, uint32_t channelCount, uint32_t probe, const glm::vec3* scales)
	{
		const uint32_t state0 = source[static_cast<size_t>(probe) * 2];
		const uint32_t state1 = source[static_cast<size_t>(probe) * 2 + 1];
		glm::vec3 coefficients[k_DgiShCoefficients] = {};
		for (uint32_t channel = 0; channel < channelCount; ++channel)
		{
			const glm::vec3 scale = scales[channel];
			if (scale == glm::vec3(0.0f))
				continue;
			const uint32_t* words = source + static_cast<size_t>(probeCount) * 2 + (static_cast<size_t>(channel) * probeCount + probe) * k_DgiShWords;
			float halves[2 * k_DgiShWords];
			for (uint32_t w = 0; w < k_DgiShWords; ++w)
			{
				halves[w * 2] = UnpackHalfWord(words[w], 0);
				halves[w * 2 + 1] = UnpackHalfWord(words[w], 1);
			}
			for (uint32_t i = 0; i < k_DgiShCoefficients; ++i)
				coefficients[i] += scale * glm::vec3(halves[i * 3], halves[i * 3 + 1], halves[i * 3 + 2]);
		}

		ComposedProbe out;
		out.C[0] = glm::vec4(coefficients[0], UnpackHalfWord(state1, 1));
		out.C[1] = glm::vec4(coefficients[1], UnpackHalfWord(state0, 0));
		out.C[2] = glm::vec4(coefficients[2], UnpackHalfWord(state0, 1));
		out.C[3] = glm::vec4(coefficients[3], UnpackHalfWord(state1, 0));
		const glm::vec3 axis = GlslGi::DE_GIZh3Axis(coefficients[1], coefficients[2], coefficients[3]);
		out.C[4] = glm::vec4(GlslGi::DE_GIZh3Coefficient(coefficients[4], coefficients[5], coefficients[6], coefficients[7], coefficients[8], axis), 0.0f);
		return out;
	}

	std::vector<uint32_t> BuildSourceWords(const IrradianceVolumeData& data)
	{
		const size_t probes = data.GetProbeCount();
		std::vector<uint32_t> words(probes * 2 + data.ChannelSh.size());
		std::memcpy(words.data(), data.ProbeState.data(), (std::min)(data.ProbeState.size(), probes * 4) * sizeof(uint16_t));
		if (!data.ChannelSh.empty())
			std::memcpy(words.data() + probes * 2, data.ChannelSh.data(), data.ChannelSh.size() * sizeof(uint32_t));
		return words;
	}

}
