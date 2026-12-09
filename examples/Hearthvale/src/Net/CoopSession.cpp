#include "Net/CoopSession.h"
#include "Placing/PlaceInteract.h"
#include "Placing/Targeting.h"
#include "Save/SaveGame.h"
#include "Sim/Fnv.h"

#include <DingoEngine/Assertion.h>
#include <DingoEngine/Core/SaveData.h>
#include <DingoEngine/Log.h>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <optional>

namespace Dingo
{

	namespace
	{
		constexpr uint64_t DIGEST_STEPS = 600;
		constexpr uint64_t CLOCK_STEPS = 30;
		constexpr uint64_t POSE_STEPS = 3;
		constexpr uint64_t READY_TIMEOUT_STEPS = 30 * 60;
		constexpr float AIM_SLACK_TILES = 1.5f;
		constexpr size_t SAY_LIMIT = 255;

		constexpr std::array<StatePart, 5> k_WorldParts = { StatePart::Wallet, StatePart::Bin, StatePart::Board, StatePart::Bonds, StatePart::Herd };

		bool SameTile(const Tile& a, const Tile& b)
		{
			return a.GroundState == b.GroundState && a.Occupant == b.Occupant && a.Built == b.Built && a.Crop.Def == b.Crop.Def
				&& a.Crop.Stage == b.Crop.Stage && a.Crop.DaysWatered == b.Crop.DaysWatered && a.Crop.PlantedDay == b.Crop.PlantedDay;
		}

		bool SameOccupant(const Occupant& a, const Occupant& b)
		{
			return a.Id == b.Id && a.Kind == b.Kind && a.DefId == b.DefId && a.X == b.X && a.Y == b.Y && a.W == b.W && a.H == b.H
				&& a.Rotation == b.Rotation && a.Variant == b.Variant;
		}

		uint64_t HashClock(int day, int tick, Weather weather)
		{
			Fnv1a time;
			time.I32(day);
			time.I32(tick);
			time.Byte(static_cast<uint8_t>(weather));
			return time.Value();
		}

		const char* DigestPartName(DigestPart part)
		{
			switch (part)
			{
				case DigestPart::Grid: return "grid";
				case DigestPart::Bin: return "bin";
				case DigestPart::Board: return "board";
				case DigestPart::Bonds: return "bonds";
				case DigestPart::Herd: return "herd";
				case DigestPart::Wallet: return "wallet";
				case DigestPart::Time: return "time";
				case DigestPart::Pack: return "pack";
				default: return "?";
			}
		}

		struct DirtyBounds
		{
			int MinX = INT32_MAX;
			int MinY = INT32_MAX;
			int MaxX = -1;
			int MaxY = -1;

			void Add(int x, int y, int w, int h)
			{
				MinX = (std::min)(MinX, x);
				MinY = (std::min)(MinY, y);
				MaxX = (std::max)(MaxX, x + w - 1);
				MaxY = (std::max)(MaxY, y + h - 1);
			}
			bool Any() const { return MaxX >= MinX && MaxY >= MinY; }
			TileRect Rect() const { return TileRect{ MinX, MinY, MaxX - MinX + 1, MaxY - MinY + 1 }; }
		};
	}

	CoopSession::RemoteFarmActions::RemoteFarmActions(CoopSession& session)
		: m_Session(session), m_Predict(session.m_Refs.Director, session.m_Refs.State)
	{
	}

	void CoopSession::RemoteFarmActions::Send(FarmOp op, ItemId item, BuildId build, VillagerId villager, int count)
	{
		if (!m_Session.IsRunning())
			return;
		FarmCmdMsg msg;
		msg.Op = op;
		msg.Item = item;
		msg.Build = build;
		msg.Villager = villager;
		msg.Count = count;
		if (m_Session.m_Refs.Layer.GetSession().Send(0, msg))
			++m_Session.m_FarmCmdsSent;
	}

	TradeResult CoopSession::RemoteFarmActions::BuyItem(ItemId item, int count)
	{
		if (Blocked())
			return TradeResult::NotEnough;
		Send(FarmOp::BuyItem, item, BuildId::Count, VillagerId::Count, count);
		return m_Predict.BuyItem(item, count);
	}

	TradeResult CoopSession::RemoteFarmActions::BuyPlan(BuildId build)
	{
		if (Blocked())
			return TradeResult::NotEnough;
		Send(FarmOp::BuyPlan, ItemId::Count, build);
		return m_Predict.BuyPlan(build);
	}

	TradeResult CoopSession::RemoteFarmActions::SellItem(ItemId item, int count)
	{
		if (Blocked())
			return TradeResult::NotEnough;
		Send(FarmOp::SellItem, item, BuildId::Count, VillagerId::Count, count);
		return m_Predict.SellItem(item, count);
	}

	TradeResult CoopSession::RemoteFarmActions::Ship(ItemId item, int count)
	{
		if (Blocked())
			return TradeResult::NotEnough;
		Send(FarmOp::Ship, item, BuildId::Count, VillagerId::Count, count);
		return m_Predict.Ship(item, count);
	}

	TradeResult CoopSession::RemoteFarmActions::Retrieve(ItemId item, int count)
	{
		if (Blocked())
			return TradeResult::NotEnough;
		Send(FarmOp::Retrieve, item, BuildId::Count, VillagerId::Count, count);
		return m_Predict.Retrieve(item, count);
	}

	TradeResult CoopSession::RemoteFarmActions::BoardGive(VillagerId villager, ItemId item)
	{
		if (Blocked())
			return TradeResult::NotEnough;
		Send(FarmOp::BoardGive, item, BuildId::Count, villager);
		return m_Predict.BoardGive(villager, item);
	}

	GiftOutcome CoopSession::RemoteFarmActions::Gift(VillagerId villager, ItemId item)
	{
		if (Blocked())
			return GiftOutcome::NotGiftable;
		Send(FarmOp::Gift, item, BuildId::Count, villager);
		return m_Predict.Gift(villager, item);
	}

	int CoopSession::RemoteFarmActions::Talk(VillagerId villager)
	{
		if (Blocked())
			return 0;
		Send(FarmOp::Talk, ItemId::Count, BuildId::Count, villager);
		return m_Predict.Talk(villager);
	}

