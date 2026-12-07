**Status**: Done. Phases 1, 2a, 2b and 3 merged in PR #394 (`8f523dba`, 2026-12-07); GPU-checked by the owner on 3 backends. O1–O9 as recommended; follow-up #393 (.cube decoded on the loader thread) merged in PR #395 (`7dd91b1c`).

# Colour grading in the HDR post chain

The post chain ends in one pass (`PostToneMap.glsl`) that adds bloom, multiplies by the exposure and applies a tone curve; there is no way to change the look of a scene (warmer, flatter, more contrast, a film LUT) except by re-tuning every light and material. This plan adds parametric grading (white balance, lift/gamma/gain, contrast, saturation) and an optional artist 3D LUT (`.cube` or a 32x32x32 strip PNG), off by default and bit-identical when off or neutral, and fixes where it sits (exposure, grade, curve, LUT, dither) so the HDR display output plan can replace the tone curve without touching the grade.

Sibling plans written the same day (interactions only, none is a dependency, but all share one `ToneMapData`, shader and material): output dithering (lands first, last step of the tone map pass), auto-exposure (second, adds the `Exposure` block), HDR display output (last, adds the `Output.y` curve branch and encode). Colour grading lands third.

## Decisions (accepted 2026-12-06)

The owner accepted every recommendation below as written and kept Phase 2b (`AssetType::ColourLut`) in v1.

- **O1. Where grading happens.** Recommend **analytic, in the tone map pass, on the exposed HDR colour before the tone curve** (`light * exposure -> grade -> ToneMap`). *Rejected: a baked 3D LUT combining grading and the tone curve (Unreal / HDRP style).* It needs a log-encoded 32³ input domain, a compute bake per change on three backends, and it would put `Soft` (identity to the knee, exact to 1/255 today: `ToneMapping.glsl` `ToneMapSoft`) behind trilinear interpolation of a nonlinear curve, so the neutral-grade identity test could not be exact. The parametric grade is a dozen ALU ops, which a bake saves nothing on. Revisit only if a later feature (many grades blended per pixel) needs the bake.
- **O2. Where the artist LUT is sampled.** Recommend **after the tone curve, on the display-referred 0..1 value, no extra encode** (the engine is display-referred: `PostProcess.h:17-19`, so a `.cube` made in Resolve or Photoshop for sRGB footage means what the artist saw). `LutStrength` 0..1 fades it. *Rejected for v1: a log-encoded scene-referred LUT before the curve* (artist LUTs for that domain are rare and 32³ is coarse there); it can be added as `LutDomain` later without breaking this API.
  - **LUT rule, SDR and HDR (X3).** The parametric grade runs before the curve in both modes. The LUT is sampled after the curve, inside the tone map pass, never in the output transform, and never on values above 1. SDR: `mix(t, lut(t), s)` with `t = ToneMap(x)`, `s = LutStrength`. HDR (`Output.y > 1`): `out = max(hdr + s * (lut(saturate(sdr)) - saturate(sdr)), 0)` with `sdr = ToneMap(x)` and `hdr = ToneMapHdr(x)`. This equals the SDR result below the knee, and at E = 1 it reduces to the SDR formula. The HDR display output plan owns the HDR test (identity LUT under simulation gives the same codes; an inverted LUT on a patch below the knee equals the SDR result).
