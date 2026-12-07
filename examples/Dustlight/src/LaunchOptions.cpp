#include "LaunchOptions.h"

#include <DingoEngine.h>

#include <charconv>
#include <cmath>
#include <optional>
#include <string_view>
#include <system_error>

namespace
{
	using namespace Dingo;

	void ParseFlag(const ApplicationCommandLineArgs& args, std::string_view name, bool& out)
	{
		const std::optional<std::string_view> value = args.Get(name);
		if (!value)
			return;

		if (value->empty() || *value == "1" || *value == "true" || *value == "on")
			out = true;
		else if (*value == "0" || *value == "false" || *value == "off")
			out = false;
		else
			DE_WARN("Dustlight: ignoring --{}={} (expected no value, 1/true/on or 0/false/off)", name, *value);
	}

	template<typename T>
	void ParseNumber(const ApplicationCommandLineArgs& args, std::string_view name, T min, T max, T& out)
	{
		const std::optional<std::string_view> value = args.Get(name);
		if (!value)
			return;

		T parsed{};
		const char* end = value->data() + value->size();
		const auto [ptr, error] = std::from_chars(value->data(), end, parsed);
		if (error != std::errc{} || ptr != end || !(parsed >= min) || !(parsed <= max))
		{
			DE_WARN("Dustlight: ignoring --{}={} (expected {} to {})", name, *value, min, max);
			return;
		}
		out = parsed;
	}

	template<typename T, size_t N>
	void ParseChoice(const ApplicationCommandLineArgs& args, std::string_view name, const std::string_view (&names)[N], const char* expected, T& out)
	{
		const std::optional<std::string_view> value = args.Get(name);
		if (!value)
			return;

		for (size_t i = 0; i < N; ++i)
		{
			if (*value == names[i])
			{
				out = static_cast<T>(i);
				return;
			}
		}
		DE_WARN("Dustlight: ignoring --{}={} (expected {})", name, *value, expected);
	}

	LaunchOptions Parse(const ApplicationCommandLineArgs& args)
	{
		static constexpr std::string_view k_Filters[] = { "pcf", "pcss", "hard" };
		static constexpr std::string_view k_Qualities[] = { "low", "medium", "high" };
		LaunchOptions options;
		ParseFlag(args, "check", options.Check);
		ParseFlag(args, "bake-gi", options.BakeGI);
		ParseFlag(args, "no-raymarch", options.NoRaymarch);
		ParseFlag(args, "no-auto-exposure", options.NoAutoExposure);
		ParseFlag(args, "freeze", options.Freeze);
		ParseNumber(args, "env", 0, 3, options.Environment);
		ParseNumber(args, "view", 1, 4, options.View);
		ParseNumber(args, "time", 0.0f, 24.0f, options.TimeHours);
		ParseChoice(args, "shadow-filter", k_Filters, "pcf, pcss or hard", options.Filter);
		ParseChoice(args, "soft-quality", k_Qualities, "low, medium or high", options.SoftQuality);
		ParseNumber(args, "sun-angle", 0.0f, 10.0f, options.SunAngle);
		ParseFlag(args, "shadow-layer", options.SecondDepthLayer);
		if (const std::optional<std::string_view> dither = args.Get("dither"); dither && dither->empty())
			options.DitherStrength = 1.0f;
		else
			ParseNumber(args, "dither", 0.0f, 2.0f, options.DitherStrength);
		static constexpr std::string_view k_Grades[] = { "off", "neutral", "warm", "cool", "faded", "ember" };
		static_assert(sizeof(k_Grades) / sizeof(k_Grades[0]) == k_GradePresetCount);
		ParseChoice(args, "grade", k_Grades, "off, neutral, warm, cool, faded or ember", options.Grade);
		ParseFlag(args, "grade-lut", options.GradeLut);
		return options;
	}
}

namespace Dingo
{

	LaunchOptions ParseLaunchOptions(const ApplicationCommandLineArgs& args)
	{
		return Parse(args);
	}

	const LaunchOptions& GetLaunchOptions()
	{
		static const LaunchOptions s_Options = ParseLaunchOptions(Application::Get().GetCommandLineArgs());
		return s_Options;
	}

}
