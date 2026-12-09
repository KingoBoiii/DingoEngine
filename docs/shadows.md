# Shadows

*(v0.9)*

`Renderer3D` draws **cascaded shadow maps** for the sun and **shadow maps for point and spot
lights**: the first directional light with `CastShadows`, and up to 8 casting point and spot lights,
darken what stands behind something from them, skinned meshes included. Shadows are opt-in per
light, so a scene whose lights cast nothing renders exactly as before v0.9.

## Turning them on

**In the ECS**, mark the sun:

```cpp
DirectionalLightComponent& sun = scene->CreateEntity("Sun").AddComponent<DirectionalLightComponent>();
sun.Direction = { -0.5f, -1.0f, -0.3f };
sun.CastShadows = true;
sun.ShadowStrength = 0.85f; // 0 = no shadow, 1 = none of this light gets through
```

Every `MeshRendererComponent` and `SkinnedMeshRendererComponent` casts by default.

**Without the ECS**, set the same fields on the `DirectionalLight` you submit:

```cpp
DirectionalLight sun;
sun.Direction = { -0.5f, -1.0f, -0.3f };
sun.CastShadows = true;
renderer.SubmitLight(sun);
```

Only the first casting directional light of a scene gets shadows; another one lights unshadowed and
warns once.

## Point and spot lights

Point and spot lights take the same two fields, on `PointLight`, `SpotLight`,
`PointLightComponent` and `SpotLightComponent`:

```cpp
PointLightComponent& lamp = entity.AddComponent<PointLightComponent>(glm::vec3(1.0f, 0.8f, 0.5f), 1.5f, 8.0f);
lamp.CastShadows = true;
```

