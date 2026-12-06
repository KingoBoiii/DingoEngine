#include <doctest/doctest.h>

#include "DingoEngine/Asset/AssetTypes.h"
#include "DingoEngine/Graphics/ColourGrade.h"
#include "DingoEngine/Graphics/HalfFloat.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <string>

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

TEST_CASE("the LUT flag needs a usable size and a strength above zero")
{
	ColourGradeSettings grade;
	grade.Enabled = true;
	CHECK(ColourGradeFlagsOf(PackColourGrade(grade, 0)) == 0u);
	CHECK(ColourGradeFlagsOf(PackColourGrade(grade, 1)) == 0u);
	CHECK(ColourGradeFlagsOf(PackColourGrade(grade, 65)) == 0u);

	const ColourGradeUniform packed = PackColourGrade(grade, 17);
	CHECK(ColourGradeFlagsOf(packed) == static_cast<uint32_t>(ColourGradeLut));
	CHECK(packed.Lift.w == 17.0f);
	CHECK(packed.Params.z == 1.0f);

	grade.LutStrength = 0.0f;
	CHECK(ColourGradeFlagsOf(PackColourGrade(grade, 17)) == 0u);
	grade.LutStrength = std::numeric_limits<float>::quiet_NaN();
	CHECK(ColourGradeFlagsOf(PackColourGrade(grade, 17)) == 0u);
	grade.LutStrength = 3.0f;
	CHECK(PackColourGrade(grade, 17).Params.z == 1.0f);

	grade.Enabled = false;
	grade.LutStrength = 1.0f;
	CHECK(ColourGradeFlagsOf(PackColourGrade(grade, 17)) == 0u);
}

namespace
{
	glm::vec3 CubeTexel(const LutData& lut, size_t index)
	{
		uint16_t halves[4];
		std::memcpy(halves, lut.Texels.data() + index * sizeof(halves), sizeof(halves));
		return glm::vec3(HalfToFloat(halves[0]), HalfToFloat(halves[1]), HalfToFloat(halves[2]));
	}
}

TEST_CASE("ParseCubeLut reads a 3D .cube with a title, comments and CRLF, red fastest")
{
	const std::string text =
		"TITLE \"A look with spaces\"\r\n"
		"# a comment\r\n"
		"LUT_3D_SIZE 2\r\n"
		"DOMAIN_MIN 0 0 0\r\n"
		"DOMAIN_MAX 1.0 1.0 1.0\r\n"
		"LUT_3D_INPUT_RANGE 0 1\r\n"
		"\r\n"
		"0 0 0\r\n1 0 0 # red\r\n0 1 0\r\n1 1 0\r\n"
		"0 0 1\r\n1 0 1\r\n0 1 1\r\n\t1 1 1  \r\n";
	std::string error;
	const std::optional<LutData> lut = ParseCubeLut(text, error);
	REQUIRE(lut);
	CHECK(error.empty());
	CHECK(lut->Size == 2);
	CHECK(lut->Format == TextureFormat::RGBA16F);
	CHECK(lut->Texels.size() == 8 * 4 * sizeof(uint16_t));
	CHECK(CubeTexel(*lut, 1) == glm::vec3(1.0f, 0.0f, 0.0f));
	CHECK(CubeTexel(*lut, 2) == glm::vec3(0.0f, 1.0f, 0.0f));
	CHECK(CubeTexel(*lut, 4) == glm::vec3(0.0f, 0.0f, 1.0f));
	CHECK(CubeTexel(*lut, 7) == glm::vec3(1.0f));
}

