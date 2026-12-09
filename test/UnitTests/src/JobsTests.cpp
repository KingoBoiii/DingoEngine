#include <doctest/doctest.h>

#include "DingoEngine/Core/Jobs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
	#include <xmmintrin.h>
	#define DE_TEST_MXCSR 1
#endif

using namespace Dingo;

namespace
{
	uint32_t HardwareWorkers()
	{
		const uint32_t hardware = std::thread::hardware_concurrency();
		return hardware > 1 ? hardware - 1 : 0;
	}

	std::vector<uint32_t> WorkerCounts()
	{
		return { 0u, 1u, 2u, (std::max)(1u, HardwareWorkers()) };
	}

	struct Visits
	{
		explicit Visits(uint32_t count) : Hits(std::make_unique<std::atomic<int>[]>(count)), Count(count)
		{
			for (uint32_t i = 0; i < count; ++i)
				Hits[i] = 0;
		}

		std::unique_ptr<std::atomic<int>[]> Hits;
		uint32_t Count;
		std::atomic<int> Calls{ 0 };
		std::atomic<int> EmptyRanges{ 0 };
		std::atomic<int> OutOfBounds{ 0 };
	};

	void Visit(void* context, uint32_t begin, uint32_t end)
	{
		Visits& visits = *static_cast<Visits*>(context);
		visits.Calls++;
		if (begin >= end)
			visits.EmptyRanges++;
		if (end > visits.Count)
		{
			visits.OutOfBounds++;
			return;
		}
		for (uint32_t i = begin; i < end; ++i)
			visits.Hits[i]++;
	}
}

