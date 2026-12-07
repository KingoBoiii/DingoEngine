# Post-processing

*(v0.9)*

The 3D pass can run through a **post chain**: the scene is drawn into an HDR target, where light is
free to go past 1.0, and a **tone curve** then decides how that light reaches the screen. Without it,
a pixel clips at 1.0 per channel, so overlapping bright lights burn out to white (GitHub #76).

The chain is off unless you ask for it, and off it changes nothing: the 3D pass draws straight into its
target, pixel for pixel as before v0.9.

## Turning it on

**In the ECS**, give the primary perspective camera a `PostProcessComponent`:

```cpp
Entity camera = scene->CreateEntity("Camera");
camera.AddComponent<Transform3DComponent>();
camera.AddComponent<CameraComponent>().Type = CameraComponent::ProjectionType::Perspective;

PostProcessComponent& post = camera.AddComponent<PostProcessComponent>();
post.Settings.Enabled = true;                         // the Soft curve by default
post.Settings.Tone.Exposure = 0.5f;                   // half a stop brighter
```

`SceneRenderer` runs the chain around the scene's 3D pass. The 2D overlay drawn after it (sprites,
text, the HUD) goes straight into the target, never tone mapped.

**Without the ECS**, wrap your `Renderer3D` scene in the engine's `PostProcessStack`:

```cpp
PostProcessStack& post = Renderer::GetPostProcessStack();
post.Begin(settings, camera.GetProjectionMatrix()); // draws now go to the HDR scene target
renderer3D.BeginScene(camera);
renderer3D.Clear(clearColor);
// ... lights and meshes ...
renderer3D.EndScene();
post.End();                          // tone-maps into the render target that was current at Begin
```

`Begin` sizes the scene target to the render target current at the time (the window, or a framebuffer
set with `Renderer::SetRenderTarget`), so the chain works for a scene rendered into a texture too.
Inside a `Renderer::SetViewport` rectangle (one view of a split screen) it takes the rectangle's size
and `End` tone-maps into that rectangle alone, leaving the viewport set; the `SceneRenderer` also
takes a viewport's aspect for its projections. The
projection is what ambient occlusion rebuilds positions from; `Begin(settings)` without one runs
every pass but AO (which then warns once).

## The tone curves

| `ToneMapOperator` | Below 1.0 | Above 1.0 | For |
|---|---|---|---|
| `None` | identity | clips, as without the chain | proving the chain changes nothing |
| `Soft` **(default)** | identity up to `Knee` (0.8) | rolls off smoothly to exactly 1.0 at `WhitePoint` (4.0); on the brightest channel, so hue holds | every existing game: its pixels under the knee keep their values, and what used to clip now rolls off |
| `ACES` | a filmic toe and contrast | a filmic shoulder | a game re-tuned for it: every value shifts |
| `Neutral` | Khronos PBR Neutral: subtracts a small offset, so the darks shift | compresses near 1 | a game re-tuned for it |

`Exposure` is in stops and multiplies the scene by `2^Exposure` before the curve.

The engine stays *display-referred*: textures, light colours and the lit shader mean what they always
did, and the curve only decides what happens to light that goes past 1. So a game can switch the
chain on without re-tuning, and then raise its lights or emissive strengths past what used to clip.

## HDR displays

