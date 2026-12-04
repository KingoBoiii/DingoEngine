**Status**: in progress — Phases 1–3 committed; Phase 4 done (uncommitted, 2026-12-04); next Phase 5 (owner accepted O1–O10 2026-12-03; designed against master `0c8063f4`)

# Global illumination: baked irradiance probes with day/night channels, DDGI-ready

Today PBR diffuse ambient is the sky's SH9 irradiance everywhere (`Renderer3D_Pbr.glsl:122`); the flat path uses the ambient colour (`:117`) and lit materials use `AmbientColor` (`Renderer3D_Lit.glsl:74`). A dark hall gets as much sky light as an open field, and a sunlit floor bounces nothing.

This plan adds axis-aligned volumes of baked probes. Each probe stores SH L1 irradiance in separate channels: sky, static emissive, and the sun at N directions along its path. A compute pass combines the channels each frame with the live light colours, and the lit shaders sample the result through one include whose interface a later DDGI phase keeps.

Suggested branch `feat/global-illumination`, one PR with a phases checklist. Minor release (public API). Renderer-core work: suggest Opus for Phases 2 and 4.

**Corrections to the brief (checked in code):**
- The perf pass's SH rotation is a one-dispatch GPU `ShRotate` compute pass, run only when the source or rotation changes (`Renderer3D.cpp:2966-2988`).
- Perf Phase 8 (clustered lights) was **shelved** (`.claude/plans/done/2026-12-01-performance-pass-plan.md:443`); nothing from it is on master.

## Interactions with other plans

- **HDR chain** (auto-exposure, colour grading, HDR output: all drafts). GI adds linear irradiance before the shader's `LinearToSrgb` (`Renderer3D_Pbr.glsl:240`), so post still sees encoded values and auto-exposure's encoded-unit metering (`2026-12-01-auto-exposure-plan.md:17`) needs no change. Interiors get darker and bounce-lit floors brighter, so the exposure range shifts. GI depends on none of them; if one lands first, GI's checks are in-run A/B (GI on vs off), not byte matches against master.
- **SSAO** (`rendering.md:455`) multiplies the colour after shading and stays as is. Material AO multiplies GI diffuse, as it does IBL diffuse today (`Renderer3D_Pbr.glsl:130`).
- **Clustered lights** (shelved). GI doesn't touch the local-light loop. GI takes `CameraData` @1888, where P8 would have appended (`performance-pass-plan.md:527`); a revived P8 appends after it. Local lights get no GI.
- **Volumetric fog.** The inject kernel's ambient (`VolumetricInject.glsl:50`) is sky ambient, so fog glows inside dark rooms. Phase 4 lets inject read GI L0 (no visibility) inside a volume.

## Owner decisions

All ten accepted as recommended on 2026-12-03; the *Alternatives* stay for the record.

- **O1. Placement.**
  - *Recommend:* `GIVolumeComponent` with a box `Size` centred on its entity and a hand-set `Spacing`. Up to 4 volumes per scene (`k_MaxGIVolumes`); the smallest containing volume wins and fades over its outer half-cell into the next containing volume or the sky IBL. At most 65,536 probes per volume (warn and refuse to bake above). Probe data is relative to the volume entity, so a prefab room carries its GI. Translation only: rotation or scale warns once and is ignored.
  - *Alternative:* auto-fit to the static geometry's bounds (less control; outdoor scenes over-allocate).
- **O2. SH order.**
  - *Recommend:* **L1** (4 RGB coefficients). Uses `DE_ShBasis` 0–3 and `DE_ShLambertOverPi` (`Ibl.glsl:16-45`) unchanged, and DDGI can update it per frame. Diffuse irradiance from probes 1–4 m apart is low-pass anyway.
  - *Alternative:* L2 (2.25× memory and ALU; same code as the IBL path, `Ibl.glsl:71`).
- **O3. Channels.**
  - *Recommend:*
    - `Sky`: response to a unit uniform sky, scaled at runtime per RGB by the live sky's mean radiance (`Sh[0]·0.282095·EnvironmentParams.y`), or by `SrgbToLinear(AmbientColor)` without an environment.
    - `Static`: emissive surfaces, scale 1.
    - `Sun[N]`: N travel directions in path order, default 8, max 16. Bounce only; direct sun stays the live shadowed term.
    - All channels store irradiance/π in linear units per unit decoded light: the unit `PbrAmbient` multiplies by `diffuseColor` (`:130`) and the unit lights use (`SrgbToLinear(Color)·π`, `:216`; `Color` is colour × intensity before decoding, `Renderer3D.cpp:2681`).
  - *Alternative:* bake the sky against the scene's actual sky and scale by a ratio of L0 terms. Exact for a static `.hdr`, but day/night skies lose their colour shift.
