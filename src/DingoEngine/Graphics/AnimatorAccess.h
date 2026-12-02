#pragma once
#include "DingoEngine/Graphics/Animator.h"

namespace Dingo::Internal
{

	struct AnimatorAccess
	{
		// Evaluate split in two so the second half can run on a job thread: the first does everything
		// that touches state beyond the animator itself, on the calling thread. False without a skeleton.
		static bool PrepareEvaluate(Animator& animator) { return animator.PrepareEvaluate(); }

		// The pose work, after a PrepareEvaluate that returned true and before anything changes the
		// animator, its skeleton or its clips.
		static void EvaluatePrepared(Animator& animator) { animator.EvaluatePrepared(); }

		// Test only: AnimationSystem::Update poses each animator right after preparing it, in entity
		// order, as it did before it had a pass B, so a test can compare the deferred order against it.
		static inline bool EagerEvaluate = false;
	};

}
