#pragma once
#include "Checks/Autoplay.h"
#include "Farm/Animals.h"
#include "Farm/FarmActions.h"
#include "Farm/GameState.h"
#include "Farm/SleepFlow.h"
#include "Life/VillagerSim.h"
#include "Net/CoopMessages.h"
#include "Placing/BuildController.h"
#include "Save/SaveGame.h"
#include "ValleyDirector.h"
#include "World/ValleyLayout.h"

#include <DingoEngine/Networking/NetLayer.h>
#include <DingoEngine/Networking/NetScene.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Dingo
{

	// A co-op peer's NetScene. It replicates no entities: it carries a late joiner's start save as the world settings and
	// keeps the host's world deltas behind that snapshot. Make it before Host or Join (its ids go into the session's
	// content hash) and keep it while the NetLayer lives; the CoopSession using it writes the settings.
	class CoopNet
	{
	public:
		explicit CoopNet(Networking::NetLayer& layer);
		CoopNet(const CoopNet&) = delete;
		CoopNet& operator=(const CoopNet&) = delete;

		Networking::NetScene& GetScene() { return *m_Scene; }

	private:
		friend class CoopSession;

		std::function<void(Net::ByteWriter&)> m_WriteSettings;
		size_t m_MaxSettingsBytes = 0;
		std::unique_ptr<Networking::NetScene> m_Scene;
	};

	struct CoopRefs
	{
		ValleyDirector& Director;
		GameState& State;
		SleepFlow& Sleep;
		VillagerSim& Villagers;
		// The local player's controller (or the bot's).
		BuildController& Build;
		Networking::NetLayer& Layer;
		CoopNet& Net;
		AnimalSim* Animals = nullptr;
		AutoplayFarmer* Bot = nullptr;
	};

	struct CoopParams
	{
		// Seats, the host's included, the host waits for before it starts the game. After the start the host takes late
		// joiners until the session's seats (NetParams::MaxPlayers) are full.
		int ExpectedPlayers = 2;
		// Time runs once every guest is ready, even if it was paused before the start (a lobby that held it).
		bool ResumeOnStart = false;
	};

	struct CoopCounters
	{
		uint64_t Compares = 0;
		uint64_t Mismatches = 0;
	};

	// Hearthvale's co-op over a NetLayer that already hosts or joins: construct it after Host or Join. The host runs
	// the whole sim and sends the world as deltas; a client mirrors it (ValleyDirector::SetMirror), sends its
	// actions and farm trades as commands and runs its villagers on the mirrored clock. Lobby guests get the start
	// save in StartChunks; a guest who joins after the start gets it as the NetScene's snapshot. Headless-safe: the
	// caller pumps the NetLayer and calls Update once per frame, after its director steps.
	class CoopSession
	{
	public:
		using GridDirtyFn = std::function<void(const TileRect&)>;
		using NotifyFn = std::function<void()>;
		using EventFn = std::function<void(const Net::Session::Event&)>;

		CoopSession(const CoopRefs& refs, CoopParams params = {});
		~CoopSession();
		CoopSession(const CoopSession&) = delete;
		CoopSession& operator=(const CoopSession&) = delete;

		void Update();

		bool IsHost() const { return m_IsHost; }
		bool IsStarted() const { return m_Started; }
		// Started, and on a client the host is still there.
		bool IsRunning() const { return m_Started && !m_HostLost; }
		bool IsHostLost() const { return m_HostLost; }
		// Host: start with the seats taken now, once at least one guest is seated.
		void RequestStart() { m_StartRequested = true; }
		// "Host left" or "Connection lost (timeout)" once the host is lost.
		const std::string& GetLeaveReason() const { return m_LeaveReason; }
		const CoopCounters& GetCounters() const { return m_Counters; }

		// Every other seat's farmer, at the last pose heard.
		const std::vector<FarmerPose>& GetFarmers() const { return m_Farmers; }
		bool LocalInBed() const { return m_LocalInBed; }
		int BedCount() const;
		void LeaveBed();
		// Without one the bot's feet are sent.
		void SetLocalPose(const glm::vec2& feet, float yaw);
		const std::string& GetLastSay() const { return m_LastSay; }
		uint32_t GetSaySerial() const { return m_SaySerial; }

		// The menus' shop, bin, board and dialogue go through this: the host's own state, or a client's commands.
		FarmActions& GetFarmActions();

		void SetGridDirtyHandler(GridDirtyFn fn) { m_OnGridDirty = std::move(fn); }
		void SetDayRolledHandler(NotifyFn fn) { m_OnDayRolled = std::move(fn); }
		void SetStartedHandler(NotifyFn fn) { m_OnStarted = std::move(fn); }
		// The NetLayer has one event handler and this session holds it; others' events are forwarded here.
		void SetEventHandler(EventFn fn) { m_UserEvents = std::move(fn); }

	private:
		struct GuestSeat
		{
			int Slot = -1;
			// The key of its pack in GameState::Guests; empty when another seat already holds that name.
			std::string Name;
			Inventory Pack;
			std::unique_ptr<BuildController> Build;
			glm::vec2 Feet{ 0.0f };
			float Yaw = 0.0f;
			bool HasPose = false;
			bool InBed = false;
			bool Ready = false;
			bool ForcePack = false;
			uint64_t SentPackHash = 0;
			uint32_t FarmCmdsApplied = 0;
			uint64_t ReadyDeadlineStep = 0;
		};

		// A client's trades: predicted on the mirror, then sent to the host, whose deltas settle them.
		class RemoteFarmActions final : public FarmActions
		{
		public:
			RemoteFarmActions(CoopSession& session);

			TradeResult BuyItem(ItemId item, int count) override;
			TradeResult BuyPlan(BuildId build) override;
			TradeResult SellItem(ItemId item, int count) override;
			TradeResult Ship(ItemId item, int count) override;
			TradeResult Retrieve(ItemId item, int count) override;
			TradeResult BoardGive(VillagerId villager, ItemId item) override;
			GiftOutcome Gift(VillagerId villager, ItemId item) override;
			int Talk(VillagerId villager) override;
			bool AcknowledgeFestival() override;

		private:
			bool Blocked() const { return m_Session.m_AwaitPack; }
			void Send(FarmOp op, ItemId item = ItemId::Count, BuildId build = BuildId::Count, VillagerId villager = VillagerId::Count, int count = 0);

		private:
			CoopSession& m_Session;
			LocalFarmActions m_Predict;
		};

		void RegisterHandlers();
		void OnEvent(const Net::Session::Event& event);

		void HostUpdate();
		void StartHost();
		GuestSeat& AddSeat(int slot);
		std::string WorldSettingsText() const;
		void WriteWorldSettings(Net::ByteWriter& writer);
		bool ShadowMatchesWorld() const;
		void OnSceneEvent(const Networking::NetSceneEvent& event);
		void StoreGuestPack(const GuestSeat& seat);
		GuestSeat* FindSeat(int slot);
		bool AllReady() const;
		bool AllInBed() const;
		void SnapshotShadow();
		std::vector<WorldDeltaMsg> BuildDeltas(bool dayRolled, bool sendClock);
		void SendDeltas(bool dayRolled, bool sendClock);
		void SendDigests();
		void SendPoses();
		void SendSay(int slot, const std::string& text);
		uint64_t PartHash(StatePart part) const;
		void OnActionCmd(int slot, const ActionCmdMsg& msg);
		void OnFarmCmd(int slot, const FarmCmdMsg& msg);
		void ApplyFarmCmd(const FarmCmdMsg& msg);

		void ClientUpdate();
		void OnStartChunk(const StartChunkMsg& msg);
		void ApplyStart(const std::string& text);
		void OnWorldDelta(const WorldDeltaMsg& msg);
		void OnPackDelta(const PackDeltaMsg& msg);
		void OnDigest(const DigestMsg& msg);
		void OnPoses(const PosesMsg& msg);
		void SendAction(const PlayerIntent& intent, const AimInput& aim);
		void AbandonStart(const char* reason);
		void StopMirror();

		glm::vec2 LocalFeet() const;
		float LocalYaw() const;

	private:
		CoopRefs m_Refs;
		CoopParams m_Params;
		bool m_IsHost = false;
		bool m_Started = false;
		bool m_HostLost = false;
		std::string m_LeaveReason;
		CoopCounters m_Counters;
		NotifyFn m_OnDayRolled;
		NotifyFn m_OnStarted;
		GridDirtyFn m_OnGridDirty;
		EventFn m_UserEvents;

		std::vector<FarmerPose> m_Farmers;
		bool m_LocalInBed = false;
		bool m_HasLocalPose = false;
		glm::vec2 m_LocalFeet{ 0.0f };
		float m_LocalYaw = 0.0f;
		std::string m_LastSay;
		uint32_t m_SaySerial = 0;
		uint64_t m_LastPoseStep = 0;

		LocalFarmActions m_LocalActions;
		RemoteFarmActions m_RemoteActions;

		// Host.
		std::map<int, std::unique_ptr<GuestSeat>> m_Seats;
		bool m_StartRequested = false;
		bool m_WaitingReady = false;
		bool m_DigestNow = false;
		bool m_PausedBeforeStart = false;
		uint32_t m_ForceParts = 0;
		bool m_LastSentPaused = false;
		int m_LastRollCount = 0;
		uint64_t m_NextDigestStep = 0;
		uint64_t m_LastClockStep = 0;
		std::vector<Tile> m_ShadowTiles;
		std::vector<Occupant> m_ShadowOccupants;
		uint32_t m_ShadowNextId = 1;
		std::array<uint64_t, static_cast<size_t>(StatePart::Count)> m_PartHashes{};

		// Client.
		std::vector<std::string> m_StartChunks;
		size_t m_StartChunksHeld = 0;
		uint32_t m_FarmCmdsSent = 0;
		// A late joiner starts with empty slots; it sends no commands until its own pack arrives.
		bool m_AwaitPack = false;
		int m_SyncedDay = 0;
		int m_SyncedTick = 0;
		Weather m_SyncedWeather = Weather::Clear;
	};

}
