#pragma once
#include "Checks/CheckReport.h"
#include "LaunchOptions.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace Dingo
{

	// The Net suite: `--check --net-loopback=N` plays N in-process co-op peers, each a headless sim with its own
	// NetLayer and CoopSession, every bot acting. The NetLayers run on a simulated clock (1/60 s a frame), so the
	// run is not real time and `--net-lag/jitter/loss` land on the same frames every time.
	// H1 (poses and apply latency), H2 (digests, day rolls, no disconnects), with `--late-join-at` H3 (the last peer
	// joins the started game then and must match the host's digest within 15 s) and, with `--net-close-host-at`, H4.
	class NetCheckRun
	{
	public:
		explicit NetCheckRun(const LaunchOptions& options);
		~NetCheckRun();

		// A slice of frames per call, so the window stays responsive. True once the summary is logged.
		bool Tick(CheckReport& report);

	private:
		struct Peer;
		struct HostEntry
		{
			int64_t Frame = 0;
			uint64_t Hash = 0;
		};
		enum class Phase : uint8_t { Connect, Play, Settle, Done };

		bool AddPeer(int index, int expectedPlayers);
		void Frame(bool stepSims);
		void Sample();
		void CloseHost();
		void UpdateLateJoin();
		void Finish(CheckReport& report);
		std::chrono::steady_clock::time_point Now() const;

	private:
		LaunchOptions m_Options;
		int m_Count = 0;
		float m_Seconds = 0.0f;
		float m_CloseAt = -1.0f;
		bool m_Conditioned = false;
		bool m_SetupFailed = false;

		int64_t m_LateFrame = -1;
		int64_t m_LateConnectFrame = -1;
		int64_t m_LateStartFrame = -1;
		int64_t m_LateCompareFrame = -1;
		bool m_LateJoinFailed = false;
		bool m_LateSlotsEmpty = false;
		Peer* m_LatePeer = nullptr;
		int64_t m_LeaveFrame = -1;
		int m_LeavingSlot = -1;
		std::string m_LateName;
		uint64_t m_LeftPackHash = 0;
		int64_t m_RejoinFrame = -1;
		int64_t m_RejoinStartFrame = -1;
		int64_t m_RejoinCompareFrame = -1;
		bool m_RejoinSlotsEmpty = false;
		bool m_RejoinPackRestored = false;
		Peer* m_RejoinPeer = nullptr;

		Phase m_Phase = Phase::Connect;
		int64_t m_Frame = 0;
		int64_t m_PlayStart = 0;
		int64_t m_PlayFrames = 0;
		int64_t m_CloseFrame = -1;
		int64_t m_SettleLeft = 0;
		bool m_Closed = false;
		int m_Disconnects = 0;
		std::chrono::steady_clock::time_point m_Epoch;

		std::vector<std::unique_ptr<Peer>> m_Peers;
		std::vector<HostEntry> m_HostGrid;
	};

}