- **O4. Light leaking.**
  - *Recommend:* DDGI's own data, baked now: per-probe depth moments in an octahedral RG16F atlas (8×8 + 1-texel border), Chebyshev visibility, backface weight and normal/view bias; a probe with >25% backface hits is inactive; relocation up to 0.45 × spacing. DDGI reuses all of it unchanged.
  - *Alternative:* biases plus a validity flag only. Cheaper, but leaks at thin walls; moments would arrive with DDGI as a format v2 section.
- **O5. Bake.**
  - *Recommend:* a **CPU path tracer** over an engine-owned BVH built from `Mesh::GetVertices/GetIndices` (`Mesh.h:92-94`), parallel via `Internal::Jobs::ParallelFor` (`Core/Jobs.h:20`).
    - Trace once per probe: 256 rays, caching hit position, normal, albedo and N sun shadow rays. Then 3 bounce iterations read the previous iteration's probe field at the cached hits (DDGI's recurrence; code shared later).
    - Deterministic: each probe seeded by (probe index, `Seed`), bit-identical across thread counts on one binary.
    - Headless: no GPU, same result on every backend.
    - Cost: ~2.3k rays per probe; Dustlight ~1 s, DungeonCrawler3D/Hearthvale ~3–10 s on 16 threads (*estimate, unverified*).
  - *Alternative:* GPU cube rasterisation per probe (fast on a GPU; slow and backend-dependent on llvmpipe; no headless test).
- **O6. Save format.**
  - *Recommend:* a sidecar binary **`.dgi`** as new `AssetType::IrradianceVolume` (`AssetTypes.h:22-35`, extension in the `AssetTypes.cpp:58` style). `GIVolumeComponent::Data` references it as `asset:` or `res:`, like `SkyboxComponent::Environment` (`SceneSerializer.cpp:1157-1174`). Packs into `.dpak` and registers on mount (`AssetPackaging.cpp:303-319`).
  - *Alternative:* base64 embedded in `.dscene` (megabytes of JSON, slow diffs).
- **O7. Day/night binding.**
  - *Recommend:* **direction matching.** Each submitted directional light within `PathTolerance` of the baked path gets bounce from the two neighbouring keys, weighted by angle along the arc, fading out between 1× and 2× tolerance (default half a key step, at least 5°).
    - `DayNightCycleComponent`'s path is a great circle (`Components.h:625-635`), so the moon's `-SunTravel` (`DayNightLighting.cpp:43`) lies on the baked arc and reuses the sun channels at its own colour.
    - Dustlight's non-great-circle `SunCycle` (`examples/Dustlight/src/SunCycle.h:27-40`) and plain `DirectionalLightComponent` suns work the same way.
  - *Alternative:* key on `TimeOfDay` (only `DayNightCycleComponent`; the moon needs a special case).
- **O8. Lit materials.**
  - *Recommend:* lit gets GI too (Phase 4). Inside a volume it replaces `AmbientColor.rgb` with `LinearToSrgb(E/π)` (lit lights in the encoded domain), so Hearthvale and DungeonCrawler3D can opt in.
  - *Alternative:* PBR only (Dustlight is the only PBR example).
- **O9. Showcase.**
  - *Recommend:* **Dustlight**: PBR, a dark hall with sunlit windows, procedural sky, sun cycle, `--check`.
  - *Alternative:* DungeonCrawler3D (needs O8; has no sun).
- **O10. Geometry that bakes.**
  - *Recommend:* active `MeshRendererComponent`s with `Static = true` (`Components.h:690`). Skinned and dynamic meshes neither occlude nor bounce, but still receive GI.
  - *Alternative:* every active mesh renderer at bake time.

## Further decisions (designer's, adopted unless the owner objects)

