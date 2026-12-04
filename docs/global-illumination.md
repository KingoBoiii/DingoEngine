# Global illumination

Baked irradiance volumes light a scene's PBR materials with sky light, emissive light and sunlight
bounced off static geometry. A dark hall then gets darker than an open field, and a sunlit floor
brightens the walls around it. The work is in progress (plan
`.claude/plans/2026-12-03-global-illumination-plan.md`): scene components, the bake API, lit
materials, debug views and the showcase come in later phases. This page covers what exists now.

## Data

`IrradianceVolumeData` (`DingoEngine/Graphics/IrradianceVolume.h`) is a box grid of probes, stored
as a `.dgi` file (`Load`, `Save`). Each probe holds SH L1 irradiance in separate channels:

- `Sky`: the response to a uniform sky of radiance 1;
- `Static`: emissive surfaces at their baked strength;
- `Sun[k]`: bounce light from a directional light of decoded colour 1 travelling along the k-th
  baked direction (up to 16, in path order). Direct sunlight is never baked; it stays the live,
  shadowed light.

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

## What PBR materials get

Inside a volume, a PBR material's diffuse ambient blends from the environment (or the flat ambient)
to the volume's irradiance by the volume's coverage, and its environment reflections dim with the
probes' sky visibility, so a closed room shows no sky in its floor. Direct lights, shadows,
emissive, fog and the ambient floor are unchanged. Lit materials don't sample volumes yet.

A custom shader can read volumes through `<DingoEngine/GlobalIllumination.glsl>`
(`DE_SampleGlobalIllumination`, inside `if (GIParams.x > 0.5)`); it must declare the whole set of
bindings it lists or none of them.

## Statistics

`Renderer3D::Statistics`: `GIVolumes` (volumes the scene lit with), `GIProbes` (their probes) and
`GIComposes` (1 when the scene recombined the channels).
