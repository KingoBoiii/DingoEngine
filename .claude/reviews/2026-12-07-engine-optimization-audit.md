**Status**: report only (read-only audit against master as on branch `v1.5.0` at `29b0af93`). No code changed. Top 5 filed as issues #397 (H1), #398 (H2), #399 (H3, H4, M5, L6), #400 (M2, M3), #401 (M6) and #402 (M1).

# Engine optimisation audit — 2026-12-07

## How this was done

Seven read-only passes, one per area: renderer GPU paths and application loop/threading (`engine-reviewer`, Opus); Scene/ECS + physics sync, animation, assets/VFS/pack + audio, DingoUI/ImGui/2D, memory + build time (`code-explorer`, Haiku). The orchestrating session then re-read the top claims in code. Findings marked **(verified)** were re-read by the orchestrator; the rest are agent findings with `file:line` the agent checked.

**Nothing here was measured.** Every gain is an estimate. The owner reads "ms slower" as a regression, so each gain is phrased as old-vs-new cost on the same scene. Findings marked **GPU capture** need a Tracy `--profile` build, the F8 split, RenderDoc/RGP or a validation run on the owner's Windows machine (RX 7900 XTX, Vulkan/DX11/DX12) before any plan commits to them.

Coverage gaps: the Haiku passes were spot-checks, not full reads. Not covered: Box2D internals, Jolt step internals, the full RagdollSystem, SceneSerializer's worst case, the font/MSDF atlas, Texture mip generation, blend-tree/IK/retarget internals.

Effort: **S** ≤ half a day, **M** 1–3 days, **L** a milestone phase or more.

---

## High payoff

### H1. Vulkan + VSync idles the present queue after every present (verified)
- **Where:** `src/DingoEngine/Graphics/NVRHI/Vulkan/VulkanSwapChain.cpp:466-469` — `if (m_Params.VSync) m_PresentQueue.waitIdle();` (inherited from the donut sample, `21fb6a2e`, 2025-07).
- **Why:** the render thread can't report frame N consumed until the GPU has finished it, and `Renderer::BeginFrame` (`Renderer.cpp:256`) blocks on that. With VSync on (the default), CPU and GPU run one after the other: frame ≈ CPU + GPU instead of max(CPU, GPU). The 3-fence ring already bounds frames in flight. D3D12 waits per buffer (`DirectX12SwapChain.cpp:182-190`) and doesn't serialise this way.
- **Gain:** up to min(CPU, GPU) ms per frame on Vulkan with VSync on (estimate). A 9 + 9 ms frame can miss 60 Hz today and hit it after. VSync-off throughput numbers are unaffected, which is why earlier perf gates didn't see it.
- **Risk:** medium — one more frame of latency; resize/minimise/swap-chain recreate must still idle the device themselves (`:665` already does). Interacts with the frame-generation plan's present control.
- **Effort:** S. **GPU capture:** yes (F8 WaitMs before/after, Vulkan VSync on).

### H2. Shadow casters are vertex-shaded for every dirty view, reached or not (verified)
- **Where:** `src/DingoEngine/Graphics/Renderer3D.cpp:4454-4455` (static), `:4479-4480` (skinned), `:4511-4577` (DrawShadowLayer); `Shaders/Renderer3D_Shadow.glsl:56-79` rejects foreign views with `gl_ClipDistance[0] = -1`.
- **Why:** each chunk is drawn with `instanceCount = m_DrawViewCount`, so every caster vertex is transformed once per dirty view (cascades + 6 faces × local shadow lights). The tile cache skips clean views but not this.
- **Fix:** the CPU already knows which views a chunk reaches; pass a compact view-index list (small buffer + base in push constants) and draw only those instances.
- **Gain:** GPU, estimate 0.1–0.5 ms in scenes with dirty local shadow lights; ~0 with sun-only.
- **Risk:** medium — tile-cache dirty/key logic must stay exact or tiles go stale; the cache byte-identity checks (`RunCacheChecks`) cover it.
- **Effort:** M. **GPU capture:** yes. *This is the perf pass's "per-caster view range", deferred to an issue that was never filed — see "Already tracked".*

