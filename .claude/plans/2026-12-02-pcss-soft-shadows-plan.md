**Status**: ready — owner accepted O1–O7 as recommended (2026-12-02); next Phase 1, after the performance pass's shadow step (O7)

# PCSS soft shadows: contact-hardening penumbrae for the sun, point and spot lights

Every surface shadow today uses one fixed filter: 3 x 3 taps of the hardware's 2 x 2 comparison, 16 texels, clamped inside the tile (`Shadows.glsl` `SampleShadowTile`). Its penumbra is a fixed number of texels, so it is sharp in near cascades, blurry in far ones, and the same width at the foot of a pole as at the tip of its shadow. Percentage-closer soft shadows (PCSS) add a blocker search before the filter: the average depth of the blockers sets a filter radius from the light's size, so a shadow is hard where it touches its caster and widens with distance. The v0.9 plan listed PCSS as "Later" (`.claude/plans/done/2026-10-06-v0.9-shadows-post-vfx-plan.md:429`). This plan adds it as an opt-in filter, plus a truly hard filter. With the default filter, shading is unchanged.

Suggested branch `feat/pcss-soft-shadows`, one PR with a phases checklist. Renderer-internal shader work: the owner may want Opus for Phase 1. Ships in the next minor release after it merges (a public API addition), not a point release.

## Owner decisions

All seven accepted as recommended on 2026-12-02; the *Alternatives* stay for the record.

- **O1. Opt-in or default.** *Recommend:* `Renderer3DShadowSettings::Filter = ShadowFilter::PCF` stays the default and PCSS is opt-in, so no shipped game changes look or cost. *Alternative:* PCSS by default from the next minor release (every game's shadows change).
- **O2. Light size lives on the light.** *Recommend:* `DirectionalLight::SourceAngle` (degrees, default 1.5) and `PointLight::SourceRadius` / `SpotLight::SourceRadius` (world units, default 0.1), mirrored on the three ECS light components and on `DayNightCycleComponent` (`SunSourceAngle`, `MoonSourceAngle`). The default is an artistic value, not the real sun's 0.53°: at 0.53° the penumbra only beats the 1.5-texel floor past about 2 m of blocker distance in cascade 0 and about 40 m in the last, so PCSS would look like PCF. A light whose size is 0 keeps PCF even with PCSS on. *Alternative:* one global `LightSize` in the shadow settings (simpler, but a candle and the sun can't differ).
- **O3. Noise.** The engine has no TAA (FXAA and MSAA only), so per-frame noise would crawl. *Recommend:* a fixed Vogel disk for the **filter taps only**, rotated by a static per-pixel interleaved-gradient-noise angle (no frame index). The blocker search uses a fixed, unrotated pattern, since a rotated search makes the penumbra width flicker as the camera moves. *Alternative:* no rotation anywhere, more taps (no grain, visible banding in wide penumbrae).
- **O4. Quality knobs.** *Recommend:* `ShadowSoftQuality { Low, Medium, High }` (blocker taps / filter taps 8/16, 16/24, 16/32) and `MaxPenumbraRadius` in **world units** (default 0.5), not texels (D2). *Alternative:* raw `BlockerSamples` and `FilterSamples`.
- **O5. A hard filter.** *Recommend:* `ShadowFilter::Hard`: one `texelFetch` and a `step`, no hardware comparison (a comparison tap still blends 2 x 2 texels, `docs/shadows.md:200`). Retro games get crisp edges. *Alternative:* leave it out.
- **O6. Showcase.** *Recommend:* Dustlight gets filter and quality combos and a sun-angle slider in its control panel, plus a before/after pair (pole in sunlight) in the PR. *Alternative:* Hearthvale (more casters, less controlled light).
- **O7. Order against the performance pass.** `.claude/plans/2026-12-01-performance-pass-plan.md:59-71` also rewrites `SampleShadowTile`. *Recommend:* the performance pass's shadow step lands first and this plan builds on its `SampleShadowTile`; PCF's "unchanged" check is then an in-run A/B (D8) instead of a byte match against master. *Alternative:* PCSS first, and the performance pass rebases its shadow step onto it.

## Further decisions (designer's, adopted unless the owner objects)

- **D1. Depth reads with `texelFetch`, no new sampler.** The blocker search and `Hard` need raw depth. `texelFetch` on the bare `texture2D u_ShadowAtlas` already compiles through SPIRV-Cross and FXC (`PostDepthCopy.glsl:13-18`, `.claude/reference/rendering.md:503`), so no shader gains a sampler slot (the PBR shader packs its shadow bindings at 12, 13, 16; D3D11 caps samplers at 16). No gather: a gather through `u_ShadowSampler` (`samplerShadow`, `Shadows.glsl:51`) is a compare gather and returns comparison results, not depths.
  - Phase 1 step 1 compiles the real shape, not a throwaway: the `#extension GL_EXT_samplerless_texture_functions` line inside the include after other declarations, with the tap loops. Whether glslang accepts that ordering is unverified; if not, the extension moves to the top of each includer, or the include gets a guard.
  - Loops have constant bounds and `break`. No implicit-LOD sampling or derivatives inside the soft branch, or FXC flattens it and PCF pays for PCSS.