- **D1. Bindings.**
  - PBR: `DE_GIVolumes` (readonly std430) at 23, `DE_GIProbes` at 24, `u_GIVisibility0..3` at 25–28, sampler aliased to `u_EnvironmentSampler` (14). Replaces "23 up is reserved" (`Renderer3D_Pbr.glsl:8`).
  - Lit: 14, 16, 17–20, and `u_GISampler` at 15 (s15 is D3D11's last sampler, `rendering.md:173`).
  - No new UBO (D3D11 has no b23). Overridable via `DE_GI_*_BINDING` defines, like `Volumetrics.glsl`.
  - Bound by name through a new private `Material::SetGlobalIlluminationResources` beside `SetVolumetricResources` (`Material.cpp:326`, `MaterialAccess.h:16`).
  - The 4 visibility atlases are picked by a `switch` with explicit-LOD `textureLod` (no dynamic texture indexing, for FXC). Empty slots get a 1×1 placeholder.
- **D2. Camera block.** Append `glm::vec4 GIParams` @1888 (x = volume count, 0 = off; y = debug view; z = specular-occlusion strength; w = reserved); `sizeof(CameraData)` becomes 1904. Update the static_assert (`Renderer3D.h:963`) and the mirror (`Renderer3DCamera.glsl:47`). Every GI fetch sits inside the uniform `GIParams.x > 0.5` branch, so a scene with no volume is bit-identical.
- **D3. Combined record** (the DDGI contract), 64 B per probe: `C0` = (L0.rgb, sky visibility or -1 for inactive); `C1..C3` = (L1 y/z/x rgb, offset x/y/z). Volume record (64 B): origin, spacing, counts, probe base, intensity, edge fade, normal/view bias, atlas tiles per row.
- **D4. Shader interface.** `<DingoEngine/GlobalIllumination.glsl>` exposes `DE_GISample DE_SampleGlobalIllumination(vec3 world, vec3 normal, vec3 geometricNormal, vec3 toCamera)` returning `{ vec3 IrradianceOverPi; float SkyVisibility; float Weight; }`. 8-probe cage with DDGI weights. Pure helpers (octahedral encode, weights, L1 evaluation) are in the GLSL subset that compiles as C++, like `Ibl.glsl:1-4`, so unit tests and the baker share them.
- **D5. `PbrAmbient`** (`:115-133`), `w` = `Weight`: diffuse irradiance = `mix(sh9, gi.IrradianceOverPi, w)`; specular × `mix(1, gi.SkyVisibility, w·GIParams.z)` (removes sky reflections indoors); the flat path likewise. `PbrAmbientFloor` unchanged (`:238`).
- **D6. Compose pass.** `GlobalIlluminationCompose.glsl` (compute, 64 threads) reads the source channels (half-packed `uint`, `unpackHalf2x16`), `m_IblIrradiance` for the sky scale (no readback) and a volatile `GIComposeData` UBO at 0, and writes the combined buffer.
  - Runs in `EndScene` after `PrepareEnvironmentLighting` and `ApplyProceduralSun`/`TintSun` (`Renderer3D.cpp:699-717`), before the camera upload (`:736`) and `ClearSceneLights` (`:744`), since it reads `m_CameraData.DirectionalLights`.
  - Skipped when its key is unchanged (volume id + generation, IBL source id + generation + rotation, light colours and directions, ambient). Stat `GIComposes`. One UAV on D3D11 (limit 8).
- **D7. Albedo.** Decoded (material `BaseColor` × mesh colour × texture average), clamped to 0.9. Texture average from `Texture::ReadSubresource` of the last mip (`Texture.h:222`); async, so the gather spans frames. No-mip textures read mip 0 (*unverified for lit textures*). Emission = decoded emissive colour × strength.
- **D8. Bake API.** `GIBake::Step(budgetMs)` runs time-sliced on the main thread (no `ParallelFor` from a second thread; its safety there is *unverified*). `Run()` blocks, for `--bake-gi` and tests. The gather reads the registry on the main thread; workers only read the BVH and write their own probe slots.
- **D9. Staleness.** The `.dgi` stores a 64-bit hash of volume + bake settings and, per baked entity, its world matrix relative to the volume, a mesh content hash (cached per `Mesh::GetId()`), albedo and emission. Debug warns once at scene start when stale; Release never hashes. Also `Scene::IsGlobalIlluminationStale(Entity)`.
- **D10. `.dgi` v1 layout.**
  - Header: magic `DGI1`, `Version`, counts, local origin and spacing, SH order, channel table (kind Sky=0 / Static=1 / Sun=2 / reserved Dynamic=3, plus a direction), bake hash, CRC32 (`Core/Crc32.h`).
  - Section table (kind, offset, size): `ProbeState` (half offset + flags), `ChannelSh` (6 `uint` per probe per channel), `Visibility` (atlas, 10×10 RG16F tiles), `BakeSettings`.
  - Readers skip unknown sections and refuse a newer `Version`. Distances clamp to the volume diagonal so moment² stays in half-float range (65504, i.e. 255 m).

## Memory (N = 8, 10 channels)

Per probe: source 10 × 24 B + state 8 B + visibility 400 B + combined 64 B ≈ **712 B**.

| Scene | Volume | Probes | Memory |
|---|---|---|---|
| Dustlight hall 12×5×16 m (`RoomBuilder.h:12-14`) at 1 m | 13×6×17 | 1,326 | 0.94 MB |
| DungeonCrawler3D, *assumed* 80×80 m, 2 m × 1.25 m | 41×41×3 | 5,043 | 3.6 MB |
| Hearthvale, *assumed* 128×128×16 m at 4 m | 33×33×5 | 5,445 | 3.9 MB |

L2 would be ~1 KB per probe. A volume at the 65,536-probe cap is ~47 MB.

## Public API (all `///`-documented)

- `include/DingoEngine/Graphics/IrradianceVolume.h`:
  - `IrradianceVolumeData`: CPU data, `Load(path)`, `Save(path)`, `GetBakeHash()`.
  - `IrradianceVolume`: GPU resource, `Create(const IrradianceVolumeData&)`, `GetId()`, `GetGeneration()`. Upload deferred to the first `EndScene`, like `Environment::Prepare`.
- `Renderer3D::SubmitIrradianceVolume(const IrradianceVolume*, const glm::vec3& origin, const GIVolumeSettings&)`, scene-scoped, next to `SubmitFogVolume` (`Renderer3D.h:390`). Stats `GIVolumes`, `GIProbes`, `GIComposes`.
- `GIVolumeComponent { Size, Spacing, Data (IrradianceVolume*), Intensity, NormalBias, ViewBias, Priority, Enabled, GIBakeSettings Bake }`.
  - `GIBakeSettings { RaysPerProbe = 256, Bounces = 3, SunAngles = 8, Seed, IncludeEmissive = true, std::vector<glm::vec3> SunDirections }`. Empty `SunDirections` takes the scene's `DayNightCycleComponent` path over 6–18 h, else the first `DirectionalLightComponent` (N = 1).
- `include/DingoEngine/Scene/GlobalIllumination.h`: `GIBake::Start(Scene&, Entity volume, const GIBakeSettings&)`, `Step`, `Run`, `GetProgress`, `Cancel`, `GetResult`.

## Phases (one session each; each verifiable on llvmpipe)

### Phase 1: data and CPU baker (no GPU)

1. `Graphics/GlobalIlluminationMath.glsl` (C++-compilable): octahedral mapping, L1 projection and evaluation reusing `DE_ShBasis`, DDGI weights.
2. `Graphics/GIBaker.{h,cpp}`: BVH, tracing, classification and relocation, moments, bounce iterations, per-probe seeds.
3. `IrradianceVolumeData` with `.dgi` read and write.
4. Doctests in `test/UnitTests/src/GIBakerTests.cpp` and `IrradianceVolumeFormatTests.cpp` (pattern: `IblTests.cpp:325-332`):
   - empty scene: sky L0 gives E/π = 1; a closed box gives sky 0;
   - a red wall tints a Sun channel, with L1 pointing at the wall;
   - 1 thread vs N threads is bit-exact;
   - a probe inside a wall is inactive or relocated;
   - `.dgi` round-trip is byte-stable; an unknown section is skipped; a newer version is refused;
   - the GLSL helpers match the baker.

*Owner:* run `Dingo-UnitTests` on MSVC (cross-compiler float tolerance).

**As built (Phase 1, 2026-12-04, branch `feat/global-illumination`):**
- Files: `Graphics/Shaders/GlobalIlluminationMath.glsl`, `Graphics/GIBaker.{h,cpp}` (`Internal::GI::Baker`: `Begin`/`Step(budgetMs)`/`Run`/`Cancel`/`GetProgress`/`GetResult`/`SampleField`), `include/DingoEngine/Graphics/IrradianceVolume.h` (`GIBakeSettings`, `GIChannelKind`, `GIChannel`, `IrradianceVolumeData` with `Load`/`Save`/`IsValid`), `Graphics/IrradianceVolume.cpp` and `IrradianceVolumeFormat.h` (`Internal::Encode/DecodeIrradianceVolume`). `Crc32` moved from `Asset/Pack/` to `Core/` (engine-internal list in `check-layers.py`) so Graphics can use it.
- The baker takes `GI::BakeInput { Size, Spacing (vec3), Settings, Meshes }` with meshes already in volume-local space, CCW front faces. Phase 3's gather builds it and must flip the winding of a mirroring transform (negative determinant).
- Grid: counts = round(Size / Spacing) + 1 per axis, centred on the entity (`GI::ComputeGrid`). Probes on a triangle's plane (a box that matches the room's inner faces) are first nudged 0.2 × min spacing along each touching face's normal, then RTXGI relocation runs (64 rays, 4 rounds, limit 0.45 × spacing). Offsets are rounded through half so bounces use what the GPU gets.
- Channels are always Sky, Static, then one Sun per resolved direction (2 + N, N ≤ 16). The decoder and `IsValid` enforce that order, unit sun directions, a finite positive spacing and `VisibilityTilesPerRow == ceil(sqrt(probes))`.
- `ProbeState` is 4 halves: offset xyz and **sky visibility (fraction of escaping rays) or -1 for inactive** in w, replacing D10's "flags"; compose copies w straight into D3's `C0.w`.
- Header is 72 B (CRC at byte 64 over the file with that field zeroed, then a reserved word). `BakeSettings` also stores the bake's `NormalBias`/`ViewBias` (0.05 and 0.2 × min spacing), exposed as `IrradianceVolumeData::NormalBias/ViewBias`: Phase 2 should default the volume record's biases to them.
- The cage (base, alpha, corner, probe index, trilinear, atlas texel) lives in `GlobalIlluminationMath.glsl`; the baker and `GIBakerTests.cpp`'s `ShaderSample` both call it, so Phase 2's `GlobalIllumination.glsl` loop must call the same helpers and copy `ShaderSample`'s structure. The 0.001 trilinear floor is on the product, not per axis.
- Moments are rounded through half before the bounce passes read them. A bake refuses more than 2^26 cached hits (probes × rays, 1 GiB).
- Tests: 13 doctests in `GIBakerTests.cpp` and `IrradianceVolumeFormatTests.cpp`; all pass on MSVC Debug (385/385 overall). Not built on Linux/GCC in this session.
- Phase 2 must add `GlobalIlluminationMath.glsl` to `s_EmbeddedShaders` when a shader first includes it.

