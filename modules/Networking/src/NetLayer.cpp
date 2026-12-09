#include "DingoEngine/Networking/NetLayer.h"
#include "DingoEngine/Networking/NetScene.h"

#include <DingoEngine/Core/Application.h>
#include <DingoEngine/Log.h>

#include <DingoNet/Conditioner.h>
#include <DingoNet/Log.h>
#include <DingoNet/LoopbackTransport.h>
#include <DingoNet/UdpTransport.h>
#include <DingoNet/Version.h>

#include <algorithm>
#include <format>

namespace Dingo::Networking
{

	namespace
	{
		int s_AttachedLayers = 0;
		int s_BackgroundHolds = 0;
		bool s_SavedUpdateInBackground = false;

		void RouteNetLog(Net::LogLevel level, std::string_view message)
		{
			switch (level)
			{
				case Net::LogLevel::Trace: DE_TRACE_TAG("Net", "{}", message); break;
				case Net::LogLevel::Info: DE_INFO_TAG("Net", "{}", message); break;
				case Net::LogLevel::Warn: DE_WARN_TAG("Net", "{}", message); break;
				case Net::LogLevel::Error: DE_ERROR_TAG("Net", "{}", message); break;
			}
		}

		std::string DescribeEnd(const Net::Session::Event& e)
		{
			std::string text;
			if (e.Type == Net::Session::Event::Kind::Rejected)
			{
				switch (e.Rejection)
				{
					case Net::RejectReason::ProtocolMismatch: text = "Turned away: different game version"; break;
					case Net::RejectReason::ContentMismatch: text = "Turned away: different game content"; break;
					case Net::RejectReason::NotAccepting: text = "Turned away: the host is not accepting players"; break;
					case Net::RejectReason::Full: text = "Turned away: the session is full"; break;
				}
			}
			else
			{
				switch (e.Leave)
				{
					case Net::LeaveReason::Bye: text = "Host left"; break;
					case Net::LeaveReason::TimedOut: text = "Connection lost (timeout)"; break;
					case Net::LeaveReason::Kicked: text = "Kicked by the host"; break;
					case Net::LeaveReason::TransportLost: text = "Connection lost"; break;
				}
			}
			if (!e.Detail.empty())
				text += std::format(" ({})", e.Detail);
			return text;
		}
	}

	NetLayer::NetLayer(NetParams params)
		: Layer("NetLayer"), m_Params(std::move(params))
	{
		m_Session.SetRouter(&m_Router);
	}

	NetLayer::~NetLayer()
	{
		Close();
		if (m_NetScene)
			m_NetScene->LayerDestroyed();
		if (m_Attached)
			OnDetach();
	}

	void NetLayer::OnAttach()
	{
		if (m_Attached)
			return;
		m_Attached = true;
		if (s_AttachedLayers++ == 0)
			Net::SetLogHandler(&RouteNetLog);

		const Net::Version version = Net::GetVersion();
		if (version.Major != DE_DINGONET_PIN_MAJOR || version.Minor != DE_DINGONET_PIN_MINOR || version.Patch != DE_DINGONET_PIN_PATCH)
		{
			DE_ERROR_TAG("Net", "Linked DingoNet is {}.{}.{}, the module is built for {}.{}.{}: run scripts/fetch-dingonet and rebuild",
				version.Major, version.Minor, version.Patch, DE_DINGONET_PIN_MAJOR, DE_DINGONET_PIN_MINOR, DE_DINGONET_PIN_PATCH);
		}
	}

	void NetLayer::OnDetach()
	{
		Close();
		if (!m_Attached)
			return;
		m_Attached = false;
		if (--s_AttachedLayers == 0)
			Net::SetLogHandler(nullptr);
	}

	void NetLayer::OnUpdate(float)
	{
		if (m_Browser)
			m_Browser->Poll();

		if (m_State == NetState::Offline)
			return;

		const uint64_t serial = m_SessionSerial;
		if (m_Params.BeforePoll)
		{
			const auto beforePoll = m_Params.BeforePoll;
			beforePoll();
			if (m_SessionSerial != serial)
				return;
		}
		if (m_Session.Active())
			m_Session.Update();

		for (const Net::Session::Event& e : m_Session.TakeEvents())
		{
			HandleEvent(e);
			if (m_EventHandler)
			{
				const auto handler = m_EventHandler;
				handler(e);
			}
			if (m_SessionSerial != serial)
				return;
		}

		const bool isHost = m_Session.IsHost();
		for (const Net::Session::Message& message : m_Session.TakeMessages())
		{
			m_Router.Dispatch(message.Slot, message.Data, isHost);
			if (m_SessionSerial != serial)
				return;
		}

		if (m_NetScene && m_Session.Active())
		{
			m_NetScene->Receive();
			if (m_SessionSerial != serial)
				return;
		}

		if (m_State != NetState::Offline && !m_Session.Active())
			Ended();
		else if (m_LanHost)
			Advertise();
	}

