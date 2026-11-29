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
| `Threshold` | 1.0 | Nothing blooms until its brightest channel passes this. At 1.0, only light that would have clipped glows, so a scene that stays inside 0..1 looks exactly as without bloom. |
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

The F4 Renderer tab's *Post chain* section shows the scenes that ran it, how many were anti-aliased,
the target size and memory.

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
in a `Scene` gives the same image as the stack called directly.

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

## For custom shaders

The curves live in an engine include, so a shader of your own can use them:

```glsl
#include <DingoEngine/ToneMapping.glsl>
// ToneMap(color, op, knee, white): op is a ToneMapOperator value (TONEMAP_NONE ... TONEMAP_NEUTRAL)
```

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
  for a floating-point render target.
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
- The curves other than `Soft` shift every value, so a game re-tuned for them has to stay with them.
