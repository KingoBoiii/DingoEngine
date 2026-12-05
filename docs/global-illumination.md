# Global illumination

Baked irradiance volumes light a scene's PBR and lit materials, and its froxel fog, with sky light, emissive light and sunlight
bounced off static geometry. A dark hall then gets darker than an open field, and a sunlit floor
brightens the walls around it. The work is in progress (plan
`.claude/plans/2026-12-03-global-illumination-plan.md`): the showcase comes in a later phase. This page covers what exists now.

## Data

`IrradianceVolumeData` (`DingoEngine/Graphics/IrradianceVolume.h`) is a box grid of probes, stored
as a `.dgi` file (`Load`, `Save`). Each probe holds baked SH L2 irradiance (9 coefficients) in separate channels:

- `Sky`: the response to a uniform sky of radiance 1;
- `Static`: emissive surfaces at their baked strength;
- `Sun[k]`: bounce light from a directional light of decoded colour 1 travelling along the k-th
  baked direction (up to 16, in path order). Direct sunlight is never baked; it stays the live,
  shadowed light.

The runtime record keeps L1 plus a ZH3 zonal term, 56 B per channel plus a fixed 488 B per probe (1048 B with 8 sun keys, the sky and the emissive channel). L1 alone rings: a probe above a bright
sunlit floor made up-facing bounce read 0. `.dgi` version 2 holds the L2 sources; older bakes are refused and must
be rebaked.

Positions are relative to the volume's entity, so a room carries its GI wherever it is placed.

## Lighting a scene

```cpp
IrradianceVolume* hall = IrradianceVolume::Create(*IrradianceVolumeData::Load("gi/hall.dgi"));

renderer->BeginScene(camera);
renderer->SubmitIrradianceVolume(hall, hallEntityPosition);   // GIVolumeSettings optional
// ... lights, environment, meshes ...
renderer->EndScene();

delete hall;   // before Renderer::Destroy, never between submit and that scene's EndScene
```

`IrradianceVolume::Create` uploads the probes and the visibility atlas; it returns `nullptr` without
a graphics device or for data that isn't `IsValid`. `GetData()` keeps everything but the channel
coefficients and the atlas, which live only on the GPU.

`SubmitIrradianceVolume` is scene-scoped like `SubmitFogVolume`. A scene keeps up to
`Renderer3D::k_MaxGIVolumes` (4): the higher `Priority` first, then the smaller volume. Each lights
the points inside its probe grid and fades out over half a probe spacing beyond it, into the next
volume or the scene's ordinary ambient.

| `GIVolumeSettings` | Default | Meaning |
|---|---|---|
| `Intensity` | 1 | Multiplies all of the volume's light, 0 to 16. |
| `NormalBias` | -1 | Metres a lookup moves along the surface normal; negative takes the bake's. |
| `ViewBias` | -1 | Metres a lookup moves towards the viewer; negative takes the bake's. |
| `Priority` | 0 | Where volumes overlap, the higher priority lights the point. |
| `PathTolerance` | 0 | Degrees a directional light may lie off the baked sun path and still bounce; 0 = half the angle between neighbouring sun keys, at least 5. |

## In a scene

A `GIVolumeComponent` on an entity with a `Transform3DComponent` places a volume: a box of `Size`
metres centred on the entity's world position. Only the translation counts; a rotated or scaled
entity warns once and the volume stays axis-aligned. `Scene::SubmitLights` submits every enabled
one with `Data` after the fog volumes, skipping inactive entities.

| `GIVolumeComponent` | Default | Meaning |
|---|---|---|
| `Size` | 8, 4, 8 | Edge lengths of the box the next bake covers. |
| `Spacing` | 1, 1, 1 | Metres between neighbouring probes for the next bake. |
| `Data` | null | The baked probes (`IrradianceVolume*`); not owned. In a scene file `asset:` (a `.dgi`) or `res:`. |
| `Intensity`, `NormalBias`, `ViewBias`, `Priority`, `PathTolerance` | as `GIVolumeSettings` | Passed to `SubmitIrradianceVolume`. |
| `Enabled` | true | False takes the volume out of the scene. |
| `Bake` | `GIBakeSettings` | How `GIBake` bakes this volume. |

### Baking

```cpp
// Once, e.g. on a key press:
m_Bake.Start(scene, hallVolume);         // reads the scene once

// Every OnUpdate while it runs:
if (m_Bake.Step(4.0) && m_Bake.GetState() == GIBakeState::Done)   // ~4 ms of tracing a frame
{
    m_Bake.GetResult()->Save("assets/gi/hall.dgi");
    m_HallGI = IrradianceVolume::Create(*m_Bake.GetResult());       // the caller owns it
    hallVolume.GetComponent<GIVolumeComponent>().Data = m_HallGI;
}
```

