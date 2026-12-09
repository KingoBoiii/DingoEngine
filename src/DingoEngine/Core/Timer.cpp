#include "depch.h"
#include "DingoEngine/Core/Timer.h"

namespace Dingo
{

	Timer::Timer()
	{
		Reset();
	}

	void Timer::Reset()
	{
		m_Start = std::chrono::steady_clock::now();
	}

	float Timer::Elapsed() const
	{
		return static_cast<float>(std::chrono::duration<double>(std::chrono::steady_clock::now() - m_Start).count());
	}

	float Timer::ElapsedMillis() const
	{
		return Elapsed() * 1000.0f;
	}

}


