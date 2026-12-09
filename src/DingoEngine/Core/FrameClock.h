#pragma once
#include <chrono>

namespace Dingo::Internal
{

	// Seconds since start in double: float loses ~0.24 ms of resolution after an hour, which
	// would show up as jitter in every frame delta.
	class FrameClock
	{
	public:
		using Clock = std::chrono::steady_clock;

		explicit FrameClock(Clock::time_point start = Clock::now()) : m_Start(start) {}

		double Seconds(Clock::time_point now = Clock::now()) const
		{
			return std::chrono::duration<double>(now - m_Start).count();
		}

	private:
		Clock::time_point m_Start;
	};

}
