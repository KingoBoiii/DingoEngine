#include <doctest/doctest.h>

#include "DingoEngine/Core/FrameClock.h"

using namespace Dingo::Internal;

TEST_CASE("FrameClock: is steady")
{
	CHECK(FrameClock::Clock::is_steady);
}

TEST_CASE("FrameClock: a 1 ms delta keeps its precision hours into a run")
{
	const auto start = FrameClock::Clock::time_point{};
	const FrameClock clock(start);

	for (const int hours : { 1, 10, 100 })
	{
		const auto frame = start + std::chrono::hours(hours);
		const auto next = frame + std::chrono::microseconds(1000);
		const float delta = static_cast<float>(clock.Seconds(next) - clock.Seconds(frame));
		CHECK(delta == doctest::Approx(0.001f).epsilon(1e-6));

		const float floatDelta = static_cast<float>(clock.Seconds(next)) - static_cast<float>(clock.Seconds(frame));
		CHECK(floatDelta != doctest::Approx(0.001f).epsilon(1e-3));
	}
}
