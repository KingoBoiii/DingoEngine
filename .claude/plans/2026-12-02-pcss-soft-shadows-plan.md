**Status**: in progress — Phases 1 to 3 built 2026-12-03 (As built below); awaiting the owner's GPU check and merge of PR #380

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

### Phase 1 (2026-12-03, branch `feat/pcss-soft-shadows`)

- **D1 holds.** The `#extension GL_EXT_samplerless_texture_functions` line sits inside `Shadows.glsl` under `#ifndef DE_SHADOW_PCF_ONLY`, after the includer's declarations; glslang, SPIRV-Cross and FXC accept it. The lit, PBR, probe and both volumetric shaders compiled and ran on Vulkan, D3D11 and D3D12 (RX 7900 XTX, Debug, Shadow Test under all three filters, no validation or debug-layer errors).
- **Base after O7.** The performance pass's `SampleShadowTile` is 4 bilinear comparisons (4 x 4 texels), not the 3 x 3 the plan's intro describes. It is unchanged.
- **D2/D3 changed: no `Params.w` for cascades.** `SampleShadowTileSoft` takes the depth scale from the tile's own matrix: `length(row 2)` of an orthographic view-projection is NDC depth per world unit. Reused cascade tiles (`CascadeUpdateInterval` > 1) stay correct for free, and `Params.w` stays free for Phase 2's near plane. `ShadowFilterParams` = (filter, quality, `MaxPenumbraRadius`, tan(`SourceAngle` / 2)); its w is 0 when no cascade renders. `ShadowData` is 10704 B, `Tiles` at 80.
- **D9 changed: signed receiver plane.** Rather than subtracting `r * clamp(tanθ, 0, 4)` from every tap, each tap compares against the receiver's plane at its offset (Isidoro's receiver-plane depth bias). The plane comes from the normal mapped through the ortho rows: `n'_i = dot(row_i, n) / |row_i|²`, so `dz/dndc = -n'.xy / n'.z`. The slope is clamped to 4 world units per world unit, minus one texel of slack for a tap's footprint. This is reasoned, not measured: the `abs` version would bias each tap by its whole lateral distance at a 45° sun, and so leak light at contact.
- **Search and filter.** The blocker search is a fixed Vogel disk of `texelFetch`es. Its tap 0 is the receiver's own texel (radius `sqrt(i / n)`), and its world radius is `min(MaxPenumbraRadius, tan(angle / 2) * receiver depth below the tile's near plane)`, capped at `tile / 16` texels. This departs from D2's "search = the cap": the review (H1) found that a fixed 0.5 m search with no centre tap misses casters under about 20 cm. A receiver steeper than the slope clamp searches at most 4 texels (review L1). The filter is a Vogel disk of hardware comparisons, rotated by static interleaved gradient noise (`DE_ShadowNoise`). Its radius is `clamp(r / texel, 1.5, search radius)`. Taps are clamped one by one 1.5 texels inside the tile.
- **Hard** applies to point and spot lights too (one `texelFetch`, `depth < stored`). Under PCSS, local lights keep PCF until Phase 2. PCSS and Hard both pick one cascade per pixel in the blend band, dithered (D5), so Hard stays 0 or 1.
- **Debug.** `Renderer3DShadowSettings::DebugPenumbra` adds `ShadowPenumbraTint`. `ShadowCounts.z` is now bit flags: 1 = cascade tint, 2 = penumbra tint (`Renderer3D_Lit.glsl`, `Renderer3D_Pbr.glsl`). The F4 panel and the Shadow Test panel have Filter, Soft quality, Max penumbra radius and Tint by penumbra. The test app takes `--shadow-filter=pcss|hard`, `--shadow-penumbra` and `--shadow-angle=<deg>`. With the tint on, two of the Shadow Test's colour checks fail by design.
- **Serialisation (D11 superseded).** The scene-file serialiser now exists, so `SourceAngle`, `SunSourceAngle` and `MoonSourceAngle` are in its rows (`SceneSerializer.cpp`; component size asserts are now 56 and 120).
- At the default 1.5°, a 2 m box's penumbra radius is about 2.6 cm, which barely shows. 8° shows the contact hardening plainly.
- **Review (engine-reviewer, Opus).** No Medium findings. Fixed: H1 (search misses small casters), L1 (steep receivers), L2 (stale `ShadowCounts.z` comment), L3 (custom-shader docs: `DE_SHADOW_PCF_ONLY` and the tint bit flags) and L4 (`SceneFilesTest` round-trips the new angles). Left as they are:
  - L5: the filter-probe phase can't fail on stale answers, because the probes are PCF-only under every filter. It only guards against someone removing `DE_SHADOW_PCF_ONLY`.
  - H1's test is a floating 0.1 m cube, not a thin pole as the plan suggested. A pole's long shadow still hit the old ring of taps. The cube check fails against the old search (umbra 0.459, PCF 0.247) and passes against the fix (0.216).
  - L6: FXC might flatten the filter branch, which would cost time, not correctness. That moves to Phase 3's DXBC check.

### Phase 2 (2026-12-03, branch `feat/pcss-soft-shadows`)

- **Fields.** `PointLight::SourceRadius` and `SpotLight::SourceRadius` (world units, default 0.1, clamped to 0..Range in `SubmitLocalLight`; a non-finite value is 0) are appended last, as are the component fields, which `ToLight` carries and the serialiser saves (`SourceRadius`; component size asserts 48 and 60). `SceneDebug` shows them. `LocalShadow.Record.w` = radius, `Position.w` = range (the far plane), `ShadowTile.Params.w` = a local tile's near plane. `ShadowData` stays 10704 B.
- **Soft local path.** `SampleShadowTileSoftLocal`: depths compare in the tile's depth but are linearised to planar distance, `d = n f / (f - z (f - n))`; a texel at the receiver is `Params.y * clip.w`. Penumbra `R (d - b) / b`, capped at `MaxPenumbraRadius` and at `size / 16` texels. The search is bounded by `R (d - n) / n`, which with the small near plane (`max(0.05, range * 0.002)`) almost never binds, so it is in practice the cap.
- **D9 in perspective.** A projection keeps planes planar, so the receiver's depth is exactly linear across the tile. Its gradient comes from two surface tangents pushed through the projection's derivative at the point (`(c.xyz - ndc * c.w) / w`) and a 2 x 2 solve. Same limits as the sun: slope 4, one texel of slack, a steep receiver's search held to 4 texels.
- **Shared helpers.** The sun's inline loops became `DE_ShadowBlockers` and `DE_ShadowFilterDisk`, shared with the local path.
- **Blocker search changed for both paths (review M1).** Taps 1 to 3 are now a fixed ring 2 texels out (at 30°, 150°, 270°), and the Vogel disk covers the rest. Without it, a receiver just outside a small caster's hard edge missed the caster and returned 1.0, leaving a hard step. The spot's 0.1 m cube check had 0 in-between pixels against PCF's 2 before the ring and 2 after. Phase 1's sun checks still pass.
- **D4 changed: guard band on every soft local tile.** Under PCSS a point or spot light with a radius draws its tiles with `guard = size / 16 + 2 + ceil(NormalBias * 1.75)` texels instead of 2. The extra term covers the normal offset, which can push a sample about one texel past a face's edge (review L3). Spot lights get it too, because a tile's edge touches the cone only at its midpoints and the rim is still lit there (review L4). The guard changes the tile's view-projection, which `ResolveShadowCache` hashes, so a filter switch redraws such a light's tiles once and needs no epoch bump. PCF tiles keep 2.
- **Tests (Shadow Test now 80 checks).**
  - In-run A/B: spot and point under PCSS with radius 0 match PCF to the byte.
  - Spot over the box: the penumbra is 4 px at the box's base and 9 px at the far end, PCF 1.
  - Small floating cube under the spot (R 0.3) and the point (R 0.06, so the penumbra stays under the shadow's half-width; a 0.3 m light over a 0.1 m cube has no real umbra).
  - Cube-face seam, with a thin sheet whose shadow runs along the -y/+x boundary. The reach check fails with the guard forced to 2 (0.030 against a 0.078 threshold) and passes with the fix (0.149). The continuity check across the boundary passes either way, because the edge's own gradient is steeper than the step: it adds no coverage on its own.
  - `ToLight` carries `SourceRadius`, and `SceneFilesTest` round-trips it.
  - Test app: `--shadow-radius=<m>` and a "Light radius (m)" slider.
- **Verified** on Vulkan, D3D11 and D3D12 (RX 7900 XTX, Debug): Shadow Test 80/80, Scene Files 66/66, and the lighting, PBR, froxel, raymarch and procedural cases clean.
- **Review (engine-reviewer, Opus).** No High. Fixed: M1 (inner ring), L1 (filter-change wording), L2 (docs number), L3 and L4 (guard), L5 (continuity check added, though it doesn't bite) and L6 (the determinant's sign). `DebugPenumbra` still tints only the sun.
- **For Phase 3:** a second soft path is now inlined in the per-light loop of the lit and PBR shaders. Check FXC's size, compile time and branch flattening along with the sun's (Phase 1 L6).


### Phase 3 (2026-12-03, branch `feat/pcss-soft-shadows`)

- **Three PCSS bugs found while measuring, fixed in `Shadows.glsl`** (Shadow Test now 83 checks, 83/83 on Vulkan, D3D11 and D3D12, Debug; PCF unchanged to the byte):
  - *Corner light leak.* Phase 1's receiver plane minus a texel of slack lowered the comparison by up to about 0.79 m in cascade 3, behind a caster meeting the receiver in a corner (3282 lit pixels in a Dustlight frame). `DE_ShadowReceiverPlane` follows the plane in full where it falls away from the light, and where it rises only past 1.5 texels, which the normal offset and slope bias already cover as they do for PCF. The slack is gone. Check: Dustlight's corner, 41 points no brighter than PCF.
  - *Staircase at wide penumbrae.* An "every blocker tap hit, return 0" early-out cut a wide penumbra's faint tail to black in texel steps, because a wide disk still reaches light between the sparse outer taps. `DE_ShadowUmbra` takes it only when the filter is no wider than 1.5 texels. Check: a wide penumbra's tail at `Low`, 70 points, none as dark as umbra.
  - *Mixed near and far casters.* Averaging blocker depths gave a low rail under a far ledge the ledge's distance, and a filter wide enough to see light past the rail's short shadow. `DE_ShadowBlocker` = max(the centre and inner ring's nearest blocker, the average); taps 0 to 3 return that in `z`. Check: a low rail before a 5.3 m ledge, 42 points no brighter than PCF.
- **Known limit, accepted.** A caster hidden under a higher one at the receiver isn't in the single-layer map, so the penumbra is measured from the higher one: Dustlight's alcove north corner (sill under the roof) shows a faint speckle, mean visibility 0.032 where the truth is 0. An angle gate or a second depth layer were the alternatives. Documented in `docs/shadows.md` Limits.
- **FXC (D1, Phase 1 L6).** Both soft paths stay dynamic: the loops sit under `if_nz`, nothing flattened (glslc, SPIRV-Cross `--shader-model 50`, `fxc -T ps_5_0 -O3`). Master to branch: Lit 16.7 KB / 0.50 s to 36.0 KB / 1.06 s, 460 to 1146 instruction slots; PBR 26.4 KB / 0.56 s to 45.7 KB / 1.16 s, 721 to 1406.
- **Cost** (Release, Vulkan, Dustlight frozen at 1600 x 900, RX 7900 XTX). Measured in one run that switches PCF and the test filter every 30 frames (8 settle frames skipped), because separate runs drifted by 1 to 3 ms with other load on the machine; a PCF-against-PCF control reads +0.000 / +0.002 ms. PCSS over PCF, lit pass (`Renderer3D` timer), ms:

  | | View 1, 15:00 | View 3, 10:00 |
  |---|---|---|
  | Low | +0.046 | +0.052 |
  | Medium | +0.078 | +0.087 |
  | High | +0.087 | +0.104 |
  | High, 8° sun | +0.126 | +0.122 |

  PCF: master 0.473 ms, branch 0.471 ms (separate quiet runs). The blocker search is 0.02 (8 taps) to 0.035 ms (16); the filter is the rest. The harness was removed before commit.
- **Optimisations tried and dropped.** A staged filter (8 strided taps first, stop if all dark and every blocker hit) halved High at 8° to +0.061 ms but brought the staircase back (8 to 9 k pixels up to 58 levels darker in view 3 at 10:00, 3 of 70 tail points). Turning the Vogel direction by a rotation step instead of a sin and cos per tap, and scaling the filter's taps with its area (8 at 1.5 texels), each moved the cost by less than the run-to-run noise (about 0.015 ms). The remaining cost is the filter's reads in wide umbrae; a min/max depth mip of the atlas would prove those dark in 1 to 4 reads. The owner accepted the cost as it is.
- **Dustlight (O6).** Flags `--shadow-filter=pcf|pcss|hard`, `--soft-quality=low|medium|high`, `--sun-angle=<deg>`. The panel has a Shadows section: Filter; under PCSS Soft quality, Max penumbra and Tint by penumbra; Sun angle (0 to 10°) and Lantern radius (0 to 0.3 m); and the `Shadows` and `Renderer3D` timers. Before/after: view 3 at 10:00, PCF against PCSS Medium and PCSS High at 8° (the pergola's shadows harden toward the beams).
- **Review (engine-reviewer, Opus).** No High or Medium. Fixed: L1 (a shadowed `block` local, MSVC C4456), L2 (the blocker-search comment sat above `DE_ShadowBlockerTaps`), L3 (the receiver-plane comment now says the default biases clear the rising side "about as" for PCF, and `docs/shadows.md` Limits says lowered biases show acne on grazing receivers before PCF) and L8 (`<glm/gtc/constants.hpp>`, README wrap). Left, for the PR:
  - L4: within the inner ring's 2 texels of a low caster inside a far caster's wide penumbra, the filter narrows to the low caster's and gives the far penumbra a hard rim about 2 texels wide. The cost of the mixed-caster fix; a GPU look in view 3 at 10:00, High, 8°.
  - L5: the 1.5-texel umbra early-out can clip a few percent of light where a 1 to 2 texel crack of light falls between the fixed ring's taps.
  - L6: the filter checks' last frame draws 30 of `k_MaxScenesPerFrame` (32) scenes; three more filter images would need their own frame.
  - L7: the three new checks have not run under llvmpipe; master's Linux smoke test will.
