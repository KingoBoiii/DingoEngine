**Status**: Done. Phase 1 merged in PR #381 (`046887f4`, 2026-12-03); GPU-verified on Vulkan, DX11 and DX12; L5 kept as built. O1–O10 taken as written (owner: "Execute plan").

# Output dither: break up banding in the 8-bit image

The post chain computes in RGBA16F, then the tone map writes the result into an 8-bit target (the swap chain, or the RGBA8 `Ldr` that FXAA reads). Rounding to 256 levels turns smooth, dark or low-contrast gradients (night sky, the procedural sky, froxel fog falloff, vignettes) into visible bands. A small noise added before the rounding trades the bands for fine grain the eye ignores. Nothing in the engine dithers today.

## Open decisions for the owner

- **O1. Default: off.** `Dither.Enabled = false`. Every shipped game and every existing test (`None` within 1/255 of no chain, FXAA flat pixels bit-exact) stays as it is, same rule as anti-aliasing. Dither adds up to 1 step of error by design, so an on-by-default would break the 1/255 guarantee and change every screenshot. *Alternative: on by default for the HDR chain, with the tests loosened to 2/255; revisit at 2.0.*
- **O2. Where it runs: inside the tone map pass, last operation before the write, HDR chain only.** That is the one place a float value is rounded to 8 bits. FXAA, AA-only and MSAA-only draws read and write 8-bit data already, so there is nothing to dither and they are untouched. *Rejected: a separate dither pass (an extra RGBA8 round trip, and it would see already-quantised input) and dithering inside `PostFxaa.glsl` (FXAA's early exit must stay exact).*
- **O3. Dither runs before FXAA** (tone map pass: scene + bloom → exposure → grade → curve → LUT → noise → write into `Ldr` → FXAA). Noise of at most 2/255 (strength 2) is far under FXAA's smallest `k_EdgeThresholdMin` of 0.0312 (`PostFxaa.glsl:33`), so flat pixels still hit the early exit and keep the noise bit-exact; on edges FXAA filters the noise like any detail. The flat-pixel guarantee becomes "equals the dithered chain without FXAA".
- **O4. Pattern: static spatial triangular noise (±1 step, TPDF), from the pixel coordinate; no frame index.** Deterministic, so tests and screenshots are stable, and no temporal shimmer or per-frame uniform write. *Alternative: add a frame index later for temporal dither; not needed here.*
- **O5. Setting: `PostProcessSettings::Dither { bool Enabled; float Strength }`.** `Strength` is in 8-bit steps, default 1, clamped 0..2 (0 = off). Strength 1 TPDF is the standard amount that removes banding without visible grain.
- **O6. Skip when the output is not 8-bit.** The shader's step size comes from the real format of the tone map's destination (`Internal::GetDitherStep`): the format of `Ldr` when FXAA is on (RGBA8 here, so FXAA + float caller still dithers), else the caller's target, else the swap chain's (`Internal::RendererBackend::GetSwapChainColorFormat()`, since `Caller` is null for the swap chain, `PostProcess.cpp:813-816`). 1/255 for RGBA8/BGRA8, 0 (no noise) for float formats and anything unknown.
- **O7. sRGB surface: no dither** (step 0) when the format is an sRGB one. Quantisation steps there are tiny in the dark tones (linear 1/3294 near black), and a flat 1/255 amplitude would be several steps of noise in exactly the area dither is for. Vulkan can fall back to an sRGB surface (`VulkanSwapChain.cpp:39-50`) and the engine otherwise treats it as UNORM, so the real format must be queried (see Gaps 3). *Alternative: scale the amplitude per channel with the sRGB derivative; not worth it for a fallback path.*
- **O8. Showcase: Dustlight's ImGui panel** (`examples/Dustlight/src/ControlPanel.cpp`, beside the AA combo at `:39-57`): a "Dither" checkbox + strength slider, not persisted. Dustlight has the sky and fog gradients.
- **O9. One phase, one PR.** Branch `feat/output-dither`. Version at release (a new API field = a minor release, docs/versioning.md).
- **O10. Noise is edge-preserving.** The noise on each channel is scaled by `clamp(min(c, 1.0 - c) / step, 0, 1)`, so pure black and pure white stay exact (an unscaled TPDF of ±1 step at 0.0 would turn 12.5 % of black pixels into 1/255, and the same at white).

## Sequencing against the sibling plans

This plan lands first. Contract the siblings keep: dither is the **last colour operation before quantisation**, and its amplitude comes from the target's step size.

- **Auto-exposure**: scales the exposure multiplier before the curve (`Tone.y` stays the CPU multiplier); no interaction.
- **Colour grading**: runs in the tone map pass before dither (exposure, grade, curve, LUT, then noise). It must not add its own rounding.
- **HDR display output** (HDR10 / scRGB): the swap chain becomes R10G10B10A2 or RGBA16F. It extends `GetDitherStep` (R10G10B10A2 → 1/1023, float → 0) and `GetSwapChainColorFormat()`, and its output transform (clamp, decode, PQ, 1/1023 dither) includes the same `<DingoEngine/Dither.glsl>`; no other dither code, and no frame index (the pattern is static). With HDR, `Ldr` is RGBA16F, so the tone map step is 0 there by `GetDitherStep(Ldr's format)` and the output transform dithers instead.

## Design

### Current code

- `PostToneMap.glsl:27-32`: `main` samples the scene and bloom, calls `ToneMap(light * Tone.y, ...)`, writes `vec4(..., scene.a)`. No quantisation control.
- `ToneMapData` (std140) is mirrored in `PostProcess.cpp:23-24` and `PostToneMap.glsl:14-18`; the UBO is append-only across the HDR plans (`Tone`, `Bloom`, then `Output`, then the sibling blocks), and this plan appends `Output`; `Bloom` is untouched.
- `PostProcessStack::End` (`PostProcess.cpp:1053-1070`) fills `ToneMapData`, `SetUniformIfChanged` (`:1064`), then draws the tone map into `EnsureLdr(target)` when FXAA is on (`:1065-1066`, `EnsureLdr` at `:531`), else into `data.Caller` with or without `CallerViewport` (`:1067-1070`). FXAA then runs from `Ldr` into the caller (`:1081-1091`).
- AA-only (`Enabled` false): `target.Hdr` is false, the tone map never runs (`:1025`); MSAA-only resolves with hardware (`:1073-1079`). Neither ever rounds from float.
- `PostProcessSettings` (`PostProcess.h:133-147`) holds `Enabled`, `Tone`, `Bloom`, `AmbientOcclusion`, `AntiAliasing`. `FxaaPreset.h` (`Internal::GetFxaaPreset`) is the model for a small, unit-tested internal header.
- Vulkan surface choice: `VulkanSwapChain.cpp:39-50` prefers R8G8B8A8_UNORM, then B8G8R8A8_UNORM, then the sRGB pair.
- Tests: `PostTest.cpp:434-435` (None within 1/255 of no chain), `AntiAliasingTest.cpp:508` (FXAA after the tone map: flat pixels within 1/255 of the chain without it). Both run with dither at its default, off, so they hold unchanged.

### Gaps found

1. Only the tone map pass rounds from float, so it is the only dither site; AA-only and MSAA-only need nothing.
2. The destination format is not yet read at `End`, and `Caller` is null for the swap chain (`PostProcess.cpp:813-816`). Add `Internal::RendererBackend::GetSwapChainColorFormat()` for that case; a caller target's format comes from its framebuffer attachment (`Begin` already needs it for the AA-only scene target); `Ldr`'s format is read from the texture `EnsureLdr` made.
3. The Vulkan sRGB fallback is not distinguishable from UNORM through the swap chain wrapper as the engine treats it today (AA plan, gap 8): `GetSwapChainColorFormat()` returns the real surface format (step 1 checks that the Vulkan swap chain wrapper exposes it, not the engine's UNORM view), so sRGB gets step 0.
4. FXAA's alpha, early exit and the 0..1 clamp of `Ldr` are unchanged; dither must not touch alpha (`scene.a` passes through).
5. Under `CallerViewport` the pattern keys on `gl_FragCoord` (target pixels), so it is stable per output pixel whatever the rectangle.

### Public API

In `include/DingoEngine/Graphics/PostProcess.h`, beside `BloomSettings`:

```cpp
/// Noise added just before the tone-mapped image is rounded to 8 bits, so smooth gradients
/// (sky, fog, vignettes) show fine grain instead of bands.
struct DitherSettings
{
    bool Enabled = false;   ///< Off by default; the output is then exactly what it was without this setting.
    float Strength = 1.0f;  ///< Peak noise in 8-bit steps, clamped to 0..2; 1 is the usual amount.
};
struct PostProcessSettings { ...; DitherSettings Dither; };  ///< Applied by the tone map; needs Enabled.
```

- Only takes effect with `PostProcessSettings::Enabled`; with the chain off or AA-only it is ignored (nothing there rounds from float). Document on the field and on `AntiAliasingSettings` (output stays exact).
- Skipped for float and sRGB targets (O6, O7); `PostProcessStack::Statistics` gets `uint32_t DitheredScenes` (scenes whose tone map applied noise this frame, like `BloomScenes`; several `Begin`s per frame make a bool ambiguous) so tests and F4 can tell "off" from "skipped".
- Internal: `Graphics/DitherStep.h` with `float Internal::GetDitherStep(TextureFormat)` (RGBA8/BGRA8 UNORM 1/255; float, sRGB and unknown 0), `Internal::RendererBackend::GetSwapChainColorFormat()` and `float Internal::GetDitherAmplitude(const DitherSettings&, float step)` (clamps Strength, rejects NaN via `FiniteOr`).
- Shader: `ToneMapData::Output.x` (a new `vec4 Output` appended after `Bloom`; `.yzw` reserved for HDR output) carries `step * strength` (0 = no noise). The noise lives in the engine include `<DingoEngine/Dither.glsl>` (registered in `s_EmbeddedShaders`; the HDR output pass reuses it): `Dither(vec3 c, vec2 fragCoord, float amplitude)` adds `amplitude * (r1 + r2 - 1.0) * clamp(min(c, 1.0 - c) / amplitude, 0, 1)` per channel, with `r1`, `r2` two hashes of `uvec2(fragCoord)` (integer hash, no sin) and one noise value per channel (offset hash), so the grain isn't a gray-only pattern and 0.0 and 1.0 stay exact. `PostToneMap.glsl` calls it after the last colour operation (`ToneMap(...)`, and the grade and LUT when present). `Output.x` is 0 when off, so the branch is uniform and the pipeline never rebuilds.

## Phase 1: output dither

1. `Graphics/DitherStep.h` + `RendererBackend::GetSwapChainColorFormat()` + doctest `test/UnitTests/DitherStepTests.cpp` (formats, clamp, NaN, strength 0).
2. `Dither.glsl` include (register in `s_EmbeddedShaders`), `Output` appended to `ToneMapData` (`PostProcess.cpp:23-24`, `PostToneMap.glsl:14-18`), and the `PostToneMap.glsl` call; comment the one load-bearing why (noise before rounding, after the tone curve). Bump `k_ShaderCacheFormatVersion` (`NvrhiShader.cpp`) only if the compile options change; a changed source hashes itself, check at step 2.
3. `PostProcess.h`/`.cpp`: `DitherSettings`, `Statistics::DitheredScenes`, write `Output.x` in `End` (`:1062` next to `Bloom.x`) from `GetDitherStep` of the destination's real format (`Ldr`'s when FXAA is on). The statistics reset clears `DitheredScenes`.
4. Fix the F4 "Post chain" row to show `Dither on/off/skipped` (`Statistics::DitheredScenes`).
5. Dustlight `ControlPanel.cpp`: checkbox + slider.
6. Docs (below), rendering.md "## Post chain" bullet, build, run `--test=post`, `--test=antialias`.

## Tests

- **Unit (doctest)**: `DitherStepTests.cpp` as above.
- **Post Test (`--test=post`)**, new section near `PostTest.cpp:434`:
  - Default off: the existing checks (None within 1/255, `m_SceneOffPixels` exact for a disabled `Begin`) are unchanged and are the proof.
  - Banding: a dark horizontal gradient (0 to ~10/255, `None`, exposure 0). Undithered: at most 11 distinct levels per row; dithered: the mean over each 16-px column block tracks the true ramp within 0.25/255 where the undithered mean is off by more than 0.4/255 (average of the same rows of both outputs vs the exact float ramp), alpha untouched, worst pixel within 2/255 of the undithered one.
  - Determinism: two renders with identical settings are byte-identical.
  - Strength 0 and `Enabled` false give the undithered bytes exactly.
  - Edges exact: flat 0.0 and 1.0 patches stay exactly 0 and 255 with dither on at strength 2; a patch at 0.5/255 does move.
  - `Statistics::DitheredScenes` is 1 when applied, 0 when off or skipped.
  - `--dither[=strength]` flag beside `--tonemap=`.
- **Antialiasing Test (`--test=antialias`)**, near `AntiAliasingTest.cpp:508`: dither + FXAA after the tone map leaves flat pixels equal to the dithered chain without FXAA (tolerance 0) and filters edges as before; AA-only and MSAA-only with `Dither.Enabled` set are byte-identical to the same without it (ignored).
- No `--check` example mode needed; the Dustlight toggle is visual.

## Docs

- `docs/post-processing.md`: a "Dither" section after "The tone curves" (line ~49-64 area) and a note in "Turning it on" (the settings table); in "Limits" (`:301`): dither is ignored without the chain, skipped on float and sRGB targets, adds up to 1 step by design so the `None`-within-1/255 statement holds only with it off; static pattern, no temporal variation; FXAA keeps the noise on flat pixels.
- `.claude/reference/rendering.md` "## Post chain": one bullet (site, step source, `Output.x`, `Dither.glsl`, default off).
- `///` docs for every new public declaration; `doxygen docs/Doxyfile` leaves `warnings.txt` empty.

## Showcase

Dustlight (`examples/Dustlight`): "Dither" checkbox and "Strength" slider in the ControlPanel, shown with the sky/fog, with the AA combo still working (dither + FXAA combination).

## Needs testing on a real GPU

- Vulkan, DX11, DX12: `--test=post` (banding check, determinism) and `--test=antialias` (dither + FXAA flat pixels), in Release or Distribution.
- Visual check, Dustlight with the sky and fog at dark exposure: no bands, grain not objectionable at 1.0, on a 4K and a 1080p display; screenshots before/after.
- The Vulkan fallback to an sRGB surface (if a machine picks it): dither correctly skipped, no strong noise in darks.
- D3D11/D3D12: integer hash gives the same bytes as Vulkan (the three backends compile the same GLSL through SPIRV-Cross; compare the dithered gradient output across backends).
- Cost: one hash per pixel in an existing pass, expected unmeasurable; one Dustlight capture on and off.

## Limits

- Only the HDR chain dithers; an AA-only or MSAA-only frame is already 8-bit.
- Not on float targets (nothing to hide) or sRGB surfaces (see O7).
- Static spatial pattern: no temporal averaging, and it does not follow moving content. A game that composites its own 8-bit layers over the result after `End` (the 2D overlay) is not dithered.
- Adds up to 1 step of error (2 at strength 2), none at pure black or white, and visible grain at strength above ~1.5; it cannot restore bands already baked into an 8-bit source texture.
- Screenshot or video capture compression can partly remove the grain.

## As built (2026-12-03)

- `TextureFormat` has no BGRA or sRGB values, so the swap chain reports its format through a new `virtual TextureFormat Internal::SwapChain::GetColorFormat()` (default RGBA8_UNORM, the D3D11/D3D12 format). `VulkanSwapChain` returns RGBA8_UNORM for an RGBA8/BGRA8 UNORM surface and `Unknown` for the sRGB fallback, so `GetDitherStep(Unknown)` = 0 covers O7. The HDR output plan extends `GetColorFormat` and `GetDitherStep` instead of a new enum.
- `GetDitherAmplitude`: a NaN or infinite `Strength` falls back to 1 (the default, as `FiniteOr` elsewhere in `PostProcess.cpp`); a non-finite step gives 0.
- `Dither.glsl`: a lowbias32-style integer hash; six salted 24-bit uniforms per pixel (two per channel). No include guard, like `ToneMapping.glsl`.
- Scene files: `DitherSettings` joins the serializer's `Fields` list (`PostProcess.Settings.Dither {Enabled, Strength}`; `PostProcessSettings`/`PostProcessComponent` size asserts 76 → 84). Older files without the key load with dither off. SceneDebug shows a "Dither" row.
- F4 "Post chain" shows "N dithered" in the Scenes line; "skipped" is not shown, since the panel doesn't see the settings (Post Test's panel does).
- Tests deviate in two places: the banding block is 4 px wide over 16 identical rows, not 16 px (no 16-px block of the 256-px ramp is off by more than 0.4/255 undithered, so the check would assert nothing); the dither + FXAA flat set is decided from the undithered chain (from the dithered image only pure black and white would count as flat).
- Verified 2026-12-03, Debug: 372 unit tests pass; `--test=post` (34 pass) and `--test=antialias` (39 pass) on Vulkan, DX11 and DX12 with identical counts, no VUIDs or D3D12 debug-layer items. Control with `Dither()` returning `color`: the banding, ramp-changed, half-step patch and AA "dither changes pixels" checks fail; the dither + FXAA flat check still passes (expected, it compares two equally undithered images).