	bool CoopSession::RemoteFarmActions::AcknowledgeFestival()
	{
		if (Blocked())
			return false;
		Send(FarmOp::FestivalAck);
		return m_Predict.AcknowledgeFestival();
	}

	CoopNet::CoopNet(Networking::NetLayer& layer)
	{
		Networking::NetSceneParams params;
		params.Replication.WriteWorldSettings = [this](Net::ByteWriter& writer)
		{
			if (m_WriteSettings)
				m_WriteSettings(writer);
		};
		// The NetScene puts the host's 8-byte tick ahead of the game's settings.
		m_MaxSettingsBytes = params.Replication.MaxWorldSettingsBytes - 8;
		m_Scene = std::make_unique<Networking::NetScene>(layer, std::move(params));
	}

	CoopSession::CoopSession(const CoopRefs& refs, CoopParams params)
		: m_Refs(refs), m_Params(params), m_IsHost(refs.Layer.IsHost()), m_LocalActions(refs.Director, refs.State), m_RemoteActions(*this)
	{
		const TileGrid& grid = m_Refs.Director.GetGrid();
		m_ShadowTiles.resize(static_cast<size_t>(grid.GetWidth()) * static_cast<size_t>(grid.GetHeight()));
		m_LastRollCount = m_Refs.Director.GetDayRollCount();
		RegisterHandlers();
		m_Refs.Layer.SetEventHandler([this](const Net::Session::Event& event)
		{
			OnEvent(event);
			if (m_UserEvents)
				m_UserEvents(event);
		});
		m_Refs.Net.m_WriteSettings = [this](Net::ByteWriter& writer) { WriteWorldSettings(writer); };
		m_Refs.Net.GetScene().SetEventHandler([this](const Networking::NetSceneEvent& event) { OnSceneEvent(event); });
		if (m_IsHost)
			m_Refs.Build.SetSleepHandler([this] { m_LocalInBed = true; });
	}

	CoopSession::~CoopSession()
	{
		Net::MessageRouter& router = m_Refs.Layer.GetRouter();
		for (const uint8_t id : { StartChunkMsg::Id, ReadyMsg::Id, ActionCmdMsg::Id, FarmCmdMsg::Id, BedCmdMsg::Id, PoseMsg::Id, PosesMsg::Id,
			WorldDeltaMsg::Id, DigestMsg::Id, PackDeltaMsg::Id, SayMsg::Id })
			router.Remove(id);
		m_Refs.Layer.SetEventHandler(nullptr);
		m_Refs.Net.m_WriteSettings = nullptr;
		m_Refs.Net.GetScene().SetEventHandler(nullptr);
		if (m_IsHost)
		{
			SleepFlow& sleep = m_Refs.Sleep;
			m_Refs.Build.SetSleepHandler([&sleep] { sleep.RequestSleep(); });
		}
		else
			StopMirror();
	}

	FarmActions& CoopSession::GetFarmActions()
	{
		if (m_IsHost || !IsRunning())
			return m_LocalActions;
		return m_RemoteActions;
	}

	void CoopSession::RegisterHandlers()
	{
		Net::MessageRouter& router = m_Refs.Layer.GetRouter();
		router.On<StartChunkMsg>([this](int, const StartChunkMsg& msg) { OnStartChunk(msg); });
		router.On<ReadyMsg>([this](int slot, const ReadyMsg&)
		{
			GuestSeat* seat = FindSeat(slot);
			if (!seat || seat->Ready)
				return;
			seat->Ready = true;
			// A late joiner's snapshot has empty slots: its pack goes now, and a digest right behind it.
			seat->ForcePack = true;
			m_DigestNow = true;
		});
		router.On<ActionCmdMsg>([this](int slot, const ActionCmdMsg& msg) { OnActionCmd(slot, msg); });
		router.On<FarmCmdMsg>([this](int slot, const FarmCmdMsg& msg) { OnFarmCmd(slot, msg); });
		router.On<BedCmdMsg>([this](int slot, const BedCmdMsg& msg)
		{
			if (GuestSeat* seat = FindSeat(slot))
				seat->InBed = msg.InBed;
		});
		router.On<PoseMsg>([this](int slot, const PoseMsg& msg)
		{
			if (GuestSeat* seat = FindSeat(slot))
			{
				seat->Feet = msg.Feet;
				seat->Yaw = msg.Yaw;
				seat->HasPose = true;
			}
		});
		router.On<PosesMsg>([this](int, const PosesMsg& msg) { OnPoses(msg); });
		router.On<WorldDeltaMsg>([this](int, const WorldDeltaMsg& msg) { OnWorldDelta(msg); });
		router.On<DigestMsg>([this](int, const DigestMsg& msg) { OnDigest(msg); });
		router.On<PackDeltaMsg>([this](int, const PackDeltaMsg& msg) { OnPackDelta(msg); });
		router.On<SayMsg>([this](int, const SayMsg& msg)
		{
			m_LastSay = msg.Text;
			++m_SaySerial;
		});
	}

	void CoopSession::OnEvent(const Net::Session::Event& event)
	{
		using Kind = Net::Session::Event::Kind;
		if (m_IsHost)
		{
			if (event.Type == Kind::Left)
			{
				if (const GuestSeat* seat = FindSeat(event.Slot))
				{
					StoreGuestPack(*seat);
					m_Seats.erase(event.Slot);
					DE_INFO_TAG("Net", "co-op: seat {} left", event.Slot);
				}
			}
			else if (event.Type == Kind::Joined && m_Started && !FindSeat(event.Slot))
			{
				const size_t bytes = WorldSettingsText().size();
				if (bytes > m_Refs.Net.m_MaxSettingsBytes)
				{
					DE_ERROR_TAG("Net", "co-op: the farm is {} bytes, over the {} a late joiner can be sent; seat {} kicked", bytes, m_Refs.Net.m_MaxSettingsBytes, event.Slot);
					m_Refs.Layer.GetSession().Kick(event.Slot);
					return;
				}
				// Later deltas are diffs from the shadow, so the joiner's snapshot must be taken while the shadow equals
				// the world. With seats, the clock delta's ordered send polls the Replicator, which takes it now; with
				// none, NetScene::Receive takes it later in this NetLayer update, before the valley steps.
				SendDeltas(false, true);
				GuestSeat& seat = AddSeat(event.Slot);
				seat.ReadyDeadlineStep = m_Refs.Director.GetStepCount() + READY_TIMEOUT_STEPS;
				DE_INFO_TAG("Net", "co-op: seat {} joined the started game", event.Slot);
			}
			return;
		}
		if (event.Type == Kind::Lost && !m_HostLost)
		{
			m_HostLost = true;
			m_LeaveReason = event.Leave == Net::LeaveReason::Bye ? "Host left" : "Connection lost (timeout)";
			DE_WARN_TAG("Net", "co-op: {}", m_LeaveReason);
			StopMirror();
		}
	}

