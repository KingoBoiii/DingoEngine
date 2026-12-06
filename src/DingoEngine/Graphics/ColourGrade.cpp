#include "depch.h"
#include "DingoEngine/Graphics/ColourGrade.h"

#include <algorithm>
#include <cmath>

namespace Dingo::Internal
{

	namespace
	{
		float Clamped(float value, float neutral, float low, float high)
		{
			return std::isfinite(value) ? std::clamp(value, low, high) : neutral;
		}

		glm::vec3 Clamped(const glm::vec3& value, float neutral, float low, float high)
		{
			return { Clamped(value.x, neutral, low, high), Clamped(value.y, neutral, low, high), Clamped(value.z, neutral, low, high) };
		}
	}

	glm::vec3 BuildWhiteBalance(float temperature, float tint)
	{
		const float t = Clamped(temperature, 0.0f, -1.0f, 1.0f);
		const float g = Clamped(tint, 0.0f, -1.0f, 1.0f);
		if (t == 0.0f && g == 0.0f)
			return glm::vec3(1.0f);

		const glm::vec3 raw(std::exp2(0.4f * t + 0.15f * g), std::exp2(-0.3f * g), std::exp2(-0.4f * t + 0.15f * g));
		return raw / glm::dot(raw, k_Rec709Luma);
	}

	ColourGradeUniform PackColourGrade(const ColourGradeSettings& settings)
	{
		ColourGradeUniform uniform;
		if (!settings.Enabled)
			return uniform;

		uint32_t flags = 0;

		const float temperature = Clamped(settings.Temperature, 0.0f, -1.0f, 1.0f);
		const float tint = Clamped(settings.Tint, 0.0f, -1.0f, 1.0f);
		if (temperature != 0.0f || tint != 0.0f)
		{
			uniform.WhiteBalance = glm::vec4(BuildWhiteBalance(temperature, tint), 0.0f);
			flags |= ColourGradeWhiteBalance;
		}

		const glm::vec3 lift = Clamped(settings.Lift, 0.0f, -0.5f, 0.5f);
		const glm::vec3 gamma = Clamped(settings.Gamma, 1.0f, 0.2f, 5.0f);
		const glm::vec3 gain = Clamped(settings.Gain, 1.0f, 0.0f, 4.0f);
		if (lift != glm::vec3(0.0f) || gamma != glm::vec3(1.0f) || gain != glm::vec3(1.0f))
		{
			uniform.Lift = glm::vec4(lift, 0.0f);
			uniform.InverseGamma = glm::vec4(1.0f / gamma, 1.0f);
			uniform.Gain = glm::vec4(gain, 1.0f);
			flags |= ColourGradeLiftGammaGain;
		}

		const float contrast = Clamped(settings.Contrast, 1.0f, 0.5f, 2.0f);
		if (contrast != 1.0f)
		{
			uniform.Params.x = contrast;
			flags |= ColourGradeContrast;
		}

		const float saturation = Clamped(settings.Saturation, 1.0f, 0.0f, 2.0f);
		if (saturation != 1.0f)
		{
			uniform.Params.y = saturation;
			flags |= ColourGradeSaturation;
		}

		uniform.Params.w = static_cast<float>(flags);
		return uniform;
	}

}
