#include "Checks/NetChecks.h"
#include "Checks/AutoplayRig.h"
#include "Checks/Checks.h"
#include "GameTuning.h"
#include "Net/CoopSession.h"

#include <DingoEngine/Networking/NetLayer.h>

#include <algorithm>
#include <array>
#include <format>
#include <string>

namespace Dingo
{

	namespace
	{
		constexpr int64_t APPLY_LIMIT_FRAMES = 15;
		constexpr int64_t HOST_LOST_LIMIT_FRAMES = 6 * SIM_TICKS_PER_SECOND;
		constexpr int64_t CONNECT_LIMIT_FRAMES = 10 * SIM_TICKS_PER_SECOND;
		constexpr int64_t SETTLE_FRAMES = 3 * SIM_TICKS_PER_SECOND;
		constexpr int64_t POSE_WARMUP_FRAMES = 2 * SIM_TICKS_PER_SECOND;
		constexpr size_t POSE_RING = 45;
		constexpr float DEFAULT_SECONDS = 120.0f;
		constexpr double MIN_SECONDS_FOR_DAY_ROLL = 120.0;
		constexpr double DIGEST_STEPS = 600.0;
		constexpr double MIN_COMPARE_SHARE = 0.8;
		constexpr double MIN_POSE_SHARE = 0.9;
		constexpr double FRAME_BUDGET_MS = 8.0;
	}

	struct NetCheckRun::Peer
	{
		struct Pair
		{
			int64_t Hits = 0;
			int64_t Total = 0;
		};

		std::unique_ptr<AutoplayRig> Rig;
		std::unique_ptr<Networking::NetLayer> Layer;
		std::unique_ptr<CoopSession> Coop;
		bool Active = true;
		int Seat = -1;

		std::array<glm::vec2, POSE_RING> Ring{};
		size_t RingCount = 0;
		size_t RingHead = 0;
		std::vector<Pair> Poses;

		uint64_t GridHash = 0;
		size_t Acked = 0;
		int64_t LatencyMax = 0;
		int64_t LatencySum = 0;
		int64_t LatencyCount = 0;
		int64_t Stale = 0;
		size_t StaleFlagged = 0;

		int64_t LostFrame = -1;
		uint64_t StepsAtClose = 0;

		void PushFeet(const glm::vec2& feet)
		{
			Ring[RingHead] = feet;
			RingHead = (RingHead + 1) % POSE_RING;
			RingCount = (std::min)(RingCount + 1, POSE_RING);
		}

		bool HasFeet(const glm::vec2& feet) const
		{
			for (size_t i = 0; i < RingCount; ++i)
			{
				if (Ring[i] == feet)
					return true;
			}
			return false;
		}
	};

	NetCheckRun::NetCheckRun(const LaunchOptions& options)
		: m_Count(options.NetLoopback), m_Seconds(options.Seconds > 0.0f ? options.Seconds : DEFAULT_SECONDS),
		  m_CloseAt(options.NetCloseHostAt),
		  m_Conditioned(options.NetLagMs > 0.0f || options.NetJitterMs > 0.0f || options.NetLossPercent > 0.0f),
		  m_Epoch(std::chrono::steady_clock::now())
	{
		m_PlayFrames = static_cast<int64_t>(m_Seconds * static_cast<float>(SIM_TICKS_PER_SECOND));
		if (m_CloseAt >= 0.0f)
			m_CloseFrame = static_cast<int64_t>(m_CloseAt * static_cast<float>(SIM_TICKS_PER_SECOND));

		for (int i = 0; i < m_Count; ++i)
		{
			auto peer = std::make_unique<Peer>();
			peer->Rig = std::make_unique<AutoplayRig>(options.Seed);

			Networking::NetParams params;
			params.MaxPlayers = m_Count;
			params.PlayerName = std::format("Peer{}", i);
			params.Protocol = COOP_PROTOCOL;
			params.LanPort = 0;
			params.LagMs = options.NetLagMs;
			params.JitterMs = options.NetJitterMs;
			params.LossPercent = options.NetLossPercent;
			params.Clock = [this] { return Now(); };
			peer->Layer = std::make_unique<Networking::NetLayer>(std::move(params));
			peer->Layer->OnAttach();

			const bool joined = i == 0 ? peer->Layer->HostLoopback() : peer->Layer->JoinLoopback(*m_Peers.front()->Layer);
			if (!joined)
			{
				m_SetupFailed = true;
				m_Peers.push_back(std::move(peer));
				break;
			}

			AutoplayRig& rig = *peer->Rig;
			const CoopRefs refs{ rig.Director, rig.State, rig.Sleep, rig.Villagers, rig.Build, *peer->Layer, &rig.Animals, &rig.Bot };
			CoopParams coopParams;
			coopParams.ExpectedPlayers = m_Count;
			peer->Coop = std::make_unique<CoopSession>(refs, coopParams);
			peer->Coop->SetEventHandler([this](const Net::Session::Event& event)
			{
				using Kind = Net::Session::Event::Kind;
				if (!m_Closed && (event.Type == Kind::Left || event.Type == Kind::Lost || event.Type == Kind::Rejected))
					++m_Disconnects;
			});
			peer->Poses.resize(static_cast<size_t>(m_Count));
			m_Peers.push_back(std::move(peer));
		}
	}

