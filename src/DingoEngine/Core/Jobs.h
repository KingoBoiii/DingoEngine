#pragma once

#include <cstdint>
#include <memory>
#include <type_traits>

// Engine-internal: the engine's general job pool, a thin wrapper over one process-wide Jolt thread
// pool that the 3D physics worlds step on too. It is created on first use, with GetWorkerCount()
// threads, and torn down by Application::Destroy or at process exit.
// The calling thread runs chunks too while it waits, so ParallelFor returning is the join.

namespace JPH
{
	class JobSystem;
}

namespace Dingo::Internal::Jobs
{

	// Runs fn(context, begin, end) over contiguous chunks that together cover [0, count) exactly once.
	// Never on another thread while a 3D physics world steps on the same pool: Jolt's 1024-entry run
	// queue can fill with chunks while a physics job waits to queue its successor, which hangs the step.
	// fn must not throw (one that does ends the program). Runs inline, in one chunk, when
	// count < serialBelow, when there are no workers, when count is under two chunks of at least 8
	// items, when called from inside another ParallelFor (nested), on a pool thread (a physics job)
	// or inside an InlineScope. The caller's MXCSR reaches
	// every chunk on x86. If the pool's threads can't be started it warns once and runs inline.
	using RangeFn = void (*)(void* context, uint32_t begin, uint32_t end);
	void ParallelFor(uint32_t count, uint32_t serialBelow, RangeFn fn, void* context);

	// ParallelFor with a callable taking (begin, end).
	template <typename F>
	void ParallelFor(uint32_t count, uint32_t serialBelow, F&& fn)
	{
		using Callable = std::remove_reference_t<F>;
		ParallelFor(count, serialBelow,
			[](void* context, uint32_t begin, uint32_t end) { (*static_cast<Callable*>(context))(begin, end); },
			const_cast<void*>(static_cast<const void*>(&fn)));
	}

	// Worker threads, not counting the caller: hardware threads minus one unless SetWorkerCount said
	// otherwise (the CPUs this process may run on, not counting one; at most 256). Creates nothing.
	uint32_t GetWorkerCount();

	// 0 makes every ParallelFor serial; more than 256 is clamped to 256. Drops the pool, so the next use that needs one recreates it
	// with the new count; a physics world already created keeps the pool it was given. Never while another thread is inside ParallelFor.
	void SetWorkerCount(uint32_t workers);

	// True on a thread that is inside a ParallelFor body, inline or on a worker, whoever called it.
	// The Skeleton, AnimationClip and Model::Reload asserts read it, so they trip for any ParallelFor
	// body that mutates those, not only the animation system's.
	bool InParallelRegion();

	// ParallelFor calls that went to the pool so far, for a test to prove work was really spread.
	uint64_t DispatchCount();

	// The pool for a Jolt physics world to step on, created if needed; null when there are no workers
	// or the threads can't be started. The holder keeps it alive: SetWorkerCount and Shutdown only
	// detach it from ParallelFor, so its threads are joined when the last world lets go of it.
	std::shared_ptr<JPH::JobSystem> SharePool();

	// While one is alive, ParallelFor on this thread runs inline. A physics step holds one: the stepping
	// thread runs physics jobs while it waits, and a nested wait on the same pool from one of them
	// could stall the step.
	class InlineScope
	{
	public:
		InlineScope();
		~InlineScope();
		InlineScope(const InlineScope&) = delete;
		InlineScope& operator=(const InlineScope&) = delete;

	private:
		bool m_Previous;
	};

	// Drops the pool; a later ParallelFor makes a new one. Joins the workers unless a physics world
	// still holds the pool (SharePool), which then joins them when it lets go.
	void Shutdown();

}