	void NetLayer::OnLateUpdate(float)
	{
		if (!m_Session.Active())
			return;
		if (m_NetScene)
			m_NetScene->Flush();
		if (m_Session.Active())
			m_Session.Update();
	}

	bool NetLayer::Host(uint16_t port)
	{
		Close();
		StopBrowse();
		std::string error;
		std::unique_ptr<Net::UdpTransport> transport = Net::UdpTransport::Listen("0.0.0.0", port, error);
		if (!transport)
		{
			Fail(std::format("Can't host on port {}: {}", port, error));
			return false;
		}
		const uint16_t boundPort = transport->GetPort();
		if (!Open(std::move(transport), true))
			return false;
		m_Port = boundPort;

		if (m_Params.LanPort == 0)
			return true;
		Net::LanHostParams lan;
		lan.Port = m_Params.LanPort;
		lan.Protocol = m_Params.Protocol;
		lan.ContentHash = m_Session.GetParams().ContentHash;
		lan.GamePort = m_Port;
		lan.Name = m_Params.PlayerName;
		m_LanHost = Net::LanHost::Open(lan, error);
		if (!m_LanHost)
		{
			m_LastError = std::format("Hosting, but LAN browsers can't see this session: port {}: {}", m_Params.LanPort, error);
			DE_WARN_TAG("Net", "{}", m_LastError);
			return true;
		}
		Advertise();
		return true;
	}

	bool NetLayer::Host(std::unique_ptr<Net::Transport> transport)
	{
		Close();
		StopBrowse();
		if (!transport)
		{
			Fail("Can't host: no transport");
			return false;
		}
		return Open(std::move(transport), true);
	}

	bool NetLayer::Join(std::unique_ptr<Net::Transport> transport)
	{
		Close();
		StopBrowse();
		if (!transport)
		{
			Fail("Can't join: no transport");
			return false;
		}
		return Open(std::move(transport), false);
	}

	bool NetLayer::Join(const std::string& address, uint16_t port)
	{
		Close();
		StopBrowse();
		std::string error;
		std::unique_ptr<Net::UdpTransport> transport = Net::UdpTransport::Connect(address, port, error);
		if (!transport)
		{
			Fail(std::format("Can't join {}:{}: {}", address, port, error));
			return false;
		}
		return Open(std::move(transport), false);
	}

	bool NetLayer::HostLoopback()
	{
		Close();
		StopBrowse();
		std::unique_ptr<Net::LoopbackTransport> transport = Net::LoopbackTransport::Listen();
		Net::LoopbackTransport* listener = transport.get();
		if (!Open(std::move(transport), true))
			return false;
		m_LoopbackHost = listener;
		return true;
	}

	bool NetLayer::JoinLoopback(NetLayer& host)
	{
		if (&host == this)
		{
			Fail("A NetLayer can't join its own loopback session");
			return false;
		}
		Close();
		StopBrowse();
		if (!host.m_LoopbackHost || host.m_State != NetState::Hosting || !host.m_Session.Active())
		{
			Fail("Can't join over loopback: that NetLayer is not hosting a loopback session");
			return false;
		}
		std::unique_ptr<Net::LoopbackTransport> transport = Net::LoopbackTransport::Connect(*static_cast<Net::LoopbackTransport*>(host.m_LoopbackHost));
		if (!transport)
		{
			Fail("Can't join over loopback: the host refused the connection");
			return false;
		}
		return Open(std::move(transport), false);
	}

	void NetLayer::Close()
	{
		if (m_State == NetState::Offline && !m_Session.Active())
			return;
		if (m_Session.Active())
			m_Session.Stop();
		m_SessionSerial++;
		Ended();
	}

	int NetLayer::GetSeatedCount() const
	{
		return m_Session.Connected() ? m_Session.SeatedCount() : 0;
	}

	void NetLayer::SetLanGameData(std::vector<uint8_t> data)
	{
		if (data.size() > Net::LAN_MAX_GAME_DATA)
			data.resize(Net::LAN_MAX_GAME_DATA);
		m_LanGameData = std::move(data);
		if (m_LanHost)
			Advertise();
	}

	bool NetLayer::StartBrowse()
	{
		StopBrowse();
		Net::LanBrowserParams params;
		params.Port = m_Params.LanPort == 0 ? Net::LAN_DEFAULT_PORT : m_Params.LanPort;
		params.QueryAddress = m_Params.LanQueryAddress;
		params.Protocol = m_Params.Protocol;
		params.ContentHash = m_NetScene ? Net::WithReplication(m_Params.ContentHash, m_NetScene->GetReplicationParams()) : m_Params.ContentHash;
		params.Clock = m_Params.Clock;
		std::string error;
		m_Browser = Net::LanBrowser::Open(params, error);
		if (!m_Browser)
		{
			Fail(std::format("Can't browse the LAN: {}", error));
			return false;
		}
		return true;
	}