- **A budget of shadow slots.** `Renderer3DCapabilities::MaxShadowedLocalLights` (8 by default, at
  most 16) casting lights get a shadow each scene. Of the point and spot lights drawn this scene
  (the light budget's choice), the casting ones take the slots in the budget's order, so the
  lights that matter most to the camera keep theirs. A casting light past the slots still lights,
  unshadowed: the renderer warns once and counts it in `Statistics::UnshadowedLights`. A casting
  light whose range reaches no caster takes no slot.
- **Tiles.** A spot light renders one view of its cone into the atlas; a point light renders six,
  the faces of a cube around it (each a little wider than 90 degrees, so filtering at a seam reads
  the right face). A spot light wider than 75 degrees from its axis casts like a point light. The two
  highest-ranked lights get `LocalShadowResolution` tiles (1024), the next four half that and the
  rest a quarter; a point light's faces get half of what a spot light of its rank would. A light
  keeps its size until its rank moves two places, so lights trading ranks don't flicker between
  sizes. When the atlas is full a light falls back to smaller tiles, then lights unshadowed.
- **The budget fade** ([Lighting](lighting.md#the-light-budget)) hands shadow slots over the same
  way it hands lights over: with `LightBudgetFade` above 0, a shadowed light ranked near the first
  casting light without a slot loses its shadow's strength gradually instead of at once.
- **Cost.** Every casting batch is drawn once for every tile: the cascades plus one or six per
  shadowed light. Eight point lights are 48 views of the scene, so keep casting point lights few
  and their ranges short. Spot lights are six times cheaper.

## Who casts

| `ShadowCasting` | Drawn | Casts |
|---|---|---|
| `On` (default) | yes | yes |
| `Off` | yes | no |
| `ShadowsOnly` | no | yes |

`ShadowsOnly` is for geometry the camera must not see but the light must still be stopped by: a
wall cut away so the player can see into a room. (`Visible = false` drops a mesh from both.) Set it on
the component's `Shadows` field, or pass it to `Renderer3D::SubmitMesh` / `SubmitSkinnedMesh` as their
last argument.

Every material casts through the renderer's own depth-only pass: a custom vertex shader's
displacement isn't in its shadow, and a translucent mesh casts a full shadow.

### Caster groups

A light can leave some casters out of its own shadow. Every mesh has a bit mask, `ShadowGroups`
(1 by default; on `MeshRendererComponent`/`SkinnedMeshRendererComponent`, or `SubmitMesh`/
`SubmitSkinnedMesh`'s last argument), and every light has `ShadowCasterGroups` (all bits by default).
A light's shadow takes a mesh only when the two share a bit. The usual case is a light someone
carries: give the player group 2 and the lantern `ShadowCasterGroups = ~2u`, and the lantern lights
the room without the player's body throwing a shadow over everything, while the braziers and the
sun still cast the player.

```cpp
playerRenderer.ShadowGroups = 2;
lanternLight.ShadowCasterGroups = ~2u;
```

Batches split by mask, and each mask the shadow pass draws gets its own small material, so keep the
masks few. A rejected mesh is still drawn into every tile, then clipped away, so it costs vertices
but no pixels. The masks don't enter the shadow bookkeeping: a casting light whose mask leaves out
every mesh still takes a shadow slot and its tiles, and an excluded mesh still widens the cascades'
depth range.

## Is this point in shadow?

A gameplay question, such as "can the brazier see the player", should get the answer the player
sees on screen. A physics ray tests colliders, not drawn meshes, and knows nothing of bias,
filtering, cascades or a light that lost its shadow slot this frame. **Shadow probes** ask the
renderer itself: the GPU runs the lit shader's own shadow lookup at the point and the answer is read
back.

```cpp
// Every frame you care about, with a key per point you track for the same light:
const float seen = scene->GetLightVisibility(brazier, playerChest);          // 1 lit .. 0 in its shadow
const float lit = scene->GetShadowedLightAttenuation(brazier, playerChest);  // falloff x cone x visibility
```

- **Late, never stalling.** Each call asks for the next frame and returns the latest answer for
  that light and key: one to three frames old, and 1 before the first arrives. The answers are read
  back only once a GPU event says the frame that drew them is done, so asking never makes the CPU
  wait for the GPU. The question goes out
  with the scene's next `SubmitLights` that takes them (the `SceneRenderer`'s 3D pass), and is
  answered from that pass's cascades and culling, so a scene that isn't rendered doesn't answer. A
  secondary view drawn first in a frame (a minimap) passes `shadowProbes` false to
  `SceneRenderer::Render(scene, target, false)` or `Scene::SubmitLights(renderer, false)`, leaving
  the questions to the main view.
- **What is drawn.** A light drawn without a shadow (no `CastShadows`, past the shadow slots, or out
  of the light budget) answers 1 at once; `ShadowStrength` scales the answer the way it scales the
  shadow, and the PCF edge reads in between.
- **The sun's shadow follows the camera.** Its cascades cover what the view sees, so a point behind
  the camera, off screen or past `MaxDistance` answers 1 for a directional light, the same as the
  lit shader would draw it there. A spot or point light's shadow covers its whole range wherever
  the camera looks, so AI asking about an off-screen point should ask about a local light, or
  treat the sun's answer there as unknown.
- **A point in the air.** The point has no surface normal to push it off a surface, so a point on
  the floor can read the floor's own depth; ask about a character's chest, not its feet.
- **A point inside a caster.** A probe inside a mesh that casts for that light reads the mesh's own
  shadow. Leave the mesh out of the light's caster groups, or pass a `clearance`: the last argument
  of `GetLightVisibility`, `GetShadowedLightAttenuation` and `AddShadowProbe`, the distance the probe
  moves toward the light (at most up to it) before it is tested. A character's half-width clears its
  own body.
- **Budget.** 256 probes a scene (warns once past them). Answers not asked for in 600 frames are
  forgotten.

Without the ECS, ask `Renderer3D` directly, between submitting the light and `EndScene`:

```cpp
renderer.SubmitLight(lamp);
renderer.AddShadowProbe(renderer.GetLastSubmittedLight(), point, key); // any 64-bit key you choose
// ... a few frames later:
if (std::optional<float> lit = renderer.GetShadowProbeResult(key)) { /* 0..1 */ }
```

The probes draw into a 256 x 1 R8 target after the shadow atlas. It is read back only once a GPU
event set behind the copy has signalled, so the CPU never waits for it. `Statistics::ShadowProbes`
counts the probes the GPU answered.

*Candlewick* (`examples/Candlewick/src/Detection.cpp`) is the worked example:
- A warden's cone weighs each of three points on the player by `GetShadowedLightAttenuation` of the
  warden's eye.
- A lit brazier counts only where its own shadow doesn't cover the player's chest.
- The lantern's glow is noticed only while `GetLightVisibility(lantern, warden's eye)` says the
  light reaches the warden.
- The player casts no shadow, since every probe point is inside the player's body.
- `--hide-check` logs every verdict once.

## Tuning

`Renderer3DParams::Shadows` (`Renderer3DShadowSettings`), or `Renderer3D::SetShadowSettings` at
runtime:

| Setting | Default | Meaning |
|---|---|---|
| `AtlasSize` | 4096 | One D32 depth atlas holds every cascade: 64 MB at 4096. A power of two, 2048 to 8192. Made the first time a scene casts. |
| `CascadeCount` | 4 | 1 to 4 for a perspective camera; an orthographic camera gets one cascade fitted to its view. |
| `CascadeResolution` | 1024 | Each cascade's tile, at most `AtlasSize / 2`. |
| `MaxDistance` | 60 | How far along the view shadows reach, in world units; the last cascade fades out before it. |
| `SplitLambda` | 0.75 | How the view splits between cascades: 0 evenly, 1 logarithmically (most detail near the camera). |
| `CascadeBlend` | 0.1 | The part of each cascade, at its far end, that fades into the next, so the change of resolution leaves no seam. |
| `DepthBias`, `SlopeBias` | 4, 2 | Push the stored depth away from the light, in depth steps and times the triangle's slope. |
| `NormalBias` | 1.5 | Moves the point a lit surface looks up along its normal, in the cascade's (or the light tile's) texels. |
| `LocalShadowResolution` | 1024 | The tile of the two highest-ranked shadowed spot lights; see [Point and spot lights](#point-and-spot-lights). A power of two from 128 to `AtlasSize / 2`. |
| `CascadeUpdateInterval` | 1 | 1 to 4. 1 redraws every cascade whose key changed, as before; N redraws the first cascade every scene and each other one every Nth, in turn, see [Cascade update interval](#cascade-update-interval). |
| `Filter` | `PCF` | `PCF`, `PCSS` or `Hard`; see [Shadow filters](#shadow-filters). |
| `SoftQuality` | `Medium` | `Low`, `Medium` or `High`: the PCSS blocker search and filter taps (8 / 16, 16 / 24, 16 / 32). |
| `MaxPenumbraRadius` | 0.5 | PCSS only. The widest penumbra radius, in world units, clamped to 0.01 to 4. Local lights are also capped at a sixteenth of their tile. |
| `DebugCascades` | false | Tints the scene red, green, blue and yellow by cascade (also a checkbox in F4). |
| `DebugPenumbra` | false | Under `PCSS`, tints the scene by the sun's penumbra radius (also a checkbox in F4). |
| `SecondDepthLayer` | true | Under `PCSS` with a sun `SourceAngle` above 0, keeps a second depth layer for the cascades so a caster hidden under a higher one keeps its own penumbra; see [Shadow filters](#shadow-filters). Two D32 textures the size of the cascades' square, `2 * CascadeResolution` (32 MB at the defaults; `CascadeResolution` for one cascade), made the first time it is used. Also a checkbox in F4. |

**Acne** (a lit surface striped with its own shadow) means too little bias: raise `NormalBias` first,
then `SlopeBias`. **Peter-panning** (a shadow detached from the foot of its caster) means too much.

### Cascade update interval

A moving camera moves the cascades past the first one only a little each frame, but its tile is
still redrawn each time. With `CascadeUpdateInterval` above 1 the cascades past the first one wait
between turns: cascade `c` is redrawn when `(Renderer::GetFrameIndex() + c) % N == 0` and on the
other frames keeps the tile it drew and the view it drew it with, while the cascade's split distance
still follows the camera. Their casters and
the sun can therefore lag by up to N - 1 frames, so moving objects can leave a shadow behind them
in the far cascades. To let the camera move inside a kept tile, those cascades are fitted 15% wider
(a little less resolution), and a kept tile is dropped and redrawn early when the camera has left
it, the sun has turned, the cascade's split or resolution has changed, or a caster has moved nearer
the sun than the tile reaches. The first cascade is always current and the cascade ends are the
same at any interval. The default of 1 changes nothing: no tile is kept and no cascade is fitted
wider. A directional light can override the setting for itself with
`DirectionalLight::ShadowCascadeUpdateInterval` (`DirectionalLightComponent`'s field, 0 takes the
renderer's setting). F4's Renderer tab has a "Cascade update interval" slider.

### Shadow filters

`Renderer3DShadowSettings::Filter` picks how a shadow's edge is read:

- `PCF` (default): a fixed edge, 4 comparison taps. Cheap, and the same picture as before the setting
  existed.
- `PCSS`: a penumbra that widens with the distance from the caster, so a shadow is sharp at the
  caster's foot and soft far from it. 8 to 16 depth fetches to find the blockers plus 16 to 32
  comparisons per shadowed pixel, against PCF's 4 (`SoftQuality` picks the counts). Applies to the
  sun's cascades and to point and spot lights. In the Dustlight example (1600 x 900, RX 7900 XTX,
  Release) it adds about 0.05 ms to the lit pass at `Low`, 0.08 to 0.09 at `Medium` and 0.09 to 0.10
  at `High`, 0.12 at `High` with an 8 degree sun; most of it is the filter in wide shadows.
- `Hard`: one depth fetch and a 0 or 1 per light, with no filtering at all. The cheapest, and it
  aliases at tile resolution. Applies to every light.

`DirectionalLight::SourceAngle` (degrees, default 1.5, clamped to 0 to 20; `DirectionalLightComponent`
has the field, the day and night clock `SunSourceAngle` and `MoonSourceAngle`) is the light's size: the
penumbra radius is `tan(angle / 2)` times the distance from the receiver to its blocker, capped at
`MaxPenumbraRadius` and never narrower than 1.5 texels. The real sun spans about 0.53 degrees, which
looks like PCF at game scales, so 1.5 is an artistic default; at 1.5 a 2 m box gets about 2.6 cm of
penumbra radius, and 3 to 8 degrees shows it clearly. A light with `SourceAngle` 0 keeps PCF.

`PointLight::SourceRadius` and `SpotLight::SourceRadius` (world units, default 0.1, clamped to 0 up to
`Range`; the components have the field, and scene files save it as `SourceRadius`) are a local
light's size. The filter radius at the receiver is `SourceRadius * (d - b) / b`, where `d` and `b`
are the planar distances from the light to the receiver and to its blockers. It is capped at
`MaxPenumbraRadius` and at a sixteenth of the tile's size in texels, so a small tile (local tiles go
down to 64 px) caps the softness sooner. A light with `SourceRadius` 0 keeps PCF. The depth bias is the
same receiver-plane bias as the sun's.

Under `PCSS` a point or spot light with a radius draws its tiles with a wider guard band,
`size / 16 + 2` texels plus room for the normal offset (`ceil(NormalBias * 1.75)`) instead of 2, so
the kernel at a cube face's edge or the cone's rim reads rendered depth: no seam between faces. It
costs a little resolution per tile (37 texels on each side of a 512 px tile at the default
`NormalBias`), and only while `PCSS` is on and the light has a radius.

**Second depth layer.** The atlas holds only the nearest caster in each texel. Under a roof, a
low caster such as a rail hides under it, so a single layer would measure the rail's shadow from the
roof: the roof's wide penumbra then reaches lit floor past the rail, and light leaks into the rail's
umbra with a hard edge. With `SecondDepthLayer` (the default) the sun's cascades keep a second layer:
per texel, the lowest caster above the receiver. Where the search finds one, its own narrower
penumbra is filtered too and multiplied into the first. A hidden caster more than half as far from
the receiver as the top one (a wall's top under its roof) adds no penumbra of its own and is left
out. A pixel with no hidden caster reads exactly as with the layer off. In Dustlight (view 3 at
10:00, `High`, 8 degree sun, against a ray-traced reference) pixels lit where the reference is
dark fall from 3415 to 1197 above 2 % visibility and from 305 to 4 above 10 %. It costs two more
depth passes over the cascades' casters whenever a cascade redraws (0.20 ms of `Shadows` in
Dustlight with every cascade redrawn every frame, 0.09 ms of the frame; nothing in a still scene)
and about 0.01 ms in the lit pass. `Statistics::ShadowLayerViewsDrawn` counts the cascades drawn
into it.

Changing the filter redraws no cascade, except that switching to `PCSS` with the second layer on
redraws the cascades once. A point or spot light with a radius redraws its tiles once,
since the guard band changes. Between two cascades `PCSS` and `Hard` pick one cascade
per pixel by dither instead of mixing two. [Shadow probes](#is-this-point-in-shadow) and
[volumetric fog](#volumetric-fog) keep PCF under every filter. `DebugPenumbra` (F4's "Tint by
penumbra") paints each pixel by its penumbra radius to tune `MaxPenumbraRadius` and `SourceAngle`; it
shows the sun only, not point or spot lights.

## How it works

- **Stable cascades.** Each cascade is fitted to the bounding sphere of its slice of the view, so
  turning the camera changes nothing, and snapped to whole texels, so moving it doesn't make edges
  shimmer. Its depth range reaches back toward the light to the bounds of every caster in the scene,
  so a caster outside the view still casts into it.
- **One atlas, one draw per batch.** Every cascade and every light's view is a tile of one depth
  texture, and every batch is drawn into all of them at once: the shadow pass draws it instanced, one
  instance per tile its bounds reach (a batch's bounds hold all its meshes, so a batch spread over the
  scene still reaches most tiles), with clip distances at each tile's edges. A mesh the lit pass instances
  (v1.0) is drawn the same way, its copies times the tiles they reach together in one draw. Skinned meshes are skinned again for it, so a skinned instance
  draws from the same skin arena once more, pushing its base again.
  The clip distances need Vulkan's `shaderClipDistance`; on a GPU without it
  (`GraphicsContext::SupportsClipDistance()` false) no shadows are drawn and Renderer3D warns once.
- **Kept tiles.** Each tile is keyed on everything that decides its pixels: its view, the casters that
  reach it (mesh, material, transform, pose and caster groups) and the shadow settings. A tile whose
  key matches what the atlas already holds is neither cleared nor drawn, so a still scene redraws
  nothing and a moving light or caster redraws only the tiles it touches; the dirty tiles are cleared
  with one quad each. Changing `SetShadowSettings` (other than `NormalBias`, `DebugCascades` and `CascadeUpdateInterval`) or a
  shadow shader reload redraws everything. `Statistics::ShadowViewsDrawn` and `ShadowTilesCached`
  count the tiles redrawn and kept, and F4's Renderer tab has a "Keep unchanged tiles" checkbox to
  compare. Anything else that writes to the atlas (`GetShadowAtlas`) must call
  `Renderer3D::InvalidateShadowCache` afterwards.
- **Filtering.** Under `PCF` the lit shader reads each cascade through a comparison sampler: 4 taps, one texel
  either side, of the hardware's bilinear 2 x 2 comparison: four blocks that tile 4 x 4 texels, kept inside the tile.
  `PCSS` first searches a Vogel disk for blockers with plain depth reads, then filters a Vogel disk
  (rotated per pixel by static noise) as wide as the penumbra, with a receiver-plane depth bias so a wide
  kernel does not self-shadow; see [Shadow filters](#shadow-filters).
- **Second depth layer.** Under `PCSS` the dirty cascades are drawn twice more, into two targets that
  share the atlas's texels over the cascades' square. The first keeps the farthest surface facing the
  light (judged by vertex normals, so a mirrored transform's flipped winding doesn't matter), which is
  where the light lands; it also draws the lit, opaque meshes the camera sees that cast no shadow, so
  a ground left out of the casters still counts, and their records join the cascades' keys (not the
  local lights'). The second keeps the farthest light-facing surface between the atlas's and
  that one: the lowest caster. A cascade's key holds whether its layer was drawn, so a kept tile's
  layer is never stale.
- **Cost.** The shadow pass draws every casting batch's vertices once per redrawn tile it reaches. Since v1.0 a
  caster only enters it when its bounds reach a cascade or a casting light's view (and the light's
  caster groups), and the bounds of every caster still set each cascade's depth range, culled or
  not; `Statistics::CulledCasters` counts what was left out (a scene whose tiles are all kept draws
  none of them). Its GPU time shows as `Shadows` in the F8 Profiler tab. F4's Renderer tab shows the
  cascades, where each ends, the casters and the atlas itself.

## Custom shaders

The lit shader takes its shadows from an engine include, and a custom shader can too:

```glsl
// Before the include, move the three resources to bindings your shader leaves free if 5, 6 and 7 aren't.
#define DE_SHADOW_DATA_BINDING 9
#define DE_SHADOW_ATLAS_BINDING 10
#define DE_SHADOW_SAMPLER_BINDING 11
#include <DingoEngine/Shadows.glsl>

// ...
float shadow = DirectionalShadow(worldPosition, normal); // 1 lit, 0 in shadow
float lamp = LocalLightShadow(i, worldPosition, normal);  // point or spot light i, in CameraData's order
```

`Renderer3D` binds `ShadowData`, `u_ShadowAtlas` and `u_ShadowSampler` by name to any material whose
shader declares them; a shader that doesn't is unaffected. Such a
shader can only be drawn through `Renderer3D`, which provides them.

The `PCSS` and `Hard` filters read `gl_FragCoord` and use `texelFetch` on the atlas, so the include adds
`GL_EXT_samplerless_texture_functions` to a fragment shader. A shader that is not a fragment shader, or that
must keep the `PCF` answer, defines `DE_SHADOW_PCF_ONLY` before the include. `ShadowCounts.z` holds bit
flags: 1 tints by cascade (`ShadowCascadeTint`), 2 by penumbra (`ShadowPenumbraTint`), 4 means the scene drew the
second depth layer.

The second depth layer reaches only a shader that asks for it: define `DE_SHADOW_LAYER_BINDING` (a free
texture binding) before the include and `PCSS` on the sun reads it, bound by name as `u_ShadowLayer`
(`Material::k_ShadowLayerName`). The lit shader uses 14, the PBR shader 23. Without the define the shader
reads the atlas alone, as before.

## Checking it

The test app's **Shadow Test** (`--test=shadow`) has seven scenes: `--shadow=sun` (a box, pillars to
40 m and a sphere), `--shadow=acne` (a plane the sun grazes at 80 degrees), `--shadow=skinned` (the
Fox walking), `--shadow=spot` (a spot light past a box), `--shadow=point` (a point light among four
pillars), `--shadow=budget` (twelve casting spot lights for eight slots) and `--shadow=probe` (the
sun scene with a row of shadow probes across the box's shadow edge, drawn as spheres from red to
green). `--shadow-cascades` tints
by cascade, `--shadow-pan` pans the camera slowly, `--shadow-filter=pcss|hard` picks the filter,
`--shadow-penumbra` tints by penumbra and `--shadow-angle=<degrees>` sets the sun's `SourceAngle`. On start it draws each scene with its lights
casting and without and checks by readback that the floor behind a box, and behind a pillar in a far
cascade, goes dark; that the floor in the sun is unchanged to the byte; that a `ShadowsOnly` box
through the ECS shadows the floor without being drawn; that the grazed plane doesn't shadow itself
while a block on it does cast;
that the Fox casts; that the spot light's box and each of the point light's pillars cast, on four
cube faces, while the open floor, across the faces' seams and below the light, is unchanged; that
eight of twelve casting lights get a shadow and the other four light unshadowed; that the same
still scene draws the same picture in two consecutive frames; and that the budget fade visibly dims
the last light inside the budget and lightens the shadow at the shadow slots' edge.
After the probe checks it runs twenty-one frames of the sun scene with a moving sphere and checks
that at an interval of 1 every cascade the sphere reaches is redrawn each frame, that at 4 the first
cascade and at most one other are, that the cascade ends are the same, that a scene that has stopped
moving redraws nothing and draws the same picture four frames apart, that its shadows still darken
the floor, and that moving the camera 40 m redraws every cascade.
Over the next frames it checks that probes read 0 behind the sun's box, the spot light's box, a
point light's pillar and (through `Scene::GetLightVisibility`) a `ShadowsOnly` box, 1 in the open
and at once for a light without a shadow, and in between at the sun's PCF edge.
The Animation Test's `--anim-shadow` lights its Foxes with a casting sun, and the Lighting Test's
`--budget-fade` fades its overbudget scene.

## Volumetric fog

[Volumetric fog](volumetrics.md) reads the sun's cascades too: each cell of its grid takes one
comparison tap of the cascade that covers it, with no normal bias and no blend between cascades, so
the medium in a caster's shadow gets no sun and the shafts show. Past the last cascade the shadow
fades over its tail (the `CascadeBlend` width) to `VolumetricFog::OutsideShadowLight`, so the map's
edge shows no step. A light that casts no shadow stays unshadowed. Point and spot lights that scatter
in a medium take one comparison tap of their shadow slot per sample, and
`Renderer3D::SetVolumetricDebugView` paints the sun's samples green (lit), red (shadowed), blue
(past the last cascade) or yellow (no shadow) to see what the grid and the Raymarch pass read.

## Limits

- Only the first casting directional light of a scene gets shadows. Casting point and spot lights
  get 8 slots by default (at most 16); a point light renders six views, so casting point lights
  are costly.
- Every material casts through the depth-only pass: a custom vertex shader's displacement isn't in
  its shadow, and a translucent mesh casts a full shadow.
- Shadows need Vulkan's `shaderClipDistance`; on a GPU without it none are drawn.
- The cascades cover `MaxDistance` (60 by default) along the view, and an orthographic camera gets
  one cascade.
- A shadow probe answers one to three frames late, 256 a scene. The sun's shadow follows the
  camera, so a point off screen answers 1.
- A light's caster groups don't spare its slot or its tiles, and an excluded mesh still widens the
  cascades' depth range.
- The [second depth layer](#shadow-filters) keeps two casters per texel, the top one and the lowest
  one, and only for the sun's cascades. A caster between them adds no penumbra of its own, nor does a
  hidden caster more than half as far from the receiver as the top one, so faint light can still reach
  past it (Dustlight's alcove keeps about 1200 pixels at 2 to 10 %). Point and spot lights see only the
  nearest caster in each texel. The layer judges facing by vertex normals, so a mesh with inverted
  normals is left out of it. It takes where the light lands to be the farthest surface facing the
  light, among the casters and the lit, opaque meshes the camera sees that cast no shadow
  (`ShadowCasting::Off`, such as Hearthvale's ground). A receiver with any such surface below it (an
  upper floor, a table top, or a casting porch on a ground that doesn't cast) gets no help from it; it
  is never brighter than with the layer off. Skinned meshes that cast no shadow, translucent and unlit
  meshes don't count as receivers. Since only meshes in view count, the help can appear a frame late
  at the screen's edge, and with `CascadeUpdateInterval` above 1 a cascade kept on its off-turn keeps
  the receivers it was drawn with. With `SecondDepthLayer` off, the sun sees only the nearest caster too.
- `PCSS` relies on `NormalBias` and `SlopeBias` near their defaults on surfaces that rise toward the
  light; lowered well below them, it shows acne on grazing receivers a little before `PCF` does.
- With `CascadeUpdateInterval` above 1 a moving caster's shadow in a far cascade lags by up to N - 1
  frames, and the cascades are a little coarser.
- A moving or turning camera moves the sun's cascades, so at the default interval of 1 their tiles
  are redrawn every frame the camera moves; kept tiles pay off for local lights and a still view.
  `CascadeUpdateInterval` above 1 spreads that cost: the cascades past the first one redraw on their
  turns, and in between the camera can move a little inside the tile each one kept.