### H3. Material UBO uploads mid-pass end the Vulkan render pass (verified)
- **Where:** `src/DingoEngine/Graphics/Renderer.cpp:827-832` (PrepareMaterial uploads the volatile UBO on a material's first bind in a frame); same pattern at `Renderer3D.cpp:1748`, `:2523`, `include/DingoEngine/Graphics/Renderer2D.h:358`. NVRHI Vulkan `writeBuffer` calls `endRenderPass()` unconditionally (`vendor/nvrhi/src/vulkan/vulkan-buffer.cpp:444`).
- **Why:** each distinct material's first draw in a frame ends and restarts the render pass, with its load/store ops.
- **Fix:** before the first draw, walk the chunk/skinned/translucent draw lists and upload every UBO the scene will bind (still written in the frame it binds, so the volatile rule holds).
- **Gain:** GPU + driver, Vulkan only, estimate 0.02–0.2 ms scaling with material count.
- **Risk:** low–medium — a material bound but missed by the pre-walk gets no write that frame (validation catches it).
- **Effort:** S–M. **GPU capture:** yes (render-pass count in RenderDoc/RGP).

### H4. ~20 linear string lookups plus a hash per draw in `Material::GetOrCreateRenderPass` (verified)
- **Where:** `src/DingoEngine/Graphics/Material.cpp:450-484` → `Shader.cpp:38` `FindBinding` (linear string compare over a vector); `MakeCacheKey` `Material.cpp:24-69`; 8+ MaterialAccess setters per draw at `Renderer3D.cpp:814-821`.
- **Fix:** cache binding slot indices per shader generation; memo the last key so unchanged resources skip the hash.
- **Gain:** CPU, estimate 0.05–0.2 ms at a few hundred draws.
- **Risk:** low if shader generation and swap-chain checks (`Material.cpp:429-446`) still invalidate.
- **Effort:** S. **GPU capture:** no (Tracy on any machine).

### H5. CPU-transformed arena is fully re-uploaded every frame
- **Where:** `Renderer3D.cpp:1797-1805` (non-volatile `writeBuffer` of arena VB/IB each scene: memcpy into the upload ring + a GPU copy), `:1598-1599` (CPU index rebasing), `:1659-1670` (52-byte vertex with RGBA32F colour).
- **Fix (any subset):** baseVertex instead of CPU rebasing; RGBA8/RGBA16F colour or colour in the object record; skip re-transforming unchanged static submissions; persistently mapped per-frame ring bound directly as VB.
- **Gain:** CPU + bandwidth, estimate 0.1–0.5 ms CPU in large dynamic-submission scenes.
- **Risk:** medium — colour quantisation must keep 0 px diffs; the ring must not overwrite in-flight data.
- **Effort:** M. **GPU capture:** yes.

### H6. Opaque overdraw: no depth prepass and no front-to-back order
- **Where:** lit loop `Renderer3D.cpp:805-848` draws in slot/material order; heavy fragment shader `Shaders/Renderer3D_Pbr.glsl:191-290` (5 material fetches, IBL, GI, PCSS, light loops `:249-275`).
- **Fix:** coarse front-to-back sort of opaque chunks, or an optional depth prepass reusing the shadow shader's `precise` ProjectPosition with an Equal/LessEqual lit pass.
- **Gain:** GPU, estimate 0.2–1 ms in overdraw-heavy scenes (Hearthvale, Dustlight interiors); ~0 in sparse ones.
- **Risk:** medium–high — draw order is load-bearing for the 0 px gates and the LessEqual depth-tie flake (#224).
- **Effort:** M–L. **GPU capture:** yes (overdraw view). Measure first: this is the one most likely to be big *or* nothing.

---

## Medium payoff

### M1. Input is polled before the BeginFrame wait
- **Where:** `src/DingoEngine/Runtime/Application.cpp:560-578` (Input::Update, glfwPollEvents) runs before `:603-606` (BeginFrame blocks on the render thread's Present + Acquire).
- **Gain:** input latency down by WaitMs, estimate 5–15 ms at 60 Hz VSync; no throughput change.
- **Fix:** split BeginFrame into wait-for-consumed and begin; wait before polling on the update path only.
- **Risk:** low–medium (paused/minimised paths keep their pattern). **Effort:** S. **GPU capture:** yes (latency/WaitMs).

### M2. Every 3D physics world owns a Jolt thread pool and a 32 MB temp allocator (verified)
- **Where:** `src/DingoEngine/Physics/3D/JoltPhysics/JoltPhysics3DData.h:303-307`; rebuilt on every `PhysicsSync::Start/Stop` (`Scene/Systems/PhysicsSync.cpp:87,127-128`). Uses raw `hardware_concurrency()`, unlike `Jobs::HardwareThreads` (`Core/Jobs.cpp:216-217`).
- **Why:** two live scenes = 2 × (hw−1) physics threads + the engine pool's hw−1; each scene start spawns/joins threads and allocates 32 MB.
- **Fix:** let worlds share the engine job pool (it is already a `JPH::JobSystemThreadPool`); raise `k_MaxJobs`/`k_MaxBarriers` (`Jobs.cpp:39,42`) to cover `cMaxPhysicsJobs`/`cMaxPhysicsBarriers`; optionally one shared temp allocator (steps are serial).
- **Gain:** ~32 MB and hw−1 threads per extra world; scene start/stop estimate 1–5 ms faster on a 32-thread CPU.
- **Risk:** medium — `Jobs::SetWorkerCount`/`DropPool` must never tear the pool down under a live world. **Effort:** M. **GPU capture:** no (thread count + scene start time on any machine).

### M3. Physics write-back touches sleeping bodies; other read paths take the locking interface (verified)
- **Where:** `Scene/Systems/PhysicsSync.cpp:193-219` reads and writes every non-static body each step plus a `HierarchySystem::GetParent` per body. `JoltPhysics3D.cpp:764-780` `GetPosition`/`GetRotation` use the locking `GetBodyInterface()` and are called in pairs from `RagdollSystem.cpp:837-838,878,892-893,927-928,939-940,981-982`, `PhysicsInterpolation.cpp:85-86,103`, `AnimationSystem.cpp:159-160`; `GetPositionAndRotation` (`:782-795`) already does one NoLock read.
- **Fix:** walk `PhysicsSystem::GetActiveBodies` (or skip `!IsActive`); switch callers outside Step to `GetPositionAndRotation`.
- **Gain:** CPU, estimate 0.2–0.5 ms per ~5k mostly-asleep bodies; halves body-lock operations in ragdoll/interpolation loops. Nothing in small scenes.
- **Risk:** medium — today the write-back silently reverts a script's edit to a sleeping body's Transform3D every frame; keep or document that. **Effort:** S–M. **GPU capture:** no.

### M4. One asset worker thread; finishing results has no per-frame budget
- **Where:** `src/DingoEngine/Asset/AssetManager.cpp:824-870,1070` (single `data.Worker`); `:1514-1520` finalises every ready result (GPU uploads included) in one frame; `:1501-1512` main-thread fallback queue.
- **Gain:** load time estimate 2–6× shorter on texture/model-heavy loads; fewer one-frame upload spikes while streaming.
- **Fix:** N workers (or ParallelFor over thread-safe decoders); cap FinalizeResult by count or bytes per frame.
- **Risk:** medium — decoder thread safety (assimp per importer OK; check font cache and audio decode), result ordering. **Effort:** M. **GPU capture:** yes (load-time and hitch captures).

### M5. Per-draw state reset and storage-state checks in the NVRHI command list
- **Where:** `src/DingoEngine/Graphics/NVRHI/NvrhiCommandList.cpp:318-321` (SetPipeline resets all of `m_GraphicsState` and zero-fills push constants), `:449,532-554` (RequireStorageStates per storage item per draw), `Renderer.cpp:838` (always copies `k_MaxPushConstantSize`).
- **Fix:** skip RequireStorageStates when nothing wrote since the last draw in the same pass; copy only the shader's push-constant size; don't rebuild GraphicsState when pipeline and sets are unchanged.
- **Gain:** CPU, estimate 0.02–0.1 ms. **Risk:** medium — a missed transition is a validation error. **Effort:** S. **GPU capture:** yes (validation on all three backends).

### M6. Frame delta is a float subtraction of time-since-start (verified)
- **Where:** `src/DingoEngine/Core/Timer.cpp:14-19` (float seconds from `high_resolution_clock`), `Application.cpp:551-553` (`m_DeltaTime = time - m_LastFrameTime`).
- **Why:** float resolution near 3600 s is ~0.24 ms, ~1 ms after ~4.5 h, so delta jitters by that much in soaks and long sessions, feeding animation, fixed-step counts and interpolation. On libstdc++ `high_resolution_clock` is `system_clock` (not steady), so a clock change can produce a negative or huge delta. The headless loop already uses `steady_clock` (`Application.cpp:466`).
- **Fix:** keep `steady_clock::time_point`s, compute the delta in double, narrow to float.
- **Gain:** correctness/smoothness; no CPU cost. **Risk:** low. **Effort:** S. **GPU capture:** no.

### M7. Audio: every clip fully decoded; a new `ma_sound` per play
- **Where:** `src/DingoEngine/Audio/MiniAudio/MiniAudioEngine.cpp:326-331` (`MA_SOUND_FLAG_DECODE` for every clip, needed by `ma_sound_init_copy`); `:397-420` (`new ma_sound()` + `ma_sound_init_copy` per Play/PlayOneShot).
- **Gain:** memory — a 3-minute stereo 48 kHz track is ~66 MB as f32 (estimate); removes per-play heap + init for bursty SFX.
- **Fix:** a streaming path (`MA_SOUND_FLAG_STREAM`, no copy) for music/ambience; pool `ma_sound` objects per clip.
- **Risk:** medium — changes the instancing model and slot/handle generations. **Effort:** M (pool) / M–L (streaming). **GPU capture:** no.

### M8. Post chain pass count: bloom is 11 raster passes, AO is 4 + a depth copy
- **Where:** `src/DingoEngine/Graphics/PostProcess.cpp:711-739` (6 down, 5 up); `:588-620` (R32F CopyDepth), `:622-665` (sample, 2 blurs, apply), `glm::inverse(projection)` every frame.
- **Fix:** single-pass compute downsample for bloom; one shared-memory compute blur for AO; sample D32 directly when not MSAA; cache the inverse projection.
- **Gain:** GPU, estimate 0.05–0.1 ms (bloom) + 0.03–0.08 ms (AO), mostly pass setup and barriers on small mips.
- **Risk:** medium — must stay bit-identical on D3D11. **Effort:** M each. **GPU capture:** yes.

### M9. Skin palettes: mat4 per joint, uploaded every frame even when the pose didn't change
- **Where:** `src/DingoEngine/Graphics/Skeleton.cpp:88-106` (ComputeSkinningPalette), `Animator.cpp:1121-1122`, the skin arena upload in Renderer3D, `Shaders/Skinning.glsl:33` (PaletteMatrix).
- **Fix:** 3×4 palette (halves upload; shader + arena layout change together); skip upload for animators whose pose version is unchanged (paused, offscreen-but-drawn).
- **Gain:** CPU copy + bus, estimate proportional to skinned instances (up to 1024 × 128 × 64 B today). **Risk:** low–medium. **Effort:** M. **GPU capture:** yes.

### M10. Logging is synchronous, console at trace in every config
- **Where:** `src/DingoEngine/Log.cpp:435-455` — one shared `dist_sink<std::mutex>`, console + file on the calling thread, both loggers `set_level(trace)`, `flush_on(warn)`.
- **Gain:** avoids pathological stalls (a per-frame warning = console write + file flush on the main thread, estimate 0.1–1 ms on Windows); nothing in a clean run.
- **Fix:** console sink at info in Release; spdlog async logger for the file; a once/rate-limited warn macro for per-frame paths.
- **Risk:** low — crash handling must still flush warn+ (`TryLogFatal`, `ShutdownLog`). **Effort:** S–M. **GPU capture:** no.

---

## Low payoff

Grouped by area. All S unless noted; none needs a GPU capture unless marked.

**Renderer**
- **L1.** Depth-restore pass reads/writes full-res colour just to write depth: `PostProcess.cpp:1515-1543`, `NvrhiPipeline.cpp:62` hard-codes `ColorMask::All`, `PostDepthCopy.glsl` writes `vec4(1)` under Multiply blend. Add a colour write mask (or CopyTexture for same-size non-MSAA D32). GPU estimate 0.02–0.05 ms at 1440p. GPU capture.
- **L2.** Auto-exposure readback creates a staging buffer every 4th frame: `PostProcess.cpp:424-434` → `NvrhiGraphicsBuffer.cpp:215-220`. Persistent ring per frame in flight. Removes a possible hitch source.
- **L3.** `PbrAmbient` fetches the specular cube + BRDF LUT and evaluates SH even with the environment off (`Renderer3D_Pbr.glsl:132-135,142`, deliberate for bit-identity). Uniform branch on `EnvironmentParams.x` if the 0 px gates allow. GPU capture.
- **L4.** Froxel inject looks up GI ambient even when `coefAmbient` is 0 (`VolumetricInject.glsl:143`). Guard with `any(greaterThan(...))`. GPU capture.
- **L5.** Renderer2D: RGBA32F vertex colour (`Renderer2D.cpp:733-768`), mid-pass vertex upload per flush (`Renderer2D.h:358`, same Vulkan pass break as H3), `textureSize` per text fragment (`Renderer2D.cpp:181`). When consecutive quad batches use different texture sets, the one cached binding set per pass is invalidated and rebuilt each flush (`NvrhiRenderPass.cpp:59-75,167`) — a small binding-set cache keyed by slot contents would avoid it. UI-heavy scenes only. GPU capture.
- **L6.** Small frame-path allocations: `NvrhiGraphicsBuffer.cpp:133` (Write scratch vector), `NvrhiCommandList.cpp:191` (CopyTexture vector), `:130-141` (linear find over pending barriers), `PostProcess.cpp:1545-1548` (TargetBytes recomputed each End), `Renderer3D.cpp:1173,1935,1938` (`shadowSlots`, `casterRuns`, `groups` locals without reuse), `:1618-1620` (translucent vectors grow by insert). Member scratch buffers. Code health + microseconds.

**Loop and threading**
- **L7.** Engine job pool is created lazily on the first frame with ≥80 animators (`Core/Jobs.cpp:120-154,178-179`, from `AnimationSystem.cpp:247`): a one-off hitch, estimate 1–5 ms. Warm it at the end of `Application::Initialize`. Static chunking (`Jobs.cpp:37,41`) also balances poorly across very different bone counts, and parented root-motion children (`AnimationSystem.cpp:311-312`) split pass B into many small serial dispatches.
- **L8.** Start-up initialises graphics then audio serially (`Application.cpp:265-288`, `:296-297`). Init audio on a thread before `GraphicsContext::Create`, join before `SetSceneServices`. Start-up estimate 20–150 ms shorter. Risk low–medium (log ordering). S–M.
- **L9.** Per-event/per-frame small allocations: `Application.cpp:440` copies the layer vector per window/input event; `Renderer.cpp:339-342` and `Events/EventQueue.cpp:88-104` swap away capacity; `NvrhiGpuTimers.cpp:92-93` two vectors per frame + linear string compare per timer Begin (`:57-63`).
- **L10.** Structural: main and render thread barely overlap (one command list, one acquire point; `Renderer.cpp:39,256,584-590`). Double-buffered command lists + always-offscreen composite would hide Execute + Present (F8 RenderThreadMs, estimate 0.5–3 ms) with VSync off. **Risk high** (breaks the "render thread parked during OnUpdate" contract uploads, GC and reloads rely on), **effort L**. Listed for the record; do H1 and M1 first, and fold it into the frame-generation plan's present work if ever.

**Scene / physics**
- **L11.** `PhysicsSync.cpp:149,153,164`: `view.get<RigidBody2DRuntime>` twice per entity in the 2D write-back. Code health.
- **L12.** `PhysicsSync.cpp:182-185`: SyncConstraints, ragdoll Sync, ancestor filters, kinematic children each run a view every fixed step; bodies not read — confirm they early-out on empty pools.
- **L13.** `Scene.cpp:536-543`: each fixed-step system's `std::function` is copied per step (deliberate, for reallocation safety); index-stable storage would avoid it if captures are non-trivial. Risk medium (re-entrancy).
- **L14.** `SceneDebug.cpp:341-416,506-513` (CollectScenes, CollectGIVolumes): confirm they only run while the debug panel is open.

**Animation**
- **L15.** `Animator.cpp:1046-1061` PrepareState runs for every state every frame, including fully faded-out ones.
- **L16.** Global composition as full mat4 products (`Animator.cpp:1540`, `Skeleton.cpp:84`); TRS composition would save multiplies (estimate <5% of evaluate). Risk medium (ragdoll blend needs mat4 globals). L.
- **L17.** slerp per channel per joint (`Animator.cpp:51`); nlerp for small steps would change bit-exact output (needs the RunParallelEvaluateChecks tolerance). <3% estimate.

**Assets, VFS, audio**
- **L18.** `PackReader::Find` (`Asset/Pack/PackReader.cpp:185`) builds a folded-case `std::string` per lookup; lookup itself is already a hash map. Heterogeneous lookup would drop the allocation.
- **L19.** Whole-file reads into `std::optional<std::vector<uint8_t>>` (`AssetManager.cpp:203`, `PackReader.cpp:200-238`) and a possible extra copy downstream (not verified) — peak memory on large assets.
- **L20.** `MiniAudioEngine.cpp:292-311` reaps by scanning every slot each frame; negligible at current slot counts.
- **L21.** Hot reload: with `HotReloadInterval` 0 it does up to 64 stat() calls per frame (`AssetManager.cpp:912-951`); off by default.

**UI**
- **L22.** `UI/DingoUI/DingoUIWidgets.cpp:371`: `std::format` → new string per slider per frame; `:485-647` TextField re-measures text every edit frame.
- **L23.** `UI/DingoUI/DingoUIBatcher.cpp:98-107`: whole draw list hashed every frame before the cache check (the cache itself works). A producer-side dirty flag would skip the hash. M.
- **L24.** `ImGui/ImGuiRenderer.cpp:427-449`: vertex/index data copied into CPU vectors then copied again into the buffer; write directly.
- **L25.** `Runtime/ImGuiDebugPanels.cpp:209-230,1130,1255-1256`: Asset Stats re-sorts/re-scans the registry while open. Only while the window is open.

**Build and compile time**
- **L26.** PCH `src/depch.h:3-5` includes `<Windows.h>` with no `WIN32_LEAN_AND_MEAN`/`NOMINMAX` (not in `premake5.lua` defines either) (verified). Adding them trims every TU on Windows. Risk: code relying on `min`/`max` macros or the trimmed headers (winsock, etc.) — a compile tells. S.
- **L27.** Five public event headers pull `<iostream>`/`<sstream>` for `ToString` (`include/DingoEngine/Events/Event.h:5-7`, `Key/KeyTypedEvent.h`, `Window/WindowCloseEvent.h`, `WindowFocusEvent.h`, `WindowResizeEvent.h`) (verified; the agent's "35 headers" was wrong). Move formatting to `.cpp` or `std::format`. Compile time for every client TU. S.
- **L28.** `Renderer3D.cpp` is 204 KB (verified) and `PostProcess.cpp` 64 KB; any renderer edit recompiles a very large TU. Split by pass (shadows, instancing/arena, skinning) as code moves anyway. M.
- **L29.** No unity/jumbo build option (`premake5.lua`); /MP is on (`:55`). A unity build would cut full-rebuild time a lot but collides with anonymous-namespace names across files. Risk high, L. Not recommended now.

---

## Already tracked, fixed or shelved

| Item | Where it lives | Note |
|---|---|---|
| Per-caster shadow view range (= H2) | `.claude/plans/done/2026-12-01-performance-pass-plan.md:119,146` — "deferred to an issue" | **No open issue found.** File one (top-5 #2). |
| Clustered local lights | Perf plan Phase 8, **shelved** by the owner: 0.010–0.017 ms saving vs a 0.1 ms gate at 32 lights | The renderer pass found no cheaper angle. Revisit only if the drawn-light budget grows. |
| PCSS second depth layer for point/spot | #382, `.claude/plans/2026-12-03-enhancement-pcss-second-layer-plan.md` | Waiting on owner decisions. |
| `.cube` LUT parse off the main thread | #393, **closed** 2026-12-07 by PR #395 (`9266ca19`, LUTs load as assets) | The assets pass reported it open; it read the pre-asset `ReadColourLutFile` path. Dropped. |
| GI cost (~0.5 ms) | Accepted in the GI milestone; packing and hoisting gave nothing | Not re-audited. |
| Raw owning factories, `shared_ptr` by value (`SceneResources.cpp:154`, `Particles.cpp:143`, `VirtualFileSystem.cpp:191`) | `.claude/plans/2026-11-03-smart-pointers-plan.md` | Ownership only; none of these are per-frame. |
| "What memory is in use" | `.claude/plans/2026-10-14-memory-stats-plan.md` | Observability, no reductions. M2 and M7 would show up in it. |
| Present control, motion vectors | `.claude/plans/2026-11-29-frame-generation-plan.md` | H1 and L10 touch the same present path; land H1 before or inside FG Phase 1's present work. |
| Vulkan 1-px depth-tie flake | #224 | Constrains H6. |

## Checked and found fine

Keyframe cursor + binary-search fallback; parallel animator evaluate (no per-chunk allocation, no spinning, MXCSR propagated); skinning on the GPU with one arena + PaletteBase constant; shadow tile cache skips clean tiles; batched buffer barriers; volatile UBO version sizing; arena/palette buffers grow geometrically and retire by frame index; volumetric inject/integrate bind once per history parity, raymarch rebinds only on id change, froxel sigmaT fast path; `NvrhiRenderPass::SetTexture` invalidates only on a real handle change; `SetUniformIfChanged` in post; bloom R11G11B10F, AO R8 (formats not overkill); auto-exposure histogram with shared-memory atomics; lock-free physics read-back guarded by the `Stepping` assert; static-body skip in both write-backs; 2D draw buffer reuse and static-mesh bake in `Scene.cpp`; pack TOC is a hash map with CRC on read; asset results handed off with one short lock; hot reload off by default and capped at 64 checks; no audio-thread locks found; DingoUI upload cached by hash; ImGui buffers grow with slack and binding sets are cached per texture; debug windows gated by `ImGui::Begin`; profiler macros compile out; shader embedding incremental; /MP on; teardown order correct; D3D11/D3D12 flip-discard, D3D12 3 buffers with a fence each.

## Needs a GPU capture on the owner's Windows machine

H1, H2, H3, H5, H6, M1, M4, M5 (validation run), M8, M9, L1, L3, L4, L5. CPU-only items (H4, M2, M3, M6, M7, M10, L2, L6–L29) can be checked with Tracy or plain timing on any machine, Linux cloud sessions included.

---

## Top 5 — plan or issue candidates

1. **Issue — `fix(graphics)`: Vulkan with VSync waits for the present queue to idle every frame.** Drop `waitIdle` at `VulkanSwapChain.cpp:466-469`, keep the fence ring as the frames-in-flight bound, recheck resize/minimise/recreate. Gate: F8 WaitMs and frame time, Vulkan VSync on, same scene old vs new; DX12 as control. S, biggest likely win per hour.
2. **Issue — `enhancement`: draw shadow casters only into the views they reach** (the perf pass's deferred item 4). Per-chunk view-index list instead of `m_DrawViewCount` instances. Gate: `RunCacheChecks` byte-identical, Shadows GPU ms old vs new in Candlewick and Throughput `shadow`. M; needs an `engine-designer` pass.
3. **Plan — "Draw-path CPU pass"**: H3 (upload all material UBOs before the pass), H4 (cached binding slots + last-key memo), M5 (skip redundant state work), L6 (scratch buffers). One phase each, one Throughput run per phase, validation on three backends. S–M each.
4. **Issue — `enhancement`: share the engine job pool with Jolt and stop per-world 32 MB allocators** (M2), with the sleeping-body write-back and NoLock reads (M3) as a second commit. Gate: thread count, scene start time, a many-bodies physics test old vs new. M.
5. **Issue — `fix(core)`: frame delta from a steady clock in double** (M6), plus **input polled after the BeginFrame wait** (M1) as a second issue. Both S; M6 needs no GPU, M1 needs a latency/WaitMs check.

Next most valuable after these: H6 (measure overdraw first), H5 (arena upload), M4 (asset loader workers) and M7 (audio streaming).
