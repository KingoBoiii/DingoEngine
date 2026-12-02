**Status**: decided — O1–O6 accepted by the owner 2026-12-01; next Phase 1

# Performance pass: nine CPU and GPU wins

On 2026-12-01 two read-only audits covered the renderer (GPU and submission) and the CPU frame loop. Both found the engine already lean:
- CPU and GPU culling
- instancing
- the upload arena
- cached post targets
- reusable draw-list buffers
- no `waitForIdle` in the frame
- no per-frame resource creation
- no hot-path logging or file IO

What's left is mostly work redone for unchanged scenes, plus one large serial CPU block. This plan gives each win its own phase, ordered cheapest and safest first.

Nothing has been profiled yet. Each phase starts by measuring the case it targets and ends by measuring it again; see [Measuring](#measuring). A phase whose baseline shows no real cost stops there and is recorded as "As built: not worth it".

## Owner decisions (accepted 2026-12-01)

- **O1. Visual output: bit-identical unless the phase says otherwise.**
  - Phases 1, 3, 6, 7 and 9 must not change a single pixel or simulation result.
  - Phases 2, 4 and 5 change shading slightly by design: a different PCF kernel, the rotated SH evaluated in a different order, and shadow tiles updated less often. Each of those defines its own tolerance and the tests it re-baselines.
  - *Alternative: hold every phase to bit-identical and drop the 2 and 5 options that can't meet it.*
- **O2. Phase 4 (shadow caching) and phase 8 (light clustering) get an `engine-designer` (Opus) design pass before code.** Both touch shadow and renderer internals. Phase 6 (parallel animation) gets one too, because it adds the engine's first general job pool.
- **O3. Job system for phase 6: reuse Jolt's `JPH::JobSystemThreadPool` through a thin engine wrapper (`Internal::Jobs`).** There is no engine-wide job system yet. Jolt's pool already exists and is tested on both platforms.
  - *Alternative: a small engine-owned pool. That would be cleaner if non-physics builds ever drop Jolt.*
- **O4. Phase 9 (script order) is a behaviour fix, not a speed fix.** The new order is entity creation order (EnTT entity index ascending), the same rule `LightSystem::InEntityOrder` already uses. That is a public-behaviour change, so it gets a line in `docs/scripting` and the release notes.
- **O5. One branch, one PR per phase.** Branch `feat/perf-<phase-slug>`, e.g. `feat/perf-raymarch-early-out`. Phases are independent unless noted, so they can land in any order once decided.
- **O6. Far-cascade update rate in phase 4 is a setting.** It goes in `ShadowSettings::CascadeUpdateInterval`, default 1 (every frame, today's behaviour). Games opt in to 2–4. Local-light tile caching stays on by default, because it's exact when nothing moved.

## Measuring

- **CPU:** build with `--profile` (Tracy) and Release. Use the `FrameCosts` timers where a system already has them; add a Tracy zone where it doesn't, and keep the zone.
- **GPU:** use the engine's GPU timers (kept on since v0.9). Owner runs on the RX 7900 XTX, all three APIs. A Linux session can only show relative llvmpipe cost, never a GPU number, so any GPU result goes under "Needs testing on a real GPU".
- **Scenes:**
  - **Dustlight:** fog, volumes, sky, PBR, shadows.
  - **Candlewick:** many local lights and local shadows.
  - **Hearthvale:** crowd animation, hierarchy.
  - **AngryBirds / a physics stress test case:** many dynamic bodies.
- **Reporting:** each phase records before and after in its "As built" note: ms, scene, backend, config. Report the feature's cost alongside the total, old against new, so a smaller gain is never read as a regression.

---

## Phase 1: Raymarch fog early-out

**Now.** `src/DingoEngine/Graphics/Shaders/VolumeRaymarch.glsl:121-132`:
- The per-volume loop runs every step, up to 64, with `DE_FogVolumeSample` plus a soft directional-shadow lookup each step, even after `transmittance` is effectively 0.
- Cost is pixels × volumes × steps at the raymarch target size.

**Change.**
- `break` when `transmittance < 0.01`. Pick the threshold so the skipped in-scatter is below 1/255 after `DE_CapInScatter`.
- Confirm the default raymarch scale (`Renderer3DVolumetrics.cpp:748` dispatch) is ≥ 2. If it's 1, note it; this phase doesn't change it.

**Tests.** Existing volumetrics test cases stay within 1/255. Add one case with a dense volume where the early-out actually triggers, checked against the same frame with the threshold set to 0.

**Effort:** 1–2 h. **Impact:** Med in dense fog, nothing elsewhere.

## Phase 2: Cheaper shadow PCF

**Now.** `src/DingoEngine/Graphics/Shaders/Shadows.glsl`:
- `SampleShadowTile` at `:55-81` does a 3×3 loop, 9 comparison taps.
- The cascade blend band samples a second tile, 9 more (`:98-127`).
- `LocalLightShadow` is called once per shadowed local light inside the lit loop (`Renderer3D_Lit.glsl:103-104`, and the PBR equivalent).

**Change.**
- Replace the 3×3 point-tap loop with 4 bilinear comparison taps at ±0.5 texel. The comparison sampler already filters 2×2 per tap, so this covers the same 4×4 footprint with a tent weight.
- Keep the `lowest`/`highest` clamp so taps stay inside the tile.
- Same kernel for the blend band and local lights.

**Tests.** Shadow tests re-baselined to the new kernel, tolerance decided at review against the before/after shots (O1). Before/after screenshots of Dustlight and Candlewick shadows, per the visual-changelog rule.

**Effort:** 3–6 h. **Impact:** Med–High, because it's paid per lit pixel and scales with resolution.

## Phase 3: Physics read-back without locks

**Now.** `src/DingoEngine/Scene/Systems/PhysicsSync.cpp:191-209` (3D) and `:144-166` (2D):
- For each non-static body, the code calls `m_Physics3D->GetPosition(body)` and `GetRotation(body)`.
- Each of those goes through `PhysicsSystem.GetBodyInterface()`, the locking interface (`JoltPhysics3D.cpp:767`, `:776`).
- So every body costs two lock round trips, and sleeping bodies are written back too.

**Change.**
- Add `GetPositionAndRotation(body, pos, rot)` to the 3D physics interface. It uses `GetBodyInterfaceNoLock()`, which is valid only after `Step` has returned. Assert that with a "stepping" flag.
- Skip bodies whose `IsActive` is false. Their pose can't have changed since the last write-back.
- Keep writing kinematic and parented bodies exactly as today (`m_ChildWriteBacks`).
- `PhysicsInterpolation` compares poses, so check that skipping sleeping bodies still leaves their previous and current poses equal.
- Do the 2D path the same way, if Box2D has an equivalent cost. Check first; it may not.

**Tests.** Physics test cases bit-identical. One stress case with 1 000 bodies, half asleep, timed before and after.

**Effort:** 2–3 h. **Impact:** Med with many dynamic bodies.

## Phase 4: Shadow atlas caching

*Design first: `engine-designer` (O2).*

**Now.**
- `Renderer3D.cpp:4076-4106` (`DrawShadowPass`, called at `:749-751`) clears the whole atlas.
- It then redraws every caster into every cascade and every local-light tile, every frame. That's up to 16 local lights × 6 faces, out of 100 tiles.
- Each caster is drawn with `instanceCount = copies × views` across all views (`:4096-4104`). The vertex shader clips per view, so it still runs for views the caster doesn't touch.
- `ShadowData` (10 688 B) and `ShadowViews` (100 views) are uploaded whole each frame (`:728`, `:4078`).

**Change (to be confirmed by the design).**
1. **Local-light tiles.** Keep a per-tile key: the light's pose and range, plus a revision of the casters inside its range. Static casters come from `StaticBatch` cells; dynamic ones are hashed from their transform. Re-render a tile only when its key changed.
2. **No full clear.** Clear only the tiles being redrawn: a per-tile scissor clear, or a fullscreen depth-write quad per tile.
3. **Cascades.** `ShadowSettings::CascadeUpdateInterval` (O6): cascade 0 updates every frame, and far cascades round-robin when the interval is > 1. The cascade matrices must stay texel-snapped so a stale cascade doesn't swim.
4. **Per-caster view range.** Draw a caster only into the views its bounds touch. That needs per-view-range submission, so the design decides whether it fits here or becomes a follow-up issue.
5. **Partial upload.** Upload only the used `Tiles` and `LocalShadows` slots.

**Risks.**
- Stale tiles when a caster's mesh or material changes but its transform doesn't, so the key must include those.
- Resize and atlas re-layout must invalidate everything.
- The shadow probes (`DrawShadowProbes`, `:4273`) read the atlas, so they must see cached tiles correctly.

**Tests.**
- Existing shadow cases bit-identical at the default settings.
- A new case that moves one light and checks that only its tiles change.
- One case that changes a caster's mesh without moving it.

**Effort:** 8–16 h. **Impact:** High with local shadow lights, Med with one sun.

## Phase 5: SH irradiance rotation on the CPU

**Now.** `src/DingoEngine/Graphics/Shaders/Renderer3D_Pbr.glsl:123-126`:
- Every PBR pixel evaluates `DE_ShBasis(i, n)` nine times through an index switch.
- It also applies `DE_RotateY` twice.

**Change.**
- Rotate the 9 SH coefficients by the environment's Y rotation once per frame on the CPU, where the environment uniform is filled (find the writer in `Environment.cpp`).
- Evaluate irradiance with the unrolled quadratic form from Ramamoorthi and Hanrahan, 2001.
- Results are mathematically identical. Allow a float-order difference of up to 1/255 (O1).

**Tests.** PBR cases within 1/255. Add one CPU unit test checking that the rotated SH matches the shader-side rotation at a few normals.

**Effort:** 1–2 h. **Impact:** Low–Med; ALU per PBR pixel.

## Phase 6: Parallel animation evaluation

*Design first: `engine-designer` (O2, O3).*

**Now.**
- The loop at `src/DingoEngine/Scene/Systems/AnimationSystem.cpp:233-310` handles each animator serially. Per animator it:
  - calls `Animator::Update` (state advance, events, root motion)
  - calls `Evaluate`, which samples channels via `SampleClip` (`Graphics/Animator.cpp:1120`)
  - calls `Skeleton::ComputeGlobalTransforms` and `ComputeSkinningPalette` (`Graphics/Skeleton.cpp:70-104`)
- `Evaluate` only writes the animator's own buffers.
- `Animator::Bind` (`Animator.cpp:1148-1156`) does an `unordered_map` probe per sampled clip, every frame.

**Change.**
1. Split the loop into two passes.
   - **Pass A, serial:** state advance, events, root motion. Collects the animators that need `Evaluate`.
   - **Pass B, parallel:** runs `Evaluate` on those animators across the job pool.
   - Join before ragdoll, sockets or anything else reads the palette.
2. Add `Internal::Jobs`: a `ParallelFor(count, fn)` over Jolt's pool (O3), sized to hardware threads minus one. It falls back to serial below a threshold of about 4 animators.
3. Cache the `ClipBinding*` in `PlayingState`/`BlendPoint`, invalidated by `m_SkeletonRevision`, which removes the per-frame `Bind` probe.
4. Confirm `Skeleton` and clip data are read-only during `Evaluate`, and that nothing in `Evaluate` logs or touches the registry.

**Risks.**
- Data races. Run the animation test cases under `Debug-ASan` and, on Linux, a TSan build of the test app.
- Order-dependent events must stay in pass A.

**Tests.** Animation cases bit-identical: same inputs, same outputs, independent of thread count. A Hearthvale crowd timing, before and after.

**Effort:** 6–10 h. **Impact:** High with 20+ characters, none below about 4.

## Phase 7: Batch buffer-write barriers

**Now.**
- `src/DingoEngine/Graphics/NVRHI/NvrhiGraphicsBuffer.cpp:149-153` calls `setBufferState(initialState)` and `commitBarriers()` after every non-volatile `writeBuffer`.
- `EndScene` writes the arena VB and IB, object, instance and skin palette buffers, so each frame flushes several separate barriers.
- The comment at `:145-148` gives two constraints:
  - #145: a still-bound vertex buffer must be transitioned.
  - D3D12 rejects a write state OR'd with a read state.
- Unaligned writes also allocate a padded `std::vector` per call (`:140-142`).

**Change.**
- Defer the transition: record buffers written this frame in a small list on the command list. Commit them in one `commitBarriers()` right before the next draw or dispatch, or at the end of the upload block in `EndScene`.
- A buffer written and then used as a UAV in the same block must still be committed before the dispatch sets its write state. The design note in the PR shows each case.
- Replace the padded vector with a reused scratch buffer on the command list.

**Risks.** A regression of #145, or a D3D12 debug-layer error. This needs the owner's D3D12 debug-layer run before merge.

**Tests.** All render cases bit-identical. D3D12 debug layer clean. Vulkan validation clean.

**Effort:** 2–4 h. **Impact:** Low–Med; more on D3D12 and Vulkan than on D3D11.

## Phase 8: Clustered local lights

*Design first: `engine-designer` (O2). Do this phase last; it builds on phase 2's per-light shadow cost.*

**Now.**
- `Renderer3D_Lit.glsl:89-108` and `Renderer3D_Pbr.glsl:~224` loop over every local light per pixel.
- There is a range reject, but no spatial structure.
- CPU per-view light culling in `ResolveSceneLights` is unverified.

**Change (to be confirmed by the design).**
1. Verify per-view frustum culling of lights on the CPU; add it if it's missing. This alone may be enough below about 32 lights.
2. Add a clustered light list: a compute pass that bins lights into the froxel grid the volumetrics already use (`Renderer3DVolumetrics.cpp`), writing per-cluster offsets and an index list.
3. The lit and PBR shaders look up their cluster and loop over its lights only. The froxel inject (`VolumetricInject.glsl`) can use the same lists.
4. Keep the flat loop as the path when there are no lights or clustering is off, so tiny scenes pay nothing.

**Tests.**
- Every lit case bit-identical. Same lights and order per pixel, so floating-point summation order needs care: sort cluster indices by light index.
- Candlewick timing before and after.
- A new 256-light test case.

**Effort:** 16–40 h. **Impact:** High in light-heavy scenes, none in a one-sun scene.

## Phase 9: Deterministic script order

**Now.** `src/DingoEngine/Scene/Systems/ScriptSystem.h:73` stores scripts in `std::unordered_map<entt::entity, std::unique_ptr<ScriptableEntity>>`:
- `Update` copies the keys into `m_UpdateBuffer` and then `find`s each one (`ScriptSystem.cpp:108-140`).
- Update order is hash order, which isn't stable across runs, removals or platforms.

**Change.**
- Store scripts densely, as a vector of `{ entity, unique_ptr }`. Keep it sorted by entity index on `Attach`, and swap-remove plus re-sort on detach, or use a tombstone compacted at frame end.
- Iterate by index and check validity with `registry.valid`.
- This gives the order O4 defines, matching `LightSystem::InEntityOrder`.

**Docs.** Add a line to the scripting docs page stating the order, plus a release-notes line (O4).

**Tests.** A new case creates scripts A, B, C, destroys B, adds D, and checks the update order A, C, D across two runs and after a scene reload.

**Effort:** 3–4 h. **Impact:** Correctness. Speed gain is Low–Med.

---

## Lower-value findings, not phased

Each becomes a GitHub issue if a phase's baseline shows it matters:

- `LightSystem.cpp:35-43`: `InEntityOrder` copies and sorts all 8 light types every frame. Skip it at 0–1 lights.
- `HierarchySystem.cpp:489-519`: linked world matrices are recomputed in each of about 4 `Memo.Begin` passes per frame.
- `StaticGeometry.cpp:65-100`: every static mesh is re-tracked and compared every frame.
- `AudioSync.cpp:50-57`: `ma_sound_set_position` is called even when nothing moved, and `MiniAudioEngine::Update` scans every slot.
- `PbrShaders.cpp:56-59`: `IsPbrShader` runs a linear find per submesh per skinned entity.
- `Entity.cpp:342-366`: `FindChild` allocates per call.
- `DingoUIContext.cpp:795-799`: full re-layout every frame.
- Froxel inject runs every frame even when nothing changed (`Renderer3DVolumetrics.cpp:436-474`).
- Shadow probes redraw even when the key is unchanged.
- Single command list with no parallel recording (`NvrhiCommandList.cpp:38-58`). Only worth it if a profile shows CPU submission bound.

## Not audited

Post-processing (`PostProcess.cpp`), `Environment.cpp`, particles, `Renderer2D`, ragdoll posing, input, save data, and the debug panels. A follow-up audit covers these if this pass leaves time.
