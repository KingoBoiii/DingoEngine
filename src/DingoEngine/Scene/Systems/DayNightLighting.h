#pragma once
#include "DingoEngine/Graphics/Light.h"

#include <glm/glm.hpp>

#include <optional>

namespace Dingo
{
	struct DayNightCycleComponent;
}

namespace Dingo::Internal
{
	struct DayNightLighting
	{
		glm::vec3 SunTravel{ 0.0f, -1.0f, 0.0f };
		DirectionalLight Sun;
		std::optional<DirectionalLight> Moon;
		float MoonPhase = 0.5f;
		float Night = 0.0f;
		glm::vec3 NightAmbient{ 0.0f };
	};

	// Pure: what one enabled cycle submits. Empty when TimeOfDay or the path gives no finite direction.
	std::optional<DayNightLighting> EvaluateDayNight(const DayNightCycleComponent& cycle);
}