	void CoopSession::OnSceneEvent(const Networking::NetSceneEvent& event)
	{
		using Kind = Networking::NetSceneEvent::Kind;
		if (event.Type == Kind::SyncFailed)
		{
			if (m_IsHost)
			{
				if (event.Owner <= Net::HOST_SLOT)
					return;
				DE_WARN_TAG("Net", "co-op: seat {} could not load the farm (sync failure {}); kicked", event.Owner, static_cast<int>(event.Failure));
				if (const GuestSeat* seat = FindSeat(event.Owner))
				{
					StoreGuestPack(*seat);
					m_Seats.erase(event.Owner);
				}
				m_Refs.Layer.GetSession().Kick(event.Owner);
			}
			else if (!m_HostLost)
			{
				DE_ERROR_TAG("Net", "co-op: the host's world did not arrive (sync failure {})", static_cast<int>(event.Failure));
				AbandonStart("World sync failed");
			}
			return;
		}
		if (m_IsHost || event.Type != Kind::Synced || event.Settings.empty() || m_Started || m_HostLost)
			return;
		m_AwaitPack = true;
		ApplyStart(std::string(reinterpret_cast<const char*>(event.Settings.data()), event.Settings.size()));
	}

	void CoopSession::Update()
	{
		if (m_IsHost)
			HostUpdate();
		else
			ClientUpdate();
	}

	int CoopSession::BedCount() const
	{
		if (!m_IsHost)
		{
			int count = m_LocalInBed ? 1 : 0;
			for (const FarmerPose& farmer : m_Farmers)
				count += farmer.InBed ? 1 : 0;
			return count;
		}
		int count = m_LocalInBed ? 1 : 0;
		for (const auto& [slot, seat] : m_Seats)
			count += seat->InBed ? 1 : 0;
		return count;
	}

	void CoopSession::LeaveBed()
	{
		m_LocalInBed = false;
		if (!m_IsHost && IsRunning())
			m_Refs.Layer.GetSession().Send(0, BedCmdMsg{ false });
	}

	void CoopSession::SetLocalPose(const glm::vec2& feet, float yaw)
	{
		m_HasLocalPose = true;
		m_LocalFeet = feet;
		m_LocalYaw = yaw;
	}

	glm::vec2 CoopSession::LocalFeet() const
	{
		if (m_HasLocalPose || !m_Refs.Bot)
			return m_LocalFeet;
		return m_Refs.Bot->GetFeet();
	}

	float CoopSession::LocalYaw() const
	{
		if (m_HasLocalPose || !m_Refs.Bot)
			return m_LocalYaw;
		return m_Refs.Bot->GetYaw();
	}

	CoopSession::GuestSeat* CoopSession::FindSeat(int slot)
	{
		if (!m_IsHost)
			return nullptr;
		const auto it = m_Seats.find(slot);
		return it != m_Seats.end() ? it->second.get() : nullptr;
	}

	bool CoopSession::AllReady() const
	{
		return std::all_of(m_Seats.begin(), m_Seats.end(), [](const auto& entry) { return entry.second->Ready; });
	}

	bool CoopSession::AllInBed() const
	{
		return m_LocalInBed && std::all_of(m_Seats.begin(), m_Seats.end(), [](const auto& entry) { return entry.second->InBed; });
	}

	uint64_t CoopSession::PartHash(StatePart part) const
	{
		const GameState& state = m_Refs.State;
		switch (part)
		{
			case StatePart::Wallet: return state.Pack.HashWallet();
			case StatePart::Bin: return state.Bin.Hash();
			case StatePart::Board: return state.Board.Hash();
			case StatePart::Bonds: return state.Bonds.Hash();
			case StatePart::Herd: return state.Animals.Hash();
			default: return 0;
		}
	}

	namespace
	{
		constexpr uint32_t ALL_PARTS = ~0u;

		uint32_t PartBit(StatePart part) { return 1u << static_cast<unsigned>(part); }

		uint32_t FarmOpParts(FarmOp op)
		{
			switch (op)
			{
				case FarmOp::BuyItem:
				case FarmOp::BuyPlan:
				case FarmOp::SellItem: return PartBit(StatePart::Wallet);
				case FarmOp::Ship:
				case FarmOp::Retrieve: return PartBit(StatePart::Bin);
				case FarmOp::BoardGive:
				case FarmOp::FestivalAck: return PartBit(StatePart::Board);
				case FarmOp::Gift:
				case FarmOp::Talk: return PartBit(StatePart::Bonds);
				default: return ALL_PARTS;
			}
		}

		class PackSwap
		{
		public:
			PackSwap(Inventory& host, Inventory& seat) : m_Host(host), m_Seat(seat) { m_Host.SwapContents(m_Seat); }
			~PackSwap() { m_Host.SwapContents(m_Seat); }
			PackSwap(const PackSwap&) = delete;
			PackSwap& operator=(const PackSwap&) = delete;

		private:
			Inventory& m_Host;
			Inventory& m_Seat;
		};
	}

	// Host --------------------------------------------------------------------------------------------------------