TEST_CASE("ParseCubeLut refuses what it can't sample")
{
	const auto fails = [](const std::string& text)
	{
		std::string error;
		const bool failed = !ParseCubeLut(text, error);
		return failed && !error.empty();
	};
	const std::string values = "0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n";

	CHECK(fails(""));
	CHECK(fails(values));
	CHECK(fails("LUT_1D_SIZE 2\n0 0 0\n1 1 1\n"));
	CHECK(fails("LUT_3D_SIZE 1\n0 0 0\n"));
	CHECK(fails("LUT_3D_SIZE 65\n"));
	CHECK(fails("LUT_3D_SIZE two\n" + values));
	CHECK(fails("LUT_3D_SIZE 4294967298\n" + values));
	CHECK(fails("LUT_3D_SIZE 2\nLUT_3D_SIZE 2\n" + values));
	CHECK(fails("LUT_3D_SIZE 2\n0 0 0\n"));
	CHECK(fails("LUT_3D_SIZE 2\n" + values + "1 1 1\n"));
	CHECK(fails("LUT_3D_SIZE 2\nDOMAIN_MAX 2 2 2\n" + values));
	CHECK(fails("LUT_3D_SIZE 2\nDOMAIN_MIN -1 0 0\n" + values));
	CHECK(fails("LUT_3D_SIZE 2\nLUT_3D_INPUT_RANGE 0 4\n" + values));
	CHECK(fails("LUT_3D_SIZE 2\n0 0\n" + values));
	CHECK(fails("LUT_3D_SIZE 2\n0 0 x\n" + values));

	std::string error;
	CHECK(ParseCubeLut("LUT_3D_SIZE 2\n" + values, error));
	CHECK(ParseCubeLut("\xEF\xBB\xBFLUT_3D_SIZE 2\n" + values, error));
}

TEST_CASE("ParseCubeLut clamps values to 0..65000")
{
	std::string error;
	const std::optional<LutData> lut = ParseCubeLut("LUT_3D_SIZE 2\n-1 0.5 1e9\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n", error);
	REQUIRE(lut);
	const glm::vec3 first = CubeTexel(*lut, 0);
	CHECK(first.r == 0.0f);
	CHECK(first.g == 0.5f);
	CHECK(first.b == doctest::Approx(65000.0f).epsilon(0.001));
}

TEST_CASE("SplitLutStrip turns tile z into slice z, red along x and green down the rows")
{
	constexpr uint32_t n = 2;
	uint8_t strip[n * n * n * 4] = {};
	for (uint32_t y = 0; y < n; ++y)
	{
		for (uint32_t x = 0; x < n * n; ++x)
		{
			uint8_t* pixel = strip + (y * n * n + x) * 4;
			pixel[0] = static_cast<uint8_t>((x % n) * 255);
			pixel[1] = static_cast<uint8_t>(y * 255);
			pixel[2] = static_cast<uint8_t>((x / n) * 255);
			pixel[3] = 7;
		}
	}

	std::string error;
	const std::optional<LutData> lut = SplitLutStrip(n * n, n, strip, error);
	REQUIRE(lut);
	CHECK(lut->Size == n);
	CHECK(lut->Format == TextureFormat::RGBA16F);
	REQUIRE(lut->Texels.size() == n * n * n * 4 * sizeof(uint16_t));
	for (uint32_t b = 0; b < n; ++b)
	{
		for (uint32_t g = 0; g < n; ++g)
		{
			for (uint32_t r = 0; r < n; ++r)
			{
				const size_t index = (b * n + g) * n + r;
				CHECK(CubeTexel(*lut, index) == glm::vec3(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b)));
				uint16_t alpha = 0;
				std::memcpy(&alpha, lut->Texels.data() + index * 8 + 6, sizeof(alpha));
				CHECK(HalfToFloat(alpha) == 1.0f);
			}
		}
	}

	CHECK_FALSE(SplitLutStrip(n * n + 1, n, strip, error));
	CHECK_FALSE(error.empty());
	CHECK_FALSE(SplitLutStrip(1, 1, strip, error));
	CHECK_FALSE(SplitLutStrip(n * n, n, nullptr, error));
}

TEST_CASE(".cube maps to the ColourLut asset type in any case, and it has a name")
{
	CHECK(AssetTypeFromExtension(".cube") == AssetType::ColourLut);
	CHECK(AssetTypeFromExtension(".CUBE") == AssetType::ColourLut);
	CHECK(std::string(ToString(AssetType::ColourLut)) == "ColourLut");
}
