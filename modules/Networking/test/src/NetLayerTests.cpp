#include <doctest/doctest.h>

#include <DingoEngine/Log.h>
#include <DingoEngine/Networking/NetLayer.h>
#include "DingoEngine/Core/LogLifecycle.h"

#include <DingoNet/Bytes.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <vector>

using namespace Dingo;
using namespace Dingo::Networking;

namespace
{
	using Kind = Net::Session::Event::Kind;

	struct TestPing
	{
		static constexpr uint8_t Id = 1;
		static constexpr Net::Direction Dir = Net::Direction::Both;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "TestPing";

		uint32_t Value = 0;

		void Write(Net::ByteWriter& writer) const { writer.U32(Value); }
		bool Read(Net::ByteReader& reader) { Value = reader.U32(); return true; }
	};

	struct FakeClock
	{
		std::chrono::steady_clock::time_point Now = std::chrono::steady_clock::time_point(std::chrono::hours(1));
	};

	constexpr float k_FrameSeconds = 1.0f / 60.0f;

	NetParams MakeParams(FakeClock& clock, const char* name)
	{
		NetParams params;
		params.PlayerName = name;
		params.Clock = [&clock] { return clock.Now; };
		return params;
	}

	void Pump(FakeClock& clock, std::initializer_list<NetLayer*> layers, int frames = 1)
	{
		for (int frame = 0; frame < frames; frame++)
		{
			clock.Now += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(k_FrameSeconds));
			for (NetLayer* layer : layers)
				layer->OnUpdate(k_FrameSeconds);
			for (NetLayer* layer : layers)
				layer->OnLateUpdate(k_FrameSeconds);
		}
	}

	bool PumpUntilJoined(FakeClock& clock, NetLayer& host, NetLayer& client)
	{
		for (int frame = 0; frame < 120 && client.GetState() != NetState::Joined; frame++)
			Pump(clock, { &host, &client });
		return client.GetState() == NetState::Joined;
	}

	std::string LogText()
	{
		static const bool s_Opened = Internal::OpenLogFile(std::filesystem::temp_directory_path() / "DingoNetTests");
		REQUIRE(s_Opened);
		Log::Flush();
		std::ifstream stream(Log::GetFilePath(), std::ios::binary);
		std::ostringstream text;
		text << stream.rdbuf();
		return text.str();
	}

	size_t Occurrences(const std::string& text, const std::string& needle)
	{
		size_t count = 0;
		for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1))
			count++;
		return count;
	}
}

TEST_CASE("NetLayer: two loopback peers connect and exchange a router message")
{
	FakeClock clock;
	NetLayer host(MakeParams(clock, "Host"));
	NetLayer client(MakeParams(clock, "Guest"));
	host.OnAttach();
	client.OnAttach();

	std::vector<Kind> hostEvents;
	host.SetEventHandler([&](const Net::Session::Event& e) { hostEvents.push_back(e.Type); });

	REQUIRE(host.HostLoopback());
	CHECK(host.GetState() == NetState::Hosting);
	CHECK(host.IsHost());
	CHECK(host.GetLocalSeat() == 0);

	REQUIRE(client.JoinLoopback(host));
	CHECK(client.GetState() == NetState::Joining);
	CHECK(client.GetLocalSeat() == -1);

	REQUIRE(PumpUntilJoined(clock, host, client));
	CHECK(client.GetLocalSeat() == 1);
	CHECK(host.GetSeatedCount() == 2);
	CHECK(client.GetSeatedCount() == 2);
	CHECK(host.GetSession().NameOf(1) == "Guest");
	REQUIRE(hostEvents.size() == 1);
	CHECK(hostEvents[0] == Kind::Joined);

	int hostFrom = -1;
	uint32_t hostGot = 0;
	host.GetRouter().On<TestPing>([&](int slot, const TestPing& ping) { hostFrom = slot; hostGot = ping.Value; });
	uint32_t clientGot = 0;
	client.GetRouter().On<TestPing>([&](int, const TestPing& ping) { clientGot = ping.Value; });

	CHECK(client.GetSession().Send(0, TestPing{ 42 }));
	CHECK(host.GetSession().Broadcast(TestPing{ 7 }) == 1);
	Pump(clock, { &host, &client }, 3);

	CHECK(hostFrom == 1);
	CHECK(hostGot == 42);
	CHECK(clientGot == 7);
	CHECK(host.GetRouter().Stats(TestPing::Id).Received == 1);

	client.OnDetach();
	host.OnDetach();
	CHECK(host.GetState() == NetState::Offline);
	CHECK(client.GetState() == NetState::Offline);
}

