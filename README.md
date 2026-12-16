# DingoEngine

A C++20 game engine built on top of [NVRHI](https://github.com/NVIDIAGameWorks/nvrhi) with Vulkan as the primary graphics back-end.

## Features

- **Rendering** — Vulkan-backed graphics pipeline via NVRHI; batched 2D renderer (quads, circles, MSDF text)
- **Windowing & Input** — GLFW window management with a frame-coherent keyboard/mouse/gamepad input system (edge + held queries, mouse scroll/delta, up to 16 controllers with deadzone-filtered sticks)
- **Layer System** — Stack-based middleware architecture for organizing application logic
- **Event System** — Type-safe, decoupled event dispatcher (window, keyboard, mouse, gamepad)
- **ImGui Integration** — Built-in debug/overlay UI layer with docking and viewport support
- **Font Rendering** — MSDF atlas-based text rendering via `msdf-atlas-gen`
- **Asset Utilities** — Texture, shader, and buffer creation with a fluent params/builder API
- **Scenes & ECS** — entity-component scenes with `ScriptableEntity` behaviours and a `SceneManager` for multi-scene games; supports both 2D and 3D entities (ECS backend kept internal)
- **2D Physics** — Box2D-backed rigid-body simulation wired into the ECS (`RigidBody2D` / `BoxCollider2D` / `CircleCollider2D` components, gravity, forces/impulses; physics backend kept internal)
- **3D Physics & Scene** — Jolt-backed `Physics3D`, usable standalone or wired into the ECS (`Transform3D` / `MeshRenderer` / `RigidBody3D` / `Box`+`SphereCollider3D` components), with 3D meshes drawn through `Renderer3D` and a perspective camera (physics backend kept internal)
- **3D Lighting** — forward-lit `Renderer3D` with coloured directional, point and spot lights (up to 32 point/spot lights per scene, the most relevant picked each frame), ambient light, Blinn-Phong specular, and lit materials with emissive and an albedo texture. Lights are ECS components (`PointLightComponent` / `SpotLightComponent` / `AmbientLightComponent` / `DirectionalLightComponent`), and the lit shader hot-reloads in Debug builds when asset hot-reload is enabled
- **Transform Hierarchy** — 3D and 2D parent-child transforms (`Entity::SetParent`), world values computed per pass, subtree destroy/duplicate, and physics that follows parents
- **Shadows** *(v0.9)* — cascaded sun shadows, point and spot light shadows on a budget of slots, skinned casters, and gameplay shadow queries answered by the renderer's own lookup (`Scene::GetLightVisibility`)
- **Post-processing** *(v0.9)* — an HDR scene target with tone mapping (a `Soft` curve that leaves everything below 0.8 untouched, ACES, Khronos Neutral), bloom and ambient occlusion, per camera through `PostProcessComponent`
- **GPU Particles** *(v0.9)* — compute-simulated emitters with shapes, forces, curl noise, colour over life, sprites and soft edges, as ECS components, fired straight from animation events; a live effect editor in F4
- **Compute & Profiling** *(v0.9)* — compute shaders and storage buffers, GPU pass timers in an F8 tab, and Tracy behind premake's `--profile`
- **Skeletal Animation** — skinned glTF/FBX models drawn with GPU skinning; an `Animator` with cross-fades, `Blend1D` blends, masked layers and one-shots; clip events (code or a `.events` file beside the model) delivered to scripts; joint sockets; retargeting by joint name; models and their events hot-reload in place; an F7 Animation tab
- **Throughput** *(v1.0)* — frustum and distance culling for meshes, shadow casters, skinned meshes and 2D; automatic GPU instancing of repeated meshes; `Static` geometry baked into culled cells and rebaked on change; per-entity `SurfaceOverride`s instead of a material each; a skin palette arena for 1024 skinned instances and animation LOD for culled animators
- **Stability** *(v1.0)* — per-user logs that keep the last five runs, a crash handler that logs a backtrace (Linux) or writes a minidump (Windows), `FatalError`, doctest unit tests, and CI that runs every test case on Linux (llvmpipe, ASan) and on DX11/DX12 (WARP)
- **Saves & Settings** *(v1.0)* — `SaveData` (a typed tree written as JSON, atomically, with a backup), save slots, `Settings` for display, audio and input, and windowed, borderless and exclusive fullscreen modes with the monitor's mode list
- **A stable API** *(v1.0)* — SemVer from 1.0.0 ([versioning](docs/versioning.md)), one lifetime rule ([conventions](docs/conventions.md)), and a Doxygen reference with a line on every public declaration

## Documentation

Usage guides for building games with the engine live in [docs/](docs/README.md):

- [Getting Started](docs/getting-started.md) — prerequisites, linking the `.lib` + headers, and a minimal app
- [Application & Layers](docs/application-and-layers.md) — entry point, lifecycle, input, events
- [2D Rendering](docs/rendering-2d.md) — quads, circles, text, textures, fonts
- [Scenes & ECS](docs/scenes-and-ecs.md) — entities, components, systems, and scene management
- [2D Physics](docs/physics-2d.md) — rigid bodies, colliders, gravity, and forces/impulses
- [3D Physics](docs/physics-3d.md) — the Jolt-backed `Physics3D`, standalone or ECS-integrated, including mesh colliders
- [Asset Pipeline](docs/asset-pipeline.md) — the `AssetManager`, UUID handles, async loading, and hot-reload
- [Lighting](docs/lighting.md) — directional, point and spot lights, the light budget, specular, and lit materials
- [Animation](docs/animation.md) — skinned models, the animator, blending and layers, timeline events, joint sockets, and model hot-reload
- [Shadows](docs/shadows.md), [Post-processing](docs/post-processing.md), [Particles](docs/particles.md), [Compute](docs/compute.md) and [Profiling](docs/profiling.md) — the v0.9 visuals
- [Audio](docs/audio.md) — clips, sounds, positional audio and buses
- [Performance](docs/performance.md) — culling, static geometry, instancing, surface overrides and animation LOD
- [Saves & Settings](docs/saves-and-settings.md) — `SaveData`, save slots, `Settings` and window modes
- [Distribution](docs/distribution.md) and [Shipping](docs/shipping.md) — asset packages, the executable's name and icon, notices, logs and crash reports
- [Versioning](docs/versioning.md), [Conventions](docs/conventions.md) and [Migrating to 1.0](docs/migrating-to-1.0.md) — what 1.x promises and how to upgrade from 0.9

The API reference is built from the headers with Doxygen (`doxygen docs/Doxyfile`, see [Conventions](docs/conventions.md#documentation)) and published to GitHub Pages from master.

## Roadmap

Currently at **v1.6.1**: the engine release packages now carry the networking module (its lib, its headers and DingoNet's), so a game on the prebuilt packages can link it. It sits on v1.6.0: the scene, physics and layer seams the optional networking module builds on ([networking](docs/networking.md)), with LAN co-op in *Hearthvale*, and a performance pass: shadow casters drawn only into the views they reach, cached material bindings, 3D physics on the shared job pool, input polled after the frame wait, and Vulkan present and frame-timing fixes. It sits on v1.5.0: baked global illumination from irradiance probe volumes ([global illumination](docs/global-illumination.md)), auto exposure, colour grading with 3D LUTs, and opt-in HDR10 and scRGB display output, all shown in *Dustlight*. It sits on v1.4.0: scenes saved to `.dscene` files and prefabs spawned from `.dprefab` ([scene files](docs/scene-files.md)), opt-in PCSS soft shadows and a hard filter, soft shadows in fog, output dither, a performance pass over shadows, fog, animation and physics, and an engine layered by folder with layer-owned events. It sits on v1.3.4: FXAA and MSAA anti-aliasing for the 3D pass, with or without the HDR post chain. It sits on v1.3.3: PBR materials gain a per-material ambient floor and two-sided normals, and the day/night cycle gains moon shadows and a night ambient. It sits on v1.3.2: linear distance fog stays on under volumetric fog. It sits on v1.3.1: a day/night cycle with a moon and stars, ground-plane falloff for point lights, PBR flat normals, a sky-lit fog ambient, and deferred texture uploads. It sits on v1.3.0: opt-in PBR materials, HDR environments with a skybox and image-based lighting, a procedural sky that follows the sun, froxel volumetric fog with local fog volumes, a DingoUI text field, and the *Dustlight* showcase. It sits on v1.2.1: game components, typed views and fixed systems in the Scene ECS, rumble on PlayStation pads and on Linux, and a fix attempt for the Linux X11 close hang. It sits on v1.2.0: opt-in crash and error reporting to a Sentry-compatible server, compiled into every Release and Distribution build, and windowed apps that close cleanly on SIGTERM or Ctrl+C. It sits on v1.1.0, the first minor release under SemVer: 3D constraints with motors and break limits, collision groups, active ragdolls driven toward the animated pose, an opt-in fixed simulation tick with render interpolation, and microphone capture. It sits on v1.0.0, the first release with a stable API: SemVer from here ([versioning](docs/versioning.md)), culling, GPU instancing and static geometry for big scenes, per-user logs and a crash handler, saves, settings and display modes, DingoUI (a game UI framework), and a Doxygen reference over the public headers. *Hearthvale*, a cozy farm and build sim drawn entirely through DingoUI, is the release game. Games built on v0.9.x start at [Migrating to 1.0](docs/migrating-to-1.0.md). Under it, v0.9.1 builds and runs the engine and every example on Linux, ships each game as one encrypted `.dpak` package, and takes the rest of what *Headstone* asked for: runtime VSync, audio buses, fog, translucent 3D materials, physics sensors and query filters, root motion and animation event payloads. It also closes every open bug issue since v0.9.0. That sits on v0.9.0: cascaded and local shadows, a post chain with tone mapping, bloom and AO, and GPU particles, shown in the *Candlewick* and *Marionette* upgrades. Before them, v0.8.3 closed every open bug issue and added text rotation, scenes rendered into textures and gamepad rumble, v0.8.2 let DirectX 12 start on a machine without a GPU and v0.8.1 fixed back-face culling for custom materials. All three sit on v0.8.0: the animation engine work (skinned models, an animator with blending, layers and timeline events, joint sockets, and in-place model hot-reload) and its example game, *Marionette*. Before it, v0.7.0 shipped the lighting engine and *Candlewick*, v0.7.1 the transform hierarchy, and v0.7.2 a choice to keep updating in the background (`UpdateInBackground`). Every milestone ships with an example game that exercises it — see
[ROADMAP.md](ROADMAP.md) for the full plan, the point releases (v0.4.1–v0.4.3, v0.5.1, v0.6.1–v0.6.3, v0.7.1–v0.7.2, v0.8.1–v0.8.3, v0.9.1, v1.2.1, v1.3.1, v1.3.2, v1.3.3, v1.3.4) and what each
example is built to demonstrate.

| Version | Milestone | Example game | Status |
|---|---|---|---|
| v0.1 | Core Foundation — windowing, input, basic rendering pipeline | `FlappyBird` | shipped |
| v0.2 | Extended Rendering Pipeline — D3D11/D3D12 back-ends, `Renderer3D`, render thread | `Breakout3D` | shipped |
| v0.3 | Scenes & ECS | `SpaceInvaders` | shipped |
| v0.4 | Physics & Collision — Box2D 2D and Jolt 3D, then 3D inside the ECS | `AngryBirds`, `DungeonCrawler3D` | shipped |
| v0.5 | Audio & Gameplay-Grade Physics — miniaudio, character controller, ray/shape casts | `EchoVault` | shipped |
| v0.6 | Asset Pipeline & Hot-Reload — `AssetManager`, async loading, live reload | `ArenaShooter` | shipped |
| v0.7 | Lighting & Shading — point/spot lights on a capped forward multi-light path, specular | `Candlewick` | shipped |
| v0.7.1 | Transform Hierarchy — parent-child transforms in 3D and 2D, world-space rendering, lights, audio and physics | `DungeonCrawler3D`, `EchoVault` | shipped |
| v0.8 | Animation & Character Fidelity — GPU-skinned meshes, clips, blending and layers, timeline events, joint sockets | `Marionette` | shipped |
| **v0.9** | **Shadows, Post-processing & VFX** — cascaded and local shadows, tone mapping, bloom, AO, GPU particles | `Candlewick`, `Marionette` upgrades | shipped |
| v0.9.1 | Linux & Asset Packing — the engine and every example on Linux, games shipped as one encrypted `.dpak`, *Headstone*'s requests | every example | shipped |
| v1.0.0 | Stability, Performance & Polish — culling, instancing, static geometry, crash reports, saves, DingoUI, a stable documented API | *Hearthvale* (full release) | shipped |
| v1.1.0 | Joints, Ragdolls & Fixed Tick — 3D constraints, motors and break limits, collision groups, active ragdolls, a fixed simulation tick, microphone capture | — (test app cases) | shipped |
| v1.2.0 | Crash Reporting — opt-in crash and error reports through sentry-native in every Release and Distribution build, a clean exit on stop signals | — | shipped |
| v1.2.1 | Game Components & Pad Rumble — game data in the Scene ECS with typed views and fixed systems, PlayStation and Linux pad rumble, an X11 present fix | — | shipped |
| v1.3.0 | PBR, Environments & Volumetric Fog — opt-in PBR, HDR skybox and IBL, a procedural sky, froxel fog with local volumes, a text field | *Dustlight* | shipped |
| v1.3.1 | Day/Night Cycle & Lighting Options — a sun and moon clock with stars, point-light ground falloff, PBR flat normals, sky-lit fog | — | shipped |
| v1.3.2 | Linear Fog Under Volumetric Fog — distance fog is applied over froxel fog again | — | shipped |
| v1.3.3 | PBR Ambient Floor, Two-sided Normals and Moonlit Nights — `AmbientFloor`, `TwoSidedNormals`, moon shadows, night ambient | — | shipped |
| v1.3.4 | Anti-aliasing — FXAA Low/Medium/High and MSAA 2x/4x/8x on the 3D pass, a Dustlight picker | — | shipped |
| v1.4.0 | Scene Files, Soft Shadows & a Performance Pass — `.dscene` files and `.dprefab` prefabs, PCSS soft shadows, soft fog shadows, output dither, a shadow tile cache and parallel animation, an engine layered by folder | `DungeonCrawler3D` upgrade | shipped |
| v1.5.0 | Global Illumination, Auto Exposure, Colour Grading & HDR Output — baked irradiance volumes, a GPU-histogram auto exposure, parametric grading and 3D LUTs, HDR10 and scRGB swap chains | `Dustlight` upgrade | shipped |
| v1.6.0 | Networking Seams & a Frame-Pacing Pass — scene and physics seams for the networking module, per-view shadow draws, cached material bindings, a shared physics job pool, lower input latency, Vulkan present fixes | *Hearthvale* LAN co-op (networking module) | shipped |
| v1.6.1 | The networking module in the release packages — its lib, headers and DingoNet's headers in every engine package | — | shipped |

**Shipped out of band**: **scripting** (C# or Lua) and **networking/multiplayer** are optional
**modules** layered onto a released engine rather than numbered milestones — neither blocks the
version train, and no single-player game carries a transport layer it never uses. Online co-op is
therefore not part of the 1.0 launch.

## Getting Started

**Prerequisites**
- Windows 10/11 with Visual Studio 2026, Linux (x86-64; verified on Ubuntu 24.04) with GCC 13 or newer, or macOS on Apple silicon with Apple clang and [Homebrew](https://brew.sh)
- [Vulkan SDK](https://vulkan.lunarg.com/) 1.4 installed and the `VULKAN_SDK` environment variable set (on Linux, LunarG's tarball and its `setup-env.sh`; distro packages are too old; on macOS, `Generate-macOS.sh` sets up Homebrew's Vulkan loader, MoltenVK and shader tools instead)

**1. Clone the repository**

```bash
git clone --recursive https://github.com/KingoBoiii/DingoEngine.git
```

If cloned non-recursively, fetch submodules afterwards:

```bash
git submodule update --init
```

**2. Generate project files**

On Windows, run [Generate-Windows.bat](Generate-Windows.bat) from the root directory. This will invoke Premake5 and produce a Visual Studio solution with all projects and dependencies configured.

On Linux, first build assimp 6.0.4 as a static library into `vendor/assimp/lib/linux-x86_64/` (see [Getting Started](docs/getting-started.md#option-a--integrate-from-source-recommended)), then run [Generate-Linux.sh](Generate-Linux.sh), which runs the repo's premake (`vendor/premake/bin/premake5 gmake`). VS Code users get Linux build tasks and gdb launch entries in `.vscode`.

On macOS (Apple silicon), run [Generate-macOS.sh](Generate-macOS.sh): it installs the Vulkan loader, MoltenVK and shader tools through Homebrew, builds premake and a static assimp once, writes `build/macos-env.sh` and generates makefiles.

**3. Build & run**

On Windows, open the generated `DingoEngine.slnx` in Visual Studio, set one of the example projects (`FlappyBird`, `Breakout3D`, `DungeonCrawler`, `SpaceInvaders`, `AngryBirds`, `DungeonCrawler3D`, `EchoVault`, `ArenaShooter`, `Candlewick`, `Marionette`, or `Hearthvale`) as the startup project, and build.

On Linux, run `make -j"$(nproc)" config=debug` (or `release`, `distribution`, `debug-asan`; add a project name to build just that one), then start an example from its own directory so its `assets/` resolve:

```bash
cd examples/FlappyBird && ../../build/bin/Debug-linux-x86_64/FlappyBird/FlappyBird
```

Linux has been verified headless on Mesa's software Vulkan driver; real GPUs and desktops are still being validated (see [LINUX-SUPPORT.md](LINUX-SUPPORT.md)).

On macOS, `source build/macos-env.sh`, then `make -j"$(sysctl -n hw.ncpu)" config=debug` and start an example the same way from `build/bin/Debug-macosx-AARCH64/`. Vulkan runs on Metal through MoltenVK; see [Getting Started](docs/getting-started.md#option-a--integrate-from-source-recommended).

**Standard launch flags.** Every app on the engine reads these, and they override what the app set in its `ApplicationParams` ([Application & Layers](docs/application-and-layers.md#command-line-arguments)):

| Flag | Does |
|---|---|
| `--graphics=vulkan\|dx11\|dx12\|headless` | Picks the back-end (`headless` only for apps written for it) |
| `--window=WxH` | Starts windowed at that client size (640x360 to 16384x16384) |
| `--no-vsync` | Keeps VSync off for the whole run |
| `--log-here`, `--log-dir=<path>`, `--save-dir=<path>`, `--vulkan-validation[=off]` | Where logs and saves go, and the Vulkan validation layer ([Shipping](docs/shipping.md)) |

## Examples

| Project | Description |
|---|---|
| `FlappyBird` | Complete 2D game — sprites, input, collision, audio, score rendering |
| `Breakout3D` | 3D Breakout — perspective camera, mesh rendering, manual AABB collision |
| `DungeonCrawler` | Top-down 2D slice — tile collision, chasing enemies, melee combat, loot |
| `SpaceInvaders` | Scene/ECS showcase — EnTT entities and a multi-scene `SceneManager` |
| `AngryBirds` | 2D physics showcase — slingshot launching, destructible block towers, and pig targets on the Box2D-backed physics world |
| `DungeonCrawler3D` | 3D dungeon-crawler prototype — the first ECS-integrated 3D scene: **procedurally generated** dungeons (rooms + corridors), player/enemies/walls as `RigidBody3D` entities on the Jolt-backed `Physics3D`, **melee combat** (SPACE) with enemy health + a player health bar, treasure to collect, a follow camera, drawn via `Renderer3D`; the level is a `.dscene` shell plus `.dprefab` prefabs (see [Scene files and prefabs](docs/scene-files.md)), with a `--check` self-test; run with `--night` for a dark dungeon lit by a lantern and point-lit treasure |
| `EchoVault` | v0.5 showcase — capsule **character controller** on floating platforms (slopes, stairs, moving kinematic platforms), ray/shape-cast gameplay (patrolling sentry line-of-sight), and **3D positional audio** you navigate by, with full gamepad play; since v0.7 its orbs and sentries are lit emissive materials that carry point lights |
| `ArenaShooter` | v0.6 showcase — wave-based top-down shooter driven entirely by the **`AssetManager`**: async loading behind a progress bar, all sprites/audio/fonts via UUID handles, and **live hot-reload** (edit `assets/shaders/background.glsl` or a sprite PNG while it runs) |
| `Candlewick` | v0.7 showcase — a stealth crawl through a dark keep where every light is a gameplay object: the lantern you carry is a **point light whose radius is your oil**, **wardens** carry point lights and see through **spot-light vision cones** tested with the renderer's own light query (`GetLightAttenuation`), so the cone drawn on the floor is the cone that catches you, a **game-side light budget** keeps the decorative flames and the gameplay lights inside the engine's 32, and **lit emissive braziers** (hold to light) are the checkpoints; light the Chapel altar to win. Move with WASD / arrows / left stick, snuff or relight the lantern with Q / (X), hold E / (A) beside a brazier, pause with Esc / Start; synthesised 3D positional audio, full gamepad play, and `--debug-cone` to draw what the wardens test. The v0.9 upgrade: every gameplay light **casts shadows you can hide in** (wardens and braziers ask the renderer's own shadows through shadow probes), tone mapping and bloom on the flames, particle flames, embers and smoke, and AO |
| `Marionette` | v0.8 showcase — a melee duel against three escalating opponents where no combat timing lives in code: every wind-up, hit window, combo window and dodge's invulnerability is a **timeline event** in a `.events` file beside the clips, swords and hit spheres ride **joint sockets**, a **masked upper-body layer** blocks while the legs keep walking, a **`Blend1D`** locomotion blend feeds positional footsteps from step events, and **one set of clip libraries** is retargeted onto four characters. Three AI tiers read the opponent's wind-up through a reaction delay and parry, block or dodge it; edit a `.events` file while it runs (`--hot-reload`, or `--live-edit-demo`) and the fight changes live. Move with WASD / left stick, light attack J / left mouse / X, heavy K / right mouse / Y, hold Shift / right bumper to block (tap to parry), dodge with Space / A, pause with Esc / Start; `--debug-hitbox` draws the hit and hurt spheres, `--check` runs its built-in checks, and `--autoplay` or `--tournament=N` play AI against AI. The v0.9 upgrade: footfall dust and blade trails fired **straight from the clips' events** (`ParticleEventComponent`), sparks where a blade lands, a parry flash that blooms, knock-out dust, particle braziers, and a moon and braziers casting the fighters' skinned shadows, with tone mapping and AO |
| `Hearthvale` | v1.0 release game — a cozy farm-and-build sim: fence, plant, water and harvest through a four-season calendar with weather, build a valley of fences, houses, lamps and sprinklers, sell through the shipping bin and the shop, and befriend villagers and tend animals. Stress-tests culling, instancing and static geometry with hundreds of placed objects, **DingoUI** for every screen, **saves** with slots and a `.bak` fallback, a day/night sun with lanterns, and skinned villagers; play it with a gamepad or keyboard and mouse. `--check` runs nine suites (headless for the simulation ones) and `--autoplay --days=N` plays a seeded farmer bot. See [examples/Hearthvale/README.md](examples/Hearthvale/README.md). |

## Project Structure

```
include/DingoEngine/    Public API
src/DingoEngine/        Engine implementation
vendor/                 Third-party dependencies (submodules)
examples/               Example projects
```

## Dependencies

| Library | Purpose |
|---|---|
| [NVRHI](https://github.com/NVIDIAGameWorks/nvrhi) | Graphics API abstraction (Vulkan / D3D11 / D3D12) |
| [GLFW](https://github.com/glfw/glfw) | Windowing and input |
| [GLM](https://github.com/g-truc/glm) | Math (vectors, matrices, quaternions) |
| [spdlog](https://github.com/gabime/spdlog) | Logging |
| [Dear ImGui](https://github.com/ocornut/imgui) | Debug UI |
| [stb](https://github.com/nothings/stb) | Image loading |
| [msdf-atlas-gen](https://github.com/Chlumsky/msdf-atlas-gen) | Font SDF atlas generation |
| [EnTT](https://github.com/skypjack/entt) | Entity-component system (scenes) |
| [Box2D](https://github.com/erincatto/box2d) | 2D rigid-body physics simulation |
| [Jolt Physics](https://github.com/jrouwe/JoltPhysics) | 3D rigid-body physics simulation |
| [assimp](https://github.com/assimp/assimp) | Model loading (glTF, FBX, OBJ...) |
| [miniaudio](https://miniaud.io) | Audio playback, positional audio and buses |
| [nlohmann/json](https://github.com/nlohmann/json) | Save data and settings |
| [Tracy](https://github.com/wolfpld/tracy) | Profiler (builds made with `--profile` only) |
| [shaderc](https://github.com/google/shaderc), [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) | Shader compilation (from the Vulkan SDK) |
| [doctest](https://github.com/doctest/doctest) | Unit tests (never shipped) |

Every component a game ships with, and its licence, is in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md), which the release packages carry beside each game.

## Credits

On-screen text in the examples and the test app: [Inter](https://rsms.me/inter) by Rasmus Andersson — SIL Open Font License 1.1, with its licence beside the font in each `assets/`.

*Marionette*'s characters, weapons and animations: KayKit by Kay Lousberg, [www.kaylousberg.com](https://www.kaylousberg.com) — CC0. Each pack's licence text is kept in `examples/Marionette/assets/`.

*Hearthvale*'s art and sound: [Kenney](https://www.kenney.nl) (Nature Kit, Survival Kit, Fantasy Town Kit, Cube Pets, Interface Sounds, RPG Audio) and KayKit (Adventurers, Character Animations) by Kay Lousberg, [www.kaylousberg.com](https://www.kaylousberg.com) — all CC0; the heading font is [Fredoka](https://github.com/hafontia/Fredoka-One) — SIL Open Font License 1.1. Each pack's licence text is kept beside it in `examples/Hearthvale/assets/`. Its music and ambience are synthesized, not recordings.

The test app's Fox (`test/assets/models/Fox`): model by PixelMannen, rigging and animation by @tomkranis, glTF conversion by @AsoboStudio with @scurest — CC-BY 4.0, from the [Khronos glTF Sample Models](https://github.com/KhronosGroup/glTF-Sample-Models/tree/main/2.0/Fox).
