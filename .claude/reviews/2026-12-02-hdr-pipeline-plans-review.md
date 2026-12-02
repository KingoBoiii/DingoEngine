# HDR pipeline plans: review (Fable, 2026-12-02)

Plans reviewed, in landing order: `.claude/plans/2026-12-01-output-dither-plan.md`, `-auto-exposure-plan.md`, `-colour-grading-plan.md`, `-hdr-display-output-plan.md`. A read of plans against code; nothing built or run. Line anchors spot-checked in `PostProcess.cpp`, `Renderer.cpp`, the shaders and `VulkanSwapChain.cpp` were accurate.

**Verdict:** all four are buildable but not as written: three High findings change shader maths or bindings, and plans 2–4 each need their `ToneMapData` section rewritten.

## Fix status

- 2026-12-02: all findings below applied to the four plan files (see each plan's "Review (2026-12-02)" note).

## Cross-plan decisions (apply first)

**X1 (High) One `ToneMapData`, one shader, one material.** Append-only, in landing order:

```
vec4 Tone;      // x op, y MANUAL exposure multiplier (CPU exp2, as today), z knee, w white
vec4 Bloom;     // x intensity
vec4 Output;    // [dither] x = dither amplitude (step*strength, 0 = off); [HDR] y = encoded peak E (<= 1 means SDR)
vec4 Exposure;  // [AE] x = auto flag
vec4 GradeWb, Lift, Gamma, Gain, GradeParams;  // [grading]
```

- Dither stops using `Bloom.y` and appends `Output`.
- HDR drops `ToneMapHdrData`, `DE_TONEMAP_HDR` and `target.ToneMapHdr`. It fills `Output.y`, and the shader branches `Output.y > 1.0 ? ToneMapHdr(...) : ToneMap(...)`. SDR stays bit-identical because the uniform branch runs the old expression. A second material would duplicate the bloom-slot flag, the LUT slot and the exposure-buffer re-point per target.

**X2 (High) Binding collision.** `Material.cpp:479` binds texture slot `i` at `textureBase + 2i`, so slot 2 is bindings 5/6. Auto-exposure put `ExposureState` at 5 and grading put the LUT at 5/6.
- `ExposureState` goes to binding 9 in `PostToneMap.glsl`, the bloom prefilter and `PostResolve.glsl`. Its other planned bindings (3, 2) also fall on slot-formula bindings.
- The LUT is material slot 2 (bindings 5/6).

**X3 (High) Grade order.**
- The parametric grade runs before the curve in both modes.
- The LUT is sampled after the curve, inside the tone-map pass, never in the output transform.
  - SDR: `mix(t, lut(t), s)`.
  - HDR (`Output.y > 1`): `out = max(hdr + s * (lut(saturate(sdr)) - saturate(sdr)), 0)`, with `sdr = ToneMap(x)` and `hdr = ToneMapHdr(x)`. This equals the SDR result below the knee, and at E = 1 it reduces to the SDR formula.
- HDR test: an identity LUT under simulation gives the same codes, and an inverted LUT on a patch below the knee equals the SDR result.

**X4 (Medium) Pass order.**
- Tone-map pass: scene + bloom → exposure → grade → curve → LUT → dither (`Output.x`) → write.
- Then FXAA reads `Ldr`, the UI draws into the composite, and the output transform does clamp → decode → PQ → 1/1023 dither.
- The 8-bit step comes from the actual destination format: `GetDitherStep(Ldr's format)`, not "always 1/255", because HDR makes `Ldr` RGBA16F.
- The noise moves to an engine include `<DingoEngine/Dither.glsl>`, registered in `s_EmbeddedShaders` in dither Phase 1. HDR D5 reuses it.
- No frame index: the HDR output pass's `Frame` vec4 is deleted, since the dither pattern is static.

**X5 (Medium) Bloom threshold.** The threshold scales only by the adapted part: `brightness * (auto ? exp2(adaptedEV) : 1.0)`. Manual `Tone.Exposure` never moves it, so the auto-off path is bit-identical at any manual exposure and no existing game changes.

**X6 (High) Display-referred maths.** The scene target holds sRGB-encoded values (`PostProcess.h:17-19`, `Renderer3D_Pbr.glsl:244`), and exposure multiplies encoded values.
- Auto-exposure `Key = 0.18` on encoded luma is linear 0.027, about 2.7 stops too dark. Use `Key = 0.46` (`LinearToSrgb(0.18)`).
- State that metering and EV are in encoded units; one encoded stop is about 2.4 linear stops.
- Narrow the defaults: histogram −8..+5, auto clamp −1.5..+3.
- Grading's contrast pivot becomes 0.46 for the same reason.
- HDR's maths is right: it decodes with `SrgbToLinearExt` before PQ. E ≈ 1.995, the PQ reference points, code 594 and the ACES junction were recomputed and match.
- `Key` does not scale with paper white.

**X7 (Low) Swap-chain format accessor.** The dither plan adds `Internal::RendererBackend::GetSwapChainColorFormat()`, needed because `Caller` is null for the swap chain (`PostProcess.cpp:813-816`); HDR extends it.

## Output dither

- **Medium:** apply X1 (`Output.x`, not `Bloom.y`) and X4 (step from `Ldr`'s real format; shared `Dither.glsl` include).
- **Low:** a TPDF of ±1 step at exactly 0 turns 12.5 % of pure-black pixels into 1/255, and the same happens at white. Scale the noise per channel by `clamp(min(c, 1.0 - c) / step, 0, 1)`, and add a test that 0.0 and 1.0 patches stay exact.
- **Low:** `Statistics::Dithered` (a bool) is ambiguous with several `Begin`s. Use `DitheredScenes`, like `BloomScenes`.
- Checked: FXAA's smallest `k_EdgeThresholdMin` is 0.0312 (`PostFxaa.glsl:33`), against at most 4/255 at strength 2.

## Auto exposure

- **High:** X6 (key, units, ranges, tests 2 and 4) and X2 (binding 9).
- **Medium:** keep `Tone.y` as the CPU `exp2` multiplier (`PostProcess.cpp:1058`). GPU `exp2` isn't bit-equal to `std::exp2`. Use `mult = Tone.y * (Exposure.x > 0.5 ? exp2(adaptedEV) : 1.0)`, the same in the resolve and the prefilter.
- **Medium:** the in-place Hillis–Steele scan races. Make the adapt pass `local_size 1` with a serial 256-iteration loop: no `shared`, no barriers.
- **Medium:** the D3D11 spike goes in this order:
  - Form A: SSBO `atomicAdd` only (`RWByteAddressBuffer.InterlockedAdd`).
  - Form B: a `shared` local histogram, only if A measures too slow. It needs `s_Bins` zeroed and a `barrier()` before accumulation.
- **Medium:** readback blocks (`NvrhiGraphicsBuffer.cpp:210`). No public `SetExposureReadback`; use `Internal::PostProcessAccess`, for the test app and the F4 panel only, and the panel only while it's open. Dustlight `--check` asserts the framebuffer mean luma in its two views instead.
- **Medium:** apply X5 (O5, Limits, test 13 driven by an adapted EV).
- **Low:** Phase 1 keeps one state keyed by the `Begin` ordinal. `MakeExposureKey`, the view key and the idle free all move to Phase 3.
- The UAV→UAV barrier between the two dispatches still needs the owner's validation run.

## Colour grading

- **High:** X3.
- **Medium:** X6 (pivot 0.46).
- **Medium:** X1 and X2. The grade block goes after `Exposure`, and the LUT is "material slot 2 (bindings 5/6)".
- **Medium:** split Phase 2.
  - 2a: parsers, `Texture::CreateColourLutFromFile`, the slot and placeholder, tests 9–14.
  - 2b: `AssetType::ColourLut`, the loader and reload, packaging, the Pack Test and the asset docs. 2b can be cut from v1.
- **Low:** Bradford in LMS on encoded values is false precision, and "matrix is positive" is wrong (Bradford has negative off-diagonals). Use per-channel gains from Temperature and Tint, normalised so grey keeps its Rec.709 luma, packed into one `vec4 GradeWb`.
- **Low:** `Lut` must stay alive until `End` of the frame. The target stores only its `GetId()` and never dereferences an old pointer.

## HDR display output

- **High:** X3 (rewrite O9 and Phase 2 step 10).
- **Medium:** X1 (no variant, no second material).
- **Medium:** split Phase 2.
  - 2a: renderer seam, composite, `SwapChainTarget`, ImGui main viewport, output pass, simulation, tests 1–3, 5 and 6.
  - 2b: post chain (`Output.y`, `Ldr` format, AA-only format, headroom flag, LUT delta, dither gate), F4, tests 4 and 7.
- **Medium:** cut O10 (take its alternative). Simulate HDR10 into RGBA16F and compare `round(v * 1023)`. No public `RGB10A2_UNORM`, and no format tables to change in Phase 2.
- **Medium:** X4 (no frame index; shared include).
- **Low:** poll the probe after the `s_Data->Mutex` scope (`Renderer.cpp:200-213`). `SyncHdrComposite` stays after the acquire (`:217-221`).
- **Low:** extend `ApplySwapChainChange` (`Renderer.cpp:108-121`) so a resize carries the HDR request in the same recreation. Two recreations in a row is the #333 crash pattern.
- **Low:** reset `HdrHeadroomUsedThisFrame` in `BeginFrame`.
- Threading checked and sound: `FrameConsumed` is set after present, apply and acquire (`Renderer.cpp:340-358`); `BeginFrame` waits on it (`:202`).