	void CoopSession::HostUpdate()
	{
		ValleyDirector& director = m_Refs.Director;

		const bool dayRolled = director.GetDayRollCount() != m_LastRollCount;
		if (dayRolled)
		{
			m_LastRollCount = director.GetDayRollCount();
			m_LocalInBed = false;
			for (auto& [slot, seat] : m_Seats)
				seat->InBed = false;
		}
		else if (AllInBed() && !m_Refs.Sleep.BlocksInput())
			m_Refs.Sleep.RequestSleep();

		if (!m_Started)
		{
			const int seated = m_Refs.Layer.GetSeatedCount();
			if (seated < 2)
				m_StartRequested = false;
			if (seated < m_Params.ExpectedPlayers && !(m_StartRequested && seated >= 2))
				return;
			StartHost();
			return;
		}

		const uint64_t now = director.GetStepCount();
		for (auto it = m_Seats.begin(); it != m_Seats.end();)
		{
			if (it->second->Ready || now < it->second->ReadyDeadlineStep)
			{
				++it;
				continue;
			}
			DE_WARN_TAG("Net", "co-op: seat {} never became ready; kicked", it->first);
			StoreGuestPack(*it->second);
			m_Refs.Layer.GetSession().Kick(it->first);
			it = m_Seats.erase(it);
		}
		if (m_WaitingReady && AllReady())
		{
			m_WaitingReady = false;
			director.SetTimePaused(m_Params.ResumeOnStart ? false : m_PausedBeforeStart);
			DE_INFO_TAG("Net", "co-op: every seat is ready");
		}

		const uint64_t step = director.GetStepCount();
		const bool digestDue = dayRolled || m_DigestNow || step >= m_NextDigestStep;
		const bool pausedChanged = director.IsTimePaused() != m_LastSentPaused;
		const bool sendClock = digestDue || pausedChanged || step - m_LastClockStep >= CLOCK_STEPS;
		SendDeltas(dayRolled, sendClock);

		Networking::NetScene& scene = m_Refs.Net.GetScene();
		for (auto& [slot, seat] : m_Seats)
		{
			if (!seat->Ready)
				continue;
			const uint64_t hash = seat->Pack.HashSlots();
			if (hash == seat->SentPackHash && !seat->ForcePack)
				continue;
			PackDeltaMsg msg;
			msg.Json = EncodeStatePart(StatePart::Slots, m_Refs.State, seat->Pack).ToJson(false);
			if (hash != seat->SentPackHash)
				StoreGuestPack(*seat);
			if (scene.SendOrdered(slot, msg))
			{
				seat->SentPackHash = hash;
				seat->ForcePack = false;
			}
		}

		if (digestDue)
		{
			SendDigests();
			m_DigestNow = false;
			m_NextDigestStep = step + DIGEST_STEPS;
		}

		if (step - m_LastPoseStep >= POSE_STEPS)
		{
			m_LastPoseStep = step;
			SendPoses();
		}
	}

	void CoopSession::StartHost()
	{
		m_Started = true;
		Net::Session& session = m_Refs.Layer.GetSession();
		const uint64_t step = m_Refs.Director.GetStepCount();
		SaveData save = WriteSave(m_Refs.Director, m_Refs.State, SaveMeta{});
		save["guests"] = SaveData::MakeObject();
		for (int slot = 1; slot < session.MaxSlots(); ++slot)
		{
			if (!session.SlotTaken(slot))
				continue;
			GuestSeat& seat = AddSeat(slot);
			seat.ReadyDeadlineStep = step + READY_TIMEOUT_STEPS;

			SaveData doc = SaveData::MakeObject();
			doc["save"] = save;
			doc["pack"] = EncodeStatePart(StatePart::Slots, m_Refs.State, seat.Pack);
			const std::string text = doc.ToJson(false);
			const size_t count = (text.size() + COOP_CHUNK_BYTES - 1) / COOP_CHUNK_BYTES;
			bool sent = count <= COOP_MAX_START_CHUNKS;
			for (size_t i = 0; i < count && sent; ++i)
			{
				StartChunkMsg chunk;
				chunk.Index = static_cast<uint16_t>(i);
				chunk.Count = static_cast<uint16_t>(count);
				chunk.Blob = text.substr(i * COOP_CHUNK_BYTES, COOP_CHUNK_BYTES);
				sent = session.Send(slot, chunk);
			}
			if (!sent)
			{
				DE_WARN_TAG("Net", "co-op: the start could not be sent to seat {}; kicked", slot);
				session.Kick(slot);
				m_Seats.erase(slot);
			}
		}

		SnapshotShadow();
		m_NextDigestStep = step + DIGEST_STEPS;
		m_LastClockStep = step;
		m_LastPoseStep = step;
		if (!m_Seats.empty())
		{
			m_WaitingReady = true;
			m_PausedBeforeStart = m_Refs.Director.IsTimePaused();
			m_Refs.Director.SetTimePaused(true);
		}
		else if (m_Params.ResumeOnStart)
			m_Refs.Director.SetTimePaused(false);
		DE_INFO_TAG("Net", "co-op: started with {} guest(s)", m_Seats.size());
		if (m_OnStarted)
			m_OnStarted();
	}

	CoopSession::GuestSeat& CoopSession::AddSeat(int slot)
	{
		auto seat = std::make_unique<GuestSeat>();
		seat->Slot = slot;
		seat->Name = m_Refs.Layer.GetSession().NameOf(slot);
		const bool nameTaken = std::any_of(m_Seats.begin(), m_Seats.end(), [&](const auto& entry) { return entry.second->Name == seat->Name; });
		const auto saved = m_Refs.State.Guests.find(seat->Name);
		const bool full = saved == m_Refs.State.Guests.end() && m_Refs.State.Guests.size() >= SAVE_GUEST_LIMIT;
		if (nameTaken || seat->Name.empty() || full)
		{
			DE_WARN_TAG("Net", "co-op: seat {} ('{}') plays unsaved: {}", slot, seat->Name, full ? "the save holds no more guests" : "another seat has that name");
			seat->Name.clear();
			seat->Pack.GiveStarterLoadout();
		}
		else if (saved != m_Refs.State.Guests.end())
			seat->Pack = saved->second;
		else
			seat->Pack.GiveStarterLoadout();
		StoreGuestPack(*seat);
		GuestSeat* raw = seat.get();
		seat->Build = std::make_unique<BuildController>(m_Refs.Director.GetGrid(), m_Refs.State.Pack, [this](const TileRect& rect)
		{
			m_Refs.Villagers.InvalidatePlans();
			if (m_OnGridDirty)
				m_OnGridDirty(rect);
		});
		seat->Build->SetCalendar(&m_Refs.Director.GetCalendar());
		seat->Build->SetSleepHandler([raw] { raw->InBed = true; });
		seat->Build->SetInteractHandler([](Landmark) { return true; });
		seat->Build->SetTileInteractHandler([this, raw](int x, int y)
		{
			const PlaceInteraction interaction = InteractWithPlace(m_Refs.Director.GetGrid(), m_Refs.State, x, y);
			if (interaction.Handled)
				SendSay(raw->Slot, interaction.Message);
			return interaction.Handled;
		});
		seat->SentPackHash = seat->Pack.HashSlots();
		return *m_Seats.insert_or_assign(slot, std::move(seat)).first->second;
	}

