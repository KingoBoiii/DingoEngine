**Status**: Phases 1 to 4 built and GPU-verified; PR next, on the owner's word. Owner accepted O1–O11 as recommended (2026-12-04)

# Auto exposure: GPU luminance histogram and eye adaptation

`ToneMapSettings::Exposure` (`PostProcess.h:37`, stops, 2^EV) is manual only: a game that walks from a dark interior into sunlight has to animate it by hand, and a value tuned for one room clips or crushes the next. The post chain should measure the HDR scene on the GPU every frame, adapt toward a target exposure over time (faster toward bright than toward dark), keep the result on the GPU so nothing waits on a readback, and feed it to every pass that today uses the CPU exposure: the tone map, the bloom prefilter threshold and the MSAA weighted resolve. Exposure compensation sits on top. Off by default: every shipped game looks the same unless it opts in.

Written alongside three sibling plans (output dithering, colour grading, HDR display output; interactions are under "Interactions with the sibling plans"). Dithering lands first, this lands second.

## Open decisions for the owner

Recommendations first; each is cheap to reverse before Phase 1 starts.

- **O1. Histogram with percentile rejection, not a plain log-average.** A 256-bin log2-luminance histogram (bin 0 = "black", ignored) lets us drop the darkest and brightest slice before averaging, so a sun disc or a black pit doesn't drag the exposure. A plain log-average (mip chain / one reduction) is simpler and atomics-free, but has no rejection. *Fallback, only if Phase 1's D3D11 spike fails (see Risks): ship an "Average" method with a clamp on the per-pixel log luminance.* The settings struct has no `Method` field today; add one only if the fallback is needed. The D3D11 spike runs in a fixed order: Form A (a storage-buffer `atomicAdd` only, `RWByteAddressBuffer.InterlockedAdd`) first; Form B (a `shared` local histogram) only if A measures too slow.
- **O2. Settings live in `PostProcessSettings::AutoExposure`, beside Bloom and AO; no new component.** Same reasoning as AA decision D2 in the done anti-aliasing plan: viewport sizing, the per-`Begin` target cache and the post chain's lifetime already live in the stack. It needs the HDR chain: with `PostProcessSettings::Enabled` false it is ignored (an AA-only frame has no HDR scene to measure; goes in Limits). *Rejected: an `AutoExposureComponent` (a second component for the same camera, and `SceneRenderer` already reads one `PostProcessComponent`).*
- **O3. Compensation is `ToneMapSettings::Exposure`, added on top; no new field.** Final multiplier = `exp2(clamp(Tone.Exposure, -20, 20))` (computed on the CPU, as today; it stays `Tone.y`) times `exp2(adapted EV)` (the adapted part is already clamped to `MinExposure`..`MaxExposure`). With auto off the field means what it always did, so switching auto on with the old slider value is "the same look, biased". Compensation applies instantly (no adaptation lag on a slider). *Alternative: a separate `AutoExposureSettings::Compensation`. Clearer in the docs, but then two exposure knobs coexist and the colour-grading plan would face a third.*
- **O4. Defaults** (all clamped on read; `Enabled` false):
  - **Units: encoded.** The scene target holds sRGB-encoded values (`PostProcess.h:17-19`, `Renderer3D_Pbr.glsl:244`) and exposure multiplies encoded values, so metering, `Key`, the histogram range and every EV here are in encoded units. One encoded stop is about 2.4 linear stops.
  - Histogram range -8..+5 EV of encoded luma (1.0 = display white), 255 bins, about 0.05 stop a bin.
  - `LowPercentile` 0.10, `HighPercentile` 0.90.
  - `Key` 0.46 (`LinearToSrgb(0.18)`: the average encoded luma, after exposure, the scene is steered to; mid grey in encoded units). `Key` does not scale with the HDR display plan's paper white.
  - Auto EV clamped to -1.5..+3.
  - `CentreWeight` 0 (uniform); 1 = strong centre bias.
  - `AdaptToBrightSpeed` 3 /s (time constant 0.33 s), `AdaptToDarkSpeed` 1 /s (1 s): exponential smoothing in EV, `1 - exp(-dt * speed)`.
- **O5. The bloom threshold scales by the adapted exposure only.** Today bloom is thresholded on the raw scene and added *before* the exposure multiply (`PostBloom.glsl:40-47`, `PostToneMap.glsl:30-31`), so with auto exposure in a dark interior at +3 EV nothing would bloom that looks bright on screen. The prefilter compares `brightness * (auto ? exp2(adaptedEV) : 1.0)` to `Threshold`/`Knee` and keeps its output in scene units (`color * kept / max(brightness * a, 1e-4)`, `a` the same scale), so the tone map's `(scene + bloom * intensity) * exposure` structure is untouched. A manual `Tone.Exposure` never moves the threshold: with auto off the path is bit-identical at any manual exposure and no existing game changes.
- **O6. Adaptation state is per view, not per scene target.** `AcquireTarget` hands a `Begin` the first idle exact-size target (`PostProcess.cpp:658-665`), so which target serves which camera depends on `Begin` order and a camera that skips a frame can swap two same-size cameras' targets. State therefore lives in its own pool keyed by a view key (see Design; Phase 1 ships one state keyed by the `Begin` ordinal, Phase 3 adds the view key) and the target's materials re-point at it. *Rejected: state inside `SceneTarget`, which would silently cross-contaminate two same-size cameras the moment one is disabled for a frame.*
- **O7. Lifecycle rules** (details in Design): first use snaps (no fade-in from 0 EV); resize keeps the state; a skipped frame or a paused/unfocused app freezes it (the step is clamped to 0.1 s of wall clock, so returning continues from where it was); a camera cut resets via `PostProcessStack::ResetAutoExposure()` and `PostProcessComponent::ResetAutoExposure`; a state unused for 300 frames is freed and the next use snaps.
- **O8. Time is the stack's own wall clock between a state's steps, clamped to 0.1 s.** No new `dt` parameter on `Begin` (the `SceneRenderer` path has none to pass, and the post chain never needed one). Consequence: game slow-motion or a paused simulation that keeps rendering doesn't slow the eye (Limits).
- **O9. The MSAA resolve uses last frame's exposure** (it runs before this frame's measurement can exist, since it feeds the histogram). The weights are a halo heuristic; a one-frame lag in them is invisible. The first frame uses 0 EV.
- **O10. Readback is internal only.** `GraphicsBuffer::ReadBack` blocks (`NvrhiGraphicsBuffer.cpp:210`), so there is no public readback API. `Internal::PostProcessAccess::SetExposureReadback(post, bool)` and `GetExposureEv(post)` read the adapted EV every 4th frame, off by default, for the test app (`AutoExposureTest`) and the F4 panel, and the panel switches it on only while it is open. Dustlight's `--check` does not use it: it asserts the framebuffer mean luma in its two views (O11).
- **O11. Showcase: Dustlight** (a dark hall with three sunlit windows): preset camera `4` looks out of a window, `1` looks into the room; the control panel gets an "Auto exposure" section; `--check` asserts the mean luma of the final framebuffer in each view (see Tests). Not persisted.