	void NetLayer::StopBrowse()
	{
		m_Browser.reset();
	}

	const std::vector<Net::LanHostInfo>& NetLayer::GetLanHosts() const
	{
		static const std::vector<Net::LanHostInfo> s_None;
		return m_Browser ? m_Browser->Hosts() : s_None;
	}

	void NetLayer::Advertise()
	{
		Net::LanHostStatus status;
		status.SeatsTaken = (std::max)(1, GetSeatedCount());
		status.SeatsMax = m_Session.MaxSlots();
		status.Accepting = m_Session.IsAccepting() && GetSeatedCount() < m_Session.MaxSlots();
		status.GameData = m_LanGameData;
		m_LanHost->SetStatus(status);
		m_LanHost->Poll();
	}

	bool NetLayer::Open(std::unique_ptr<Net::Transport> transport, bool host)
	{
		Close();
		(void)m_Session.TakeEvents();
		(void)m_Session.TakeMessages();

		Net::SessionParams params;
		params.MaxSlots = std::clamp(m_Params.MaxPlayers, 1, Net::MAX_SESSION_SLOTS);
		params.Protocol = m_Params.Protocol;
		params.ContentHash = m_NetScene ? Net::WithReplication(m_Params.ContentHash, m_NetScene->GetReplicationParams()) : m_Params.ContentHash;
		params.Build = m_Params.Build;
		const double timeout = (std::max)(0.5, m_Params.Timeout);
		params.Timeout = timeout;
		params.PingInterval = (std::min)(1.0, timeout / 2.0);
		params.HandshakeTimeout = timeout;
		params.Clock = m_Params.Clock;
		m_Session.SetParams(std::move(params));

		if (host)
			m_Session.StartHost(Condition(std::move(transport)), m_Params.PlayerName);
		else
			m_Session.StartClient(Condition(std::move(transport)), m_Params.PlayerName);

		if (!m_Session.Active())
		{
			Fail("The session did not start");
			return false;
		}

		m_SessionSerial++;
		m_State = host ? NetState::Hosting : NetState::Joining;
		m_LastError.clear();
		HoldBackgroundUpdates();
		DE_INFO_TAG("Net", "{}", m_Session.Describe());
		return true;
	}

	std::unique_ptr<Net::Transport> NetLayer::Condition(std::unique_ptr<Net::Transport> transport) const
	{
		if (m_Params.LagMs <= 0.0f && m_Params.JitterMs <= 0.0f && m_Params.LossPercent <= 0.0f)
			return transport;

		Net::ConditionerParams params;
		params.LagSeconds = (std::max)(0.0f, m_Params.LagMs) / 1000.0;
		params.JitterSeconds = (std::max)(0.0f, m_Params.JitterMs) / 1000.0;
		params.Loss = std::clamp(m_Params.LossPercent / 100.0f, 0.0f, 1.0f);
		params.Clock = m_Params.Clock;
		return std::make_unique<Net::Conditioner>(std::move(transport), std::move(params));
	}

	void NetLayer::Fail(std::string error)
	{
		DE_ERROR_TAG("Net", "{}", error);
		m_LastError = std::move(error);
	}

	void NetLayer::HandleEvent(const Net::Session::Event& e)
	{
		using Kind = Net::Session::Event::Kind;
		switch (e.Type)
		{
			case Kind::Welcomed:
				m_State = NetState::Joined;
				break;
			case Kind::Rejected:
			case Kind::Lost:
				if (m_Session.IsHost())
					break;
				m_LastError = DescribeEnd(e);
				DE_WARN_TAG("Net", "{}", m_LastError);
				Ended();
				break;
			default:
				break;
		}
	}

	void NetLayer::Ended()
	{
		m_State = NetState::Offline;
		m_LoopbackHost = nullptr;
		m_LanHost.reset();
		m_Port = 0;
		if (m_NetScene)
			m_NetScene->SessionEnded();
		ReleaseBackgroundUpdates();
	}

	void NetLayer::HoldBackgroundUpdates()
	{
		if (m_HoldsBackground || !Application::HasInstance())
			return;
		m_HoldsBackground = true;
		if (s_BackgroundHolds++ > 0)
			return;

		Application& app = Application::Get();
		s_SavedUpdateInBackground = app.IsUpdatingInBackground();
		if (!s_SavedUpdateInBackground)
		{
			app.SetUpdateInBackground(true);
			DE_INFO_TAG("Net", "Updating in the background while a session is open");
		}
	}

	void NetLayer::ReleaseBackgroundUpdates()
	{
		if (!m_HoldsBackground)
			return;
		m_HoldsBackground = false;
		if (--s_BackgroundHolds > 0 || !Application::HasInstance())
			return;
		Application& app = Application::Get();
		if (!s_SavedUpdateInBackground && app.IsUpdatingInBackground())
			app.SetUpdateInBackground(false);
	}

}