	std::string CoopSession::WorldSettingsText() const
	{
		SaveData save = WriteSave(m_Refs.Director, m_Refs.State, SaveMeta{});
		save["guests"] = SaveData::MakeObject();
		// The slots are the host's own; the joiner's pack goes once it is ready.
		save["pack"]["slots"] = SaveData::MakeArray();
		save["pack"]["selected"] = 0;
		SaveData doc = SaveData::MakeObject();
		doc["save"] = save;
		return doc.ToJson(false);
	}

	void CoopSession::WriteWorldSettings(Net::ByteWriter& writer)
	{
		// Only a started host has a world to hand over; a lobby guest gets its start in StartChunks.
		if (!m_IsHost || !m_Started)
			return;
		const std::string text = WorldSettingsText();
		if (text.size() > m_Refs.Net.m_MaxSettingsBytes)
			return;
		DE_ASSERT(ShadowMatchesWorld(), "co-op: a late joiner's snapshot is not what the deltas build on");
		for (const char c : text)
			writer.U8(static_cast<uint8_t>(c));
	}

	void CoopSession::SendDeltas(bool dayRolled, bool sendClock)
	{
		const std::vector<WorldDeltaMsg> deltas = BuildDeltas(dayRolled, sendClock);
		if (deltas.empty())
			return;
		m_LastClockStep = m_Refs.Director.GetStepCount();
		m_LastSentPaused = m_Refs.Director.IsTimePaused();
		// Per seat rather than BroadcastOrdered: a joiner whose Joined event is not handled yet must not get them.
		Networking::NetScene& scene = m_Refs.Net.GetScene();
		for (auto& [slot, seat] : m_Seats)
			for (const WorldDeltaMsg& delta : deltas)
			{
				if (!scene.SendOrdered(slot, delta))
				{
					m_ForceParts = ALL_PARTS;
					seat->ForcePack = true;
				}
			}
	}

	void CoopSession::StoreGuestPack(const GuestSeat& seat)
	{
		if (!seat.Name.empty())
			m_Refs.State.Guests[seat.Name] = seat.Pack;
	}

	void CoopSession::SnapshotShadow()
	{
		const TileGrid& grid = m_Refs.Director.GetGrid();
		for (int y = 0; y < grid.GetHeight(); ++y)
			for (int x = 0; x < grid.GetWidth(); ++x)
				m_ShadowTiles[static_cast<size_t>(y) * static_cast<size_t>(grid.GetWidth()) + static_cast<size_t>(x)] = grid.At(x, y);
		m_ShadowOccupants = grid.GetOccupants();
		m_ShadowNextId = grid.GetNextOccupantId();
		for (const StatePart part : k_WorldParts)
			m_PartHashes[static_cast<size_t>(part)] = PartHash(part);
		m_ForceParts = 0;
		m_LastSentPaused = m_Refs.Director.IsTimePaused();
	}