### Phase 2: GPU resource, compose and PBR sampling

1. `IrradianceVolume`, the compose pass, `GIParams` (D2), the `GlobalIllumination.glsl` include; `.inl` files and `s_EmbeddedShaders` rows (`EngineShaders.cpp:61-93`).
2. PBR integration (D5), `SubmitIrradianceVolume`, an internal on/off switch in `Renderer3DAccess`.
3. Test app case `GlobalIlluminationTest` (`--test=gi`), registered like `TestLayer.cpp:101`, baking a 4×3×4 room in-process:
   - no volume and GI off are bit-identical;
   - the shadowed floor gets brighter with GI on;
   - no leak across a wall;
   - the combined buffer read back with `GraphicsBuffer::ReadBack` matches the CPU compose within 1e-3;
   - two scenes in one frame with different suns.
4. `--test=ibl` and `--test=pbr` still pass.

*Owner:* 3 backends.

**As built (Phase 2, 2026-12-04):**
- Files: `Graphics/IrradianceVolumeResource.cpp` (`IrradianceVolume`), `IrradianceVolumeAccess.h`, `GICompose.{h,cpp}` (records, `ComposeData`, `MatchSunPath`, `ComputeChannelScales`, CPU `ComposeProbe`, `BuildSourceWords`), `Renderer3DGlobalIllumination.cpp`, `Shaders/GlobalIllumination.glsl`, `Shaders/GlobalIlluminationCompose.glsl`; all three GI shaders are in `s_EmbeddedShaders` (closes review L9).
- **Bindings moved (D1):** PBR binding 23 is now the PCSS shadow layer, so GI takes 24 (records), 25 (probes), 26–29 (atlases), sampler `u_EnvironmentSampler`. Lit (Phase 4) still needs its own numbers.
- **Upload is at `Create`**, not deferred: `CreateStorageBuffer`/`Texture::Create` initial data already follow the frame's timing. `GetData()` drops `ChannelSh` and `Visibility` (GPU only); Phase 4's probe spheres use `ProbeState`, which stays.
- **Record (D3)**: `Origin` (w = 1/atlas width), `Spacing` (w = 1/atlas height), `Counts` (w = first probe), `Params` (normal bias, view bias, tiles per row). `Intensity` is folded into the compose scales, not stored.
- **O7 matching lives in Graphics** (`GI::MatchSunPath`, unit-tested in `GIComposeTests.cpp`, 5 cases): Phase 3 only gathers. Fade = 1 within tolerance, 0 at 2×; past the path's end the end key takes it all.
- Fade at the volume edge: 1 inside the probe grid's box, 0 half a spacing outside it (the plan's "outer half-cell" read as outside, so walls on the grid's faces keep full GI). Volumes blend front to back in sorted order; the shader renormalises by the summed weight.
- `TextureFormat::RG16F` added (sampled only; not in the MSAA tables).
- Material: GI joins the pass-cache key only as bound or not; a new volume set or a grown probe buffer re-points the cached binding sets (review M1). Compose passes track the probe-buffer id per slot (review H1). The compose key holds the shader generation, and ignores ambient and rotation when the environment lights the sky (L1, L2).
- `GIParams.z` (specular occlusion) is a constant 1 for now; Phase 4's panel exposes it.
- Test: `GlobalIlluminationTest` (`--test=gi`), 4×3×4 m split room baked in-process (100 probes, ~0.1 s Debug). Checks: no volume ≡ GI off (bytes), open shadowed floor GI on 0.412 vs off 0.191, closed half 0.0099 (no leak), probe readback = CPU compose (max error 0), two scenes in one frame with different suns, an unchanged scene skips the compose, probe-buffer regrowth (7e; a control build with the old shared probe-buffer id fails it, 100 of 100 probes off). 24 checks pass on Vulkan, DX11 and DX12 (RX 7900 XTX, gpu-test.ps1); `ibl` 29, `pbr` 75, `fog` 99 unchanged on all three. Unit tests 390/390 on MSVC Debug. Not built on Linux/GCC; Doxygen not run.
- Review (engine-reviewer, Opus): H1, M1, M2, L1–L4 fixed; L6 documented (declare the whole GI binding set or none); L5 (FXC) covered by the DX11/DX12 runs; L7 (concrete `IrradianceVolume` class holding GPU pointers) kept, like `Environment`.
- Docs: `docs/global-illumination.md` (Phase 2 surface; Phase 5 completes it), `docs/lighting.md` `GIParams` row (block 1904 B), `.claude/reference/rendering.md` "Global illumination".

