#include "depch.h"
#include "DingoEngine/Scene/Systems/DayNightLighting.h"
#include "DingoEngine/Scene/Components.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace Dingo::Internal
{

	namespace
	{
		constexpr float k_MinCastingMoonLight = 0.001f;

		bool IsFiniteVec(const glm::vec3& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}
	}

	std::optional<DayNightLighting> EvaluateDayNight(const DayNightCycleComponent& cycle)
	{
		const glm::vec3 sunTravel = cycle.SunTravelDirection(std::isfinite(cycle.TimeOfDay) ? cycle.TimeOfDay : 12.0f);
		if (!IsFiniteVec(sunTravel))
			return std::nullopt;

		DayNightLighting result;
		result.SunTravel = sunTravel;

		const float sunFactor = glm::smoothstep(-0.04f, 0.02f, -sunTravel.y);
		result.Sun = DirectionalLight{ sunTravel, cycle.SunColor, cycle.SunIntensity * sunFactor,
			cycle.SunCastShadows && sunFactor > 0.01f, cycle.SunShadowStrength, 0xFFFFFFFFu, cycle.SunVolumetricIntensity, 0u, cycle.SunSourceAngle };

		const float phase = std::isfinite(cycle.MoonPhase) ? std::clamp(cycle.MoonPhase, 0.0f, 1.0f) : 0.5f;
		result.MoonPhase = phase;
		const float illumination = 0.5f - 0.5f * std::cos(glm::two_pi<float>() * phase);
		const float moonFactor = glm::smoothstep(-0.02f, 0.15f, sunTravel.y) * illumination;
		const float moonLight = moonFactor * cycle.MoonIntensity;
		if (moonLight > 0.0f)
		{
			result.Moon = DirectionalLight{ -sunTravel, cycle.MoonColor, moonLight,
				cycle.MoonCastShadows && moonLight > k_MinCastingMoonLight, cycle.MoonShadowStrength, 0xFFFFFFFFu, cycle.MoonVolumetricIntensity, 0u, cycle.MoonSourceAngle };
		}

		result.Night = 1.0f - glm::smoothstep(-0.24f, -0.035f, -sunTravel.y);
		const glm::vec3 nightAmbient = cycle.NightAmbientColor * cycle.NightAmbientIntensity * result.Night;
		if (IsFiniteVec(nightAmbient))
			result.NightAmbient = nightAmbient;

		return result;
	}

}
