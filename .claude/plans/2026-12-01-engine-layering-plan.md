**Status**: proposed (owner wants the layering, 2026-12-01; no step started)

# Engine layering: folders as layers, in one project

## Context

The owner wants the engine to keep a clear architecture: each layer knows only the layers below it. The engine stays **one project and one library** (`DingoEngine`); the layers are its folders. The folders already read as layers, but some files sit in the wrong folder and some includes point the wrong way.

**Decisions (owner, 2026-12-01):**
- One project. No separate static libraries, no separate repositories.
- Layers are folders. Step 1 cleans `Core/` so it holds only core code.
- No one facade class per layer. A layer's interface is its headers; abstract interfaces stay where a vendor or backend sits behind them (`Physics3D`, `AudioEngine`, `GraphicsContext`).

**Decisions to confirm:**
- D1 The top-layer folder is named `Runtime/`.
- D2 `Core/Input.*` calls GLFW directly (17 calls): move to `Windowing/`, or keep in Core.
- D3 `Core/PerspectiveCamera.h` and `Core/Ray.h`: keep in Core as math, or move to `Graphics/`.
- D4 Moved public headers leave a one-line forwarding header at the old path (`DingoEngine/Core/Application.h` includes `DingoEngine/Runtime/Application.h`), so games keep compiling. The forwarding headers are removed in 2.0 (SemVer: a removed include path is a breaking change).
- D5 The layer check (step 3) is a Python 3 script; engine-internal headers are named in its config, not renamed.
- D6 Event types get an open id (one per class, no central list) next to the existing `EventType` enum, which stays for the built-in window and input events until 2.0.
- D7 Events raised by layers are queued and delivered at fixed points in the frame (recommended), not sent immediately. Window and input events stay immediate, as today.

## The layers

A file may include headers only from its own layer or a lower one. Siblings on one level may not include each other.

| Level | Layer (folder) |
|---|---|
| 0 | `Core/`, `Events/`, root headers (`Log.h`, `Assertion.h`, `Version.h`, `Common.h`, `BuildInfo.h`) |
| 1 | `Windowing/`, `Audio/`, `Physics/` |
| 2 | `Graphics/` |
| 3 | `Asset/` |
| 4 | `Scene/` |
| 5 | `UI/` |
| 6 | `ImGui/` |
| 7 | `Runtime/` (new, step 1), plus `EntryPoint.h` |

Inside a layer, headers come in three tiers: **public** (`include/DingoEngine/<Layer>/`, any higher layer and games), **engine-internal** (a short named list of `src/` headers higher layers may use; `Graphics/Renderer3DAccess.h` is the model), and **private** (the rest of `src/<Layer>/`, only that layer).

## Where the engine stands (counted 2026-12-01)

Wrong-way links:
1. Top-layer files live in `Core/` and include every layer: `Application.h/.cpp`, `Settings.h/.cpp`, `Layers/EmptyLayer.*`, `EntryPoint.cpp`.
2. Core → Application: `Core/SaveData.cpp:696-697` calls `Application::Get().GetSaveDirectory()`.
3. Graphics → Asset: 13 Graphics files include `Asset/AssetPath.h` or `Asset/UnmanagedShaderWatch.h`.
4. Audio → Asset: `Audio/MiniAudio/MiniAudioEngine.cpp` → `Asset/AssetPath.h`.
5. Graphics → UI: `Graphics/NVRHI/NvrhiTexture.cpp` → `UI/DingoUI/DingoUITextureHook.h`.
6. Windowing → Graphics: `Windowing/Window.cpp` → `Renderer.h`, `GraphicsContext.h`, `RendererBackend.h`.
7. Physics → Graphics: `Physics/3D/JoltPhysics/JoltPhysics3D.cpp` → `Graphics/Mesh.h`.

52 cross-layer includes of another layer's private `src/` headers: UI 14, ImGui 7, Asset 7, Graphics 7, Application 7, Scene 5, Audio 2, Physics 1, Windowing 1. Most-shared: `Core/PathText.h`, `Core/CrashHandler.h`, `Core/FileReaders.h`.

## Step 1: clean the Core folder (one session)

Fixes links 1 and 2. No premake change: the project already globs `src/**` and `include/**`.

1. Move to `Runtime/`:
   - `include/DingoEngine/Core/Application.h`, `Settings.h` → `include/DingoEngine/Runtime/`
   - `src/DingoEngine/Core/Application.cpp`, `Settings.cpp`, `EntryPoint.cpp`, `Layers/EmptyLayer.h/.cpp` → `src/DingoEngine/Runtime/`
