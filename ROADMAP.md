# DingoEngine Roadmap

## v0.1 — Core Foundation
Core components, windowing, input, and a basic rendering pipeline. ImGui for debugging UI.

**Example game**: [FlappyBird](examples/FlappyBird/) — 2D sprites, input, state machine, collision, and audio. The reference implementation for the engine's 2D capabilities.

## v0.2 — Extended Rendering Pipeline
Extended graphics and rendering pipeline across three fronts:

- **Multi-API back-end**: DirectX 11 and DirectX 12 support alongside Vulkan. The D3D12 implementation via NVRHI (`DirectX12GraphicsContext`) is activated and stabilised; a DirectX 11 path is added for broader hardware compatibility.
- **3D rendering**: A `Renderer3D` API for drawing meshes with perspective cameras. Includes glTF/OBJ model loading, a material system, and basic lighting (Phong or PBR-ready).
- **Rendering thread**: Rendering work is moved to a dedicated thread with a thread-safe command queue, decoupling game logic from GPU submission and enabling overlapped CPU/GPU work.

**Example game**: [Breakout 3D](examples/Breakout3D/) — a 3D take on the classic Breakout/Arkanoid. Showcases the perspective camera, 3D mesh rendering (bricks, ball, paddle), and manual AABB collision without requiring a physics engine.

## v0.3 — Scenes & ECS
Scene management and entity component system (ECS) using the EnTT library.

**Example game**: [Space Invaders](examples/SpaceInvaders/) — a grid of invader entities, player bullets, and destructible shields, each represented as ECS entities. Multiple scenes (menu, game, game over) demonstrate the scene management system.

## v0.4 — Physics & Collision
2D rigid body simulation, AABB/circle collision, and a physics world integrated into the ECS (e.g. `RigidBody2DComponent`, `BoxCollider2DComponent`). FlappyBird's manual collision logic can be replaced as a showcase. A standalone, Jolt-backed `Physics3D` world (3D rigid bodies, box/sphere colliders, forces/impulses) also lands here, driven directly by the game for now — its ECS integration arrives in v0.4.1 (below).

**Example games**: [Angry Birds](examples/AngryBirds/) — slingshot projectiles, destructible block structures, and circle/box rigid bodies; showcases the 2D physics world and compound collision shapes in a physics-heavy scenario. [DungeonCrawler3D](examples/DungeonCrawler3D/) — in v0.4 this began life as `examples/Physics3D/`, a standalone demo driving the Jolt world *by hand*: a tower of dynamic boxes knocked down by fired spheres, each rendered at its simulated transform. Its evolution into an ECS-driven scene is the story of v0.4.1, below.

## v0.4.1 — 3D in the Scene & ECS
A point release that pulls 3D *inside* the scene system, bringing the v0.2 3D rendering and the v0.4 `Physics3D` world under the same ECS that has driven 2D since v0.3. This was the bulk of what v0.5 originally scoped as its first two fronts; landing it early lets v0.5 concentrate on the game itself.

