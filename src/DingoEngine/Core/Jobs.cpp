#include "depch.h"
#include "DingoEngine/Core/Jobs.h"

#include "DingoEngine/Core/CrashHandler.h"
#include "DingoEngine/Core/FatalError.h"

// depch.h pulls in <Windows.h>, whose min/max macros break Jolt's headers.
#ifdef min
	#undef min
#endif
#ifdef max
	#undef max
#endif

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>

#if defined(__linux__)
	#include <sched.h>
#endif

#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
	#include <xmmintrin.h>
	#define DE_JOBS_MXCSR 1
#endif

namespace Dingo::Internal::Jobs
{

	namespace
	{
		constexpr uint32_t k_ChunksPerThread = 4;
		constexpr uint32_t k_DefaultWorkers = ~0u;
		constexpr uint32_t k_MaxParallelForJobs = 512;
		constexpr uint32_t k_MaxJobs = 4096;
		static_assert(k_MaxJobs >= 2 * k_MaxParallelForJobs + JPH::cMaxPhysicsJobs && (k_MaxJobs & (k_MaxJobs - 1)) == 0,
			"Jolt's job free list needs a power of two, and room for a physics step's jobs beside two ParallelFor calls");
		constexpr uint32_t k_MaxWorkers = 256;
		constexpr uint32_t k_MinChunk = 8;
		constexpr uint32_t k_MaxBarriers = 16 + JPH::cMaxPhysicsBarriers;

		thread_local bool t_InRegion = false;
		thread_local bool t_Inline = false;

		std::atomic<uint32_t> s_Workers{ k_DefaultWorkers };
		std::atomic<uint64_t> s_Dispatches{ 0 };
		bool s_PoolFailed = false;
		std::atomic<JPH::JobSystemThreadPool*> s_PoolPtr{ nullptr };
		std::mutex s_Mutex;
		std::shared_ptr<JPH::JobSystemThreadPool> s_Pool;

		struct RegionScope
		{
			RegionScope() : Previous(t_InRegion) { t_InRegion = true; }
			~RegionScope() { t_InRegion = Previous; }
			RegionScope(const RegionScope&) = delete;
			RegionScope& operator=(const RegionScope&) = delete;
			bool Previous;
		};

		struct Shared
		{
			RangeFn Fn = nullptr;
			void* Context = nullptr;
			uint32_t Count = 0;
			uint32_t Chunks = 0;
			uint32_t Csr = 0;
		};

		uint32_t HardwareThreads()
		{
#if defined(__linux__)
			cpu_set_t set;
			CPU_ZERO(&set);
			if (sched_getaffinity(0, sizeof(set), &set) == 0)
			{
				const int allowed = CPU_COUNT(&set);
				if (allowed > 0)
					return static_cast<uint32_t>(allowed);
			}
#endif
			return std::thread::hardware_concurrency();
		}

		uint32_t ReadCsr()
		{
#ifdef DE_JOBS_MXCSR
			return _mm_getcsr();
#else
			return 0;
#endif
		}

		void RunChunk(const Shared& shared, uint32_t index)
		{
			const uint32_t begin = (uint32_t)((uint64_t)shared.Count * index / shared.Chunks);
			const uint32_t end = (uint32_t)((uint64_t)shared.Count * (index + 1) / shared.Chunks);

			RegionScope region;
#ifdef DE_JOBS_MXCSR
			const unsigned int previous = _mm_getcsr();
			_mm_setcsr(shared.Csr);
#endif
			// An exception leaving a job would unwind past the caller's stack-allocated Shared while
			// other workers still read it.
			try
			{
				shared.Fn(shared.Context, begin, end);
			}
			catch (...)
			{
				FatalError("Jobs::ParallelFor: a body threw");
			}
#ifdef DE_JOBS_MXCSR
			_mm_setcsr(previous);
#endif
		}

