#include <doctest/doctest.h>

#include <DingoEngine/Graphics/Light.h>
#include "DingoEngine/Graphics/LightMath.h"

#include <limits>

using namespace Dingo;

TEST_SUITE("LightMath")
{
	TEST_CASE("a point light falls off as (1 - d^2 / range^2)^2 and is 0 from its range on")
	{
		PointLight light;
		light.Position = { 1.0f, 2.0f, 3.0f };
		light.Range = 10.0f;

		CHECK(GetLightAttenuation(light, light.Position) == doctest::Approx(1.0f));
		CHECK(GetLightAttenuation(light, light.Position + glm::vec3(5.0f, 0.0f, 0.0f)) == doctest::Approx(0.5625f));
		CHECK(GetLightAttenuation(light, light.Position + glm::vec3(0.0f, 10.0f, 0.0f)) == doctest::Approx(0.0f));
		CHECK(GetLightAttenuation(light, light.Position + glm::vec3(0.0f, 0.0f, 50.0f)) == doctest::Approx(0.0f));
	}

	TEST_CASE("a ground-plane point light falls off by horizontal distance past its core")
	{
		PointLight light;
		light.Range = 10.0f;
		light.FalloffMode = LightFalloffMode::GroundPlane;
		light.CoreRadius = 4.0f;

		CHECK(GetLightAttenuation(light, { 0.0f, 5.0f, 0.0f }) == doctest::Approx(1.0f));
		CHECK(GetLightAttenuation(light, { 4.0f, 0.0f, 0.0f }) == doctest::Approx(1.0f));
		CHECK(GetLightAttenuation(light, { 7.0f, 0.0f, 0.0f }) == doctest::Approx(0.5625f));
		CHECK(GetLightAttenuation(light, { 0.0f, 3.0f, -7.0f }) == doctest::Approx(0.5625f));
		CHECK(GetLightAttenuation(light, { 0.0f, 11.0f, 0.0f }) == doctest::Approx(0.0f));

		light.CoreRadius = 0.0f;
		PointLight spherical = light;
		spherical.FalloffMode = LightFalloffMode::Spherical;
		CHECK(GetLightAttenuation(light, { 5.0f, 0.0f, 0.0f }) == doctest::Approx(GetLightAttenuation(spherical, { 5.0f, 0.0f, 0.0f })));
		CHECK(GetLightAttenuation(light, { 0.0f, 5.0f, 0.0f }) == doctest::Approx(1.0f));
	}

	TEST_CASE("a ground-plane core is clamped under the range and a bad one counts as 0")
	{
		PointLight light;
		light.Range = 10.0f;
		light.FalloffMode = LightFalloffMode::GroundPlane;

		light.CoreRadius = 50.0f;
		CHECK(Internal::GetGroundCoreRadius(light) == doctest::Approx(9.99f));
		CHECK(std::isfinite(GetLightAttenuation(light, { 9.995f, 0.0f, 0.0f })));
		CHECK(GetLightAttenuation(light, { 9.0f, 0.0f, 0.0f }) == doctest::Approx(1.0f));

		light.CoreRadius = std::numeric_limits<float>::quiet_NaN();
		CHECK(Internal::GetGroundCoreRadius(light) == 0.0f);
		light.CoreRadius = std::numeric_limits<float>::infinity();
		CHECK(Internal::GetGroundCoreRadius(light) == 0.0f);
		light.CoreRadius = -3.0f;
		CHECK(Internal::GetGroundCoreRadius(light) == 0.0f);
	}

	TEST_CASE("the ground-plane marker is only set for a ground-plane point light")
	{
		PointLight light;
		light.CoreRadius = 2.0f;
		CHECK(Internal::GetGroundPlaneMarker(light) == glm::vec3(0.0f));
		CHECK(Internal::GetGroundPlaneMarker(SpotLight{}) == glm::vec3(0.0f));

		light.FalloffMode = LightFalloffMode::GroundPlane;
		CHECK(Internal::GetGroundPlaneMarker(light) == glm::vec3(0.0f, -4.0f, 0.0f));
	}

	TEST_CASE("unusable lights weigh nothing")
	{
		PointLight dark;
		dark.Intensity = 0.0f;
		CHECK(GetLightAttenuation(dark, glm::vec3(0.0f)) == 0.0f);

		PointLight broken;
		broken.Position.x = std::numeric_limits<float>::quiet_NaN();
		CHECK_FALSE(Internal::IsUsableLight(broken));
		CHECK(GetLightAttenuation(broken, glm::vec3(0.0f)) == 0.0f);

		SpotLight noRange;
		noRange.Range = 0.0f;
		CHECK(GetLightAttenuation(noRange, glm::vec3(0.0f, -1.0f, 0.0f)) == 0.0f);
	}

	TEST_CASE("a spot light is full inside its inner cone and dark past its outer one")
	{
		SpotLight light;
		light.Position = glm::vec3(0.0f);
		light.Direction = { 0.0f, -2.0f, 0.0f };
		light.Range = 10.0f;
		light.InnerConeAngle = 20.0f;
		light.OuterConeAngle = 30.0f;

		const float falloff = 1.0f - 0.25f;
		CHECK(GetLightAttenuation(light, { 0.0f, -5.0f, 0.0f }) == doctest::Approx(falloff * falloff));

		const glm::vec3 at25 = 5.0f * glm::vec3(std::sin(glm::radians(25.0f)), -std::cos(glm::radians(25.0f)), 0.0f);
		const float half = GetLightAttenuation(light, at25);
		CHECK(half > 0.0f);
		CHECK(half < falloff * falloff);

		const glm::vec3 at35 = 5.0f * glm::vec3(std::sin(glm::radians(35.0f)), -std::cos(glm::radians(35.0f)), 0.0f);
		CHECK(GetLightAttenuation(light, at35) == doctest::Approx(0.0f));
		CHECK(GetLightAttenuation(light, { 0.0f, 5.0f, 0.0f }) == doctest::Approx(0.0f));
	}

	TEST_CASE("cone set-up: a point light's factor is always 1, a spot's runs 1 to 0 between its angles")
	{
		const Internal::LightCone point = Internal::GetLightCone(PointLight{});
		CHECK(point.Scale == 0.0f);
		CHECK(point.Offset == 1.0f);

		SpotLight light;
		light.Direction = { 0.0f, 0.0f, 3.0f };
		light.InnerConeAngle = 10.0f;
		light.OuterConeAngle = 40.0f;
		const Internal::LightCone cone = Internal::GetLightCone(light);
		CHECK(glm::length(cone.Axis) == doctest::Approx(1.0f));
		CHECK(std::cos(glm::radians(10.0f)) * cone.Scale + cone.Offset == doctest::Approx(1.0f));
		CHECK(std::cos(glm::radians(40.0f)) * cone.Scale + cone.Offset == doctest::Approx(0.0f).epsilon(1e-5));

		SpotLight zero;
		zero.Direction = glm::vec3(0.0f);
		CHECK(Internal::GetLightCone(zero).Axis == glm::vec3(0.0f, -1.0f, 0.0f));
	}
}