- **`Renderer3D`**: a batched, directional-lit mesh renderer with built-in box and sphere primitives (`GetBoxMesh` / `GetSphereMesh`), drawn with a `PerspectiveCamera` — the 3D counterpart to `Renderer2D`.
- **3D ECS components**: `Transform3DComponent` (position, quaternion rotation, scale), `MeshRendererComponent` (drawn through `Renderer3D`), `RigidBody3DComponent`, and `BoxCollider3DComponent` / `SphereCollider3DComponent` (collider size as a fraction of the transform's scale). 2D and 3D entities coexist in the same `Scene`.
- **Scene-driven physics & rendering**: the `Scene` now builds Jolt bodies from 3D entities, steps the world, and writes simulated transforms back to `Transform3DComponent` — with **per-dimension worlds spun up lazily**, so a 2D-only scene never creates a 3D world. Per-entity control lands as `glm::vec3` overloads (`SetLinearVelocity`, `ApplyImpulse`, `ApplyForce`), alongside `OnRender3D` and `GetPhysics3D()`. The `Physics3D` interface slots in behind the scene exactly as Box2D does in 2D — fulfilling the promise in the [3D physics docs](docs/physics-3d.md).
- **DirectX 3D depth fix**: 3D depth rendering corrected on the D3D11 and D3D12 back-ends (swap-chain depth attachment, non-shader-resource depth textures, no clip-space fixup), so 3D scenes now render correctly across all three APIs.

**Example game**: [DungeonCrawler3D](examples/DungeonCrawler3D/) — the old standalone `Physics3D` demo, rewritten as the **first ECS-integrated 3D scene** and renamed to match. The player, enemies, and walls are all `RigidBody3D` entities the scene simulates and renders; dungeons are **procedurally generated** (rooms + connecting corridors, `DungeonGenerator.h`), and a SPACE-triggered **radial melee swing** damages nearby enemies (60 HP each) while the player has a health bar (100 HP), contact damage, and brief post-hit invulnerability. It is the 3D sibling of the top-down [DungeonCrawler](examples/DungeonCrawler/) slice — and the seed the v0.5 game grows from.

## v0.4.2 — Scene lifecycle, SceneManager & the SceneRenderer
A scene-system rework on two fronts, pulled forward from v0.5:

- **Scene lifecycle & SceneManager-driven transitions.** `Scene` gains an explicit
  `OnStart` / `OnUpdate` / `OnStop` lifecycle — `OnStart` brings up physics
  (`OnPhysicsStart`), `OnStop` tears it down (`OnPhysicsStop`), and `IsRunning()` reports
  the state. `SceneManager` becomes the default way to drive scenes: a single
  `SetActiveScene` stops the outgoing scene and starts the incoming one, and the manager
  is the single update + render entry point for the active scene (retiring the old "only
  the Game scene got `OnUpdate`" footgun). `CreateScene` no longer auto-activates.
- **A `SceneRenderer`.** Per-scene rendering moves behind one `Render(scene)` call
  (driven by `SceneManager::OnRender()`), reading the active **camera** and **lights** from
  ECS components — a unified `CameraComponent` (orthographic or perspective, its view taken
  from the camera entity's transform) and a `DirectionalLightComponent` — and dispatching to
  `Renderer2D` / `Renderer3D` itself, unifying the 2D and 3D entry points. It's the seam
  later milestones (v0.9 shadows / post-processing / particles) plug into.

**Examples**: all four scene-based examples — [Space Invaders](examples/SpaceInvaders/),
[Angry Birds](examples/AngryBirds/), [DungeonCrawler](examples/DungeonCrawler/), and
[DungeonCrawler3D](examples/DungeonCrawler3D/) — were migrated onto the lifecycle and the
camera/light components as the showcase.

Alongside the migration, [DungeonCrawler3D](examples/DungeonCrawler3D/) also gained an
**animated low-poly character**. Its hero and skeletons are no longer rendered as spheres
but as multi-part figures built from separate OBJ part meshes — head, torso, arms, legs,
and a sword — loaded with the v0.2 model loader (`Model::LoadFromFile`) and assembled into
a procedural rig: an idle/walk cycle (legs and arms swinging about their joints), an
**attack swing** with anticipation → strike → recovery and a forward body lunge, a
gripped sword that swings with the weapon arm, and a hit-reaction recoil. It is driven
entirely from the example's `ScriptableEntity` scripts on top of the new `SceneRenderer`.
Because the model loader bakes node transforms (no skinned/skeletal playback), the rig
animates by transforming part *entities* each frame — a proper **skeletal-animation
system** (skinned meshes, animation clips, a blend tree) remains future engine work,
and is scheduled as the character-fidelity milestone **v0.8** (below).

## v0.5 — Audio & Gameplay-Grade Physics
The engine foundation is now in place: v0.4.1 moved 3D rendering and the Jolt-backed `Physics3D` world into the scene/ECS, and **v0.4.2 landed the scene rework** — the `OnStart`/`OnUpdate`/`OnStop` lifecycle, `SceneManager`-driven transitions, and the `SceneRenderer` (camera + lights read from ECS components) — so the world already renders and simulates through the scene behind a real renderer abstraction. v0.5 delivers the two remaining pieces of gameplay-supporting engine work:

- **Audio**: a proper audio engine — a real backend (miniaudio), `AudioSource` / `AudioListener` ECS components, and 3D positional sound for footsteps, combat, and ambience. (The engine had no audio at all before this milestone.)
- **Gameplay-grade physics**: the DungeonCrawler3D prototype fakes combat and movement with distance checks and raw velocity. v0.5 promotes them to first-class physics — a reusable **character controller** for player and enemy movement (capsule collider plus ground/step handling), **ray and shape casts** for melee hits and line-of-sight, and the per-body **position / angular control** `Physics3D` previously lacked. This is the depth behind v0.4.1's initial physics-in-the-ECS wiring. Rounding it out from the same wave: `ScreenPointToRay` + ground-plane picking, script-requested scene transitions, and an emissive material channel.

**Example game**: [EchoVault](examples/EchoVault/) — a compact 3D course of floating platforms and vaults built specifically to exercise the two new systems together: capsule character-controller movement (slopes, stairs, moving **kinematic platforms** that carry the player), ray/shape-cast gameplay (a patrolling sentry with line-of-sight detection, hit checks), and 3D positional audio you navigate *by* (chiming collectibles, humming platforms, ambient loops, footsteps). The full dungeon-crawler **game** originally slotted here is developed in its own project on prebuilt engine releases — the engine repo ships the example, the game ships on its own schedule.

## v0.5.1 — Input Rework & Gamepad Support
A point release that replaces the input layer wholesale. The old `Input` mixed live GLFW polling with callback state and had `IsKeyDown`/`IsKeyPressed` semantics **inverted** relative to every other engine — a long-standing footgun.

- **Reworked input core**: a frame-coherent snapshot with the conventional naming — `Is...Pressed` (edge), `Is...Down` (held), plus new `Is...Released` / `Is...Up` — applied uniformly to keys, mouse buttons, and gamepad buttons. All examples and the built-in `F3`/`F4` overlay toggles migrated.
- **Mouse upgrades**: scroll wheel (`GetMouseScrollDelta`) and per-frame cursor movement (`GetMouseDelta`), with new `MouseMovedEvent` / `MouseScrolledEvent` layer events.
- **Gamepad support**: up to 16 controllers via GLFW's gamepad-mapping database — `GamepadButton` / `GamepadAxis` codes (Xbox naming with PlayStation aliases), edge/held button queries, deadzone-filtered axes and stick vectors (configurable radial deadzone, triggers remapped to [0, 1]), and `GamepadConnectedEvent` / `GamepadDisconnectedEvent`.

**Example**: [EchoVault](examples/EchoVault/) gains full controller play — analog left-stick / d-pad movement, `(A)` to jump and confirm menus.

## v0.6 — Asset Pipeline & Hot-Reload
The centralized **`AssetManager`** — the engine-owned registry and owner of file-backed assets, configured via `ApplicationParams::Assets` and documented in [docs/asset-pipeline.md](docs/asset-pipeline.md):

- **UUID handles & path dedup**: every asset path (relative to a configurable **asset root**, retiring the cwd-relative asset trap) maps to a stable 64-bit `AssetHandle`; loading the same file twice returns the same handle and the same object instead of re-reading the file and re-creating GPU resources. Typed access (`GetTexture` / `GetShader` / `GetModel` / `GetFont` / `GetAudioClip`, or `Get<T>`), a `Ready`/`Failed` state machine, and a failure contract that keeps failed loads registered so a later reload can recover. `Texture::CreateFromFile` was aligned with the Model/Font nullptr-on-failure contract along the way.
- **Background loading**: `LoadAsync` decodes textures and audio clips on a loader thread and finalizes GPU uploads on the main thread inside the engine's per-frame pump; shader/model/font requests fall back to amortized main-thread loads (one per frame) so a loading screen keeps animating. `GetPendingCount()` drives progress bars.
- **Hot-reload** (dev-only, opt-in): loaded textures and shaders are timestamp-watched and reloaded **in place** — textures swap contents inside the same `Texture` object (any dimensions), and shaders recompile from source past the bytecode disk cache, bump a generation counter, and every `Pipeline`/`RenderPass` built from them lazily rebuilds at bind time. A shader compile error keeps the previous program running instead of crashing the app.

**Example game**: [ArenaShooter](examples/ArenaShooter/) — a wave-based top-down arena shooter that async-loads every asset behind a progress bar, plays all its audio through manager handles, and renders its animated background with a file-based shader: edit the shader or a sprite PNG while the game runs and watch it update live. The engine test app also gained an interactive **Asset Manager Test** (`test/`, run with `--test=asset`) covering dedup, typed access, the failure contract, and both async paths.

## v0.6.1 — Textured Meshes in Renderer3D
A point release. `Renderer3D` used to write only position, normal and colour into its batch, so a mesh's UVs never reached the GPU and every ECS mesh drew as one flat colour even with a textured `Material`. The batch vertex now carries the mesh's **`a_TexCoord` at location 3**, so a custom material can bind a texture (binding 2+) and sample it — e.g. an asset kit's shared colour atlas. The built-in default material is unchanged, and existing custom shaders keep working without edits: on Vulkan a pipeline now drops trailing vertex attributes its shader doesn't read (reflected from the SPIR-V, so no "attribute not consumed" validation warning), and D3D ignores them.

**Example**: [Gloomdelve](https://github.com/KingoBoiii/Gloomdelve) renders the Kenney Graveyard Kit with its colormap through its night-lighting material.

## v0.6.2 — Game-Workaround Cleanup
A point release that turns the workarounds the shipped games wrote around missing engine API into engine API:
- **Cursor modes**: `Input::SetCursorMode(CursorMode::Normal | Hidden | Locked)`, with raw mouse motion while Locked (`SetRawMouseMotion`, `IsRawMouseMotionSupported`). This replaces the hand-declared `extern "C" glfwSetInputMode` in Gloomdelve and DingoCraft. `GetMouseDelta()` reads zero for 2 frames after a mode change or refocus, so the games' "skip the jump" counters go away. ImGui no longer resets a Hidden cursor.
- **Window focus**: `WindowFocusEvent` and `Window::IsFocused()` replace polling `GLFW_FOCUSED` for auto-pause on alt-tab.
- **Any input**: `Input::IsAnyKeyPressed/Down` and `IsAnyMouseButtonPressed/Down` replace loops over hardcoded GLFW key ranges.
- **Executable-relative paths**: `Platform::GetExecutablePath/GetExecutableDirectory` and `FindDirectoryUpward("assets")` replace three games' own `GetModuleFileNameW` + parent-walk asset lookup.
- **3D audio attenuation**: `SoundAttenuation` (model None / Inverse / Linear / Exponential, min/max distance, rolloff, min/max gain) per sound via `SoundPlayParams::Attenuation`, on live sounds via `AudioEngine::SetAttenuation`, and as the engine-wide default via `SetDefaultAttenuation` (which the positional `PlayOneShot` also uses). `AudioSourceComponent` gains the same optional field. Defaults are unchanged. This replaces Gloomdelve's trick of placing every voice 1 m from the listener and fading it by hand.
- **Mesh colliders**: 3D physics only knew boxes, spheres and capsules, so level geometry had to be approximated with primitives. `ColliderShape3D` gains `Mesh` (the triangles themselves — terrain, ramps, stairs, a kit-built level; Static and Kinematic bodies) and `ConvexHull` (the hull of the vertices; any body type), and the ECS gains `MeshCollider3DComponent`, which by default collides as whatever the entity's `MeshRendererComponent` draws, at the transform's full scale. Each mesh's shape is baked once and shared by every body built from it at any scale, and the data is copied, so freeing the `Mesh` later is safe. Because a triangle has no thickness, bodies gain an opt-in `ContinuousCollision` flag that sweeps them along their motion, so fast projectiles cannot tunnel through a mesh, and the `Scene` now takes one Jolt collision step per 1/60 s (up to 4 a frame) instead of always one, so a low frame rate no longer drops falling bodies through thin geometry.
- **UTF-8 text** (known bugs K2 + K3): `DrawText` and `GetStringWidth` decode UTF-8 instead of walking signed bytes, so the Latin-1 half of the atlas (`é`, `ü`, `£`, `°`) finally draws, and the atlas also bakes the printable General Punctuation and `€` — em-dashes, curly quotes and ellipses no longer render as garbage. Other codepoints draw as `?`; bytes that aren't valid UTF-8 read as Latin-1. Cached atlases regenerate once.

**Test**: the test app's new **Cursor Test** (`--test=Cursor`) and the F5 Input tab's Cursor section, its **Mesh Collider Test** (`--test=collider`) — a triangle-mesh terrain bowl with a kinematic mesh lift rising through it, pelted with convex-hull pebbles, spheres and boxes, checking that the terrain answers ray casts at its true height and that nothing sinks through it, and UTF-8 lines in the **Text Test** (`--test=Text`).

## v0.6.3 — Known-Bug Sweep
A point release that closes every open entry in [KNOWN-BUGS.md](https://github.com/KingoBoiii/DingoEngine/blob/v0.6.3/KNOWN-BUGS.md) (the known-bug list of the time) except the two deliberate deferrals: K10 (GLM in public headers, waiting for the next API break) and K11 (moving a live device to another GPU).
- **Null asset handles** (K4): a default-constructed `UUID` — and so `AssetHandle` — is now 0, which is `k_InvalidAsset`; fresh ids come from `UUID::Generate()`. The default constructor used to roll a random value, so an unset handle member passed `IsValidAssetHandle` and then resolved to nothing.
- **Debug-ASan builds** (K5): the configuration links (the STL's container annotations now agree with the Vulkan SDK's non-ASan prebuilts) and every executable gets the ASan runtime DLL beside it.
- **One meaning for a relative path** (K7): the raw file factories (`Font::Create`, `Texture::CreateFromFile`, `Model::LoadFromFile`, `Shader::CreateFromFile`, `AudioEngine::LoadClip`) look a relative path up under the asset root first, as the `AssetManager` does, and fall back to the working directory, so existing `"assets/..."` calls load the same files as before.
- **Runtime handles out of the components** (K8): an entity's live physics body, 2D shapes, character controller and sound are engine-owned instead of fields on its public components, so assigning one entity's `RigidBody3DComponent` onto another's can no longer make both drive one body. **Breaking**: `RuntimeBody`, `RuntimeShape`, `RuntimeController`, `RuntimeSound` and `CharacterController3DComponent::k_InvalidControllerIndex` are gone; read the handles with `Scene::GetRuntimeBody2D/3D(entity)` and `Scene::GetRuntimeSound(entity)`.
- **No dropped meshes** (K9): a material that outgrows a `Renderer3D` batch spills into another draw call instead of losing the rest of the scene in a shipping build. Only a single mesh bigger than a whole batch is still dropped.
- **Swap-chain attachments** (K12 + K13): the depth attachment is stored and the colour attachment loaded, so both survive NVRHI's mid-frame render-pass restarts by the spec rather than by driver goodwill — RenderDoc replays a 3D scene correctly again — and a GPU without `VK_KHR_load_store_op_none` is no longer rejected at device selection.
- **`Renderer2D::GetOutput` out-of-bounds read**: the swap-chain framebuffer owns no `Texture`, so `GetOutput()` indexed an empty attachment list. `Framebuffer::GetAttachment` now returns `nullptr` for an index it doesn't have, and `GetOutput()` returns `nullptr`.

**Test**: the test app's new **Renderer3D Batch Test** (`--test=batch`), an assignment-aliasing check in the **Mesh Collider Test**, and a raw `Font::Create` root-relative path check in the **Asset Manager Test**.

## v0.7 — Lighting & Shading
v0.6 made assets first-class; v0.7 does the same for **light**. Every 3D scene the engine had rendered was lit by exactly one directional light with no colour and no intensity, so a game that wanted a torch, a lamp or a muzzle flash had to fake it on the CPU: the external dungeon crawler spent roughly 40% of its game controller re-tinting wall, floor and prop albedo every frame to imitate torch pools, and eventually hand-wrote its own per-pixel lighting shader to escape that. The engine work below retires that category of workaround and gives v0.9's shadow maps and bloom a real light abstraction to attach to instead of inventing one late. The engine work has been through a review pass, and it and the *Candlewick* example game below shipped as v0.7.0.

- **Real light types**: `Renderer3D::SubmitLight` takes a `DirectionalLight` (colour and intensity; up to 4 per scene), a `PointLight` or a `SpotLight` (position, colour, intensity and range, plus a direction and an inner/outer cone angle for the spot), and `SetAmbientLight(colour, intensity)` sets a coloured ambient. The types live in `Graphics/Light.h`. Point and spot lights fall off smoothly from their intensity at the light to exactly zero at `Range`, as `(1 - (d / Range)²)²`. Lighting is scene-scoped: whatever is submitted lights the next `EndScene`, which then clears it. A scene that submits no light and no ambient is lit by the `Renderer3DParams` default light, which reproduces the pre-v0.7 image pixel for pixel.
- **A capped forward multi-light path**: point and spot lights share one budget of 32 (`Renderer3DCapabilities::MaxLocalLights`, read back with `GetLocalLightBudget()`). `EndScene` culls the lights whose range sphere is outside the view frustum, ranks the rest by brightness as seen from the camera and keeps the top N; ties go to the light the camera is nearer to relative to its range, then to the earlier submission, so a still scene picks the same lights every frame, and an overflow warns once and counts in `Statistics::DroppedLights`. The lights ride at the end of the scene UBO at binding 0, behind a frozen 96-byte prefix (`ViewProjection`, `LightDirection`, `Ambient`), so every existing custom material compiles and renders unchanged. v0.4.2's per-material batching is intact: no deferred pass, no G-buffer.
- **Light components**: `PointLightComponent` and `SpotLightComponent` (position, and the spot's aim, from the entity's `Transform3DComponent`; `Enabled` snuffs one without losing its settings) and `AmbientLightComponent`. `DirectionalLightComponent` gains the colour and intensity it never had and stops being one-per-scene. The `SceneRenderer` submits all of them through the new `Scene::SubmitLights`, which is public for custom 3D passes. A scene with no light component at all still gets a default directional light, so a 3D scene never renders black by accident.
- **A shading pass worth lighting**: normalised Blinn-Phong specular per light, shaped by two new `MaterialParams`, `Roughness` and `Specular` (0 by default, so existing materials render as before). `Renderer3D::CreateLitMaterial` makes a material that uses the lit shader with its own emissive, roughness and specular and an albedo texture in slot 0. Per-object glow therefore no longer needs a custom shader: the v0.5 emissive channel, which only the one shared default material ever received, now works on any lit material, and pairs with a co-located point light ("this object *is* the light source"). `Material::SetTexture` / `SetSampler` now rebind when a slot changes, so a texture that arrives after the first draw (a `LoadAsync` result) shows up.
- **The lit shader is a file**: it moved out of the `Renderer3D.cpp` string literal into `src/DingoEngine/Graphics/Shaders/Renderer3D_Lit.glsl`. The build embeds it into `DingoEngine.lib` (`scripts/embed.lua`, run as a premake custom build rule), so a game ships no engine files; Debug builds load the source file instead and, with asset hot-reload enabled, reload it on the `AssetManager`'s poll, so light falloff and specular response become things you tune with the game running.
- **Light stats**: the F4 Renderer tab shows the directional lights in use out of 4, a bar of point and spot lights against the budget, how many were out of view and how many were dropped.
- **Gameplay queries** (added with the example game): `GetLightAttenuation(light, point)` (`Graphics/Light.h`) returns the weight the lit shader gives a `PointLight` or `SpotLight` at a world point, the falloff times the cone for a spot, both already squared. `PointLightComponent::ToLight(transform)` and `SpotLightComponent::ToLight(transform)` build the light the `SceneRenderer` submits for a component. They run on the renderer's own angle clamps and cone set-up (`Graphics/LightMath.h`), so a game tests exactly the cone it draws, instead of copying a formula that can drift from a hot-reloaded shader. The weight leaves out `N·L`, colour, intensity, occlusion and the frame's budget; see [docs/lighting.md](docs/lighting.md#gameplay-queries).
- **Vulkan wireframe fix**: `FillMode::Wireframe` has always been in `MaterialParams`, but the Vulkan device never requested `fillModeNonSolid`, so the first wireframe material (Candlewick's `--debug-cone`) logged a validation error. The feature is now requested whenever the GPU supports it; a wireframe material on a GPU without it was filed as K19, now [#78](https://github.com/KingoBoiii/DingoEngine/issues/78), and draws solid since v0.8.3.
- **Migration**: no API breaks, but two behaviours change. Several `DirectionalLightComponent`s now all light the scene (up to 4, each adding its own legacy `Ambient`), where before only the first counted; and 3D drawn on the shared renderer outside the `SceneRenderer`, without `Scene::SubmitLights`, is lit by the `Renderer3DParams` default light instead of the last scene's sun. The frozen scene-UBO prefix still carries only the first directional light, so a custom shader that wants the rest reads the full block. Two limits are filed as issues: lights can pop at the budget edge ([#75](https://github.com/KingoBoiii/DingoEngine/issues/75), formerly K16), and bright overlapping lights clip until v0.9's tone mapping ([#76](https://github.com/KingoBoiii/DingoEngine/issues/76), formerly K17).

**Example game**: [Candlewick](examples/Candlewick/) — a stealth crawl through a dark keep of four rooms
(the Gatehouse, the Great Hall, the Gallery and the Chapel), built so that every light in the scene is a
gameplay object rather than set dressing. The player carries one lantern whose radius *is* a burning
resource: it burns 1 oil a second, its range shrinks from 7 m to 2.5 m as the oil runs down, and flasks
and lit braziers refill it. Four wardens patrol with a lamp (a point light) and an eye (a spot light)
each, and see through that spot-light cone: the engine's `GetLightAttenuation` weighs the cone at three
points on the player, behind a line-of-sight ray (v0.5's ray casts), so the cone drawn on the floor is
the cone that catches you, and each eye's range is clamped to the wall it faces so a cone never reaches
through one. The lantern is the other half: a lit lantern (or standing in a sconce's or brazier's light)
makes a warden notice you from further away and walk over to investigate, but only the cone catches.
Snuffing the lantern with Q hides you from that and blinds you at once. Braziers with emissive cores
start cold, apart from the Gatehouse's: hold E (or A on a pad) for a second beside one with the lantern
lit and it kindles, becomes the room's main light, refills the lantern and saves your checkpoint. The
same hold at a lit brazier refills the lantern again (and relights it), which is the way out once the
oil and the flasks are gone.
Lighting the Chapel altar wins, and the End screen shows the time and how often you were caught. All
sound is synthesised by a script and positional (a crackling brazier, footsteps, a warden's alert), and
every control has a gamepad binding.

It stresses the light budget honestly — 58 local lights (49 static flames, the lantern, eight warden
lights) against the budget of 32 — and stays inside it on purpose: a game-side light LOD counts the
gameplay lights in view with the engine's own frustum test and fades decorative flames in and out to
fit, so the engine never has to drop a warden's cone while it still sees you. Launch
flags make each claim checkable: `--debug-cone` draws the tested cones and the sample points,
`--no-light-lod` shows the engine's own selection, `--light-budget=<16-32>` lowers the budget (16 is the 14 gameplay lights plus the LOD's headroom), and
`--room=1..4`, `--freeze`, `--overview`, `--oil=<0-100>` and `--spawn=<col>,<row>` make a frame
reproducible. It is *played* rather than looked at.

**Test**: the test app's new **Lighting Test** (`--test=light`), the first test of `Renderer3D`'s lighting. Its modes (`--lighting=default|lights|overbudget|materials`) cover the default light, orbiting point and spot lights, more lights than the budget, and lit materials — a roughness row, an emissive lamp holding a point light, a textured crate. `--entities` drives the same lights through ECS components and `--specular=off` gives a before/after on one frame. It also lists PASS/FAIL checks, among them the `GetLightAttenuation` weights. [DungeonCrawler3D](examples/DungeonCrawler3D/) gains an opt-in `--night` (a dim moon, a lantern above the hero, a point light per treasure) and `--seed=<n>`; its default look is unchanged.

## v0.7.1 — Transform Hierarchy
A point release that ships the first half of v0.8 early. Parent-child transforms pay off
immediately and need no skinning, as v0.8's own text said: they delete the per-part world maths
games write by hand and turn attach points into parenting. So they ship now, and v0.8 keeps
skinning, clips, blending and events.
- **Parenting** (3D and 2D): `Entity::SetParent(parent, keepWorldTransform = true)`, `RemoveParent`, `GetParent`, `GetChildCount`, `ForEachChild`, `GetChildren` and `FindChild(name, recursive)`. `Transform3DComponent` and `TransformComponent` become local to the parent. 3D reads and writes world values with `GetWorldTransform/Position/Rotation/Scale` and `SetWorldPosition/Rotation`. 2D has `GetWorldPosition2D/SetWorldPosition2D/GetWorldRotation2D/SetWorldRotation2D`: a 2D child's position turns with its parent's rotation, z and rotation add, and `Size` is not inherited. Cycles and parents in another scene are refused with an error. A root keeps its component's own values, so a scene without parents renders exactly as before.
- **Lifetime**: destroying an entity destroys its subtree, and duplicating one duplicates its subtree with the links.
- **Every reader on world values**: 3D meshes, 2D sprites, circles and text (at equal z a parent draws before its children), point and spot lights, the camera and audio sources and listeners all use world transforms.
- **Physics**:
  - Bodies are built from the world pose and world scale.
  - Dynamic and character-controller children are simulated in world space and write back the local transform that reproduces it.
  - Kinematic children follow their parent: they are moved before each step to where the parent will be after it.
  - Static children are placed once.
  - 2D does the same through the new `Physics2D::MoveKinematic` and `GetAngularVelocity`.
- **Cheap worlds**: every pass over many entities (rendering, lights, audio, the physics bake, write-back and kinematic follow) works out each world transform once, parents first, and keeps nothing past the pass. In a 10,110-entity stress scene, `RenderEntities3D` on a parented scene costs 1.04x the flat one in Release (1.57x before). A flat scene costs what it did on v0.7, within measurement noise.
- **DungeonCrawler3D's characters are parented rigs**: a root at the feet, a joint per hip and shoulder, and each part (and the sword) under its joint. The per-part world maths is gone, and the parts land where the old maths put them.
- **EchoVault's sentry eye** rides its sentry, and line of sight now starts at the eye. The old ray started inside the sentry's own box and was always blocked, so sentries never saw the player. They now detect the player.

**Test**: the test app's new **Hierarchy Test** (`--test=hierarchy`), 41 checks covering the API, reparenting, destroy and duplicate, world readers and the physics rules in 3D and 2D. Its modes are `--hierarchy=2d`, `probe2d` (a 2D draw-position probe), `stress` and `stressflat` (the 10k-entity timing pair).

**Known limit**: bodies in one hierarchy are not filtered against each other, so a parent's and a child's colliders can collide. Narrowed in v0.8: a kinematic child now ignores its ancestors' bodies; dynamic and static children still collide with them.

## v0.7.2 — Updating in the Background
A point release for a v0.7.0 regression, found while bumping the co-op game *Headstone* to v0.7.1.
v0.7.0 stopped rendering into a minimized window's (0,0) swap chain by skipping the whole frame,
`OnUpdate` included, with no way to opt out (known bug K20). A game that pumps its network or
simulation in `OnUpdate` froze while minimized, and exclusive fullscreen minimizes on every alt-tab.
In *Headstone*'s co-op over TCP, a minimized host dropped its client after the 5 s session timeout,
and a minimized client was dropped by the host.
- **`ApplicationParams::UpdateInBackground`** (and `Application::SetUpdateInBackground` at runtime) chooses what an app does while its window is minimized or unfocused:
  - **Off, the default: it pauses.** No `OnUpdate`, no rendering, and the paused time is left out of the deltas; audio keeps playing. An unfocused window shows its last frame. **Behaviour change**: v0.7.1 paused only while minimized and kept running while unfocused; a game that should keep running behind another window sets the flag.
  - **On: layers keep updating** with the real delta time, and asset loads carry on. An unfocused window renders as usual. A minimized one waits on window events between updates, aiming at 60 a second (Windows' default timer gives about 35, at under 1% of a core), and renders nothing: the new `Renderer::SkipFrame()` parks the render thread as `BeginFrame` does. Until the next `BeginFrame`, every `Renderer` upload, clear and draw, every `Renderer2D` and `Renderer3D` scene and `SceneRenderer::Render` is a no-op, so a game that renders from `OnUpdate` needs no guard. New queries: `Application::IsMinimized()` and `Renderer::IsFrameSkipped()`.
  - Either way every key and button edge reaches exactly one `OnUpdate`.
- **The test app no longer crashes when minimized** (K14): it skips the viewport resize while ImGui reports the panel with no area, which happens in the frame a minimize lands in. The test app opts in to `UpdateInBackground`.

**Test**: the test app's new **Background Test** (`--test=background`, `--update-in-background=off`, or the Properties checkbox). Minimize the window or click away, then come back, and it checks the stretch. With the flag on: updates kept coming (their rate and the longest delta), their delta times add up to the wall clock, and only minimized updates skipped rendering. With it off: no update ran, and neither of the first two deltas after the pause holds the paused time. In both modes, no key edge was lost or doubled. Run against an engine that pauses regardless of the flag, it fails.

**Known limit**: the first Vulkan frame after startup, or after a minimized stretch in which assets were uploaded, is not ordered after its swap-chain image acquire. It is harmless in practice and predates v0.7.2; filed as K21, now [#79](https://github.com/KingoBoiii/DingoEngine/issues/79), and fixed in v0.8.3.

## v0.8 — Animation & Character Fidelity
This one is a debt the roadmap has carried since v0.4.2. That milestone gave DungeonCrawler3D's hero
a body instead of a sphere, and admitted in the same breath that a real skeletal-animation system
"remains future engine work, slated to land with the character fidelity push of v0.5+" — a promise
v0.5, v0.5.1, v0.6 and v0.7 have all walked past. In the meantime the workaround hardened into the
house style: `Model` loads flat submeshes with baked node transforms and **no bone data at all**, so
every animated character in every project is a *pile of entities* — seven part-entities for the
DungeonCrawler3D hero, 13–24 per character in the external dungeon crawler — posed part by part in
game code every frame, against pivot offsets reverse-engineered out of the model exporter. v0.7.1
gave those parts parents; v0.8 replaces the pile with a skinned mesh that plays real animation.

- **Transform hierarchy**: shipped early as [v0.7.1](#v071--transform-hierarchy).
- **Skinned meshes**: the model loader reworked past static-only — bone hierarchies, vertex weights
  and inverse-bind matrices read from glTF/FBX, with skinning done on the GPU via a joint-matrix
  palette. This is the loader change v0.6 makes affordable rather than painful: rigs become
  `AssetManager`-owned, UUID-handled, hot-reloadable assets like everything else, instead of a
  directory of part OBJs and a generator script.
- **Clips, blending & animation events**: animation clips as assets, an `AnimatorComponent` that
  plays, loops and cross-fades them, and enough of a blend tree for what games actually need — idle
  ↔ walk ↔ run driven by a speed parameter, an upper-body action layered over locomotion, and a
  one-shot that returns to whatever was playing underneath. Plus **events on the timeline** (footstep
  here, hitbox live from here to here), so a swing's damage window comes from the animation instead of
  a hand-tuned timer that drifts every time the art changes.

**Status**: released as v0.8.0 on 2026-10-05. The engine work (P4–P12 of
`.claude/plans/done/2026-10-01-v0.8-animation-plan.md`, reviewed in `.claude/reviews/2026-10-03-v0.8.0-review.md`)
and the example game, *Marionette* (P13, M0–M6, closed by a milestone review in
`.claude/reviews/2026-10-04-marionette-review.md`), shipped together. Built:
- **Skinned models**: `Model::LoadFromFile` reads skeletons, skin weights and clips from glTF and FBX, including clip libraries (clips without meshes). Static models load exactly as before.
- **GPU skinning** on Vulkan, D3D11 and D3D12: `SkinnedMeshRendererComponent`, or `Renderer3D::SubmitSkinnedMesh` outside a scene. A model's joint palette uploads once a frame, for up to 64 models by default (256 at most), at up to 128 joints a draw. A custom shader can skin through `DE_SKINNED` and a `SkinData` block.
- **The animator**: cross-fades, `Blend1D` on a float parameter with the clips kept in step, masked layers (an upper body over locomotion), one-shots that return to what they interrupted, and retargeting by joint name. It runs standalone or as an `AnimatorComponent`.
- **Timeline events**: instants and ranges, written in code or in a `.events` file beside the model, delivered to `ScriptableEntity::OnAnimationEvent` or polled. Only the clip a layer shows fires, so a blend never doubles a footstep.
- **Joint sockets**: `SetParent(character, "b_RightHand")` hangs a sword on a hand. A kinematic child now ignores its ancestors' bodies, which narrows v0.7.1's known limit.
- **Model hot-reload in place**: a saved model, or its `.events` file, reloads into the same objects, so the game's pointers stay valid.
- **Debugging**: the **F7** Animation tab (every animator's layers and states, the last 20 events), skinning stats in **F4**, and a skeleton overlay in the test app.
- **A retargeting fix found by Marionette**: KayKit's clips key a still translation on `root`, which made `root` the "root-most animated joint", so every retargeted clip lost its hips' motion. Retargeting now counts a translation track only when it leaves the source joint's rest offset (`a81727f`).

**Test**: the test app's **Animation Test** (`--test=anim`): 78 checks in its default `bind` mode across loading, skinning, the animator, blending, events, sockets and hot-reload, on all three backends. Its modes are `--anim=bind|bindstatic|pose|clip|blend|layers|events|crowd`, with `--anim-skeleton` and `--anim-reload`. Guide: [docs/animation.md](docs/animation.md).

**Not in v0.8**: root motion, IK, additive layers and state machines as assets, and skinned shadows (v0.9).

**Example game**: [Marionette](examples/Marionette/) — a one-arena melee duel against three opponents
in a row (the Recruit, the Veteran, the Champion), each faster and smarter than the last, built so that
no combat timing lives in game code at all. The `.events` files beside the clips hold the whole combat
design: `windup` (the telegraph the AI reads), `hitbox` (the swing's active frames), `combo` (where a
second press chains), `dash`, `iframes` and `parry`, plus `step_l` / `step_r` for positional
footsteps. Swords and shields hang on hand sockets, and the hit and hurt spheres are socketed
entities too, so the spheres `--debug-hitbox` draws are the ones tested. Locomotion is a `Blend1D` on
one `Move` parameter; a block is a layer masked from the spine up, so a fighter walks and blocks at
once; attacks, dodges and hit reactions are one-shots. One `Fighter` class serves the player and the
AI, and the AI sees the opponent through a reaction delay, so a tier-3 parry depends on reading the
wind-up in time. Four characters (the Knight, the Barbarian and two skeletons) play the same five
KayKit clip libraries, retargeted by joint name; the free packs share one body, so they differ by
weapon, pace and uniform scale rather than limb length. Edit a `hitbox` range in a saved `.events`
file while the game runs (`--hot-reload`, or `--live-edit-demo`, which does it after ten seconds)
and the next swing changes. If the animation is wrong the fight is wrong — which is precisely the
pressure this milestone needs to be tested under.

Its flags make runs checkable: `--check` (asset, movement, combat and AI checks, read from the log),
`--drive=duel|ramp|circle|strafe|wall` (scripted input), `--autoplay` and `--tournament=N` (seeded
AI-vs-AI bouts), `--freeze --pose=<clip>@<s>` with `--debug-hitbox` (a frozen frame), and
`--fixed-dt=<s>` for repeatable runs. Marionette also found six engine gaps, filed as issues
[#99](https://github.com/KingoBoiii/DingoEngine/issues/99)–[#104](https://github.com/KingoBoiii/DingoEngine/issues/104).

## v0.8.1 — Winding and Culling
A point release for two bugs found by *Headstone*, whose custom night material started culling back
faces. No custom `Material` could cull an engine mesh correctly: `CullMode::Back`, the default,
drew boxes and every loaded model inside out, and the one workaround, `CullMode::Front`, read like
the opposite of what it did.
- **`Material` passes `MaterialParams::FrontCounterClockwise` to its pipeline** ([#68](https://github.com/KingoBoiii/DingoEngine/issues/68)). It used to drop the flag, so every material treated clockwise triangles as front faces.
- **`Mesh::CreateSphere` is wound counter-clockwise seen from outside** ([#69](https://github.com/KingoBoiii/DingoEngine/issues/69)), like `CreateBox` and loaded models. A sphere used as a triangle-mesh collider is now solid from outside.
- **`MaterialParams::FrontCounterClockwise` defaults to `true`**, so a plain `MaterialParams()` culls back faces correctly on Vulkan, D3D11 and D3D12. **Behaviour change**: code that culled with `CullMode::Front` to work around #68 should switch to `CullMode::Back`. Lit materials still draw both faces.
- `PipelineParams::SetFrontCounterClockwise` joins the other pipeline setters.

**Test**: the Mesh 3D Test checks at start that `CreateBox` and `CreateSphere` (at three detail levels) wind every triangle outward, and takes `--mesh=box|sphere` and `--mesh-angle=<deg>`. The Model 3D Test's models, which used to draw inside out, now show their outside.

## v0.8.2 — Start-up Without a GPU
A point release for two start-up failures found on a Hyper-V VM with no GPU, whose only Direct3D
adapter is WARP (Windows' software rasterizer, "Microsoft Basic Render Driver") and which has no
Vulkan driver. DirectX 11 already ran there, because it takes the default adapter. Checking what
that machine drew turned up a third bug, in blending, which every machine has.
- **DirectX 12 falls back to WARP** when no hardware adapter supports feature level 12_0, logs a warning, and reports the adapter as `AdapterDeviceType::Software`. It used to skip every software adapter and assert `No suitable DirectX 12 GPU found.` Hardware selection is unchanged.
- **Vulkan reports a missing driver instead of crashing.** With required instance extensions or layers missing, start-up printed them to stdout and then crashed on a null instance. They now go to the engine log, and start-up stops with a `DE_CORE_VERIFY`, as a failed device selection already did.
- **Translucent draws keep a render target's alpha.** Every pipeline wrote the destination alpha as the source's, so text, a half-transparent quad or an anti-aliased edge left the pixel under it as transparent as itself. A window never shows its swap chain's alpha, but a framebuffer composited afterwards does: the test framework's viewport let the panel behind it through as a dark box around every glyph. The alpha now composites like the colour (`a = src + dst·(1 − src)`), and colours are unchanged.

WARP renders on the CPU: enough to run the test framework, not to measure anything.

**Test**: none new. On the VM, the test framework starts on DX12 and its Lighting, Renderer3D Batch, Mesh 3D and Animation checks pass; `--graphics=vulkan` shows the assert dialog naming the missing extension. The Text Test's glyphs lose their boxes and the Color Quad Test's 50% white quad is half white over the clear colour instead of grey, while the 3D tests and SpaceInvaders' menu are pixel-identical.

## v0.8.3 — Bug Sweep and Headstone Requests
A point release that closes all nine open GitHub issues labelled `bug`: six carried over from the
known-bug list (K18, K19 and K21 from the v0.7 reviews, K22–K24 from the v0.8 one), one found by
AddressSanitizer on Linux and two found by *Headstone*. It also takes five of *Headstone*'s
feature requests, listed after the fixes.
- **A texture created at a freed texture's address is noticed** ([#77](https://github.com/KingoBoiii/DingoEngine/issues/77), K18). Every texture now draws its generation from one shared counter, so a material's cached render pass, which compares generations at bind time, binds the new texture instead of drawing the old image. Clearing the slot first is no longer needed for textures; samplers are still told apart by pointer.
- **Wireframe falls back to solid on a GPU that can't draw lines** ([#78](https://github.com/KingoBoiii/DingoEngine/issues/78), K19). `GraphicsContext::SupportsWireframe()` reports whether Vulkan's `fillModeNonSolid` was enabled. Without it, a `FillMode::Wireframe` pipeline is built solid, with a one-time warning, instead of in a line mode the device never enabled.
- **A Vulkan frame waits for its own swap-chain image** ([#79](https://github.com/KingoBoiii/DingoEngine/issues/79), K21). The acquire's semaphore wait is queued just before the frame's command list executes. Before, it was queued at the acquire, so whatever was submitted in between took it: assets loaded in `OnAttach`, async loads, `DirectUpload` buffers, ImGui viewports. After a minimized stretch, `BeginFrame` applies the pending resize and acquires an image before anything records, and skips the frame if it still gets none. `SwapChain` gains `IsImageAcquired()` and `QueueImageWait()`, which do nothing on D3D11 and D3D12.
- **Binding an animator to another skeleton ends its open ranges** ([#80](https://github.com/KingoBoiii/DingoEngine/issues/80), K22). Each sends its `RangeEnd` at the next `Update`, as a seek would, with a null `Clip` because the old model may be gone. A hitbox shut on `RangeEnd` no longer stays open when an entity's model changes.
- **A disabled `AnimatorComponent` reports no events** ([#81](https://github.com/KingoBoiii/DingoEngine/issues/81), K23). Before, its animator reported the events of the frame it stopped on, every frame. The scene empties the list with the new `Animator::ClearEventsThisFrame()`.
- **A layer at weight 0 freezes the right pose** ([#82](https://github.com/KingoBoiii/DingoEngine/issues/82), K24). A fifth state on a hidden layer froze the last pose the layer had shown, or the rest pose, rather than the mix its four states had reached meanwhile. The layer's pose is now worked out when a freeze needs it.
- **The ImGui index upload stays inside its buffers** ([#86](https://github.com/KingoBoiii/DingoEngine/issues/86)). NVRHI rounds a small Vulkan buffer write up to a multiple of 4 bytes, so an odd count of 16-bit indices read 2 bytes past the host copy, which stopped every AddressSanitizer run. The copy and the GPU buffer are now padded to an even count.
- **Every small Vulkan buffer upload stays inside its buffers** (found reviewing #86). `GraphicsBuffer` uploads had the same hazard: an odd count of 16-bit indices, or any upload whose size isn't a multiple of 4, read past the caller's data and could write past the end of the buffer. On Vulkan, non-volatile buffers are now allocated rounded up to 4 bytes, and an upload of such a size is padded before NVRHI sees it. Volatile buffers, D3D11 and D3D12 are unchanged.
- **`AudioAttenuationModel::None` means no distance falloff** ([#96](https://github.com/KingoBoiii/DingoEngine/issues/96)). It mapped to miniaudio's own "none", which bypasses the spatializer, so the sound played centred, at full level whatever its volume. It is now an inverse model with no rolloff: full gain at any distance, still panned, with the volume applied.
- **`Window::GetAspectRatio` keeps the last aspect while minimized** ([#97](https://github.com/KingoBoiii/DingoEngine/issues/97)). It divided by the minimized window's zero height, which a game updating in the background read as NaN.

The requests:
- **Text turns** ([#93](https://github.com/KingoBoiii/DingoEngine/issues/93)). `TextParameters::Rotation` turns a string about its position (the middle of its first line's baseline when `Centered`), and a scene passes a text entity's world rotation through instead of dropping it.
- **Text keeps its z** ([#94](https://github.com/KingoBoiii/DingoEngine/issues/94)). A scene draws sprites, circles and text as one stream sorted by world z, so a panel can cover a label; before, every circle drew above every sprite and every text above both. At equal z it keeps the old order (sprites, then circles, then text), so a scene only looks different where text or a circle sat below what it overlaps. `Renderer2D::Flush()` draws what has been submitted so far, which the scene calls between kinds. Candlewick, Marionette and AngryBirds put their HUD text above their fades and flying bodies to keep their look; DungeonCrawler's gems now lie under the characters walking over them, as their z always said.
- **A scene renders into a texture** ([#89](https://github.com/KingoBoiii/DingoEngine/issues/89)). `SceneRenderer::Render(scene, target)` renders into a `Framebuffer` (RGBA8 with depth, like the window's), and the projections take the aspect of whatever is drawn into, the current render target included (they used to take the window's). `Framebuffer::GetWidth`/`GetHeight` read the size from creation on; they read 0 until the first resize. Renderer2D's camera buffer, like Renderer3D's scene buffer, now holds 32 scenes a frame on Vulkan (`k_MaxScenesPerFrame`), not 8.
- **Textures read back and save as PNGs** ([#90](https://github.com/KingoBoiii/DingoEngine/issues/90)). `FileSystem::WriteImage` writes PNG, BMP, TGA or JPEG through `stb_image_write` (now in `vendor/stb`). `Texture::ReadPixels` copies an RGBA8 texture back to the CPU: inside a frame the copy follows what the frame has recorded and the pixels arrive at the start of the next frame; from `OnAttach` or a minimized frame at once; between frames, at the next frame's start. `Texture::SaveToFile` writes one the right way up.
- **Gamepad rumble** ([#88](https://github.com/KingoBoiii/DingoEngine/issues/88)). `Input::SetGamepadRumble(low, high, seconds)`, `StopGamepadRumble` and `IsGamepadRumbleSupported`, on XInput pads under Windows; elsewhere it does nothing and reports so. GLFW's gamepads are input only, so the engine pairs each GLFW joystick with its XInput slot the way GLFW assigns them, and stops a rumble on time even while the app is paused.

**Test**: new checks in the Animation Test (a hidden layer's freeze, a disabled animator's events, and the range ends of a rebind, on a bare animator and in a scene; all four fail on v0.8.2), the Background Test (the aspect ratio while minimized), and the Asset Manager Test (no texture loaded after an `Unload` shares a generation with the freed one). The new **Render Target Test** (`--test=target`) crossfades two 3D scenes rendered into textures, and reads back a 2D probe scene rendered into a square framebuffer to check that its projection takes the framebuffer's aspect, that row 0 is its top, that text under a sprite with a higher z is hidden, that rotated text turns, and that the PNGs it saves hold the pixels read back; with v0.8.2's scene rendering the aspect, z-order and rotation checks fail. Rumble was not tried on a pad: the machine has none. The Vulkan changes (#78, #79, #86, the buffer padding) were reviewed but not run: the machine they were made on has no Vulkan driver. #78's fallback was checked on DX11 by forcing it, and the buffer padding by forcing every upload through it, which left the Mesh 3D and Model 3D frames pixel-identical.

## v0.9 — Shadows, Post-processing & VFX
**Status**: released as v0.9.0 on 2026-10-08 (PR #106). The engine work (P1–P12 of
`.claude/plans/done/2026-10-06-v0.9-shadows-post-vfx-plan.md`, whose "As built" notes override the design
below, reviewed in `.claude/reviews/2026-10-08-v0.9.0-review.md`), the *Candlewick* upgrade (P14,
`.claude/plans/done/2026-10-08-candlewick-v0.9-plan.md`) and the *Marionette* upgrade (P15,
`.claude/plans/done/2026-10-08-marionette-v0.9-plan.md`) shipped together, verified on Vulkan, DX11 and
DX12 (the plan's §9 "GPU verification"). What it adds:

- **Profiling**: Tracy (not Optick) behind premake's `--profile`, `DE_PROFILE_*` zones, always-on GPU
  pass timers and an F8 Profiler tab ([docs/profiling.md](docs/profiling.md)).
- **Shadows**: cascaded shadow maps for the first casting directional light, and shadows for up to 8
  (at most 16) casting point and spot lights in one atlas, skinned casters, `ShadowCasting` per mesh
  (`ShadowsOnly` for cut-away walls), and **shadow probes**: `Scene::GetLightVisibility` answers "is
  this point in that light's shadow" with the renderer's own lookup, a frame or two late
  ([docs/shadows.md](docs/shadows.md)).
- **The post chain**: an HDR scene target per camera (`PostProcessComponent`), tone mapping (`Soft`,
  the default, leaves everything below 0.8 untouched; ACES; Khronos Neutral), dual-filter bloom and
  SAO ambient occlusion ([docs/post-processing.md](docs/post-processing.md)). #76 is closed.
- **GPU particles**: compute-simulated emitters (`ParticleEffectParams`, `ParticleEmitterComponent`),
  soft particles through the post chain, particles fired from animation events
  (`ParticleEventComponent`), and a live effect editor in F4 that prints the effect's code
  ([docs/particles.md](docs/particles.md)); under them, compute shaders and storage buffers
  ([docs/compute.md](docs/compute.md)).
- **The light budget's fade band** (#75): opt-in, `Renderer3DCapabilities::LightBudgetFade`.

**Migration**: no API breaks, and every feature is off until a game asks for it, so an existing game
renders as before. Behaviour notes: a `Framebuffer` resize keeps its attachment `Texture`s (it used to
replace them, which left anything holding `GetAttachment(0)` dangling); `PostProcessStack::Begin`
needs the projection for AO (`Begin(settings, projection)`, which the `SceneRenderer` passes);
`ParticleEffect` is not copyable.

The visual milestone — and the first one that inherits its dependencies instead of inventing them.
v0.7 gives it lights worth casting shadows from, v0.5's emissive channel and v0.7's light budget give
bloom something bright to bleed, and v0.8 gives it animation timelines to hang effects on. It stays
deliberately about **what the frame looks like**; the renderer throughput work that the old
"& Performance" title implied — and never actually scheduled — moves to v1.0.

- **Shadows**: cascaded shadow maps for the directional light, plus shadow casting for a bounded
  subset of v0.7's point/spot budget (omnidirectional shadows are the expensive kind, so the cap *is*
  the design). This is also where lighting stops being decoration: in a game built on light,
  occlusion is gameplay.
- **A post-processing stack**: bloom, tone mapping and SSAO/GTAO, run as a real chain over the scene
  target rather than as one-off effects. Tone mapping isn't cosmetic here — v0.7 lets N lights sum
  past 1.0, so the choice is mapping that range or clipping it, and today the engine clips
  ([#76](https://github.com/KingoBoiii/DingoEngine/issues/76), formerly K17).
- **GPU particles**: an emitter/particle system on the GPU, driven from ECS components, with spawn
  hooks on v0.8's animation timeline so a spell's burst comes from the clip instead of a timer.
- **Profiling integration** (Optick or Tracy), so each new pass can be measured as it lands rather
  than audited afterwards.

**Example**: a visual *and gameplay* upgrade pass over *Candlewick* (v0.7) — the same keep, now with
shadow-casting lanterns, so geometry throws shadows you can hide in and a warden's vision cone is
broken by cover; braziers bloom and their flames become particles. Adding shadows to a stealth game
about light doesn't merely make it prettier, it changes what the player can *do* — the honest test of
whether the feature is real. *Marionette* (v0.8) takes the particle half, with impact and footfall
VFX fired straight from animation events.

## v0.9.1 — Linux, Asset Packing and Headstone Requests
**Status**: released on 2026-10-13 (PR #179 → `1cc5e94`).

A point release that gathers everything merged since v0.9.0: Linux support, asset packing, the rest of
*Headstone*'s requests and every bug filed meanwhile. No API breaks; each new feature is off until a
game asks for it.
- **Linux** (PR [#107](https://github.com/KingoBoiii/DingoEngine/pull/107)). The engine, the test
  framework and every example build with GCC 13+ and run on Vulkan under X11
  ([LINUX-SUPPORT.md](LINUX-SUPPORT.md)). Master's CI builds and smoke-tests Debug, Release and
  Distribution on Linux, and the release ships Linux archives beside the Windows zips. Apps no longer hang on close
  under Xvfb ([#169](https://github.com/KingoBoiii/DingoEngine/issues/169)), and the games and tests
  turn paths into text as UTF-8 ([#172](https://github.com/KingoBoiii/DingoEngine/issues/172)).
- **Asset packing** (PR [#167](https://github.com/KingoBoiii/DingoEngine/pull/167)). A shipped game
  carries one encrypted, compressed `<Game>.dpak` beside its executable instead of a loose `assets/`
  folder, read through a virtual file system and built by the `DingoPack` tool
  ([docs/distribution.md](docs/distribution.md)). Every example ships this way.
- ***Headstone*'s requests** (PRs [#110](https://github.com/KingoBoiii/DingoEngine/pull/110),
  [#149](https://github.com/KingoBoiii/DingoEngine/pull/149),
  [#171](https://github.com/KingoBoiii/DingoEngine/pull/171)): runtime VSync (#87), translucent 3D
  materials (#91), fog in the lit shader (#92), and per camera through its own `FogComponent` (#168),
  audio buses (#95), physics sensors, cast filters and a body-to-entity lookup (#102), character
  controllers that collide with each other (#101), clip-only loads of a clip library (#100), textures
  embedded in a GLB (#99), animation event payloads (#103), root motion (#104), per-light shadow caster
  groups (#137), and a reparent that keeps a sheared world transform (#83).
- **Bug fixes** (PRs [#148](https://github.com/KingoBoiii/DingoEngine/pull/148),
  [#165](https://github.com/KingoBoiii/DingoEngine/pull/165)): a default graphics API (#109),
  Renderer2D pipelines built for the target's format (#144), barriers after rewriting a bound vertex or
  index buffer (#145) and after a mid-frame texture upload (#154), closed translucent meshes that no
  longer blend their back faces over the front (#150), and fog that ignores AO (#151) and respects the
  blend mode (#152).
- **The *Headstone* review follow-ups** (PR [#166](https://github.com/KingoBoiii/DingoEngine/pull/166),
  #153, #155–#160, #163, #164): translucent geometry is copied and uploaded once, the skin buffer is
  sized for the real budget, `FogComponent` holds a `Fog` instead of repeating its fields, and three
  test probes now catch what they claim to.

**Test**: each PR was tested as it merged (its body says how), and master's Windows and Linux CI, with
the Linux smoke test, runs on the release's merge commit before it is tagged.

## v1.0.0 — Stability, Performance & Polish
**Status**: released on 2026-10-21 (straight to master → `4145806f`, no release PR).

The first release with a stable API. It absorbed the renderer throughput work that v0.9's "Advanced
Rendering & Performance" implied but never scheduled, and it is the last release allowed to break the
API: from 1.0.0 [versioning](docs/versioning.md) applies. The plan is
`.claude/plans/done/2026-10-08-v1.0-plan.md` (P1–P12; its §9 "As built" notes override the design), built on
`feat/v1` in PR [#147](https://github.com/KingoBoiii/DingoEngine/pull/147) and the PRs after it.
[docs/migrating-to-1.0.md](docs/migrating-to-1.0.md) lists every break.

- **Renderer throughput** (P2–P6, PR [#147](https://github.com/KingoBoiii/DingoEngine/pull/147)).
  v0.9's `Renderer3D` CPU-transformed every submitted vertex every frame, so the vertex count was the
  frame budget. Now: **culling** by frustum and distance (retained submission, an upload arena),
  **GPU instancing** for meshes repeated 8 or more times (budget 512 draws a frame), **static
  geometry** (`MeshRendererComponent::Static`, baked once into a `StaticBatch`), a **skin palette
  arena** with `MaxSkinnedInstances` 1024 (up to 4096) and `AnimatorComponent::CullingMode`, and
  per-mesh **surface overrides** (`MeshRendererComponent::SetSurface`) so emissive and roughness no
  longer cost a material each. On llvmpipe (Release, [docs/performance.md](docs/performance.md)):
  culling takes `mixed` (10,000 meshes, ~90% out of view) from 20.9 to 5.8 ms, instancing takes `repeat`
  (10,000 copies of five props) from 11.6 to 3.7 ms, and static geometry takes `mixed` from 4.2 to 1.7 ms.
  On the RX 7900 XTX (Release, median of 3), `mixed` render CPU is 1.48 / 1.46 / 1.47 ms on Vulkan /
  DX11 / DX12 against 5.72 ms in v0.9.0, and `repeat` is 1.61 / 1.62 / 1.65 ms against 7.48 ms. The
  targets (0.5 and 0.3 ms) were missed and the owner accepted that for 1.0
  ([#231](https://github.com/KingoBoiii/DingoEngine/issues/231)).
- **Perf PRs after #147**, all part of #231: a bit-exact `precise` projection
  ([#271](https://github.com/KingoBoiii/DingoEngine/pull/271)), SSE bounds and frustum tests
  ([#280](https://github.com/KingoBoiii/DingoEngine/pull/280)), `ENTT_DISABLE_ASSERT` in Release and
  Distribution ([#282](https://github.com/KingoBoiii/DingoEngine/pull/282)), reuse of unchanged
  entities' matrices and bounds ([#283](https://github.com/KingoBoiii/DingoEngine/pull/283)), a
  hand-written walk of the mesh view ([#284](https://github.com/KingoBoiii/DingoEngine/pull/284)), an
  inline last-key check ([#286](https://github.com/KingoBoiii/DingoEngine/pull/286)) and an inline point
  transform ([#287](https://github.com/KingoBoiii/DingoEngine/pull/287)). The instanced draw base moved
  to a push constant ([#270](https://github.com/KingoBoiii/DingoEngine/pull/270), closes
  [#201](https://github.com/KingoBoiii/DingoEngine/issues/201)).
- **Stability** (P7). Per-user logs (five runs kept), a crash handler (a backtrace on Linux, a minidump
  on Windows), `FatalError`, the `Dingo-UnitTests` doctest app (174 cases as of
  [#291](https://github.com/KingoBoiii/DingoEngine/pull/291)) and `GraphicsAPI::Headless` without a
  window or GPU ([#246](https://github.com/KingoBoiii/DingoEngine/pull/246),
  [#263](https://github.com/KingoBoiii/DingoEngine/pull/263),
  [#262](https://github.com/KingoBoiii/DingoEngine/pull/262)). Distribution builds define `NDEBUG` and
  optimise every vendor library ([#291](https://github.com/KingoBoiii/DingoEngine/pull/291),
  [#292](https://github.com/KingoBoiii/DingoEngine/pull/292)). The smoke tests also crash the render thread, the asset worker and Jolt's workers on purpose, so a lost crash hook on an engine thread turns CI red ([#294](https://github.com/KingoBoiii/DingoEngine/pull/294), closes [#217](https://github.com/KingoBoiii/DingoEngine/issues/217)).
- **Shipping** (P8, P10). `SaveData`, `SaveSlots` and `Settings`; borderless and exclusive fullscreen
  with `Window::GetDisplayModes()`; engine-owned launch flags `--graphics`, `--window` and `--no-vsync`
  ([#254](https://github.com/KingoBoiii/DingoEngine/pull/254)); `THIRD-PARTY-NOTICES.md` (39
  components); the Inter font in place of Arial; `exeMetadata` for an executable's name, icon and version
  resource ([docs/shipping.md](docs/shipping.md)); push constants for user materials and compute passes
  ([#262](https://github.com/KingoBoiii/DingoEngine/pull/262)).
- **DingoUI, a game UI framework**
  ([#256](https://github.com/KingoBoiii/DingoEngine/pull/256), closes
  [#98](https://github.com/KingoBoiii/DingoEngine/issues/98); [docs/game-ui.md](docs/game-ui.md)).
  `Dingo::UI` is an ImGui facade for debug panels, so games used to build their HUDs from sprites and
  text by hand. `DingoUI` is an immediate-mode API (`DingoUI::Button("Play")`) with flexbox-style layout
  anchored to the screen, keyboard and gamepad focus navigation, world-space roots, 9-slice styles and
  themes, tweens and root transitions, and clicks the UI takes kept from the game
  (`ImGuiParams::BlockGameInput`). It draws a frame in one draw call. *Marionette*'s HUD and, in
  [#263](https://github.com/KingoBoiii/DingoEngine/pull/263), *Candlewick*'s moved onto it. Plan:
  `.claude/plans/done/2026-10-08-v1.0-game-ui-plan.md`; review:
  `.claude/reviews/2026-10-14-dingoui-review.md`. ImGui stays the debug UI.
- **The API pass, versioning and conventions** (P9). 50 findings: 37 changed, 4 deprecated, 9 kept.
  [docs/versioning.md](docs/versioning.md) sets SemVer from 1.0.0 and
  [docs/conventions.md](docs/conventions.md) the lifetime rule (a factory returns a ready object or
  `nullptr`, `delete` frees everything, `Dingo::Internal` is not public). New: `Entity::SetActive`,
  `ScriptableEntity::OnFixedUpdate`. Sharp edges on invalid input were fixed in
  [#233](https://github.com/KingoBoiii/DingoEngine/pull/233).
- **Docs and the Doxygen reference** (P11). A line on every public declaration, built with
  `doxygen docs/Doxyfile` to 0 warnings and published to GitHub Pages from master by the `API reference`
  workflow. New guides: [performance](docs/performance.md), [shipping](docs/shipping.md),
  [saves and settings](docs/saves-and-settings.md), [game UI](docs/game-ui.md) and
  [migrating to 1.0](docs/migrating-to-1.0.md). The v1.0 review (38 findings, 0 Critical, 2 High, 6
  Medium, 30 Low) was fixed in
  [#187](https://github.com/KingoBoiii/DingoEngine/pull/187),
  [#250](https://github.com/KingoBoiii/DingoEngine/pull/250),
  [#253](https://github.com/KingoBoiii/DingoEngine/pull/253),
  [#255](https://github.com/KingoBoiii/DingoEngine/pull/255) and
  [#262](https://github.com/KingoBoiii/DingoEngine/pull/262).
- ***Headstone*'s requests**: streaming PCM pushed at runtime
  ([#218](https://github.com/KingoBoiii/DingoEngine/issues/218),
  [#222](https://github.com/KingoBoiii/DingoEngine/pull/222)) and standard launch flags
  ([#237](https://github.com/KingoBoiii/DingoEngine/issues/237),
  [#254](https://github.com/KingoBoiii/DingoEngine/pull/254)).
- **Bug fixes**: a stale body handle, a viewport swap-chain leak, a pending acquire, clear alpha and
  duplicate UUIDs ([#187](https://github.com/KingoBoiii/DingoEngine/pull/187)); saves, window restore
  size, empty meshes and the `SkinData` budget
  ([#250](https://github.com/KingoBoiii/DingoEngine/pull/250)); logs, crash boxes, Windows paths and the
  user-data folder ([#253](https://github.com/KingoBoiii/DingoEngine/pull/253)); material passes keyed
  on texture and sampler ids ([#230](https://github.com/KingoBoiii/DingoEngine/pull/230),
  [#234](https://github.com/KingoBoiii/DingoEngine/pull/234)); D3D12 depth clear values
  ([#264](https://github.com/KingoBoiii/DingoEngine/pull/264)); upside-down model and sphere textures
  ([#272](https://github.com/KingoBoiii/DingoEngine/issues/272),
  [#278](https://github.com/KingoBoiii/DingoEngine/pull/278)); the throughput check's one-pixel flakes
  ([#285](https://github.com/KingoBoiii/DingoEngine/pull/285)).
- **Asset packing** (shipped early, in v0.9.1; plan `.claude/plans/done/2026-10-11-asset-packing-plan.md`):
  a shipped game carries one encrypted, compressed `<Game>.dpak` beside its executable instead of a
  loose `assets/` folder. Every engine file read goes through a virtual file system (assimp and
  miniaudio included), the package is mounted in memory at start-up with the game's embedded key,
  and the `DingoPack` tool and `AssetManager::Package`/`Unpackage` build and open packages. The
  release workflow and the Linux packaging ship every example this way. Deterrence, not
  protection: [docs/distribution.md](docs/distribution.md) has the threat model.

Doing this last was deliberate: optimising a renderer is measurement work, and by v1.0 there was
finally a full frame to measure — lights, skinned characters, shadows and a post chain all present —
instead of a moving target.

**Full game release**: *Hearthvale*
([#261](https://github.com/KingoBoiii/DingoEngine/pull/261), `examples/Hearthvale`), a cozy
builder/farm sim that replaced *Dungeon Crawler* as the 1.0 release game on 2026-10-08. You build up a
valley of fences, crops and houses, then tend it day by day. That makes it the capstone stress test for
the engine: thousands of placed objects for culling, instancing and static batching; the heaviest saves
and game UI of any example (everything is drawn through DingoUI); the day/night sun and lanterns of v0.7
and v0.9; and animated villagers and animals from v0.8. It is meant for itch.io, with Steam as a stretch
goal; the release workflow does not upload there. The plan is `.claude/plans/done/2026-10-08-v1.0-plan.md`
(§6) and the game's own is `.claude/plans/done/2026-10-08-hearthvale-plan.md`; the game was marked complete on
2026-10-20. Its README holds the how-to-play, flags and licences, and its review is
`.claude/reviews/2026-10-15-hearthvale-review.md`.

**Known issues shipped open**:
[#186](https://github.com/KingoBoiii/DingoEngine/issues/186) (an intermittent Linux Release hang on close
in Color Quad), [#225](https://github.com/KingoBoiii/DingoEngine/issues/225) (a Δ1 speckle on D3D lit
surfaces against v0.9.0, accepted),
[#226](https://github.com/KingoBoiii/DingoEngine/issues/226) and
[#232](https://github.com/KingoBoiii/DingoEngine/issues/232) (*Marionette*'s render CPU measured 6–9%
above v0.9.0, to re-time on a quiet machine),
[#239](https://github.com/KingoBoiii/DingoEngine/issues/239) (the soak script does not judge
*Marionette*'s memory growth) and
[#247](https://github.com/KingoBoiii/DingoEngine/issues/247) (the run on real Linux hardware,
[L26](LINUX-SUPPORT.md#l26), is deferred past 1.0).

**Test**: the cloud sessions ran Linux, GCC, Debug, on Mesa llvmpipe under Xvfb. The owner ran the
sign-off (`4faaaf0`), step 3 (`5f8b7c5`), a 20-minute soak (`b53f300`) and a 60-minute soak (`c4d4875`)
on Windows 11 with an RX 7900 XTX, on Vulkan, DX11 and DX12; each passed. Most later PRs carry an owner
run on all three backends with validation (Vulkan) and the debug layer (DX11, DX12), Debug unless the
PR says Release or Distribution. No GPU run is recorded for
[#222](https://github.com/KingoBoiii/DingoEngine/pull/222),
[#230](https://github.com/KingoBoiii/DingoEngine/pull/230),
[#246](https://github.com/KingoBoiii/DingoEngine/pull/246),
[#243](https://github.com/KingoBoiii/DingoEngine/pull/243),
[#255](https://github.com/KingoBoiii/DingoEngine/pull/255),
[#259](https://github.com/KingoBoiii/DingoEngine/pull/259),
[#260](https://github.com/KingoBoiii/DingoEngine/pull/260),
[#275](https://github.com/KingoBoiii/DingoEngine/pull/275),
[#289](https://github.com/KingoBoiii/DingoEngine/pull/289),
[#293](https://github.com/KingoBoiii/DingoEngine/pull/293) or
[#241](https://github.com/KingoBoiii/DingoEngine/pull/241); the master merges were checked on DX11 and
DX12 in Release, not Vulkan. *Hearthvale*'s Release `--layout=demo` frame time, 500 buildables, sun
stepping, night light budget, gamepad, audio and a packed run were not checked on a GPU. Linux has not
run on real hardware.

## v1.1.0 — Joints, Ragdolls & Fixed Tick
**Status**: released on 2026-10-29 (straight to master → `84b77a9e`, no release PR).

The first minor release under [versioning](docs/versioning.md): it only adds API, so a game built
against 1.0 compiles and behaves the same, and a scene made the 1.0 way (`FixedTick = false`) steps
physics exactly as before. It closes the `physics-coop` issue group, what a physics-driven co-op game
needs from the engine. The ragdoll plan is `.claude/plans/done/2026-10-27-physics-coop-plan.md`.

- **Constraints and motors** ([#295](https://github.com/KingoBoiii/DingoEngine/issues/295),
  [#296](https://github.com/KingoBoiii/DingoEngine/issues/296), PR
  [#303](https://github.com/KingoBoiii/DingoEngine/pull/303)). Fixed, Point, Hinge, SwingTwist,
  Distance and Slider joints in `Physics3D` (`ConstraintParams3D`) and in a scene
  (`Constraint3DComponent`), with Position and Velocity motors on Hinge and SwingTwist and an F9 motor
  panel. [Constraints](docs/physics-3d.md#constraints).
- **Breakable constraints** ([#309](https://github.com/KingoBoiii/DingoEngine/issues/309), PR
  [#311](https://github.com/KingoBoiii/DingoEngine/pull/311)). `BreakForce`/`BreakTorque`, the reaction
  readback, `ConsumeBrokenConstraints` and `ScriptableEntity::OnConstraintBroken`; a broken joint's
  component is removed. [Breaking](docs/physics-3d.md#breaking).
- **Collision groups** ([#297](https://github.com/KingoBoiii/DingoEngine/issues/297), PR
  [#303](https://github.com/KingoBoiii/DingoEngine/pull/303)). A set of bodies ignores each other
  without pair lists. [Collision groups](docs/physics-3d.md#collision-groups).
- **Active ragdolls** ([#298](https://github.com/KingoBoiii/DingoEngine/issues/298),
  [#307](https://github.com/KingoBoiii/DingoEngine/issues/307), PRs
  [#306](https://github.com/KingoBoiii/DingoEngine/pull/306),
  [#308](https://github.com/KingoBoiii/DingoEngine/pull/308)). `RagdollComponent` builds a ragdoll from
  a skinned model's skeleton and drives it toward the animated pose; `.ragdoll` recipes override the
  automatic build and hot-reload; `Animator::BlendGlobalTransforms`, `RigidBodyParams3D::Mass` and
  `Scene::GetRagdollBody`. [Ragdolls](docs/animation.md#ragdolls).
- **Fixed simulation tick** ([#299](https://github.com/KingoBoiii/DingoEngine/issues/299), PR
  [#304](https://github.com/KingoBoiii/DingoEngine/pull/304)). Opt-in `SceneParams::FixedTick` steps
  physics with `OnFixedUpdate`, with tick numbers and render interpolation between ticks.
  [Fixed simulation tick](docs/scenes-and-ecs.md#fixed-simulation-tick-v11).
- **Microphone capture** ([#300](https://github.com/KingoBoiii/DingoEngine/issues/300), PR
  [#304](https://github.com/KingoBoiii/DingoEngine/pull/304)). `AudioEngine::StartCapture` and
  `ReadCaptured`, gain, a noise gate, device switching and loss fallback.
  [Capture](docs/audio.md#capture-v11).

Shipped open: the v1.0.0 list, unchanged
([#186](https://github.com/KingoBoiii/DingoEngine/issues/186),
[#225](https://github.com/KingoBoiii/DingoEngine/issues/225),
[#226](https://github.com/KingoBoiii/DingoEngine/issues/226)/[#232](https://github.com/KingoBoiii/DingoEngine/issues/232),
[#239](https://github.com/KingoBoiii/DingoEngine/issues/239),
[#247](https://github.com/KingoBoiii/DingoEngine/issues/247)).

**Test**: the cloud sessions ran Linux, GCC, Debug, on Mesa llvmpipe under Xvfb. The owner ran every
feature PR on Windows 11 with an RX 7900 XTX, Debug, on Vulkan (validation), DX11 and DX12 (debug
layer): `--test=constraint` 181, `--test=ragdoll` 40, `--test=fixedtick` 14 and `--test=capture` 15
PASS, with collider, hierarchy, anim and bus as regressions, and no `VUID-` or debug-layer messages.
Smoothness at 144 Hz, the microphone level following a voice and dragging the panel sliders were checked
only in part by hand. Linux has not run on real hardware.

## v1.2.0 — Crash Reporting
**Status**: released on 2026-11-03 (PR #322 → `0f418603`).

A minor release: it adds API, so a game built against 1.1 compiles unchanged. The headline is opt-in
crash and error reporting, compiled into every Release and Distribution build, so the released engine
packages and example games carry it. The rest is CI work on the intermittent Linux hang on close
([#186](https://github.com/KingoBoiii/DingoEngine/issues/186)), which stays open.

- **Crash and error reporting** ([#316](https://github.com/KingoBoiii/DingoEngine/pull/316),
  [#320](https://github.com/KingoBoiii/DingoEngine/pull/320),
  [#321](https://github.com/KingoBoiii/DingoEngine/pull/321)): `ApplicationParams::CrashReporting`
  (`Dsn`, `Enabled`, `Environment`, `Release`, `SendAttachments`) and
  `Application::SetCrashReportingEnabled`/`IsCrashReportingEnabled`/`IsCrashReportingAvailable` send
  reports to a Sentry-compatible server (Sentry or GlitchTip) through sentry-native 0.17.4.
  `Error`/`Fatal` log lines become events (each message once per run, at most 25 a run), lower levels
  become breadcrumbs. A crash written by the engine's own handler is sent on the next launch, once,
  and only if reporting was on when it crashed. It stays off until the game gives a DSN and the player
  opts in. It is compiled into Release and Distribution, and into Debug and Debug-ASan with premake
  `--crash-reporting`. On Linux those builds link the system `libcurl.so.4`. With `SendAttachments`,
  exit waits up to 10 s for an upload in progress.
- **Stop signals in windowed apps** ([#319](https://github.com/KingoBoiii/DingoEngine/pull/319)):
  SIGINT and SIGTERM on Linux, and a console Ctrl+C or close on Windows, now end a windowed app
  through `Close()`, so `OnDetach` and `OnDestroy` run and it exits 0. Before, the signal killed it
  with no teardown.
- **CI and the Linux hang on close** ([#313](https://github.com/KingoBoiii/DingoEngine/pull/313),
  [#315](https://github.com/KingoBoiii/DingoEngine/pull/315),
  [#317](https://github.com/KingoBoiii/DingoEngine/pull/317),
  [#318](https://github.com/KingoBoiii/DingoEngine/pull/318),
  [#319](https://github.com/KingoBoiii/DingoEngine/pull/319)): CI's Linux builds keep symbols
  (premake `--keep-symbols`; release assets stay stripped), and a hung smoke run records per-thread
  CPU, a longer gdb dump, the X server's socket queues, the frame index and the close state. Those
  records show the app is not deadlocked: the close event is lost. The smoke test now resends the
  close, then sends SIGTERM, and passes with a `::warning::` naming #186. `setup-linux` fails on a
  failed Vulkan SDK version lookup instead of a later 404
  ([#312](https://github.com/KingoBoiii/DingoEngine/issues/312),
  [#314](https://github.com/KingoBoiii/DingoEngine/pull/314)).

**Test**: the owner ran `--test=background` and `--test=cursor` on Windows 11 with an RX 7900 XTX on
Vulkan (validation), DX11 and DX12 (debug layer), in Debug for #316 and in Release for #320, with no
`VUID-` or debug-layer messages. The crash flow (an error event, a crash then a relaunch, no resend)
ran on Vulkan against a local mock server, in a `--crash-reporting` Debug build and in a default
Release build. `DingoEngine.lib` holds sentry in Release and Distribution and none in Debug. Linux
CI's `crash-reporting-linux` job runs the same flow under Xvfb and llvmpipe. #319 records a Linux
check only (GCC, Debug, llvmpipe); no GPU run or Windows Ctrl+C check is recorded on it. Linux has not
run on real hardware.

---

## v1.2.1 — Game Components, Pad Rumble and an X11 Fix
**Status**: released on 2026-11-17 (tag on `a18833cf`).

A point release: additions and fixes only, so a game built against 1.2.0 compiles unchanged. Games can
keep their own data in the Scene ECS, PlayStation pads rumble, and the Linux X11 close hang
([#186](https://github.com/KingoBoiii/DingoEngine/issues/186)) has a fix attempt.

- **Game components, typed views and fixed systems** ([#329](https://github.com/KingoBoiii/DingoEngine/pull/329),
  [#328](https://github.com/KingoBoiii/DingoEngine/issues/328)): `Entity::AddComponent`/`GetComponent`/`HasComponent`/`RemoveComponent`
  take any game type with no registration, stored in a header-only paged sparse set so EnTT stays out
  of the public headers. New `Scene::View<Ts...>()` and `Each<Ts...>(fn)`, `SortComponents<T>(less)`
  (stable, the same order on every platform), `GetComponentCount<T>()`,
  `AddFixedSystem`/`RemoveFixedSystem` (run after `OnFixedUpdate`, before the tick's physics step) and
  `ComponentTraits<T>::Copyable`. `DestroyEntity` now also defers while an `Each` runs.
  [Scenes and ECS](docs/scenes-and-ecs.md).
- **Rumble on PlayStation pads and on Linux** ([#327](https://github.com/KingoBoiii/DingoEngine/pull/327), [#326](https://github.com/KingoBoiii/DingoEngine/issues/326)):
  `Input::SetGamepadRumble` now drives DualShock 4, DualSense and DualSense Edge on a USB cable on
  Windows, and any pad with an evdev `FF_RUMBLE` driver on Linux. No new API. Bluetooth PlayStation
  pads on Windows are not rumbled, because the output report would stop their input reaching GLFW.
  [Application and layers](docs/application-and-layers.md).
- **X11 present on its own connection** ([#325](https://github.com/KingoBoiii/DingoEngine/pull/325), [#186](https://github.com/KingoBoiii/DingoEngine/issues/186)): each Vulkan
  swap chain's X11 surface gets its own xcb connection, so Mesa's present thread no longer shares a
  socket with the one GLFW reads events from. Linux X11 only; #186 stays open until master's Linux CI
  shows no `the close needed N sends` warnings for a while.
- **Docs**: a smart pointers plan ([#323](https://github.com/KingoBoiii/DingoEngine/pull/323)) and done plans moved to
  `.claude/plans/done/` ([#324](https://github.com/KingoBoiii/DingoEngine/pull/324)).

**Test**: the cloud sessions ran Linux, GCC 13, Debug, on Mesa llvmpipe under Xvfb: `Dingo-UnitTests`
201/201 for #329, `--test=fixed` 17 and `--test=hierarchy` 94 PASS, `--test=Lighting`, `Pack`, `Mesh`,
`display` and `background` for #325, and `--test=DingoUI` 489 PASS for #327. Build Windows and Build
Linux passed on the tagged commit. No MSVC build, no GPU run and no real pad run is recorded for these
PRs, and the DualShock/DualSense report layouts were checked against SDL and the kernel drivers, not
against a pad. Linux has not run on real hardware.

## v1.3.0 — PBR, Environments and Volumetric Fog
**Status**: released on 2026-11-28 (PR #347 → `90c27315`, tag on `90c27315`).

A minor release: additions and fixes. Existing lit materials and shipped games look the same as in
1.2.x, because PBR is a separate material type and volumetrics are off until a game turns them on.

- **PBR, environments and fog** ([#343](https://github.com/KingoBoiii/DingoEngine/pull/343)): opt-in PBR materials (`Renderer3D::CreatePbrMaterial`,
  glTF maps through `ModelLoadParams::SetPbrMaterials`); cube maps, mip chains, 3D textures and
  `.hdr` loading; `Environment` and `SkyboxComponent` with image-based lighting; a procedural sky that
  follows the sun (`Environment::CreateProcedural`, `SkyboxComponent::FollowSun`/`TintSun`); froxel
  volumetric fog with sun shafts (`FogComponent::Volumetric`); local `FogVolume`s with a raymarch mode.
  New `examples/Dustlight` showcases all of it, with `--check`. Docs: [textures](docs/textures.md),
  [PBR](docs/pbr.md), [environment](docs/environment.md), [volumetrics](docs/volumetrics.md).
- **Typed-character event and a DingoUI text field** ([#332](https://github.com/KingoBoiii/DingoEngine/pull/332), [#331](https://github.com/KingoBoiii/DingoEngine/issues/331)): `KeyTypedEvent` and
  `DingoUI::TextField`. [Game UI](docs/game-ui.md).
- **Failed fog dispatch clears the volume** ([#345](https://github.com/KingoBoiii/DingoEngine/pull/345), [#342](https://github.com/KingoBoiii/DingoEngine/issues/342)): the frame draws with no fog
  instead of sampling undefined memory.
- **ImGui binding sets** ([#340](https://github.com/KingoBoiii/DingoEngine/pull/340), [#339](https://github.com/KingoBoiii/DingoEngine/issues/339)): sets the last render didn't draw are dropped, so
  textures no longer live until shutdown.
- **Vulkan swap chain kept on restore** ([#335](https://github.com/KingoBoiii/DingoEngine/pull/335), [#333](https://github.com/KingoBoiii/DingoEngine/issues/333)): a restore that keeps the window size no
  longer re-creates the chain (a crash in AMD's driver under the Steam overlay in Headstone).
- **Background Test start-up** ([#336](https://github.com/KingoBoiii/DingoEngine/pull/336), [#334](https://github.com/KingoBoiii/DingoEngine/issues/334)): timing checks are skipped for a stretch that
  began before the first update.

Done in 1.3.1: [#337](https://github.com/KingoBoiii/DingoEngine/issues/337) (deferred texture uploads) and [#344](https://github.com/KingoBoiii/DingoEngine/issues/344) (fog ambient following the sky).

**Test**: the owner ran the v1.3 phases on an RX 7900 XTX (Vulkan, DX11, DX12, validation layers on,
0 VUIDs); the results are in the comments on [#343](https://github.com/KingoBoiii/DingoEngine/pull/343), [#345](https://github.com/KingoBoiii/DingoEngine/pull/345), [#340](https://github.com/KingoBoiii/DingoEngine/pull/340), [#336](https://github.com/KingoBoiii/DingoEngine/pull/336) and
[#335](https://github.com/KingoBoiii/DingoEngine/pull/335). Build Windows and Build Linux passed on the merge commit.
Release assets: 32 (Dustlight included).

---

## v1.3.1 — Day/Night Cycle, Sky-lit Fog and Lighting Options
**Status**: released on 2026-11-28 (tag on `aaa72237`, pushed straight to master).

A patch release that also adds public API; the owner chose to ship the additions in 1.3.1 instead of
waiting for 1.4. Nothing is removed, and every new option is off or unchanged by default.

- **Day/night cycle** ([#353](https://github.com/KingoBoiii/DingoEngine/pull/353)): `DayNightCycleComponent` runs a clock (`TimeOfDay`, `DayLength`) that
  moves a sun and a moon along a tiltable path, both submitted as directional lights (the sun stays the
  main light, the moon casts no shadows). `SceneEnvironment::Moon` draws a phased moon disc and
  `SceneEnvironment::Stars` draws stars that fade in as the sun sinks. [Environment](docs/environment.md),
  [Scenes and ECS](docs/scenes-and-ecs.md).
- **Ground-plane falloff for point lights** ([#352](https://github.com/KingoBoiii/DingoEngine/pull/352), [#350](https://github.com/KingoBoiii/DingoEngine/issues/350)): `PointLight` and `PointLightComponent`
  gain `FalloffMode` (`Spherical` default, `GroundPlane`) and `CoreRadius`, so a lamp pool looks the
  same on a pillar and on the floor at its foot. [Lighting](docs/lighting.md).
- **PBR flat normals** ([#351](https://github.com/KingoBoiii/DingoEngine/pull/351), [#349](https://github.com/KingoBoiii/DingoEngine/issues/349)): `PbrMaterialParams::FlatNormals` shades each triangle with
  its face normal, so hard-edged low-poly meshes read faceted. Off by default. [PBR](docs/pbr.md).
- **Sky-lit fog ambient and AO fade** ([#346](https://github.com/KingoBoiii/DingoEngine/pull/346), [#344](https://github.com/KingoBoiii/DingoEngine/issues/344), [#341](https://github.com/KingoBoiii/DingoEngine/issues/341)): with an environment on, the
  froxel fog's ambient comes from the sky's mean radiance instead of `AmbientColor`, and SSAO fades
  with the volume's transmittance so it no longer darkens light scattered through dense fog.
  [Volumetrics](docs/volumetrics.md).
- **Deferred texture uploads** ([#338](https://github.com/KingoBoiii/DingoEngine/pull/338), [#337](https://github.com/KingoBoiii/DingoEngine/issues/337)): `Texture::Upload` between frames no longer submits
  its own command list while the render thread may be submitting; it takes effect at the next frame's
  start. [2D rendering](docs/rendering-2d.md).
- **CI** ([#348](https://github.com/KingoBoiii/DingoEngine/pull/348)): `build.yml` is the single push entry for master builds and skips docs-only pushes.

**Test**: the owner ran each PR's cases on an RX 7900 XTX (Debug, Vulkan with validation, DX11, DX12 with
the debug layer); the results are in the comments on [#346](https://github.com/KingoBoiii/DingoEngine/pull/346), [#338](https://github.com/KingoBoiii/DingoEngine/pull/338), [#352](https://github.com/KingoBoiii/DingoEngine/pull/352), [#351](https://github.com/KingoBoiii/DingoEngine/pull/351) and the
description of [#353](https://github.com/KingoBoiii/DingoEngine/pull/353). Build Windows and Build Linux must pass on the release commit before it is tagged.
Release assets: 32.

---

## v1.3.2 — Linear Fog Under Volumetric Fog
**Status**: released on 2026-11-29 (tag on `7a13ad7d`, pushed straight to master).

A patch release with one fix and no API change.

- **Distance fog under volumetric fog** ([#355](https://github.com/KingoBoiii/DingoEngine/pull/355), [#354](https://github.com/KingoBoiii/DingoEngine/issues/354)): with a global `VolumetricFog` on, a `Linear` distance
  `Fog` was dropped, so a surface past its `End` was drawn at full strength and view-culled props popped
  in. The lit and PBR shaders now apply the froxel volume first and the distance fog over it, so a
  surface past `End` is the fog colour. A scene with no distance fog renders as before; the CPU API is
  unchanged. Particles and the sky still take the volume only. [Volumetrics](docs/volumetrics.md),
  [Lighting](docs/lighting.md), [PBR](docs/pbr.md).

**Test**: PR #355 ran the Froxel Fog (92 checks) and Fog Volume (81 checks) test cases on Windows (MSVC,
Debug, Vulkan only): 0 failures, 0 VUIDs. DX11 and DX12 were not run by the PR. Build Windows and Build
Linux must pass on the release commit before it is tagged. Release assets: 32.

---

## v1.3.3 — PBR Ambient Floor, Two-sided Normals and Moonlit Nights
**Status**: released on 2026-11-29 (tag on `a228b1cf`, pushed straight to master).

A patch release of additive options, all off by default, so existing materials and scenes render as
before: two PBR options for Headstone and two night options on the day/night cycle. Nothing is removed.

**Headstone requests closed**

- **Per-material ambient floor** ([#359](https://github.com/KingoBoiii/DingoEngine/pull/359), [#357](https://github.com/KingoBoiii/DingoEngine/issues/357)): `PbrMaterialParams::AmbientFloor`
  is a linear RGB lower bound on a material's lit colour (floor × base colour × occlusion), so a character
  stays readable in full shadow while its surroundings stay dark, and lit areas are unchanged. Also on
  `MaterialParams` and settable at run time. [PBR](docs/pbr.md).
- **Two-sided normals** ([#359](https://github.com/KingoBoiii/DingoEngine/pull/359), [#358](https://github.com/KingoBoiii/DingoEngine/issues/358)): `PbrMaterialParams::TwoSidedNormals` lights
  the back of a `CullMode::None` triangle with its normal reversed, so grass, leaves and cloth drawn once
  look the same from either side. The vertex normal marks the front, so mirrored (negative-scale) meshes
  are unaffected. [PBR](docs/pbr.md).

**Day/night cycle**

- **Moon shadows and a night ambient** ([#360](https://github.com/KingoBoiii/DingoEngine/pull/360)): `DayNightCycleComponent::MoonCastShadows` and
  `MoonShadowStrength` let the moon take the directional shadow while it lights the scene (never a new
  moon or one below the horizon). `NightAmbientColor` and `NightAmbientIntensity` add an ambient that
  fades in with the stars; it reaches lit materials always and PBR materials without environment
  lighting. A `FollowSun` procedural sky keeps its sun on the sun while the moon casts.
  [Environment](docs/environment.md), [Scenes and ECS](docs/scenes-and-ecs.md).

**CI** ([#356](https://github.com/KingoBoiii/DingoEngine/pull/356)): the smoke tests run in their own workflows on the build workflows' executables,
and `build-release.yml` builds through those same workflows.

**Test**: PR #359 ran the PBR Material (75 checks), Shadow Test (35) and Lighting (43) test cases on
Windows (MSVC, Debug) on Vulkan with validation, DX11 and DX12 with the debug layer: 0 failures, 0 VUIDs.
PR #360 ran Procedural Sky (36), Shadow Test (35) and Lighting (43) on the same three backends and the
unit tests (270 cases): 0 failures, 0 VUIDs. Build Windows and Build Linux, with their smoke tests, passed on the release commit. Release assets: 32.

## v1.3.4 — Anti-aliasing
**Status**: released on 2026-11-29 (tag on `378d748b`, pushed straight to master).

A patch release of additive, off-by-default API: the 3D pass gains FXAA and MSAA through
`PostProcessSettings::AntiAliasing`. With `AntiAliasingSettings::Mode` left at `None`, scenes render as before.

**Rendering** ([#362](https://github.com/KingoBoiii/DingoEngine/pull/362))

- **FXAA** (`AntiAliasingMode::FXAA`, `FxaaQuality` Low/Medium/High): an edge filter after tone mapping.
  Pixels away from edges stay bit-identical.
- **MSAA** (`AntiAliasingMode::MSAA`, `AntiAliasingSettings::MsaaSamples` 2/4/8): the 3D pass is
  rasterised multisampled. With the HDR chain on, an exposure-aware weighted resolve keeps bright edges
  from going dark; with it off, a hardware resolve. An unsupported count falls back to a supported one
  and warns once; `Statistics::MsaaSamples` reports the count used.
- **AA-only mode** (behaviour change): with the post chain off and a mode set, the stack now runs and
  draws the 3D pass into a scene target in the caller's format before filtering it into the caller.
- Multisampled textures are internal only: `ReadPixels`, `Upload`, `Material::SetTexture` and a
  mismatched `CopyTexture` refuse them. [Post-processing](docs/post-processing.md).

**Dustlight**: the F1 panel gets an Anti-aliasing picker (Off, FXAA Low/Medium/High, MSAA 2x/4x/8x)
showing the sample count actually used.

**Test**: PR #362 ran Render Target Test (41 checks) and Antialiasing Test (35) on Windows (MSVC) on the
RX 7900 XTX on Vulkan with validation, DX11 and DX12: 0 failures, 0 VUIDs, D3D12 debug layer clean; unit
tests 282/282. Build Windows and Build Linux, with their smoke tests, passed on the release commit. Release assets: 32.

---

## v1.4.0 — Scene Files, Soft Shadows and a Performance Pass
**Status**: released on 2026-12-04 (tag on `b98e8543`, pushed straight to master).

A minor release. A level becomes data: scenes save to `.dscene` files and entity trees to `.dprefab`
prefabs. Shadows gain opt-in PCSS soft shadows and a hard filter, fog shafts gain soft shadows, and the
tone map gains output dither. A performance pass makes shadows, fog, animation and physics read-back
cheaper, and the engine is layered by folder with layer-owned events. New API is additive and off by
default; the behaviour changes a game may notice are listed under **For games**.

**Scene files and prefabs** ([#379](https://github.com/KingoBoiii/DingoEngine/pull/379))

- `SceneSerializer::Save`/`Load` (and `ToSaveData`/`FromSaveData`) write every entity with its UUID, name,
  parent, joint, active flag and built-in components to a JSON `.dscene`. Keys are sorted, so saving a
  loaded scene again gives the same bytes. A missing field keeps its default; an unknown field, component
  or enum name warns once.
- `SceneResources` names what components point at: `asset:<path>` (and `asset:<path>#<n>` for a model's
  submesh), `box:` and `sphere:` primitive meshes, and `res:<name>` for objects the game registers. An
  unresolved reference leaves a null field with one warning instead of losing the entity.
- `SceneSerializer::RegisterComponent<T>` and `RegisterScript<T>` put a game's own components and scripts in
  scene files by name, with `SceneReadContext::MapEntity` for entity references.
- `.dprefab` is an asset type. `SavePrefab` writes a subtree; `Scene::Instantiate(prefab, resources,
  PrefabPlacement)` spawns it with fresh UUIDs and internal references remapped. Prefabs hot-reload in
  place; existing instances are untouched.
- A `.dscene` in a `.dpak` loads through the virtual file system; a loose one keeps its `.tmp`/`.bak`
  recovery, and `*.bak`/`*.tmp` are never packed. Also `AssetManager::FindHandle` and
  `AudioEngine::GetBusName`. [Scene files and prefabs](docs/scene-files.md).
- **DungeonCrawler3D**: the level is a `.dscene` shell plus `floor`, `wall`, `player`, `skeleton` and
  `treasure` prefabs, with new `--check` (23 checks) and `--hot-reload` flags.

**Shadows**

- **PCSS and hard shadows** ([#380](https://github.com/KingoBoiii/DingoEngine/pull/380)): `Renderer3DShadowSettings::Filter` picks `PCF` (default, unchanged),
  `PCSS` (contact-hardening penumbrae sized by the light) or `Hard` (one depth texel), with `SoftQuality`,
  `MaxPenumbraRadius` and `DebugPenumbra`. Lights gain a size: `DirectionalLight::SourceAngle` (and
  `SunSourceAngle`/`MoonSourceAngle` on the day/night cycle), `PointLight`/`SpotLight::SourceRadius`, all
  saved in scene files. Under PCSS a `SecondDepthLayer` (on by default, 32 MB at default settings, made on
  first use) gives a caster hidden under a higher one its own penumbra. PCSS costs about 0.05–0.13 ms over
  PCF in Release Dustlight. Dustlight gains `--shadow-filter`, `--soft-quality`, `--sun-angle`,
  `--shadow-layer` and a Shadows panel. Follow-ups: [#382](https://github.com/KingoBoiii/DingoEngine/issues/382), [#383](https://github.com/KingoBoiii/DingoEngine/issues/383). [Shadows](docs/shadows.md).
- **Shadow tile cache** ([#374](https://github.com/KingoBoiii/DingoEngine/pull/374)): atlas tiles whose light and casters didn't change are kept
  instead of redrawn (Candlewick `Shadows` GPU median 0.065 → 0.011 ms). `CascadeUpdateInterval` (1–4,
  default 1) and a per-light `ShadowCascadeUpdateInterval` redraw far sun cascades less often;
  `InvalidateShadowCache` forces a redraw.
- **Four-tap PCF** ([#372](https://github.com/KingoBoiii/DingoEngine/pull/372)): PCF takes four bilinear taps over the same 4×4 texel footprint.

**Volumetrics**

- **Soft shadows in fog** ([#367](https://github.com/KingoBoiii/DingoEngine/pull/367), [#365](https://github.com/KingoBoiii/DingoEngine/issues/365)): `VolumetricFog::ShadowSoftness` and `FogVolume::ShadowSoftness`
  (world-space radius, default 0 = the old path) soften the sun's shadow in the in-scatter, so a window
  bar draws a soft streak through a light shaft instead of a hard dark line. [Volumetrics](docs/volumetrics.md).
- **Raymarch early-out** ([#371](https://github.com/KingoBoiii/DingoEngine/pull/371)): the fog volume raymarch stops once the ray is effectively opaque.

**Post-processing**

- **Output dither** ([#381](https://github.com/KingoBoiii/DingoEngine/pull/381)): `PostProcessSettings::Dither { Enabled = false, Strength = 1 }` adds
  one 8-bit step of triangular noise before the tone map rounds to 8 bits, so dark gradients turn from
  bands into fine grain. `Statistics::DitheredScenes`; Dustlight `--dither[=strength]`.
  [Post-processing](docs/post-processing.md).

**Performance**

- SH irradiance is rotated once per environment change in a compute pass instead of per pixel ([#375](https://github.com/KingoBoiii/DingoEngine/pull/375)).
- Animators evaluate in parallel on a job pool from 80 animators up, bit-identical to the serial order
  (Release Vulkan, 1024 foxes: `Scene::OnUpdate` 2.82 → 0.55 ms) ([#376](https://github.com/KingoBoiii/DingoEngine/pull/376)).
- `Physics3D::GetPositionAndRotation` reads a body back without Jolt's body lock; physics sync uses it ([#373](https://github.com/KingoBoiii/DingoEngine/pull/373)).
- Restore barriers after buffer writes are batched (a D3D12-only saving) ([#377](https://github.com/KingoBoiii/DingoEngine/pull/377)).
- Scripts run in entity index order from a kept sorted run instead of resorting every frame ([#378](https://github.com/KingoBoiii/DingoEngine/pull/378)).

**Engine layering** ([#368](https://github.com/KingoBoiii/DingoEngine/pull/368))

- Each engine folder is a layer that includes only from its own layer or lower ones, enforced by
  `scripts/check-layers.py` in `lint.yml`. `Application`, `Settings` and `EntryPoint` move to `Runtime/`;
  forwarding headers keep `DingoEngine/Core/Application.h` and `Core/Settings.h` working until 2.0.
- Layer-owned events: public `PostEvent(std::unique_ptr<Event>)`, callable from any thread, plus
  `DE_CUSTOM_EVENT_CLASS(name)`, `EventType::Custom` and `Event::GetTypeId()`. Posted events reach every
  layer at fixed drain points; window and input events stay immediate.
  [Application and layers](docs/application-and-layers.md).

**Fixes**

- `CopyTexture` restores its source to its prior state, not `initialState` (a D3D12 state bug between two
  draws into one framebuffer) ([#364](https://github.com/KingoBoiii/DingoEngine/pull/364), [#361](https://github.com/KingoBoiii/DingoEngine/issues/361)).
- `ReadPixels`, `ReadSubresource` and `ResolveTexture` no longer abort on Vulkan for a texture no frame has
  touched yet ([#366](https://github.com/KingoBoiii/DingoEngine/pull/366), [#363](https://github.com/KingoBoiii/DingoEngine/issues/363)).
- On Linux the warning for an unregistered script type names the type readably instead of mangled
  ([#386](https://github.com/KingoBoiii/DingoEngine/pull/386), [#385](https://github.com/KingoBoiii/DingoEngine/issues/385)).

**CI**: setup downloads retry, with a PyPI fallback for `python3-xlib` ([#369](https://github.com/KingoBoiii/DingoEngine/pull/369)); the Vulkan SDK
version is pinned and premake cached; a `layers` job in `lint.yml`; the Linux smoke test runs
`DungeonCrawler3D --check` loose and packed.

**For games**

- **Behaviour changes**: PCF shadow edges differ by at most 24/255 on under 1% of pixels (#372). A script
  attached during an update first runs next frame, and a nested `ForEach` no longer sees it; scripts run
  in entity index order (#378). [Scenes and ECS](docs/scenes-and-ecs.md).
- **Source break, narrow**: an event class declared inside a function with `DE_EVENT_CLASS_TYPE` no longer
  compiles; namespace-scope event classes are unaffected (#368). A class implementing `Physics3D` must add
  `GetPositionAndRotation` (#373).
- Include paths: prefer `DingoEngine/Runtime/Application.h` and `Runtime/Settings.h`; the `Core/` ones
  forward until 2.0.
- No `headstone` issues are closed by this release.

**Test**: the owner ran each PR's GPU cases on Windows (MSVC, Debug) on the RX 7900 XTX on Vulkan with
validation, DX11 and DX12 with the debug layer, 0 failures and 0 VUIDs: #364, #366, #367, #368, #371,
#372, #374, #375, #376, #377 (every test case), #379, #380 (Shadow Test 96 checks, plus Release Dustlight
with the second depth layer) and #381. #378 ran its cases on the same three backends in its own session;
#373 ran the unit tests only; #386 ran the unit tests on Linux (GCC). Build Windows and Build Linux, with
their smoke tests, passed on the release commit. Release assets: 32.

## v1.5.0 — Global Illumination, Auto Exposure, Colour Grading and HDR Output
**Status**: released on 2026-12-07 (tag on `29b0af93`, pushed straight to master).

A minor release. Rooms get baked global illumination from irradiance probe volumes, and the HDR post chain
gains auto exposure, colour grading with 3D LUTs and opt-in HDR10 and scRGB display output. Every new
feature is off by default, and with it off, output is unchanged; the behaviour changes a game may notice
are listed under **For games**. *Dustlight* shows all four.

**Global illumination** ([#391](https://github.com/KingoBoiii/DingoEngine/pull/391), [#392](https://github.com/KingoBoiii/DingoEngine/pull/392))

- `GIVolumeComponent` boxes of irradiance probes are baked on the CPU (`GIBake`, `GIBakeSettings`) into
  `.dgi` assets, with separate sky, emissive and sun-path channels, probe relocation, Chebyshev visibility
  and bounces. Each frame a compose pass mixes the channels with the live light colours, so a day/night
  sun and the moon light a baked room without a rebake.
- PBR, lit materials and the froxel fog sample the volumes. Probes store SH L2 and compose to L1 plus a
  ZH3 term. `.dgi` is an asset type, saved in scene files and prefabs, and loaded as an
  `IrradianceVolume`; `TextureFormat::RG16F` is new.
- A bake knows when it is stale: its inputs hash as floats rounded to 1/4096, so a bake from Windows
  reads fresh on Linux and the reverse ([#390](https://github.com/KingoBoiii/DingoEngine/issues/390)).
- The F4 panel gains a GI section (GI-only view, probe spheres, per-volume stats, bake). Dustlight bakes
  its hall (`--bake-gi`); GI costs about 0.5 ms there. [Global illumination](docs/global-illumination.md).

**Post-processing**

- **Auto exposure** ([#387](https://github.com/KingoBoiii/DingoEngine/pull/387)): `PostProcessSettings::AutoExposure` meters each view's HDR scene with a
  256-bin GPU histogram and adapts toward it, faster toward bright scenes than dark ones, with no CPU
  readback. The adapted exposure feeds the tone map, bloom's threshold and the MSAA weighted resolve;
  `Tone.Exposure` becomes a compensation. Each camera view keeps its own exposure;
  `PostProcessStack::ResetAutoExposure()` and `PostProcessComponent::ResetAutoExposure` snap it. Metering
  costs about 0.01 ms. Dustlight turns it on (`--no-auto-exposure`).
- **Colour grading** ([#394](https://github.com/KingoBoiii/DingoEngine/pull/394), [#395](https://github.com/KingoBoiii/DingoEngine/pull/395)): `PostProcessSettings::Grade` (`ColourGradeSettings`) adds
  white balance, lift/gamma/gain, contrast and saturation before the tone curve, and an optional artist
  3D LUT after it (`Lut`, `LutStrength`). LUTs load from `.cube` or 32-strip PNG files
  (`Texture::CreateColourLutFromFile`) or as the `ColourLut` asset type (`AssetManager::GetColourLut`),
  which decodes on the loader thread and hot-reloads in place ([#393](https://github.com/KingoBoiii/DingoEngine/issues/393)). Off or neutral
  output is bit-identical. Dustlight gains a *Grade* panel, `--grade=` and `--grade-lut`, and an Ember
  LUT. [Post-processing](docs/post-processing.md).

**HDR display output** ([#396](https://github.com/KingoBoiii/DingoEngine/pull/396))

- `HdrOutputMode` (`Off`, `Auto`, `HDR10`, `ScRGB`) through `WindowParams::HdrOutput`,
  `Window::SetHdrOutput`, settings keys and `--hdr=off|auto|hdr10|scrgb`. HDR10 (PQ, Rec.2020) and scRGB
  (linear float) swap chains on Vulkan, D3D11 and D3D12, with static metadata and a fallback from HDR10
  to scRGB to SDR. `Renderer::GetHdrOutputStatus` reports what the display is doing.
- While HDR is on, the frame draws into an engine-owned RGBA16F composite that an output pass encodes at
  `EndFrame` (about 0.03 ms). The `Soft`, `ACES` and `Neutral` tone curves reach above paper white;
  dither, FXAA, MSAA and the grading LUT all work above 1.0. On Windows the display probe reads HDR state,
  peak and SDR white from DXGI and DisplayConfig. On Linux, X11 and XWayland offer only SDR, so every mode
  ends at SDR. [Application and layers](docs/application-and-layers.md),
  [Post-processing](docs/post-processing.md).

**Shadows**: under PCSS, the sun's second depth layer also draws non-casting receivers, so a ground that
casts no shadow (Hearthvale's) still bounds it ([#384](https://github.com/KingoBoiii/DingoEngine/pull/384), [#383](https://github.com/KingoBoiii/DingoEngine/issues/383)). [Shadows](docs/shadows.md).

**UI**: `UI::WantsKeyboard()` and `UI::WantsMouse()` tell a layer when ImGui is using the input
([#389](https://github.com/KingoBoiii/DingoEngine/pull/389), [#388](https://github.com/KingoBoiii/DingoEngine/issues/388)). [Application and layers](docs/application-and-layers.md).

**Fixes**: D3D12 no longer resets its fence counter on resize (#396). `THIRD-PARTY-NOTICES.md` credits
Dustlight's generated Ember LUT.

**For games**

- **Behaviour changes**: a `res:` name in a scene file that resolves to a 3D texture now loads as null in
  any field but `ColourGradeSettings::Lut` (#394). While HDR output is active,
  `Renderer::GetSwapChainFramebuffer()` returns the HDR composite and is recreated on every HDR change, so
  fetch it each frame (#396). With auto exposure on, bloom's threshold follows the adapted exposure (#387).
- **Source changes**: none breaking. New enum values (`AssetType::IrradianceVolume`, `AssetType::ColourLut`,
  `TextureFormat::RG16F`) need a case in any exhaustive `switch` over those enums.
- No `headstone` issues are closed by this release; #388 (`UI::WantsKeyboard`) came from Headstone's editor.

**Test**: the owner ran the GPU cases of #384, #389, #391 and #392 on Windows (MSVC, Debug) on the RX 7900
XTX on Vulkan, DX11 and DX12. #387 and #394 ran every phase's test cases on the same three backends, and
#394 had the owner's look check. #396 ran its simulated-HDR cases on the three backends, then every check on
a real HDR display (HDR10 and scRGB on Vulkan, DX11 and DX12). #395 has no recorded GPU run. Build Windows
and Build Linux, with their smoke tests, passed on the release commit. Release assets: 32.

## v1.6.0 — Networking Seams and a Frame-Pacing Pass
**Status**: released on 2026-12-10 (tag on `623eff06`, pushed straight to master).

A minor release. The engine gains the seams the new networking module needs, and a performance pass from
the 2026-12-07 optimisation audit cuts CPU work in the shadow pass, the material path and 3D physics, lowers
input latency and lets the CPU and GPU overlap on Vulkan with VSync on. The networking module itself
(`modules/Networking/`, built on DingoNet v0.6.0) ships with it, versioned with the engine (in the release packages from v1.6.1), with LAN co-op in
*Hearthvale* as its showcase.

**Networking** ([#408](https://github.com/KingoBoiii/DingoEngine/pull/408))

- Engine seams, all additive: `Scene` destroy callbacks, deterministic prefab UUIDs through
  `PrefabPlacement::RootId`, `Physics2D`/`Physics3D::SetBodyType` (Dynamic ↔ Kinematic) and
  `Layer::OnLateUpdate`. [Scenes and ECS](docs/scenes-and-ecs.md), [Scene files](docs/scene-files.md),
  [Physics 2D](docs/physics-2d.md), [Physics 3D](docs/physics-3d.md),
  [Application and layers](docs/application-and-layers.md).
- The module (`DingoEngine-Networking`, opted into with `useDingoNetworking()`): `NetLayer` hosts or joins
  over UDP or in-process loopback, `NetScene` replicates entities with interpolated Kinematic proxies and
  ownership transfer, LAN advertising and browsing, late join, and an optional Steam transport.
  [Networking](docs/networking.md).
- **Showcase:** Hearthvale LAN co-op for 2–4 players with the host as the authority (`--host`, `--join`,
  `--lan`, title-menu lobby), save schema 2 with a 1 → 2 migration, and a co-op soak in CI.

**Performance**

- **Shadows** ([#407](https://github.com/KingoBoiii/DingoEngine/pull/407), [#398](https://github.com/KingoBoiii/DingoEngine/issues/398)): each shadow caster is drawn only into the dirty
  atlas views its bounds reach, not into every view, with byte-identical atlas output and unchanged tile
  keys. [Shadows](docs/shadows.md).
- **Materials** ([#406](https://github.com/KingoBoiii/DingoEngine/pull/406), [#399](https://github.com/KingoBoiii/DingoEngine/issues/399)): engine binding slots are looked up once per shader generation,
  lit material uniform blocks are written before the shadow pass instead of mid-pass, and draws skip
  redundant state work.
- **3D physics** ([#406](https://github.com/KingoBoiii/DingoEngine/pull/406), [#400](https://github.com/KingoBoiii/DingoEngine/issues/400)): Jolt worlds step on the shared engine job pool instead of
  starting their own threads, and the write-back skips sleeping bodies. New `Physics3D::IsBodyAwake`.
- **Input latency** ([#406](https://github.com/KingoBoiii/DingoEngine/pull/406), [#402](https://github.com/KingoBoiii/DingoEngine/issues/402)): the frame waits for the render thread before
  polling input, so a frame's input is no longer stale by the present-and-acquire wait.

**Fixes**

- Frame time is kept in double seconds on `steady_clock`, so deltas stay smooth in long sessions; `Timer`
  moves to `steady_clock` too ([#404](https://github.com/KingoBoiii/DingoEngine/pull/404), [#401](https://github.com/KingoBoiii/DingoEngine/issues/401)).
- Vulkan with VSync on no longer waits for the present queue to idle every frame
  ([#404](https://github.com/KingoBoiii/DingoEngine/pull/404), [#397](https://github.com/KingoBoiii/DingoEngine/issues/397)).
- Vulkan present semaphores are per swap-chain image, not per frame slot
  ([#405](https://github.com/KingoBoiii/DingoEngine/pull/405), [#403](https://github.com/KingoBoiii/DingoEngine/issues/403)).
- A `--mute` launch flag silences the output device for test runs
  ([#410](https://github.com/KingoBoiii/DingoEngine/pull/410)). [Application and layers](docs/application-and-layers.md).

**For games**

- **Behaviour changes**: on Vulkan with VSync on, the CPU can now run up to 2–3 frames ahead, as it
  already did with VSync off (#404). A resize, VSync or HDR change queued by the event poll lands one frame
  later (#406). `--anim-jobs` also sets the thread count of 3D worlds created afterwards (#406).
- **Source changes**: none breaking for games. `Physics3D::IsBodyAwake` is a new pure virtual, so a class
  that implements `Physics3D` itself must add it.
- No `headstone` issues are closed by this release.

**Test**: the owner ran the GPU cases of #404, #405, #406, #407 and #408 on Windows (MSVC, Debug) on the
RX 7900 XTX on Vulkan (with validation), DX11 and DX12; the results are in the comments on each PR. The
exclusive-fullscreen display check fails on the test runner's hidden desktop on all three backends
([#409](https://github.com/KingoBoiii/DingoEngine/issues/409)). #410 ran on Vulkan only. Build Windows and
Build Linux, with their smoke tests, passed on the release commit.

---

## v1.6.1 — The Networking Module in the Release Packages
**Status**: released on 2026-12-10 (tag on `da00af6f`, pushed straight to master).

A patch release with no engine code change. The engine release packages now carry the networking module,
so a game that links the prebuilt packages instead of building the engine can use it. The module is
versioned with the engine; the `net-v0.1.0` tag made with v1.6.0 was withdrawn.

**Packaging** ([#411](https://github.com/KingoBoiii/DingoEngine/pull/411))
- Every `DingoEngine-<version>-<Config>` package (Windows and Linux, Debug, Release and Distribution) adds
  `DingoEngine-Networking.lib` (`libDingoEngine-Networking.a` on Linux) with DingoNet merged in, the
  module's headers under `include/DingoEngine/Networking/`, DingoNet's under `include/DingoNet/`, and
  DingoNet's Steam transports as source in `DingoNet-steam/`. Still 32 assets.
- DingoNet and ENet (both MIT) join `THIRD-PARTY-NOTICES.md`.
- `modules/Networking/VERSION` is gone.

**For games**
- Link `DingoEngine-Networking` next to `DingoEngine`; on Linux put it first. See
  [Using a prebuilt package](docs/networking.md#using-a-prebuilt-package).
- No API or behaviour change from v1.6.0.

**Test**: a `build-release.yml` dry-run on the PR branch built all six packages, and the Windows and Linux
Release packages were listed for the new files. No game has linked the packaged module yet. Build Windows
and Build Linux, with their smoke tests, passed on the release commit.

---

## Modules — shipped out of band
Not every system earns a slot in the version train. Some ship as optional **modules**: separately
versioned add-ons that layer onto a released engine, so they neither block a milestone nor force
every game to carry their dependencies.

- **Scripting** *(formerly v0.7)* — C# via .NET CoreCLR or Mono, or Lua: game logic living outside
  the engine binary and iterated on without recompiling. It moved out of the sequence because it is
  **additive to the existing `ScriptableEntity` model rather than a prerequisite for anything after
  it** — nothing in v0.8–v1.0 depends on a hosted runtime — and because embedding one is a large
  enough dependency to be worth opting into. It targets whichever release is current when it lands,
  and brings its showcase with it: **Tower Defense**, with tower placement, targeting and enemy
  pathfinding written entirely in script.
- **Networking & multiplayer** *(formerly v0.8)* — a reliable transport layer (DingoNet: UDP, TCP, loopback, Steam),
  client-server architecture, lobby and session management, and replicated ECS state, kept
  game-agnostic so any project can opt into online co-op. It leaves the version train for a different
  reason than scripting: not because it is small, but because **every single-player game would
  otherwise pay for it**, and because the engine reaching 1.0 should mean "stable, documented and
  complete" rather than "still waiting on a transport layer". Replicated state *does* need seams inside
  the scene, so the v1.0 API pass should leave those hooks intact rather than paper over them. It ships
  with the showcase it always had: **2–4 player online co-op** retrofitted onto an existing example.
  **Status:** built on DingoNet v0.6.0 ([plan](.claude/plans/done/2026-12-08-networking-module-plan.md),
  [guide](docs/networking.md)). The module is `modules/Networking/`, versioned and released with the
  engine (its lib and headers are in the engine packages from v1.6.1), and is opted into per game.
  Showcase: Hearthvale LAN co-op (2–4 players, late join included; the module's Steam option is for
  other games).
  **Released:** with engine v1.6.0 (2026-12-10); in the release packages from v1.6.1. The
  `net-v0.1.0` tag was withdrawn: a separate version with no binaries gave prebuilt games nothing.
