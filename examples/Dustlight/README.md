# Dustlight

The v1.3 showcase of DingoEngine: sun shafts and volumetric fog in a dusty hall, with PBR props lit by
HDR environments. It uses every v1.3 feature: glTF PBR materials, image-based lighting and the skybox,
the froxel volumetric fog with sun shafts, local fog volumes (box and sphere, with noise), the raymarch
mode, and point and spot light scattering.

Run it with its own directory as the working directory, so `assets/` resolves:

```
cd examples/Dustlight
../../build/bin/Debug-windows-x86_64/Dustlight/Dustlight.exe
```

On Linux the executable is `build/bin/Debug-linux-x86_64/Dustlight/Dustlight`.

## What is in the scene

- A 12 x 5 x 16 m room with three windows in the south wall. The sun is shadowed and sweeps with the time of day.
- A hanging lantern whose spot and point lights scatter in the fog, with a froxel sphere volume around it.
- Dust motes drifting in the beams, and a raymarch fog volume in the west alcove.
- Props: a wooden table, a brass vase, crates, and a grid of 24 spheres (roughness left to
  right, metallic bottom to top) next to an emissive sphere that blooms.
- Four environments: three HDR panoramas (sunny sky, Venice sunset, moonless night), baked over the first frames, one per frame, then switched instantly, and a procedural sky whose sun disc, colour and re-baked lighting follow the time of day.

## Controls

| Action | Input |
|---|---|
| Look | Hold right mouse button and move |
| Move | WASD, with Q / E down and up and Shift to go faster (while looking) |
| Camera presets | 1 room, 2 sphere grid, 3 raymarch alcove, 4 out of a window (auto exposure) |
| Control panel | F1 shows or hides it |

The panel has the time of day, the environment, the shadow filter (PCF, PCSS or Hard), PCSS's soft
quality, widest penumbra and penumbra tint, the sun's angular size and the lantern's radius,
volumetric fog on/off, the froxel grid size, temporal blending, the debug view, the raymarch switch
and resolution, the room and sphere volumes and their density, the lantern, the procedural sky's
turbidity and sun disc, the dust motes, and the GPU timers `Shadows`, `Renderer3D`, `Volumetrics`,
`VolumeRaymarch` and `Environment`.

**Auto exposure** is on: look from the room (`1`) out of a window (`4`) and the window comes back from
white over a third of a second, then going back the room brightens over about a second. The panel's
*Auto exposure* section has the switch, the compensation (`Tone.Exposure`), the two adaptation speeds,
the percentiles, the centre weight, a *Reset eye* button and the `AutoExposure` GPU timer. The adapted
EV is on the engine's F4 tab, *Post chain*.

## Flags

| Flag | Effect |
|---|---|
| `--check` | Steps through the feature switches, logs `[PASS]`/`[FAIL]` lines, `Dustlight cost: ...` and `DUSTLIGHT CHECK: N passed, M failed`, then closes. Its last stages read back the room and window views with auto exposure off and on |
| `--env=0\|1\|2\|3` | Starts on that environment |
| `--time=<hours>` | Starts at that time of day (0 to 24; the sun is up from 7 to 18) |
| `--view=1\|2\|3\|4` | Starts at that camera preset |
| `--no-auto-exposure` | Starts with auto exposure off (the manual exposure of earlier versions) |
| `--no-raymarch` | Starts with the raymarch volume off |
| `--dither=<strength>` | Starts with output dither on at that strength (0 to 2; `--dither` alone is 1) |
| `--freeze` | Fixed step, holds the picture after a short settle and hides the panel, for captures; logs `Dustlight cost: ...` every 600 held frames |
| `--shadow-filter=pcf\|pcss\|hard` | Starts with that shadow filter (default `pcf`) |
| `--soft-quality=low\|medium\|high` | PCSS taps (default `medium`) |
| `--sun-angle=<deg>` | The sun's angular size, 0 to 10 (default 1.5); PCSS softens faster with a larger sun, 8 shows it plainly |
| `--shadow-layer=on\|off` | PCSS second depth layer for blocker search (default `on`) |

The engine's own flags apply too (`--graphics=vulkan|dx11|dx12`, `--window=WxH`, ...).

## Assets

Poly Haven (CC0): the HDRIs in `assets/hdri/` and the glTF models in `assets/models/`. Credits and licences
are in `assets/LICENSES.md` and the repository's `THIRD-PARTY-NOTICES.md`.