	bool CoopSession::ShadowMatchesWorld() const
	{
		const TileGrid& grid = m_Refs.Director.GetGrid();
		const std::vector<Occupant>& occupants = grid.GetOccupants();
		if (grid.GetNextOccupantId() != m_ShadowNextId || occupants.size() != m_ShadowOccupants.size())
			return false;
		for (size_t i = 0; i < occupants.size(); ++i)
		{
			if (occupants[i].Id != m_ShadowOccupants[i].Id)
				return false;
		}
		const int width = grid.GetWidth();
		for (int y = 0; y < grid.GetHeight(); ++y)
			for (int x = 0; x < width; ++x)
			{
				if (!SameTile(m_ShadowTiles[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)], grid.At(x, y)))
					return false;
			}
		return std::all_of(std::begin(k_WorldParts), std::end(k_WorldParts), [this](StatePart part) { return PartHash(part) == m_PartHashes[static_cast<size_t>(part)]; });
	}

	std::vector<WorldDeltaMsg> CoopSession::BuildDeltas(bool dayRolled, bool sendClock)
	{
		const TileGrid& grid = m_Refs.Director.GetGrid();
		const Calendar& calendar = m_Refs.Director.GetCalendar();

		std::vector<uint32_t> removed;
		std::vector<Occupant> added;
		const std::vector<Occupant>& now = grid.GetOccupants();
		size_t i = 0;
		size_t j = 0;
		while (i < m_ShadowOccupants.size() || j < now.size())
		{
			if (j == now.size() || (i < m_ShadowOccupants.size() && m_ShadowOccupants[i].Id < now[j].Id))
				removed.push_back(m_ShadowOccupants[i++].Id);
			else if (i == m_ShadowOccupants.size() || now[j].Id < m_ShadowOccupants[i].Id)
				added.push_back(now[j++]);
			else
			{
				if (!SameOccupant(m_ShadowOccupants[i], now[j]))
					DE_WARN_TAG("Net", "co-op: occupant {} changed in place; clients keep the old one", now[j].Id);
				++i;
				++j;
			}
		}

		std::vector<TileWrite> tiles;
		const int width = grid.GetWidth();
		for (int y = 0; y < grid.GetHeight(); ++y)
			for (int x = 0; x < width; ++x)
			{
				Tile& shadow = m_ShadowTiles[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
				const Tile& tile = grid.At(x, y);
				if (SameTile(shadow, tile))
					continue;
				tiles.push_back(TileWrite{ static_cast<uint16_t>(x), static_cast<uint16_t>(y), tile });
				shadow = tile;
			}

		std::vector<std::pair<uint8_t, std::string>> parts;
		for (const StatePart part : k_WorldParts)
		{
			const uint64_t hash = PartHash(part);
			uint64_t& sent = m_PartHashes[static_cast<size_t>(part)];
			if (hash == sent && (m_ForceParts & (1u << static_cast<unsigned>(part))) == 0)
				continue;
			sent = hash;
			parts.emplace_back(static_cast<uint8_t>(part), EncodeStatePart(part, m_Refs.State, m_Refs.State.Pack).ToJson(false));
		}
		m_ForceParts = 0;

		const bool nextIdChanged = grid.GetNextOccupantId() != m_ShadowNextId;
		m_ShadowOccupants = now;
		m_ShadowNextId = grid.GetNextOccupantId();

		const bool changed = !removed.empty() || !added.empty() || !tiles.empty() || !parts.empty() || nextIdChanged;
		if (!changed && !sendClock && !dayRolled)
			return {};

		std::vector<WorldDeltaMsg> out;
		size_t bytes = 0;
		const auto begin = [&]()
		{
			WorldDeltaMsg& msg = out.emplace_back();
			msg.Day = calendar.GetAbsoluteDay();
			msg.Tick = calendar.GetTickOfDay();
			msg.Today = calendar.GetWeather();
			msg.HostStep = m_Refs.Director.GetStepCount();
			msg.Flags = static_cast<uint8_t>(m_Refs.Director.IsTimePaused() ? WorldDeltaMsg::TIME_PAUSED : 0);
			msg.NextOccupantId = grid.GetNextOccupantId();
			bytes = WorldDeltaMsg::HEADER_BYTES;
		};
		const auto room = [&](size_t size) -> WorldDeltaMsg&
		{
			if (bytes + size > COOP_CHUNK_BYTES && bytes > WorldDeltaMsg::HEADER_BYTES)
				begin();
			bytes += size;
			return out.back();
		};

		begin();
		for (const uint32_t id : removed)
			room(WorldDeltaMsg::REMOVED_BYTES).Removed.push_back(id);
		for (const Occupant& occupant : added)
			room(WorldDeltaMsg::ADDED_BYTES).Added.push_back(occupant);
		for (const TileWrite& tile : tiles)
			room(WorldDeltaMsg::TILE_BYTES).Tiles.push_back(tile);
		for (auto& part : parts)
			room(WorldDeltaMsg::PART_BYTES + part.second.size()).Parts.push_back(std::move(part));
		if (dayRolled)
			out.back().Flags |= WorldDeltaMsg::DAY_ROLLED;
		return out;
	}

	void CoopSession::SendDigests()
	{
		const ValleyDirector& director = m_Refs.Director;
		const GameState& state = m_Refs.State;
		const Calendar& calendar = director.GetCalendar();

		DigestMsg msg;
		msg.HostStep = director.GetStepCount();
		msg.Hashes[static_cast<size_t>(DigestPart::Grid)] = director.GetGrid().Hash();
		msg.Hashes[static_cast<size_t>(DigestPart::Bin)] = state.Bin.Hash();
		msg.Hashes[static_cast<size_t>(DigestPart::Board)] = state.Board.Hash();
		msg.Hashes[static_cast<size_t>(DigestPart::Bonds)] = state.Bonds.Hash();
		msg.Hashes[static_cast<size_t>(DigestPart::Herd)] = state.Animals.Hash();
		msg.Hashes[static_cast<size_t>(DigestPart::Wallet)] = state.Pack.HashWallet();
		msg.Hashes[static_cast<size_t>(DigestPart::Time)] = HashClock(calendar.GetAbsoluteDay(), calendar.GetTickOfDay(), calendar.GetWeather());
		for (const auto& [slot, seat] : m_Seats)
		{
			if (!seat->Ready)
				continue;
			msg.FarmCmdsApplied = seat->FarmCmdsApplied;
			msg.Hashes[static_cast<size_t>(DigestPart::Pack)] = seat->Pack.HashSlots();
			m_Refs.Net.GetScene().SendOrdered(slot, msg);
		}
	}

	void CoopSession::SendPoses()
	{
		m_Farmers.clear();
		PosesMsg msg;
		msg.Farmers.push_back(FarmerPose{ 0, LocalFeet(), LocalYaw(), m_LocalInBed });
		for (const auto& [slot, seat] : m_Seats)
		{
			if (!seat->HasPose)
				continue;
			const FarmerPose pose{ slot, seat->Feet, seat->Yaw, seat->InBed };
			msg.Farmers.push_back(pose);
			m_Farmers.push_back(pose);
		}
		m_Refs.Layer.GetSession().Broadcast(msg);
	}

	void CoopSession::SendSay(int slot, const std::string& text)
	{
		SayMsg msg;
		msg.Text = text.substr(0, SAY_LIMIT);
		m_Refs.Layer.GetSession().Send(slot, msg);
	}

	void CoopSession::OnActionCmd(int slot, const ActionCmdMsg& msg)
	{
		GuestSeat* seat = FindSeat(slot);
		if (!seat || !m_Started)
			return;

		const Aim aim = Targeting::Resolve(msg.Aim, TARGET_MOUSE_REACH_TILES);
		const TileCoord feet = Targeting::TileOf(seat->HasPose ? seat->Feet : msg.Aim.Feet);
		const int distance = (std::max)(std::abs(aim.Target.X - feet.X), std::abs(aim.Target.Y - feet.Y));
		if (static_cast<float>(distance) > static_cast<float>(TARGET_MOUSE_REACH_TILES) + AIM_SLACK_TILES)
		{
			DE_WARN_TAG("Net", "co-op: seat {} aimed {} tiles from its farmer; refused", slot, distance);
			return;
		}

		BuildController& build = *seat->Build;
		seat->Pack.SelectSlot(msg.Selected);
		build.SetMode(msg.Mode);
		build.SelectBuildable(msg.Buildable);
		build.SetRotation(msg.Rotation);
		if (msg.Seed != CropId::Count)
			build.SelectSeed(msg.Seed);
		build.SetHoldToPlace(msg.HoldToPlace);

		PlayerIntent intent;
		intent.Use = (msg.Pulses & ActionCmdMsg::USE) != 0;
		intent.Interact = (msg.Pulses & ActionCmdMsg::INTERACT) != 0;
		intent.UseHeld = (msg.Pulses & ActionCmdMsg::USE_HELD) != 0;

		const uint32_t serial = build.GetMessageSerial();
		{
			const PackSwap swap(m_Refs.State.Pack, seat->Pack);
			build.Step(intent, msg.Aim);
		}
		StoreGuestPack(*seat);
		if (build.GetMessageSerial() != serial)
			SendSay(slot, build.GetMessage());
	}

	void CoopSession::OnFarmCmd(int slot, const FarmCmdMsg& msg)
	{
		GuestSeat* seat = FindSeat(slot);
		if (!seat || !m_Started)
			return;
		{
			const PackSwap swap(m_Refs.State.Pack, seat->Pack);
			ApplyFarmCmd(msg);
		}
		StoreGuestPack(*seat);
		++seat->FarmCmdsApplied;
		// The client predicted the trade; resend what it touched even when the host's result changed nothing.
		m_ForceParts |= FarmOpParts(msg.Op);
		seat->ForcePack = true;
	}

	void CoopSession::ApplyFarmCmd(const FarmCmdMsg& msg)
	{
		const bool item = msg.Item != ItemId::Count;
		const bool villager = msg.Villager != VillagerId::Count;
		switch (msg.Op)
		{
			case FarmOp::BuyItem: if (item) (void)m_LocalActions.BuyItem(msg.Item, msg.Count); break;
			case FarmOp::BuyPlan: if (msg.Build != BuildId::Count) (void)m_LocalActions.BuyPlan(msg.Build); break;
			case FarmOp::SellItem: if (item) (void)m_LocalActions.SellItem(msg.Item, msg.Count); break;
			case FarmOp::Ship: if (item) (void)m_LocalActions.Ship(msg.Item, msg.Count); break;
			case FarmOp::Retrieve: if (item) (void)m_LocalActions.Retrieve(msg.Item, msg.Count); break;
			case FarmOp::BoardGive: if (item && villager) (void)m_LocalActions.BoardGive(msg.Villager, msg.Item); break;
			case FarmOp::Gift: if (item && villager) (void)m_LocalActions.Gift(msg.Villager, msg.Item); break;
			case FarmOp::Talk: if (villager) (void)m_LocalActions.Talk(msg.Villager); break;
			case FarmOp::FestivalAck: (void)m_LocalActions.AcknowledgeFestival(); break;
			default: break;
		}
	}

	// Client ------------------------------------------------------------------------------------------------------

	void CoopSession::ClientUpdate()
	{
		if (!IsRunning())
			return;
		const uint64_t step = m_Refs.Director.GetStepCount();
		if (step - m_LastPoseStep < POSE_STEPS)
			return;
		m_LastPoseStep = step;
		PoseMsg msg;
		msg.Feet = LocalFeet();
		msg.Yaw = LocalYaw();
		m_Refs.Layer.GetSession().Send(0, msg);
	}

	void CoopSession::OnStartChunk(const StartChunkMsg& msg)
	{
		if (m_IsHost || m_Started || m_HostLost)
			return;
		if (m_StartChunks.size() != msg.Count)
		{
			m_StartChunks.assign(msg.Count, std::string());
			m_StartChunksHeld = 0;
		}
		std::string& slot = m_StartChunks[msg.Index];
		if (slot.empty() && !msg.Blob.empty())
			++m_StartChunksHeld;
		slot = msg.Blob;
		if (m_StartChunksHeld < m_StartChunks.size())
			return;

		std::string text;
		for (const std::string& chunk : m_StartChunks)
			text += chunk;
		m_StartChunks.clear();
		m_StartChunksHeld = 0;
		ApplyStart(text);
	}

	void CoopSession::ApplyStart(const std::string& text)
	{
		std::string error;
		const std::optional<SaveData> doc = SaveData::FromJson(text, &error);
		LoadedGame game;
		if (!doc || !ReadSave((*doc)["save"], game, error))
		{
			DE_ERROR_TAG("Net", "co-op: the host's game did not load: {}", error);
			AbandonStart("The host's game did not load");
			return;
		}

		ApplyLoadedGame(std::move(game), m_Refs.Director, m_Refs.State);
		// Only a lobby start carries the guest's pack; a late joiner's comes after Ready.
		const SaveData* pack = doc->Find("pack");
		if (pack && !DecodeStatePart(StatePart::Slots, *pack, m_Refs.State, m_Refs.State.Pack, error))
		{
			DE_ERROR_TAG("Net", "co-op: the starting pack did not load: {}", error);
			AbandonStart("The host's game did not load");
			return;
		}
		m_Refs.State.Pack.SelectSlot(0);

		ValleyDirector& director = m_Refs.Director;
		director.SetMirror(true);
		const Calendar& calendar = director.GetCalendar();
		m_SyncedDay = calendar.GetAbsoluteDay();
		m_SyncedTick = calendar.GetTickOfDay();
		m_SyncedWeather = calendar.GetWeather();
		m_LastPoseStep = director.GetStepCount();

		m_Refs.Villagers.InvalidatePlans();
		if (m_Refs.Animals)
			m_Refs.Animals->Reset(director.GetSeed());
		m_Refs.Build.SetActionSink([this](const PlayerIntent& intent, const AimInput& aim) { SendAction(intent, aim); });
		if (m_Refs.Bot)
		{
			m_Refs.Bot->SetFarmActions(&m_RemoteActions);
			m_Refs.Bot->Reset();
		}

		m_Started = true;
		m_Refs.Layer.GetSession().Send(0, ReadyMsg{});
		DE_INFO_TAG("Net", "co-op: joined the host's game, day {}", m_SyncedDay);
		if (m_OnGridDirty)
			m_OnGridDirty(TileRect{ 0, 0, director.GetGrid().GetWidth(), director.GetGrid().GetHeight() });
		if (m_OnStarted)
			m_OnStarted();
	}

	void CoopSession::AbandonStart(const char* reason)
	{
		m_HostLost = true;
		m_LeaveReason = reason;
		m_Refs.Layer.Close();
	}

	void CoopSession::SendAction(const PlayerIntent& intent, const AimInput& aim)
	{
		if (!IsRunning() || m_AwaitPack)
			return;
		const BuildController& build = m_Refs.Build;
		ActionCmdMsg msg;
		msg.Aim = aim;
		msg.Pulses = static_cast<uint8_t>((intent.Use ? ActionCmdMsg::USE : 0) | (intent.Interact ? ActionCmdMsg::INTERACT : 0)
			| (intent.UseHeld ? ActionCmdMsg::USE_HELD : 0));
		msg.Mode = build.GetMode();
		msg.Buildable = build.GetBuildable();
		msg.Rotation = static_cast<uint8_t>(build.GetRotation());
		msg.Seed = build.GetSeed();
		msg.Selected = static_cast<uint8_t>(m_Refs.State.Pack.GetSelectedSlot());
		msg.HoldToPlace = build.GetHoldToPlace();
		m_Refs.Layer.GetSession().Send(0, msg);
	}

	void CoopSession::OnWorldDelta(const WorldDeltaMsg& msg)
	{
		if (m_IsHost || !IsRunning())
			return;

		TileGrid& grid = m_Refs.Director.GetGrid();
		DirtyBounds dirty;
		for (const uint32_t id : msg.Removed)
		{
			if (const Occupant* occupant = grid.FindOccupant(id))
				dirty.Add(occupant->X, occupant->Y, occupant->W, occupant->H);
			if (!grid.RemoveOccupant(id))
				DE_WARN_TAG("Net", "co-op: delta removes occupant {}, which is not here", id);
		}
		for (const Occupant& occupant : msg.Added)
		{
			if (grid.RestoreOccupant(occupant))
				dirty.Add(occupant.X, occupant.Y, occupant.W, occupant.H);
			else
				DE_WARN_TAG("Net", "co-op: delta adds occupant {}, which does not fit", occupant.Id);
		}
		if (msg.NextOccupantId != grid.GetNextOccupantId() && !grid.SetNextOccupantId(msg.NextOccupantId))
			DE_WARN_TAG("Net", "co-op: delta's next occupant id {} is below this grid's", msg.NextOccupantId);
		for (const TileWrite& write : msg.Tiles)
		{
			if (!grid.InBounds(write.X, write.Y))
				continue;
			grid.At(write.X, write.Y) = write.Value;
			dirty.Add(write.X, write.Y, 1, 1);
		}
		if (dirty.Any())
		{
			m_Refs.Villagers.InvalidatePlans();
			if (m_OnGridDirty)
				m_OnGridDirty(dirty.Rect());
		}

		for (const auto& [part, json] : msg.Parts)
		{
			std::string error;
			const std::optional<SaveData> data = SaveData::FromJson(json, &error);
			if (part >= static_cast<uint8_t>(StatePart::Count) || static_cast<StatePart>(part) == StatePart::Slots || !data
				|| !DecodeStatePart(static_cast<StatePart>(part), *data, m_Refs.State, m_Refs.State.Pack, error))
				DE_WARN_TAG("Net", "co-op: delta part {} did not apply: {}", part, error);
		}

		m_SyncedDay = msg.Day;
		m_SyncedTick = msg.Tick;
		m_SyncedWeather = msg.Today;
		m_Refs.Director.SyncClock(msg.Day, msg.Tick, msg.Today);
		m_Refs.Director.SetTimePaused((msg.Flags & WorldDeltaMsg::TIME_PAUSED) != 0);
		if ((msg.Flags & WorldDeltaMsg::DAY_ROLLED) != 0)
		{
			m_LocalInBed = false;
			if (m_OnDayRolled)
				m_OnDayRolled();
		}
	}

	void CoopSession::OnPackDelta(const PackDeltaMsg& msg)
	{
		if (m_IsHost || !IsRunning())
			return;
		std::string error;
		const std::optional<SaveData> data = SaveData::FromJson(msg.Json, &error);
		if (!data || !DecodeStatePart(StatePart::Slots, *data, m_Refs.State, m_Refs.State.Pack, error))
			DE_WARN_TAG("Net", "co-op: pack delta did not apply: {}", error);
		else
			m_AwaitPack = false;
	}

	void CoopSession::OnDigest(const DigestMsg& msg)
	{
		if (m_IsHost || !IsRunning() || msg.FarmCmdsApplied != m_FarmCmdsSent)
			return;

		const GameState& state = m_Refs.State;
		uint64_t local[static_cast<size_t>(DigestPart::Count)] = {};
		local[static_cast<size_t>(DigestPart::Grid)] = m_Refs.Director.GetGrid().Hash();
		local[static_cast<size_t>(DigestPart::Bin)] = state.Bin.Hash();
		local[static_cast<size_t>(DigestPart::Board)] = state.Board.Hash();
		local[static_cast<size_t>(DigestPart::Bonds)] = state.Bonds.Hash();
		local[static_cast<size_t>(DigestPart::Herd)] = state.Animals.Hash();
		local[static_cast<size_t>(DigestPart::Wallet)] = state.Pack.HashWallet();
		// The synced clock, not the one ticked since: the host hashed the clock its last delta carried.
		local[static_cast<size_t>(DigestPart::Time)] = HashClock(m_SyncedDay, m_SyncedTick, m_SyncedWeather);
		local[static_cast<size_t>(DigestPart::Pack)] = state.Pack.HashSlots();

		++m_Counters.Compares;
		std::string differing;
		for (size_t i = 0; i < static_cast<size_t>(DigestPart::Count); ++i)
		{
			if (local[i] == msg.Hashes[i])
				continue;
			if (!differing.empty())
				differing += ", ";
			differing += DigestPartName(static_cast<DigestPart>(i));
		}
		if (differing.empty())
			return;
		++m_Counters.Mismatches;
		DE_ERROR_TAG("Net", "desync at step {}: {}", msg.HostStep, differing);
	}

	void CoopSession::OnPoses(const PosesMsg& msg)
	{
		if (m_IsHost || !IsRunning())
			return;
		const int self = m_Refs.Layer.GetLocalSeat();
		m_Farmers.clear();
		for (const FarmerPose& farmer : msg.Farmers)
		{
			if (farmer.Seat == self)
				m_LocalInBed = farmer.InBed;
			else
				m_Farmers.push_back(farmer);
		}
	}

	void CoopSession::StopMirror()
	{
		m_Refs.Director.SetMirror(false);
		m_Refs.Director.SetTimePaused(false);
		m_Refs.Build.SetActionSink(nullptr);
		if (m_Refs.Bot)
			m_Refs.Bot->SetFarmActions(nullptr);
	}

}