- Pre-push review (engine-reviewer, 2026-12-03): no High. Fixed: M1 (the dither + FXAA check now also requires ≥ 5000 flat pixels that carry noise; it fails under the control), M2 (Scene Files round-trips `Dither`), L1 (gradient material 16 writes a frame), L2 (a swap chain set explicitly as the render target reads `GetSwapChainColorFormat`, not its empty attachment list), L3 (`GetDitherStep(R8)` = 1/255), L4 (docs: FXAA's intermediate is dithered whatever the target's format; `AntiAliasingSettings` note), L6 (separate FXAA-only and MSAA-only counters). Left as designed: L5, the O10 fade below one amplitude keeps values under ~0.25/255 at 0, so the darkest step keeps a hard edge; the alternative is full noise unless `c <= 0 || c >= 1`. Owner kept L5 as built (2026-12-03).
- After the fixes: unit tests pass; `post` 34, `antialias` 39, `files` 66 pass on Vulkan, DX11 and DX12.
- Dustlight also takes `--dither[=strength]` (0 to 2), for hands-free captures. Release Vulkan, `--freeze --time=18.4`: strength 1 changes 71% of pixels by at most 2/255 and turns the lantern glow's contour rings into grain (visible with contrast ×8); strength 2 changes 93% by at most 3/255.

## Review (2026-12-02)

From `.claude/reviews/2026-12-02-hdr-pipeline-plans-review.md`:

- **X1**: `Output.x` replaces `Bloom.y` (Design, Public API shader bullet, Phase 1 steps 2-3, rendering.md bullet).
- **X4**: pass order and FXAA margin (O3, Sequencing); step from the destination's real format via `GetDitherStep` (O6, Gap 2, Phase 1 step 3); shared `<DingoEngine/Dither.glsl>` in `s_EmbeddedShaders` (Public API, Phase 1 step 2); no frame index (Sequencing).
- **X7**: `Internal::RendererBackend::GetSwapChainColorFormat()` (O6, Gaps 2-3, Public API, Phase 1 step 1).
- **Output dither, Low**: edge-preserving noise scale (O10, Public API shader bullet) with the 0.0/1.0 exactness test (Tests); `Statistics::DitheredScenes` replaces `Dithered` (Public API, Phase 1 steps 3-4, Tests).
