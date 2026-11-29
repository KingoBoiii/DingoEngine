**Status**: open — Phase 1 (FXAA) `b295af49` + `29f25bc2`; Phase 2a (MSAA plumbing) `95beae21` + `7ab49b73`; Phase 2b (MSAA in the chain) `79cf311f` + `4b2f501f`, all pushed; Phase 3 (Dustlight showcase) built, awaiting the owner's live look; then the milestone PR

# Anti-aliasing: FXAA, then MSAA

The engine has no anti-aliasing: every target renders at 1 sample (`VulkanFramebuffer.cpp:93/:121` hard-code `e1`), there are no motion vectors, and nothing in the public API asks for AA.

## Owner's decisions (2026-11-29)

- **O1. FXAA first, then MSAA (2x/4x/8x).** TAA is out of scope (needs jitter, a velocity target on every draw path and a history buffer).
- **O2. AA works with the post chain off.** Turning AA on alone makes the 3D pass draw into a scene target and resolves/FXAAs into the caller's target. Away from edges the frame is bit-identical to no AA.
- **O3. Weighted MSAA resolve in the HDR path.** The HDR chain resolves with a luma-weighted shader (Karis: `sum(c / (1 + luma)) / sum(1 / (1 + luma))`) so bright edges don't get dark halos. The AA-only LDR path uses the plain hardware resolve (exact, needed by O2).
- **O4. No public `FramebufferParams::SampleCount`.** Multisampled framebuffers stay internal; games get MSAA through `PostProcessStack::Begin` on any target.
- **O5. AA-only keeps raymarch fog volumes and soft particles off**, exactly as without the chain today.
- **O6. Showcase: Dustlight's ImGui control panel** (`examples/Dustlight/src/ControlPanel.cpp`): an Off / FXAA (Low/Medium/High) / MSAA 2x/4x/8x combo. Not persisted.
- Off by default everywhere: every shipped game looks the same unless it opts in.

## Further decisions (designer's recommendations, accepted with the above)

- **D1. Modes are exclusive** (`None`, `FXAA`, `MSAA`), not flags. MSAA + FXAA together doubles the test matrix for little gain.
- **D2. Setting lives in `PostProcessSettings`**, beside Bloom/AO. `Enabled` keeps meaning "the HDR chain"; `Begin` takes effect when `Enabled || AntiAliasing.Mode != None`. *Rejected: an `AntiAliasingComponent` or a global `Renderer::SetAntiAliasing` — viewport sizing, the per-`Begin` target cache and the depth restore already live in the stack.*
- **D3. Alpha-to-coverage deferred.** No lit or PBR shader discards; only `DingoUI.glsl:102` and `VolumeRaymarchComposite.glsl:71` do. `NvrhiPipeline.cpp:132` stays false.
- **D4. Branch `feat/anti-aliasing`, one PR with a phases checklist.** Version decided at release.

---

## Design (engine-designer, 2026-11-29)

### Current code

- **Swap chain.** Vulkan has its own framebuffer per swap-chain image (`VulkanSwapChain.cpp:540` → `VulkanFramebuffer`, own render pass `VulkanFramebuffer.cpp:72-161`, own D32 `:28-38`, wrapped by `createHandleForNativeFramebuffer` `:67`); D3D uses `NvrhiSwapChainFramebuffer`. MSAA never targets the swap chain, so `e1` stays.
- **Pipelines.** Every 3D pipeline is built in `Material::GetRenderPass` (`Material.cpp:384-471`), keyed by `framebuffer->GetId()` (`:50`): lit, PBR, skinned, instanced, static batches, translucent, sky, particles, debug lines, AO apply, raymarch composite. Renderer2D (`Renderer2D.cpp:699/744/773`) and DingoUI (`DingoUIBatcher.cpp:92`) key by `GetFramebufferFormatKey`, which already mixes in `sampleCount` (`NvrhiFramebuffer.cpp:114`).
  - **Invariant: a Framebuffer's sample count is fixed for its life; `Resize` keeps it.** The id then implies the count, so no per-sample-count pipeline list is needed.
