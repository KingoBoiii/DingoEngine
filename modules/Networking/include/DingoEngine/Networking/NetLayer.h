#pragma once
#include <DingoEngine/Core/Layer.h>

#include <DingoNet/LanDiscovery.h>
#include <DingoNet/Messages.h>
#include <DingoNet/Session.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

/// The opt-in networking module on DingoNet: a NetLayer per peer (docs/networking.md).
namespace Dingo::Networking
{

	/// Where a NetLayer's session stands.
	enum class NetState : uint8_t
	{
		Offline,	///< No session: before Host or Join, after Close, or after a client lost its host.
		Hosting,	///< Hosting a session; seat 0 is ours.
		Joining,	///< Connecting to a host, not yet welcomed into a seat.
		Joined		///< Seated in a host's session.
	};

	/// The settings a NetLayer starts every session with. Changing them takes effect at the next
	/// Host or Join.
	struct NetParams
	{
		/// Seats in a hosted session, the host's included (1-32). A client takes the host's count.
		int MaxPlayers = 4;
		/// The name this peer shows to the others, cleaned by DingoNet's default name filter.
		std::string PlayerName = "Player";
		/// The game's wire version: a client with a different one is turned away.
		uint16_t Protocol = 0;
		/// A hash of the game's content (maps, data tables): a client with a different one is turned away.
		uint32_t ContentHash = 0;
		/// The game's build text, shown in the log when a client is turned away.
		std::string Build;
		/// Seconds without hearing from a peer before it is dropped; also the handshake's limit. At
		/// least 0.5.
		double Timeout = 5.0;
		/// Added delay in milliseconds on everything this peer sends. Any non-zero lag, jitter or loss
		/// sends through a DingoNet Conditioner.
		float LagMs = 0.0f;
		/// Extra random delay in milliseconds, 0 to JitterMs, on each packet sent.
		float JitterMs = 0.0f;
		/// Percentage (0-100) of unreliable packets this peer sends that are dropped.
		float LossPercent = 0.0f;
		/// The port LAN browsers query: Host answers on it, StartBrowse asks it. 0 turns Host's
		/// advertising off, and StartBrowse then asks the default port. A second host on one machine
		/// needs its own.
		uint16_t LanPort = Dingo::Net::LAN_DEFAULT_PORT;
		/// Where StartBrowse sends its query: the broadcast address asks the whole LAN, a test names
		/// "127.0.0.1".
		std::string LanQueryAddress = "255.255.255.255";
		/// Called in OnUpdate right before the session is pumped, while a session is open; a Steam game
		/// runs SteamAPI_RunCallbacks here so it shares the thread and order of the transport's Poll.
		std::function<void()> BeforePoll;
		/// The session's time source; null reads std::chrono::steady_clock. Tests drive it to
		/// simulate time.
		std::function<std::chrono::steady_clock::time_point()> Clock;
	};

	class NetScene;

	/// One peer of an online session, as a layer. Push it with Application::PushLayer before the
	/// game's own layer, so each frame it receives before the game updates:
	/// - OnUpdate pumps the session, calls the event handler for each session event, then dispatches
	///   that frame's game messages through the router;
	/// - OnLateUpdate, after every layer's OnUpdate, sends what was queued so far. Layers run
	///   OnLateUpdate in push order, so a send from a later layer's OnLateUpdate leaves next frame:
	///   send from OnUpdate.
	///
	/// While a session is open the application keeps updating in the background, so a minimised
	/// host keeps its clients; the setting from before the first session comes back when the last
	/// session in the process closes (a game that wants background updates for good sets them again
	/// after that). DingoNet's log goes to the engine log under the tag "Net" while any NetLayer is
	/// attached. Main thread only, like every layer.
	class NetLayer final : public Layer
	{
	public:
		/// The port Host and Join use when none is given.
		static constexpr uint16_t DEFAULT_PORT = 27960;

	public:
		/// Starts offline; params apply to every session this layer opens.
		explicit NetLayer(NetParams params = {});
		/// Closes any open session.
		~NetLayer() override;

		/// Not copyable.
		NetLayer(const NetLayer&) = delete;
		/// Not copyable.
		NetLayer& operator=(const NetLayer&) = delete;

		/// Routes DingoNet's log to the engine log and checks the linked DingoNet's version.
		void OnAttach() override;
		/// Closes any open session, then stops routing DingoNet's log if no other NetLayer is attached.
		void OnDetach() override;
		/// Receives: pumps the session, raises its events, dispatches its game messages, then applies
		/// the NetScene's spawns, despawns, ownership changes and proxy poses.
		void OnUpdate(float deltaTime) override;
		/// Sends what this frame queued, the NetScene's tracks included.
		void OnLateUpdate(float deltaTime) override;

