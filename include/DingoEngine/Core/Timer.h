#pragma once
#include <chrono>

namespace Dingo
{

	/// A stopwatch on std::chrono::steady_clock, so a system clock change never moves it, for measuring durations in your own code.
	class Timer
	{
	public:
		/// Starts timing now.
		Timer();

		/// Restarts the count from zero.
		void Reset();

		/// Seconds since construction or the last Reset.
		float Elapsed() const;
		/// Milliseconds since construction or the last Reset.
		float ElapsedMillis() const;
	private:
		std::chrono::steady_clock::time_point m_Start;
	};

}