- **O3. Controls.** Recommend **white balance (Temperature and Tint, -1..1), contrast, saturation, and lift/gamma/gain** (an RGB tint plus a master value each, ASC-CDL-like). *Rejected: shadows/midtones/highlights with range weights:* more parameters and a range-curve model to document for the same wheels; add later if a game asks.
- **O4. Colour space the maths runs in.** Recommend **as the scene target holds it** (display-referred, per `PostProcess.h:17`), not linearised around the grade. White balance is three per-channel gains derived from Temperature and Tint on the CPU, normalised so grey keeps its Rec.709 luma, and packed into one `vec4 GradeWb`. On non-linear values it is an artistic colour shift, not a physical one (*rejected: a Bradford LMS matrix, false precision on encoded values*). The contrast pivot is 0.46, which is `LinearToSrgb(0.18)`, because the target holds sRGB-encoded values (X6). *Rejected: pow 2.2 in and out around the grade:* two `pow`s per pixel, breaks the "neutral is exact" test, and the engine's other passes (bloom, fog) don't do it either. Documented in Limits.
- **O5. LUT file formats and assets.** Recommend **`.cube` (3D only) as a new `AssetType::ColourLut`, and a strip PNG (N*N wide, N tall) only through `Texture::CreateColourLutFromFile`** (its extension is `.png`, which `AssetTypeFromExtension` already maps to `Texture2D`). Both loaded as `TextureDimension::Texture3D`, N 2..64: `.cube` as RGBA16F, strip as RGBA8_UNORM (read without sRGB decode). `LUT_1D_SIZE` and a `DOMAIN_*` other than 0..1 are refused with an error.
- **O6. How the setting holds a LUT.** Recommend **`Texture* Lut = nullptr` in `ColourGradeSettings`** (non-owning, read when `Begin` runs, like the rest of `PostProcessSettings`). `AssetHandle` would pull `Asset/` (level 3) into `Graphics/` (level 2), which `scripts/check-layers.py` rejects. A texture that is not `Texture3D` is ignored with one warning. The pass keys its slot on `Texture::GetId()`, never the address, and stores only that id: it never dereferences an old pointer. The `Texture` must stay alive until `End` of the frame that set it.
- **O7. Blending two grades (stretch goal).** Recommend **out.** Per-zone blending needs volumes, a priority/weight model and a scene-level owner, which is a feature on its own. The settings are plain floats, so a game fades between two grades by lerping the fields itself (documented recipe), and `LutStrength` fades the LUT. A "blend volumes" plan can follow.
- **O8. Defaults.** `ColourGradeSettings::Enabled = false`; every field neutral. Nothing changes for any shipped game unless it opts in.
- **O9. Branch and PR.** `feat/colour-grading`, one PR with a phases checklist, version decided at release. No `AssetType` is removed or renamed, so it is a minor-release addition (docs/versioning.md).

---

## Design

### Current code

- **The pass to extend.** `PostToneMap.glsl:27-32`: `light = scene.rgb + bloom * Bloom.x; o_Color = vec4(ToneMap(light * Tone.y, op, knee, white), scene.a)`. Uniform block `ToneMapData` (binding 0: `Tone`, `Bloom`), textures 1/2 scene + sampler, 3/4 bloom + sampler, mirrored by the C++ `ToneMapData` (`PostProcess.cpp:24-28`); written with `SetUniformIfChanged` (`PostProcess.cpp:1064`). `Material.cpp:479` binds texture slot `i` at `textureBase + 2i`, so the LUT, material slot 2, is bindings 5/6 (X2); the auto-exposure plan's `ExposureState` sits at binding 9.
- **Shared block (X1).** There is one `ToneMapData`, one shader and one material for all four sibling plans, append-only in landing order: `Tone`, `Bloom`, `Output` (dither, HDR), `Exposure` (auto-exposure), then this plan's `GradeWb, Lift, Gamma, Gain, GradeParams`.
- **Tone curves.** `ToneMapping.glsl`: `Soft` returns its input unchanged at or below the knee, so a grade before it keeps `Soft`'s identity region; `ToneMap(...)` takes `int op`. `FiniteColor` (NaN to black, clamp 0..65000) exists for the post shaders.
- **Material slot swaps rebuild pipelines**, so the bloom slot switches only on a toggle (`PostProcess.cpp:1047-1051`, rule in `.claude/rules/shadows-post.md`). The LUT slot copies that pattern, with a 1x1x1 placeholder Texture3D like `ClearVolume` (`PostProcess.cpp:342-353`, RGBA16F `TextureDimension::Texture3D` with `SetInitialData`).
- **The tone map is the last pass** in the HDR chain, writing either the caller (`:1068/:1070`) or the RGBA8 `Ldr` (`EnsureLdr`, `:531`) that FXAA reads, so grading inside it is covered by FXAA, MSAA and viewports with no extra work.
- **Settings plumbing.** `PostProcessSettings` (`PostProcess.h:133-147`) is copied at `Begin`; `PostProcessComponent` (`Components.h:212`) carries it unchanged; `SceneRenderer.cpp:68-72` only reads `Settings.Enabled`/`AntiAliasing.Mode`; the component is already registered and in the duplicate list (`Scene.cpp:187`). No scene serialisation exists (a Grep of `Serializ` in `src` and `include` finds only `AssetManagerData.h`), so nothing about grading is saved.
- **Textures.** `TextureDimension::Texture3D` is supported with `Depth`, `SetInitialData`, `UploadSubresource` (`.claude/reference/rendering.md` "Texture foundations", `NvrhiTexture.cpp:51/:283/:302`). `Texture::CreateFromHdrFile` (`Texture.h:163`) is the model for a file loader through the VFS (`FileSystem.cpp:25-50` `VirtualFileSystem::ReadBytes`, so `.dpak` mounts work).
- **Assets.** `AssetType` enum with a `Count` row guarded by static_asserts (`AssetTypes.h:23-36`), `AssetTypeFromExtension` (`AssetTypes.cpp:46-56`), the per-type loader table in `AssetManager.cpp` (Texture2D at `:204`, Environment at `:371` is the model for a synchronous loader), and `AssetPackaging.cpp` + `test/src/Tests/Asset/PackTest.cpp`, the two other places that call `AssetTypeFromExtension`.
- **Showcase.** `examples/Dustlight/src/ControlPanel.cpp:150-160` already edits the camera's `PostProcessComponent` (bloom sliders, `AntiAliasingCombo`).

