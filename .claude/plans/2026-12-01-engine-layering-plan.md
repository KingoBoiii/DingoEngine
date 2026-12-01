**Status**: done on feat/engine-layering, awaiting review and PR (2026-12-01)

**Owner answers (2026-12-01):** D2/D3 all stay in Core (Input's GLFW calls are vendor, not a layer). D8 hand in at creation (Application passes AudioEngine / SceneRenderer to SceneManager and ImGuiLayer when it creates them). D9 layer check first. Finish: push and open a PR. D1, D4, D5, D7 accepted as written. D6 decided by Claude: the address of a non-const `inline static` tag (no hashing, no collision check needed).

# Engine layering: folders as layers, in one project

## Context

The owner wants the engine to keep a clear architecture: each layer knows only the layers below it. The engine stays **one project and one library** (`DingoEngine`); the layers are its folders. The folders already read as layers, but some files sit in the wrong folder and some includes and calls point the wrong way.

**Decisions (owner, 2026-12-01):**
- One project. No separate static libraries, no separate repositories.
- Layers are folders. Step 1 cleans `Core/` so it holds only core code.
- No one facade class per layer. A layer's interface is its headers; abstract interfaces stay where a vendor or backend sits behind them (`Physics3D`, `AudioEngine`, `GraphicsContext`).

**Decisions to confirm:**
- D1 The top-layer folder is named `Runtime/`.
- D2 `Core/Input.*` calls GLFW directly (17 calls; the only Core file that does): move to `Windowing/`, or keep in Core.
- D3 `Core/PerspectiveCamera.h` and `Core/Ray.h`: keep in Core as math, or move to `Graphics/`.
- D4 Moved public headers leave a one-line forwarding header at the old path (`DingoEngine/Core/Application.h` includes `DingoEngine/Runtime/Application.h`), so games keep compiling. Removed in 2.0 (SemVer: a removed include path is a breaking change). Forwarding headers need no `///` line: include-only headers such as `Events/KeyEvents.h` already pass Doxygen without one.
- D5 The layer check (step 3) is a Python 3 script; engine-internal headers are named in its config, not renamed. It must resolve the 108 bare `#include "X.h"` lines as well as `DingoEngine/...` ones.
- D6 Event types get an open id (one per class, no central list) next to the existing `EventType` enum, which stays for the built-in window and input events until 2.0. The id is the address of a **non-const** `inline static` tag, or a `constexpr` hash of the qualified class name with a collision check in the doctest. Not a const tag: `DingoEngine.vcxproj:176,212` enable COMDAT folding, which can merge identical read-only data and give two event classes one id.
- D7 Events raised by layers are queued and delivered at fixed points in the frame, not sent immediately. Window and input events stay immediate, as today.
- D8 How Scene reaches `AudioEngine` and `SceneRenderer` once `Application` is above it (link 8): handed in when the scene or `SceneManager` is created, or an accessor in the layer that owns them.
- D9 Order of the first steps. The review recommends running the layer check (step 3) first, so it measures the baseline (the hand count missed link 8) and steps 1 and 2 prove themselves by shrinking the exceptions list. The owner chose Core first; the check can still come first if the owner prefers. If it does, the four top-layer files map to level 7 by name until step 1 moves them.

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

The review confirmed the order: Asset → Audio (`Asset/AssetManager.cpp:21`), UI → Scene and ImGui → UI all point down.

Inside a layer, headers come in three tiers: **public** (`include/DingoEngine/<Layer>/`, any higher layer and games), **engine-internal** (a short named list of `src/` headers higher layers may use; `Graphics/Renderer3DAccess.h` is the model), and **private** (the rest of `src/<Layer>/`, only that layer).

## Where the engine stands (counted 2026-12-01)

Wrong-way links (paths under `src/DingoEngine/`):
1. Top-layer files live in `Core/` and include every layer: `Application.h/.cpp`, `Settings.h/.cpp`, `Layers/EmptyLayer.*`, `EntryPoint.cpp`.
2. Core → Application: `Core/SaveData.cpp:696-697` calls `Application::Get().GetSaveDirectory()`.
3. Graphics → Asset: 13 Graphics files include `Asset/AssetPath.h` or `Asset/UnmanagedShaderWatch.h`.
4. Audio → Asset: `Audio/MiniAudio/MiniAudioEngine.cpp` → `Asset/AssetPath.h`.
5. Graphics → UI: `Graphics/NVRHI/NvrhiTexture.cpp` → `UI/DingoUI/DingoUITextureHook.h`.
6. Windowing → Graphics: `Windowing/Window.cpp` → `Renderer.h`, `GraphicsContext.h`, `RendererBackend.h`.
7. Physics → Graphics: `Physics/3D/JoltPhysics/JoltPhysics3D.cpp` → `Graphics/Mesh.h`.
8. Lower layers → Application (found by the review): `Application::Get()` is called from `Scene/SceneManager.cpp:89-90`, `Scene/Systems/AudioSync.cpp:46,104,139,149`, `Scene/SceneDebug.cpp:1119`, `ImGui/ImGuiLayer.cpp:44` and `UI/ImGui/ImGuiDebugPanels.cpp` (16 calls). `Graphics/Renderer2D.cpp:9` and `Graphics/NVRHI/NvrhiCommandList.cpp:12` include `Core/Application.h` without using it.

52 cross-layer includes of another layer's private `src/` headers: UI 14, ImGui 7, Asset 7, Graphics 7, Application 7, Scene 5, Audio 2, Physics 1, Windowing 1. Most-shared: `Core/PathText.h`, `Core/CrashHandler.h`, `Core/FileReaders.h`.

The include check cannot see `friend` declarations across layers (`include/DingoEngine/Windowing/Window.h:218`, `include/DingoEngine/Graphics/Renderer2D.h:215`); they are listed in the exceptions file by hand.

## Step 1: clean the Core folder (one session)

Fixes links 1, 2 and part of 8. No premake change: the project already globs `src/**` and `include/**`.

1. Move to `Runtime/`:
   - `include/DingoEngine/Core/Application.h`, `Settings.h` → `include/DingoEngine/Runtime/`
   - `src/DingoEngine/Core/Application.cpp`, `Settings.cpp`, `EntryPoint.cpp`, `Layers/EmptyLayer.h/.cpp` → `src/DingoEngine/Runtime/`
   - `UI/ImGui/ImGuiDebugPanels.cpp` and `UI/DebugPanels.h`: they are Application's debug panels (16 `Application::Get()` calls), so they belong to Runtime.
2. Forwarding headers at the old public paths (D4).
3. Update every include of the moved headers in `src/`, `include/`, `test/`, `examples/`, `tools/` to the new path (mechanical sweep). Delete the unused includes in `Graphics/Renderer2D.cpp:9` and `Graphics/NVRHI/NvrhiCommandList.cpp:12`.
4. Link 2: an `Internal` setter in Core (e.g. `Internal::SetSaveDirectory(path)`) that `Application` calls at start-up and clears on shutdown (`Core/Application.cpp:209`), or a restart keeps a stale directory. SaveData keeps its current fallback when nothing was set.
5. The rest of link 8 waits for D8: `SceneManager`, `AudioSync`, `SceneDebug` and `ImGuiLayer` stay on the exceptions list until then.
6. D2 and D3 moves, if the owner chooses them, the same way (move, forwarding header, include sweep).
7. Docs: `docs/*.md` pages that name `Core/Application.h` or `Core/Settings.h`, `.claude/reference/engine-patterns.md`, `.claude/reference/project-history.md` (source tree).

**Verify:** full Linux Debug build (a public header moved, so every project builds), `doxygen docs/Doxyfile` with an empty `warnings.txt`, the save-data test case and unit tests. The owner builds the solution with MSBuild on Windows (regenerate with premake first, since files moved) and runs one backend.

## Step 2: layer-owned events (one session)

**Today.** `Event`, `EventDispatcher` and every event type live in `include/DingoEngine/Events/` (Core). Only `Windowing/Window.cpp` raises events, through the `EventCallback` that `Application` installs (`Core/Application.cpp:226`). `Application::OnEvent` (`:383`) handles close, resize and focus, then walks the layer stack top-down and stops at `Handled` (`:391`). Two things block other layers from adding events: `EventType` is a closed enum in Core (`Events/Event.h`), so a new event would make Core name it; and nothing but Window can reach `Application::OnEvent`.

**Rule.** Core owns the machinery (`Event`, `EventDispatcher`, `Handled`, delivery). Each event type lives in the layer that raises it, e.g. `include/DingoEngine/Scene/Events/SceneLoadedEvent.h`, `include/DingoEngine/Asset/Events/AssetReloadedEvent.h`. Only things several layers or the game care about become events (scene loaded, asset hot-reloaded, settings changed, device lost); one-system hooks stay where they are (script `OnConstraintBroken`, `GetSensorOverlaps`).

**Design (after review):**
- **Ids:** D6. `EventType` gains a `Custom` value, returned by layer-owned events so the pure virtual `GetEventType()` (`include/DingoEngine/Events/Event.h:62`) stays satisfied; `EventDispatcher::Dispatch` compares the open id. `EventCategory` stays closed.
- **Posting:** `Internal::PostEvent(std::unique_ptr<Event>)` into a mutex-guarded queue, so asset workers, Jolt jobs and the render thread can post. Drained by swapping the queue out under the lock, like `Core/Application.cpp:674`. Payloads hold values or never-reused ids, never pointers; the comment at `include/DingoEngine/Events/Event.h:51` is reworded to say so.
- **Delivery:** posted events are notifications, so every layer receives them and `Handled` does not stop them (window and input events keep the top-down walk with `Handled`). Engine subsystems that are not layers listen through `Internal::Subscribe<T>` in Core.
- **Drain points:** scenes update inside a layer's `OnUpdate` (`Core/Application.cpp:577-581`), so Application cannot drain "after `Scene::OnUpdate`". Drain after `AssetManager::Update` (`:571`) and after the layer loop (`:581`), both while the render thread is parked; never before `BeginFrame` (`:551`). Also drain in `RunHeadless` (`:450`) and on the paused path (`:536`). Clear the queue before layers detach.
- **Timing is public behaviour:** `docs/versioning.md:20` freezes event timing through 1.x, so the drain points are documented and fixed once shipped.

**Steps:**
1. Open ids and `EventType::Custom` (D6).
2. The queue, `PostEvent`, `Subscribe<T>` and the drain points above.
3. No event types are added in this step; the first ones arrive with the feature that needs them.
4. Docs: the events page in `docs/` (how a layer adds an event type, when to use one, when it is delivered), `.claude/reference/engine-patterns.md` "Events".

**Verify:** a doctest case in `test/UnitTests` (ids are unique per class with no collisions, `Dispatch` matches only its type, a posted event is delivered once, in order, to every layer, and from another thread). Full Linux build (public header), Doxygen clean. SemVer: additions only, so a minor release.

## Step 3: the layer check (about 1 hour)

1. `scripts/check-layers.py`: maps every engine file to a level by its folder, reads each `#include` (both `DingoEngine/...` and bare `"X.h"`, D5), and reports an include from a higher level or a sibling, and an include of another layer's private header.
2. `scripts/layer-exceptions.txt`: today's violations, one `file -> header` per line, plus the `friend` declarations by hand. The check fails on a violation not listed and on a listed line that no longer occurs, so the list only shrinks.
3. `lint.yml`: run it on every PR (text scan, no build).
4. `.claude/rules/engine-invariants.md`: the layer table and the three tiers.
5. Verify: passes on master; a test include of `Graphics/Renderer.h` from a Core file fails it.

## Step 4: move the shared helpers down

Fixes links 3 and 4. Moving the headers alone is not enough: the definitions stay in `Asset/AssetManager.cpp:49,919,932`, and `Asset/UnmanagedShaderWatch.h:5` names Graphics' `Shader`.
- Move `ResolveRawAssetPath`'s definition (and `AssetPath.h`) into Core.
- Replace the shader watch with a Core file-watch callback registry that Graphics registers its shaders with.
- Decide per Core header used across the engine (`PathText.h`, `CrashHandler.h`, `FileReaders.h`, `IO.h`, `CacheManager.h`) whether it goes on Core's engine-internal list.
- Delete the matching exception lines.

## Step 5: invert the remaining upward links

- Graphics → UI: UI registers the texture hook as a callback with Graphics.
- Windowing → Graphics: the window reports resize and VSync through a callback the renderer registers.
- Physics → Graphics: Jolt mesh shapes take vertex and index spans instead of `Mesh`.
- Lower layers → Application (rest of link 8): as decided in D8.

## Step 6: sort the remaining private includes

Each remaining exception either promotes its header to its layer's engine-internal list (real engine coupling, e.g. ImGui drawing through NVRHI) or stops including it. Ends with an empty exceptions file.

## Parked

- Slim `Application.h` with forward declarations (local rebuild time).
- `ccache` / `sccache` in `build-linux.yml` and `build-windows.yml` (CI build time).

## As built

### Step 3 (run first, baseline measured before steps 1 and 2)

- `scripts/check-layers.py` (stdlib Python; config constants at its top: `LEVELS`, `TOP_LAYER_BY_NAME` for step 1 to delete, `ENGINE_INTERNAL` seeded with `Graphics/Renderer3DAccess.h`), `scripts/layer-exceptions.txt`, a `layers` job in `lint.yml`, the layer section in `.claude/rules/engine-invariants.md`.
- Bare includes resolve against the including file's directory, then `include/`, then `src/` (premake `includedirs`; the pch is `src/depch.h`). `<DingoEngine/...>` and quoted forms both count; other angle includes are ignored.
- Baseline: 98 flagged includes: 10 upward only, 15 upward and private, 73 private only, 0 sibling; plus 4 friend lines (`Window.h` lines 174, 175, 218 and `Renderer2D.h:215`). `--stats` prints them.
- Decisions: Core, Events, root headers and the pch are one level-0 layer (so `Events` and `Core` do not count as siblings and `Log.cpp` may use Core headers). A file mapped to level 7 by name is layer `Runtime`, so Application's includes of Core private headers count as private (9 today); step 1 will keep them listed until Core's engine-internal list is decided (step 4). `Window.h` lines 174-175 (`friend Application`, `friend Settings`) are listed as friends too, beyond the two the plan named. Exception lines name the resolved repo path of the header.
- Differences from the counts above: 52 private includes was a hand count; the script finds 88 private (13 are Graphics to Asset/UI, links 3 and 5; 9 are Application to Core private headers, the rest are more Core headers used by Graphics, UI and Asset). Link 8's `Application::Get()` calls show up as the includes of `Core/Application.h` (SceneManager, AudioSync, SceneDebug, ImGuiLayer; SaveData for link 2); the 16 calls in `ImGuiDebugPanels.cpp` are calls, not includes, and the file is level 7 by name. Links 1-7 all appear.
- Verified: passes on the tree; a `#include "DingoEngine/Graphics/Renderer.h"` added to `Core/Timer.cpp` failed with that line reported, then reverted.


### Step 1 (clean the Core folder)

- Moved with `git mv`: `Application.h`, `Settings.h` to `include/DingoEngine/Runtime/`; `Application.cpp`, `Settings.cpp`, `EntryPoint.cpp`, `Layers/EmptyLayer.h/.cpp`, `ImGuiDebugPanels.cpp` and `DebugPanels.h` to `src/DingoEngine/Runtime/` (`Layers/` kept as a subfolder). D2/D3: Input, PerspectiveCamera and Ray stay in Core, so plan step 1.6 is skipped. `include/DingoEngine/Core/Application.h` and `Settings.h` are one-line forwarding headers (D4). `EntryPoint.h`, `DingoEngine.h`, tests, Hearthvale, docs and `.claude/reference/engine-patterns.md` include the new paths; the unused `Application.h` includes in `Renderer2D.cpp` and `NvrhiCommandList.cpp` are deleted.
- Link 2: `Internal::SetSaveDirectory(const std::filesystem::path&)` declared in `src/DingoEngine/Core/SaveDirectory.h`, defined in `Core/SaveData.cpp` over a mutex-guarded path. The `Application` constructor sets it once `m_Params.SaveDirectory` is resolved; the destructor clears it before `s_Instance = nullptr`. `SaveSlots::GetDirectory` uses it, else its old user-data fallback; `SaveData.cpp` no longer includes `Application.h`.
- Layer check: `TOP_LAYER_BY_NAME` deleted (files live in `Runtime/`); `TOP_LAYER_FILES = {"EntryPoint.h"}` stays for the one root header. Exceptions: 98 listed + 4 friend before (one stale `Timer.cpp -> Graphics/Fake.h` test leftover removed) and 98 + 4 after. Gone: `SaveData.cpp`, `Renderer2D.cpp`, `NvrhiCommandList.cpp` includes of Application. Added: the two forwarding headers (tagged) and `Application.cpp -> Core/SaveDirectory.h` (a new Core private header, for step 4/6). Moved files' lines re-keyed to `Runtime/`; the `Window.h` friend lines now name `Runtime/`. The rest of link 8 (SceneManager, AudioSync, SceneDebug, ImGuiLayer) stays listed until D8.
- Verified on Windows: premake + MSBuild Debug x64 of the whole solution (no errors), Dingo-UnitTests 282 passed, `--test=display` on Vulkan (saves and deletes a settings slot): 0 failed, no `VUID-` or `LOG ERROR`. Doxygen not run (not installed on this machine); the Linux build was not run.

### Step 2 (layer-owned events)

- Open ids (D6): `using EventTypeId = const void*` (`include/DingoEngine/Events/Event.h:30`); `DE_EVENT_CLASS_ID()` (`:53`) declares a non-const `inline static char s_EventTypeTag`, `GetStaticTypeId()` and the `GetTypeId()` override; `DE_EVENT_CLASS_TYPE` now includes it, so built-ins have ids too; `DE_CUSTOM_EVENT_CLASS(name)` (`:59`) adds `GetEventType()` returning the new `EventType::Custom` and `GetName()`. `Event::GetTypeId()` (`:94`) is virtual, not pure, returning `nullptr`, so a hand-written subclass still compiles. `EventDispatcher::Dispatch` (`:125`) compares ids when `T::GetStaticTypeId()` exists and falls back to the enum otherwise. `EventCategory` unchanged; custom events pass `DE_EVENT_CLASS_CATEGORY(None)` (or any existing bit).
- Posting is public: `void PostEvent(std::unique_ptr<Event>)` in `include/DingoEngine/Events/EventQueue.h:13` (namespace `Dingo`, not `Internal`: layers posting their own events is the point). Null is ignored.
- Engine-internal `src/DingoEngine/Events/PostedEvents.h` (added to `ENGINE_INTERNAL` in `scripts/check-layers.py`, since Runtime includes it): `Internal::EventSubscription` (uint64, 0 = none), `SubscribeEvent(EventTypeId, std::function<void(Event&)>)`, `Subscribe<T>(std::function<void(T&)>)`, `Unsubscribe(token)`, `DeliverPostedEvents(LayerStack&)`, `ClearPostedEvents()`, `ClearEventSubscriptions()`; defined in `src/DingoEngine/Events/EventQueue.cpp` over one function-local state (queue mutex, subscription mutex). Delivery swaps the queue out under its lock, snapshots the subscriptions (shared_ptr + atomic `Active`, so an unsubscribe during delivery takes effect at once), then per event: matching subscribers, then every layer top-down with `Handled` reset before each layer.
- Drain points (`src/DingoEngine/Runtime/Application.cpp`): headless after `AssetManager::Update` (`:454`) and after the layer loop (`:461`); paused path before `RunPostExecutionCallbacks` (`:547`); windowed after `AssetManager::Update` (`:584`) and after the layer loop, before DingoUI's `EndFrame` (`:595`). `Destroy` clears the queue before `m_LayerStack.Clear()` (`:307`) and clears queue and subscriptions at its end (`:386-387`), so events posted in `OnDetach` never reach a restarted app.
- Decisions: subscribers before layers (engine state updates before the game reacts); layers top-down like window events; the paused-path drain runs while the render thread may still be presenting the last frame, the same as the window events `WaitEvents` delivers there.
- Docs: `docs/application-and-layers.md` "Your own event types (v1.4)", frame-loop step 4 and the Headless note; `.claude/reference/engine-patterns.md` "Events"; `Layer::OnEvent` and `Event` doc comments; `DingoEngine.h` includes `Events/EventQueue.h`.
- Layer check: ok, 98 listed + 4 friend, 0 new.
- Verified on Windows: premake + MSBuild Debug x64 of the whole solution (no errors, no warnings in changed files), Dingo-UnitTests 288 passed (6 new in `test/UnitTests/src/EventTests.cpp`), `--test=background` and `--test=dingoui` on Vulkan through `gpu-test.ps1`: 0 failed, no `VUID-`, no error lines. Doxygen not run (not installed); Linux build not run.

### Step 4 (move the shared helpers down)

- `ResolveRawAssetPath` and `AssetPath.h` moved to `src/DingoEngine/Core/AssetPath.h/.cpp`. It only needed `VirtualFileSystem` (already Core), so no setter was needed; behaviour is unchanged.
- The unmanaged shader watch is now a Core file-watch registry, `src/DingoEngine/Core/FileWatch.h/.cpp`: `Internal::FileWatch { Owner, Path, ReadStamp, OnChanged }`, `AddFileWatch` (one per owner, stamps now), `RemoveFileWatch(owner)`, `PollFileWatches()`, `RestampFileWatches()`, and the settle rule `ConsumeSettledStamp` moved there from AssetManager (managed assets use it too). Main thread only. `AssetManager::PollHotReload` calls `PollFileWatches()` where its own loop ran, and `SetHotReloadEnabled(true)` calls `RestampFileWatches()`: same thread, same debounce (stamp must repeat across two polls), same interval. The log line keeps its `AssetManager:` prefix.
- Graphics owns the shader side: `src/DingoEngine/Graphics/UnmanagedShaderWatch.h/.cpp` (moved from `Asset/`) keeps `WatchUnmanagedShader` / `UnwatchUnmanagedShader` and now owns `ReadShaderWriteTime` (newest of the file and its includes), which AssetManager uses for managed shaders too. Call sites only changed their include. DingoUI's batcher uses it as well, so the header is engine-internal.
- Engine-internal (added to `ENGINE_INTERNAL`): `Core/PathText.h`, `Core/FileReaders.h`, `Core/IO.h`, `Core/CacheManager.h`, `Core/CrashHandler.h` (each is a broad engine utility several layers already use; none worth hiding), plus the new `Core/AssetPath.h`, `Core/FileWatch.h` and `Graphics/UnmanagedShaderWatch.h`. The other Core private headers Runtime and UI use (`CrashReporter.h`, `InputBackend.h`, `LaunchFlags.h`, ...) stay listed for step 6.
- Layer check: 98 listed + 4 friend before, 56 listed + 4 friend after (upward 24 to 11, private 89 to 47), 0 new, 0 stale. Links 3 and 4 are gone.
- Docs: `.claude/reference/engine-patterns.md` (asset path helper), `.claude/reference/rendering.md` (shader hot-reload).
- Verified on Windows: premake + MSBuild Debug x64 of the whole solution (no errors; the one warning in a touched file, `Font.cpp:366` C4267, was already there), Dingo-UnitTests 292 passed (4 new in `test/UnitTests/src/FileWatchTests.cpp`: settle rule, missing file, restamp, one watch per owner, `ResolveRawAssetPath` passthrough), `--test=asset manager` and `--test=animation` on Vulkan with validation through `gpu-test.ps1`: 0 failed, no `VUID-`, only the known expected error lines. While the animation test ran, the mtimes of `Renderer3D_Lit.glsl`, `DingoUI.glsl`, `Renderer3D_Pbr.glsl` and `Fullscreen.glsl` were bumped every 6 s (restored after): the log shows the unmanaged Graphics and DingoUI shaders hot-reloading through the registry. Linux build and Doxygen not run.

### Step 5 (invert the remaining upward links)

- Graphics → UI: `src/DingoEngine/Graphics/TextureDestroyedHook.h` (engine-internal): `Internal::TextureDestroyedCallback` (a plain function pointer), `SetTextureDestroyedCallback` and `NotifyTextureDestroyed`, defined over an atomic pointer in `Graphics/Texture.cpp:225-234`. `NvrhiTexture.cpp:230,235` call `NotifyTextureDestroyed` on the destroying thread, as before. `DingoUIContext` sets its file-local `ForgetDestroyedTexture` in its constructor (`DingoUIContext.cpp:61`) and clears it in its destructor (`:82`), alongside `s_Context`, so the behaviour is the same as the old `s_Context` check. `UI/DingoUI/DingoUITextureHook.h` is deleted.
- Windowing → Graphics: Window.cpp only called `RendererBackend::QueueVSync` from `SetVSync`; `GraphicsContext.h` and `Renderer.h` were unused. `Window` gains a private `SetVSyncCallback(std::function<void(bool)>)` and `m_VSyncCallback` (`include/DingoEngine/Windowing/Window.h:172,185`); `Window::SetVSync` calls it (`Window.cpp:207`); `Application::Initialize` sets it to `QueueVSync` right after creating the window (`Runtime/Application.cpp:231`), before the swap chain or renderer exist (QueueVSync was already a no-op then). Resize needed no change: it already reaches the swap chain only through `WindowResizeEvent` and `Application::OnEvent`, so event order and timing are untouched.
- Physics → Graphics: `src/DingoEngine/Physics/3D/MeshColliderSource.h` (engine-internal): `Internal::MeshColliderSource { GetId, CopyPositions, GetIndices }` and `Set/GetMeshColliderSource`, stored in `Physics/3D/Physics3D.cpp:24`. `Graphics/Mesh.cpp:17-31` sets it at static initialisation (every Mesh calls `Mesh::AllocateId` in that file, so it is linked and set before any Mesh exists). `BuildMeshShape` takes `std::span<const glm::vec3>` positions and `std::span<const uint32_t>` indices (`JoltPhysics3D.cpp:497`); the shape caches still key on `Mesh::GetId()`. Public `RigidBodyParams3D::Mesh` is unchanged (games set it directly: Candlewick, the constraint test), so no Scene adapter was needed and the public API does not change. Positions are copied once per cache miss.
- Link 8, ImGui: `ImGuiLayer(GLFWwindow*, const ImGuiParams&)` (`src/DingoEngine/ImGui/ImGuiLayer.h:15`, engine-private); Application passes `m_Window->GetNativeWindowHandle()` (`Application.cpp:292`). The `friend class ImGuiLayer` in `Window.h` is now unused; its exception line is left for step 6.
- Link 8, Scene: engine-internal slot `src/DingoEngine/Scene/SceneServices.h/.cpp`: `Internal::SceneServices { AudioEngine* Audio; SceneRenderer* Renderer; }` (null Renderer = headless), `SetSceneServices`, `ClearSceneServices`, `GetSceneServices`, a plain static (every reader is on the main thread: scene update, entity destroy, the F9 panel). `Application::Initialize` sets it after the audio engine starts (`Runtime/Application.cpp:266`; the SceneRenderer already exists or is null when headless); `Destroy` clears it after the layers and the AssetManager are gone, just before audio is deleted (`:325`), so a static-lifetime scene destroyed later sees null where it used to see `!HasInstance()`. Readers: `SceneManager::OnRender` renders only with a Renderer (`SceneManager.cpp:89`); `AudioSync` skips audio calls without an engine (`SyncListenerAndSources` and `PlaySource` return early, `StopSource`/`StopAllSources` just drop the runtime handle); `SceneDebug.cpp:1121` shows Playing false without one.
- Questions I answered myself: D8 → the engine-internal Scene slot (D8's other option), because games own `SceneManager` and create scenes themselves, so Application has no creation point to hand anything in at. Behaviour change only off the old crash paths: a Scene used with no Application now skips audio and rendering instead of dereferencing a null instance.
- Static init: the mesh-collider storage (`Physics3D.cpp:24`) is a `constinit std::atomic<const MeshColliderSource*>`, so `Mesh.cpp`'s static-init registration cannot run before it is initialised; the source struct itself is three plain function pointers.
- Engine-internal (added to `ENGINE_INTERNAL`): `Graphics/TextureDestroyedHook.h`, `Physics/3D/MeshColliderSource.h`, `Scene/SceneServices.h`.
- Layer check: 56 listed + 4 friend before (upward 11, private 47), 47 listed + 4 friend after (upward 2, the two D4 forwarding headers; private 45), 0 new, 0 stale. Link 8 is gone.
- Docs: `.claude/reference/rendering.md` (DingoUI texture hook), `engine-patterns.md` (VSync, ImGuiLayer), `scenes-ecs-physics.md` (mesh shapes). No public API change, so no `docs/*.md` page.

### Step 6 (sort the remaining private includes)

- All 45 private-include lines were real engine coupling and every include is used, so their 34 distinct headers went on `ENGINE_INTERNAL` (now grouped by layer, one per line): Graphics 20, Scene 2, Core 8, UI 3, ImGui 1. No include was deleted.
- Friends: `Window.h` `friend class ImGuiLayer` deleted (unused). `Window`'s `friend Application` / `friend Settings` became `Internal::WindowAccess` (`src/DingoEngine/Windowing/WindowAccess.h`: create, initialize, shutdown, update, wait, the two callbacks, the VSync-forced flag and the display request). `Renderer2D`'s `friend Scene` became `Internal::Renderer2DAccess` (`src/DingoEngine/Graphics/Renderer2DAccess.h`: `SceneSkipped`, `AddCulledQuads`). No public API change.
- Layer check: the exceptions file holds only the two D4 forwarding headers (removed in 2.0); no friend lines remain, so the script's friend handling is gone. 0 new, 0 stale.