---

## Design

### Current code

All anchors verified 2026-12-01.

- **Settings.** `ToneMapSettings` `PostProcess.h:32-44`, `Exposure` `:37`; `PostProcessSettings` `:133-147` (copied in `Begin`, read by `End`); `Statistics` `:230-249`; `Begin` overloads `:192`, `:195`; `End` `:200`.
- **Stack state.** `PostProcessStack::Data` `PostProcess.cpp:93-189`; `SceneTarget` `:115-134` (per-target `ToneMap`, `Resolve`, `Bloom`, `AmbientOcclusion` materials); `k_MaxIdleFrames` 300 `:184`; `SetUniformIfChanged` `:84` (a material UBO write costs one of its per-frame Vulkan writes).
- **Exposure is a CPU scalar in two places.** The weighted resolve `PostProcess.cpp:1030-1032` and the tone map `:1055-1064`, both `std::exp2(clamp(Tone.Exposure, -20, 20))`. Mirrors: `ResolveData` `:31-34` / `PostResolve.glsl:23-26` and `:54-56`; `ToneMapData` `:24-28` / `PostToneMap.glsl:12-17`, `:29-31`.
- **Bloom runs on raw scene units.** `ApplyThreshold` `PostBloom.glsl:40-47` inside the prefilter (`DE_BLOOM_PREFILTER`); prefilter material `Down[0]` `PostProcess.cpp:99`, shader `:443-445`.
- **End order** (`PostProcess.cpp:1002-1134`): AO apply `:1013` → MSAA resolve `:1027-1036` → bloom `:1038-1044` → tone map `:1053-1070` → AA → depth restore. The histogram belongs between the resolve and bloom (it must see the single-sample `Resolved`, or `Target` without MSAA, before bloom adds anything).
- **Target cache.** `AcquireTarget` `:636-746`: exact match on an idle target `:658-665`, resize in place `:670-686`, free after 300 idle frames `:640-646`. `Begin` `:794-906`; a skipped frame (`Renderer::IsFrameSkipped()`) or neither `Enabled` nor AA returns early `:807-811`, so there is no `End` work and no step in a skipped frame.
- **Compute precedent.** `ComputePass::Create(ComputePassParams().SetDebugName().SetShader(CreateEngineShader(...)))`, `SetPushConstants`, `Renderer::Dispatch` in `Environment.cpp:430-438`, `:497-549`; shaders embedded through `EngineShaders.cpp` (the post ones `:63-65`). Compute rules: rendering.md "## Compute" (no `imageLoad` on `rgba16f`; `r32f` is fine; `texelFetch` on a bare texture needs `GL_EXT_samplerless_texture_functions`; D3D11 has 8 compute UAV slots).
- **groupshared precedent only.** `shared` + `barrier()` reductions exist (`ProceduralSky.glsl:52-119`, `EnvironmentBake.glsl:71-111`, both 64-thread single groups). `grep atomic|groupshared` over `src/` and `examples/` finds no atomic anywhere, so **`atomicAdd` on a `shared` array and on an SSBO has no precedent in this engine** (Gap 6).
- **Storage buffer read in a draw.** `Material::SetStorageBuffer` (`Material.h:237`, at most 4) with a readonly block: particles do it (`ParticleRenderer.cpp:240-241`). Compute writes, draws read (rendering.md "## Compute": `RequireStorageStates` places the barrier before a draw whose pass has storage items).
- **Reset precedent.** `CameraComponent::ResetVolumetricHistory` (`Components.h:189`), consumed and cleared in `SceneRenderer.cpp:75-79`.
- **Where a scene camera begins the chain.** `SceneRenderer.cpp:68-72` (`post` component, `Begin(settings, projection)`); `IDComponent::ID` (`Components.h:42-44`) is a stable per-entity UUID.
- **Panels and stats.** F4 "Post chain" rows `ImGuiDebugPanels.cpp:518-531`; GPU timers are `Renderer::BeginGpuTimer("Post")` and nested ones (`PostProcess.cpp:1020`, `:1029`, `:1075`, `:1083`).
- **Tests.** `ToneMappingTests.cpp` compiles the engine's own `ToneMapping.glsl` as C++ over GLM (pattern to repeat); Post Test `--post`, `--exposure=` flags `PostTest.cpp:100-140`; jobs list `scripts/verify/make-jobs.ps1:65-66`.
- **Pause.** An unfocused or minimized app stops updating unless `ApplicationParams::UpdateInBackground` (`Application.cpp:499`); minimized frames are `IsFrameSkipped()`.

### Gaps found