### Phase 3: scene integration and the bake API

1. Component plumbing: `GIVolumeComponent` with `DE_INSTANTIATE_COMPONENT` (`Entity.cpp:522`), `BuiltinComponents` (`ComponentStorage.h:47`), `DuplicateSubtree` (`Scene.cpp:194`), a serializer row with `sizeof` guard (nested `Bake` gets its own row), `SceneResources` table and `AssetManager::FindHandle` case (`AssetManager.h:255-268`).
2. `LightSystem::SubmitGIVolumes` beside `SubmitFogVolumes` (`LightSystem.cpp:215`, call at `:371`), through `HierarchySystem`, skipping inactive entities.
3. O7 matching; the sun is submitted first (`:284`), the moon second (`:287`).
4. `GIBake` (D8), D7 albedo, D9 hash.
5. Tests: `SceneFilesTest` sets every field to a non-default value; `PrefabsTest` instantiates a room prefab with its volume at an offset; doctests for direction matching (arc ends, tolerance fade, moon at `-SunTravel`).

**As built (Phase 3, 2026-12-04):**
- `GIVolumeComponent` (`Components.h`): `Size`, `Spacing`, `Data`, `Intensity`, `NormalBias`, `ViewBias`, `Priority`, **`PathTolerance`** (added so every `GIVolumeSettings` field has a key), `Enabled`, `Bake`; `ToSettings()`. Registered per the invariants; SceneDebug shows it read-only. Serializer row `GIVolume` with nested `Fields<GIBakeSettings>` and a new `Vec3List` io (warns on bad entries); the `sizeof` guards subtract `sizeof(std::vector<glm::vec3>)` (differs between MSVC Debug and Release).
- `AssetType::IrradianceVolume` (`.dgi`): sync load, async decode/publish, in-place reload through `IrradianceVolumeAccess::Reload` (validates, then `Upload`, which creates before it frees and bumps the generation). Packs into `.dpak` with no packer change (the packer filters by `AssetTypeFromExtension`): answers that Unverified item. `SceneResources` table, `asset:`/`res:` references.
- `LightSystem::SubmitGIVolumes` after `SubmitFogVolumes`: world translation via `WorldMemo::Transform`, warns once on rotation/scale, skips disabled, data-less and inactive volumes.
- `GIBake` (`include/DingoEngine/Scene/GlobalIllumination.h`, `src/DingoEngine/Scene/GlobalIllumination.cpp`) is an instance class (`Start`/`Step`/`Run`/`Cancel`/`GetState`/`GetProgress`/`GetResult`/`GetError`), friend of `Scene`. `Start` gathers once (scene not touched afterwards), then `Gathering` waits for texture readbacks (`weak_ptr` callbacks), then `Tracing` runs `GI::Baker`. `Run()` returns false while readbacks are outstanding inside a frame (documented).
- Gather (D7 as built): static, visible, active mesh renderers whose bounds come within one `Size` diagonal of the box (review M3); PBR albedo = decoded mesh colour × `BaseColor` × (1 − clamp(metallic factor × MR map's raw blue average)) × decoded albedo average, factor from `SurfaceOverride` when set (review H1); emission linear × emissive average for PBR, `SrgbToLinear(colour × strength)` for lit/custom. Engine white placeholders are not read back (M1). Averages decode per texel. Lit textures are not read (lit gets GI in Phase 4).
- Sun resolution: explicit `SunDirections`, else the first enabled `DayNightCycleComponent` at hours 6 + 12·k/(N−1), else the first active `DirectionalLightComponent`, else none.
- D9 as built: hash of `Size`, `Spacing`, settings (`SunAngles` only when the suns are resolved from the scene), resolved suns, then the **sorted** per-mesh hashes (relative matrix, position/index content, albedo and emission factors, metallic factor, texture-presence bits) so entity order doesn't count (review M2). No mesh-hash cache (meshes are hashed each time; Debug/tool only). Stored as `BakeHash`, overriding the baker's own. `Scene::IsGlobalIlluminationStale` compares against the component's `Bake`; Debug `Scene::OnStart` warns per stale volume.
- Tests: `--test=gi` checks 8a–8g (33 checks, pass on Vulkan, DX11 and DX12): 8a GIBake ≡ direct baker bit for bit with a dynamic mesh present; 8b staleness (mesh move, volume move, seed, colour, far mesh, creation order); 8c/8d `SubmitLights` composes and renders the same bytes as `SubmitIrradianceVolume`, with the volume under an offset parent; 8e textured PBR room ≡ direct bake with the formula albedo; 8f untextured PBR bakes in one `Run()` inside a frame; 8g `.dgi` through the AssetManager (load, `FindHandle`, `asset:` round trip, in-place reload keeps pointer and id, bumps generation). Control build with the old metallic and placeholder logic failed 8e and 8f. `SceneFilesTest` (every field, `res:` data) and `PrefabsTest` (root volume, offset instance) pass; `scene` 67, `prefab` 27, `ibl` 29, `pbr` 75, `fog` 99 unchanged on all three. Unit tests 391/391 (`.dgi` extension case). Not built on Linux/GCC; Doxygen not run.
- Review (engine-reviewer, Opus high): H1, M1–M4, L1, L2, L4–L7 fixed; L3 documented (scripted `DirectionalLightComponent` suns turn a volume stale; a scene with no light bakes no sun; explicit settings read stale). Plan item 3 (O7 matching) needed nothing here: it lives in the renderer since Phase 2.
- Needs a real GPU: hot-reloading a `.dgi` that changes the probe count while frames are in flight (D3D12, Vulkan validation).

### Phase 4: lit, debug views, fog

1. Lit integration (O8) with D1's lit bindings.
2. F4 "Renderer3D global illumination" section next to volumetrics (`ImGuiDebugPanels.cpp:435`): enable checkbox; "GI only" view (`GIParams.y`); probe spheres via `Renderer::Draw(material, 96, probeCount)` (`Renderer.h:158`), inactive in red; sun-pair weights, memory, stale flag; a Bake button with progress.
3. Inject reads GI L0 for media inside a volume (`VolumetricInject.glsl:50`).
4. `--test=gi` checks for lit and the fog A/B.

**As built (Phase 4, 2026-12-04):**
- Lit (`Renderer3D_Lit.glsl`): records 15, probes 16, atlases 17–20, sampler `u_VolumetricFogSampler` (always bound). Inside a volume `AmbientColor` blends to `LinearToSrgb(IrradianceOverPi)` by `Weight`; outside it is unchanged byte for byte.
- `GIParams.y` = "GI only": PBR `PbrGIView` (white diffuse: volumes' irradiance / π, else sky SH or `SrgbToLinear(AmbientColor)`), lit writes its ambient. `GIParams.z` = specular occlusion (default 1). Both via `Renderer3DAccess` and the F4 panel; not public API.
- Inject: `DE_FroxelAmbient` blends `DE_VolumeAmbient()` toward `LinearToSrgb` of the probes' L0 (`DE_SampleGlobalIlluminationAmbient`, new in `GlobalIllumination.glsl` under `DE_GI_NO_VISIBILITY`: trilinear over active probes, no atlases) at records 11 / probes 12. `m_VolumetricGIProbeId` rebinds 12 when the probe buffer regrows. Raymarch fog is **not** covered (it keeps `DE_VolumeAmbient`). Fog has no visibility, so it can bleed one probe spacing through a thin wall.
- Probe spheres: `GlobalIlluminationProbes.glsl` (camera 0, records 1, probes 2; 96-vertex sphere from `gl_VertexIndex`, mixed winding, cull None), `Renderer::Draw(material, 96, GIProbes)` after skinned draws. Gated on `m_Statistics.GIVolumes` because `ClearSceneLights` has already zeroed `GIParams` there (found by the new check 11a).
- F4 section after volumetrics: GI / GI only / probe spheres checkboxes, specular-occlusion slider, per-volume probes (inactive), sun keys and MB (`GIVolumeDebug`, inactive count cached by id + generation), per-light sun keys and weights, a volume-entity combo with an on-demand staleness check and a Bake button. The bake (`SceneDebug::StartGIBake`/`ApplyGIBake` under `ScenesMutex`) reloads the component's existing `Data` in place (no new volume, so no ownership change; needs `Data`; doesn't save the `.dgi`), steps 8 ms per frame only while the section draws, and cancels when no volume is listed.
- Tests: `--test=gi` checks 9–12 (16 new; 49 in the case) pass on Vulkan, DX11 and DX12: 9 lit (no volume ≡ disabled bytes; open ×2.17; closed 0.011), 10 GI-only for PBR and lit (sunlit point 0.24 vs 1.88/2.19 rendered; open/closed/flat 0.433/0.011/0.200; lit ≡ PBR), 11 probe spheres (+1 draw call; 38 of 100 centres change, the rest behind walls; debug record matches the bake), 12 froxel fog A/B (no volume ≡ disabled bytes; open half ×1.70, closed ×0.49). The panel shows eight tiles (PBR on/off, lit, GI only ×2, probe spheres, fog on/off). Lit forces cull None, so the lit room submits only its camera-facing quads; the rest casts with PBR. Regressions `lighting` 43, `pbr` 75, `ibl` 29, `froxel` 99, `raymarch` 42, `scene` 67, `prefab` 27 pass on all three (prefab's one error line is its broken-JSON check). Not built on Linux/GCC; Doxygen not run; no control runs.
- Not covered by a check: the red inactive-probe colour (this room bakes 0 inactive probes), specular occlusion < 1, the panel bake, fog after a probe-buffer regrowth.
- Review (engine-reviewer, Opus high): no High/Medium. L1 (`unique_ptr` bake, freed on failed start), L2 (cancel when no volume is listed), L4 (`LinearToSrgb` in inject), L5 (single-key label), L6 (warn once when GI buffers are missing) fixed. L3 (`PbrGIView` samples GI a second time) and L7 (debug block runs every scene, O(probes) only on a new id/generation) left: debug-view-only cost and a tiny cost.
- Open question: the GI-only view shows a dark spot on the floor right under the ceiling opening (0.24 vs 0.43 at the shadowed open point). Plausible (that patch gets no bounce from itself and only the 0.2 sky through the opening), but not proven; look before Phase 5's Dustlight bake.

### Phase 5: Dustlight, cost and docs

1. Dustlight: `--bake-gi` writes `assets/gi/hall.dgi` from `SunCycle::Evaluate` keys at 8 hours; a control-panel GI section; `--check` asserts the hall floor away from the windows is lit and that luma changes continuously as the sun moves.
2. Before/after shots (morning and noon).
3. `docs/global-illumination.md`; `.claude/reference/rendering.md` "Global illumination"; a `docs/scene-files.md` row.
4. Owner GPU measurement: Dustlight Release at 1440p, `Renderer3D` timer, GI on vs off. Target +0.3 ms or less (*estimate*).

## Later: DDGI — what must not change

- Fixed: the combined record (D3), the visibility atlas layout (O4), `DE_SampleGlobalIllumination`, the D1 bindings, `GIParams`, every `GIVolumeComponent` key.
- DDGI appends `Mode { Baked, Dynamic, BakedPlusDynamic }`; a missing key reads as `Baked`, so old scenes load.
- A compute update traces the same gathered geometry (voxelised or SDF), writes a `Dynamic` channel that compose adds, and updates the moments atlas. The atlas then needs `IsStorage`: RG16F storage relies on Vulkan's `shaderStorageImageExtendedFormats` (`rendering.md:502`); fallback R32G32F.
- `.dgi` v1 stays the initial state, and the DX11 low-quality setting.

## Needs testing on a real GPU

- FXC compiles: the 8-probe loop with switch-indexed atlases; `unpackHalf2x16` in compute (X3570/X4014).
- D3D12/Vulkan barriers when compose writes between two scenes' draws in one frame.
- Bilinear filtering of the atlas at tile borders on all three backends.
- Lit's encoded-domain GI look.
- The F4 panel bake with frames in flight, especially when the probe count changes (D3D12, Vulkan validation).
- Cost on the RX 7900 XTX (llvmpipe timings mean nothing).
- Dustlight's look on 3 backends.

## Unverified

- Bake times.
- DungeonCrawler3D and Hearthvale extents; whether DungeonCrawler3D walls are `Static`.
- `ReadSubresource` on textures without mips, and which thread its callback runs on.
- Whether `ParallelFor` is safe from a non-main thread.
- ~~Whether the `.dpak` packer's globs include `.dgi`~~: it does (Phase 3).