		std::shared_ptr<JPH::JobSystemThreadPool> AcquirePoolLocked()
		{
			if (s_Pool)
				return s_Pool;

			const uint32_t workers = GetWorkerCount();
			if (workers == 0 || s_PoolFailed)
				return nullptr;

			JPH::RegisterDefaultAllocator();
			auto pool = std::make_unique<JPH::JobSystemThreadPool>();
			pool->SetThreadInitFunction([](int)
			{
				t_Inline = true;
				CrashHandler::PrepareThread();
				Profiler::SetThreadName("Dingo Job");
			});
			try
			{
				pool->Init(k_MaxJobs, k_MaxBarriers, (int)workers);
			}
			catch (...)
			{
				s_PoolFailed = true;
				DE_CORE_WARN("Jobs: the worker threads could not be started; running serially");
				return nullptr;
			}

			s_Pool = std::move(pool);
			s_PoolPtr.store(s_Pool.get(), std::memory_order_release);
			return s_Pool;
		}

		JPH::JobSystemThreadPool* AcquirePool()
		{
			if (JPH::JobSystemThreadPool* pool = s_PoolPtr.load(std::memory_order_acquire))
				return pool;

			std::lock_guard lock(s_Mutex);
			return AcquirePoolLocked().get();
		}

		// Joins the workers while holding the lock, so no new pool is built meanwhile. A pool a physics
		// world still holds is only detached here.
		void DropPool()
		{
			std::lock_guard lock(s_Mutex);
			s_PoolPtr.store(nullptr, std::memory_order_release);
			s_Pool.reset();
			s_PoolFailed = false;
		}

		struct ExitGuard
		{
			~ExitGuard() { DropPool(); }
		};
		ExitGuard s_ExitGuard;
	}

	void ParallelFor(uint32_t count, uint32_t serialBelow, RangeFn fn, void* context)
	{
		if (count == 0)
			return;

		JPH::JobSystemThreadPool* pool = nullptr;
		if (count >= 2 * k_MinChunk && count >= serialBelow && !t_InRegion && !t_Inline)
			pool = AcquirePool();

		const uint32_t threads = pool ? (uint32_t)pool->GetMaxConcurrency() : 0;
		const uint32_t chunks = (std::min)({ count / k_MinChunk, k_ChunksPerThread * threads, k_MaxParallelForJobs });
		JPH::JobSystem::Barrier* barrier = pool && chunks >= 2 ? pool->CreateBarrier() : nullptr;
		if (!barrier)
		{
			RegionScope region;
			fn(context, 0, count);
			return;
		}

		s_Dispatches.fetch_add(1, std::memory_order_relaxed);
		Shared shared;
		shared.Fn = fn;
		shared.Context = context;
		shared.Count = count;
		shared.Chunks = chunks;
		shared.Csr = ReadCsr();

		const Shared* sharedPtr = &shared;
		for (uint32_t i = 0; i < shared.Chunks; ++i)
		{
			JPH::JobHandle job = pool->CreateJob("ParallelFor", JPH::Color::sGrey, [sharedPtr, i] { RunChunk(*sharedPtr, i); });
			barrier->AddJob(job);
		}

		pool->WaitForJobs(barrier);
		pool->DestroyBarrier(barrier);
	}

	uint32_t GetWorkerCount()
	{
		const uint32_t configured = s_Workers.load();
		if (configured != k_DefaultWorkers)
			return configured;

		const uint32_t hardware = HardwareThreads();
		return hardware > 1 ? (std::min)(hardware - 1, k_MaxWorkers) : 0;
	}

	void SetWorkerCount(uint32_t workers)
	{
		workers = (std::min)(workers, k_MaxWorkers);

		if (s_Workers.exchange(workers) != workers)
			DropPool();
	}

	uint64_t DispatchCount()
	{
		return s_Dispatches.load(std::memory_order_relaxed);
	}

	bool InParallelRegion()
	{
		return t_InRegion;
	}

	std::shared_ptr<JPH::JobSystem> SharePool()
	{
		std::lock_guard lock(s_Mutex);
		return AcquirePoolLocked();
	}

	InlineScope::InlineScope()
		: m_Previous(t_Inline)
	{
		t_Inline = true;
	}

	InlineScope::~InlineScope()
	{
		t_Inline = m_Previous;
	}

	void Shutdown()
	{
		DropPool();
	}

}
