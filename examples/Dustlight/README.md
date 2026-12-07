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
- Baked global illumination: one irradiance volume over the hall (12 x 5 x 16 m, 1 m probe spacing) in `assets/gi/hall.dgi`, baked from eight sun directions along the day's path. The hall's walls, floor and ceiling are static meshes, so the sun's light bounces off the floor patches onto the shadowed floor and walls, and the volume's probes light the room's fog too.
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
turbidity and sun disc, the dust motes, the global illumination switch and intensity with the baked probe count and a staleness check (the engine's F4 panel has the "GI only" view and the probe spheres), and the GPU timers `Shadows`, `Renderer3D`, `Volumetrics`,
`VolumeRaymarch` and `Environment`.

**Auto exposure** is on: look from the room (`1`) out of a window (`4`) and the window comes back from
white over a third of a second, then going back the room brightens over about a second. The panel's
*Auto exposure* section has the switch, the compensation (`Tone.Exposure`), the two adaptation speeds,
the percentiles, the centre weight, a *Reset eye* button and the `AutoExposure` GPU timer. The adapted
EV is on the engine's F4 tab, *Post chain*.

**Colour grading**: the panel's *Grade* section has a *Look* combo (Off, Neutral, Warm, Cool, Faded and
Ember LUT; it reads *Custom* once a slider moves), the *Grade* switch, temperature, tint, contrast, saturation,
lift, gamma and gain, an *Ember LUT* checkbox with its strength, and the `ToneMap` GPU timer. The Ember
LUT is `assets/lut/ember.cube`, a 17-point look (teal shadows, warm highlights) written by
`scripts/generate-dustlight-lut.py`.

**HDR output**: the panel's *HDR output* section has the mode combo (Off, Auto, HDR10, ScRGB), the
paper-white (80 to 500 nits) and peak (400 to 4000 nits) sliders, whose left end is *display* (the
display's own values), the active mode with the nits in use, the display's HDR state, peak and SDR
white, and the `HDR output` GPU timer. The sun disc, the sky and the bloomed emissives are what goes
above paper white. Nothing is saved. Start with `--hdr=auto` to try it without the panel.

## Flags

| Flag | Effect |
|---|---|
| `--check` | Steps through the feature switches, logs `[PASS]`/`[FAIL]` lines, `Dustlight cost: ...` and `DUSTLIGHT CHECK: N passed, M failed`, then closes. The global illumination stages render offscreen with auto exposure off and read back a shadowed floor point: the sun's bounce is lit, the volume isn't stale, and the luma follows the sun without jumps. Then it reads back the room and window views with auto exposure off and on, and last asks for `Auto` HDR output and checks `Renderer::GetHdrOutputStatus()`: SDR on a display without HDR, HDR10 or scRGB with sane nits on one with it. Pair it with `--hdr=auto` |
| `--bake-gi` | Bakes the hall's irradiance volume on the CPU, writes `assets/gi/hall.dgi` (the working directory is the example's directory), logs the probe count and time, then closes. Run it after changing the room or the sun path |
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
| `--grade=off\|neutral\|warm\|cool\|faded\|ember` | Starts with that grade preset (default `off`) |
| `--grade-lut` | Adds the Ember LUT on top of the grade preset, and turns the grade on with `off` |

The engine's own flags apply too (`--graphics=vulkan|dx11|dx12`, `--window=WxH`, ...).

## Global illumination

The hall is lit by `GIVolumeComponent` and `GIBake` (see [Global illumination](../../docs/global-illumination.md)).
`--bake-gi` runs `GIBake` once the scene is built and saves the result; a normal run loads
`assets/gi/hall.dgi` through the AssetManager and sets it as the component's `Data`. If the file is
missing, a warning is logged and the example runs without GI. The `Bake.SunDirections` are
`SunCycle::Evaluate` at eight hours from 7 to 18 (the sun's whole path), so the sun's bounce follows
the time of day between the keys. A changed room, material colour or sun path makes the volume stale (the
panel's "Check staleness" button says so): bake again.

## Assets

Poly Haven (CC0): the HDRIs in `assets/hdri/` and the glTF models in `assets/models/`. Credits and licences
are in `assets/LICENSES.md` and the repository's `THIRD-PARTY-NOTICES.md`.
