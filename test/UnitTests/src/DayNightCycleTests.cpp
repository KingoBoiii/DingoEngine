#include <doctest/doctest.h>

#include <DingoEngine/Scene/Components.h>
#include <DingoEngine/Scene/Systems/DayNightLighting.h>

#include <glm/glm.hpp>

#include <limits>
#include <optional>

using namespace Dingo;

TEST_SUITE("DayNightCycleComponent")
{
	TEST_CASE("the sun travels unit length, rises at +X, peaks at noon and sets at -X")
	{
		DayNightCycleComponent cycle;
		cycle.PathTilt = 0.0f;
		cycle.PathYaw = 0.0f;

		const glm::vec3 sunrise = -cycle.SunTravelDirection(6.0f);
		const glm::vec3 noon = -cycle.SunTravelDirection(12.0f);
		const glm::vec3 sunset = -cycle.SunTravelDirection(18.0f);
		const glm::vec3 midnight = -cycle.SunTravelDirection(0.0f);

		CHECK(glm::length(sunrise) == doctest::Approx(1.0f));
		CHECK(sunrise.x == doctest::Approx(1.0f));
		CHECK(sunrise.y == doctest::Approx(0.0f).epsilon(1e-4));
		CHECK(noon.y == doctest::Approx(1.0f));
		CHECK(sunset.x == doctest::Approx(-1.0f));
		CHECK(midnight.y == doctest::Approx(-1.0f));
	}

	TEST_CASE("a tilt leans the noon sun toward +Z and a yaw turns the path about +Y")
	{
		DayNightCycleComponent cycle;
		cycle.PathTilt = 30.0f;
		const glm::vec3 noon = -cycle.SunTravelDirection(12.0f);
		CHECK(noon.z == doctest::Approx(0.5f));
		CHECK(noon.y > 0.8f);

		cycle.PathTilt = 0.0f;
		cycle.PathYaw = 90.0f;
		const glm::vec3 sunrise = -cycle.SunTravelDirection(6.0f);
		CHECK(sunrise.x == doctest::Approx(0.0f).epsilon(1e-4));
		CHECK(sunrise.z == doctest::Approx(-1.0f));
	}

	TEST_CASE("the moon casts shadows only with MoonCastShadows and while it lights the scene")
	{
		DayNightCycleComponent cycle;
		cycle.TimeOfDay = 0.0f;
		cycle.MoonShadowStrength = 0.6f;

		std::optional<Internal::DayNightLighting> midnight = Internal::EvaluateDayNight(cycle);
		REQUIRE(midnight);
		REQUIRE(midnight->Moon);
		CHECK_FALSE(midnight->Moon->CastShadows);

		cycle.MoonCastShadows = true;
		midnight = Internal::EvaluateDayNight(cycle);
		REQUIRE(midnight);
		REQUIRE(midnight->Moon);
		CHECK(midnight->Moon->CastShadows);
		CHECK(midnight->Moon->ShadowStrength == doctest::Approx(0.6f));
		CHECK_FALSE(midnight->Sun.CastShadows);

		cycle.TimeOfDay = 12.0f;
		const std::optional<Internal::DayNightLighting> noon = Internal::EvaluateDayNight(cycle);
		REQUIRE(noon);
		CHECK_FALSE(noon->Moon);

		cycle.TimeOfDay = 0.0f;
		cycle.MoonPhase = 0.0f;
		const std::optional<Internal::DayNightLighting> newMoon = Internal::EvaluateDayNight(cycle);
		REQUIRE(newMoon);
		CHECK_FALSE(newMoon->Moon);

		cycle.MoonPhase = 0.01f;
		const std::optional<Internal::DayNightLighting> sliver = Internal::EvaluateDayNight(cycle);
		REQUIRE(sliver);
		REQUIRE(sliver->Moon);
		CHECK_FALSE(sliver->Moon->CastShadows);

		cycle.MoonPhase = 0.5f;
		cycle.MoonIntensity = 0.0f;
		const std::optional<Internal::DayNightLighting> dark = Internal::EvaluateDayNight(cycle);
		REQUIRE(dark);
		CHECK_FALSE(dark->Moon);
	}

	TEST_CASE("the night ambient is off at noon, full at midnight and off at intensity 0")
	{
		DayNightCycleComponent cycle;
		CHECK(Internal::EvaluateDayNight(cycle)->NightAmbient == glm::vec3(0.0f));

		cycle.NightAmbientColor = { 0.1f, 0.2f, 0.4f };
		cycle.NightAmbientIntensity = 0.5f;
		cycle.TimeOfDay = 12.0f;
		CHECK(Internal::EvaluateDayNight(cycle)->NightAmbient == glm::vec3(0.0f));

		cycle.TimeOfDay = 0.0f;
		const glm::vec3 full = Internal::EvaluateDayNight(cycle)->NightAmbient;
		CHECK(full.x == doctest::Approx(0.05f));
		CHECK(full.y == doctest::Approx(0.1f));
		CHECK(full.z == doctest::Approx(0.2f));

		cycle.MoonPhase = 0.0f;
		CHECK(Internal::EvaluateDayNight(cycle)->NightAmbient.z == doctest::Approx(0.2f));

		cycle.TimeOfDay = 18.0f;
		CHECK(Internal::EvaluateDayNight(cycle)->NightAmbient == glm::vec3(0.0f));

		cycle.TimeOfDay = 0.0f;
		cycle.NightAmbientIntensity = 0.0f;
		CHECK(Internal::EvaluateDayNight(cycle)->NightAmbient == glm::vec3(0.0f));

		cycle.NightAmbientIntensity = std::numeric_limits<float>::infinity();
		CHECK(Internal::EvaluateDayNight(cycle)->NightAmbient == glm::vec3(0.0f));
	}
}
