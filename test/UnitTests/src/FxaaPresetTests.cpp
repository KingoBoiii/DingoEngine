#include <doctest/doctest.h>

#include "DingoEngine/Graphics/FxaaPreset.h"

using namespace Dingo;
using namespace Dingo::Internal;

TEST_CASE("FXAA qualities map to presets 10, 12 and 29, cheapest to most thorough")
{
	static_assert(GetFxaaPreset(FxaaQuality::Low) == 10);
	static_assert(GetFxaaPreset(FxaaQuality::Medium) == 12);
	static_assert(GetFxaaPreset(FxaaQuality::High) == 29);

	CHECK(GetFxaaPreset(FxaaQuality::Low) < GetFxaaPreset(FxaaQuality::Medium));
	CHECK(GetFxaaPreset(FxaaQuality::Medium) < GetFxaaPreset(FxaaQuality::High));
}

TEST_CASE("every FXAA quality has its own shader slot below the preset count")
{
	const FxaaQuality qualities[] = { FxaaQuality::Low, FxaaQuality::Medium, FxaaQuality::High };
	bool used[k_FxaaPresetCount] = {};
	for (const FxaaQuality quality : qualities)
	{
		const uint32_t index = GetFxaaPresetIndex(quality);
		REQUIRE(index < k_FxaaPresetCount);
		CHECK_FALSE(used[index]);
		used[index] = true;
	}
	for (const bool slot : used)
		CHECK(slot);
}