		/// Hosts over UDP on every IPv4 address of this machine at port (0 lets the system choose;
		/// GetPort reports it), and answers LAN browsers on NetParams::LanPort. Closes any open session
		/// and stops browsing first. False, with the reason in GetLastError and the log, if the port
		/// can't be opened. A LAN port that can't be opened only warns: the session still runs, and
		/// GetLastError holds the reason.
		bool Host(uint16_t port = DEFAULT_PORT);
		/// Joins the host at address (an IPv4 address or host name) over UDP. Closes any open session
		/// and stops browsing first. The state is Joining until the host seats us. False, with the
		/// reason in GetLastError and the log, if the address can't be used.
		bool Join(const std::string& address, uint16_t port = DEFAULT_PORT);
		/// Hosts over a transport the game made, such as DingoNet's HostOnline for Steam. The layer's
		/// lag, jitter and loss still apply; there is no LAN advertising. False if transport is null.
		bool Host(std::unique_ptr<Dingo::Net::Transport> transport);
		/// Joins over a transport the game made, such as DingoNet's JoinOnline for Steam. False if
		/// transport is null.
		bool Join(std::unique_ptr<Dingo::Net::Transport> transport);
		/// Hosts an in-process session other NetLayers join with JoinLoopback. Closes any open session
		/// first. Always succeeds.
		bool HostLoopback();
		/// Joins host's in-process session. Closes any open session first. False if host is not hosting
		/// one, or is this layer.
		bool JoinLoopback(NetLayer& host);
		/// Says goodbye to every peer and goes Offline. Raises no event. Does nothing when offline.
		void Close();

		/// Where the session stands.
		NetState GetState() const { return m_State; }
		/// True while hosting.
		bool IsHost() const { return m_State == NetState::Hosting; }
		/// Our seat: 0 when hosting, the host's choice once joined, -1 otherwise.
		int GetLocalSeat() const { return m_Session.LocalSlot(); }
		/// Seats taken, ours included; 0 when not seated.
		int GetSeatedCount() const;
		/// Why the last Host, Join or StartBrowse failed or the last joined session ended; empty after
		/// a session opens.
		const std::string& GetLastError() const { return m_LastError; }
		/// The UDP port Host bound, or 0 when not hosting over UDP.
		uint16_t GetPort() const { return m_Port; }

		/// Bytes a hosted session shows LAN browsers beside its name and seats, such as a map name; at
		/// most Dingo::Net::LAN_MAX_GAME_DATA, cut beyond that. Kept across sessions.
		void SetLanGameData(std::vector<uint8_t> data);
		/// Starts listing the hosts that answer on NetParams::LanPort, asking once a second. Only
		/// hosts with this layer's Protocol and ContentHash can be joined (LanHostInfo says which
		/// match); make the NetScene first, since it changes the hash. False, with the reason in
		/// GetLastError, if the socket can't be opened.
		bool StartBrowse();
		/// Stops listing hosts and clears the list. Host and Join stop browsing too.
		void StopBrowse();
		/// True between StartBrowse and StopBrowse.
		bool IsBrowsing() const { return m_Browser != nullptr; }
		/// The hosts heard from, in the order first seen, refreshed in OnUpdate; a host silent for 3 s
		/// drops off. Join one with Join(info.Address, info.GamePort).
		const std::vector<Dingo::Net::LanHostInfo>& GetLanHosts() const;

		/// The DingoNet session, for game messages (Send, Broadcast) and seat details (NameOf,
		/// RttMs). Open and close sessions through this layer, not on the session itself.
		Dingo::Net::Session& GetSession() { return m_Session; }
		/// The DingoNet session, read only.
		const Dingo::Net::Session& GetSession() const { return m_Session; }
		/// The router that receives the game's messages. It lives as long as the layer, across
		/// sessions: register handlers once.
		Dingo::Net::MessageRouter& GetRouter() { return m_Router; }

		/// Called for each session event (a seat joined or left, we were welcomed, turned away or lost
		/// the host), inside OnUpdate and before that frame's game messages. GetState already
		/// reflects the event. The handler may Close or open a new session; the frame's remaining
		/// events and messages are then dropped.
		void SetEventHandler(std::function<void(const Dingo::Net::Session::Event&)> handler) { m_EventHandler = std::move(handler); }

		/// The NetScene made on this layer, or null.
		NetScene* GetNetScene() const { return m_NetScene; }

	private:
		friend class NetScene;

		bool Open(std::unique_ptr<Dingo::Net::Transport> transport, bool host);
		std::unique_ptr<Dingo::Net::Transport> Condition(std::unique_ptr<Dingo::Net::Transport> transport) const;
		void Advertise();
		void Fail(std::string error);
		void HandleEvent(const Dingo::Net::Session::Event& e);
		void Ended();
		void HoldBackgroundUpdates();
		void ReleaseBackgroundUpdates();

	private:
		NetParams m_Params;
		Dingo::Net::MessageRouter m_Router;
		Dingo::Net::Session m_Session;
		Dingo::Net::Transport* m_LoopbackHost = nullptr;
		std::unique_ptr<Dingo::Net::LanHost> m_LanHost;
		std::unique_ptr<Dingo::Net::LanBrowser> m_Browser;
		std::vector<uint8_t> m_LanGameData;
		uint16_t m_Port = 0;
		NetScene* m_NetScene = nullptr;
		std::function<void(const Dingo::Net::Session::Event&)> m_EventHandler;
		NetState m_State = NetState::Offline;
		std::string m_LastError;
		uint64_t m_SessionSerial = 0;
		bool m_Attached = false;
		bool m_HoldsBackground = false;
	};

}