	NetCheckRun::~NetCheckRun()
	{
		for (std::unique_ptr<Peer>& peer : m_Peers)
			peer->Coop.reset();
		for (std::unique_ptr<Peer>& peer : m_Peers)
			peer->Layer->OnDetach();
	}

	std::chrono::steady_clock::time_point NetCheckRun::Now() const
	{
		const int64_t nanoseconds = m_Frame * 1'000'000'000LL / SIM_TICKS_PER_SECOND;
		return m_Epoch + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(nanoseconds));
	}

	void NetCheckRun::Frame(bool stepSims)
	{
		++m_Frame;
		for (std::unique_ptr<Peer>& peer : m_Peers)
		{
			if (peer->Active)
				peer->Layer->OnUpdate(SIM_STEP_SECONDS);
		}
		for (std::unique_ptr<Peer>& peer : m_Peers)
		{
			if (!peer->Active)
				continue;
			if (stepSims)
				peer->Rig->Director.Step();
			peer->Coop->Update();
		}
		for (std::unique_ptr<Peer>& peer : m_Peers)
		{
			if (peer->Active)
				peer->Layer->OnLateUpdate(SIM_STEP_SECONDS);
		}
	}

	void NetCheckRun::CloseHost()
	{
		Peer& host = *m_Peers.front();
		DE_INFO("[Net] closing the host at {:.2f} s", static_cast<double>(m_Frame - m_PlayStart) / SIM_TICKS_PER_SECOND);
		host.Layer->Close();
		host.Active = false;
		m_Closed = true;
		for (std::unique_ptr<Peer>& peer : m_Peers)
			peer->StepsAtClose = peer->Rig->Director.GetStepCount();
	}

	void NetCheckRun::Sample()
	{
		const bool measuring = m_Phase == Phase::Play && !m_Closed;
		Peer& host = *m_Peers.front();

		for (std::unique_ptr<Peer>& peer : m_Peers)
			peer->PushFeet(peer->Rig->Bot.GetFeet());

		const uint64_t hostHash = host.Rig->Director.GetGrid().Hash();
		if (m_HostGrid.empty() || m_HostGrid.back().Hash != hostHash)
			m_HostGrid.push_back({ m_Frame, hostHash });

		for (size_t i = 1; i < m_Peers.size(); ++i)
		{
			Peer& peer = *m_Peers[i];
			if (peer.Coop->IsHostLost() && peer.LostFrame < 0)
				peer.LostFrame = m_Frame;
			if (!peer.Coop->IsRunning() || !host.Active)
				continue;

			const uint64_t hash = peer.Rig->Director.GetGrid().Hash();
			if (hash != peer.GridHash)
			{
				peer.GridHash = hash;
				size_t target = m_HostGrid.size();
				if (hash == hostHash)
					target = m_HostGrid.size() - 1;
				else
				{
					for (size_t k = m_HostGrid.size(); k-- > peer.Acked;)
					{
						if (m_HostGrid[k].Hash == hash)
						{
							target = k;
							break;
						}
					}
				}
				if (target < m_HostGrid.size() && target >= peer.Acked)
				{
					const int64_t latency = m_Frame - m_HostGrid[target].Frame;
					peer.LatencyMax = (std::max)(peer.LatencyMax, latency);
					peer.LatencySum += latency;
					++peer.LatencyCount;
					peer.Acked = target + 1;
				}
			}
			else if (hash == hostHash)
				peer.Acked = (std::max)(peer.Acked, m_HostGrid.size());

			if (peer.Acked < m_HostGrid.size() && peer.StaleFlagged <= peer.Acked)
			{
				const int64_t age = m_Frame - m_HostGrid[peer.Acked].Frame;
				if (age > APPLY_LIMIT_FRAMES)
				{
					++peer.Stale;
					peer.LatencyMax = (std::max)(peer.LatencyMax, age);
					peer.StaleFlagged = peer.Acked + 1;
				}
			}
		}

		if (!measuring || m_Frame - m_PlayStart < POSE_WARMUP_FRAMES)
			return;
		for (std::unique_ptr<Peer>& viewer : m_Peers)
		{
			for (std::unique_ptr<Peer>& target : m_Peers)
			{
				if (viewer == target)
					continue;
				const int seat = target->Seat;
				if (seat < 0 || seat >= m_Count)
					continue;
				Peer::Pair& pair = viewer->Poses[static_cast<size_t>(seat)];
				++pair.Total;
				for (const FarmerPose& farmer : viewer->Coop->GetFarmers())
				{
					if (farmer.Seat == seat && target->HasFeet(farmer.Feet))
					{
						++pair.Hits;
						break;
					}
				}
			}
		}
	}

	bool NetCheckRun::Tick(CheckReport& report)
	{
		if (m_Phase == Phase::Done)
			return true;
		if (m_SetupFailed)
		{
			SuiteScope scope(report, "Net");
			report.Check(false, "Net: every loopback peer could host or join");
			m_Phase = Phase::Done;
			return true;
		}

		const auto begin = std::chrono::steady_clock::now();
		do
		{
			if (m_Phase == Phase::Connect)
			{
				Frame(false);
				const bool started = std::all_of(m_Peers.begin(), m_Peers.end(), [](const std::unique_ptr<Peer>& peer) { return peer->Coop->IsStarted(); });
				if (started)
				{
					for (std::unique_ptr<Peer>& peer : m_Peers)
						peer->Seat = peer->Layer->GetLocalSeat();
					m_Phase = Phase::Play;
					m_PlayStart = m_Frame;
					DE_INFO("[Net] {} peers started the game after {} frames", m_Count, m_Frame);
				}
				else if (m_Frame >= CONNECT_LIMIT_FRAMES)
				{
					SuiteScope scope(report, "Net");
					report.Check(false, std::format("Net: all {} peers reach the started game within 10 s", m_Count));
					m_Phase = Phase::Done;
					return true;
				}
			}
			else if (m_Phase == Phase::Play)
			{
				if (m_CloseFrame >= 0 && !m_Closed && m_Frame - m_PlayStart >= m_CloseFrame)
					CloseHost();
				Frame(true);
				Sample();
				if (m_Frame - m_PlayStart >= m_PlayFrames)
				{
					m_Phase = m_Closed ? Phase::Done : Phase::Settle;
					m_SettleLeft = SETTLE_FRAMES;
				}
			}
			else if (m_Phase == Phase::Settle)
			{
				Frame(false);
				Sample();
				if (--m_SettleLeft <= 0)
					m_Phase = Phase::Done;
			}
		}
		while (m_Phase != Phase::Done && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() < FRAME_BUDGET_MS);

		if (m_Phase != Phase::Done)
			return false;
		Finish(report);
		return true;
	}

	void NetCheckRun::Finish(CheckReport& report)
	{
		SuiteScope scope(report, "Net");
		const Peer& host = *m_Peers.front();
		const int clients = m_Count - 1;

		const double playSeconds = static_cast<double>(m_Closed ? m_CloseFrame : m_PlayFrames) / SIM_TICKS_PER_SECOND;
		const int rolls = host.Rig->Director.GetDayRollCount();

		int64_t latencyMax = 0;
		int64_t latencySum = 0;
		int64_t latencyCount = 0;
		int64_t stale = 0;
		uint64_t compares = 0;
		uint64_t mismatches = 0;
		uint64_t minCompares = UINT64_MAX;
		for (size_t i = 1; i < m_Peers.size(); ++i)
		{
			const Peer& peer = *m_Peers[i];
			latencyMax = (std::max)(latencyMax, peer.LatencyMax);
			latencySum += peer.LatencySum;
			latencyCount += peer.LatencyCount;
			stale += peer.Stale;
			compares += peer.Coop->GetCounters().Compares;
			mismatches += peer.Coop->GetCounters().Mismatches;
			minCompares = (std::min)(minCompares, peer.Coop->GetCounters().Compares);
		}

		bool poseGaps = false;
		double poseWorst = 1.0;
		for (const std::unique_ptr<Peer>& viewer : m_Peers)
		{
			for (const std::unique_ptr<Peer>& target : m_Peers)
			{
				if (viewer == target)
					continue;
				const Peer::Pair& pair = viewer->Poses[static_cast<size_t>(target->Seat)];
				const double share = pair.Total > 0 ? static_cast<double>(pair.Hits) / static_cast<double>(pair.Total) : 0.0;
				poseWorst = (std::min)(poseWorst, share);
				poseGaps = poseGaps || share < MIN_POSE_SHARE;
			}
		}

		const uint64_t expectedCompares = static_cast<uint64_t>(playSeconds * SIM_TICKS_PER_SECOND / DIGEST_STEPS * MIN_COMPARE_SHARE);
		const uint64_t minRequired = (std::max)(expectedCompares, uint64_t{ 1 });
		const double applyMean = latencyCount > 0 ? static_cast<double>(latencySum) / static_cast<double>(latencyCount) : 0.0;

		DE_INFO("[Net] {} peers, {:.0f} s simulated{}: {} day roll(s), digest compares {} total (fewest {}, required {}), mismatches {}, "
			"disconnects {}, host grid changes {}, apply latency max {} / mean {:.1f} frames, stale {}, worst pose match {:.0f}%",
			m_Count, playSeconds, m_Conditioned ? " (conditioned)" : "", rolls, compares, minCompares, minRequired, mismatches,
			m_Disconnects, m_HostGrid.size(), latencyMax, applyMean, stale, poseWorst * 100.0);

		report.Check(!poseGaps, std::format("Net H1: every peer sees every other farmer move (worst match {:.0f}%)", poseWorst * 100.0));
		if (m_Conditioned)
			report.Check(latencyCount > 0, std::format("Net H1: host deltas reach every client under lag/jitter/loss (max {} frames, informational)", latencyMax));
		else
			report.Check(latencyCount > 0 && stale == 0 && latencyMax <= APPLY_LIMIT_FRAMES,
				std::format("Net H1: every host delta is applied on every client within {} frames (max {})", APPLY_LIMIT_FRAMES, latencyMax));

		if (playSeconds >= MIN_SECONDS_FOR_DAY_ROLL)
			report.Check(rolls >= 1, std::format("Net H2: the run rolls at least one day ({})", rolls));
		report.Check(minCompares >= minRequired, std::format("Net H2: every client compares at least {} digests (fewest {})", minRequired, minCompares));
		report.Check(mismatches == 0, std::format("Net H2: no digest mismatch over {} compares ({})", compares, mismatches));
		report.Check(m_Disconnects == 0, std::format("Net H2: nobody disconnects ({})", m_Disconnects));

		if (m_Closed)
		{
			bool allLost = true;
			bool allQuick = true;
			bool allReasoned = true;
			bool allRunning = true;
			int64_t slowest = 0;
			for (size_t i = 1; i < m_Peers.size(); ++i)
			{
				const Peer& peer = *m_Peers[i];
				const bool lost = peer.LostFrame >= 0;
				allLost = allLost && lost && peer.Coop->IsHostLost();
				const int64_t delay = lost ? peer.LostFrame - (m_PlayStart + m_CloseFrame) : INT64_MAX;
				allQuick = allQuick && delay <= HOST_LOST_LIMIT_FRAMES;
				if (lost)
					slowest = (std::max)(slowest, delay);
				allReasoned = allReasoned && peer.Coop->GetLeaveReason().find("Host left") != std::string::npos;
				allRunning = allRunning && peer.Rig->Director.GetStepCount() > peer.StepsAtClose;
			}
			DE_INFO("[Net] host closed at {:.0f} s: slowest client noticed after {:.2f} s", m_CloseAt, static_cast<double>(slowest) / SIM_TICKS_PER_SECOND);
			report.Check(allLost && allQuick, std::format("Net H4: every client reports the host lost within 6 s (slowest {:.2f} s)", static_cast<double>(slowest) / SIM_TICKS_PER_SECOND));
			report.Check(allReasoned, "Net H4: every client names the reason \"Host left\"");
			report.Check(allRunning, "Net H4: the clients keep running after the host left");
			return;
		}

		bool sameCoins = true;
		bool sameGrid = true;
		bool sameDay = true;
		bool sameBin = true;
		for (size_t i = 1; i < m_Peers.size(); ++i)
		{
			const AutoplayRig& rig = *m_Peers[i]->Rig;
			sameCoins = sameCoins && rig.State.Pack.GetCoins() == host.Rig->State.Pack.GetCoins();
			sameGrid = sameGrid && rig.Director.GetGrid().Hash() == host.Rig->Director.GetGrid().Hash();
			sameDay = sameDay && rig.Director.GetCalendar().GetAbsoluteDay() == host.Rig->Director.GetCalendar().GetAbsoluteDay();
			sameBin = sameBin && rig.State.Bin.Hash() == host.Rig->State.Bin.Hash();
		}
		report.Check(sameCoins, std::format("Net: the wallet is the same on all {} peers ({} coins)", m_Count, host.Rig->State.Pack.GetCoins()));
		report.Check(sameGrid && sameDay && sameBin, std::format("Net: grid, bin and day match on the {} clients at the end", clients));
	}

}