`GIBake` traces on the CPU over every active, visible `MeshRendererComponent` with `Static = true`
whose bounds come within one volume diagonal (the length of `Size`) of the box. Skinned and dynamic
meshes, and static ones farther away, neither block nor bounce light, though GI lights the first two.
A mesh bounces its decoded colour, times, for a PBR material, `BaseColor`, its albedo map's average
colour and `1 - metallic` (the `Metallic` factor, from its `SurfaceOverride` when it has one, times
the metallic-roughness map's average blue). It glows with its emissive colour times strength (from
its `SurfaceOverride` when it has one; for PBR also times its emissive map's average). Geometry is
taken relative to the volume, so a room prefab carries its bake wherever it is placed.

| `GIBakeSettings` | Default | Meaning |
|---|---|---|
| `RaysPerProbe` | 256 | Rays from each probe, 16 to 4096. |
| `Bounces` | 3 | Indirect bounces after the direct one, 0 to 8. |
| `SunAngles` | 8 | Sun keys taken from a day/night path when `SunDirections` is empty, 1 to 16. |
| `Seed` | 0 | The same seed and scene give the same bake on one binary. |
| `IncludeEmissive` | true | Bake emissive surfaces into the `Static` channel. |
| `SunDirections` | empty | Directions the sunlight travels, one channel each. Empty takes the first enabled `DayNightCycleComponent`'s path from 6 to 18 h in `SunAngles` keys, else the first `DirectionalLightComponent`'s direction, else no sun. |

`Step(budgetMs)` works on the main thread with the job workers and returns true once the bake has
ended: `GetState()` is then `Done`, `Failed` (`GetError()`) or `Cancelled`. Texture averages read
back from the GPU, so when `Start` runs inside a frame and a static mesh's PBR material has an
albedo, emissive or metallic-roughness map of its own (not the engine's white placeholder), the bake
waits in `Gathering` until the next frame; `Run()` then returns false and you step across frames
instead. A volume above 65,536 probes is refused.

With empty `SunDirections` and no `DayNightCycleComponent`, the sun is the first active
`DirectionalLightComponent`'s direction at `Start`. A scene with no light at all is lit by the
renderer's default light, which the bake doesn't see, so it bakes no sun channel.

`Scene::IsGlobalIlluminationStale(volume)` is true when the volume's `Data` was baked from another
box, spacing, `Bake`, sun path or set of static meshes (moved relative to the volume, a changed mesh,
colour, material colour or emission). Entity order and static meshes beyond the gather distance
don't count, so a saved and reloaded scene or a room prefab placed elsewhere stays fresh. It compares
against the component's own `Bake`, so a volume baked with other settings reads as stale; texture
pixels are not compared; and a sun taken from a `DirectionalLightComponent` counts as it points now,
so a scripted sun turns the volume stale as it moves. Floats are hashed rounded to 1/4096 (a
quarter millimetre, or 0.00024 of a colour), so a `.dgi` baked on Windows almost always reads fresh
on Linux and the reverse, and a change smaller than that doesn't count. Debug builds warn at
`Scene::OnStart` for each stale volume; Release never hashes.

## How the channels combine

Each frame the renderer combines the channels with the scene's live lights on the GPU, and skips the
work when nothing they depend on changed:

- `Sky` × the environment's mean radiance (× its `Intensity` × `LightingIntensity`), or the decoded
  ambient colour when the scene has no lit environment;
- `Static` × 1;
- each `Sun[k]` × the decoded colour of every directional light that lies on the baked path near
  key k, blended between the two neighbouring keys by angle. A light within `PathTolerance` of the
  path gets all of it, fading to none at twice the tolerance. A day/night moon that travels along the
  same great circle reuses the sun channels at its own colour.

Everything is multiplied by `Intensity`.

## What materials and fog get

Inside a volume, a PBR material's diffuse ambient blends from the environment (or the flat ambient)
to the volume's irradiance by the volume's coverage, and its environment reflections dim with the
probes' sky visibility, so a closed room shows no sky in its floor. Direct lights, shadows,
emissive and the ambient floor are unchanged.

A lit material's ambient colour blends to the volume's irradiance / π the same way (lit lights in
the encoded colour space, so the irradiance is encoded first). Outside every volume it is the
ambient colour, unchanged.

Froxel fog (`VolumetricFog`) inside a volume takes its ambient light from the probes' mean
radiance instead of the sky ambient, so fog in a closed room stays dark. It reads no visibility,
so it can bleed through a thin wall by up to one probe spacing. Ray-marched fog volumes
(`FogVolume` with `Raymarch`) still use the sky ambient.

A custom shader can read volumes through `<DingoEngine/GlobalIllumination.glsl>`
(`DE_SampleGlobalIllumination`, inside `if (GIParams.x > 0.5)`); it must declare the whole set of
bindings it lists or none of them.

## Debug panel

The F4 panel's "Renderer3D global illumination" section shows each volume's probes (inactive
ones counted), sun keys and memory, and for each directional light the pair of baked sun keys it
blends and the weights, or "off the baked path". It has:

- **Irradiance volumes**: turns GI off for the renderer, as if no volume were submitted.
- **GI only**: draws every PBR and lit surface as a white surface lit only by its ambient: the
  volumes' irradiance / π where they cover it, the sky or ambient colour elsewhere. Albedo, direct
  light, shadows, emission and fog drop out.
- **Probe spheres**: one small sphere per probe, shaded with its irradiance by normal; inactive
  probes (inside geometry) are red.
- **Specular occlusion**: how much the probes' sky visibility dims PBR reflections (0 to 1,
  default 1).
- A volume-entity list with **Check staleness** (hashes every static mesh, so it runs only on the
  button) and **Bake**. Bake runs `GIBake` for about 8 ms per frame while the panel is drawn and
  reloads the component's existing `Data` in place; it does not save the `.dgi`, and it needs a
  component that already has `Data`. It pauses while the panel is closed and cancels when no
  volume is listed.

## Statistics

`Renderer3D::Statistics`: `GIVolumes` (volumes the scene lit with), `GIProbes` (their probes) and
`GIComposes` (1 when the scene recombined the channels).
