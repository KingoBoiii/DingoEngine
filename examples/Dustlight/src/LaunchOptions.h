#pragma once

#include "GradePresets.h"

#include <DingoEngine.h>

namespace Dingo
{

	struct LaunchOptions
	{
		bool Check = false;
		bool BakeGI = false;
		int Environment = 0;
		float TimeHours = 15.0f;
		bool NoRaymarch = false;
		bool NoAutoExposure = false;
		bool Freeze = false;
		int View = 1;
		ShadowFilter Filter = ShadowFilter::PCF;
		ShadowSoftQuality SoftQuality = ShadowSoftQuality::Medium;
		float SunAngle = 1.5f;
		bool SecondDepthLayer = true;
		float DitherStrength = 0.0f;
		GradePreset Grade = GradePreset::Off;
		bool GradeLut = false;
	};

	LaunchOptions ParseLaunchOptions(const ApplicationCommandLineArgs& args);
	const LaunchOptions& GetLaunchOptions();

}
