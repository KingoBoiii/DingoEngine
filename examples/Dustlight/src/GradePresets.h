#pragma once

#include <DingoEngine.h>

namespace Dingo
{

	enum class GradePreset
	{
		Off,
		Neutral,
		Warm,
		Cool,
		Faded,
		Ember,
		Count
	};

	constexpr int k_GradePresetCount = static_cast<int>(GradePreset::Count);

	const char* GetGradePresetName(GradePreset preset);
	const char* GetGradePresetFlag(GradePreset preset);
	ColourGradeSettings MakeGradePreset(GradePreset preset, Texture* emberLut);
	ColourGradeSettings MakeLaunchGrade(Texture* emberLut);
	bool SameGrade(const ColourGradeSettings& a, const ColourGradeSettings& b);
	bool MatchesGradePreset(const ColourGradeSettings& grade, GradePreset preset, Texture* emberLut);

}
