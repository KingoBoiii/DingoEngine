**Status**: done — P1–P6 and P9 merged (#371–#376, #378); P7 in PR #377; P8 shelved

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
  - *2026-12-02, owner: "index".* EnTT recycles a destroyed entity's index, so a new entity takes the old slot. Creating A, B, C, destroying B and adding D runs A, D, C. The docs say "entity index order".
- **O7. Phase 3 scope (owner, 2026-12-02: "lockfree").**
  - Keep only the lock-free `GetPositionAndRotation` read.
  - The sleeping-body skip is dropped. It saved only 0.003 ms more per 1 000 bodies, and it let a `Transform3DComponent` edit on a sleeping body stick.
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

**As built (2026-12-02, `feat/perf-raymarch-early-out` `a51028da`):** the raymarch breaks out once transmittance falls below `k_RaymarchEarlyOut` (anonymous namespace in `Renderer3D.cpp`; `m_RaymarchEarlyOut` in `Renderer3D.h`, Access hook for tests). Output matches while MaxInScatter ≤ ~3.9 and scene colour < ~3.9 (`docs/volumetrics.md`). RaymarchFogTest 42/42 on Vulkan, DX11, DX12; check 19c (control differs by > 0.05 and > 10× shipped) is unverified on llvmpipe.

**Now.** `src/DingoEngine/Graphics/Shaders/VolumeRaymarch.glsl:121-132`:
- The per-volume loop runs every step, up to 64, with `DE_FogVolumeSample` plus a soft directional-shadow lookup each step, even after `transmittance` is effectively 0.
- Cost is pixels × volumes × steps at the raymarch target size.

**Change.**
- `break` when `transmittance < 0.01`. Pick the threshold so the skipped in-scatter is below 1/255 after `DE_CapInScatter`.
- Confirm the default raymarch scale (`Renderer3DVolumetrics.cpp:748` dispatch) is ≥ 2. If it's 1, note it; this phase doesn't change it.

**Tests.** Existing volumetrics test cases stay within 1/255. Add one case with a dense volume where the early-out actually triggers, checked against the same frame with the threshold set to 0.

**Effort:** 1–2 h. **Impact:** Med in dense fog, nothing elsewhere.

## Phase 2: Cheaper shadow PCF

**As built (2026-12-02, `feat/perf-shadow-pcf` `36405266`):** `Shadows.glsl` takes four bilinear taps at `vec2(±texel,±texel)` (4×4 footprint, 1.5-texel clamp, `lit*0.25`). Against the old filter: max 24/255, on ≤ 0.9% of pixels; tolerance 24/255. Shadow test 35/35 in all 7 modes on Vulkan, DX11, DX12. Gain is only measurable amplified 16× (0.391 → 0.229 ms); in Candlewick about 0.01 ms.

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

**As built (2026-12-02, `feat/perf-physics-readback` `250ea2e5`):** lock-free read only (O7). Test renamed to "half resting, half falling", its benchmark removed; `Stepping` gained a one-line note. Unit tests 294/294.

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

**As built (2026-12-02, `feat/perf-shadow-cache` `5390cdbd`):** G1 tile cache (`ShadowTileCache`, `ResolveShadowCache`, `DE_SHADOW_CLEAR` quad clear, caster records keyed by id/`BakeSerial`/transform/palette; skinned bounds padded by half their extent; a tile commits only after its draw succeeds). G2 `RunCacheChecks`: byte-identical to cache-off in five scenes; one turned budget light redraws 1 of 8 tiles, a nudged point light its 6 faces, an ECS static mesh swap exactly 3 of 4. Frame discard can't desync the cache (skipped scenes return before `DrawShadowPass`). G3 `CascadeUpdateInterval` 1–4, default 1 (bit-identical, O6): cascade c≥1 redraws on `(frame+c)%N==0` with a 15% wider fit; off-turn cascades reuse VP and key while the slice sphere stays in the tile and take the current slice end; per-light `ShadowCascadeUpdateInterval` (0 = renderer) and an F4 slider. Pan at N=4: 14 views over 8 frames vs 24, last frame 0 bytes off cache-off. Shadow 64 (sun, point, budget), batch 75, throughput shadow 46–47 on Vulkan, DX11, DX12. Candlewick Release Vulkan `Shadows` GPU 0.0645 → 0.011 ms median, frame unchanged within noise, `ResolveShadowCache` ~2.8 µs CPU. Interval: no clear GPU saving in the throughput lap (N=1 0.048/0.026, N=4 0.020/0.026 ms). Declined: skipping hashing on full-redraw frames (the keys are needed to commit tiles).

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

### Phase 4 design (engine-designer, 2026-12-02, against `9d51f4c6`)

**Decisions taken in the run:**
- **Q1.** The per-light `DirectionalLightComponent::ShadowCascadeUpdateInterval` (0 = renderer default) is the ECS path.
- **Q2.** Accept the 15% far-cascade padding, applied only when N > 1.
- **Q3.** `SetShadowCacheEnabled` becomes an `Internal` test and debug hook with an F4 checkbox. It is not public and has no ECS field.
- **Q4.** Clamp `CascadeUpdateInterval` to [1, 4], which matches O6's 2–4.

**Verdict on the five items:**
- **1. Tile cache key: confirmed, reshaped.**
- **2. Clear only redrawn tiles: replaced.** It becomes a depth-write quad clear, because NVRHI has no rect clear on any backend.
- **3. Cascade update interval: confirmed.**
- **4. Per-caster view range: deferred** to an issue.
- **5. Partial upload: rejected.**
  - NVRHI forbids an offset into a volatile buffer.
  - `LocalShadows` sits after `Tiles[100]`.
  - The saving is at most about 10 KB of memcpy.

**1. Tile key**

*The key:* `TileKey = H(Epoch, ViewProjection bits, corner, size, Casters.x) + Σ mix(casterKey) + count`.
- The sum is commutative, so submission order doesn't count as a change.
- Hashes are splitmix64, 64-bit.

*Caster records* are `{bounds, groups, key}`, appended to `m_ShadowCasterKeys` wherever a caster is committed to the shadow pass:
- **Static submission** (`Renderer3D.cpp:1158-1171`):
  - Key: mesh id, material id, the 64 B transform, `Shadows`, `ShadowGroups`, and an instanced bit.
  - An unbounded caster touches every view.
- **Static-batch ranges** (`:3650`, `:3668`):
  - Key: a new `StaticBatchData::Id` (never reused), cell index, a new `StaticCell::BakeSerial` (`++data.BakeCount` at `:3514`), range index and `ShadowGroups`.
  - The new fields go in `StaticBatchData.h:79` and `:105`.
- **Translucent casters** from `PrepareTranslucentPass`: the static-submission key.
- **Skinned** (predicate at `:4109-4114`): mesh id, groups, and a hash of the instance's `m_SkinPalette` rows plus its model rows.

*`ResolveShadowCache()`:*
- Runs first in `DrawShadowPass` (`:4071`).
- For each record, it walks the local lights in `m_ShadowCullLights`: the cube test (`:1063`), then `BoxOutsideSides` on that light's views (`:1065-1068`).
- Tracy zone: `Renderer3D::ResolveShadowCache`.
- With culling on, casters past `CullDistance` are dropped from the records, mirroring `:1162`.

*`Internal::ShadowTileCache`* (`src/DingoEngine/Graphics/ShadowTileCache.h/.cpp`, a pure class on the `ShadowAtlasAllocator` model):
- Holds `{rect, key}` entries describing the atlas content.
- `IsCached(rect, key)`.
- `Commit(drawn)` evicts overlapping entries, then inserts the drawn ones.
- `Reset()`.
- It describes atlas content, not a scene, so two scenes in one frame stay correct.

*Drawing:*
- Compact the dirty views into `m_ShadowDrawViews` and upload that. `m_ShadowViews` stays as it is, for culling.
- `m_DrawViewCount` replaces `m_ShadowViewCount` at `:4095`, `:4097`, `:4104` and `:4135`.
- `Renderer3D_Shadow.glsl:61-71` needs no change.
- With zero dirty views: no clear, no upload and no draws, but still count `ShadowCasters`. Views = 0 must never reach the shader, because it divides by it.

**2. Clear only the redrawn tiles**
- **All views dirty:** `Renderer::Clear` (`:4077`) plus `cache.Reset()`, which is today's path.
- **Otherwise:** a new `DE_SHADOW_CLEAR` variant of `Renderer3D_Shadow.glsl`.
  - One instance per dirty view, 6 vertices.
  - `gl_Position = vec4(Tile.xy ± Tile.zw, 1, 1)`.
  - Bindings 0 and 1 stay declared.
- **The clear material:** `DepthCompare::Always`, depth write on, `CullMode::None`, bias 0.
- `Renderer::Draw(material, 6, dirty)`.
- z = w = 1 equals `k_DepthClearValue`.

**3. `CascadeUpdateInterval`**
- **The setting:** `uint32_t CascadeUpdateInterval = 1` in `Renderer3DShadowSettings` (`Renderer3D.h:162-196`), clamped to [1, 4]. At N = 1 no new code runs, so output is bit-identical.
- **Schedule (N > 1):** cascade 0 draws every frame. Cascade c ≥ 1 draws when `(frameIndex + c) % N == 0`.
- **Padding:** cascades c ≥ 1 are fitted with `rPad = ceil16(r·1.15)` (`:3880`). Snapping (`:3894-3898`) is unchanged.
- **Stored state:** `m_CascadeCache[c] = {ShadowTileData, ShadowViewData, lightDir bits, rPad, sliceEnd, resolution, key}`.
- **Reuse:** off its turn, a cascade reuses its stored tile and view only if all of these hold:
  - (a) light direction, `rPad`, `sliceEnd` and resolution are bit-equal;
  - (b) the tile cache still holds its key at that rect;
  - (c) the current slice sphere, projected by the stored view-projection, has `|xy| ≤ 1 − (NormalBias + 2)·texel`;
  - (d) the caster AABB corners project to z ≥ 0 and the sphere's far point to z ≤ 1.
- **Otherwise it draws.** `ShadowData.Tiles[c]` then holds the view-projection the tile was drawn with, so lit sampling, the blend band, probes and volumetrics stay consistent. `sliceEnd` and the cascade ends are unchanged.

**Invalidation (`m_ShadowCacheEpoch` is folded into every key)**
- Atlas create or resize (`:3698`, `:3705`): `++epoch` and `Reset`.
- `SetShadowSettings` changing anything other than `NormalBias`, `DebugCascades` or `CascadeUpdateInterval`: `++epoch`.
- `DestroyShadowMaterials`: `++epoch`.
- Shadow-shader hot reload: the epoch hashes the three shadow shaders' `GetGeneration()`.
- Covered by the keys and record sets, with no extra code:
  - layout and tier
  - scene changes
  - casters added or removed
  - visibility and groups
  - mesh and material ids
  - `BakeSerial`
  - light caster groups
  - culling and instancing toggles

**Probes and volumetrics:** they read the same `ShadowData` and atlas, so nothing changes for them. The F4 atlas viewer may show stale regions outside the layout, which is cosmetic; note it in the docs.

**ECS path**
- `DirectionalLight` (`Light.h:40`) and `DirectionalLightComponent` (`Components.h:250`) get `ShadowCascadeUpdateInterval = 0`.
- `LightSystem.cpp:265` passes it to `Renderer3D::SubmitLight`, which stores it beside `m_ShadowStrength` (`:2645-2649`).
- `SceneDebug.cpp:664` shows it.
- F4 gets a slider near `:407`.

**Stats and docs**
- `Renderer3D::Statistics` gets `ShadowViewsDrawn` and `ShadowTilesCached`.
- Docs:
  - `docs/shadows.md`: Tuning, How it works, and Limits
  - `.claude/reference/rendering.md`: "Shadows and probes"
  - `.claude/rules/shadows-post.md`: the atlas is no longer cleared whole every scene

**Tests (`test/src/Tests/Renderer/ShadowTest.cpp`)**
1. **Defaults:** every existing check is unchanged.
   - New check per mode: cache-off into A, then cache-on into B in the same frame. Require 0 px and `ShadowViewsDrawn == ShadowCascades`.
   - Re-run `--test=batch` and `--test=throughput --shadow`.
2. **Move one light:** in `budget`, turn one spot the frame after a warm frame.
   - Require 1 view drawn and 0 px against cache-off.
   - In `point`, nudge the light: require 6 views drawn.
3. **Mesh swap:** in `spot`, swap box for sphere at the same transform.
   - Require 1 view drawn, the shadow pixels changed, and 0 px against cache-off.
   - Repeat through the ECS with `MeshRendererComponent::Static`.
4. **Interval:** in `sun` at N = 4.
   - With a still camera, frames 1–4 are identical, with fewer views drawn.
   - A teleport redraws every cascade.
   - The cascade ends are equal.
5. **Unit test:** `test/UnitTests/src/ShadowTileCacheTests.cpp` covers eviction, `Reset`, and that the key sum doesn't depend on order.

**Implementer groups**
- **G1: Items 1 and 2, invalidation, stats and toggle.**
  - Files: `ShadowTileCache` (new), `Renderer3D.h/.cpp`, `StaticBatchData.h`, the shadow shader, `ImGuiDebugPanels.cpp`, the unit test, docs.
  - Done: `--test=shadow`, `--test=batch` and `--test=throughput --shadow` pass unchanged.
- **G2: Tests 1–3**, plus the Candlewick before/after measurement.
- **G3: The interval** (item 3), the ECS field, the F4 slider, test 4 and docs.
  - Done: N = 1 output is byte-equal to G2's.

## Phase 5: SH irradiance rotation on the CPU

**As built (2026-12-02, `feat/perf-sh-cpu-rotation` `2e948b73`):** the PBR shader no longer rotates each normal: a `ShRotate` compute pass (`EnvironmentBake.glsl`, `DE_ENV_SH_ROTATE`) turns the nine coefficients when the source or rotation changes, and a zero rotation is a plain copy; `EnvironmentLightingCopies` counts specular-cube copies only (`Renderer3D.h`, `docs/environment.md`). Env-0 diff 5/255 is fog/shaft/bloom amplification: with those off, max 1/255. Unit tests 294/294, ibl 29/29 on Vulkan, DX11, DX12.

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

**As built (2026-12-02, `feat/perf-parallel-animation` `462517ed`):** `Internal::Jobs` wraps Jolt's `JobSystemThreadPool` (O3): min chunk 8, chunk caps, 256-worker clamp, FatalError on a throwing body, serial fallback if `Init` throws, `sched_getaffinity` on Linux (not built here). Animator split into `PrepareEvaluate`/`EvaluatePrepared` with a binding cache (`BindingSlot` caches a `const ClipBinding*`; entries leave only via `InvalidateBindings`). AnimationSystem: pass A serial, pass B `ParallelFor`, serial below 80 animators (measured break-even; the design said 4), flush before root motion on a parented entity, join before events. `RunParallelEvaluateChecks`: 192 foxes plus socketed controller children under non-uniformly scaled parents, traced against an eager (master-order) run at 0, 1, 3 and hardware workers; deleting the flush fails it. `--anim-jobs=N` (restored on cleanup). anim 119/119 on Vulkan, DX11, DX12; unit tests 304/304. Release Vulkan `Scene::OnUpdate`: 256 foxes 0.44–0.51 → 0.14–0.155 ms, 1024 foxes 2.82 → 0.55 ms; 64 foxes serial either way (0.134 vs 0.158, ranges overlap).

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

### Phase 6 design (engine-designer, 2026-12-02, against `9d51f4c6`)

**Decisions taken in the run (owner said "go"; recorded for the PR's *Questions I answered myself*):**
- **Q1:** a separate process-wide pool now. Moving physics onto it becomes a follow-up issue.
- **Q2:** `Jobs` lives in `Core/`.
- **Q3:** `hw−1` workers, internal only, no public setting.
- **Q4:** the Animation Test crowd is the main measuring scene. The threshold stays 4 unless G3 timing says otherwise.
- **Q5:** no TSan premake config. Rely on the guard asserts and the stress compare.
- **Q6:** the binding cache lives in private `PlayingState`, not public `BlendPoint`.
- **Q7:** the pool is created lazily.

**1. Two-pass split (`AnimationSystem.cpp:232-301`)**

*Pass A* is serial and is the existing loop, in the same order:
- `EnsureAnimator`
- the disabled and inactive branch
- the culling decision
- `animator.Update(dt×Speed, false)`, always `false`
- ragdoll and root motion
- `RecordEvents`
- particle events
- event queueing

When `evaluate` is true, pass A also calls `Internal::AnimatorAccess::PrepareEvaluate(animator)` and pushes `&animator` onto `EventScratch::PendingEvaluate` (`AnimationSystem.h:62`).

*Pass B* goes after the loop (:301) and before the delivery loop (:303):
- `Internal::Jobs::ParallelFor(pending.size(), 4, …)` calls `AnimatorAccess::EvaluatePrepared` on each pending animator.
- `EvaluatePrepared` is the body of `Animator::Evaluate` (`Animator.cpp:1024-1056`) minus `SyncSkeleton`.
- `ParallelFor` returning is the join.

*Flush rule:* when root motion applies (:276) on an entity whose parent isn't null, run pass B over `pending` first, then clear it. Root motion there reads another animator's `m_Globals` through `WorldScale` → `SocketFrame` → `JointFrame`.

*Hazards:*
- **H1.** A `Bind` miss logs, and `BindRootMotion` has a static `s_Warned`. Fix: `PrepareEvaluate` pre-binds, so pass B never misses (Debug assert).
- **H2.** `SyncSkeleton` is skipped in pass B. Reloads happen only on the main thread, in `AssetManager::Update`.
- **H3.** The `state.Cursors` resize moves into `PrepareEvaluate`.
- **H4.** Skeleton, clip and parameter data are read-only during pass B (guard asserts).
- **H5.** The `Skeleton.cpp:74/90` log is unreachable; the logger is mutex-guarded anyway.
- **H6.** Per-animator scratch belongs to one job.
- **H7.** `ParallelFor` copies the caller's MXCSR into each chunk (`_mm_getcsr`/`_mm_setcsr`).
- **H8.** Everything that touches the registry or a static stays in pass A.

**2. `Internal::Jobs` (`src/DingoEngine/Core/Jobs.h/.cpp`; Jolt only in the `.cpp`; add to `ENGINE_INTERNAL` in `scripts/check-layers.py:31`)**

*Pool:* one process-wide `JPH::JobSystemThreadPool`.
- `JPH::RegisterDefaultAllocator()` (idempotent).
- Created lazily under a mutex with `Init(1024, 16, hw−1)`.
- The thread init function calls `CrashHandler::PrepareThread` and names the thread for Tracy.

*API:*
- `ParallelFor(count, serialBelow, fnptr(ctx, begin, end), ctx)`, plus a lambda template. No `std::function`.
- `GetWorkerCount()`
- `SetWorkerCount(n)`, where 0 means serial
- `InParallelRegion()`, a `thread_local`
- `Shutdown()`

*Running and waiting:*
- `ParallelFor` runs inline when `count < serialBelow`, when there are 0 workers, or when the call is nested.
- Otherwise it makes `min(count, 4×(workers+1))` contiguous chunks, adds one job per chunk to a barrier and calls `WaitForJobs`. Jolt's `BarrierImpl::Wait` helps on the calling thread; confirm this in the vendored source.

*Shutdown:* in `Application::Destroy`, after `Internal::ClearSceneServices()` (`Runtime/Application.cpp:326`), plus a static guard for processes with no `Application`.

**3. Binding cache**
- Private `PlayingState` (`Animator.h:347`) holds a `BindingCache` of `BindingSlot {ClipId, Epoch, const ClipBinding*}`. Its copy and move leave it EMPTY, so a copied `Animator` never points into another animator's map.
- `uint64_t m_BindingEpoch` is incremented at every `m_Bindings.clear()` (`SetSkeleton` :207, `SetRootMotionJoint` :214, `SyncSkeleton` :262).
- `BindCached` hits when the slot's binding is set and its `ClipId` and `Epoch` both match.
- `Sample` (:1096/:1109/:1116) passes the binding to `SampleClip`.
- `ClipMotion` (:1376) keeps its map probe.
- A clip reload gives the clip a new id, so its slot misses and re-binds.
- `src/DingoEngine/Graphics/AnimatorAccess.h` follows the `Renderer3DAccess` model and has a friend in `Animator.h`.
- One predicate, `LayerSampled(layer, i)`, is shared by `Evaluate` and `PrepareEvaluate`. It is factored out of :1036-1040.

**4. Determinism:** bit-identical for any thread count. There are no cross-animator reads in pass B, the flush rule covers the reorder, MXCSR is pinned and nothing is reduced across threads.

`AnimationTest::RunParallelEvaluateChecks`:
- 32 Foxes covering clip, Blend1D, a masked layer, a OneShot, XZ root motion, the retarget library and `ReduceWhenCulled`
- 120 fixed-dt frames at workers 0, 1, 3 and `hw−1`
- per frame, a `memcmp` of palettes, root-motion deltas and events against the 0-worker run

**5. Verification on Windows**
- Debug-ASan: `Dingo-UnitTests`, `--test=anim`, and the crowd at 256.
- Guard asserts `!Jobs::InParallelRegion()` in:
  - `Bind` (insert path), `BindRootMotion`
  - `Skeleton::Reinitialize`
  - `AnimationClip::Reinitialize`, `Clear`, `AddEvent`, `ClearEvents`
  - `Model::Reload`
- The stress compare runs 20 times.
- Release `--profile` adds the zones `AnimationSystem::PassA` and `AnimationSystem::Evaluate`.
- Crowd A/B at 16/64/256 in one binary, using a new test flag `--jobs=N`.
- Hearthvale `--perf` (5 animators) checks for no regression.

**6. Implementer groups**

**G1: Jobs + doctests**
- Counts {0,1,3,4,5,1000} × workers {0,1,2,hw−1}.
- A count below the threshold runs on the caller's thread.
- A nested call runs serially.
- Shutdown, then a new use, recreates the pool.
- The caller's MXCSR reaches the jobs.

**G2: Animator cache + AnimatorAccess + guards, still serial**
- `--test=anim` unchanged.
- Doxygen clean.

**G3: Two passes, flush rule, zones, `--jobs`, `RunParallelEvaluateChecks`, docs**
- Docs: `.claude/reference/rendering.md` "Animator" and `.claude/rules/animation.md`, which gets "pass B: no logging, registry or `Bind` miss".

## Phase 7: Batch buffer-write barriers

**As built (2026-12-02, `feat/perf-buffer-barriers` `7a616f3a`; owner chose to keep it):** `WriteBuffer` queues the restore barrier; `FlushBufferBarriers` runs before a same-buffer rewrite, `BeginDraw`, `Dispatch`, `CopyBuffer`, `ReadBack`, `Close` and `GetNvrhiHandle()`. Saving is D3D12-only (Vulkan has no `KHR_synchronization2`, so NVRHI still records one barrier per stage pair; D3D11 barriers are no-ops). No CPU change measured (`end_scene` 0.518 vs 0.525 ms). 20 cases: 1377 pass each on Vulkan, DX11, DX12, 0 VUID/sync.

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

**As built (2026-12-02): shelved by the owner after the gate.** G1 (CPU `LightClusterBinner`, `CameraData` 2240 B, toggles, Throughput `lights` mode) and G2 (shader bit loop sharing `AddLocalLight`; off/on 0 of 3,686,400 bytes differ on Vulkan, DX11, DX12) were built on `feat/perf-clustered-lights` and left uncommitted. Gate (Release, Vulkan, 2560x1440, 32 lights range 4, 6 interleaved rounds, Renderer3D GPU median): 0.257 → 0.248 ms with 8 shadow lights, 0.127 → 0.110 ms without, a 0.010–0.017 ms saving against the 0.1 ms gate. The 32-drawn-light budget leaves too little to skip; revisit only if the budget grows. G3, the LightingTest `clusterAbStep` and the Candlewick run were not done.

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

### Phase 8 design (engine-designer, 2026-12-02, against `9d51f4c6` + Phase 2 working tree)

*Anchors are repo-relative. Phase 8 doesn't touch `Shadows.glsl` or `docs/shadows.md`, so it branches from master (`feat/perf-clustered-lights`), not from Phase 2. CLAUDE.md stacks only when both phases rewrite the same code.*

**Expected gain is small.** Culling and binning before shading saves only the range tests that fail anyway. Lights that pass still shade and still take their shadow lookup. Estimate: about 0.05–0.2 ms on the 7900 XTX at 1440p, hence the G1 gate (Q4). **The output stays bit-identical:** the same lights run in the same order with the same arithmetic.

#### Decisions

These are the designer's recommendations, taken as the defaults for G1. The owner may override any of them.

- **Q1. Budget stays 32 drawn local lights** (`k_MaxLocalLights`, `MAX_LOCAL_LIGHTS`, `LocalShadows[32]`, `LocalScatter[8]`). "256-light scene" means 256 submitted and 32 drawn. Raising the cap changes the shader ABI and the shadow tables, so it becomes a separate issue for a minor release.
- **Q2. Toggle is internal only:** a `Renderer3DAccess` hook, an F4 checkbox and the engine flag `--light-clustering=auto|off|on`. There is no public setter, because the output is identical.
- **Q3. A backend that isn't bit-identical is a bug.** Fix it with plan B. If plan B fails too, use a D2-style tolerance on clustered-vs-flat only, never on flat-vs-master.
- **Q4. Gate after G1:** go on to G2 only if the measured upper bound is ≥ 0.1 ms on the 7900 XTX at 1440p, or ≥ 10% of `Renderer3D` on llvmpipe. Do the G3 inject loop only if Candlewick shows ≥ 0.1 ms there.
- **Q5. Grid:** separable bitmasks in the existing scene UBO, 32 columns × 18 rows × 32 depth slices. Not the froxel grid, which exists only with fog on, uses the fog's distances, and at 160×90×64 is far too fine for 32 lights. Not a storage-buffer grid.
- **Q6. No public `Statistics` fields.** Diagnostics go through `Renderer3DAccess` (applied this frame, average set bits per word).

#### What exists

- Step 1 (CPU light culling) is done. `ResolveSceneLights` frustum-culls with `Frustum::Intersects(position, range)` at `src/DingoEngine/Graphics/Renderer3D.cpp:3109-3118`, ranks the lights and fills at most 32 slots (`:3137-3195`), then sets `LightCounts.y` (`:3196`).
- What's left per pixel is the flat loop over up to 32 slots in `Renderer3D_Lit.glsl:89-108` and `Renderer3D_Pbr.glsl:223-241`.

#### Grid

- **Bitmasks of light slots, one `uint` per word:** 32 column words (NDC x), 18 row words (NDC y), 32 slice words.
  - Per fragment: `Col[tx] & Row[ty] & Slice[s] & countMask`.
  - There is no per-cluster cap and no overflow path.
- **Tiles are in the NDC of the uploaded `ViewProjection`, not pixels.** That makes them independent of the viewport and target size, the editor viewport, private renderers, the Vulkan y-flip and the clip conventions.
- **Slices are exponential in view depth `w = dot(VP.row3, p)`.**
  - `zLast` = the max of `d + e` over the drawn lights.
  - `zFirst` = min(max(min(`d - e`), `zLast/1024`, 1e-3), `zLast/2`).
  - No camera near or far plane is needed; `BeginSceneInternal` (`:602-655`) knows neither.
  - `w < zFirst` clamps to slice 0, and `w` beyond `zLast` clamps to slice 31.

#### Binning (CPU only: no compute, no UAVs, no barriers)

- **New internal pure class** `Dingo::Internal::LightClusterBinner` in `src/DingoEngine/Graphics/LightClusters.h/.cpp`, with no RHI dependency and unit-tested.
  - Input: the `viewProjection` plus the slot positions and ranges already in `m_CameraData.LocalLights[0..count)`.
  - Output: a `vec4` of params plus 82 words.
- **Columns.** Boundary k sits at `x_k = -1 + 2k/32`. Its plane is `row0 - x_k*row3`, normalised by `|plane.xyz|`.
  - Column j is touched unless `s_j < -(r+pad)` or `s_{j+1} > r+pad`.
  - Column 0 has no lower test and column 31 no upper test, because off-screen and guard-band fragments clamp into the edge columns.
  - Rows are the same with `row1`.
- **Slices.** `d = dot(row3.xyz, c) + row3.w` and `e = r*|row3.xyz|`. The range runs from slice(`d-e-pad`) to slice(`d+e+pad`), using the same float formula as the shader.
- **Safety margins.**
  - Widen every range by one bin on each side, clamped to the grid.
  - `pad = 1e-3 * (r + |d|)`.
  - A sphere that reaches the camera plane (`d - e <= pad`), or any non-finite input, sets the light's bit in every word.
- **Clustering is off for the frame (`LightClusterParams.x = 0`)** when any of these hold:
  - an orthographic camera (`perspective` flag at `:683`)
  - `LightCounts.y < k_LightClusterMinLights` (starts at 8, tuned in G3)
  - mode Off
  - `zLast <= 0` or non-finite
- **Call site.** Run it immediately before `Renderer::Upload(m_SceneUniformBuffer, …)` at `Renderer3D.cpp:722`, in Tracy zone `Renderer3D::BinLocalLights`.
  - The last writes to `LocalLights` and `LightCounts` (`:3078`, `:3101`, `:3186`, `:3196`) all come before `:722`.
  - Cost: at most 32 × ~85 tests, a few µs.
  - Reset `LightClusterParams` in `ClearSceneLights` (`:3072-3090`).
- **Invariant:** the masks are valid only for the `ViewProjection` in the same upload. Any future re-upload with another `ViewProjection` must re-bin or set `.x = 0`. Record this in `.claude/reference/rendering.md`.

#### Storage and layout (append-only std140)

- **`CameraData`** (`include/DingoEngine/Graphics/Renderer3D.h:921-939`) gets two fields after `VolumeGrid`:
  - `glm::vec4 LightClusterParams` @1888: x = clustered, y = `1/zFirst`, z = `32/log2(zLast/zFirst)`.
  - `glm::uvec4 LightClusterMasks[21]` @1904: words 0–31 columns, 32–49 rows, 50–81 slices, 82–83 zero.
  - New size 2240 B. Update the static_asserts at `:940-947` (size plus offsetof 1888 and 1904). The frozen 96 B prefix is unchanged.
- **Shader mirror** at the end of the `CameraData` block in `src/DingoEngine/Graphics/Shaders/Renderer3DCamera.glsl:33-48`.
  - Add `#define DE_LIGHT_COLUMNS 32`, `DE_LIGHT_ROWS 18` and `DE_LIGHT_SLICES 32` next to `MAX_LOCAL_LIGHTS` (`:5`).
  - Matching `static constexpr` values go in `LightClusters.h`.
- **Nothing new to bind or track.**
  - The data rides the existing volatile UBO (`m_SceneUniformBuffer`, `:386-388`), which is already bound at b0 everywhere (`Material.cpp:437`, `Renderer3DVolumetrics.cpp:297`, `:613`).
  - No new binding, resource, barrier or state, and no `Material` key change.
  - No `EngineShaders.cpp` change, since there is no new include.
- **Backends and compatibility.**
  - 2240 B is far below D3D11's 64 KB.
  - A `uvec4` array has a 16 B stride in both std140 and HLSL packing.
  - Custom shaders that declare the old 1888 B block keep working.

#### Shaders

1. **In `Renderer3DCamera.glsl`, add `uint DE_LightClusterWord(int w)`.** It reads `LightClusterMasks[w >> 2]` with an explicit `.x/.y/.z/.w` select, which avoids FXC's dynamic component indexing.
2. **Also add `uint DE_LocalLightMask(vec3 world, int count)`.**
   - `countMask = count >= 32 ? 0xFFFFFFFFu : (1u << uint(count)) - 1u`.
   - Return `countMask` when `!(LightClusterParams.x > 0.5)` or `!(clip.w > 0.0)`.
   - Compute `tx`, `ty` and the slice index `floor(log2(clip.w*y)*z)`. Clamp each in float, convert to int, and clamp again, so a NaN can't index out of range.
   - Return `Col & Row & Slice & countMask`.
3. **`Renderer3D_Lit.glsl:89-108`:** move the loop body verbatim into `DE_AddLocalLight(int i, …, inout lighting, inout specular)`, with `continue` becoming `return`. Keep the range test and the `LocalLightShadow(i, …)` call.
   - Branch on the uniform `LightClusterParams.x > 0.5`. The clustered branch runs `while (m != 0u) { int i = findLSB(m); m &= m - 1u; DE_AddLocalLight(i, …); }`; otherwise the original `for` loop.
4. **`Renderer3D_Pbr.glsl:223-241`:** the same change. The ambient-floor `max` stays after both branches.
5. **Forward and translucent passes need nothing extra.** Instanced, skinned (`:810`, `:2531-2534`) and translucent (`:814`, `:1999-2002`) draws use the same fragment stages, and with no prepass the translucent masks are correct. Particles, `Shadows.glsl` and custom materials are untouched.
6. **G3, only if Q4 allows:** `VolumetricInject.glsl:126-145` uses `DE_LocalLightMask(froxelWorld, int(Intensities.w))` the same way.

#### Accumulation order (O1)

- **Flat path:** i = 0..count-1, skip when the range test fails, otherwise add the light.
- **Clustered path:** the same body runs per set bit, in ascending order.
- **Why the outputs match:**
  - The binner is conservative, so the mask has every slot that passes `distanceSquared < rangeSquared`.
  - Extra bits hit the same `return` as the flat `continue`.
  - So both paths run the same adds, in the same order, with the same operands and shadow lookups.
- **Risk:** a driver (FMA contraction) or FXC could compile the two inlined copies differently.
- **Plan B:** one bit loop for both modes, with mask = `countMask` when flat. Then only the mask data can differ, and flat-vs-master is re-checked by capture.
- **Plan C:** the Q3 tolerance.

#### Toggles

- `enum class LightClusterMode { Auto, Off, On }` in `Internal`. On ignores the threshold, but orthographic cameras and count 0 stay flat.
- **`Renderer3DAccess`** (`src/DingoEngine/Graphics/Renderer3DAccess.h:11-48`):
  - `SetLightClusterMode(Renderer3D&, LightClusterMode)`
  - `GetLightClusterInfo(const Renderer3D&) -> { bool Applied; float AvgBitsPerWord; }`
- **F4 checkbox** "Cluster local lights" in `src/DingoEngine/Runtime/ImGuiDebugPanels.cpp`, next to Culling (`:344`) and Instancing (`:356`).
- **Flag `--light-clustering=`:** parsed next to `--vulkan-validation` (`src/DingoEngine/Runtime/Application.cpp:237`) and applied after `m_Renderer3D` is created (`:254`).

#### Tests

- **`test/UnitTests/src/LightClusterTests.cpp`**, modelled on `ShadowAtlasTests.cpp`.
  - `LightClusters.h` exposes a `Locate(params, viewProjection, point)` float mirror of `DE_LocalLightMask`, with a comment saying the two must match.
  - Seeded random cameras and lights, 10k points per sphere that pass the range test, and every one must have its bit set.
  - Edge cases: a sphere through the camera plane gets all bits, a light behind the camera, a sphere on a boundary, a single light, 32 lights (the `countMask` shift), NaN, and orthographic giving `.x = 0`.
- **Throughput mode `lights`** (`test/src/Tests/Scene/ThroughputTest.h:62`, parse `ThroughputTest.cpp:324`, radio button `:1497`).
  - Mixed layout plus `--lights=N` (default 256), `--light-range=R` and `--light-shadows=K` (default 8), with lights placed like the shadow setup (`:452-468`).
  - `--check` renders the first frame Off then On and requires 0 bytes different. It follows the culling A/B pattern (`:735-790`) and asserts `Applied` and `AvgBitsPerWord < 32`.
  - The readback must catch 1-ULP differences. If the lit output reaches readback through an 8-bit or 16F target, add an `RGBA32F` private target.
- **LightingTest `clusterAbStep(name, setup)`** in `test/src/Tests/Renderer/LightingTest.cpp`. Steps are built in `BuildCheckSteps` at `:174`, like `probeStep` at `:517-535`, with the private renderers at `:722-723`.
  - Each step renders Off and On to RGBA32F and requires 0 bytes different plus `Applied`.
  - Cases:
    - points and spots
    - `overbudget`
    - the camera inside a range
    - a light just behind the camera
    - a light grazing the ground
    - all 32 shadowed
    - PBR spheres
    - a translucent quad
  - An orthographic step asserts `Applied == false`.

#### Measurement

- Release, vsync off, median frame. Add no new GPU timer, because `k_MaxQueriesPerFrame = 32` already overflows. Use `Renderer3D` minus its nested timers.
- **G1 gate (upper bound):** `--throughput=lights --lights=32 --light-range=0.01 --perf` against `--lights=0 --perf` at 1440p. Also `--lights=256` with real ranges, Off vs On.
- **Showcase:** `examples/Candlewick --room=2 --all-lit --freeze --perf --no-vsync`, with `--light-clustering=off` and then `=on`.

#### Docs

- **`docs/lighting.md`:**
  - the CameraData table (`:477-515`): new rows and the 2240 size
  - the "Cost… no tiling" limit (`:562-563`)
  - that custom shaders may call `DE_LocalLightMask`
- **`docs/performance.md`:** Lights (`:53`) and the flag (`:414`, `:468`).
- **`docs/volumetrics.md:273`:** the size.
- **`.claude/reference/rendering.md`:** binning, the `ViewProjection` invariant, the accumulation-order rule, and 1888 → 2240.
- **The engine flag list:** grep `docs/` for `--vulkan-validation`.

#### Groups

- **G1: binner, layout, toggles, gate.**
  1. `LightClusters.h/.cpp` and its unit tests.
  2. The `CameraData` fields and asserts in C++ and GLSL (fields only).
  3. The binner call and the reset.
  4. Access hooks, F4 checkbox and flag.
  5. The Throughput `lights` mode without the A/B.
  6. Gate numbers in As built.
  - Check: unit tests, and the existing `--check` suites pass unchanged.
- **G2: shaders and A/B checks.** The lit and PBR changes, `DE_LocalLightMask`, the Throughput and LightingTest A/Bs. Check: 0 bytes different on every A/B, `Applied` asserted, no `VUID-`.
- **G3: tune, optional inject, docs, numbers.** Tune `k_LightClusterMinLights` and the grid, do the inject loop only if Q4 allows, update docs and reference, and record before and after numbers.

#### Shared files with parallel phases

- **`Renderer3D.h/.cpp` (Phase 4):** Phase 4 touches `Statistics`, `DrawShadowPass` `:4071`, static submission `:1158-1171` and `ShadowSettings`. Phase 8 touches `CameraData`, `EndScene` near `:722`, `ClearSceneLights` and private members.
- **`Renderer3DAccess.h` and `ImGuiDebugPanels.cpp` (Phase 4):** both phases add hooks and checkboxes there.
- **`Application.cpp` (Phase 6):** Phase 6 is at `:326`; Phase 8 is at `:237` and `:254`.
- **`.claude/reference/rendering.md`:** different sections per phase.
- **`ThroughputTest.cpp` (Phase 4):** Phase 8 adds a new mode.

#### Needs testing on a real GPU

1. The FXC compile of `findLSB` → `firstbitlow`, the bit loop and the `uvec4` cbuffer array.
2. The 0-byte A/Bs on all 3 APIs.
3. Flat-vs-master at 0 px per API.
4. The gate and timings on the 7900 XTX at 1440p.
5. Clean validation and the D3D12 debug layer with the 2240 B volatile UBO.


## Phase 9: Deterministic script order

**As built (2026-12-02, `feat/perf-script-order` `d944e2c4`):** scripts run in EnTT index order; a recycled index takes its old slot (O4). `Attach` dedupes; mid-iteration attaches go to a second sorted run (binary search in `FindSlot`, `inplace_merge` in `Compact`) and first run next frame, so a nested `ForEach` no longer sees them. 7 new test cases; unit tests 296/296; fixed 17, hierarchy 94, anim 117 on Vulkan, DX11, DX12.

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