### Gaps found

1. **The HDR target is display-referred, not linear** (`PostProcess.h:17-19`). White balance, lift and contrast are therefore artistic on this data. Handled by O4; stated in the docs so nobody expects physical Kelvin.
2. **No file loader for a 3D texture** and no `.cube` parser; the strip layout (slice z is the z-th NxN tile, left to right) must be split into N slices for `Texture3D`.
3. **The grade must be exactly neutral.** A `pow`-based gamma or contrast never returns bit-identical values, so each op is skipped when its parameter is neutral (a flag bit in the uniform), and the whole block when `Enabled` is false. Without that the "chain with `None` is within 1/255 of no chain" guarantee (`docs/post-processing.md` Limits) would become "grade-enabled is within N".
4. **A grade can make colours negative or huge** (lift below zero, gain). Clamp with `FiniteColor` style `max(c, 0)` after each op that can, and before the tone curve.
5. **The tone map material is created per scene target** (`PostProcess.cpp:727-742`), so the LUT slot is per target; one LUT change must reach every target's material lazily, at its next `End`, by comparing `Texture::GetId()` (never the pointer).
6. **LUT sampling needs a half-texel remap**: `uvw = c * (N-1)/N + 0.5/N` with a clamp sampler, or an identity LUT is not an identity. N from `textureSize` (samplerless texture functions extension is already used by `PostResolve.glsl`). Identity-LUT readback test on all three backends covers this.
7. **A 3D RGBA16F texture with a linear sampler** works on the engine's volumes (froxel fog), so no format gap; RGBA8_UNORM 3D is new on D3D11/12 in this engine and is listed under the GPU checks.
8. **`PostTest.cpp` is 35 KB**: the new checks go in a new test case.
9. **The sibling auto-exposure plan will meter the scene**, which must stay pre-grade (metering the graded image would make a contrast change fight the exposure loop). Nothing to do here; noted so the two plans agree.

### Public API

In `include/DingoEngine/Graphics/PostProcess.h`, beside `BloomSettings`, with `///` on every member:

```cpp
struct ColourGradeSettings
{
    bool Enabled = false;
    float Temperature = 0.0f;   // -1 cool .. +1 warm, 0 neutral
    float Tint = 0.0f;          // -1 green .. +1 magenta
    float Contrast = 1.0f;      // around mid grey (encoded 0.46), 0.5..2
    float Saturation = 1.0f;    // 0 grey, 1 neutral, up to 2
    glm::vec3 Lift = glm::vec3(0.0f);    // added to darks, -0.5..0.5 per channel
    glm::vec3 Gamma = glm::vec3(1.0f);   // power on mids, 0.2..5
    glm::vec3 Gain = glm::vec3(1.0f);    // multiplies lights, 0..4
    Texture* Lut = nullptr;     // Texture3D, applied after the tone curve; must outlive the frame's End; see O2/O6
    float LutStrength = 1.0f;   // 0..1, mix of LUT result with the un-LUT'd tone-mapped value
};
struct PostProcessSettings { ...; ColourGradeSettings Grade; };
```