- **D2. Penumbra in world units, as a radius.** Every size is a kernel **radius** in world units at the receiver, divided by the tile's texel size, so the same shadow has the same softness in every cascade.
  - Sun (orthographic tile): `r = tan(SourceAngle / 2) * Δd`, with `Δd = dReceiver - dBlocker` in world units (NDC depth times the tile's world depth range); texels = `r / Tiles[t].Params.y`.
  - Point/spot (perspective tile): `r = SourceRadius * Δd / dBlocker`, depths linearised with the tile's near and far; the texel size at the receiver is `Params.y * clip.w` (planar depth), not `length(fromLight)`.
  - `r` is capped at `MaxPenumbraRadius` (world), and `Δd` is clamped to the value that produces that cap. The blocker search radius is that cap: one constant world radius, independent of the tile's near plane, which follows the caster bounds (`casterReach - 1`, `Renderer3D.cpp:3885-3891`) and would make one moving caster change every pixel's search.
  - The filter radius never drops below today's 1.5 texels.
  - For local tiles, the radius is also capped per tile at about `size / 16` texels (tiles go down to 64 px, `Renderer3D.cpp:4009`).
- **D3. Data layout.** `ShadowTile.Params.w` (free) takes the tile's world depth range (sun) or near plane (local); `LocalShadow.Record.w` takes the source radius and `Position.w` the far plane (range). `ShadowCounts`/`ShadowParams` are full, so the filter mode, quality, `MaxPenumbraRadius` and the sun's angle go in a new `vec4 ShadowFilterParams` after `ShadowParams` (before `Tiles`), mirrored in `Renderer3D`'s `ShadowData`. The static assert at `include/DingoEngine/Graphics/Renderer3D.h:1641` moves (the reviewer computed `Tiles` at offset 80 and a total of 10704 bytes; Phase 1 confirms), and `.claude/reference/rendering.md:475` records the size. `AnimationTest.cpp:64` mirrors only `ShadowCounts` and is unaffected. Write sites: `Renderer3D.cpp:3687` (settings clamp), `:3785-3802` (settings and tiles), `:3891` (cascade ortho range), `:4007`, `:4043`, `:4062-4063` (local lights), and `Renderer3D.h:912`, `:1667`.
- **D4. Kernels stay inside the tile.** The existing clamp (`lowest`/`highest`) widens to the kernel's actual radius. Point-light cube seams would be visible, not faint: the guard band is 2 texels (`Renderer3D.cpp:270-273`). With PCSS on, a point light's face guard widens to the capped radius (D2's per-tile cap bounds it), and `docs/shadows.md` records what remains.
- **D5. Cascade blend.** Under PCSS the blend band picks one cascade per pixel, dithered with the same static noise as the filter, instead of evaluating both. One evaluation, no doubled cost in the band. PCF keeps its mix.
- **D6. PCF-only includers.** `Shadows.glsl` gets a `DE_SHADOW_PCF_ONLY` define that compiles the soft and hard paths out. Set it in:
  - `Renderer3D_ShadowProbe.glsl` (`:27` calls `DirectionalShadow`/`LocalLightShadow` with a zero normal for gameplay visibility; `docs/shadows.md:127,247` test the PCF edge value, so the probes must not change with the filter mode).
  - `VolumetricInject.glsl:15` and `VolumeRaymarch.glsl:17` (compute stages: `gl_FragCoord` noise would not compile there, even uncalled).
  - The volume variants (`DE_DirectionalShadowVolume*`, `DE_LocalLightShadowVolume`) stay single-tap.
- **D7. (Withdrawn.)** The first draft said shadow probes were untouched; they call the same functions, and D6 now covers them.
- **D8. PCF is unchanged, checked in-run.** `SampleShadowTile` keeps its body; PCSS is a new `SampleShadowTileSoft`, chosen by a uniform branch on `ShadowFilterParams.x`. Because the UBO layout changes and O7 may change the base, the test is an in-run A/B (PCF against PCSS with every light size 0 must match to the byte), plus the owner's master-vs-branch screenshot diff on the GPU.
- **D9. Receiver-plane bias for wide kernels.** The normal offset is `NormalBias` times one texel (`Shadows.glsl:110`, `:268`), which is enough for a 1.5-texel kernel but not for one of 16: a sloped receiver finds itself as its own blocker (false penumbra, acne). Both the blocker test and each filter tap subtract `rWorld * clamp(tanθ, 0, 4)` from the receiver depth, with θ the angle between the normal and the light, converted to the tile's depth units (ortho: divide by the depth range; perspective: compare in linear depth).
- **D10. New light fields go last.** `LightSystem.cpp:265` and `DayNightLighting.cpp:34`, `:44` initialise `DirectionalLight` positionally, so `SourceAngle` and `SourceRadius` are appended after every existing field.
- **D11. Serialisation.** No light serialiser exists yet. The new fields go into `.claude/plans/2026-12-01-scene-files-prefabs-plan.md`'s component list instead of here.

## Phases

### Phase 1 — Filter modes and PCSS for the sun

1. Prove D1 with the real include shape on all three backends (Linux build compiles SPIR-V and the HLSL cross-compile; the owner confirms D3D11/D3D12).
2. Public API (`include/DingoEngine/Graphics/Renderer3D.h:162`): `enum class ShadowFilter { PCF, PCSS, Hard }`, `ShadowSoftQuality`, `Filter`, `SoftQuality`, `MaxPenumbraRadius` with `///` lines; clamps at `Renderer3D.cpp:3687`. `DirectionalLight::SourceAngle` (`Light.h:18`, appended last per D10), `DirectionalLightComponent::SourceAngle` (`Components.h:235`), `DayNightCycleComponent::SunSourceAngle` and `MoonSourceAngle` (`Components.h:459-469`, used by the light builders near `:623-650`), passed through by `LightSystem.cpp:265` and `DayNightLighting.cpp:34`, `:44`.
3. `ShadowFilterParams` in GLSL and C++ (D3), filled in `SetShadowSettings` and per frame, including `Renderer3D.cpp:2642-2685`; `Params.w` = cascade depth range at `:3891`; static assert and reference size updated.
4. `Shadows.glsl`: `DE_SHADOW_PCF_ONLY` (D6) set in the probe and both volumetric shaders; fixed-pattern blocker search, penumbra estimate (D2), receiver-plane bias (D9), rotated Vogel-disk filter (O3), dithered cascade choice (D5), `Hard` via `texelFetch` + `step` (O5). `DirectionalShadow` branches on the mode.
5. F4 panel (`ImGuiDebugPanels.cpp:407`): filter and quality combos, `MaxPenumbraRadius` slider. Debug view `--shadow-penumbra` that tints the filter radius. `SceneDebug.cpp:663-700` shows the new light fields.
6. Test cases in `test/src/Tests/Renderer/ShadowTest.cpp` (next to `:1024`), with `SourceAngle` set to 3° or more explicitly:
   - in-run A/B: PCF and PCSS with every size 0 match to the byte (D8);
   - PCSS: measured penumbra width near a thin pole's foot is under that at the tip of its shadow;
   - PCSS on a sloped floor: no acne or false penumbra on the lit slope (D9);
   - `Hard`: no intermediate values across the edge;
   - shadow probes return the same verdicts under all three filters (D6).
7. Docs: `docs/shadows.md` (Tuning table, "How it works", the new filters), `docs/lighting.md` (light size fields), `.claude/reference/rendering.md` shadows section.

### Phase 2 — PCSS for point and spot lights

1. `PointLight::SourceRadius`, `SpotLight::SourceRadius` (appended last) and their components; `Record.w`, `Position.w`, near plane in `Params.w` (`Renderer3D.cpp:4007-4063`).
2. `LocalLightShadow` takes the soft path with perspective linearisation, `clip.w` texel sizing and the per-tile cap (D2). With PCSS on, the point-light face guard widens (D4, `Renderer3D.cpp:270-273`).
3. Test case: a spot light over a box; penumbra widens away from the box's base. A point light with a caster across a cube-face edge: no seam above a threshold.
4. Docs for the light fields and the cube-face behaviour.

### Phase 3 — Cost, showcase and review

1. Perf old vs new in Release, Dustlight, all three quality levels, PCF vs PCSS (frame time and the shadow-filter share): owner reads any "ms slower" as a regression, so present PCF cost unchanged plus PCSS's own cost, optimised first (early-out when all blocker taps miss, or all hit with zero spread). Confirm FXC kept the soft branch dynamic (D1).
2. Dustlight control-panel controls (O6) and before/after screenshots.
3. Fresh `engine-reviewer` on the diff; fix High and Medium.

## Needs testing on a real GPU

- PCF output identical to master on Vulkan, D3D11, D3D12 (the owner's screenshot diff; D8).
- PCSS and `Hard` on all three backends: the `texelFetch` path on D3D (D1), no seams between cascades, no tile bleeding, no acne on slopes.
- Release frame time in Dustlight, PCF vs PCSS at each quality.

## As built

(empty)
