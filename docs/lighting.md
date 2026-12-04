# Lighting & Shading

*(v0.7)*

`Renderer3D` lights every mesh it draws, per pixel, with up to four **directional** lights, an
**ambient** colour (summed from any number of components), and up to 32 **point** and **spot**
lights per scene. A material can
add a specular highlight and an emissive glow. The defaults reproduce the v0.6 look, and specular
stays off until a material asks for it.

> **Two ways to use it.** In the Scene/ECS, add light components to entities and the
> `SceneRenderer` submits them every frame ([Lights on entities](#lights-on-entities)). Outside the
> ECS, call `Renderer3D::SubmitLight` and `SetAmbientLight` yourself
> ([Lights without the ECS](#lights-without-the-ecs)). Both follow the same rules below.

## Light types

| Light | Direct API (`Graphics/Light.h`) | Component | Notes |
|---|---|---|---|
| Directional | `DirectionalLight` | `DirectionalLightComponent` | Parallel rays, no falloff. At most `Renderer3D::k_MaxDirectionalLights` (4) per scene. |
| Point | `PointLight` | `PointLightComponent` | Light from a position in every direction, reaching zero at `Range`. |
| Spot | `SpotLight` | `SpotLightComponent` | A point light limited to a cone. |
| Ambient | `Renderer3D::SetAmbientLight(color, intensity)` | `AmbientLightComponent` | Reaches every face equally. PBR materials in a scene with an [environment](environment.md#image-based-lighting) take their ambient from it instead. |

| Field | Default | Meaning |
|---|---|---|
| `Color` | white | Multiplied by `Intensity`. |
| `Intensity` | 1.0 (`AmbientLightComponent`: 0.1) | Brightness. For point and spot lights, the brightness at the light. |
| `Direction` | (-0.4, -1, -0.35) for directional | The way the light travels. |
| `SourceAngle` | 1.5 | Directional only, degrees, 0 to 20. The angle the light spans in the sky: how fast its shadow softens away from the caster under the `PCSS` [shadow filter](shadows.md#shadow-filters). 0 keeps PCF. `DayNightCycleComponent` has `SunSourceAngle` and `MoonSourceAngle`. |
| `SourceRadius` | 0.1 | Point and spot only, world units, 0 up to `Range`. The size of the light: how fast its shadow softens away from the caster under the `PCSS` [shadow filter](shadows.md#shadow-filters). 0 keeps PCF. |
| `Range` | 10 | Point and spot only, in world units. The light reaches exactly zero here. |
| `FalloffMode` | `Spherical` | Point only. `GroundPlane` measures the falloff by the horizontal distance `\|(x, z)\|` to the light, so a wall and the floor at its foot get the same pool; the light is still zero past `Range` in 3D. |
| `CoreRadius` | 0 | Point, `GroundPlane` only. Horizontal distance in world units that stays at full intensity before the soft tail to `Range`. |
| `InnerConeAngle`, `OuterConeAngle` | 20, 30 | Spot only, degrees from the cone's axis. |
| `Enabled` | true | Point and spot components only. |

- A scene's lights add up, and so do its ambient components (the direct API has one ambient,
  which `SetAmbientLight` replaces). Past 1.0 the frame clips (see [Limits](#limits)) unless the
  [post chain](post-processing.md) tone-maps it.
- **Components:** point and spot lights take their position from the entity's world transform (its
  `Transform3DComponent`, through any parents) and are ignored without one, with a one-time
  warning. A spot's `Direction` is in the entity's local space (default (0, 0, -1)) and is turned by
  its world rotation; scale has no effect.
- **Direct API:** `SpotLight::Direction` is a world direction and defaults to (0, -1, 0).

## Lights on entities

```cpp
void AddNightLighting(Scene& scene)
{
    Entity sky = scene.CreateEntity("Moon");
    DirectionalLightComponent& moon = sky.AddComponent<DirectionalLightComponent>();
    moon.Color = { 0.55f, 0.65f, 1.0f };
    moon.Intensity = 0.12f;
    sky.AddComponent<AmbientLightComponent>(AmbientLightComponent({ 1.0f, 1.0f, 1.0f }, 0.05f));

    Entity lantern = scene.CreateEntity("Lantern");
    lantern.AddComponent<Transform3DComponent>().Position = { 2.0f, 1.5f, 0.0f };
    lantern.AddComponent<PointLightComponent>(PointLightComponent({ 1.0f, 0.72f, 0.42f }, 1.5f, 8.0f));

    Entity spotlight = scene.CreateEntity("Spotlight");
    spotlight.AddComponent<Transform3DComponent>().Position = { 0.0f, 6.0f, 0.0f };
    SpotLightComponent& beam = spotlight.AddComponent<SpotLightComponent>();
    beam.Direction = { 0.0f, -1.0f, 0.0f };
    beam.Range = 12.0f;
    beam.InnerConeAngle = 12.0f;
    beam.OuterConeAngle = 20.0f;
}
```

A scene driven by `SceneManager` needs nothing more: the `SceneRenderer` calls
`Scene::SubmitLights` inside its 3D pass. A custom pass calls it like `RenderEntities3D`:

```cpp
renderer.BeginScene(camera);
renderer.Clear({ 0.02f, 0.02f, 0.04f, 1.0f });
scene.SubmitLights(renderer);
scene.RenderEntities3D(renderer);
renderer.EndScene();
```

Switch a lantern off with `Enabled = false` rather than zeroing `Intensity`, so the value is kept.

## Lights without the ECS

```cpp
void DrawLitScene(const PerspectiveCamera& camera)
{
    Renderer3D& renderer = Application::Get().GetRenderer3D();

    renderer.BeginScene(camera);
    renderer.Clear({ 0.02f, 0.02f, 0.04f, 1.0f });

    renderer.SetAmbientLight({ 0.5f, 0.6f, 0.9f }, 0.06f);
    renderer.SubmitLight(DirectionalLight{ { 0.3f, -1.0f, -0.5f }, { 0.6f, 0.7f, 1.0f }, 0.25f });
    renderer.SubmitLight(PointLight{ .Position = { 2.0f, 1.5f, 0.0f }, .Color = { 1.0f, 0.72f, 0.42f },
                                     .Intensity = 1.5f, .Range = 8.0f });
    renderer.SubmitLight(SpotLight{ .Position = { 0.0f, 6.0f, 0.0f }, .Direction = { 0.0f, -1.0f, 0.0f },
                                    .Range = 12.0f, .InnerConeAngle = 12.0f, .OuterConeAngle = 20.0f });

    renderer.DrawSphere(glm::mat4(1.0f), { 0.8f, 0.8f, 0.8f, 1.0f });
    renderer.EndScene();
}
```

`SetAmbientLight` replaces the scene's ambient, which is black if you never set it.

## Scene-scoped lighting and the default light

Lighting is rebuilt for every scene. Whatever you have submitted since the last `EndScene`, before
or after `BeginScene`, lights the next `EndScene`, which then clears it. So "set the light, then
`BeginScene`" works, and a second scene in the same frame starts with no lights. Until an
`EndScene` runs, at most 8192 point and spot lights can wait; further ones are ignored with a
warning. One renderer can run up to `Renderer3D::k_MaxScenesPerFrame` (32) scenes a frame: on Vulkan
its scene buffer has room for that many writes, and later scenes would draw with stale lighting.

**Direct API.** A scene that submits no light and no ambient is lit by the default light from
`Renderer3DParams`: `LightDirection` (-0.4, -1, -0.35) and `Ambient` 0.35. It is emitted as a white
ambient of `Ambient` plus one white directional light of intensity `1 - Ambient`, which is the
pre-v0.7 image. Set it at startup through `ApplicationParams::Renderer3D` (the run-time setter
`SetDirectionalLight(direction, ambient)` is deprecated and goes in 2.0). Any `SubmitLight` or
`SetAmbientLight` call in a scene switches it off, so a scene with only point lights gets no sun.
For no light at all, call `SetAmbientLight({ 0, 0, 0 }, 0)`.

**Components.** `LightSystem` (behind `Scene::SubmitLights`) submits every light component each
frame, and always calls `SetAmbientLight` with the summed ambient, black if there is none.

- A registry with **no light component at all** gets a default `DirectionalLightComponent`, so a
  3D scene never renders black by accident.
- Any light component turns that default off, even a disabled one, except a point or spot light
  with no `Transform3DComponent`, which can't be placed. A scene whose lights are all switched off
  therefore goes dark.
  It does not fall back to the renderer's default light, which the `SceneRenderer` never touches.

**Legacy `Ambient`** (deprecated in v1.0, removed in 2.0). `DirectionalLightComponent::Ambient` is
the engine's original single knob: it adds white ambient and scales the light by `(1 - Ambient)`,
the old `ambient + (1 - ambient) * N.L`. Its default was 0.35 until v1.0 and is 0 now, so a default
`DirectionalLightComponent` is the light at its full `Intensity` with no ambient. To keep the old
look, set `Intensity` to `Intensity * (1 - a)` and add an `AmbientLightComponent` of white at `a`
(0.35 for the old default): that gives the same numbers. Only the directional components the
renderer accepts (the first four valid ones) add their `Ambient`, and a non-finite one is skipped.
The default light a scene without light components gets keeps the old 0.35 look.

## Fog

Distance fog blends each lit pixel toward a colour by how far it is from the camera (radial
distance, in world units), so far geometry fades into the background:

```cpp
Fog fog;
fog.Mode = FogMode::Linear;     // or Exponential, ExponentialSquared; None clears it
fog.Color = { 0.1f, 0.12f, 0.15f };
fog.Start = 10.0f;              // Linear: no fog before Start, full fog from End
fog.End = 40.0f;
fog.Density = 0.05f;            // Exponential: 1 - e^(-Density d); ExponentialSquared: 1 - e^(-(Density d)^2)
fog.MaxOpacity = 1.0f;          // the most fog a pixel gets, 0..1
renderer.SetFog(fog);           // before EndScene, like a light
```

In the ECS, add a `FogComponent` to any entity. It holds a `Fog Settings`, passed on as it is, plus
`Enabled` and `UseClearColor`, on by default, which takes the colour from `Scene::SetClearColor` in
place of `Settings.Color` so the fog meets the cleared background. `Scene::SubmitLights` passes one
of them to `SetFog`:

1. an enabled `FogComponent` on the camera entity passed in. The `SceneRenderer` passes
   its perspective camera, and a custom pass passes its own with `SubmitLights(renderer, camera)`.
   A second camera, such as a security monitor or a cutscene camera, can then see more or less fog
   than the player's view;
2. otherwise the first enabled one, in entity order, on an entity without a `CameraComponent`: the
   scene-wide fog, so another camera's fog never fogs this view;
3. otherwise, only in a pass that names no camera, the first enabled one on a camera's entity, so a
   scene whose only fog sits on its one camera stays fogged in a custom pass calling
   `SubmitLights(renderer)`. A view whose camera is named never takes another camera's fog: with
   no fog of its own and none scene-wide, it has none.

More than one candidate at step 2 (or, with none there, at step 3) warns once.

- **Scene-scoped**, like lights: `EndScene` clears it, so set it every frame you want it.
  `ClearFog()` drops it before then.
- **Not a light.** A scene with fog and no light keeps the default light, and a `FogComponent`
  doesn't count for the [default-light rule](#scene-scoped-lighting-and-the-default-light).
- **Rejected** with a warning (once) and `false` from `SetFog`: a non-finite value, a negative
  `Density`, or `Linear` with `End` not past `Start`. `MaxOpacity` is clamped to 0..1.
- **Perspective cameras only.** An orthographic camera's scene draws without fog.
- **Volumetric fog** (`FogComponent::Volumetric`, `SetVolumetricFog`) leaves the distance fog of a
  scene on, applied over the volume, and also fogs particles and the sky: see [Volumetric fog](volumetrics.md). Local
  `FogVolume`s and a light's `VolumetricIntensity` (point and spot lights scatter in the haze too) are
  described there.
- **What it covers:** the lit shader's static and skinned draws, emissive and highlights included,
  before the post chain's tone curve. Particles (volume only), custom material shaders (unless they mirror the
  fog members, see [below](#custom-material-shaders)) and the 2D overlay aren't fogged, and the
  background is the clear colour, not fog: match the two, as `UseClearColor` does. A
  [skybox](environment.md) isn't fogged either: set `UseClearColor` to false and `Fog.Color` to the
  sky's horizon colour.
- **Blend modes:** a lit material with `BlendMode::Additive` fogs toward black and one with
  `BlendMode::Multiply` toward white, so the fog hides a glow instead of lighting it up; `Alpha` and
  `Opaque` fog toward the fog's colour.
- `Renderer3D::Statistics::Fogged` says whether the last scene was drawn with fog.

The Lighting Test's `--fog` (or its Fog checkbox) fogs every mode into the clear colour, and its
checks read back the fog factor on a black wall for each mode, and which `FogComponent` a camera's
view takes.

## The light budget

Directional lights are not culled or ranked: the first four in submission order are used, and
further ones are dropped. Light components are submitted in entity order, which is roughly the
order their entities were created and doesn't change when another light is removed.

Point and spot lights share one budget.
`Renderer3DCapabilities::MaxLocalLights` defaults to 32 and is capped at
`Renderer3D::k_MaxLocalLights` (also 32), so the setting can only lower it.
`Renderer3D::GetLocalLightBudget()` returns the value in force.

```cpp
ApplicationParams params;
params.Renderer3D.Capabilities.MaxLocalLights = 16;
params.Renderer3D.Capabilities.AssertOnOverflow = true;
```

At each `EndScene`:

1. Lights whose range sphere misses the view frustum, near and far planes included, are skipped
   first. They do not count against the budget, since nothing they could light is on screen.
2. If the rest fit the budget, all are drawn.
3. Otherwise the strongest as seen from the camera are kept. A light's score is its strongest
   colour channel multiplied by `Intensity`, divided by `1 + gap²`, where `gap` is how far the
   camera is outside the light's range (0 when inside it). The strongest channel is used, not
   luminance, so a saturated blue light ranks the same as a green one of equal intensity. With an
   orthographic view-projection the camera has no position, so distance does not count.
4. Every light whose range holds the camera scores the same, so ties go to the light the camera
   is nearer to relative to its range, then to the earlier-submitted one. A still scene submitting
   lights in a stable order picks the same lights every frame and never flickers.

Overflow logs one warning per renderer, not one per frame. `AssertOnOverflow = true` makes it an
assert instead (also for directional overflow and a mesh too big for a batch). Asserts compile out
of release builds, which still warn and drop.

A point or spot light is ignored without a message when its `Intensity` or `Range` is not above
zero, or when its position, colour, direction or cone angles are non-finite. A directional light is
only rejected when its direction or colour × intensity is non-finite: one at `Intensity` 0 still
takes one of the four slots, a negative one subtracts light, and its `Direction` must be non-zero.
Spot angles are clamped: `OuterConeAngle` to 1-179 degrees, `InnerConeAngle` to 0 up to the outer
angle.

**Seeing it.** `Renderer3D::GetStatistics()` reports `DirectionalLights` (the default light
included), `LocalLights`, `CulledLights` and `DroppedLights`, complete after `EndScene`. The F4
Renderer tab shows them under "Renderer3D lights": directional `n / 4`, a point/spot bar against
the budget, "Out of view", and a red "Dropped" line when anything was dropped. "Dropped" counts
both kinds; the log says which.

**The budget fade** (v0.9). By default the cut-off is hard: when a light's rank crosses the budget
edge, as the camera moves, it switches on or off within one frame. Set
`Renderer3DCapabilities::LightBudgetFade` (or call `Renderer3D::SetLightBudgetFade`) to a band
above 0 and, whenever more lights reach the view than the budget holds, a drawn light fades out as
its priority nears that of the first light left out: fully lit at `1 + band` times it, dark at it.
Two lights trading places at the edge are both dark at the moment they trade, so nothing pops.

```cpp
renderer3D.SetLightBudgetFade(0.5f); // fade over the last 50 % above the cut
```

With the fade on, lights are ranked by one continuous priority, the brightness seen from the camera
(as above) over `1 + distance / Range`, instead of brightness with ties broken by distance; under the
budget nothing fades and nothing changes. Off (the default, 0) keeps the ranking and the hard cut of
v0.7, so existing scenes render exactly as before. `Statistics::FadedLights` and the F4 tab count the
dimmed lights. The frustum test still cuts a light whose range leaves the view, so a light whose
range just reaches the screen's edge can still change the ranking at once. Keep ranges short so that
few lights overlap on screen, or fade your own lights to fit, as [Candlewick does](#gameplay-queries).

## Falloff and cones

Each light contributes `Color * Intensity * max(N.L, 0) * falloff * cone` to a pixel, and the
pixel is `albedo * (ambient + sum of lights) + specular + emissive`.

```
falloff = (1 - (d / Range)²)²                              // 1 at the light, 0 at and past Range
cone    = saturate((cos θ - cos Outer) / (cos Inner - cos Outer))²   // spot only
```

- `d` is the distance to the light. Past `Range` a light adds nothing, so a light's reach is
  exactly its range sphere.
- `θ` is the angle between the spot's axis and the direction from the light to the pixel. The cone
  is 1 inside `InnerConeAngle` and fades to 0 at `OuterConeAngle`: linear in the cosine of the
  angle, then squared like the falloff. Equal angles give a nearly hard edge.
- Directional lights have neither term.

## Gameplay queries

`GetLightAttenuation(light, point)` (`Graphics/Light.h`, for a `PointLight` or a `SpotLight`)
returns the weight the lit shader gives that light at a world point, from 0 to 1: `falloff` for a
point light and `falloff * cone` for a spot, each exactly as defined above (both already squared,
so 0.5625 at half range on a spot's axis). It sets the cone up with the renderer's own code (the
angle clamps, the direction normalised, a zero direction pointing down), so the cone a game tests
is the cone the player sees.

- It leaves out the surface's `N.L` and the light's `Color` and `Intensity`: it says how much of
  the light reaches the point, not how bright a surface there looks.
- It ignores occlusion: shadows ([Shadows](shadows.md)) are drawn, not part of this weight.
  `Scene::GetShadowedLightAttenuation` multiplies in what the shadows let through, read back from the
  GPU ([Is this point in shadow?](shadows.md#is-this-point-in-shadow)); otherwise pair it with a
  raycast when walls should block.
- It knows nothing about this frame's budget. A light dropped past `MaxLocalLights`, or refused
  because too many were submitted, is not drawn, yet still has a weight. A game whose rules depend
  on a light being seen should keep that light within the budget.
- A light `SubmitLight` ignores weighs 0 everywhere: `Intensity` or `Range` not above zero, or a
  non-finite position, colour × intensity, direction or cone angle. An infinite `Range` is
  accepted, and then the falloff is 1 everywhere.

`PointLightComponent::ToLight(transform)` and `SpotLightComponent::ToLight(transform)` build the
light `Scene::SubmitLights` draws for a component: the transform's position and, for a spot,
`Rotation * Direction`. They do not look at `Enabled`; check it yourself. The transform is read as
world space. For a light under a [parent](scenes-and-ecs.md#parenting-v071), pass one built from
`GetWorldPosition()` and `GetWorldRotation()`, not the entity's local `Transform3DComponent`.

```cpp
bool SeesPoint(Entity warden, const glm::vec3& point)
{
    const SpotLightComponent& eye = warden.GetComponent<SpotLightComponent>();
    const SpotLight eyeLight = eye.ToLight(warden.GetComponent<Transform3DComponent>());
    return eye.Enabled && GetLightAttenuation(eyeLight, point) >= 0.2f;
}
```

`examples/Candlewick/src/Detection.cpp` is the full worked example. A warden's eye is a
`SpotLightComponent`, and every frame the game builds its light with `ToLight` and weighs it at three
points on the player: feet (0.1 m), chest (1.0 m) and head (1.6 m). A sample counts as seen when its
weight is at least 0.1, which is where the lit pool on the floor fades out of sight, and a ray from the
eye towards it hits nothing more than 0.3 m short of it (the player is a character controller, so no
ray ever hits the player itself). Since v0.9 the eye casts a shadow, and the weight is
`Scene::GetShadowedLightAttenuation`, so a wall or a pillar stops both the drawn cone and its weight
([Shadows](shadows.md#is-this-point-in-shadow)). Before, the eye's `Range` was clamped every frame to
the wall it faced. The cone the player sees lit on the floor is therefore the cone that catches them.

**Keeping gameplay lights inside the budget.** The weight ignores the frame's budget, so a game
whose rules read a light should not leave the choice of which lights are drawn to the engine's
ranking. Candlewick's `LightLod` (`examples/Candlewick/src/LightLod.cpp`) splits its lights in two. The
gameplay lights (the lantern, every warden's lamp and eye, lit braziers) are never touched. The
decorative flames (sconces and candles) are the pool it manages. Each frame it counts the gameplay
lights that are on and inside the view frustum, with the same plane extraction and sphere test
`Renderer3D` culls with, and gives the flames the slots left under `GetLocalLightBudget()` minus two
spare. Flames are ranked by distance to the camera's focus, with a small bonus for one already lit so
the cut-off does not flicker. The ones that do not fit fade their `Intensity` to 0 over 0.3 s and are
then disabled, and a flame fades in only when there is room, starting just before it enters the view.
If the exact in-view count is still over, the lowest-ranked flames in view drop at once. So the
engine's own selection never has to drop a gameplay light, and the flames that go do so by fading, not
by popping at the budget edge. It counts with the engine's own cull test, the public `Frustum` (v1.0),
and still warns once if the renderer ever drops a light with the LOD on.
`--no-light-lod` turns the LOD off to show the engine's own selection, and `--light-budget` stops at 16,
the 14 gameplay lights that can burn at once plus the two spare.

## Lit materials

Meshes with no material, and every material from `Renderer3D::CreateLitMaterial`, use the lit
shader. `MaterialParams` carries the surface settings:

| Field | Default | Meaning |
|---|---|---|
| `Roughness` | 0.5 | 0 gives a small, sharp highlight; 1 a wide, soft one. |
| `Specular` | 0 | Highlight strength. 0 turns specular off, which keeps existing scenes unchanged. |
| `EmissiveColor`, `EmissiveStrength` | black, 0 | Additive glow, independent of any light. |

Inside an [irradiance volume](global-illumination.md) the ambient colour blends to the volume's
baked irradiance, so a closed room's floor gets darker than an open one.

```cpp
Renderer3D& renderer = Application::Get().GetRenderer3D();

Material* gold = renderer.CreateLitMaterial(MaterialParams()
    .SetDebugName("Gold").SetRoughness(0.25f).SetSpecular(0.6f));
Material* lamp = renderer.CreateLitMaterial(MaterialParams()
    .SetDebugName("Lamp").SetEmissiveColor({ 1.0f, 0.85f, 0.6f }).SetEmissiveStrength(1.5f));

entity.AddComponent<MeshRendererComponent>(MeshRendererComponent(mesh, color)).Material = gold;

delete gold;   // in Layer::OnDetach, before the renderer shuts down
delete lamp;
```

- **Specular** is normalised Blinn-Phong, tinted by the light's colour, not the albedo. Normalising
  keeps a highlight's energy constant as roughness changes its size, so a low `Roughness` gives a
  tiny, very bright highlight that clips to white; lower `Specular` for it. At 0 the code is
  skipped entirely.
- **Albedo texture:** `material->SetTexture(0, texture)` and `SetSampler(0, sampler)` multiply into
  the mesh colour. Slot 0 is the only slot the lit shader has: a texture or sampler in another slot
  keeps the material from being drawn, with a one-time warning. An empty slot 0 draws white with the clamp sampler.
- **Transparency** comes from the mesh colour's alpha, never the texture's. A lit draw below
  alpha 1 blends, but an ordinary material's draws are not sorted and write depth, so what is drawn
  after them behind them is hidden. For glass, smoke or a ghost, make the material translucent; see
  [Translucent materials](#translucent-materials).
- **Both faces are drawn.** `CreateLitMaterial` sets the shader and `CullMode::None` for you, so
  open meshes and mirrored entities (a negative scale) still show. A custom material can cull; see
  [Winding and culling](scenes-and-ecs.md#winding-and-culling).
- **At run time,** `SetRoughness`, `SetSpecular` and the emissive setters are free to call every
  frame. A texture can be assigned after the first draw (a `LoadAsync` result, say), but changing a
  slot rebuilds the material's pipelines, so do not swap one every frame. A NaN setting falls back
  to roughness 0.5, specular 0 and no emissive.
- **`GetDefaultMaterial()`** holds the shared settings of every mesh with no material of its own.
  A mesh that needs its own glow or shine takes a [surface override](#surface-overrides-v10)
  rather than a material of its own.
- **Ownership.** You own the material and must delete it before the renderer that created it shuts
  down. Any `Renderer3D` can draw it.

A material with your own `Shader` is not a lit material: its emissive, roughness and specular
settings are ignored, and the shader does its own lighting.

### Surface overrides (v1.0)

A `SurfaceOverride` gives one mesh its own emissive, roughness and specular while it keeps its lit
material, so meshes that differ only in those still draw in one batch:

```cpp
auto& renderer = orb.AddComponent<MeshRendererComponent>(MeshRendererComponent(sphere, color));
renderer.SetSurface(SurfaceOverride().SetEmissiveColor({ 1.0f, 0.6f, 0.2f }).SetEmissiveStrength(2.4f));

// Each frame, for a pulse:
orb.GetComponent<MeshRendererComponent>().Surface->EmissiveStrength = 2.4f * pulse;
```

`Renderer3D::SubmitMesh` takes one as its last argument (`const SurfaceOverride*`, copied at the call).

- **All four or none.** A set override replaces the material's `EmissiveColor`, `EmissiveStrength`,
  `Roughness` and `Specular` together, with `SurfaceOverride`'s defaults (black, 0, 0.5, 0) for the
  ones you leave. `ClearSurface()` goes back to the material's. Values are sanitised like the
  material's.
- **The same pixels.** A mesh with an override draws exactly as it would with a lit material of
  those settings (the Batch Test reads both back and requires 0 differing pixels). Folding several
  materials into one batch changes the order their meshes draw in, which shows only where two
  surfaces lie at exactly the same depth.
- **Metallic.** `SurfaceOverride::Metallic` (default 0) is read only by PBR materials (see [PBR materials](pbr.md)); the lit shader ignores it.
- **Lit materials only.** A custom shader's mesh ignores it, and so does a skinned mesh
  (`SubmitSkinnedMesh` has none).
- **How:** each override is a 32-byte record in a storage buffer the lit shader reads by the index
  every vertex of that mesh carries; index 0, every mesh without one, reads the material's values,
  so a scene without overrides renders exactly as before. `Statistics::SurfaceOverrides` counts them
  (F4 "Surfaces"); a `ShadowsOnly` mesh draws nothing lit, so it takes none.

## Translucent materials

```cpp
Material* glass = renderer3D->CreateLitMaterial(MaterialParams()
    .SetDebugName("Glass")
    .SetTranslucent(true));
renderer3D->SubmitMesh(pane, transform, glm::vec4(0.6f, 0.8f, 1.0f, 0.35f), glass);
```

A translucent material (`MaterialParams::Translucent`, any shader, lit or custom) draws in its own
pass, after every opaque mesh, static and skinned:

- **It writes no depth**, whatever `DepthWrite` says, but it is depth-tested, so an opaque mesh in
  front still hides it. It blends with the material's `BlendMode` (alpha "over" by default;
  `BlendMode::Additive` for glows).
- **Meshes are sorted far to near** by the centre of their bounds (`Mesh::GetBoundsMin/Max`),
  transformed: by distance from a
  perspective camera, along the view for an orthographic one. Meshes at the same distance keep their
  submission order, so a still scene never flickers. Consecutive meshes of one material share a draw
  (`Statistics::TranslucentDraws`, of `TranslucentMeshes`); materials that alternate in depth take
  a draw each.
- **Skinned meshes join the sort** when their material is translucent, by the centre of their rest
  bounds; an instance's translucent meshes (a model's submeshes) share the first one's place. A model whose visor is translucent and body opaque draws the body with the opaque meshes and
  the visor in this pass, uploading its joints for each.
- **Both sides of a two-sided mesh** (`CullMode::None`, which every lit material has) draw far side
  first: a static mesh's triangles facing away from the camera (by their vertex normals, so a mirrored
  transform is no exception) go ahead of the rest in the same draw, and a skinned mesh draws twice,
  culling its near side and then its far side (two `TranslucentDraws`). A material that culls draws as
  it is.
- **Shadows:** a translucent mesh still casts a full shadow (`ShadowCasting::Off` turns it off), for
  the lights its `ShadowGroups` share a bit with, as an opaque mesh does; one with `ShadowsOnly` draws
  nothing lit and batches like an opaque mesh.
- **Particles** draw after this pass and never join its sort, so a particle *behind* glass still
  draws over it: an alpha particle hides the glass's tint, an additive one skips its dimming. Glass
  writes no depth, so nothing stops them. With the post chain, ambient occlusion is applied before
  both, so neither is darkened by the corners behind it.

The sort is per mesh, not per triangle. Meshes that intersect, a large mesh around a smaller one
(a water plane under a boat, say), or the faces of a concave mesh seen through each other on one side
(two fingers of a hand) can blend in the wrong order. Split large translucent surfaces into pieces, or
keep them convex and their alpha low. The far side is lit with its outward normal, as an opaque
two-sided mesh's would be.

## Custom material shaders

The scene block (`CameraData`) is bound at **binding 0** on every material the renderer draws, with
your uniforms at 1 and your textures at 2 and up (see
[Scenes & ECS](scenes-and-ecs.md#custom-materials-per-mesh-shaders)). The block grew in v0.7, but
its first 96 bytes (the first three members below) are **frozen** and new members are only ever
appended after them, so a shader that declares only those three keeps compiling and rendering.

| Offset | Member | Contents |
|---|---|---|
| 0 | `mat4 ViewProjection` | |
| 64 | `vec4 LightDirection` | The first directional light's direction (xyz, the way it travels, not normalised). |
| 80 | `vec4 Ambient` | x = the strongest channel of the scene's ambient colour × intensity. |
| 96 | `vec4 CameraPosition` | w = 1: xyz is the camera's world position. w = 0: orthographic, xyz points towards the camera. |
| 112 | `vec4 AmbientColor` | rgb = colour × intensity, all ambient summed. |
| 128 | `ivec4 LightCounts` | x = directional lights, y = point and spot lights in use. |
| 144 | `DirectionalLight DirectionalLights[4]` | 32 bytes each: `vec4 Direction` (xyz, not normalised), `vec4 Color` (rgb × intensity). |
| 272 | `LocalLight LocalLights[32]` | 48 bytes each: `vec4 PositionRange` (xyz, w = range), `vec4 Color` (rgb × intensity, w = cone scale), `vec4 SpotDirection` (xyz normalised, w = cone offset; a `GroundPlane` point light has y = -2 - `CoreRadius` instead). |
| 1808 | `vec4 FogColor` | rgb = the fog's colour, a = its `MaxOpacity`. |
| 1824 | `vec4 FogParams` | x = `Start`, y = `End`, z = `Density`, w = the `FogMode` (0 none, 1 linear, 2 exponential, 3 exponential squared). |
| 1840 | `vec4 EnvironmentParams` | x = 1 when image-based lighting is on, y = `Intensity` × `LightingIntensity`, z and w = cos and sin of −`Rotation`. |
| 1856 | `vec4 VolumeParams` | x = 1 when the scene samples the froxel volume, y = near, z = 1 / log2(far / near), w = far. |
| 1872 | `vec4 VolumeGrid` | xyz = the volume's grid size, w = 1 / the first slice's far depth. |
| 1888 | `vec4 GIParams` | x = irradiance volumes the scene samples (0 = none), y = debug view, z = specular occlusion strength ([Global illumination](global-illumination.md)). |

The whole block is 1904 bytes. Declare members in this order from the start; you may stop after
any of them. To use the lights, mirror the whole block, struct definitions included, from
[`Renderer3D_Lit.glsl`](../src/DingoEngine/Graphics/Shaders/Renderer3D_Lit.glsl), the reference
implementation. Either stage may declare binding 0 (the lit shader's vertex stage declares only
`ViewProjection`). Loop to `LightCounts`, never to the array size: entries past the counts hold
stale data. The cone factor is `saturate(dot(-toLight, SpotDirection.xyz) * Color.w +
SpotDirection.w)`, squared; for a point light `Color.w` is 0 and `SpotDirection.w` is 1, so it is
always 1. The falloff is `1 - d^2 / Range^2`, squared, for a spherical light. For a `GroundPlane`
point light `SpotDirection.y` is below -1.5; call `DE_LocalLightFalloff(light, toLight,
distanceSquared)` from `Renderer3DCamera.glsl` to get the falloff term for either kind. A custom
shader with its own falloff formula keeps the spherical falloff.

The prefix carries **only the first directional light**, and no point or spot light. In a scene
with no directional light it still carries the default light's direction, so a shader using the old
`ambient + (1 - ambient) * N.L` formula draws a sun the lit shader does not.

**Shadows in a custom shader** (v0.9). `#include <DingoEngine/Shadows.glsl>` in the fragment stage
and multiply `DirectionalShadow(worldPosition, normal)` into the directional light that
`ShadowCounts.y` names and `LocalLightShadow(i, worldPosition, normal)` into local light `i`; the
renderer binds `ShadowData`, `u_ShadowAtlas` and `u_ShadowSampler` by name, at bindings 5 to 7 unless
the shader moves them. See [Shadows](shadows.md#custom-shaders).

## Hot-reloading the lit shader

The lit shader is a file, [`Renderer3D_Lit.glsl`](../src/DingoEngine/Graphics/Shaders/Renderer3D_Lit.glsl),
and a copy of it is embedded in the engine library at build time.

- **Debug and Debug-ASan** builds load it from the source tree and reload it when it changes on
  disk. This needs the AssetManager's hot-reload on: `params.Assets.EnableHotReload = true`, or the
  toggle in the F6 Assets tab (the test app enables it). The file is polled every
  `HotReloadInterval` (0.5 s by default), and the log reports each reload.
- A compile error while running is logged and the old program keeps drawing, as with any shader
  hot-reload ([Asset Pipeline](asset-pipeline.md#hot-reload-shaders--textures)). A compile error at
  startup is fatal in these builds, as for any shader.
- **Release and Distribution** builds always use the embedded copy, so they carry no build-machine
  path, and a prebuilt package needs no shader file beside it. A prebuilt Debug lib carries the
  path it was built from, and uses its embedded copy wherever that path doesn't exist.
- The source path is fixed when the project files are generated. If the file is not there, such as
  after moving the checkout, the embedded copy is used without a message.
- **Gotcha:** a Debug executable reads the file at startup, not the copy it was built with, so an
  old Debug build also runs the current file. After switching branches or pulling, rebuild.
- Shading maths is free to change. The C++ writes `CameraData` and the material block byte for byte
  (`static_assert`s in `Renderer3D.h` check `CameraData`), so a layout change needs `Renderer3D.h`
  to change too.

## Limits

- **Clipping without the post chain.** A pixel clips at 1.0 per channel, so many bright lights
  overlapping, or a bright light on a pale surface, burn out to white. Keep intensities
  conservative (ambient plus every light reaching a pixel near 1), or turn on the v0.9 post chain,
  whose default tone curve leaves everything under 0.8 alone and rolls off what would have clipped
  ([Post-processing](post-processing.md)).
- **Light passes through walls unless it casts.** The first directional light with `CastShadows`
  gets cascaded shadows, and up to 8 (at most 16) casting point and spot lights get shadows of their
  own ([Shadows](shadows.md)); every other light passes through walls and floors, so in interiors
  keep their ranges short.
- **Per-mesh surfaces are unskinned meshes only.** A `SurfaceOverride` gives an unskinned mesh its own
  roughness, specular and emissive; a skinned mesh still takes its own material for them.
- **Blinn-Phong, not PBR:** no metalness, normal maps or reflections.
- **Cost:** every pixel loops over every light in the scene (up to 4 + 32), with no tiling or
  per-object light lists, and there is no depth pre-pass, so heavy overdraw multiplies the cost.
- **Budget-edge popping** unless the budget fade is on, described [above](#the-light-budget).
- **Distance fog** is per pixel on lit meshes only, with no height fog, and none with an
  orthographic camera ([Fog](#fog)). Height fog and light shafts are [volumetric fog](volumetrics.md).
- **Translucency is sorted per mesh**, not per triangle or pixel ([Translucent materials](#translucent-materials)).
- **Particles draw over translucent meshes**, even from behind them, since they aren't in the
  translucent sort ([Translucent materials](#translucent-materials)).

## Migrating from v0.6

Scenes that used a single `DirectionalLightComponent` look the same. Three things change for code
that did more:

- **Custom passes no longer inherit the scene's sun.** The `SceneRenderer` used to write the first
  `DirectionalLightComponent` into `Renderer3D`'s default light every frame. It now submits the
  scene's lights instead, so 3D you draw on the shared renderer outside it, without
  `scene.SubmitLights(renderer)`, is lit by `Renderer3DParams`' default light, not the last scene's
  sun. Call `SubmitLights` in the pass, or submit lights directly.
- **Directional lights add up.** Several `DirectionalLightComponent`s now all light the scene, up to
  four, and each one's legacy `Ambient` (deprecated; 0 by default since v1.0) adds up too; before,
  only the first counted. Keep one sun, or leave `Ambient` at 0 on the others.
- **The legacy prefix still carries only the first directional light.** A custom shader that reads
  only `LightDirection` and `Ambient` ignores the rest. Mirror the full block to see them all.

`Renderer3D::SetDirectionalLight` is deprecated (removed in 2.0). It still works, but only for
scenes that submit no light of their own, since submitting any light or ambient switches the default
off; submit the light each scene instead.

## See also

- [Scenes & ECS](scenes-and-ecs.md) - 3D entities, `MeshRendererComponent` and custom materials.
- [Asset Pipeline](asset-pipeline.md) - hot-reload and the F6 Assets tab.
- The test app's **Lighting Test** (`test/`, `--test=light`), with
  `--lighting=default|lights|overbudget|materials`, `--entities` (the same lights as components)
  and `--specular=off`.
- **DungeonCrawler3D** with `--night` (`examples/DungeonCrawler3D/`): a dim moon, a lantern that
  follows the hero, and a point light on each treasure.
- **Candlewick** (`examples/Candlewick/`): the reference for lights that are gameplay. A lantern whose
  range is its oil, wardens whose spot-light cones are tested with `GetLightAttenuation` (and since
  v0.9 with their shadows, so cover hides you), a game-side light LOD, and lit emissive braziers as
  checkpoints. `--debug-cone` draws the tested cones and
  `--no-light-lod` shows the engine's own selection.
