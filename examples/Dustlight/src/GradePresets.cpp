#include "GradePresets.h"

#include "LaunchOptions.h"

namespace Dingo
{

	const char* GetGradePresetName(GradePreset preset)
	{
		static constexpr const char* k_Names[] = { "Off", "Neutral", "Warm", "Cool", "Faded", "Ember LUT" };
		static_assert(sizeof(k_Names) / sizeof(k_Names[0]) == k_GradePresetCount);
		return k_Names[static_cast<int>(preset)];
	}

	const char* GetGradePresetFlag(GradePreset preset)
	{
		static constexpr const char* k_Flags[] = { "off", "neutral", "warm", "cool", "faded", "ember" };
		static_assert(sizeof(k_Flags) / sizeof(k_Flags[0]) == k_GradePresetCount);
		return k_Flags[static_cast<int>(preset)];
	}

	ColourGradeSettings MakeGradePreset(GradePreset preset, Texture* emberLut)
	{
		ColourGradeSettings grade;
		grade.Enabled = preset != GradePreset::Off;
		switch (preset)
		{
		case GradePreset::Warm:
			grade.Temperature = 0.4f;
			grade.Tint = 0.05f;
			grade.Saturation = 1.1f;
			break;
		case GradePreset::Cool:
			grade.Temperature = -0.4f;
			grade.Tint = -0.05f;
			grade.Contrast = 1.1f;
			break;
		case GradePreset::Faded:
			grade.Lift = glm::vec3(0.08f, 0.07f, 0.06f);
			grade.Contrast = 0.85f;
			grade.Saturation = 0.7f;
			break;
		case GradePreset::Ember:
			grade.Lut = emberLut;
			break;
		default:
			break;
		}
		return grade;
	}

	ColourGradeSettings MakeLaunchGrade(Texture* emberLut)
	{
		const LaunchOptions& options = GetLaunchOptions();
		ColourGradeSettings grade = MakeGradePreset(options.Grade, emberLut);
		if (options.GradeLut && emberLut)
		{
			grade.Enabled = true;
			grade.Lut = emberLut;
		}
		return grade;
	}

	bool SameGrade(const ColourGradeSettings& a, const ColourGradeSettings& b)
	{
		if (a.Enabled != b.Enabled)
			return false;
		if (!a.Enabled)
			return true;
		return a.Temperature == b.Temperature && a.Tint == b.Tint && a.Contrast == b.Contrast && a.Saturation == b.Saturation
			&& a.Lift == b.Lift && a.Gamma == b.Gamma && a.Gain == b.Gain && a.Lut == b.Lut && a.LutStrength == b.LutStrength;
	}

	bool MatchesGradePreset(const ColourGradeSettings& grade, GradePreset preset, Texture* emberLut)
	{
		return SameGrade(grade, MakeGradePreset(preset, emberLut));
	}

}