TEST_CASE("Jobs: every index of [0, count) is visited exactly once for any count and worker count")
{
	for (const uint32_t workers : WorkerCounts())
	{
		Internal::Jobs::SetWorkerCount(workers);
		CHECK(Internal::Jobs::GetWorkerCount() == workers);

		for (const uint32_t count : { 0u, 1u, 3u, 4u, 5u, 1000u })
		{
			Visits visits(count);
			Internal::Jobs::ParallelFor(count, 4, &Visit, &visits);

			int wrong = 0;
			for (uint32_t i = 0; i < count; ++i)
				wrong += visits.Hits[i] != 1;
			CHECK_MESSAGE(wrong == 0, "workers ", workers, " count ", count);
			CHECK(visits.EmptyRanges == 0);
			CHECK(visits.OutOfBounds == 0);
			CHECK((count == 0) == (visits.Calls == 0));
		}
	}

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: the lambda overload covers the range")
{
	Internal::Jobs::SetWorkerCount(2);

	std::vector<int> values(257, 0);
	Internal::Jobs::ParallelFor((uint32_t)values.size(), 1, [&values](uint32_t begin, uint32_t end)
	{
		for (uint32_t i = begin; i < end; ++i)
			values[i] += 1;
	});

	int wrong = 0;
	for (const int v : values)
		wrong += v != 1;
	CHECK(wrong == 0);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: a count below the threshold runs in one call on the calling thread")
{
	Internal::Jobs::SetWorkerCount(3);

	const std::thread::id caller = std::this_thread::get_id();
	int calls = 0;
	bool onCaller = true;
	Internal::Jobs::ParallelFor(3, 4, [&](uint32_t begin, uint32_t end)
	{
		calls++;
		onCaller = onCaller && std::this_thread::get_id() == caller;
		CHECK(begin == 0);
		CHECK(end == 3);
	});
	CHECK(calls == 1);
	CHECK(onCaller);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: no workers runs everything in one call on the calling thread")
{
	Internal::Jobs::SetWorkerCount(0);

	const std::thread::id caller = std::this_thread::get_id();
	int calls = 0;
	bool onCaller = true;
	Internal::Jobs::ParallelFor(500, 4, [&](uint32_t begin, uint32_t end)
	{
		calls++;
		onCaller = onCaller && std::this_thread::get_id() == caller;
		CHECK(begin == 0);
		CHECK(end == 500);
	});
	CHECK(calls == 1);
	CHECK(onCaller);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: a nested call runs serially, and the region flag is set only inside a body")
{
	Internal::Jobs::SetWorkerCount((std::max)(1u, (std::min)(HardwareWorkers(), 3u)));
	CHECK_FALSE(Internal::Jobs::InParallelRegion());

	std::atomic<int> badInner{ 0 };
	std::atomic<int> notInRegion{ 0 };
	Internal::Jobs::ParallelFor(16, 1, [&](uint32_t begin, uint32_t end)
	{
		for (uint32_t i = begin; i < end; ++i)
		{
			if (!Internal::Jobs::InParallelRegion())
				notInRegion++;

			const std::thread::id outer = std::this_thread::get_id();
			int calls = 0;
			uint32_t covered = 0;
			bool sameThread = true;
			Internal::Jobs::ParallelFor(100, 1, [&](uint32_t b, uint32_t e)
			{
				calls++;
				covered += e - b;
				sameThread = sameThread && std::this_thread::get_id() == outer;
			});
			if (calls != 1 || covered != 100 || !sameThread)
				badInner++;
		}
	});

	CHECK(badInner == 0);
	CHECK(notInRegion == 0);
	CHECK_FALSE(Internal::Jobs::InParallelRegion());

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: the region flag is set on an inline run too")
{
	Internal::Jobs::SetWorkerCount(0);

	bool inside = false;
	Internal::Jobs::ParallelFor(2, 4, [&](uint32_t, uint32_t) { inside = Internal::Jobs::InParallelRegion(); });
	CHECK(inside);
	CHECK_FALSE(Internal::Jobs::InParallelRegion());

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: after Shutdown the next use makes a new pool")
{
	Internal::Jobs::SetWorkerCount(2);

	for (int round = 0; round < 3; ++round)
	{
		Visits visits(300);
		Internal::Jobs::ParallelFor(300, 4, &Visit, &visits);
		int wrong = 0;
		for (uint32_t i = 0; i < visits.Count; ++i)
			wrong += visits.Hits[i] != 1;
		CHECK(wrong == 0);

		Internal::Jobs::Shutdown();
	}

	Internal::Jobs::Shutdown();
	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: work really runs on other threads when there are workers")
{
	Internal::Jobs::SetWorkerCount((std::max)(1u, (std::min)(HardwareWorkers(), 3u)));

	std::mutex mutex;
	std::vector<std::thread::id> ids;
	Internal::Jobs::ParallelFor(64, 1, [&](uint32_t, uint32_t)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
		std::lock_guard lock(mutex);
		ids.push_back(std::this_thread::get_id());
	});

	std::sort(ids.begin(), ids.end());
	ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
	CHECK(ids.size() >= 2);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: the worker count is clamped to 256")
{
	Internal::Jobs::SetWorkerCount(100000);
	CHECK(Internal::Jobs::GetWorkerCount() == 256);
	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: a chunk holds at least 8 items, and fewer than two chunks run inline")
{
	Internal::Jobs::SetWorkerCount((std::max)(1u, (std::min)(HardwareWorkers(), 3u)));

	const uint64_t before = Internal::Jobs::DispatchCount();
	int calls = 0;
	Internal::Jobs::ParallelFor(15, 1, [&](uint32_t, uint32_t) { calls++; });
	CHECK(calls == 1);
	CHECK(Internal::Jobs::DispatchCount() == before);

	std::atomic<int> smallest{ 1 << 30 };
	Internal::Jobs::ParallelFor(100, 1, [&](uint32_t begin, uint32_t end)
	{
		int seen = smallest.load();
		while ((int)(end - begin) < seen && !smallest.compare_exchange_weak(seen, (int)(end - begin))) {}
	});
	CHECK(smallest >= 8);
	CHECK(Internal::Jobs::DispatchCount() == before + 1);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

#ifdef DE_TEST_MXCSR
TEST_CASE("Jobs: the caller's MXCSR reaches the chunks and is put back after them")
{
	Internal::Jobs::SetWorkerCount((std::max)(1u, (std::min)(HardwareWorkers(), 3u)));

	const unsigned int original = _mm_getcsr();
	_mm_setcsr(original | 0x8000u);
	const unsigned int pinned = _mm_getcsr();

	std::atomic<int> mismatches{ 0 };
	Internal::Jobs::ParallelFor(128, 1, [&](uint32_t, uint32_t)
	{
		std::this_thread::sleep_for(std::chrono::microseconds(200));
		if (_mm_getcsr() != pinned)
			mismatches++;
	});

	CHECK(mismatches == 0);
	CHECK(_mm_getcsr() == pinned);

	_mm_setcsr(original);

	std::atomic<int> plainMismatches{ 0 };
	Internal::Jobs::ParallelFor(128, 1, [&](uint32_t, uint32_t) { if (_mm_getcsr() != original) plainMismatches++; });
	CHECK(plainMismatches == 0);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}
#endif

TEST_CASE("Jobs: a shared pool is null without workers and outlives SetWorkerCount while held")
{
	Internal::Jobs::SetWorkerCount(0);
	CHECK(Internal::Jobs::SharePool() == nullptr);

	Internal::Jobs::SetWorkerCount(2);
	std::shared_ptr<JPH::JobSystem> held = Internal::Jobs::SharePool();
	REQUIRE(held != nullptr);
	CHECK(Internal::Jobs::SharePool() == held);

	Internal::Jobs::SetWorkerCount(1);
	std::shared_ptr<JPH::JobSystem> fresh = Internal::Jobs::SharePool();
	REQUIRE(fresh != nullptr);
	CHECK(fresh != held);
	CHECK(held.use_count() == 1);

	Visits visits(300);
	Internal::Jobs::ParallelFor(300, 4, &Visit, &visits);
	int wrong = 0;
	for (uint32_t i = 0; i < visits.Count; ++i)
		wrong += visits.Hits[i] != 1;
	CHECK(wrong == 0);

	held.reset();
	fresh.reset();
	Internal::Jobs::Shutdown();
	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}

TEST_CASE("Jobs: inside an InlineScope a call runs in one call on the calling thread, and the scope nests")
{
	Internal::Jobs::SetWorkerCount((std::max)(1u, HardwareWorkers()));

	const std::thread::id caller = std::this_thread::get_id();
	std::atomic<int> calls{ 0 };
	std::atomic<int> elsewhere{ 0 };
	const auto body = [&](uint32_t, uint32_t)
	{
		calls++;
		if (std::this_thread::get_id() != caller)
			elsewhere++;
	};

	{
		Internal::Jobs::InlineScope outer;
		{
			Internal::Jobs::InlineScope inner;
		}
		Internal::Jobs::ParallelFor(1000, 1, body);
	}
	CHECK(calls == 1);
	CHECK(elsewhere == 0);

	const uint64_t before = Internal::Jobs::DispatchCount();
	Internal::Jobs::ParallelFor(1000, 1, body);
	CHECK(Internal::Jobs::DispatchCount() == before + 1);

	Internal::Jobs::SetWorkerCount(HardwareWorkers());
}