- **NVRHI.** Sample count reaches pipelines through `FramebufferInfo` (`vendor/nvrhi/src/vulkan/vulkan-graphics.cpp:485`, `d3d12-graphics.cpp:113`). `resolveTexture` exists on all three backends (`vulkan-texture.cpp:539`); colour only, so depth needs a shader.
- **Shaders.** GLSL → SPIR-V → SPIRV-Cross HLSL → `D3DCompile` SM5 (`ShaderCompiler.cpp:390-470`). `texture2DMS` + `texelFetch(tex, ivec2, s)` under `GL_EXT_samplerless_texture_functions` (already used, `VolumeRaymarch.glsl:11`) should map to `Texture2DMS<float4>.Load`.

### Gaps found

1. `TextureParams` has no sample count (`NvrhiTexture.cpp:176-188`) and `Reinitialize` replaces `m_Params` (`:224`): the count is an `NvrhiTexture` member outside `TextureParams`.
2. Passes bind multisampled resources directly: AO sample/blur bind the raw D32 (`PostProcess.cpp:244-247`), the depth restore too (`:765`), bloom prefilter and tone map bind attachment 0 (`:381`, `:497`).
3. `AcquireTarget` matches only on size and resizes an idle target in place (`PostProcess.cpp:457-479`): a 4x target reused as 1x keeps its id and its cached pipelines.
4. "Post chain present" is `IsActive() && GetSceneTarget() == target` (`Renderer3DVolumetrics.cpp:151`, `:430`, `ParticleRenderer.cpp:388`, `Renderer3D.cpp:710`, `:1978`): AA-only would quietly turn on raymarch volumes and soft particles (breaks O5).
5. NVRHI's Vulkan `resolveTexture` doesn't add its textures to the command buffer's references (same as clears, rendering.md "Clears keep their target alive"): use the `setTextureState` + `commitBarriers` pattern of `NvrhiCommandList.cpp:108-115`.
6. No sample-count query: only `SupportsWireframe` (`GraphicsContext.h:52`, `VulkanGraphicsContext.cpp:546`); `nvrhi::FormatSupport` has no sample bits (`nvrhi.h:264-282`).
7. `TargetBytes` assumes one sample of RGBA16F + D32 (`PostProcess.cpp:426-428`).
8. Vulkan can fall back to an sRGB surface (`VulkanSwapChain.cpp:42-43`): the RGBA8 UNORM intermediate is then not bit-identical. Goes under Limits.
9. The tone map passes `scene.a` through (`PostToneMap.glsl`, last line): FXAA outputs the centre pixel's alpha.
10. `PostProcess.h:100` starts with `//` inside the `///` class doc: fix in Phase 1 (same file).

### Public API

In `include/DingoEngine/Graphics/PostProcess.h`, beside `BloomSettings`:

```cpp
enum class AntiAliasingMode { None, FXAA, MSAA };      // MSAA added in Phase 2b
enum class FxaaQuality { Low, Medium, High };          // FXAA 3.11 presets 10 / 12 / 29
struct AntiAliasingSettings {
    AntiAliasingMode Mode = AntiAliasingMode::None;
    FxaaQuality Fxaa = FxaaQuality::Medium;
    uint32_t MsaaSamples = 4;                           // 2/4/8; Phase 2b
};
struct PostProcessSettings { ...; AntiAliasingSettings AntiAliasing; };
```

