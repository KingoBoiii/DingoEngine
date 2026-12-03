#include <doctest/doctest.h>

#include "DingoEngine/Graphics/DitherStep.h"

#include <limits>

using namespace Dingo;
using namespace Dingo::Internal;

TEST_CASE("dither steps by one 8-bit level on 8-bit UNORM and not at all on float or unknown targets")
{
	CHECK(GetDitherStep(TextureFormat::RGBA8_UNORM) == doctest::Approx(1.0f / 255.0f));
	CHECK(GetDitherStep(TextureFormat::R8) == doctest::Approx(1.0f / 255.0f));
	CHECK(GetDitherStep(TextureFormat::RGBA16F) == 0.0f);
	CHECK(GetDitherStep(TextureFormat::RGBA32F) == 0.0f);
	CHECK(GetDitherStep(TextureFormat::R11G11B10F) == 0.0f);
	CHECK(GetDitherStep(TextureFormat::Unknown) == 0.0f);
}

TEST_CASE("dither amplitude is the step times the clamped strength, and 0 when off")
{
	const float step = 1.0f / 255.0f;
	DitherSettings settings;
	CHECK(GetDitherAmplitude(settings, step) == 0.0f);

	settings.Enabled = true;
	CHECK(GetDitherAmplitude(settings, step) == doctest::Approx(step));
	CHECK(GetDitherAmplitude(settings, 0.0f) == 0.0f);

	settings.Strength = 0.0f;
	CHECK(GetDitherAmplitude(settings, step) == 0.0f);
	settings.Strength = -3.0f;
	CHECK(GetDitherAmplitude(settings, step) == 0.0f);
	settings.Strength = 5.0f;
	CHECK(GetDitherAmplitude(settings, step) == doctest::Approx(2.0f * step));
	settings.Strength = 1.5f;
	CHECK(GetDitherAmplitude(settings, step) == doctest::Approx(1.5f * step));
}

TEST_CASE("a non-finite dither strength falls back to 1 and a non-finite step to none")
{
	const float step = 1.0f / 255.0f;
	DitherSettings settings;
	settings.Enabled = true;
	settings.Strength = std::numeric_limits<float>::quiet_NaN();
	CHECK(GetDitherAmplitude(settings, step) == doctest::Approx(step));
	settings.Strength = std::numeric_limits<float>::infinity();
	CHECK(GetDitherAmplitude(settings, step) == doctest::Approx(step));

	settings.Strength = 1.0f;
	CHECK(GetDitherAmplitude(settings, std::numeric_limits<float>::quiet_NaN()) == 0.0f);
	CHECK(GetDitherAmplitude(settings, std::numeric_limits<float>::infinity()) == 0.0f);
}
