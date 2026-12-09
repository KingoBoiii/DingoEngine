#pragma once
#include <DingoEngine.h>

#include <cstdint>
#include <string>

namespace Dingo
{

	enum class LaunchSeason : uint8_t { Spring, Summer, Fall, Winter };
	enum class LaunchWeather : uint8_t { Auto, Clear, Rain, Snow };

	const char* ToString(LaunchSeason season);
	const char* ToString(LaunchWeather weather);

	struct LaunchOptions
	{
		bool Check = false;
		bool Autoplay = false;
		int Days = 0;               // with Autoplay: plays this many days and closes; implies FixedDt
		float FixedDt = 0.0f;       // seconds; 0 = the measured delta
		int StepsPerFrame = 1;      // sim steps per OnUpdate; only with a fixed delta
		bool HasStepsPerFrame = false;
		uint32_t Seed = 1;          // valley and weather
		bool HasSeed = false;       // --seed given: a new game from the slots screen uses it instead of a random one
		int Day = 0;                // 1-based day of the season to start on; 0 = a fresh game's
		bool HasSeason = false;
		LaunchSeason Season = LaunchSeason::Spring;
		float TimeHours = -1.0f;    // start time of day in hours; negative = the morning
		LaunchWeather Weather = LaunchWeather::Auto;
		std::string Load;           // slot to load; empty = a new game
		bool LayoutDemo = false;    // --layout=demo
		bool FarmerModel = true;    // --farmer=box draws the placeholder body instead of the KayKit character
		bool Perf = false;
		bool Freeze = false;
		bool NoPost = false;
		bool NoShadows = false;
		bool NoParticles = false;
		bool NoFog = false;
		bool NoInstancing = false;
		bool NoStatic = false;
		bool NoCull = false;
		int NetLoopback = 0;        // with Check: runs this many in-process co-op peers (2 to 4) instead of the check suites
		float NetLagMs = 0.0f;      // on every loopback link, as added delay
		float NetJitterMs = 0.0f;
		float NetLossPercent = 0.0f;
		float Seconds = 0.0f;       // simulated length of a net check run; 0 = its default
		float NetCloseHostAt = -1.0f; // simulated second the loopback host closes; negative = never
		float NetLateJoinAt = -1.0f;  // simulated second the last loopback peer joins the started game; negative = with the rest
		bool Host = false;
		uint16_t HostPort = 0;      // 0 = the engine's default port
		std::string Join;           // "ip" or "ip:port"
		bool Lan = false;
		std::string Name;
		int Players = 4;            // seats a hosted game waits for, 2 to 4
	};

	bool IsScripted(const LaunchOptions& options);

	// Parses once; later calls return the first result, whatever they are given.
	const LaunchOptions& ParseLaunchOptions(const ApplicationCommandLineArgs& args);

	// Parsed on first use, so it must not be called before the Application exists.
	const LaunchOptions& GetLaunchOptions();

}
