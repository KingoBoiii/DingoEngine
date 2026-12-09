#include <doctest/doctest.h>

#include <DingoEngine/Networking/NetLayer.h>

#include <DingoNet/Bytes.h>

#if DE_NET_STEAM
#include <OnlineTransport.h>
#endif

#include <chrono>
#include <functional>
#include <initializer_list>
#include <memory>
#include <thread>
#include <vector>

using namespace Dingo;
using namespace Dingo::Networking;

namespace
{
	struct UdpPing
	{
		static constexpr uint8_t Id = 1;
		static constexpr Net::Direction Dir = Net::Direction::Both;
		static constexpr Net::Delivery Send = Net::Delivery::Reliable;
		static constexpr const char* Name = "UdpPing";

		uint32_t Value = 0;

		void Write(Net::ByteWriter& writer) const { writer.U32(Value); }
		bool Read(Net::ByteReader& reader) { Value = reader.U32(); return true; }
	};

	// Not DingoNet's default, so a game running on this machine doesn't answer the tests' browsers.
	constexpr uint16_t k_TestLanPort = 37961;

	NetParams MakeParams(const char* name)
	{
		NetParams params;
		params.PlayerName = name;
		params.LanPort = k_TestLanPort;
		params.LanQueryAddress = "127.0.0.1";
		return params;
	}

	bool PumpUntil(std::initializer_list<NetLayer*> layers, const std::function<bool()>& done, double seconds = 5.0)
	{
		const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
		while (!done())
		{
			if (std::chrono::steady_clock::now() > end)
				return false;
			for (NetLayer* layer : layers)
				layer->OnUpdate(0.0f);
			for (NetLayer* layer : layers)
				layer->OnLateUpdate(0.0f);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return true;
	}
}

TEST_CASE("NetLayer: a UDP host and client on 127.0.0.1 connect and exchange a message")
{
	NetLayer host(MakeParams("Host"));
	NetLayer client(MakeParams("Guest"));

	REQUIRE(host.Host(0));
	CHECK(host.GetState() == NetState::Hosting);
	REQUIRE(host.GetPort() != 0);
	REQUIRE_MESSAGE(host.GetLastError().empty(), host.GetLastError());

	REQUIRE(client.Join("127.0.0.1", host.GetPort()));
	CHECK(client.GetState() == NetState::Joining);
	CHECK(client.GetPort() == 0);
	REQUIRE(PumpUntil({ &host, &client }, [&] { return client.GetState() == NetState::Joined; }));
	CHECK(client.GetLocalSeat() == 1);
	CHECK(host.GetSeatedCount() == 2);

	uint32_t hostGot = 0;
	host.GetRouter().On<UdpPing>([&](int, const UdpPing& ping) { hostGot = ping.Value; });
	uint32_t clientGot = 0;
	client.GetRouter().On<UdpPing>([&](int, const UdpPing& ping) { clientGot = ping.Value; });
	CHECK(client.GetSession().Send(0, UdpPing{ 42 }));
	CHECK(host.GetSession().Broadcast(UdpPing{ 7 }) == 1);
	CHECK(PumpUntil({ &host, &client }, [&] { return hostGot == 42 && clientGot == 7; }));

	host.Close();
	CHECK(host.GetPort() == 0);
	CHECK(PumpUntil({ &client }, [&] { return client.GetState() == NetState::Offline; }));
}

TEST_CASE("NetLayer: the LAN browser lists a host on localhost and joins it")
{
	NetLayer host(MakeParams("Host"));
	NetLayer browser(MakeParams("Guest"));
	host.SetLanGameData({ 'f', 'a', 'r', 'm' });

	REQUIRE(host.Host(0));
	REQUIRE_MESSAGE(host.GetLastError().empty(), host.GetLastError());
	REQUIRE(browser.StartBrowse());
	CHECK(browser.IsBrowsing());
	REQUIRE(PumpUntil({ &host, &browser }, [&] { return !browser.GetLanHosts().empty(); }));

	const Net::LanHostInfo info = browser.GetLanHosts().front();
	CHECK(browser.GetLanHosts().size() == 1);
	CHECK(info.Name == "Host");
	CHECK(info.GamePort == host.GetPort());
	CHECK(info.SeatsTaken == 1);
	CHECK(info.SeatsMax == 4);
	CHECK(info.Accepting);
	CHECK(info.ProtocolMatches);
	CHECK(info.ContentMatches);
	CHECK(info.GameData == std::vector<uint8_t>{ 'f', 'a', 'r', 'm' });

	REQUIRE(browser.Join(info.Address, info.GamePort));
	CHECK_FALSE(browser.IsBrowsing());
	CHECK(browser.GetLanHosts().empty());
	REQUIRE(PumpUntil({ &host, &browser }, [&] { return browser.GetState() == NetState::Joined; }));

	NetLayer second(MakeParams("Second"));
	REQUIRE(second.StartBrowse());
	REQUIRE(PumpUntil({ &host, &browser, &second }, [&] { return !second.GetLanHosts().empty() && second.GetLanHosts().front().SeatsTaken == 2; }));
}

TEST_CASE("NetLayer: hosting with LAN advertising off, and the transport overloads")
{
	NetParams params = MakeParams("Host");
	params.LanPort = 0;
	NetLayer host(params);
	NetLayer browser(MakeParams("Guest"));

	REQUIRE(host.Host(0));
	REQUIRE(browser.StartBrowse());
	CHECK_FALSE(PumpUntil({ &host, &browser }, [&] { return !browser.GetLanHosts().empty(); }, 1.5));
	browser.StopBrowse();
	CHECK_FALSE(browser.IsBrowsing());

	CHECK_FALSE(host.Host(std::unique_ptr<Net::Transport>()));
	CHECK(host.GetState() == NetState::Offline);
	CHECK_FALSE(host.GetLastError().empty());
	CHECK_FALSE(browser.Join(std::unique_ptr<Net::Transport>()));
	CHECK(browser.GetState() == NetState::Offline);
}

#if DE_NET_STEAM
TEST_CASE("NetLayer: with Steam down, HostOnline and JoinOnline fall back to UDP")
{
	NetLayer host(MakeParams("Host"));
	NetLayer client(MakeParams("Guest"));

	std::unique_ptr<Net::Transport> hostTransport = Net::HostOnline(nullptr, nullptr, nullptr, 0, {}, {}, "127.0.0.1");
	const auto* udp = dynamic_cast<const Net::UdpTransport*>(hostTransport.get());
	REQUIRE(udp);
	const uint16_t port = udp->GetPort();
	REQUIRE(host.Host(std::move(hostTransport)));

	REQUIRE(client.Join(Net::JoinOnline(nullptr, nullptr, 0, Net::OnlineAddress{ "127.0.0.1", port })));
	CHECK(PumpUntil({ &host, &client }, [&] { return client.GetState() == NetState::Joined; }));
}
#else
TEST_CASE("NetLayer: a build without the Steamworks SDK defines DE_NET_STEAM as 0")
{
	CHECK(DE_NET_STEAM == 0);
}
#endif