- `PostProcessComponent` is unchanged (it carries the settings). `SceneRenderer.cpp:69` is unchanged: grading needs the HDR chain, so `Grade.Enabled` with `Settings.Enabled` false does nothing (documented, like bloom).
- Master controls (a single master lift/gamma/gain) are the `.xyz` shared when a game sets all three channels equal; no separate field in v1.
- `Statistics::ColourGradedScenes` (the scenes whose pass graded) and `Statistics::LutBytes` (the placeholder or the LUT, for `TargetBytes`).
- Loading, in `Texture.h`: `static Texture* CreateColourLutFromFile(const std::filesystem::path& filepath, const std::string& debugName = "Texture (LUT)")`. Picks the parser by extension (`.cube`, else an image read as a strip), returns `nullptr` with a logged error for a bad file; caller owns it unless it came from the `AssetManager`.
- `AssetType::ColourLut` (appended before `Count`, ".cube"), `AssetManager::GetColourLut(handle)` returning `Texture*` (the manager owns it; hot-reload refreshes it in place so `Texture*` and its `GetId()` stay valid). `AssetManager::Get<T>` is unchanged (`Texture` already maps to `GetTexture`); `ToString(AssetType)` and the per-type tables get their row (static_asserts on `Count` catch a miss).
- Engine-internal only (`Graphics/ColourGrade.h`, no `///` required, doctested): `BuildWhiteBalance(temperature, tint) -> glm::vec3` (per-channel gains), `PackGradeUniform(settings) -> {wb, lift, gamma, gain, params, flags}` with the neutral-flag logic, `ParseCubeLut(text) -> optional<LutData>`, `SplitLutStrip(w, h, pixels) -> optional<LutData>`.

### Shader