2. Forwarding headers at the old public paths (D4), each with its `///` line so Doxygen stays clean.
3. Update every include of the moved headers in `src/`, `include/`, `test/`, `examples/`, `tools/` to the new path (mechanical sweep).
4. Link 2: an `Internal` setter in Core (e.g. `Internal::SetSaveDirectory(path)`) that `Application` calls at start-up; SaveData keeps its current fallback when nothing was set.
5. D2 and D3 moves, if the owner chooses them, the same way (move, forwarding header, include sweep).
6. Docs: `docs/*.md` pages that name `Core/Application.h` or `Core/Settings.h`, `.claude/reference/engine-patterns.md`, `.claude/reference/project-history.md` (source tree).

**Verify:** full Linux Debug build (a public header moved, so every project builds), `doxygen docs/Doxyfile` with an empty `warnings.txt`, the save-data test case and unit tests. The owner builds the solution with MSBuild on Windows (regenerate with premake first, since files moved) and runs one backend.

## Step 2: layer-owned events (one session)

**Today.** `Event`, `EventDispatcher` and every event type live in `include/DingoEngine/Events/` (Core). Only `Windowing/Window.cpp` raises events, through the `EventCallback` that `Application` installs (`Core/Application.cpp:226`). `Application::OnEvent` (`:383`) handles close, resize and focus, then walks the layer stack top-down and stops at `Handled` (`:391`). Two things block other layers from adding events: `EventType` is a closed enum in Core (`Events/Event.h`), so a new event would make Core name it; and nothing but Window can reach `Application::OnEvent`.

**Rule.** Core owns the machinery (`Event`, `EventDispatcher`, `Handled`, delivery). Each event type lives in the layer that raises it, e.g. `include/DingoEngine/Scene/Events/SceneLoadedEvent.h`, `include/DingoEngine/Asset/Events/AssetReloadedEvent.h`. Only things several layers or the game care about become events (scene loaded, asset hot-reloaded, settings changed, device lost); one-system hooks stay where they are (script `OnConstraintBroken`, `GetSensorOverlaps`).

**Steps:**
1. D6: an open per-class event id (e.g. the address of a static tag in each class, set up by a `DE_EVENT_CLASS_ID`-style macro; the engine is one binary, so it is unique). `EventDispatcher::Dispatch` compares ids. The built-in events get ids through `DE_EVENT_CLASS_TYPE`, so existing layers and games keep working unchanged.
2. A delivery path in Core that any layer can post to without knowing `Application`: `Internal::PostEvent(...)` into a queue, drained by `Application` through the same `OnEvent` path. `Application` drains it at fixed points: after `Scene::OnUpdate` and at the start of the next frame (D7).
3. No event types are added in this step; the first ones arrive with the feature that needs them.
4. Docs: the events page in `docs/` (how a layer adds an event type, when to use one), `.claude/reference/engine-patterns.md` "Events".

**Verify:** a doctest case in `test/UnitTests` (ids are unique per class, `Dispatch` matches only its type, a posted event is delivered once and in order). Full Linux build (public header), Doxygen clean. SemVer: additions only, so a minor release.

## Step 3: the layer check (about 1 hour)

1. `scripts/check-layers.py`: maps every engine file to a level by its folder, reads each `#include "DingoEngine/..."`, and reports an include from a higher level or a sibling, and an include of another layer's private header.
2. `scripts/layer-exceptions.txt`: today's violations, one `file -> header` per line. The check fails on a violation not listed and on a listed line that no longer occurs, so the list only shrinks.
3. `lint.yml`: run it on every PR (text scan, no build).
4. `.claude/rules/engine-invariants.md`: the layer table and the three tiers.
5. Verify: passes on master; a test include of `Graphics/Renderer.h` from a Core file fails it.

## Step 4: move the shared helpers down

`Asset/AssetPath.h` and `Asset/UnmanagedShaderWatch.h` move to `Core/` (fixes links 3 and 4). Decide per Core header used across the engine (`PathText.h`, `CrashHandler.h`, `FileReaders.h`, `IO.h`, `CacheManager.h`) whether it goes on Core's engine-internal list. Delete the matching exception lines.

## Step 5: invert the remaining upward links

- Graphics → UI: UI registers the texture hook as a callback with Graphics.
- Windowing → Graphics: the window reports resize and VSync through a callback the renderer registers.
- Physics → Graphics: Jolt mesh shapes take vertex and index spans instead of `Mesh`.

## Step 6: sort the remaining private includes

Each remaining exception either promotes its header to its layer's engine-internal list (real engine coupling, e.g. ImGui drawing through NVRHI) or stops including it. Ends with an empty exceptions file.

## Parked

- Slim `Application.h` with forward declarations (local rebuild time).
- `ccache` / `sccache` in `build-linux.yml` and `build-windows.yml` (CI build time).

## As built

(empty)
