#include <doctest/doctest.h>

#include "DingoEngine/Graphics/ColourGrade.h"

#include <cmath>
#include <limits>

using namespace Dingo;
using namespace Dingo::Internal;

TEST_CASE("white balance is exactly neutral at zero and keeps a grey's luma everywhere else")
{
	CHECK(BuildWhiteBalance(0.0f, 0.0f) == glm::vec3(1.0f));

	for (int i = -4; i <= 4; ++i)
	{
		for (int j = -4; j <= 4; ++j)
		{
			const glm::vec3 gains = BuildWhiteBalance(static_cast<float>(i) / 4.0f, static_cast<float>(j) / 4.0f);
			CHECK(std::isfinite(gains.r));
			CHECK(std::isfinite(gains.g));
			CHECK(std::isfinite(gains.b));
			CHECK(gains.r > 0.0f);
			CHECK(gains.g > 0.0f);
			CHECK(gains.b > 0.0f);
			CHECK(glm::dot(gains, k_Rec709Luma) == doctest::Approx(1.0f).epsilon(1e-6));
		}
	}
}

TEST_CASE("warm white balance favours red, cool favours blue, and magenta tint lowers green")
{
	const glm::vec3 warm = BuildWhiteBalance(1.0f, 0.0f);
	CHECK(warm.r > warm.b);
	const glm::vec3 cool = BuildWhiteBalance(-1.0f, 0.0f);
	CHECK(cool.b > cool.r);
	const glm::vec3 magenta = BuildWhiteBalance(0.0f, 1.0f);
	CHECK(magenta.g < magenta.r);
	CHECK(magenta.g < magenta.b);
	const glm::vec3 green = BuildWhiteBalance(0.0f, -1.0f);
	CHECK(green.g > green.r);
	CHECK(green.g > green.b);
}

TEST_CASE("white balance clamps its inputs to -1..1 and treats a non-finite one as 0")
{
	CHECK(BuildWhiteBalance(5.0f, 0.0f) == BuildWhiteBalance(1.0f, 0.0f));
	CHECK(BuildWhiteBalance(0.0f, -7.0f) == BuildWhiteBalance(0.0f, -1.0f));
	CHECK(BuildWhiteBalance(std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()) == glm::vec3(1.0f));
}

TEST_CASE("a grade that is off, or on with every field neutral, sets no flag")
{
	ColourGradeSettings settings;
	settings.Contrast = 2.0f;
	settings.Lift = glm::vec3(0.2f);
	CHECK(ColourGradeFlagsOf(PackColourGrade(settings)) == 0u);

	ColourGradeSettings neutral;
	neutral.Enabled = true;
	CHECK(ColourGradeFlagsOf(PackColourGrade(neutral)) == 0u);
}

TEST_CASE("each non-neutral control sets its own flag and packs its value")
{
	ColourGradeSettings settings;
	settings.Enabled = true;

	SUBCASE("white balance")
	{
		settings.Temperature = 0.5f;
		const ColourGradeUniform packed = PackColourGrade(settings);
		CHECK(ColourGradeFlagsOf(packed) == ColourGradeWhiteBalance);
		CHECK(glm::vec3(packed.WhiteBalance) == BuildWhiteBalance(0.5f, 0.0f));
	}
	SUBCASE("lift, gamma and gain")
	{
		settings.Gamma = glm::vec3(2.0f, 1.0f, 0.5f);
		const ColourGradeUniform packed = PackColourGrade(settings);
		CHECK(ColourGradeFlagsOf(packed) == ColourGradeLiftGammaGain);
		CHECK(glm::vec3(packed.InverseGamma) == glm::vec3(0.5f, 1.0f, 2.0f));
		CHECK(glm::vec3(packed.Gain) == glm::vec3(1.0f));
		CHECK(glm::vec3(packed.Lift) == glm::vec3(0.0f));
	}
	SUBCASE("contrast")
	{
		settings.Contrast = 1.5f;
		const ColourGradeUniform packed = PackColourGrade(settings);
		CHECK(ColourGradeFlagsOf(packed) == ColourGradeContrast);
		CHECK(packed.Params.x == 1.5f);
	}
	SUBCASE("saturation")
	{
		settings.Saturation = 0.0f;
		const ColourGradeUniform packed = PackColourGrade(settings);
		CHECK(ColourGradeFlagsOf(packed) == ColourGradeSaturation);
		CHECK(packed.Params.y == 0.0f);
	}
}

TEST_CASE("the grade clamps every field to its range, and a non-finite field is neutral")
{
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();

	ColourGradeSettings wild;
	wild.Enabled = true;
	wild.Contrast = 10.0f;
	wild.Saturation = -3.0f;
	wild.Lift = glm::vec3(-2.0f, 2.0f, 0.1f);
	wild.Gamma = glm::vec3(0.0f, 100.0f, 1.0f);
	wild.Gain = glm::vec3(-1.0f, 9.0f, 2.0f);
	const ColourGradeUniform packed = PackColourGrade(wild);
	CHECK(packed.Params.x == 2.0f);
	CHECK(packed.Params.y == 0.0f);
	CHECK(glm::vec3(packed.Lift) == glm::vec3(-0.5f, 0.5f, 0.1f));
	CHECK(packed.InverseGamma.x == doctest::Approx(1.0f / 0.2f));
	CHECK(packed.InverseGamma.y == doctest::Approx(1.0f / 5.0f));
	CHECK(glm::vec3(packed.Gain) == glm::vec3(0.0f, 4.0f, 2.0f));

	ColourGradeSettings broken;
	broken.Enabled = true;
	broken.Temperature = nan;
	broken.Tint = inf;
	broken.Contrast = nan;
	broken.Saturation = -inf;
	broken.Lift = glm::vec3(nan);
	broken.Gamma = glm::vec3(inf);
	broken.Gain = glm::vec3(nan);
	CHECK(ColourGradeFlagsOf(PackColourGrade(broken)) == 0u);
}
