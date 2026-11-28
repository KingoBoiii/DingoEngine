#include <doctest/doctest.h>

#include <DingoEngine/Scene/Components.h>

#include <glm/glm.hpp>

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
}