1. Exposure is a number the CPU knows (`:1031`, `:1058`); with a GPU-resident value all three consumers must read it from a buffer, and the UBO uniform path has to keep serving manual exposure unchanged.
2. Bloom's threshold is in pre-exposure units (O5).
3. The MSAA resolve consumes exposure before the scene can be measured (O9).
4. `SceneTarget` is not a stable per-camera identity (O6), and `Begin` has no clock or camera id.
5. The stack owns no compute pass today; a `Dispatch` between fullscreen draws ends the NVRHI render pass (cheap, but it is the first one inside `End`).
6. **No atomics precedent.** `atomicAdd(buffer uint)` should become an `RWByteAddressBuffer.InterlockedAdd` through SPIRV-Cross (Form A) and `atomicAdd(shared uint)` an `InterlockedAdd` on `groupshared` (Form B), both legal on SM 5.0 compute (and no Vulkan feature gates them for compute), but neither has run through this engine's `ShaderCompiler.cpp:390-470` path. A Linux session can only check the SPIR-V and the HLSL *text*; FXC compiles on the owner's machine (Risks).
7. Compute has no implicit derivatives: sample with `textureLod(sampler2D(...), uv, 0.0)`, never `texture()`.
8. Two dispatches in a row touching the same UAV buffers need a UAV barrier between them (NVRHI inserts one only when it tracks the buffer as a UAV already; confirm under D3D12's debug layer and Vulkan validation).
9. `Material.cpp:479` binds texture slot `i` at `textureBase + 2i` (slot 2 is bindings 5/6), so the shaders' low numbers are not free: the colour-grading plan puts its LUT at material slot 2 (bindings 5/6). `ExposureState` takes **binding 9** in `PostToneMap.glsl`, the bloom prefilter variant and `PostResolve.glsl` (non-copy variant), clear of every texture slot those three can use.
10. `FiniteColor` (`ToneMapping.glsl:11`) already drops NaN and clamps Inf; the histogram must go through it so one NaN pixel cannot poison a bin.
11. `PostProcessComponent` is copied by `Scene::DuplicateSubtree` (the settings travel, GPU state does not and must not: a duplicate camera is a new view with its own key and snaps).

### Public API

In `include/DingoEngine/Graphics/PostProcess.h`, beside `BloomSettings`, with `///` docs:

```cpp
struct AutoExposureSettings {
    bool  Enabled = false;                 // needs PostProcessSettings::Enabled
    float MinLuminanceEV = -8.0f;          // histogram range, EV of encoded luma (0 = display white)
    float MaxLuminanceEV = 5.0f;
    float LowPercentile  = 0.10f;          // 0..1, rejected from the dark end
    float HighPercentile = 0.90f;          // rejected from the bright end
    float CentreWeight   = 0.0f;           // 0 uniform .. 1 strongly centred
    float Key            = 0.46f;          // the average encoded luma the scene is steered to
    float MinExposure    = -1.5f;          // clamp of the automatic part, in encoded stops
    float MaxExposure    = 3.0f;
    float AdaptToBrightSpeed = 3.0f;       // 1/s; exposure falling
    float AdaptToDarkSpeed   = 1.0f;       // 1/s; exposure rising
};
struct PostProcessSettings { ...; AutoExposureSettings AutoExposure; };   // appended last
```

- All values are clamped on read (NaN falls back to the default; `Low >= High` collapses to the median window; speeds 0.01..1000; ranges at least 1 EV wide). `Tone.Exposure` doubles as the compensation (O3).
- `PostProcessStack::ResetAutoExposure()`: the next `Begin` that takes effect snaps its view to the exposure measured in that frame (use at a camera cut or teleport). Documented as applying to one `Begin`.
- `PostProcessComponent::ResetAutoExposure` (bool, cleared by `SceneRenderer` after use, the `CameraComponent::ResetVolumetricHistory` pattern) calls the above right before that camera's `Begin`.
- `Statistics::AutoExposureScenes` (public); no public readback (O10).
- Engine-internal, `Internal::PostProcessAccess`: `SetExposureReadback(post, bool)` and `GetExposureEv(post)` (O10); from Phase 3, `SetNextViewKey(post, uint64_t)`, so `SceneRenderer` passes its camera's `IDComponent::ID` without a public key field. A raw `Begin` caller gets the implicit key (below).

### The measurement

All maths here is in encoded units (O4): the histogram bins encoded Rec.709 luma, `Key` is an encoded luma, EV is encoded stops.

Two compute passes inside `End`, between the MSAA resolve and bloom, timed by a new `Renderer::BeginGpuTimer("AutoExposure")` inside `Post` (F4 and F8 pick it up).

**Shaders** (new `Shaders/AutoExposure.glsl`, `#type compute`, defines `DE_AE_HISTOGRAM` / `DE_AE_ADAPT`; plus an engine include `<DingoEngine/AutoExposure.glsl>` for the shared maths, in `EngineShaders.cpp`'s embedded list; both join `s_EmbeddedShaders`):

- **Histogram**, `local_size 16 x 16`, one thread per 2 x 2 source pixels (a bilinear `textureLod` at the block centre, `Renderer::GetClampSampler`, so it is also a box filter against fireflies; quarter the work). Per thread: `FiniteColor`, Rec.709 luma, `bin = lum < 2^MinEV ? 0 : 1 + floor(saturate((log2(lum) - MinEV) / (MaxEV - MinEV)) * 254.999)`, weight `uint(mix(1, exp(-2 * dot(d, d)), CentreWeight) * 16 + 0.5)` for `d = uv * 2 - 1`.
  - **Form A (first, the D3D11 spike target):** each thread `atomicAdd`s its weight straight into the global `uint Bins[256]` (`std430`; `RWByteAddressBuffer.InterlockedAdd` on D3D11). No `shared`, no barrier.
  - **Form B (only if Form A measures too slow, e.g. contention on a uniform scene):** a `shared uint s_Bins[256]` zeroed by the group, a `barrier()`, `atomicAdd` into it, a second `barrier()`, then each thread adds its bin to the global `Bins` (one `atomicAdd` per non-empty bin per group).
  - Weight 16 x 8.3 M pixels stays inside `uint` even at 8K.
- **Adapt**, `local_size 1`, one invocation, a serial loop over the 256 bins (no `shared`, no barriers, so there is nothing to race): per bin it reads the count and **clears the global bin** (so there is no separate clear pass and a missed frame cannot leak), keeps a running cumulative, takes the overlap of `[cumBefore, cum]` with `[total * Low, total * High]` (bins 1..255 only; `DE_BinContribution` in the include; `total` comes from a first loop over the bins) and accumulates it weighted by the bin's centre EV, giving `avgEV`. It then does the rest: `targetEV = clamp(log2(Key) - avgEV, MinExposure, MaxExposure)`; when the group's total is 0 (an all-black frame) or any value is non-finite, `targetEV = current` (hold); `alpha = 1 - exp(-dt * (target < current ? ToBright : ToDark))` (a falling exposure is adapting to a brighter scene); the first use, a reset, or a state with `Initialised == 0` snaps. It writes `ExposureState { float AdaptedEV; float TargetEV; float AverageEV; uint Initialised; }` (16 bytes, `std430`).
- **Bindings.** Histogram: texture (the scene), sampler, storage buffer `Bins` (UAV). Adapt: `Bins` and `ExposureState` (both UAV). Per-frame parameters go in push constants (`ComputePass::SetPushConstants`, 48 bytes: range, percentiles, key, clamps, speeds, `dt`, reset flag, centre weight), so no volatile UBO. At most 2 UAVs per dispatch (D3D11's limit is 8).
- **Dispatch.** `Renderer::Dispatch(histogram, ceil(w / 32), ceil(h / 32))` then `Renderer::Dispatch(adapt, 1)` (one invocation); either failing (`false`) skips the consumers' auto path for this frame (they read the previous value) and logs once.
- **Which texture.** `Resolved` under MSAA, else the scene `Target` attachment 0; both RGBA16F and scene-sized (viewport-sized inside a viewport, so a split screen measures its own half). It runs after the AO apply (`End` applies AO first, `:1013`), so occlusion darkens the measured scene exactly as it does the displayed one.

**The exposure the consumers read.** `ExposureState` is a `readonly` storage block in the fragment shaders and a writable one in the adapt shader (the block's readonly flag is per shader, so they bind the same buffer; engine rule: reflection decides SRV vs UAV, rendering.md "Each storage item's SRV/UAV type is re-derived"). A shared include function:

```
float DE_ExposureMultiplier(float manualMult /* Tone.y, CPU exp2 */, float autoFlag, float adaptedEV)
{ return manualMult * (autoFlag > 0.5 ? exp2(adaptedEV) : 1.0); }
```

`Tone.y` stays the manual multiplier the CPU computes today (`std::exp2(clamp(Tone.Exposure, -20, 20))`, `PostProcess.cpp:1058`); GPU `exp2` is not bit-equal to `std::exp2`, so the manual part is never recomputed on the GPU. With the auto flag 0 the function returns `manualMult * 1.0`, so manual output is bit-identical (checked, Phase 2). The same expression is used in the tone map, the resolve and the prefilter.

- `PostToneMap.glsl`: `Tone.y` is unchanged. A `vec4 Exposure` is appended to the shared `ToneMapData` after `Output` (the dithering plan's field; the colour-grading block follows `Exposure`), `Exposure.x` = auto flag. `light * mult` as now, bloom still added before the multiply.
- `PostBloom.glsl` prefilter: reads the state at binding 9 and an auto-flag field in `BloomData`; `ApplyThreshold` scales `brightness` by `auto ? exp2(adaptedEV) : 1.0` only (O5).
- `PostResolve.glsl` (weighted variants): `ResolveData::Params` `.x` stays the manual multiplier, `.y` becomes the auto flag; state at binding 9 (O9).
- Every material that can read it always has a buffer bound: the stack owns one never-written **neutral state buffer** (AdaptedEV 0) and the target's `ToneMap`, bloom `Down[0]` and `Resolve` materials point at it from creation (`Material::SetStorageBuffer`, so no pipeline rebuild when auto switches on). When a view first uses auto exposure its materials are re-pointed at its real state buffer (the re-point only re-bakes binding sets; compared by `GraphicsBuffer::GetId()`). Toggling `Enabled` afterwards is a uniform change.

### Per view, not per target (O6)

- `Data::ExposureStates`: `{ uint64_t Key; GraphicsBuffer* State; GraphicsBuffer* Bins; uint64_t LastFrame; double LastStepTime; bool Reset; }`, one pair of buffers per view (256 x 4 + 16 bytes; the bins buffer is created zeroed through `CreateStorageBuffer(..., initialData)`).
- **Staging.** Phase 1 holds one state, keyed by the `Begin` ordinal within the frame, with no idle free. Phase 3 introduces the view key, `MakeExposureKey` and the idle free below.
- **Key (Phase 3).** `hash(viewKey, callerFramebufferId)`, where `callerFramebufferId` is the `Framebuffer::GetId()` of the render target at `Begin` (0 for the swap chain) and `viewKey` is `SetNextViewKey`'s value if the caller set one (`SceneRenderer` passes the camera's UUID), else 0; a second `Begin` of one frame with the same key gets `ordinal + 1` mixed in, so two cameras layered on one target stay separate. Never the size or the viewport (a resize or a window drag must not lose the eye). Pure function `Internal::MakeExposureKey(viewKey, callerId, ordinal)`, doctested.
- A raw-API caller drawing two cameras into one target in a *varying* order, with no view key, mixes their states; documented, the scene path is immune.
- **Idle free (Phase 3)**: a state not used for `k_MaxIdleFrames` frames is released with its buffers (never while a frame in flight uses it: same `DestroyAndDelete` path the targets use). The next use snaps.
- State outlives `AcquireTarget`'s resize-in-place, a window resize and an MSAA count switch; it dies only by idleness, `Shutdown`, or reset.

### Cases decided (O7)

| Case | Behaviour |
|---|---|
| First frame / first use of a view | `Initialised == 0` and the CPU also sets `Reset`: the adapt pass snaps `AdaptedEV` to the measured target the same frame, so the first image is already exposed (no fade from 0 EV). The MSAA resolve of that frame uses 0 EV (O9). |
| Target resize, MSAA count switch, `Enabled` toggled off then on within 300 frames | State kept; the histogram is size-independent (percentiles are fractions of the total). Toggled-off frames simply don't step it; on re-enable `dt` is clamped to 0.1 s, so it continues rather than jumps. |
| Skipped frame (`IsFrameSkipped`, minimized) | `Begin` returns early: nothing measured, nothing stepped, the clock for that state is not advanced. |
| Paused / unfocused app | No frames render (or, with `UpdateInBackground`, frames render and adaptation proceeds normally). On return the first step uses `min(wall clock gap, 0.1 s)`: the eye freezes while away, and a hitch (a loading stall) costs at most one 0.1 s step. |
| Camera cut / teleport / scene load into a *new* camera entity | `ResetAutoExposure()` (or the component flag) snaps; a new entity has a new key and snaps on its own. |
| Several cameras / viewports | Independent states (above); each measures its own scene target (viewport-sized in a split screen). |
| Auto on, chain `Enabled` false | Ignored (no HDR scene); AA-only frames keep manual `Tone.Exposure`, which is unused there. |
| Frame where `Dispatch` fails | Consumers read last frame's state; one log line. |
| Exposure of drawn-after-`End` 2D (HUD) | Untouched, as the tone map already is. |

### Cost

One quarter-resolution histogram dispatch plus one single-invocation dispatch (a 256-iteration serial loop) per scene: estimated 0.05 to 0.15 ms at 1440p, the second dispatch mostly latency. A uniform scene sends every thread to one bin, so Form A's contention is the number to measure. To be measured with the `AutoExposure` timer (CLAUDE.md: don't present the number before an old-vs-new run exists; the owner reads "ms slower" as a regression). Memory: about 1 KB a view. The F4 panel gains a row.

### Interactions with the sibling plans (notes only)

- **One shared `ToneMapData`, append-only in landing order:** `Tone` (x op, y manual exposure multiplier, z knee, w white), `Bloom` (x intensity), `Output` (dithering: x = dither amplitude; HDR display output: y = encoded peak, <= 1 means SDR), `Exposure` (this plan: x = auto flag), then the colour-grading block. One shader, one material; this plan only appends `Exposure` after `Output` and does not change how `Tone.y` is read.
- **Output dithering (lands first).** It adds `Output` and runs after the tone curve; no other overlap. The tone-map pass order is scene + bloom, exposure, grade, curve, LUT, dither.
- **Colour grading.** Keep one place that owns scene exposure: the pre-tonemap exposure here (`Tone.Exposure` + auto). A grading "post exposure" would be a separate, display-referred op after the curve; if the grading plan also wants an exposure slider it should say it is the *post-curve* one. The parametric grade runs after the exposure multiply and sees the exposed image; its contrast pivot is 0.46, the same encoded mid grey as `Key`.
- **HDR display output.** `Key` (0.46) is encoded mid grey and does not scale with paper white. The `Ldr` intermediate that FXAA reads (AA plan) is fed by the tone map and is unaffected.
- **Frame generation** (`2026-11-29-frame-generation-plan.md`): it needs a camera reset flag too. `ResetAutoExposure` should be raised at the same call sites as its reset so an interpolated frame never spans an exposure snap; no code coupling.

---

## Tests

- **Doctests**, `test/UnitTests/src/AutoExposureTests.cpp`, compiling the engine's `AutoExposure.glsl` include as C++ over GLM like `ToneMappingTests.cpp`:
  - luminance to bin to EV round-trips within half a bin; luma 0 and below `2^MinEV` go to bin 0; NaN and Inf land in a defined bin (via `FiniteColor`).
  - `DE_BinContribution` windows: whole histogram, `Low == High`, everything in one bin, a total of 0, `Low` and `High` straddling one bin; contributions sum to `total * (High - Low)`.
  - target EV: key 0.46 on a 0.46 scene is 0 EV; clamps at `MinExposure` / `MaxExposure`; non-finite input holds.
  - adaptation: `dt == 0` no change; huge `dt` reaches the target; the bright speed and the dark speed pick by direction; a snap flag ignores speed.
  - `DE_ExposureMultiplier`: auto flag 0 returns the manual multiplier exactly; flag 1 multiplies by `exp2(adaptedEV)`.
  - `Internal::MakeExposureKey` (Phase 3): swap-chain vs offscreen ids differ, ordinals separate same-key Begins, a resize-independent key.
  - Sanity: the serial percentile loop emulated in C++ over a synthetic histogram equals the closed form for a two-spike distribution.
- **New case** `AutoExposureTest` (`--test=autoexposure`, in `test/src/Tests/Renderer/AutoExposureTest.cpp`, since `PostTest.cpp` is 35 KB; also added to `scripts/verify/make-jobs.ps1`), readback of the caller, `ToneMapOperator::None`, unlit quads of known colour, instant speeds (1000) unless the check is about timing:
  1. `AutoExposure.Enabled = false` is bit-identical to a Begin without the struct set.
  2. A fullscreen encoded grey of 0.1, 0.46 and 0.9: the output settles near 0.46 (+-0.03); at the clamp, 0.02 reaches only `MaxExposure` (+3 stops, output about 0.16).
  3. `Tone.Exposure = +1` doubles check 2's output (+-5 %).
  4. Percentile rejection: 12 % of the frame at encoded luma 50 (pinned to the top bin) on a 0.2 field: `High = 0.9` keeps the field near 0.46 (+-0.05); `High = 1.0` darkens it by more than 0.6 stop (closed form about 0.9).
  5. Centre weight: bright centre on a dark border gives a lower exposure at `CentreWeight = 1` than at 0.
  6. First frame snaps: frame 1 of an enabled view already shows the converged value.
  7. Time: with the default speeds a +4 EV step settles faster than the opposite one (error fraction at 0.5 s of wall clock, wide tolerances; skipped on a run whose frames exceed the 0.1 s clamp, e.g. llvmpipe).
  8. `ResetAutoExposure()` after a brightness step converges in one frame; without it, it does not.
  9. Two views: two offscreen targets of the same size, one bright and one dark, each settles to 0.46; swapping the `Begin` order for a frame (through `SceneRenderer`'s view key) doesn't mix them; on one `Begin` ordering with the raw API and different callers, still independent.
  10. Resize one view's target mid-run: the output stays within 0.02 of before (no snap).
  11. A gap with no `Begin` for 60 frames continues, not snaps: the first frame after it differs from the last before it by at most one clamped step.
  12. MSAA 4x + auto exposure: the existing luma-50 line check still passes (halo-free weighted resolve under a non-zero adapted EV).
  13. Bloom threshold (O5), driven by an adapted EV: a dark field settles at an adapted EV near +2, where a 0.3 patch (exposed 1.2) blooms; with auto off, the same scene at manual `Tone.Exposure = +2` does not bloom it (a manual exposure never moves the threshold); with auto off the bloom image equals the old shader's at any manual exposure.
  14. Stats: `AutoExposureScenes`, the `AutoExposure` GPU timer is present, and with the internal readback on (`Internal::PostProcessAccess`) the EV is within 0.15 EV of the closed form for a uniform scene.
- **Post Test**: `--auto-exposure`, `--ae-comp=<EV>` and `--ae-speed=<up,down>` flags for hand checks, plus a Lighting Test pass-through if its settings struct is easy to reuse.
- **Dustlight `--check`**: look into the room, then out of a window, 4 s each, reading the final framebuffer: the mean luma of each view lies in a mid band (0.2..0.7, steered toward `Key`) and neither frame has more than 5 % pixels at pure white or black. No readback of the adapted EV (O10).
- No `[error]` or `LOG ERROR` lines (the CI and GPU runners grep them); the D3D12 debug layer and `VUID-` clean.

## Needs testing on a real GPU

- **D3D11 FXC compile of the histogram and adapt shaders**: Form A first (`InterlockedAdd` on `RWByteAddressBuffer`; the adapt shader is a serial loop with nothing to compile-risk), then Form B (`InterlockedAdd` on `groupshared`) only if A measures too slow. The single biggest unknown. Phase 1 stops here for the owner's run before Phase 2 builds on it.
- UAV barrier between the histogram and adapt dispatches, and from the adapt dispatch to the fragment-stage SRV read: D3D12 debug layer, Vulkan validation (`--vulkan-validation=on`), D3D11 hazards.
- Vulkan `VUID-*` for a storage buffer used as UAV in compute and SRV in a draw within one command list.
- Atomic contention: histogram cost on the 7900 XTX at 1440p and 4K (the 256-bin shared array is the hot spot); the cost A/B against the old/off path, per backend.
- D3D11 `texture2DMS` resolve with a storage block at binding 2 (reflection offsets).
- The internal readback of the 16-byte state buffer every 4th frame: its stall cost on each backend (it blocks, O10); the F4 panel only switches it on while open.
- Behaviour matches across Vulkan, DX11, DX12 (a few percent of difference in the measured EV is expected from bilinear and rounding; checks use ranges).
- Dustlight: the look through the window on all three backends, and a long run (Debug 20 min) with no state or memory growth (`TargetBytes`, the states pool).

---

## Phase 1: Measure and adapt (one session; engine-designer / Opus for the shaders)

- Settings structs and docs (`PostProcess.h`), `AutoExposure.glsl` include and compute shader (Form A), embed rows, the two `ComputePass`es, one exposure state keyed by the `Begin` ordinal, wall-clock `dt`, `Dispatch` sequencing in `End`, GPU timer `AutoExposure`, the internal `PostProcessAccess` readback + `Statistics::AutoExposureScenes`.
- No consumer yet: the adapted EV is only observable through the internal readback.
- Tests: the doctests (bins, windows, target, adaptation, multiplier); `AutoExposureTest` with the readback checks (check 14 first) and check 2 via the readback only.
- **Stop point for the owner:** run `--test=autoexposure` on Vulkan, DX11, DX12 (D3D11 compile of Form A, barriers, readback cost). If Form A is too slow, move to Form B; if D3D11 refuses the atomics, switch to the O1 fallback (average method) before Phase 2.

### As built (Phase 1, 2026-12-04)

- **Files.** Shared maths `Shaders/AutoExposureMath.glsl` (`<DingoEngine/AutoExposureMath.glsl>`: the include can't share the kernel's file name) and kernels `Shaders/AutoExposure.glsl`, both embedded; `Graphics/AutoExposureParams.h` (sanitising, the 64-byte push block, the 0.1 s step clamp); `Data::MeasureExposure` / `NextExposureOrdinal` in `PostProcess.cpp`; scene-file rows `Fields<AutoExposureSettings>` in `SceneSerializer.cpp` (the size `static_assert`s forced it: `PostProcessSettings` is 128 bytes now).
- **Push block is 64 bytes**, not 48: `Range`, `Adapt`, `Time` (w = snap), `Size`.
- **Ordinal**: every HDR `End` takes the next ordinal whether it measures or not (review L2), so switching one view on never shifts another's slot.
- **Internal access**: `SetExposureReadback(post, bool)` (turning it on clears stale reads), `GetExposureState(post, view)` returning the whole 16-byte state (`ExposureReadout`, size `static_assert`ed) instead of `GetExposureEv`, and `ResetExposure(post)` (every view snaps at its next step; the groundwork for Phase 3's public reset, used by the test).
- **Reset through black** (review L1): a snap request on a frame that measures nothing clears `Initialised`, so the next measured frame still snaps.
- **Form A** (SSBO `atomicAdd`) compiles and runs on Vulkan, DX11 (FXC) and DX12; no Form B, no O1 fallback needed.
- **Tests.** Doctests `AutoExposureTests.cpp` (15 cases; unit suite 387/387). `AutoExposureTest` (`--test=autoexposure`, job `t-autoexposure`): 24/24 PASS on Vulkan (validation), DX11, DX12, D3D12 debug layer clean (RX 7900 XTX, `gpu-test.ps1` tag `ae-p1b`). Measured (same digits on all three): grey 0.1 → average -3.335 EV, adapted 2.215 (closed form 2.202); 0.46 → 0.023 (0); 0.9 → -0.946 (-0.968); 0.02 → 3.000 (clamp). The output is byte-identical with the measurement on and off. The first-use snap check runs step 0 at 0.01/s; a control with the snap disabled fails it (adapted 0.001 against target 2.215).
- **Accepted, not fixed** (review L3): if the histogram records but the adapt dispatch fails (only a hot-reload breaking the `DE_AE_ADAPT` variant alone), bins accumulate until adapt runs again; the first adapt then measures several frames at once. Logged once.
- **Docs**: `docs/scenes-and-ecs.md` row updated; `docs/post-processing.md` waits for Phase 4 in the same PR (review L4).
- **Not measured yet**: the dispatch cost and the readback stall (Phase 4's F4 row and a cost A/B).

## Phase 2: Consume it

- Tone map, bloom prefilter threshold (O5) and the MSAA resolve read the state at binding 9; the stack's neutral state buffer and its binding at target creation; the `Exposure` vec4 appended to `ToneMapData`, `ResolveData::Params.y` and the `BloomData` auto flag; the manual-path bit-identity check.
- Tests: `AutoExposureTest` checks 1, 2 (output), 3, 4, 5, 6, 12, 13; the existing Post Test, Antialiasing Test and Lighting Test unchanged (manual path).
- Docs: rendering.md "Post chain" / "Bloom and ambient occlusion" updated in this phase.

### As built (Phase 2, 2026-12-04)

- **Binding.** `SceneTarget::Exposure` is the buffer its `ToneMap`, `Resolve` and bloom `Down[0]` read at binding 9: the stack's `NeutralExposure` (created with `Black`) from creation, the view's state from the first `End` with auto on (`BindExposure`). Switching auto off leaves the binding and clears the three flags. Phase 3's idle free must re-point targets that hold a freed view's buffer.
- **Order in `End`.** The ordinal and the view (`EnsureExposureView`, split out of `MeasureExposure`) are taken before the MSAA resolve, so the resolve reads the previous frame's state (O9); the first frame of a view reads its initial state (0 EV).
- **Bloom** (`PostBloom.glsl`): `ApplyThreshold` and the state block exist only in the prefilter variant; the brightness compared with `Threshold` is `Brightness * DE_ExposureMultiplier(1, flag, AdaptedEV)`, the kept colour stays in scene units.
- **Check 4 changed:** the plan's 12 % band does not fit inside `HighPercentile` 0.9's 10 % (2 % of the band stays in the window: field 0.39, closed form 0.41). The band is 12 of 144 rows (8.3 %); at `High` 1 the closed form darkens the field by 0.68 stops, so the check asks for more than 0.5 (measured: target 1.195 EV against 0.520).
- **Tests.** `AutoExposureTest` is a 15-step list (16 frames a step): checks 1 (auto off at `Tone.Exposure` +1.5 after the target held a +3 EV state is byte-identical to before it held any), 2 (output), 3, 4, 5, 6 (output of the first frame at 0.01/s), 12 (the luma-50 line under 4x MSAA at +3 EV: no halo, and its bytes match a manual +3 EV within 1 step, review M1; a control with the resolve ignoring its flag fails by 35 steps), 13 (auto +2 EV blooms a 0.3 patch, ring 0.100 above the far field; manual +2 EV doesn't, 0.000). 63/63 PASS on Vulkan (validation), DX11, DX12 (debug layer clean); Post 34, Antialiasing 39, Lighting 43 unchanged (`gpu-test.ps1` tag `ae-p2c`).
- **Review** (engine-reviewer, no High): M1 the resolve check fixed as above; L2 a failed `NeutralExposure` makes `AcquireTarget` refuse HDR targets with one error instead of an incomplete binding set; L3 the off pair runs at +1.5; L4 re-pointing is safe (NVRHI binding sets are ref-counted); L5 accepted: 259 frames, so a llvmpipe run under ~13 fps in the smoke budget skips the last steps silently rather than failing.

## Phase 3: Views and lifecycle

- The state pool proper: `Internal::MakeExposureKey`, the view key through `PostProcessAccess::SetNextViewKey`, `SceneRenderer` passing `IDComponent::ID`, the ordinal rule, idle free, `ResetAutoExposure()` and the component flag (and its `Scene::DuplicateSubtree` copy line), the clamp and gap rules.
- Tests: `AutoExposureTest` checks 7 to 11 plus a `SceneRenderer` two-camera case; doctest for the idle rule.
- Docs: `docs/scenes-and-ecs.md` (the component flag).

### As built (Phase 3, 2026-12-04)

- **Keys.** `Internal::MakeExposureKey` and `IsExposureViewIdle` live in `AutoExposureParams.h` (doctested). Every HDR `Begin` takes its key before `AcquireTarget` (review L2: a Begin that fails to get a target still holds its ordinal); the caller id is 0 for the swap chain, also when it is passed explicitly as the render target (review L1: its framebuffer changes per image and on recreation). The view key comes from `PostProcessAccess::SetNextViewKey`, taken by the next `Begin` whether it runs or not.
- **Reset.** `ResetAutoExposure()` is taken by the very next `Begin`, used or not (review M1: a pending request used to wait for an HDR Begin and could snap another camera). `SceneRenderer` calls it only with `Settings.Enabled` and clears the component flag either way; a skipped frame returns before it, so the flag waits. The component's copy line already existed (`CopyComponentIfExists<PostProcessComponent>` copies the flag; harmless, a duplicate is a new view). Serializer size assert 128 -> 132, the flag not saved.
- **Idle free** in `Begin` (`ReleaseIdleExposureViews`), re-pointing any `SceneTarget::Exposure` holding the freed state to `NeutralExposure`. The 0.1 s step clamp was already Phase 1's `AutoExposureStep`.
- **Internal access.** `GetExposureState(post, key)` replaces the ordinal index; `GetExposureViewCount` added.
- **Tests.** 2 doctests (unit suite 389/389). `AutoExposureTest` steps can carry a `Run` driver; new checks: reset vs no reset (8), two raw callers of one size swapping Begin order (9), two `SceneRenderer` cameras into one target's halves swapping order, and the component flag (9), resize mid-adaptation (10), a 0.5 s gap continuing by one clamped step (11: one sleeping frame instead of 60 frames, review M2: waiting on wall clock over frames could pass the idle limit above 600 fps), default speeds 4 stops each way at 0.5 s (7: 0.22 and 0.61 left, exactly the closed form), and every view freed after 300 idle frames with the target that read one drawing the manual path bit-identically. A control build breaking each behaviour (no view key, no caller id, a no-op reset, no step clamp, swapped speeds) failed the matching 10 checks. 85/85 on Vulkan (validation), DX11, DX12 (debug layer clean); Post 34, Antialiasing 39, Lighting 43 unchanged (`gpu-test.ps1` tag `ae-p3d`).
- **Not covered at run time:** the re-point itself (NVRHI binding sets keep a freed buffer alive, so leaving it out shows no GPU error; it guards a CPU-side dangling pointer). About 330 frames of the test are the idle wait.
- **Review** (engine-reviewer, no High): M1 and M2 fixed as above; L1, L2 fixed; L3 accepted (Limits); L4 docs fixed. `docs/post-processing.md` waits for Phase 4.

## Phase 4: Panel, docs, showcase

- F4 "Post chain" rows (`ImGuiDebugPanels.cpp:518-531`): `AutoExposure: N views, EV +x.x (read back every 4 frames while this panel is open)`; the panel switches the internal readback on only while visible; the existing `Post`-timer breakdown shows `AutoExposure`.
- `docs/post-processing.md`: new "Auto exposure" section (what it measures, every setting with units, compensation, lifecycle table, reset, costs row, "Checking it"), the bloom-threshold note, Limits. `docs/performance.md` cost row if there is a post table. Doxygen clean (`build/docs/warnings.txt` empty).
- Dustlight: control panel section (checkbox, compensation = `Tone.Exposure`, the two speeds, percentile sliders, EV readout, Reset button), camera preset `4`, `--check` extension, README controls row.
- Release notes line; `.claude/reference/rendering.md` last pass.

### As built (Phase 4, 2026-12-04)

- **Form B after all.** Form A measured 0.18 ms (`AutoExposure` timer, Vulkan, 1600x900, Dustlight looking out of a window). The histogram now sums each 16x16 group into `shared` bins before one global `atomicAdd` per non-empty bin, and the adapt pass is one 256-thread group that copies and clears the bins into `shared` before invocation 0 scans them: 0.010 ms, and `Post` within noise of auto off (0.158 against 0.172 ms). Over a whole Dustlight `--check` (the timer's mean at its end): DX11 0.011, DX12 0.020, Vulkan 0.026 ms. The readback F4 drives blocks every 4th frame while the tab is open (documented, not measured).
- **F4.** The *Post chain* section has an `AutoExposure` row: scenes, views, and the adapted, target and average EV of the view stepped last. The panel can't tell when it closes, so instead of switching `SetExposureReadback` it renews `PostProcessAccess::KeepExposureReadback`, an 8-frame lease beside the explicit flag; `GetLatestExposureState` picks the view. The `Post` timer breakdown already lists `AutoExposure`.
- **Dustlight.** Auto exposure is on by default (`--no-auto-exposure` restores the old look); preset `4` stands in front of the east window; the panel's *Auto exposure* section has the switch, compensation, speeds, percentiles, centre weight, a *Reset eye* button and the timer. Examples can't reach `Internal::`, so the EV readout points at F4 instead of showing a number. `--freeze` logs `Dustlight cost` every 600 held frames (the A/B above).
- **Dustlight `--check`.** The swap chain's framebuffer has no readable attachment, so a reading stage draws the scene once more into a window-sized RGBA8 target with the reset flag set (the view snaps to that frame's measurement, as the settled on-screen view has) and reads it back. Room and window views, auto off then on, at 12.5 h: room 0.64 -> 0.47, window 0.71 (0.6 % white) -> 0.53; each auto view must be in 0.2..0.7, under 5 % pure white or black, and closer to `Key` than auto off. A control that never enables auto exposure failed 5 checks.
- **Review** (engine-reviewer, no High): M1 the docs label is v1.5 (v1.4.0 shipped without it); every Low fixed: the explicit readback flag clears readouts on its own off-to-on, `>=` and "a view drawn most recently" for the latest view, Dustlight's read waits out a skipped frame and fails a target it can't create, `Checks::Release` from `OnDetach`, the adapt group sized by `DE_AE_BINS`, the percentile wording, the F4 stall documented.
- **Not done:** the Post Test `--auto-exposure` / `--ae-comp` / `--ae-speed` flags (Dustlight's panel covers the hand checks), and a `docs/performance.md` row (no post table there).
- **Release notes line** (for the release skill): *Auto exposure: `PostProcessSettings::AutoExposure` (off by default) measures each view's scene on the GPU with a percentile histogram and adapts its exposure over time, feeding the tone map, bloom's threshold and the MSAA resolve; `Tone.Exposure` becomes a compensation, `PostProcessStack::ResetAutoExposure()` and `PostProcessComponent::ResetAutoExposure` snap it at a cut. Dustlight turns it on (preset `4`, panel section, `--no-auto-exposure`).*

---

## Limits

- One exposure per view: no local adaptation, no per-region metering beyond the centre weight.
- The HDR chain only: with `PostProcessSettings::Enabled` false there is nothing to measure and `Tone.Exposure` is unused (AA-only frames).
- Measured after AO and before bloom; bloom's own contribution (small by construction, thresholded) does not feed back.
- Time is wall clock (O8): slow motion or a paused-but-rendering simulation does not slow the eye. A frame time over 0.1 s adapts at a slower real-time rate.
- Histogram resolution is about 0.05 encoded stop; a scene brighter or darker than the histogram range pins to its end bins (set the range if you need more).
- Everything black holds the current exposure; there is no "eyes closed" fade.
- The MSAA resolve weights use last frame's exposure (O9); the first frame uses 0 EV.
- Raw `PostProcessStack::Begin` callers drawing several cameras into one target in a varying order, without a view key, share states; `SceneRenderer` is immune.
- A camera disabled for 300 frames loses its state and snaps on return.
- Views follow keys, not scene targets: two same-size callers whose Begin order alternates re-bake their targets' exposure binding every frame (a CPU cost, no visual effect).
- Exposure is applied in the tone map, not in the lit shaders: custom shaders that read the scene target themselves (there is no such public path today) see unexposed HDR.
- With auto exposure on, bloom's threshold scales by the adapted exposure (O5); a manual `Tone.Exposure` never moves it.
- Metering, `Key` and every EV are in encoded (sRGB) units; one encoded stop is about 2.4 linear stops.

## Risks (the biggest first)

1. **D3D11/FXC and atomics** (no precedent in this engine; only the owner's Windows run can show it). Mitigation: Phase 1 ends at an owner run with Form A first; Form B if A is slow; the O1 fallback needs no atomics.
2. **UAV hazards between the two dispatches and the draw read** (a flaky or backend-specific barrier problem shows as exposure flicker). Mitigation: Vulkan sync validation, D3D12 debug layer in the Phase 1 run.
3. **Look**: the adapt dynamics and the 0.46 key interact with the Soft curve's knee; defaults need an owner eye in Dustlight before the numbers are final (not a code risk).

## Follow-ups (not in this plan)

- Metering modes (spot, per-region masks), a `Frozen` flag, an "eyes closed" blink.
- Time-scale-aware adaptation (an explicit `dt` on `Begin`).
- A `Compensation` curve by scene luminance (the key interpolated, as in some engines).
- Exposure on the particle and raymarch passes if a pass ever reads the scene target before the tone map.

## Review (2026-12-02)

From `.claude/reviews/2026-12-02-hdr-pipeline-plans-review.md`:

- **X1** (one `ToneMapData`): `Exposure` vec4 appended after `Output`, `Tone.y` stays the CPU manual multiplier. Applied in "The exposure the consumers read" and "Interactions with the sibling plans".
- **X2** (binding collision): `ExposureState` at binding 9 in tone map, bloom prefilter and resolve. Applied in Gap 9 and "The exposure the consumers read".
- **X5** (bloom threshold): scales only by the adapted part. Applied in O5, Limits and test 13.
- **X6** (display-referred maths): Key 0.46, encoded units stated, histogram -8..+5, clamp -1.5..+3, Key not scaled by paper white. Applied in O4, the API struct, "The measurement", Limits, tests 2 and 4, Interactions.
- **Multiplier** (Medium): `mult = Tone.y * (auto ? exp2(adaptedEV) : 1.0)` in tone map, resolve and prefilter. Applied in O3 and "The exposure the consumers read".
- **Adapt scan race** (Medium): `local_size 1`, serial 256-iteration loop, no `shared`. Applied in "The measurement", Cost, Phase 1.
- **D3D11 spike order** (Medium): Form A (SSBO atomics) then Form B (`shared` local histogram, zeroed, barrier) only if A is slow. Applied in O1, Gap 6, "The measurement", Needs testing, Phase 1, Risks.
- **Readback** (Medium): internal only via `Internal::PostProcessAccess`; Dustlight `--check` on framebuffer mean luma; O10 settled. Applied in O10, O11, Public API, Tests, Needs testing, Phase 4.
- **State pool split** (Low): Phase 1 one state keyed by `Begin` ordinal; `MakeExposureKey`, view key and idle free in Phase 3. Applied in O6, "Per view, not per target", Tests, Phases 1 and 3.