- New engine include `ColourGrading.glsl` (`DE_ApplyGrade(vec3 c, ...)`), in `s_EmbeddedShaders` (`EngineShaders.cpp`, rule in `.claude/rules/rendering.md`); included by `PostToneMap.glsl` only. Pass order (X4): scene + bloom, exposure, grade, curve, LUT, dither (`Output.x`, sibling plan), write. Inside the grade:
  1. `c = FiniteColor(c)`; white balance `c = max(c * GradeWb.xyz, 0)`. `BuildWhiteBalance`: `raw = (exp2(0.4*T + 0.15*Tint), exp2(-0.3*Tint), exp2(-0.4*T + 0.15*Tint))` (T warm positive, Tint magenta positive), divided by `dot(raw, (0.2126, 0.7152, 0.0722))` so a grey keeps its luma; constants final after Phase 1 review of the look.
  2. lift/gamma/gain: `c = c * gain + lift * (1 - min(c, 1))` then `c = pow(max(c, 0), 1 / gamma)`; exact formulas fixed in Phase 1 against the doctests (the plan's constraint is: neutral = identity; lift only matters in the darks; gain is a pure multiplier so overbright light still rolls off in the tone curve).
  3. contrast: `pivot * pow(c / pivot, contrast)` with pivot 0.46 (zero-safe).
  4. saturation: `mix(vec3(luma(c)), c, saturation)`, Rec.709 weights.
  5. `ToneMap(...)` (HDR output: `Output.y > 1.0 ? ToneMapHdr(...) : ToneMap(...)`, X1).
  6. LUT (after the curve, never on values above 1): SDR `t = ToneMap(x)`, `mix(t, texture(lut, t * (N-1)/N + 0.5/N).rgb, LutStrength)`; HDR per O2: `max(hdr + s * (lut(saturate(sdr)) - saturate(sdr)), 0)`; alpha passes through as today.
- Uniform: `ToneMapData` grows append-only after `Exposure` by 5 vec4: `GradeWb` (xyz gains), `Lift`, `Gamma`, `Gain`, `GradeParams` (x contrast, y saturation, z LUT strength, w flag bits: wb, lgg, contrast, sat, lut). Mirror in C++; `SetUniformIfChanged` already skips an unchanged write.
- LUT is material slot 2: texture binding 5, clamp sampler binding 6 (X2). Placeholder 1x1x1 RGBA16F white 3D texture while no LUT; switched only when `Lut`'s `GetId()` changes or it is set/cleared.
- Cost: one fullscreen pass already exists; ALU only, plus one 3D tap with a LUT. Expect under 0.05 ms at 4K on the 7900 XTX (measured in Phase 3, old vs new, per the owner's perf rule).

### Phases (one per session, in order)

#### Phase 1: parametric grade

- `ColourGradeSettings` and `Statistics`; `Graphics/ColourGrade.h/.cpp` (white balance gains, packing, neutral flags); `ColourGrading.glsl`; extend `PostToneMap.glsl` and `ToneMapData`; add the include row to `s_EmbeddedShaders`; check whether `k_ShaderCacheFormatVersion` (`NvrhiShader.cpp`) must bump (it must if the cache key does not include the source text; Grep before deciding).
- Clamp every float field (`FiniteOr`, as `:1056-1064` does) and document the ranges.
- F4 "Post chain" rows (`ImGuiDebugPanels.cpp:518-523`): grade on/off, LUT bound, scenes graded.
- Tests: doctests `ColourGradeTests.cpp` (white balance, packing); new case `ColourGradingTest` checks 1-8 below (parametric only).
- Docs: `docs/post-processing.md` "Colour grading" section, order of operations, Limits; `.claude/reference/rendering.md` "Post chain".

**As built (2026-12-06).**
- White balance: `raw = (2^(0.4t + 0.15g), 2^(-0.3g), 2^(-0.4t + 0.15g))`, divided by its Rec.709 luma, exactly (1, 1, 1) at (0, 0). Lift/gamma/gain: `max(c * gain + lift * (1 - min(c, 1)), 0)`, then `pow(c, 1 / gamma)`; `1 / Gamma` is packed on the CPU (`InverseGamma`). Contrast: `0.46 * pow(c / 0.46, contrast)`. Saturation: `max(mix(luma, c, s), 0)`.
- `ColourGradeUniform` is five vec4s appended to `ToneMapData`; shader members `GradeWb`, `GradeLift`, `GradeInverseGamma`, `GradeGain`, `GradeParams` (x contrast, y saturation, w the step flags stored as a float). Flags 0 returns the input untouched, so off and neutral are bit-identical (checked byte for byte).
- No `k_ShaderCacheFormatVersion` bump: `ExpandShaderIncludes` pastes includes before the cache hash.
- Scene serialisation now exists (`SceneSerializer.cpp`, unlike "Current code" above): `Fields<ColourGradeSettings>` and `"Grade"` under the post-process `Settings`; the size asserts moved to 56 / 184 / 188. Phase 2a adds the LUT field there through `SceneResources`.
- F4 shows one row, scenes graded or "off or neutral"; the "LUT bound" row and `LutBytes` move to 2a.
- Test: `ColourGrading Test` (`--test=ColourGrading`, live view `--grade=off|neutral|warm|cool|desat|contrast|lgg|faded`), 12 readback checks; PASS on Vulkan, DX11 and DX12 on the 7900 XTX (Debug). Doctests in `test/UnitTests/src/ColourGradeTests.cpp`.

#### Phase 2a: artist LUT

- `ParseCubeLut` / `SplitLutStrip`; `Texture::CreateColourLutFromFile` through the VFS; tone map LUT slot (material slot 2, bindings 5/6), placeholder, `GetId()`-keyed switch; refusal of a non-3D `Lut` (one warning).
- Ship `test/assets/lut/` fixtures: a generated 17³ identity `.cube`, an inverted one, a 32-strip PNG identity (made by a script in `scripts/`, not hand-written).
- Tests: doctests for the parsers; `ColourGradingTest` checks 9-14.
- Docs: `docs/textures.md` (LUT loading), `docs/post-processing.md` LUT section.

**As built (2026-12-06).**
- The shader gets N from `GradeLift.w` (packed by `PackColourGrade(settings, lutSize)`), not `textureSize`, so the tone map needs no samplerless-texture extension; strength is `GradeParams.z`, flag `ColourGradeLut` = 16. `DE_ApplyGrade` returns early unless a before-curve flag (1..8) is set, so a LUT alone leaves the grade step untouched.
- The placeholder is the existing shared 1x1x1 RGBA16F `ClearVolume` (AO's), via `EnsureClearVolume()`; no new texture.
- Added `Statistics::LutSize` beside `LutBytes`; the F4 row reads "LUT: N^3 bound, X KB" or "none bound". Scene debug shows only "set, strength X" (never dereferences the pointer).
- Check 14's "never accumulates pipelines" is behavioural (swap away and back gives the same bytes): there is no public pipeline count. Strips load as RGBA16F (review M1) and `UsableLut` takes only RGBA16F, the placeholder's format, so `Material::BindTexture` only re-bakes binding sets on any swap. The lookup is `textureLod(.., 0)` (review M2).
- Review (engine-reviewer, Opus): no High; M1/M2 above fixed; Lows fixed: doc wording, UTF-8 BOM accepted, `LUT_3D_SIZE` overflow message, `LutBytes` sums mips, `LutSize`/`LutBytes` reset every scene.
- Strip orientation: green rises top to bottom (rows read unflipped), matching common exported strips.
- Size asserts: `ColourGradeSettings` 72, `PostProcessSettings` 200, `PostProcessComponent` 208.
- `ColourGradingTest` adds strips LutIdentityCube..LutCleared (20 checks in all; `--grade=lut-identity|lut-invert|lut-half`); PASS on Vulkan, DX11 and DX12 on the 7900 XTX (Debug). 423 doctests pass.

#### Phase 2b: LUT as an asset (cuttable from v1)

- `AssetType::ColourLut` (`AssetTypes.h/.cpp`, `AssetManager.h/.cpp` loader and `GetColourLut`, reload in place, `AssetPackaging.cpp` extension handling, `PackTest.cpp`).
- Tests: `ColourGradingTest` check 15.
- Docs: `docs/assets.md` (new type row), `docs/versioning.md` note if it lists additions per release; `.claude/reference/engine-patterns.md` assets section.
- If cut, the API section's `AssetType::ColourLut` / `GetColourLut` lines, check 15 and the Pack Test and hot-reload GPU items move to a follow-up; 2a stands alone (a game loads a LUT with `CreateColourLutFromFile`).

**As built (2026-12-07).**
- `.cube` maps to `AssetType::ColourLut` (only `.cube`: a strip `.png` stays a `Texture2D` asset; strips load with `CreateColourLutFromFile`). Packaging needed no code: `Unpackage` imports entries by `AssetTypeFromExtension`.
- A synchronous policy row (no Decode/Publish, so `LoadAsync` goes through the main-thread queue; since #393 it has a worker `Decode` and a main-thread `Publish`), `NeedsGraphicsDevice`, `HotReloadWatched`. The file read and params moved out of `Texture::CreateColourLutFromFile` into `Internal::ReadColourLutFile` and `MakeColourLutParams` (`ColourGrade.h`, now listed in `check-layers.py` for the Asset layer), so the reload is `Texture::Reinitialize` on the same object: same `GetId()`, new generation, and the tone map's `ToneMapLutId` keeps the slot while `NvrhiRenderPass` re-bakes the binding set on the generation change. No PostProcess change. A failed reload keeps the loaded LUT (`KeptPrevious`).
- `GetColourLut(handle)` returns `Texture*`; `Get<Texture>`/`GetTexture` stay Texture2D-only. `FindHandle<Texture>` tries Texture2D, then ColourLut, so a scene file writes `asset:` for a LUT, and `SceneSerializer` accepts a ColourLut asset for a `Texture*` field (loaded through `GetColourLut`).
- Check 15 is five rows in `ColourGradingTest` (25 checks in all): load + `FindHandle` + `GetTexture` null; scene `asset:` round trip; the fixture copied into a temp dir, rewritten with the inverted LUT and `Reload`ed keeps pointer/id and bumps the generation; the next frame's `AssetLut` strip equals `LutInvert`'s bytes; a LUT in a sprite's texture saves as null. Pack Test adds one row (a packed `.cube` registers as ColourLut and loads through the AssetManager like the loose one). One doctest for the extension and name (424 in all).
- Review (engine-reviewer, Opus): no High. M1 fixed: only the `Lut` field (`k_ColourLutField` in `SceneSerializer.cpp`) takes a ColourLut `asset:` on read, and any other `Texture*` field holding a 3D texture saves as null with a warning, so a sprite never gets a Texture3D. Lows fixed: `Reload` docs list colour LUTs, the post-processing page says `Unload`/`Remove`/closing the package frees the LUT (clear `Grade.Lut` first), and the Pack Test row loads through `AssetManager`.
- PASS on Vulkan, DX11 and DX12 on the 7900 XTX (Debug): ColourGrading 25/25, Pack Test 58/58 per backend, one backend at a time.

#### Phase 3: showcase, review, perf

- Dustlight `ControlPanel.cpp`: a "Grade" header (sliders for the controls; a combo of presets: Neutral, Warm, Cool, Faded, plus an optional LUT preset from `examples/Dustlight/assets/`, not persisted, like the AA combo) and a `--grade=` launch option in `LaunchOptions.cpp` so `--check` can cover it. Add one small `.cube` look (generated, CC0 by construction).
- Perf A/B on Release: grade off vs on vs on+LUT, before/after screenshots of the same Dustlight view per the owner's standing rule; milestone review (`.claude/reviews/2026-12-..-colour-grading-review.md` if the owner treats it as a milestone), `fresh-reviewer` once before the final push.
- Docs sweep: Doxygen warnings empty (`mkdir -p build/docs && doxygen docs/Doxyfile`), `docs/README.md`, the "Limits" list.

**As built (2026-12-07).**
- Dustlight: `GradePresets.h/.cpp` (Off, Neutral, Warm, Cool, Faded, Ember LUT; `MakeLaunchGrade` builds the start-up grade, `SameGrade` compares field-wise), a *Grade* section in the panel (a *Look* combo that reads *Custom* when no preset matches, the switch, every slider, an *Ember LUT* checkbox and strength, the `ToneMap` timer), `--grade=off|neutral|warm|cool|faded|ember` and `--grade-lut` (turns the grade on with `off`). The LUT is `assets/lut/ember.cube` (17 points, teal shadows, warm highlights), written by `scripts/generate-dustlight-lut.py` and loaded with `AssetManager::GetColourLut`; the layer never deletes it.
- `--check` adds 7 grade stages (92 in all) on the room view with auto exposure off: neutral within 0.01 of off (frame noise between stages is up to 0.004 on D3D), warm and cool move R-B by over 0.02 (measured 0.14 and 0.10), faded under 0.9x off's chroma (measured 0.56x), Ember binds a 17-point LUT and moves the mean over 0.02 (measured 0.05); the last stage restores auto exposure and the launch grade.
- Engine: a `ToneMap` GPU timer around the tone map draw (inside `Post`). Milestone review fix L4: a `res:` name that resolves to a 3D texture loads as null in any field but `Lut` (`SceneSerializer.cpp`), with a ColourGrading row (26 checks).
- Perf (7900 XTX, Vulkan, Release, 1600 x 900, Dustlight frozen room view): `ToneMap` 0.021 ms off, 0.024 warm, 0.023 Ember LUT, 0.027 warm + LUT; frame 1.38-1.39 ms in all four. `Post` with the grade off against master: 0.172 vs 0.168 ms in one back-to-back pair, 0.188 vs 0.190 ms in another with the timer removed, so within run-to-run noise (about 0.02 ms between launches).
- Review: `.claude/reviews/2026-12-07-colour-grading-review.md` (High 0, Medium 1, Low 12); all fixed or documented except L5, `.cube` parsing on the main thread (#393).
- PASS on Vulkan, DX11 and DX12 on the 7900 XTX (Release): ColourGrading 26/26, Dustlight `--check` 92/92 and 92/92 with `--grade=warm --grade-lut`. `gpu-test.ps1` now accepts Dustlight check jobs with extra flags in their names. Doxygen was not run locally (not installed); CI's `API reference` covers it.

### Tests

New case `ColourGradingTest` in `test/src/Tests/Renderer/` (`--test=grading`, flags `--grade=off|neutral|warm|desat|contrast|lgg|lut-identity|lut-invert|lut-half`), readback of the caller after `Begin/End` on flat patches (grey ramp quads), helpers from `Tests/TestChecks.h`:

1. Chain on, `Grade.Enabled` false: bit-identical to the chain without the new code path (compare against a saved-in-run render with the grade untouched).
2. Enabled with every field neutral: bit-identical to 1 (per-op skip, gap 3), not merely within 1/255.
3. Saturation 0: r = g = b within 1/255 on a coloured patch; saturation 1 unchanged.
4. Contrast 1.5: a patch below 0.46 darker, above brighter, 0.46 itself within 1/255.
5. Temperature +1: grey patch has R > B; -1 has B > R; Tint shifts G against R/B.
6. Gain 2 on a 0.6 patch: output is the tone curve of 1.2 (rolled off, not clipped at 1 first): proves grade-before-curve (for `Soft`, below the knee identity; above it the curve).
7. Lift +0.1 raises a black patch and leaves a 1.0 patch unchanged; gamma 2 brightens mids.
8. Grade + FXAA and grade + a viewport: result equals the same grade without them away from edges; the other half of a split viewport untouched.
9. LUT: a generated 17³ identity `.cube` and the 32-strip PNG each within 1/255 of no LUT on a ramp (half-texel remap, gap 6).
10. Inverted LUT: output = 1 - input within 2/255 on a ramp.
11. `LutStrength` 0 equals no LUT exactly; 0.5 is midway within 2/255.
12. LUT after the curve: a 3.0 patch (Soft white point 4) is lut(ToneMap(3.0)), not lut(clip).
13. A 2D texture as `Lut` warns once and renders as no LUT; clearing `Lut` returns bit-identical output.
14. Swapping between two LUTs across frames changes the output and never accumulates pipelines (stats).
15. Pack Test (Phase 2b): a `.cube` in a `.dpak` loads through the VFS and as an asset; a hot-reload refreshes it in place, and `Texture*` and its `GetId()` stay valid.

Doctests in `test/UnitTests/src/ColourGradeTests.cpp`: white balance gains are exactly (1, 1, 1) at (0, 0), warm gives R > B and cool B > R, positive Tint gives G below R and B, `dot(gains, Rec.709 luma weights) == 1` within 1e-6, and the gains are finite and positive over the whole -1..1 square; `PackGradeUniform` neutral flags, clamping of NaN/Inf/out-of-range; `ParseCubeLut` (TITLE, comments, CRLF, `LUT_3D_SIZE`, R-fastest order, size mismatch, `LUT_1D_SIZE`, `DOMAIN_*` not 0..1, N out of range); `SplitLutStrip` ordering and a wrong aspect ratio.

### Needs testing on a real GPU

- The half-texel LUT remap and trilinear 3D sampling on Vulkan, D3D11, D3D12 (check 9 is the proof), RGBA8_UNORM and RGBA16F 3D textures.
- SPIRV-Cross HLSL for `texture3D` + `textureSize` in the tone map pass (`GL_EXT_samplerless_texture_functions`), on D3D11 SM5.
- Pipeline rebuild when the LUT slot is first bound or swapped (one-off hitch; no validation `VUID-` lines, no D3D12 debug-layer state warnings on the 3D texture).
- Hot-reload of a `.cube` while Dustlight runs (Phase 2b).
- Perf and look: before/after on the 7900 XTX at 4K, grade off/on/on+LUT, on all three backends; HDR + FXAA + grade look.
- Windows CRLF `.cube` files, and a `.cube` from Resolve and one from a LUT pack (comment lines, `TITLE` with spaces).

The HDR-output variant of the LUT rule (O2) is tested by the HDR display output plan, not here.

### Limits (for the docs)

- The grade runs on the scene target's display-referred values, so Temperature/Tint are artistic, not physical (O4).
- Needs the HDR chain: `Grade.Enabled` with `PostProcessSettings::Enabled` false does nothing, and the AA-only path has no tone map pass.
- The LUT is display-referred and SDR: no HDR-range LUT, no log-domain LUT; with HDR output it is applied as a delta on the SDR-referred value (O2).
- A `Lut` must stay alive until `End` of the frame that set it; the pass stores only its `GetId()`.
- `.cube`: 3D only, 0..1 domain, size 2..64. Strip PNG: N*N by N, 8-bit, no sRGB decode.
- No grade blending or per-zone grades (O7): lerp the fields; `LutStrength` fades a LUT; two LUTs do not blend.
- One grade per camera (primary perspective camera's `PostProcessComponent`); the 2D overlay is never graded.
- Pass order is fixed: exposure, grade, curve, LUT, dither (X4). Auto-exposure meters before the grade.

---

## Review (2026-12-02)

Source: `.claude/reviews/2026-12-02-hdr-pipeline-plans-review.md`.

| Finding | Applied in |
|---|---|
| X1 (High) one shared `ToneMapData`; grade block `GradeWb, Lift, Gamma, Gain, GradeParams` after `Exposure` | Current code ("Shared block"), Shader uniform bullet, intro |
| X2 (High) LUT is material slot 2, bindings 5/6 (`Material.cpp:479`) | Current code, Shader LUT slot bullet |
| X3 (High) definite LUT rule, SDR and HDR delta formula, "or skips the LUT" removed; HDR plan owns the HDR test | O2 "LUT rule", Shader step 6, Tests closing note, Limits |
| X4 (Medium) order exposure, grade, curve, LUT, dither | Intro, Shader pass order, Limits |
| X6 (High) contrast pivot 0.46 (`LinearToSrgb(0.18)`), test 4 | O4, API comment, Shader step 3, Test 4 |
| Split Phase 2 into 2a and 2b, 2b cuttable | Phases (2a, 2b), Test 15, GPU list |
| Per-channel white-balance gains in one `vec4 GradeWb`, luma-normalised, Bradford dropped; doctest fixed | O4, Shader step 1, Public API, Doctests |
| `Lut` lifetime and `GetId()` rule | O6, API comment, Limits |