TEST_CASE("NetLayer: a client hears the host close at once")
{
	FakeClock clock;
	NetLayer host(MakeParams(clock, "Host"));
	NetLayer client(MakeParams(clock, "Guest"));
	REQUIRE(host.HostLoopback());
	REQUIRE(client.JoinLoopback(host));
	REQUIRE(PumpUntilJoined(clock, host, client));

	std::vector<Net::Session::Event> clientEvents;
	client.SetEventHandler([&](const Net::Session::Event& e) { clientEvents.push_back(e); });

	host.Close();
	CHECK(host.GetState() == NetState::Offline);
	Pump(clock, { &host, &client }, 3);

	CHECK(client.GetState() == NetState::Offline);
	REQUIRE(clientEvents.size() == 1);
	CHECK(clientEvents[0].Type == Kind::Lost);
	CHECK(client.GetLastError().starts_with("Host left"));
}

TEST_CASE("NetLayer: a silent host times the client out in under 6 s")
{
	FakeClock clock;
	NetLayer host(MakeParams(clock, "Host"));
	NetLayer client(MakeParams(clock, "Guest"));
	REQUIRE(host.HostLoopback());
	REQUIRE(client.JoinLoopback(host));
	REQUIRE(PumpUntilJoined(clock, host, client));

	Net::LeaveReason reason = Net::LeaveReason::Bye;
	bool lost = false;
	client.SetEventHandler([&](const Net::Session::Event& e)
	{
		if (e.Type == Kind::Lost)
		{
			lost = true;
			reason = e.Leave;
		}
	});

	const auto silentFrom = clock.Now;
	while (!lost && clock.Now - silentFrom < std::chrono::seconds(10))
		Pump(clock, { &client });

	const double seconds = std::chrono::duration<double>(clock.Now - silentFrom).count();
	REQUIRE(lost);
	CHECK(reason == Net::LeaveReason::TimedOut);
	CHECK(seconds >= 4.0);
	CHECK(seconds < 6.0);
	CHECK(client.GetState() == NetState::Offline);
	CHECK(client.GetLastError().starts_with("Connection lost (timeout)"));
	CHECK(host.GetState() == NetState::Hosting);
}

TEST_CASE("NetLayer: loopback joins that can't work fail with a reason")
{
	FakeClock clock;
	NetLayer offline(MakeParams(clock, "A"));
	NetLayer client(MakeParams(clock, "B"));

	CHECK_FALSE(client.JoinLoopback(offline));
	CHECK(client.GetState() == NetState::Offline);
	CHECK_FALSE(client.GetLastError().empty());

	REQUIRE(client.HostLoopback());
	CHECK_FALSE(client.JoinLoopback(client));
	CHECK(client.GetState() == NetState::Hosting);

	REQUIRE(offline.HostLoopback());
	offline.Close();
	CHECK_FALSE(client.JoinLoopback(offline));
	CHECK(client.GetState() == NetState::Offline);
}

TEST_CASE("NetLayer: DingoNet's log reaches the engine log while a NetLayer is attached")
{
	const std::string probe = "messages: NetLogProbe has id 0xF5";
	const auto register_probe = []
	{
		Net::MessageRouter router;
		CHECK_FALSE(router.OnRaw(0xF5, Net::Direction::Both, "NetLogProbe", [](int, std::span<const uint8_t>) { return true; }));
	};

	const size_t before = Occurrences(LogText(), "[Net] " + probe);
	{
		NetLayer first;
		NetLayer second;
		first.OnAttach();
		second.OnAttach();
		register_probe();
		CHECK(Occurrences(LogText(), "[Net] " + probe) == before + 1);

		second.OnDetach();
		register_probe();
		CHECK(Occurrences(LogText(), "[Net] " + probe) == before + 2);
		first.OnDetach();
	}

	register_probe();
	CHECK(Occurrences(LogText(), "[Net] " + probe) == before + 2);
}
