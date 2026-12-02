#pragma once

#include <cstdint>
#include <type_traits>

// Engine-internal: the engine's general job pool, a thin wrapper over one process-wide Jolt thread
// pool (separate from the physics world's own). It is created on the first ParallelFor that needs
// it, with GetWorkerCount() threads, and torn down by Application::Destroy or at process exit.
// The calling thread runs chunks too while it waits, so ParallelFor returning is the join.

namespace Dingo::Internal::Jobs
{

	// Runs fn(context, begin, end) over contiguous chunks that together cover [0, count) exactly once.
	// fn must not throw (one that does ends the program). Runs inline, in one chunk, when
	// count < serialBelow, when there are no workers, when count is under two chunks of at least 8
	// items, or when called from inside another ParallelFor (nested). The caller's MXCSR reaches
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
	// with the new count. Never while another thread is inside ParallelFor.
	void SetWorkerCount(uint32_t workers);

	// True on a thread that is inside a ParallelFor body, inline or on a worker, whoever called it.
	// The Skeleton, AnimationClip and Model::Reload asserts read it, so they trip for any ParallelFor
	// body that mutates those, not only the animation system's.
	bool InParallelRegion();

	// ParallelFor calls that went to the pool so far, for a test to prove work was really spread.
	uint64_t DispatchCount();

	// Joins the workers and drops the pool; a later ParallelFor makes a new one.
	void Shutdown();

}
