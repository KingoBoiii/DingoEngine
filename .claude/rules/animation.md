---
paths:
  - "**/Animator*"
  - "**/Skeleton*"
  - "**/AnimationClip*"
  - "**/Skinning.glsl"
  - "src/DingoEngine/Scene/Systems/Animation*"
---

**Animation**
- `AnimationSystem::Update` calls `Animator::ClearEventsThisFrame` for every animator it skips as disabled, so a poller never re-reads the frame it stopped on (v0.8.3, #81).
- Clip bindings are cached per `AnimationClip::GetId()` (never reused). A `BindingSlot` caches a `const ClipBinding*` into `m_Bindings`, so entries leave `m_Bindings` only through `InvalidateBindings`, which bumps `m_BindingEpoch` and so ends every slot; `BindingCache` starts empty on a copy or move, so an `Animator` still copies safely.
- `AnimationSystem::Update` is two passes: A (serial) runs `Update(dt, false)` and `AnimatorAccess::PrepareEvaluate` (skeleton sync, key cursors, binding slots, `Bind`); B (`Jobs::ParallelFor` over `EventScratch::PendingEvaluate`, serial below 80) runs `AnimatorAccess::EvaluatePrepared`. Pass B: no logging, registry or `Bind` miss; it reads only its own animator and the shared immutable clip, skeleton and binding data (a Debug assert rejects `Bind` inserts and `Skeleton`/`AnimationClip`/`Model::Reload` mutators inside a parallel region).
- Root motion on an entity with a parent flushes `PendingEvaluate` first, so the parent's pose is final before the child reads it; events are delivered only after pass B joins. Output must stay bit-identical for any worker count (`AnimationTest::RunParallelEvaluateChecks`, against a reference run that evaluates each animator right after its prepare, `AnimatorAccess::EagerEvaluate`).