With [HDR output](application-and-layers.md#hdr-output) on (`Window::SetHdrOutput`, off by default),
the frame goes to the display as HDR10 or scRGB and the curves get room above 1.0. The frame's 1.0 is
*paper white*: the scene's white and every UI pixel, by default at Windows' SDR content brightness, so
the UI matches the desktop. The curves may then reach the *peak*, by default the display's reported
peak. Let `E` be the peak in the chain's encoded units (about 2.0 for 1000 nits over 203).

| `ToneMapOperator` | In HDR |
|---|---|
| `None` | clips at 1.0 (paper white), exactly as in SDR |
| `Soft` | identical up to `Knee`; the shoulder rolls off to `E` instead of 1.0, reaching it at `max(WhitePoint, E)` |
| `ACES` | identical up to output 0.8; above, a shoulder that continues the curve's slope and rolls off to `E` |
| `Neutral` | identical below 0.76; compresses towards `E` instead of 1.0 |

So a game needs no re-tuning: everything under the knee is the value it had in SDR, and only light
that used to roll off or clip now reaches above paper white.

- **Only the curves make highlights.** A frame where no chain tone-mapped into the screen with a curve
  other than `None` clips at paper white, so a game without the chain looks like its SDR self, apart
  from blending over light above 1.0 (see Limits). The
  choice is per frame: once one curve draws into the screen, every other draw into it that frame
  (a second scene, 2D, UI) may go above 1.0 too.
- **Colour grading** runs as in SDR. The LUT shifts the SDR value, and the same shift is added to the
  stretched shoulder, so a LUT keeps its look under the knee and highlights keep their headroom.
- **Dithering.** The 8-bit dither step is 0 into the float composite; HDR10's output pass adds its own
  static ±1 step of noise at 10 bits. scRGB isn't dithered.
- **FXAA and MSAA** work in HDR: FXAA's intermediate is RGBA16F while the output is HDR, so values
  above paper white survive it, and MSAA resolves as before.
- The GPU timer `HDR output` is the last pass, which converts the composite for the display.

## Dither

`PostProcessSettings::Dither` adds a little noise to the finished image so smooth gradients (a sky, fog,
a soft light falloff) don't show 8-bit bands. It is off by default.

```cpp
post.Settings.Dither.Enabled = true;
post.Settings.Dither.Strength = 1.0f; // 0..2, in 8-bit steps
```

| `DitherSettings` | Default | Meaning |
|---|---|---|
| `Enabled` | false | |
| `Strength` | 1.0 | The noise amplitude in steps of the output format: 1 is one 8-bit step (1/255) either way, 2 is two. 0 turns it off. |

The noise is a triangular-distribution pattern per pixel and channel, added last in the tone map, and
faded out towards pure black and pure white so 0 and 1 stay exact. The step comes from the format the
chain really writes to: an 8-bit target gets 1/255; a floating-point target gets none (nothing to hide), and
neither does an sRGB swap chain. With FXAA on, the tone map writes FXAA's 8-bit intermediate instead, so
it dithers whatever the render target's format. `PostProcessStack::GetStatistics().DitheredScenes` counts the scenes
that were dithered, and the F4 *Post chain* row shows it. A scene file stores it as
`"Dither":{"Enabled":true,"Strength":1}` under the post-process `Settings`.

## Bloom

Light past a threshold glows: the dual-filter bloom of Jimenez's *Next Generation Post Processing in
Call of Duty: Advanced Warfare* (2014). The bright parts of the scene are filtered into six levels,
each half the size of the one before (from half resolution, R11G11B10F), then added back up level by
level with a 3 x 3 tent, and the result is added to the scene before the tone curve.

```cpp
post.Settings.Bloom.Enabled = true;
post.Settings.Bloom.Intensity = 0.6f;
```

| `BloomSettings` | Default | Meaning |
|---|---|---|
| `Enabled` | false | |
| `Intensity` | 0.5 | How much of the glow is added. |
| `Threshold` | 1.0 | Nothing blooms until its brightest channel passes this. At 1.0, only light that would have clipped glows, so a scene that stays inside 0..1 looks exactly as without bloom. With [auto exposure](#auto-exposure) on, compared after the adapted exposure. |
| `Knee` | 0.1 | The glow grows in smoothly over this much more brightness, so a light brightening past the threshold doesn't switch its glow on. |
| `Radius` | 1.0 | The spread of each upsample, in texels of the smaller level. |

The first downsample uses Karis' average, which weighs each group of four pixels less the brighter it
is, so a single very bright pixel (a firefly from a specular highlight) can't flood the screen.

What is it for: lit materials with `EmissiveStrength` above 1 (a lamp, a brazier, a glowing orb) and
lights bright enough to burn a surface past 1.

## Ambient occlusion

Creases, corners and the ground under things darken a little, from the scene's depth alone:
Scalable Ambient Obscurance (McGuire, Mara and Luebke 2012). For each pixel, 12 taps on a spiral
around it, as far as `Radius`, ask how much of the space above the surface is closed off; a two-pass
blur that ignores taps of a different depth smooths the result without blurring across an edge.

```cpp
post.Settings.AmbientOcclusion.Enabled = true;
post.Settings.AmbientOcclusion.Radius = 0.5f; // metres around a point that count
```

| `AmbientOcclusionSettings` | Default | Meaning |
|---|---|---|
| `Enabled` | false | |
| `Radius` | 0.5 | How far around a point occluders count, in world units. Only what lies within it darkens the point, so a box floating a metre before a wall leaves no halo on the wall. |
| `Intensity` | 1.0 | How dark a closed corner gets. |
| `Power` | 1.5 | The result is raised to this power: higher keeps open surfaces lighter and corners darker. |
| `Bias` | 0.02 | Occluders closer than this to the surface's plane, in world units, don't count, so a flat floor stays exactly as it was. |
| `HalfResolution` | true | Works at half width and height: a quarter of the cost, slightly softer at edges. |

A forward renderer doesn't keep ambient light apart from direct light, so the result multiplies the
whole HDR colour after the opaque 3D pass, sunlit faces included; corners in full sun darken a little
too. `PostProcessStack::ApplyAmbientOcclusion` applies it early, once per `Begin`, so what is drawn
after it (particles, a translucent pass) isn't darkened; `End` applies it if nothing has.

Under [fog](lighting.md#fog) the result fades by the same fog factor the lit shader gave the surface,
so a wholly fogged mesh keeps no AO and meets the background without dark creases. `Renderer3D` hands
its fog over (`PostProcessStack::SetAmbientOcclusionFog`) when it draws a fogged scene into the scene
target; `Begin` clears it. A partly fogged pixel ends up as `mix(c, fog, f) × mix(ao, 1, f)`, close to
fogging the occluded colour. Under [volumetric fog](volumetrics.md) it fades the same way by the
volume's transmittance T at the pixel: `(c T + L) × mix(1, ao, T)`.

## Auto exposure

*(v1.5)*

The chain measures the scene every frame and adjusts the exposure toward it over time, the way an eye
adapts: walk from a dark hall to a sunlit window and the window comes back from white, a little slower
toward the dark than toward the light. All of it stays on the GPU: nothing waits on a readback. It is
off by default.

```cpp
post.Settings.AutoExposure.Enabled = true;
post.Settings.Tone.Exposure = 0.5f; // now a compensation on top: half a stop brighter than measured
```

**What it measures.** After ambient occlusion and before bloom, a compute pass reads the scene target
(the MSAA resolve when MSAA is on) at one tap per 2 x 2 pixels and sorts each tap's luma into a 256-bin
histogram of its log2. A second pass drops the darkest `LowPercentile` and the brightest
`1 - HighPercentile` of the taps (so a sun disc or a black pit doesn't drag the result), averages the
rest, and steps the exposure toward the one that brings that average to `Key`. The tone map, bloom's
threshold and the MSAA weighted resolve then read the adapted exposure from the GPU.

**Units.** The scene target holds sRGB-encoded values, the same values the lit shaders always wrote, so
the luma, `Key` and every EV here are encoded: 0 EV of luma is display white, and one encoded stop is
about 2.4 linear stops.

| `AutoExposureSettings` | Default | Meaning |
|---|---|---|
| `Enabled` | false | Needs the chain (`PostProcessSettings::Enabled`). Off, the frame is exactly as without it. |
| `MinLuminanceEV` | -8 | The darkest luma the histogram resolves, in encoded stops (0 = display white). Darker pixels count as black and are left out. |
| `MaxLuminanceEV` | 5 | The brightest; brighter pixels count in the top bin. At least 1 stop above `MinLuminanceEV`. 13 stops over 255 bins is about 0.05 stop a bin. |
| `LowPercentile` | 0.10 | The fraction of the taps, darkest first, left out of the average: 0..1. |
| `HighPercentile` | 0.90 | Where the brightest taps start being left out: 0..1. Less than 0.01 above `LowPercentile` (or below it), a 0.01-wide window around their midpoint is used. |
| `CentreWeight` | 0 | 0 weighs every pixel the same; up to 1 weighs the centre of the view more (a Gaussian falloff). |
| `Key` | 0.46 | The average encoded luma the exposed scene is steered to: 0.46 is mid grey (0.18 linear). 0.0001..64. |
| `MinExposure` | -1.5 | The lowest automatic exposure, in stops: how far a bright scene is darkened. -20..20. |
| `MaxExposure` | 3 | The highest: how far a dark scene is brightened. `MinExposure`..20. |
| `AdaptToBrightSpeed` | 3 | Per second, how fast the exposure falls toward a brighter scene: each frame closes `1 - e^(-dt x speed)` of the gap, so 3 is most of the way in a third of a second. 0.01..1000. |
| `AdaptToDarkSpeed` | 1 | The same, toward a darker scene (the exposure rising). 0.01..1000. |

Every value is clamped when read, and a NaN falls back to its default.

**Compensation.** With auto exposure on, `Tone.Exposure` is added on top of the measured exposure: the
final multiplier is `2^Tone.Exposure x 2^adapted`. It applies at once, with no adaptation lag, and
switching auto exposure on keeps an existing slider value meaning "this much brighter than mid grey".

**Bloom.** With auto exposure on, bloom's `Threshold` is compared with the scene *after* the adapted
exposure, so what looks bright on screen glows: in a dark hall raised by +3 EV a lamp blooms that would
not at 0 EV. The glow is still added before the exposure multiply, as before. A manual `Tone.Exposure`
never moves the threshold, so with auto exposure off bloom is exactly as it was.

**Per view.** Each view keeps its own adapted exposure: in the ECS a camera (by its UUID) and the
render target it draws into; through `PostProcessStack::Begin` the render target, plus the order of
`Begin`s into it within a frame. Two cameras, a split screen or a minimap therefore adapt
independently, and a resize or a swapped draw order doesn't make them jump.

| Case | What happens |
|---|---|
| The first frame of a view | Snaps: the first image is already exposed, with no fade-in from 0 EV. |
| A resize, an MSAA change, auto exposure switched off and on | The view keeps its exposure and carries on adapting. |
| A frame not rendered (minimized, paused) | Nothing is measured or stepped. The next step uses at most 0.1 s of the gap, so the eye continues rather than jumps; a loading hitch costs one 0.1 s step at most. |
| A view not drawn for 300 frames | Its state is freed; when it returns it snaps. |
| A camera cut or a teleport | Reset it (below), or it adapts from where it was. A new camera entity snaps on its own. |
| A frame that is all black, or not finite | Holds the current exposure. |
| `PostProcessSettings::Enabled` false (FXAA or MSAA alone) | Ignored: there is no HDR scene to measure. |

**Reset.** At a cut, set `PostProcessComponent::ResetAutoExposure` on the camera: the `SceneRenderer`
snaps that camera to the next rendered frame's measurement and clears the flag (it isn't saved in scene
files). Without the ECS, call `PostProcessStack::ResetAutoExposure()` right before that view's `Begin`;
only that one `Begin` takes it.

**Time** is the wall clock between a view's steps, not the game's: slow motion or a paused simulation
that keeps rendering doesn't slow the eye.

A scene file stores the settings as `"AutoExposure":{...}` under the post-process `Settings`.

## Colour grading

*(v1.5)*

`PostProcessSettings::Grade` sets the look of the image: warmer or cooler, more or less contrast and
saturation, lifted shadows. It runs in the tone map pass, so it costs no extra pass, and it is off by
default. Off, or on with every control at its neutral value, the frame is byte-identical to one without it.

```cpp
post.Settings.Grade.Enabled = true;
post.Settings.Grade.Temperature = 0.3f;   // a little warmer
post.Settings.Grade.Contrast = 1.15f;
post.Settings.Grade.Saturation = 0.9f;
post.Settings.Grade.Lift = glm::vec3(0.02f, 0.0f, 0.03f); // cool, faded shadows
```

| `ColourGradeSettings` | Default | Range | Meaning |
|---|---|---|---|
| `Enabled` | false | | |
| `Temperature` | 0 | -1..1 | Positive warms (more red, less blue), negative cools. A grey keeps its brightness (Rec.709 luma). |
| `Tint` | 0 | -1..1 | Positive towards magenta, negative towards green. Keeps a grey's brightness too. |
| `Contrast` | 1 | 0.5..2 | Spreads values away from mid-grey (0.46, which is 0.18 linear encoded), which stays put. |
| `Saturation` | 1 | 0..2 | 0 is greyscale (Rec.709 luma), 2 doubles the distance from grey. |
| `Lift` | (0, 0, 0) | -0.5..0.5 a channel | Raises (or lowers) the shadows; white doesn't move. |
| `Gamma` | (1, 1, 1) | 0.2..5 a channel | Bends the midtones: above 1 brightens them (`value^(1/Gamma)`); black and white don't move. Light past 1 is raised too, so below 1 it pushes highlights up. |
| `Gain` | (1, 1, 1) | 0..4 a channel | Multiplies the whole channel, before the curve: 2 is one stop brighter, rolled off by `Soft`, not clipped. |

Values out of range are clamped when the frame is drawn (the stored value is untouched), and a NaN or
infinite one counts as neutral. Extreme settings on very bright light are capped at 65000, like the
rest of the chain.

**Order.** The tone map pass does: the scene plus bloom, times the exposure (manual and auto), then the
grade (white balance, lift/gamma/gain, contrast, saturation, in that order), then the tone curve, then
the LUT (below), then dither. So the grade works on the display-referred values the curve is about to compress: lift, gain and
gamma act on 0..1 the way a colourist expects, and a value the grade pushes past 1 rolls off with the rest.

**Blending two looks** (a cave and the open air, a flashback): there's no built-in blend; lerp the fields
yourself, `glm::mix` on each, and keep `Enabled` on for both ends so the neutral end stays neutral.

### An artist LUT

A 3D look-up table made in a grading tool (Resolve, Photoshop, Affinity) applies a whole look at
once. Load it with `Texture::CreateColourLutFromFile` ([Textures](textures.md#colour-luts)) and set it
on the grade:

```cpp
Texture* look = Texture::CreateColourLutFromFile("luts/dusk.cube");
post.Settings.Grade.Enabled = true;
post.Settings.Grade.Lut = look;           // you own it: delete it after the last frame that uses it
post.Settings.Grade.LutStrength = 0.8f;   // 0 is no LUT, 1 the full look
```

Or load the `.cube` through the `AssetManager`, which owns it (never delete it), hot-reloads it in
place and lets a scene file keep it as an `asset:` reference:

```cpp
AssetManager& assets = Application::Get().GetAssetManager();
post.Settings.Grade.Lut = assets.GetColourLut(assets.Load("luts/dusk.cube"));
```

`Unload`, `Remove` and closing the package it came from free the LUT: clear `Grade.Lut` first. Only
the `Lut` field takes a LUT asset; a scene file that names one in a sprite's texture reads it as null
with a warning.

| `ColourGradeSettings` | Default | Range | Meaning |
|---|---|---|---|
| `Lut` | nullptr | | A cubic `RGBA16F` `Texture3D`, 2 to 64 texels a side (what the loader makes). Anything else is ignored, with one warning. Only mip 0 is read. |
| `LutStrength` | 1 | 0..1 | How much of the LUT's colour replaces the tone-mapped one. |

The LUT runs **after the tone curve**, on the display-referred 0..1 colour, which is what a LUT
exported from a grading tool expects; the parametric controls above still run before the curve. Each
colour is looked up at texel centres with trilinear filtering, so an identity LUT changes nothing
(within 1/255). Make one by grading a screenshot taken with the chain on and no LUT, then exporting a
`.cube`. Swapping `Lut` between frames, or between cameras in one frame, is cheap: every LUT is
`RGBA16F`, so the pass only rebinds, and only when the texture's id changes.

`PostProcessStack::GetStatistics().ColourGradedScenes` counts the scenes that ran a non-neutral grade
or a LUT, and `LutSize` and `LutBytes` give the LUT the last scene sampled (0 for none, or when that
scene didn't run the chain). The F4 *Post
chain* section shows both. A scene file stores the grade as `"Grade":{...}` under the post-process
`Settings`; the LUT is saved as a `res:` name registered with `SceneResources`, or as `asset:<path>` when
the `AssetManager` loaded it; any other is saved as none, with a warning. Only the `Lut` field takes a 3D
texture: a 3D one named in any other texture field loads as null, with a warning.

## What it costs and what differs

- **Memory**: one RGBA16F colour target and a D32 depth per output size in use, 12 bytes a pixel (25 MB
  at 1920 x 1080). Targets idle for 300 frames are freed; a resized window resizes its target in place.
- **GPU**: two fullscreen passes (`Post` in the F8 Profiler tab): the tone map, and the scene's depth
  written into the caller's depth when it has one, so a 3D draw after `End` (a gizmo, a custom pass)
  depth-tests against this frame's scene, as without the chain. Plus the HDR target's bandwidth, and
  with bloom 11 small passes (`Bloom`, inside `Post`) over levels of a quarter of the screen's pixels
  and less, and another 4 bytes a pixel of memory for the levels. Ambient occlusion is five passes
  (`AO`, inside `Post`): 12 taps a pixel, two 9-tap blurs, at a quarter of the pixels at half
  resolution, with two R8 targets; a copy of the scene depth to R32F (4 bytes a pixel, shared with
  soft particles); and the multiply, which upsamples from the four nearest AO texels weighed by depth
  so contact darkness doesn't bleed across a silhouette.
- **Auto exposure** is two compute passes inside `Post`, timed as `AutoExposure` in the F8 Profiler
  tab: a histogram over a quarter of the scene's pixels (each group of 256 threads sums into shared
  memory first, so a uniform scene doesn't contend on one bin), and one group of 256 threads that reads
  and clears the bins and steps the exposure. Measured on an RX 7900 XTX at 1600 x 900 (Vulkan, Debug,
  Dustlight looking out of a window): 0.010 ms, and the `Post` timer within noise of the same frame
  with auto exposure off. About 1 KB of GPU memory a view.
- **Colour grading** adds no pass: it runs inside the tone map, timed as `ToneMap` (inside `Post`) in
  the F8 Profiler tab. Measured on an RX 7900 XTX at 1600 x 900 (Vulkan, Release, Dustlight's frozen
  room view): `ToneMap` 0.021 ms with the grade off, 0.024 ms with a parametric grade (warm), 0.023 ms
  with only a 17-point LUT and 0.027 ms with both; the whole frame stayed at 1.38-1.39 ms, and `Post`
  with the grade off within run-to-run noise (about 0.02 ms) of v1.4's. A LUT costs its texels at 8
  bytes each (39 KB at 17, 2 MB at 64). `ToneMap` is one more of the 32 GPU timers a frame
  (`Renderer::BeginGpuTimer`): two HDR views with every effect on, plus the overlays, use about 30.
- **Blending in 16-bit float** rounds differently from 8-bit, so the chain with `None` comes within
  1/255 of the frame without it, not exactly to it.
- **16-bit float tops out at 65504**: a brighter pixel is stored as +Inf. The tone map and bloom's
  prefilter clamp their input to 65000 and read a NaN as black, so one such pixel draws white and
  glows instead of turning the bloom levels into NaN.

- **Anti-aliasing**: FXAA is one more fullscreen pass over the whole target (`AA` in the F8 Profiler
  tab, inside `Post`), 5 texture taps on a pixel away from an edge (the early exit) and
  more on an edge pixel, which walks the edge in both directions, up to 3 search steps at `Low`, 5 at `Medium`
  and 12 at `High`. With the chain on it adds an RGBA8 image of the tone map's output, 4 bytes a pixel.
  With the chain off the scene target is the render target's colour format plus a D32 depth, 8 bytes a
  pixel for RGBA8, and the depth is restored into the caller's like the chain's.
- **MSAA** multiplies the scene target by its sample count and, in the chain, adds a single-sample
  image the resolve writes (`Resolved`). A pass for it shows as `MSAA` inside `Post` in the F8 Profiler
  tab (the weighted resolve, one fullscreen draw, in the chain) or `AA` (the hardware resolve, without
  the chain). At 1920 x 1080 (2 073 600 pixels), with bloom and ambient occlusion off:

  | Setup | Bytes a pixel | Memory |
  |---|---|---|
  | Chain, no anti-aliasing | 12 (RGBA16F + D32) | 24.9 MB |
  | Chain + FXAA | 16 (adds the RGBA8 `Ldr`) | 33.2 MB |
  | Chain + MSAA 2x | 32 (2 x 12, + 8 for `Resolved`) | 66.4 MB |
  | Chain + MSAA 4x | 56 (4 x 12, + 8) | 116.1 MB |
  | Chain + MSAA 8x | 104 (8 x 12, + 8) | 215.7 MB |
  | No chain, RGBA8 target, FXAA | 8 (RGBA8 + D32) | 16.6 MB |
  | No chain, MSAA 2x / 4x / 8x, resolved straight into the caller | 16 / 32 / 64 | 33.2 / 66.4 / 132.7 MB |
  | The same through the intermediate (swap chain, a viewport, another format or size) | 20 / 36 / 68 | 41.5 / 74.6 / 141.0 MB |

  Under MSAA a copy of the scene depth (R32F, 4 bytes a pixel, 8.3 MB here) is added whenever
  ambient occlusion runs or the caller has a depth to restore, since a multisampled depth can't be
  sampled by those passes directly. Bloom and ambient occlusion add what they did before. The F4
  Renderer tab's *Post chain* section shows the total and the sample count in use.

The F4 Renderer tab's *Post chain* section shows the scenes that ran it, how many were anti-aliased
and how many dithered or colour graded, the target size and memory, and an *AutoExposure* row: the scenes that measured
their exposure, the views that hold one, and the adapted EV of a view drawn most recently with its target and
the measured average. The EV is read back from the GPU every 4th frame, only while the tab is open; that
read waits for the GPU, so with the tab open every 4th frame loses its CPU/GPU overlap.

## Checking it

The test app's **Post Test** (`--test=post`) draws a scene of overbright lights through the chain, with
the operator, exposure, knee and white point in its panel, and strips of each curve applied to a 0..8
gradient. Flags: `--tonemap=none|soft|aces|neutral`, `--exposure=<EV>`, `--post-off`. On start it checks
by readback that every curve rises, `Soft` is the identity to 1/255 up to its knee and reaches 1 at
its white point, `None` clips at 1, `Soft` keeps an overbright gradient's hue, the chain with `None`
is within 1/255 of no chain, and a disabled `Begin` draws exactly what no chain does; then that bloom
adds nothing to a gradient inside 0..1 and makes a small square at 8 glow past its edge, evenly on
both sides. `--post=bloom` (or `--bloom`) starts with bloom on. Then ambient occlusion, in a room:
the open floor is unchanged, the crease where floor meets wall darkens, and the wall beside a box
floating before it isn't darkened right up to the box's silhouette (no halo), and a wholly fogged room
reads the same with AO as without; `--post=ao` shows the
room with AO on. The Lighting Test takes `--post`, `--bloom` and `--ao` too: its materials mode's lamp
has an emissive strength of 1.5.

The **Antialiasing Test** (`--test=antialias`) draws a tilted box and a sphere, the left half of the
view without anti-aliasing and the right half with it (panel: FXAA, quality, HDR chain, spin). Flags:
`--aa=off`, `--aa-quality=low|medium|high`. On start it checks by readback that the stats count the
scene, a flat pixel is exactly the unfiltered one at each quality (and within 1/255 through the HDR
chain), pixels on an edge are filtered, alpha is kept, mode `None` equals no pass, the pass stays inside
a `Renderer::SetViewport` rectangle, the caller's depth is restored, and a camera's `PostProcessComponent`
in a `Scene` gives the same image as the stack called directly. The same checks run again with
`AntiAliasingMode::MSAA` at 2x, 4x and 8x, with and without the chain (flat pixels unchanged, edges
smoothed, the viewport, depth restore and 2D overlay as for FXAA), and then: the count the stats report
is the one the device supports nearest the request; ambient occlusion still darkens a crease under
MSAA; a 1-pixel line 50 times brighter than white leaves no dark halo and keeps many pixels between
black and white (the weighted resolve), also at +3 EV and -2 EV so the weight follows the tone map's
exposure; HDR with MSAA inside a viewport touches that viewport alone; and Renderer2D draws a quad
white instead of sampling a multisampled texture. `--aa=msaa2|msaa4|msaa8` starts the live panel on that count.

The **Auto Exposure Test** (`--test=autoexposure`) draws flat fields of known luma through the chain
and checks by readback: off is byte-identical to no setting; a uniform scene settles at `Key` and stops
at the clamps; `Tone.Exposure` doubles the output per stop; percentile rejection keeps a bright band
out; the centre weight; the first frame snaps; the two speeds at 0.5 s match their closed form; a reset
snaps in one frame; two views (two render targets, and two `SceneRenderer` cameras in one target with
their order swapped) stay apart; a resize and a gap don't jump; idle views are freed; the MSAA resolve
has no halo under an adapted exposure; and bloom's threshold follows the adapted exposure but not a
manual one. **Dustlight** (`examples/Dustlight`) has an *Auto exposure* section in its panel and camera
preset `4` looking out of a window; its `--check` reads both views back and asserts a mean luma of
0.2..0.7, under 5 % pure white or black, and closer to `Key` than with auto exposure off.

The **ColourGrading Test** (`--test=ColourGrading`) puts strips of flat patches (greys, black, white and
an orange) through the chain and checks by readback: off with fields set, and on with every field
neutral, are byte-identical to no grade; saturation 0 greys the orange; contrast keeps the 0.46 pivot;
temperature and tint shift a grey the right way; gain 2 under `Soft` equals `Soft` on the patches doubled
(graded before the curve); lift raises black and keeps white; gamma 2 takes 0.46 to its square root;
FXAA and a viewport change nothing inside a patch; and the stats count only graded scenes. The window
shows a ramp and the patches under a preset, `--grade=off|neutral|warm|cool|desat|contrast|lgg|faded`,
with sliders for every control.

**Dustlight** has a *Grade* section in its panel with looks and a `.cube` LUT, and takes
`--grade=off|neutral|warm|cool|faded|ember` and `--grade-lut`. Its `--check` reads the room view back
under each look: neutral moves nothing, warm and cool shift red against blue the right way, faded
lowers the chroma, and the Ember LUT loads as a 17-point cube and changes the frame.

## With the sky and volumetrics

*(v1.3)*

- **The skybox** ([Environment and skybox](environment.md)) writes its radiance × `Intensity` into the
  HDR target in the same encoded form as lit and PBR draws, so a sun of 20 reaches the chain as about
  3.7. Exposure and bloom act on those encoded values: −2 EV is not a quarter of the sky's radiance.
- **Volumetric fog** ([Volumetric fog](volumetrics.md)) is applied in the mesh, particle and sky shaders,
  so the chain tone maps and blooms the hazed colour; nothing in the chain changes.
- **Raymarch volumes need the chain.** The march reads the chain's copy of the scene depth and is
  composited into the HDR target after the opaque meshes, the sky and ambient occlusion (so AO doesn't
  darken the haze), before translucent meshes and particles. Without the chain they fall back to the
  froxel path with one warning. The pass shows as `VolumeRaymarch` in the F8 Profiler tab.

## Anti-aliasing

`PostProcessSettings::AntiAliasing` smooths the jagged edges of the 3D pass with **FXAA**, a screen-space
pass over the finished 8-bit image. It is off by default (`AntiAliasingMode::None`, and then the frame
is exactly as without it) and works with the HDR chain on or off:

```cpp
post.Settings.AntiAliasing.Mode = AntiAliasingMode::FXAA;
post.Settings.AntiAliasing.Fxaa = FxaaQuality::Medium; // Low, Medium (default) or High
```

- **With the chain on** (`Enabled` true) the tone map writes an 8-bit image first and FXAA filters it
  into the render target, so it sees the colours the player sees, after the tone curve.
- **With the chain off** (`Enabled` false, the usual choice for a game that wants only edge smoothing)
  the 3D pass draws into a scene target in the render target's own colour format and FXAA filters that
  into the render target. There is no tone map, no bloom, no ambient occlusion, no soft particles and
  no raymarch volumes: those need the HDR target (see Limits). In the ECS the `SceneRenderer` runs the
  stack for a `PostProcessComponent` with FXAA even while `Enabled` is false.
- **Quality** picks FXAA 3.11's preset 10, 12 or 29: the longer the edge search and the lower the
  contrast threshold, the more edges it catches and the more taps a pixel costs.
- A pixel away from any edge is copied through unchanged, bit for bit; only edge pixels are filtered,
  and the alpha of the pixel stays.

The filter is the engine's own implementation of Timothy Lottes' FXAA 3.11 (NVIDIA), written from the
published description.

### MSAA

`AntiAliasingMode::MSAA` renders the 3D pass into a multisampled target instead of filtering the
finished image, so it smooths geometry edges from real coverage samples and leaves textures and
shader detail alone. It costs memory and bandwidth in proportion to the sample count (see
*What it costs*):

```cpp
post.Settings.AntiAliasing.Mode = AntiAliasingMode::MSAA;
post.Settings.AntiAliasing.MsaaSamples = 4; // 2, 4 or 8
```

- **With the chain on** the multisampled HDR target is resolved before bloom and the tone map see it,
  with a **weighted** resolve: each sample counts for `1 / (1 + luminance * exposure)` (Brian
  Karis' weighting, with the tone map's `Tone.Exposure` so the weight follows what the tone map will
  see), so one very bright sample doesn't swamp its neighbours. A NaN sample is read as black and an
  infinite one as 65504, so one bad sample doesn't poison the pixel. A plain average of the HDR samples looks
  fine until the tone map clips it: a thin line 50 times brighter than white that covers one sample of
  four averages to 12 times white, which saturates, so the edge keeps the staircase it was meant to
  lose. At 4x with the `None` curve and an exposure of 0, the weighted resolve leaves that pixel at
  about a third of white (0.33), and one covering two samples at about 0.96, so edges stay graded; the
  numbers shift with the coverage, the sample count and the exposure. Bloom, the tone map and ambient occlusion then run as usual.
- **With the chain off** the 3D pass draws into a multisampled scene target in the render target's own
  colour format and the hardware resolve writes the average of the samples. When the caller is a
  single-sample render target of the same format and size and no `Renderer::SetViewport` is active, the
  resolve goes straight into it and the result is exact. Otherwise (the swap chain, which can't be a
  resolve destination, a viewport's sub-rectangle, a different format or size) it resolves into a
  single-sample image of the scene and copies that over, so the result is the same and costs one more
  fullscreen draw and 4 bytes a pixel.
- **The count actually used** is `PostProcessStack::GetStatistics().MsaaSamples`. `MsaaSamples` is
  clamped to 2..8 and rounded to the nearest count the device supports for the scene's colour format
  and D32, with one warning when that differs from the request. A device with none draws the frame
  without MSAA: the chain runs unchanged, and without the chain the stack leaves the frame alone.
  The same goes for a render target whose colour format the hardware can't resolve (an integer
  format would take one sample instead of averaging), which warns once. A multisampled target that
  can't be created is remembered per size, so the frame falls back once rather than retrying and
  logging every frame.
- **Depth.** Ambient occlusion and the depth restore read a single-sample R32F copy of the multisampled
  depth (its first sample), refreshed before the restore, so a 3D draw after `End` still depth-tests
  against this frame's scene.
- **`GetSceneTarget()`** returns the multisampled target while a scene is drawing under MSAA. Its
  attachments can't be sampled or read back; draw into it, and resolve through the stack.
  `Renderer2D`, DingoUI, the ImGui image path and a custom `RenderPass` or `ComputePass` refuse a
  multisampled texture with an error, logged once per call site or pass, and bind the white texture
  (the font atlas in ImGui) in its place, so the draw stays valid and shows white.

`examples/Dustlight` has an Anti-aliasing combo in its control panel (F1): Off, FXAA Low, Medium and
High, and MSAA 2x, 4x and 8x, with the sample count actually used shown under it. The choice isn't saved.

## For custom shaders

The curves live in an engine include, so a shader of your own can use them:

```glsl
#include <DingoEngine/ToneMapping.glsl>
// ToneMap(color, op, knee, white): op is a ToneMapOperator value (TONEMAP_NONE ... TONEMAP_NEUTRAL)
```

`<DingoEngine/HdrOutput.glsl>` has the HDR side: `ToneMapHdr(color, op, knee, white, encodedPeak)`,
the extended sRGB pair `SrgbToLinearExt`/`LinearToSrgbExt`, `Rec709ToRec2020`, and `PqEncode`/`PqDecode`
(on nits / 10000). Include `<DingoEngine/ToneMapping.glsl>` before it.

`<DingoEngine/ColourGrading.glsl>` holds `DE_ApplyGrade`, the grade the tone map runs. It takes the
engine's packed form of `ColourGradeSettings` (per-channel white-balance gains, 1/`Gamma`, a flag mask),
which is internal, so a custom shader should treat it as a reference rather than an API.

## Limits

- The chain is off unless asked for, and the `SceneRenderer` runs it for the primary perspective
  camera's `PostProcessComponent` only. The 2D overlay drawn after it is never tone mapped.
- Ambient occlusion needs the projection (`Begin(settings, projection)`); without it that one pass
  is skipped, with a warning. It multiplies the whole HDR colour, so sunlit corners darken a little
  too.
- A 16-bit float scene target tops out at 65504, and with the `None` curve the chain is within
  1/255 of no chain, not exact.
- The scene target costs 12 bytes a pixel per output size in use (more with bloom and AO).
- With the chain on, FXAA reads an RGBA8 image of the tone map, so its output is clamped to 0..1 even
  for a floating-point render target. The exception is HDR output, where it reads RGBA16F.
- Under HDR output the screen is a float composite that keeps values above 1.0 (and below 0) between
  draws, where an 8-bit back buffer clamps each one. A panel or sprite blended over an emissive
  3.0, a tint above 1 or stacked additive particles comes out brighter than in SDR, even in a frame
  that clips at paper white.
- FXAA works on the finished 8-bit image: it smooths geometry edges and high-contrast detail (a hard
  texture edge, specular shimmer) alike, blurs fine text drawn into the 3D pass slightly, and cannot
  restore detail that was never sampled (a thin wire thinner than a pixel stays broken up). It does not
  touch the 2D overlay drawn after it.
- FXAA without the chain draws no ambient occlusion, bloom, soft particles or raymarch volumes
  (volumes fall back to the froxel path with the usual warning), since those read the HDR target.
  A render target without a colour attachment (depth only) is skipped, with a warning.
- The no-chain scene target is the render target's colour format, so an RGBA8 target matches the frame
  without it exactly away from edges. A Vulkan swap chain with an sRGB format is treated as RGBA8_UNORM
  here, so there dark tones can differ by several 8-bit steps.
- MSAA smooths geometry edges only. Shader aliasing, alpha-tested edges and a texture's own detail are
  untouched (use FXAA for those, or both: the modes are exclusive per stack, so pick one per scene).
  Edge pixels come from the device's sample positions: the standard 2x, 4x and 8x patterns are the
  same on the three backends and the GPUs tested, but a device with a programmable or different
  pattern can differ by a few 8-bit steps on an edge pixel.
- MSAA without the chain draws no ambient occlusion, bloom, soft particles or raymarch volumes, for the
  reason FXAA doesn't. The scene target is the render target's colour format, so the sRGB swap-chain
  note above applies, and a resolve into the swap chain goes through the intermediate.
- The multisampled targets use the count and memory in the table above per output size in use, kept
  until idle for 300 frames like the others, except that an idle target of the same size at another
  sample count is freed when a new count is first used (switching 2x, 4x and 8x doesn't leave all
  three behind). A scene drawn in several viewports at once holds a target for each.
- The curves other than `Soft` shift every value, so a game re-tuned for them has to stay with them.
- Auto exposure is one exposure per view: no local adaptation and no metering mode beyond the centre
  weight. It runs only inside the chain, and is measured after ambient occlusion and before bloom, so
  bloom's own glow doesn't feed back.
- Its histogram resolves about 0.05 encoded stop; a scene brighter or darker than `MinLuminanceEV`..
  `MaxLuminanceEV` pins to an end bin (widen the range if you need to).
- The MSAA weighted resolve reads the previous frame's exposure (it runs before this frame's is
  measured); the first frame of a view uses 0 EV there.
- Colour grading is artistic, not physical: it acts on the display-referred values after exposure,
  not on scene light, and runs only inside the chain (`Enabled` true; FXAA or MSAA alone don't grade).
  One grade per camera, in a fixed order; auto exposure meters the scene before the grade, so a
  brighter grade doesn't make the eye adapt down.
- The LUT is SDR and display-referred: no HDR-range or log-domain LUTs, and values above 1 after the
  curve are looked up as 1. `.cube` files must be 3D with a 0..1 domain and 2..64 a side; strip images
  are 8-bit, N*N by N, read without sRGB decode. Two LUTs don't blend: fade one with `LutStrength`.
- A `Lut` must stay alive until `End` of every frame whose `Begin` had it set. After you delete it the
  pass never reads it, but its GPU memory is released only when that camera's target next tone maps or
  is freed.
- `PostProcessStack::Begin` callers that draw several cameras into one render target in a varying order
  share exposures between them; the `SceneRenderer` keys each camera by its UUID and is immune. Two such
  callers whose order alternates also cost a little CPU each frame (their targets re-bind).
- A view not drawn for 300 frames loses its exposure and snaps when it returns, and a frame longer than
  0.1 s adapts at a slower real-time rate.
- Exposure is applied in the tone map: a custom pass that reads the scene target before it sees the
  unexposed scene, and 2D drawn after `End` is untouched, as with the tone map.
- Dither runs only inside the chain: with `Enabled` false, or with only FXAA or MSAA on, it is ignored.
  It is skipped on floating-point targets and on an sRGB swap chain, unless FXAA is on (the tone map
  then writes FXAA's 8-bit intermediate).
- Dither adds up to 1 step (2 at `Strength` 2) of error by design, so "within 1/255 of no chain"
  holds only with dither off.
- The pattern is static: it has no temporal variation, so it doesn't shimmer, and it doesn't average out
  over frames.
- HDR: one paper white for the scene and the UI; content stays Rec.709 (Rec.2020 is only HDR10's
  container); the HDR metadata is static (MaxCLL = the peak in use). FXAA in HDR finds edges on an
  unclamped luma, tuned for SDR ranges, so an edge between two highlights can be smoothed differently.
  A readback of `Renderer::GetSwapChainFramebuffer()` in HDR returns the composite's encoded RGBA16F
  values, not the display's image.
- Dither runs in the tone map, before FXAA, so FXAA keeps the noise on flat pixels. 2D drawn after `End`
  isn't dithered, and bands already baked into an 8-bit texture can't be fixed.