- **AA-only mode** (`Enabled` false, `Mode != None`): a scene target in the caller's colour format (RGBA8_UNORM for the swap chain, else `GetAttachment(0)`'s), no AO, bloom or tone map; then resolve/FXAA/copy into the caller, then the depth restore. Blending at the caller's precision, so non-edge pixels are bit-identical.
- `PostProcessComponent` carries the settings unchanged; only `SceneRenderer.cpp:69` (`post->Settings.Enabled`) changes.
- `GetSceneTarget()` documents that under MSAA its attachments are multisampled and can't be sampled or read; `ReadPixels`, `Upload` and `Material::SetTexture` refuse them with an error.
- Internal: `Internal::CreateMultisampleFramebuffer(params, samples)` in `Graphics/FramebufferFormat.h`.

### FXAA

- `PostFxaa.glsl` (new rows in `s_EmbeddedShaders`): FXAA 3.11 PC written fresh, credit in the notices. Luma from rgb (alpha survives). Only `textureLod`/`textureLodOffset` (no gradient-in-loop HLSL errors X3570/X4014), linear `Renderer::GetClampSampler` (`Renderer.h:208`). Preset is a define `DE_FXAA_PRESET` 10/12/29: three lazily made `FullscreenShader`s. Early exit returns the centre texel, so non-edge pixels are exact.
- **HDR chain**: bloom → tone map into a per-`SceneTarget` LDR intermediate (`Ldr`, RGBA8, viewport-sized; the swap chain can't be sampled) → FXAA from `Ldr` into the caller with `CallerViewport` (`PostProcess.cpp:742-745` pattern) → depth restore.
- **AA-only**: FXAA reads the LDR scene target directly.
- HUD: SceneRenderer draws 2D after `End` (`SceneRenderer.cpp:87-100`), so it is never FXAA'd.
- Cost ≈ one fullscreen pass + one RGBA8 write/read, ~0.2–0.4 ms at 4K. GPU timer `AA` inside `Post`.

### MSAA

1. **Capability.** Internal `GraphicsContext::GetSupportedSampleCounts()` mask at init: Vulkan `vkGetPhysicalDeviceImageFormatProperties` (RGBA16F, RGBA8, D32 with the real usages, sampled depth included); D3D11 `CheckMultisampleQualityLevels` + `CheckFormatSupport` (`MULTISAMPLE_RENDERTARGET/RESOLVE/LOAD`, `R32_FLOAT` LOAD); D3D12 `CheckFeatureSupport(MULTISAMPLE_QUALITY_LEVELS / FORMAT_SUPPORT)` via `getNativeObject`. Pure `Internal::PickSampleCount(requested, mask)`: highest supported ≤ request, else lowest above, else 1 (off), one warning. llvmpipe reports {1, 4}, which exercises the fallback.
2. **Plumbing.** `NvrhiTexture::m_SampleCount` → `setSampleCount` + `Texture2DMS`, quality 0, survives `Reinitialize`. `NvrhiFramebuffer` passes it to its attachments. `NvrhiPipeline.cpp:124-129` sets `multisampleEnable = sampleCount > 1` (D3D lines then match Vulkan). New `CommandList::ResolveTexture(dst, src)` (`CommandList.h:51`), putting the initial state back as `ClearTexture` does (gap 5).
3. **Scene-target variants.** `AcquireTarget` matches on (size, kind HDR/LDR + format, samples); resize-in-place only within the same kind and count. A count change makes a new target: a one-time pipeline rebuild per material.
4. **Colour resolve.** HDR chain: `PostResolve.glsl` with `DE_RESOLVE_WEIGHTED` (O3), `texelFetch` every sample, Karis weights, into a single-sample `Resolved` (RGBA16F) that bloom and the tone map bind. Sample count is a define (2/4/8), one shader each. AA-only LDR: hardware `ResolveTexture` (exact).
5. **Depth.** `PostDepthCopy.glsl` gets `DE_DEPTH_MULTISAMPLE` (sample 0 into the existing R32F copy). Under MSAA the AO sample/blur and the depth restore bind the copy, not the D32; `End` refreshes the copy before the restore. Raymarch (`Renderer3DVolumetrics.cpp:724-736`) and soft particles already read the copy. AO apply and raymarch composite draw into the multisampled target (replicated to covered samples, fine). Shadow atlas and probes stay 1x.
6. **AA-only gating (O5).** `Internal::PostProcessAccess::HasHdrSceneTarget(post, target)` replaces the tests in gap 4; bloom and AO gated on `Enabled` (`PostProcess.cpp:609`, `:716`).
7. **Readback and stats.** Readback reads the caller only. `TargetBytes` × sample count (1440p: 4x HDR ≈ 177 MB vs 44 MB; 8x at 4K ≈ 0.8 GB).

### Tests

- **New case** `AntiAliasingTest` (`--test=antialias`, `--aa=fxaa|msaa2|msaa4|msaa8`) in `test/src/Tests/Renderer/` (`PostTest.cpp` is already 35 KB). Readback of the caller:
  1. AA None + chain off is bit-identical to no `Begin`.
  2. A 30°-rotated unlit white quad on black: FXAA and MSAA each have > N edge pixels strictly between 0 and 1; no-AA has only 0 and 1. Pixels > 2 px from the edge bit-identical to no-AA (AA-only).
  3. HDR chain `None` tone map + FXAA within 1/255 of chain-off away from edges.
  4. A 2D quad drawn after `End` stays binary (HUD not AA'd).
  5. A split viewport leaves the other half untouched.
  6. MSAA depth restore hides a later quad drawn behind it.
  7. The AO crease still darkens under MSAA.
  8. HDR weighted resolve: a 1-px bright (luma 50) line on dark keeps no edge pixel darker than both neighbours (no halo); plain resolve would fail it.
  9. 8x and 2x on llvmpipe fall back to 4 (stats + one warning).
- **Render Target Test** (`--test=target`): an internal 4x framebuffer clears, draws and resolves; `ReadPixels` on it is refused.
- **Doctests**: `PickSampleCount`, FXAA preset table, `AcquireTarget` match key as a pure function.

### Needs testing on a real GPU

- D3D12 Texture2DMS SRV over typeless R32, RESOLVE_SOURCE/DEST barrier noise, #821 on the MSAA depth clear.
- Vulkan `VUID-vkCmdResolveImage-*` on AMD.
- D3D11 `ResolveSubresource` of RGBA16F.
- Sample positions differ by vendor: checks test ranges, not values.
- Lines and wireframe under MSAA on each backend.
- 8x at 4K memory.
- FXAA and MSAA look, and Dustlight with each mode, on all three backends.

---

## Phase 1: FXAA

- API with `None`/`FXAA` only; AA-only LDR scene target; `Ldr` intermediate; `PostFxaa.glsl`; `HasHdrSceneTarget` gating; `SceneRenderer.cpp:69` condition; stats + F4 panel (`ImGuiDebugPanels.cpp:518`); GPU timer `AA`; fix `PostProcess.h:100`.
- Tests: `AntiAliasingTest` checks 1–5; preset doctest.
- Docs: `docs/post-processing.md` (new "Anti-aliasing" section, Costs, Checking it, Limits incl. sRGB fallback), `docs/scenes-and-ecs.md`, `docs/volumetrics.md`, `docs/particles.md` (AA-only isn't the post chain), rendering.md "Post chain".

### Phase 1 as built (2026-11-29)

- No `THIRD-PARTY-NOTICES` row for FXAA: the shader is written fresh from the published FXAA 3.11 description, with no NVIDIA source text, and `scripts/notices/components.txt` needs a licence text per row. The credit lives in the `PostFxaa.glsl` header and `docs/post-processing.md`.
- The test case is "Antialiasing Test" (`--test=antialias`), also in `scripts/verify/make-jobs.ps1`.
- FXAA snaps its centre and neighbour taps to texel centres, so a fractional caller viewport doesn't blur the view; only the edge search and the final tap filter.
- HDR chain + FXAA tone-maps into an RGBA8 intermediate, so a float caller gets 0..1 output (in Limits).

## Phase 2a: MSAA plumbing

- Capability query on all three backends; multisampled texture and framebuffer (internal); `ResolveTexture`; refusals (`ReadPixels`, `Upload`, `SetTexture`); `multisampleEnable`.
- Tests: Render Target Test checks; `PickSampleCount` doctest.
- Docs: rendering.md "Render targets and readback".

### Phase 2a as built (2026-11-29)

- The sample-count mask is per `TextureFormat` (bit N = N samples, `VkSampleCountFlags` layout), internal on `NvrhiGraphicsContext`; `CreateMultisampleFramebuffer` checks each attachment's own format plus D32 and returns nullptr if any is unsupported. The 7900 XTX reports 1/2/4/8 on all three backends.
- `ValidateMultisampleParams` (Texture2D, one layer, one mip, no storage, no initial data) runs from both `CreateMultisampleTexture` and `NvrhiTexture::Reinitialize`.
- `ResolveTexture` is colour only, restores the source to the state it was in before (D3D12 dedupes the framebuffer in `setGraphicsState`, so `initialState` would leave a later draw into an SRV-tracked target) and the destination to `initialState`.
- Public `Material::SetTexture` refuses multisampled textures; Phase 2b's resolve and depth-copy passes bind them through `Internal::MaterialAccess::BindTexture`. A slot switching between multisampled and not rebuilds pipelines.
- Also refused: `CopyTexture` with mismatched sample counts, `TextureReadback::Read` on a multisampled source. Renderer2D / DingoUI / ImGui / RenderPass / ComputePass bindings are not guarded yet: Phase 2b, when `GetSceneTarget()` can return multisampled attachments.
- Render Target Test: 41 checks, three expected `[error]` refusal lines (in `gpu-test.ps1` `$knownErrors`); no test log line may contain the literal "LOG ERROR" or "[error]", which the CI and GPU runners grep.

## Phase 2b: MSAA in the chain

- `MSAA` enum value + `MsaaSamples`; target variants; weighted HDR resolve (`PostResolve.glsl`) and hardware LDR resolve; MS depth copy; AO and restore rebound to the copy; AA-only MSAA path; `TargetBytes`.
- Tests: `AntiAliasingTest` checks 6–9 and the MSAA variants of 2, 4, 5; match-key doctest.
- Docs: `docs/post-processing.md` MSAA, costs and memory table; rendering.md.

### Phase 2b as built (2026-11-29)

- **AA-only resolve (item 4).** The hardware resolve goes straight into the caller only when the caller has a colour attachment, no `Renderer::SetViewport`, one sample, the scene target's format and size; otherwise it resolves into a single-sample `Resolved` and copies with a `DE_RESOLVE_COPY` fullscreen draw (viewport-aware). Chosen over always copying because the direct case (an offscreen target) stays exact and costs no extra draw, and over a direct-only path because the swap chain can't be a resolve destination and a viewport needs a sub-rectangle. The intermediate adds 4 bytes a pixel only when used.
- **Guards without a public API change.** A thread-local `Internal::MultisampledBindingScope` (`SampleCount.h`), opened only by `Material`'s internal `SetTexture` loops, lets a material bind a multisampled texture; `NvrhiRenderPass`/`NvrhiComputePass::SetTexture` refuse it outside the scope. Renderer2D, DingoUI and ImGui guard at their entries, log once per site and draw white (or the font atlas).
- **Fallback.** `MsaaSamples` is clamped to 2..8; the mask is the colour format AND D32; one warning per distinct (request, mask). A pick of 1 skips AA-only and runs the HDR chain single-sample; a failed multisample framebuffer retries at 1. `Statistics::AntiAliasing` reports `None` when the pick is 1.
- **Depth.** AO and the restore bind the R32F copy (sample 0) under MSAA; the copy is refreshed at `End` before the restore.
- **Check 8 reinterpreted.** "No pixel darker than both neighbours" on a 1-pixel line is nearly vacuous (a single line can't make a local minimum even with a plain resolve), so it stays as the no-halo check, and a decisive one is added: with a luma-50 line and tone operator `None`, a 4x weighted resolve leaves more than 60 edge pixels strictly between black and white (a plain average saturates them). Needs 4x or more; skipped with an info line below that.
- **Check 9 is driven off the device mask.** The 7900 XTX supports 2/4/8 for RGBA8, RGBA16F and D32 on all three backends, so the fallback itself isn't exercised there; only that the stats report the pick `ChooseMsaaSamples` predicts (an info line says so). llvmpipe (4 only) would exercise it.
- **Tests.** `SceneTargetKeyTests.cpp` (3 doctest cases, 281 of 281 pass). Antialiasing Test: 29 checks. Render Target Test: 41. `gpu-test.ps1 -Tests "--test=target@30;--test=antialias@30"` on Vulkan (validation layer), DX11, DX12: all pass, no VUIDs, D3D12 debug layer clean. `--aa=msaa4` and `--aa=msaa8` live on Vulkan and DX12: 29 pass each. New expected error line (Renderer2D refusal) added to `$knownErrors`.
- All four open GPU risks passed: D3D12 multisampled depth SRV, Vulkan resolve validation, AO Multiply blend into the multisampled target, D3D11 RGBA16F resolve.
- Memory table in docs/post-processing.md is computed from `TargetBytes` at 1920 x 1080.

#### Review fixes (2026-11-29)

- A refused multisampled texture in `RenderPass`/`ComputePass::SetTexture` now binds `Renderer::GetWhiteTexture()` instead of returning, so the binding set stays complete; one error per pass.
- The weighted resolve takes the tone map's exposure: `ResolveData` uniform (`exp2(Tone.Exposure)`, `SetUniformIfChanged` in `End`), weight `1/(1 + luma * exposure)`, NaN read as black, Inf clamped to 65504. Tests: the bright-line checks also at +3 EV and -2 EV (a mutation with the exposure ignored fails the +3 EV check: 0 edge pixels between black and white against 154). The -2 EV check does not tell the two apart: with the exposure ignored the edge pixels stay between black and white there too.
- A failed `CreateMultisampleFramebuffer` is remembered per (kind, size) and not retried. An idle target of the same kind and size at another sample count is freed when a new one is built. `PickMsaaSamples` returns 1 for a format the hardware can't resolve (`IsMsaaResolvableFormat`; no integer `TextureFormat` exists today, so defensive). A skipped `Begin` updates `Stats.MsaaSamples` and `Stats.AntiAliasing`.
- Antialiasing Test: HDR + MSAA inside a viewport, the line checks at +3 and -2 EV (35 checks per backend); the halo check's message now says it is a sanity check.

## Phase 3: showcase

- Dustlight `ControlPanel.cpp`: Anti-aliasing combo (Off / FXAA Low/Med/High / MSAA 2x/4x/8x, showing the count actually picked after fallback).
- Docs and release notes.

### Phase 3 as built (2026-11-29)

- `ControlPanel.cpp`: an `Anti-aliasing` combo under the bloom sliders, driven by a preset table (Off, FXAA Low/Medium/High, MSAA 2x/4x/8x) that writes `Mode`, `Fxaa` and `MsaaSamples` on the camera's `PostProcessComponent`. Settings that match no preset show "Custom".
- Under MSAA a line reads `PostProcessStack::GetStatistics()`: "Using Nx", "Using Nx (device fallback)" when the pick differs from the request, or "MSAA not supported here: off" when `Stats.AntiAliasing` is `None`.
- Not persisted (O6). `docs/post-processing.md` names the showcase at the end of the Anti-aliasing section.
- Release build of Dustlight clean on Windows; no new test (UI only).

## Follow-ups (not in this plan)

- TAA (jitter, velocity target, history).
- Alpha-to-coverage once a cutout material exists.
- Public multisampled framebuffers (O4 says no for now).
