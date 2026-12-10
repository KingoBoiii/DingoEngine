**Status**: done (decisions N1–N7 by the owner 2026-12-08, N8 on 2026-12-09; seam signatures in §3 to confirm at P1 start); P0–P7 done 2026-12-09 (P7 before P6, owner's call; P6 on DingoNet v0.6.0); GPU-verified on 3 APIs and merged in PR #408 (`4358293a`, 2026-12-09), master soak green; the Steamworks SDK build is untested (no SDK); `net-v0.1.0` is tagged after engine v1.6.0 (withdrawn 2026-12-10: N6 reversed, the module ships in the engine packages from v1.6.1)

# Networking module: DingoNet v0.5.0 in DingoEngine, with Hearthvale online co-op

## Context

**The engine today (v1.5.0)**
- **Entity identity already exists.**
  - Every entity has `IDComponent` (`include/DingoEngine/Scene/Components.h:43`), which holds a 64-bit `UUID` (`include/DingoEngine/Core/UUID.h:17`).
  - `Scene::GetEntityByUUID` (`Scene.h:398`, `Scene.cpp:349-355`) looks one up through `EntityMap` (`src/DingoEngine/Scene/SceneData.h:41`).
  - `CreateEntityWithUUID` (`Scene.h:147`, `Scene.cpp:95-110`) lets a client recreate an entity under the host's id.
  - The map is erased on destroy (`Scene.cpp:296-297`).
- **The fixed tick is the agreed networking seam.**
  - v1.0 plan: `.claude/plans/done/2026-10-08-v1.0-plan.md:417`, and `:88`, `:488`.
  - `AddFixedSystem` / `RemoveFixedSystem`: `Scene.h:451`, `:454`.
  - `GetTick` / `SetTick`: `Scene.h:240`, `:242`. `SetTick` is documented for a client adopting the host's tick.
  - `SetFixedTimeStep`: `Scene.h:227`. `GetFixedTimeAlpha`: `Scene.h:232`.
  - Reference: `.claude/reference/scenes-ecs-physics.md:41-51`.
- **Lifecycle calls.**
  - `OnStart` / `OnStop` / `OnUpdate`: `Scene.h:200`, `:205`, `:221`.
  - `Instantiate`: `Scene.h:183`, `:186`.
  - `DestroyEntity` and `IsValid`: `Scene.h:150`, `:153`.
  - There is no public "entity destroyed" notification. `DestroyEntityNow` (`Scene.h:617`) is private.
- **Serialisation.**
  - `SceneSerializer::RegisterComponent`: `SceneSerializer.h:84`.
  - `RegisterScript`: `:110`.
  - UUID helpers: `:120`, `:123`.
  - `ToPrefabData`: `:162`.
- **Physics.** `Physics3D::MoveKinematic` exists (`include/DingoEngine/Physics/3D/Physics3D.h:121`). There is no runtime motion-type switch.
- **Layers.**
  - `PushLayer` / `PushOverlay`: `Application.h:217`, `:220`. The LayerStack inserts layers before overlays (`include/DingoEngine/Core/LayerStack.h:26-27`).
  - Layers update in stack order at `Application.cpp:500` and `:634`.
  - The DingoUI and ImGui overlays are pushed at `Application.cpp:323`, `:329`.
- **Background updates.**
  - `ApplicationParams::UpdateInBackground` (`include/DingoEngine/Runtime/Application.h:143`) is off by default.
  - A paused app does not call `Layer::OnUpdate` (`Core/Layer.h:28`).
  - It can be changed at runtime with `SetUpdateInBackground` / `IsUpdatingInBackground` (`Application.h:259`, `:261`).
  - Reference: `.claude/reference/engine-patterns.md:84-96`. Owner background: v0.7.2, `ROADMAP.md:186-200`.
- **Roadmap.** Networking is an out-of-band module (`ROADMAP.md:1043-1052`; the entry text is at `:1044-1051`).
- **Vendor and build.**
  - `vendor/` is denied to Claude (`.claude/settings.json:13`).
  - The engine is one static lib (`premake5.lua:475-483`).
  - Configs: `premake5.lua:3-13`. Windows Debug-ASan uses runtime "Debug" (`premake5.lua:679`), with string and vector annotations disabled.
- **Headless unit tests already build Scenes.** `test/UnitTests/src/PrefabTests.cpp:10-43` and `SceneComponentTests.cpp` do this, so a loopback test needs no window or device.

**DingoNet v0.5.0** (`D:\Git\Github\KingoBoiii\DingoNet`, master == tag `v0.5.0`, build 102)
- **Transports.** The `Transport` interface has TCP, UDP (ENet 1.3.18 compiled in), Loopback, `Conditioner` (lag, jitter, loss) and `TransportDecorator`, plus a conformance kit.
- **Session.**
  - Handshake, seats 1–32, epochs, pings.
  - 5 s timeouts.
  - Reserved message ids 0xF0–0xFF.
- **MessageRouter** over the `NetMessage` concept.
- **Replicator** (`include/DingoNet/Replication.h`).
  - `NetId` is a host-assigned `uint16_t` (`:20-22`). Protocol 3 (`:25`).
  - `ReplicationParams` (`:28-50`): FirstMessageId 0xE0 claims 8 ids, `WriteWorldSettings` (capped at 65000 B, `docs/replication.md:42`), `ChunkBytes`.
  - Spawn: `NetId Spawn(uint16_t kind, int owner = HOST_SLOT, std::span<const uint8_t> initial = {})` (`:125`), plus `Despawn` (`:126`).
  - Tracks of 255 B or less, restamped to host time: `SendTracks` (`:143`), `TakeEvents` / `TakeTracks` (`:147-148`).
  - Ownership is owner-authoritative with `OwnerGen`.
  - Late joiners get a chunked snapshot.
  - **Initial bytes are immutable after Spawn. There is no `SetState`.**
- **Mirror.** `RenderClock`, `Tracks`, `Timeline`, `EventQueue`, `Pose<N>` for interpolation.
- **LAN discovery.** `LanHost` / `LanBrowser` on UDP 27961.
- **Steam** is a source drop under `steam/`, built against the game's own SDK.
  - Contents: `SteamTransport`, `SteamSocketsTransport`, `OnlineTransport` (`HostOnline` / `JoinOnline`, falling back to UDP).
  - Interfaces: SteamNetworkingSockets012 and Utils004. `SteamAPI_RunCallbacks` and `Poll` must run on one thread (`steam/README.md`).
- **No threads.** Everything is pumped once a frame.
- **Logging.** `SetLogHandler(void(*)(LogLevel, std::string_view))` (`include/DingoNet/Log.h`).
- **Version.** `GetVersion()` (`Version.h`).
- **Package.**
  - Name: `DingoNet-<ver>.<build>-<Config>-<os>-x86_64.zip`.
  - Contents: `include/`, `lib/<Config>/{DingoNet.lib | libDingoNet.a}`, `steam/`, `LICENSE.txt`, `THIRD_PARTY.txt`, `VERSION.txt` (`scripts/README.md:14`, `:25`).
  - Configs: Debug, Release, Distribution. There is no Debug-ASan package.
  - Windows CI builds with toolset v143; the engine uses VS 2026 (v145).
- **Namespace.** DingoNet already lives in `Dingo::Net`.
- DingoNet's own roadmap reserves "v1.0 Module" for this work (`DingoNet/.claude/plans/2026-10-12-dingonet-plan.md:101`).

**Headstone, the working precedent** (`D:\Git\Github\KingoBoiii\Headstone`, vendors DingoNet 0.3.0)
- **Fetch scripts:** `scripts/fetch-dingonet.ps1` and `.sh` pin a version and build, cache zips in `vendor/cache`, and have a `-Source` fallback. `vendor/` is gitignored.
- **premake:**
  - Linux link order (DingoNet before pthread): `premake5.lua:211-231`.
  - Windows: `:271-273`.
  - Steam detection (`vendor/steam`, `--no-steam`, compiles `vendor/DingoNet/steam/*.cpp`, copies the redistributable): `:297-330`.
- **Log routing:** `src/Game/HeadstoneLayer.cpp:53-62` (switch to `DE_*_TAG`), installed at `:98`.
- **Pump order:** `src/Game/HeadstoneNet.cpp:241-300`.
- **Transport setup:** `src/Game/Coop/CoopSession.cpp:88-104` opens UDP plus a Conditioner; `:106-124` sets the session params; `:240-345` is LAN host and browse.
- **Background updates:** `src/Headstone.cpp:70-77` forces `UpdateInBackground = true`, because a minimized host dropped its clients.
- **Protocol:** about 20 hand-written messages (`src/Net/Protocol.h`), a host snapshot and client mirror (`Coop/SnapshotSync.h`), and a `--net-loopback` mode (`Coop/LoopbackLink.h`).
- **What the module absorbs:** fetch scripts, premake linking and Steam detection, log routing, pump order, transport/Conditioner/LAN setup, the background-update guard, loopback mode, UUID↔NetId bookkeeping. **What stays in the game:** its own messages, snapshot contents and authority rules.

**Hearthvale, the showcase target** (`examples/Hearthvale`)
- **HD10 (state stays grid-based and serialisable):** `.claude/plans/done/2026-10-08-hearthvale-plan.md:594`.
- **Simulation:**
  - Fixed 60 Hz: `GameTuning.h:12`. `DAY_TICKS`: `:34`. Valley is 96×96 (`:16`).
  - Grid: `World/TileGrid.h:22-53`.
  - `GameState` and `HashGameState`: `Farm/GameState.h`.
  - Staged sim and day roll: `ValleyDirector.h`.
  - Save: `Save/SaveGame.h:25-50`.
- **Entities:**
  - 4 villagers (`Defs/VillagerDefs.h:12-14`), kinematic (`Life/VillagerWorld.cpp:42`).
  - The player is a character controller (`Life/Player.cpp:55`), driven by `Life/PlayerIntent.h`.
  - Coins live in the `Inventory` (`Placing/Inventory.h:57-59`).
- **Mutators:**
  - `Placing/Tools.h:37`, `Placing/Placement.h:51-60`, `PlaceInteract.h:18`.
  - `Farm/Economy.h:48-72`, `Friendship.h:34-50`, `SleepFlow.h:22`.
- **App setup:**
  - Layer push: `src/main.cpp:23-25`.
  - Params: `:51-65`. `UpdateInBackground` is on only when scripted.
  - Frame loop: `HearthvaleLayer.cpp:585-660`.
  - Existing flags (`--check`, `--autoplay`, `--days`, `--seed`, `--freeze`) are listed in `README.md`.

## Givens (owner, not reopened)

- G-a: The module lives in the DingoEngine repo and vendors the DingoNet release package at `vendor/DingoNet/{include, lib/<Config>, VERSION.txt}`. ENet is compiled in. Steam is the `steam/` source drop, compiled against the game's own SDK. There is no engine-linked DingoNet library.
- G-b: The module adds a `NetLayer` and maps `IDComponent` UUIDs (`Scene::GetEntityByUUID`) to NetIds.
- G-c: It is opt-in. A single-player game pays nothing: no link, no include, no code, no binary size.
- G-d: Showcase: 2–4 player online co-op retrofitted onto Hearthvale. HD10 holds: state stays grid-based and serialisable.
- G-e: Windows and Linux from the first phase.

## Decisions (owner, 2026-12-08)

| # | Decision |
|---|---|
| N1 | **A**: separate static lib `DingoEngine-Networking` in `modules/Networking/`, opted into with `useDingoNetworking()` in a game's premake. |
| N2 | **A**: hybrid. Module wraps the scene glue; `Dingo::Net::Session&`, `MessageRouter&` and `Transport` pass through for game messages. |
| N3 | **A**: explicit `NetScene::Replicate(entity, kind, payload)` plus per-kind spawn handlers. |
| N4 | **A**: the game constructs the public `NetLayer` and pushes it before its own layer. |
| N5 | **B**: all four seams (a)–(d) are added to the engine in v1.6.0, now; the module requires engine ≥ 1.6.0. |
| N6 | **A**: own `modules/Networking/VERSION` from 0.1.0, `net-vX.Y.Z` tags, no release assets. **Reversed 2026-12-10 (owner):** a games-side consumer like Headstone links the prebuilt engine packages, so A gave it nothing. Now B: versioned with the engine, `VERSION` file and `net-v0.1.0` tag removed, and every engine package carries the module lib, its headers, DingoNet's headers and `DingoNet-steam/` from v1.6.1 (still 32 assets). |
| N7 | **A**: `Dingo::Networking`, headers in `modules/Networking/include/DingoEngine/Networking/`. |
| N8 | (2026-12-09) `DingoNet.lib` is merged into `DingoEngine-Networking.lib`, so a networked game links two libraries: `DingoEngine` and `DingoEngine-Networking`. The merged lib sits in the normal `build/bin/<Config>/` output, not under `build/dist`, so games in this repo link it too. |

Not decided yet: the DingoNet issue drafts G1–G5 stay drafts; the owner files them later (2026-12-08).

### Options as asked

| # | Question | Options (recommendation first) |
|---|---|---|
| N1 | Opt-in mechanism and project name | **A**: a separate static lib project `DingoEngine-Networking` in `modules/Networking/`. A game opts in with one premake helper call, `useDingoNetworking()`, like the `copyAssimpRuntime` pattern (`premake5.lua:724-743`). Zero cost to anyone else. **B**: a premake option `--with-networking` that compiles the module into `DingoEngine.lib`. One lib, but every game built with the flag pays, and the engine depends on vendor state. **C**: header-only module plus sources the game adds to its own project. No extra project, but every game recompiles it and the warnings are the game's. |
| N2 | Do module headers expose DingoNet types? | **A, hybrid**: the module wraps the scene glue (`NetScene`, kinds, ownership) and passes `Dingo::Net::Session&`, `MessageRouter&` and `Transport` through untouched for game messages. Thin, with no duplicated API, but a DingoNet major bump is a module major bump. **B**: wrap everything. Insulated, but it duplicates DingoNet's surface and lags its releases. **C**: no wrapper, games use DingoNet directly and the module is only the scene bridge. Thinnest, but the opt-in story is weaker. |
| N3 | How an entity is marked for replication | **A**: an explicit call, `NetScene::Replicate(entity, kind, payload)`, plus a per-kind spawn handler the game registers. The game controls each byte, which suits Hearthvale's custom state. **B**: a `NetIdentityComponent{ Kind, Owner }` that the module scans for on `OnStart` and on spawn. Declarative and works from prefabs and scene files, but needs a serializer row and a scan. **C**: per-component automatic sync through the scene serializer (`ToPrefabData`, `SceneSerializer.h:162`). The most automatic, but bytes balloon and it does not fit 255 B tracks. |
| N4 | Who creates NetLayer | **A**: the game constructs a public `NetLayer` and calls `PushLayer` itself, before its game layer. Explicit and needs no engine change. **B**: a new `ApplicationParams::Networking` flag makes Application create it. One line for games, but the engine core would know about the module, which breaks G-c. |
| N5 | Engine seams. The module needs (a) entity-destroyed notice, (b) deterministic UUIDs for a prefab's descendants, (c) a runtime body motion-type switch, (d) a post-layers frame hook | **A**: v0.1 of the module needs none of them. It polls `IsValid` for despawn, maps roots only, keeps proxies kinematic, and flushes from an overlay. Add (a) and (b) as public Scene API in engine v1.6.0 when a game needs them. **B**: add (a)–(d) in v1.6.0 now and require engine 1.6 or later. Cleaner, but it adds public API before a second user exists. **C**: (a) and (b) now, and (c) and (d) later. |
| N6 | Module versioning and release | **A**: its own `modules/Networking/VERSION` starting at 0.1.0, its own tags `net-vX.Y.Z`, notes in `docs/networking.md`, and no extra release assets: games build it from source. The engine release count stays at 32. **B**: versioned with the engine and bundled in the engine release packages. Simpler tags, but it contradicts "out-of-band" (`ROADMAP.md:1045-1050`). **C**: its own version and its own binary release assets. Most work, and nobody needs prebuilt module libs. |
| N7 | Namespace and header path (DingoNet owns `Dingo::Net`) | **A**: `Dingo::Networking`, with headers in `modules/Networking/include/DingoEngine/Networking/`. No clash, and it reads like an engine layer. **B**: `Dingo::Net::Engine`. Shorter includes, but it nests inside another library's namespace. **C**: `Dingo::Multiplayer`. Clear, but `Networking` is the roadmap name. |

## Internal choices (decided here; not public API)

- **I1. The package lands through scripts, never hand edits.**
  - Claude writes `scripts/fetch-dingonet.ps1` and `scripts/fetch-dingonet.sh`, modelled on Headstone's.
  - The owner runs them, and so do CI, the session-start hook and `Generate-Linux.sh` / `Generate-Windows.bat`.
  - They pin 0.5.0 build 102 with SHA-256 per zip and cache in `vendor/cache`.
  - They unpack both OSes into one `vendor/DingoNet/` tree. The libs do not collide: `.lib` and `.a`.
  - `--source <path>` builds a DingoNet checkout instead. Use it when release assets are unreachable (cloud sessions) or to test unreleased DingoNet.
  - `vendor/` stays gitignored (`.gitignore:60`).
- **I2. Config map:** Debug → Debug, Debug-ASan → Debug, Release → Release, Distribution → Distribution.
  - Windows Debug-ASan uses the Debug runtime (`premake5.lua:679`) and disables container annotations. An unannotated lib links, and P0 proves it.
- **I3. A missing package does not break other builds.**
  - premake skips the module projects with one message ("run scripts/fetch-dingonet") when `vendor/DingoNet/VERSION.txt` is absent or does not match the pin.
  - The engine, the test app and every other example build unchanged.
  - Hearthvale, the one consumer, fails premake with that message.
- **I4. The module sits outside the engine's layer table.**
  - It includes only public `include/DingoEngine/` headers, like a client.
  - `scripts/check-layers.py` needs no new exception.
- **I5. The UUID↔NetId map lives in the module's own `NetScene` object, not in a component.**
  - Live handles never go on public components (`.claude/rules/engine-invariants.md`).
  - It keys on UUIDs (never reused) and NetIds (host-assigned, `ReuseDelay`-guarded), never on `entt` handles.
- **I6. Hearthvale design.**
  - Shared wallet, ship bin, board, bonds and herd.
  - Each player keeps their own pack.
  - Sleep needs every player in bed.
  - Menus never pause time in co-op.
  - Guest packs are saved in the host's save, keyed by cleaned player name. Save schema +1, and old saves load with no guests.

## Design

### 1. Engine target, versioning, roadmap

- **Engine target: v1.6.0** (N5 = B). The four seams in §3 are public API additions, so they wait for a minor (`docs/versioning.md`). They land on master in P1 and ship in engine v1.6.0.
  - Until v1.6.0 is released, the module builds against master. The `net-v0.1.0` tag waits for the engine v1.6.0 release.
  - The module's premake refuses an engine `VERSION` below 1.6.0 with one message.
- **Module version.** Its own SemVer per N6.
  - The module major follows the DingoNet major it binds to (N2 = A).
  - The module checks `Dingo::Net::GetVersion()` against the pin at `NetLayer::OnAttach` and logs an error on mismatch.
- **ROADMAP.md edit.** Keep the bullet at `ROADMAP.md:1044-1051` and add:
  - "**Status:** in progress on DingoNet v0.5.0 ([plan](.claude/plans/2026-12-08-networking-module-plan.md)). The module is `modules/Networking/`, versioned on its own (`net-v0.1.0` first), needs engine ≥ 1.6.0, and is opted into per game in premake. Showcase: Hearthvale online co-op (2–4 players, LAN and Steam)."
  - The v1.6.0 release notes (written by the `release` skill) list the four scene seams as "for the networking module".
  - Change "a reliable transport layer (UDP or WebSocket-based)" to "a reliable transport layer (DingoNet: ENet UDP, TCP, loopback, Steam)".
  - When the milestone merges, P7 adds a "**Released:** net-v0.1.0, <date>" line.

### 2. Module shape

**Opt-in (N1 = A sketch)**
- `modules/Networking/premake5.lua` defines a `DingoEngine-Networking` static lib with:
  - includedirs: engine `include/` and `vendor/DingoNet/include`.
  - The C++20 flags and config table from `premake5.lua:3-13` and `:48-52`.
  - **A post-build merge of DingoNet (N8).** The project's own archive is an intermediate, `DingoEngine-NetworkingCore` in its obj dir. A post-build step merges it with DingoNet into `build/bin/<Config>/DingoEngine-Networking/DingoEngine-Networking.lib` (`.a` on Linux), the only file games link:
    - Windows: `lib.exe /NOLOGO /IGNORE:4006 /OUT:<final> <core> <vendor/DingoNet/lib/<Config>/DingoNet.lib>`, the `lib.exe` path from `mergeWindowsEngineLib` (`premake5.lua:174-177`).
    - Linux: `scripts/merge-static-libs.sh <final> <core> <vendor/DingoNet/lib/<Config>/libDingoNet.a>` (`scripts/merge-static-libs.sh`).
    - Why not merge in place: gmake archives with `ar -rcs`, which keeps members already in the archive, so an in-place merge would leave the previous DingoNet's objects in the lib after a rebuild, and MRI `ADDLIB` would add duplicates next to them. A fresh output each time avoids stale objects.
    - Each config merges its own `lib/<Config>/`. Debug-ASan merges the Debug package (R2 and G4 still apply).
    - A new DingoNet pin must re-run the merge even with no module source change: the fetch script touches a module source file, or P0 makes the package lib a build input, whichever works on both generators.
- A helper `useDingoNetworking(opts)`, defined in the root `premake5.lua` next to `copyAssimpRuntime` (`:724-743`), does the rest:
  - adds `dependson { "DingoEngine-Networking" }` and links the merged lib by path from the module's output dir; DingoNet is inside it (N8), so no `DingoNet` link;
  - on Linux, keeps the module-before-pthread link order that DingoNet needs (Headstone `premake5.lua:211-231`);
  - on Windows, adds `ws2_32` and `winmm` (ENet).
  - With `opts.steam`, it also handles Steam (see §4).

**NetLayer: placement and pump**
- **Placement.** Push NetLayer before the game layer (N4 = A).
  - Its `OnUpdate` runs first in the frame loop (`Application.cpp:500`, `:634`).
  - It polls the transport and Session, dispatches router messages, and applies Replicator events (spawn, despawn, ownership) to the bound Scene.
  - It updates the Mirror render clock and writes proxy poses.
- **The game layer runs next.** It handles input, then `Scene::OnUpdate` (`Scene.h:221`), which runs the fixed ticks.
- **Owned-track sampling.** A fixed system that `NetScene` registers with `AddFixedSystem` (`Scene.h:451`) samples owned tracks.
  - Sampling stays tick-aligned at a configurable send rate, 20 Hz by default.
  - The system is removed in `NetScene::Unbind` (`:454`).
- **Flush.** `NetLayer::OnLateUpdate` (seam (d)) calls `SendTracks` (`Replication.h:143`) and then `Replicator::Update` / `Session::Flush`.
  - Late update runs after every layer's and overlay's `OnUpdate` (`Application.cpp:500`, `:634`), so the flush sees this frame's game and UI input. No extra overlay layer is needed.
- **Tick adoption.** On join, the client calls `Scene::SetTick` (`Scene.h:242`) with the host tick from the welcome message. After that, host time comes from `RenderClock`, not from local ticks.

**Minimized host**
- While a session is open, NetLayer saves `IsUpdatingInBackground()` (`Application.h:261`), calls `SetUpdateInBackground(true)` (`:259`), and logs it once at info.
- It restores the saved value when the session closes.
- This covers the Headstone failure (`src/Headstone.cpp:70-77`) without changing the engine's default.

**Logging**
- `OnAttach` calls `Dingo::Net::SetLogHandler` with a free function that maps levels to tag "Net":
  - Trace → `DE_TRACE_TAG`
  - Info → `DE_INFO_TAG`
  - Warn → `DE_WARN_TAG`
  - Error → `DE_ERROR_TAG`
  - This follows Headstone `HeadstoneLayer.cpp:53-62`.
- `OnDetach` sets the handler back to null.
- The handler is a process-wide function pointer, so two NetLayers in one process share it. That is fine, and it is documented (G5 would lift it).

**Teardown**
- Session close, transport close and `RemoveFixedSystem` happen in `OnDetach` (`.claude/rules/engine-invariants.md`: teardown goes in `Layer::OnDetach`).

### 3. Scene integration

**UUID ↔ NetId**
- The host calls `Replicate(entity, kind, payload)` (N3 = A), and `NetScene` calls `Replicator::Spawn(kind, owner, initial)` (`Replication.h:125`).
- `initial` is 8 bytes of the root's UUID followed by the game payload.
- The client, on the spawn event:
  1. runs the game's per-kind handler, which either `Instantiate`s a prefab (`Scene.h:183`) with `PrefabPlacement::RootId = uuid`, so the prefab's root is the network root, or calls `CreateEntityWithUUID(uuid)` (`Scene.h:147`) for a kind with no prefab;
  2. stores `NetId ↔ UUID` in both maps.
- **Same UUIDs for children.** The host spawns a prefab kind with a `RootId` too (any non-zero UUID it picks), so every descendant gets the same UUID on every peer (seam (b)). A replicated child entity is then addressed by its own UUID; no name paths. (Changed in P1: the prefab root takes `RootId` itself, so a client can't create the root first and instantiate under it.)

**Despawn**
- Host side: `NetScene` registers a destroy callback (seam (a)) at `Bind`. When a mapped root is destroyed it calls `Despawn` (`Replication.h:126`) and drops both map entries. No per-frame polling, and a destroy and recreate under one UUID in one frame is seen.
- Client side: on a despawn event it calls `DestroyEntity` (`Scene.h:150`). Its own destroy callback ignores entities it is despawning.

**Ownership**
- The owner seat writes the entity's track. Everyone else holds a proxy.
- A proxy for a body-carrying kind has a kinematic body moved by `MoveKinematic` (`Physics3D.h:121`) in the fixed system, so local controllers still collide with remote farmers.
- Ownership transfer (`ReplicationParams::AllowTransfer`, `Replication.h:28-50`) works for dynamic bodies too. On gaining ownership the module switches the body to its authored type, and on losing it, to Kinematic (seam (c)). Hearthvale itself does not transfer bodies. The P3 tests cover it.

**Interpolation**
- A proxy's pose is sampled from `Mirror::Tracks` at `RenderClock` time (render delay = 2 send intervals by default) and written to `TransformComponent` in NetLayer's update, before the scene draws.
- Owned entities keep the scene's own fixed-tick interpolation, drawn inside `InterpolatedView` (`Scene.h:624`; engine rule: camera reads go through it).
- Any world-space read goes through `HierarchySystem` (`scenes-ecs-physics.md:78-94`).
- **InactiveComponent:**
  - an inactive replicated root is skipped by sampling;
  - its proxy is written but not drawn;
  - every scene system already skips it (`scenes-ecs-physics.md:101-108`).

**Late join**
- The Replicator sends a joiner existing spawns with their initial bytes, current tracks (`WriteCurrentTrack`) and world settings (`WriteWorldSettings`) in chunks.
- **What works with DingoNet as it is:** spawn and track state that does not change after spawn.
- **What waits:** mutable per-entity state and world state over 65000 B. Hearthvale's grid is both. It waits for DingoNet G1–G3 (see "DingoNet issues"); there is no engine-side workaround.

**Seams used**

| Seam | Anchor | Use |
|---|---|---|
| UUID lookup | `Scene.h:398`, `Scene.cpp:349-355` | NetId → entity |
| `CreateEntityWithUUID` | `Scene.h:147` | client spawn |
| `IsValid` / `DestroyEntity` | `Scene.h:153`, `:150` | despawn |
| `AddFixedSystem` / `RemoveFixedSystem` | `Scene.h:451`, `:454` | tick-aligned sampling |
| `GetTick` / `SetTick` | `Scene.h:240`, `:242` | tick adoption |
| `GetFixedTimeAlpha` | `Scene.h:232` | owner-side blend |
| `Instantiate` | `Scene.h:183`, `:186` | proxy prefabs |
| `MoveKinematic` | `Physics3D.h:121` | proxy bodies |
| `SetUpdateInBackground` | `Application.h:259` | minimized host |

**New seams, engine v1.6.0 (N5 = B).** Sketches only. They are public API, so P1 starts by showing the owner the exact signatures and `///` lines before any code. Each follows the minor-release rules in `docs/versioning.md:39-53`.

| Seam | Sketch | Rule it meets |
|---|---|---|
| (a) destroy notice | `DestroyCallbackId Scene::AddDestroyCallback(std::function<void(Scene&, Entity)>)` and `RemoveDestroyCallback(id)`. Called once per entity, descendants included, inside `DestroyEntityNow` (`Scene.h:617`) before its components go. Whether it also fires for each entity on `Clear` is settled in the P1 signature review. Shaped like `AddFixedSystem` (`Scene.h:451-454`). | New functions only |
| (b) deterministic child UUIDs | New last member `UUID RootId` on `PrefabPlacement` (used by `Scene.h:183`, `:186`). Zero keeps today's random UUIDs. Non-zero gives the root that UUID and derives each descendant's from `(RootId, prefab node index)` by a fixed 64-bit mix. | Params struct, member appended at the end |
| (c) runtime motion type | `virtual void Physics3D::SetBodyType(PhysicsBodyId3D, BodyType3D) = 0` (`PhysicsTypes3D.h:13`), and the 2D equivalent on `Physics2D`. Plus `Scene` keeps the rigidbody component's type in step. Games don't subclass `Physics3D`, so a new pure virtual is safe. | New functions only |
| (d) post-layers hook | `virtual void Layer::OnLateUpdate(float deltaTime) {}` (`Core/Layer.h:29`). Application calls it on every layer and overlay, in stack order, after all `OnUpdate` calls and before rendering, under the same background-pause rule. | New virtual with an empty default body |


### 4. Transports

**LAN / UDP**
- `NetLayer::Host(params)` opens an ENet UDP transport (default port 27960, configurable) and a `LanHost` on 27961 (Headstone `CoopSession.cpp:240-345`).
- `NetLayer::Browse()` wraps `LanBrowser`, and `Join(address)` opens UDP.
- Session defaults: `SessionParams` (`Session.h:48-74`) with 5 s timeouts and seats = `MaxPlayers` (2–4 for Hearthvale).

**Steam**
- The `steam/` source drop compiles into the game, not the module, because it needs the game's SDK and app id.
- `useDingoNetworking{ steam = true }`:
  - looks for `vendor/steam` (`public/` and `redistributable_bin/`) or `--steam-sdk=<path>`;
  - compiles `vendor/DingoNet/steam/*.cpp` into the game project;
  - defines `DE_NET_STEAM=1`;
  - links `steam_api64` (Windows) or `libsteam_api.so` (Linux);
  - copies the redistributable next to the exe, following Headstone `premake5.lua:297-330`.
- `--no-steam` forces it off.
- `OnlineTransport::HostOnline` / `JoinOnline` try Steam first and fall back to UDP.
- The game pumps `SteamAPI_RunCallbacks` from NetLayer's update, on the same thread as `Poll` (`steam/README.md`).

**No SDK**
- premake prints "Steam: off (no SDK at vendor/steam)".
- `DE_NET_STEAM` is 0, `OnlineTransport` is not compiled, and Host/Join offer LAN and direct IP only. The build succeeds.
- The fetch scripts never download the Steam SDK (its licence forbids redistribution); the owner places it.

**Loopback and Conditioner**
- `NetLayer::HostLoopback()` pairs two Sessions in one process. It backs the unit tests and Hearthvale `--net-loopback`.
- Any transport can be wrapped in `Conditioner` from `NetParams{ LagMs, JitterMs, LossPercent }`, the same shape as Headstone `CoopSession.cpp:88-104`.
- The Hearthvale flags `--net-lag=`, `--net-jitter=` and `--net-loss=` feed it.

### 5. Hearthvale retrofit

**Authority**
- The host owns the grid, the clock and calendar, villagers, animals, the economy and friendship (HD10: everything stays in `GameState`, `TileGrid.h:22-53`).
- Clients send reliable action commands (tool use, place, interact, sell, gift, sleep) built from `PlayerIntent` (`Life/PlayerIntent.h`).
- The host runs them through the existing mutators:
  - `Placing/Tools.h:37`, `Placement.h:51-60`, `PlaceInteract.h:18`;
  - `Farm/Economy.h:48-72`, `Friendship.h:34-50`, `SleepFlow.h:22`.
- The host broadcasts tile deltas and economy deltas as reliable game messages. These are Hearthvale-defined messages on the router, not module API.

**Replicated entities**
- Each farmer is player-owned, with its controller (`Life/Player.cpp:55`) only on the owner. Its 20 Hz track carries position, yaw, the animation state id and the held item: about 24 B.
- The 4 villagers (`VillagerDefs.h:12-14`) and the animals are host-owned tracks, driven kinematically as today (`VillagerWorld.cpp:42`).
- The clock and calendar go through world settings at join and through `Timeline` each day roll.

**Desync detection**
- The host sends `HashGameState` (`Farm/GameState.h`) every 600 ticks and at each `DayRollStep` (`ValleyDirector.h`).
- Each client compares it with its own mirror and logs `DE_ERROR_TAG("Net", "desync …")` on a mismatch. `--check` turns that into a failure.

**Sessions**
- `--host[=port]`, `--join=<ip[:port]>`, `--lan` (browse and pick), `--steam-host` / `--steam-join=<id>`.
- `--net-loopback=<N>`: the host plus N−1 loopback clients in one process, each with its own Scene.
- `--players=N`, plus the Conditioner flags above.
- Title menu: Host / Join LAN / Join IP.
- Host leave or timeout returns clients to the title with "Host left" or "Connection lost (timeout)".

**Acceptance criteria**

| # | Criterion | Measured by |
|---|---|---|
| H1 | 2, 3 and 4 players: everyone sees every farmer move, and every tile change shows on every peer within 250 ms (LAN, no conditioner) | `--check --net-loopback=4`: every action's delta is applied on all peers within 15 frames at 60 Hz |
| H2 | 10 minutes at 5% loss and 100 ms ± 30 ms lag on every link: digests match at every compare (≥ 60 compares, ≥ 1 day roll at `--days` speed), no disconnects | `--check --net-loopback=4 --net-loss=5 --net-lag=100 --net-jitter=30 --autoplay --seconds=600`: pass = 0 digest mismatches |
| H3 | Late join (P6): a 4th player joins mid-day and matches the digest within 15 s | the same check with `--late-join-at=120` |
| H4 | Host leave: within 6 s (5 s timeout + 1 s), clients return to the title with a reason, with no crash or leaked Session | check mode closes the host at t = 60; client logs "Host left" and exits 0 |
| H5 | Windows host ↔ Linux client over real UDP, 10 minutes, digests match | owner run, two machines or Windows + WSL2 (mirrored networking) |
| H6 | Single-player Hearthvale is unchanged: Hearthvale `--check` passes as before | existing check |
| H7 | Save and load: the host saves with 2 guests, reloads, the guests rejoin and get their packs back | `--check` save round trip |

`--check` runs one backend at a time, as today.

## Phases

Rules for every phase:
- One commit per phase.
- Each phase builds on **both** OSes:
  - Windows: MSBuild of the touched projects, then run the tests.
  - Linux: `make -j"$(nproc)" config=debug <projects>` in WSL2 (`D:\linux-wsl2\DingoEngine`) or a cloud session.
- A fresh reviewer reads the diff before the commit.
- Each phase fits one session.

### P0: Package fetch and premake opt-in (Sonnet; reviewer: fresh-reviewer)
- Add `scripts/fetch-dingonet.ps1` and `scripts/fetch-dingonet.sh` per I1 and I2.
- Hook them into `Generate-Linux.sh`, `Generate-Windows.bat` (before its `PAUSE`) and `.claude/hooks/session-start.sh`. Use `--source` with a `git clone --depth 1 --branch v0.5.0 --recurse-submodules` fallback.
- Add the `useDingoNetworking` helper and the empty `DingoEngine-Networking` project with the I3 skip logic and the N8 post-build merge.
- Add a fetch step to the workflows that build Hearthvale (`build.yml`, the smoke tests and `build-release.yml` if it packages Hearthvale) and to `lint.yml` for module files.
- Docs: `docs/networking.md` stub, and a `.claude/reference/build-details.md` section.
- **Test:**
  - Both OSes generate with and without the package. Without it, the module is skipped and the engine builds.
  - With it, a one-file module calling `Dingo::Net::GetVersion()` links in Debug, Debug-ASan, Release and Distribution.
  - The merge (N8): a test exe that links only `DingoEngine-Networking` (no `DingoNet` in its links) and calls `Dingo::Net::GetVersion()` links and prints the pinned version. `lib.exe /LIST` and `ar t` show DingoNet's and ENet's objects inside the module lib.
  - Changing the DingoNet pin and rebuilding re-merges the new lib (no stale DingoNet inside the module lib).
  - Windows: the v143 lib links under v145 in all four configs (proves R2).

**As built (P0, 2026-12-09):**
- **Windows merges in the Lib step, not a post-build `lib.exe`.** `links { DingoNet.lib }` in the StaticLib project goes into `<Lib><AdditionalDependencies>`, so lib.exe writes a fresh `DingoEngine-Networking.lib` with DingoNet inside, and MSBuild re-runs it when DingoNet.lib changes. Games `links { "DingoEngine-Networking" }` by project name: `dependson` is solution-only, so a standalone `.vcxproj` build needs the ProjectReference that `links` makes.
- **Linux** keeps the design: `DingoEngine-NetworkingCore` in `build/bin-int/<cfg>/DingoEngine-Networking/core/`, merged post-build by `scripts/merge-static-libs.sh`. Games link it with `libdirs` and `-l:libDingoEngine-Networking.a`: premake turns a path in `links` into `-l<file name>`.
- **Re-merge on a new pin**: the fetch scripts stamp every unpacked file with the fetch time, so the module recompiles, re-archives and re-merges on both OSes. Tested 0.5.0 → 0.4.0 → 0.5.0 on both.
- **The pin** lives in `modules/Networking/DingoNet.pin` (`version`, `build`, `sha256.<Config>-<os>-x86_64`), read by both scripts and premake. premake compares major.minor.patch with `vendor/DingoNet/VERSION.txt`; `src/DingoNetPin.cpp` static-asserts the same against `DingoNet/BuildInfo.h`.
- **I1 was wrong about `.gitignore`**: `vendor/` was not ignored (`!Vendor/**` re-includes it), so `/vendor/DingoNet/` and `/vendor/cache/` are added after that line.
- **Known limit (review M2)**: on Linux a game depends on the module only for build order, so a change to the merged `.a` alone (a module `.cpp` edit, once P2 adds sources) re-merges but does not relink the game. premake gmake has no way to add a file to a project's link dependencies; P2 should revisit it (e.g. a game-side relink stamp) once the module has real sources.
- **Deferred**: the module premake's "engine ≥ 1.6.0" check waits for P1, since `VERSION` is still 1.5.0.
- **CI**: `build-linux.yml`, `build-windows.yml` and both `lint.yml` jobs cache `vendor/cache` keyed on the pin and fetch before premake. No workflow builds a module consumer yet; Hearthvale's jobs pick it up in P5.
- **R2 checked**: the v143-built DingoNet 0.5.0 libs link under VS 2026 (v145) in Debug, Debug-ASan, Release and Distribution.

### P1: Engine seams for v1.6.0 (Opus: engine core; reviewer: engine-reviewer, effort high)
- Starts by showing the owner the four signatures and `///` lines from §3. No code before their yes.
- Adds seams (a)–(d) to the engine. Nothing here includes DingoNet: the seams are plain engine API any game can use.
- Tests in `test/UnitTests` (headless Scenes, as `PrefabTests.cpp:10-43`):
  - (a) the callback fires once per destroyed entity, children included, and not after `RemoveDestroyCallback`;
  - (b) two `Instantiate` calls with the same `RootId` in two Scenes give identical descendant UUIDs, and `RootId = 0` behaves as today;
  - (c) a dynamic body switched to Kinematic stops falling and follows `MoveKinematic`, and switching back restores gravity, in 3D and 2D;
  - (d) `OnLateUpdate` runs after every layer's `OnUpdate` in stack order, and not while the app is paused.
- Docs: the scene, physics and layer pages in `docs/` with the new calls; Doxygen warnings file empty.
- Does not bump `VERSION`; the `release` skill does that for v1.6.0.

**As built (P1, 2026-12-09):**
- **(a)** Destroy callbacks run in `DestroyEntityNow` after the children are gone and the script `OnDestroy` ran, before the UUID map erase. `Clear` and `~Scene` don't call them (the module tears its replicas down itself). A callback removed during a destroy is skipped for the rest of it.
- **(b)** Descendants get `DerivePrefabEntityId(RootId, fileId)` (splitmix64's finaliser, `SceneSerializer.cpp`): fixed forever, since peers and saves rely on it. A collision with a UUID already in the scene refuses the instantiation; nothing is remapped silently.
- **(c)** `SetBodyType` is Dynamic ↔ Kinematic only. The scene's cached runtime type is not updated, so the `///` says to switch only bodies whose motion you drive yourself (enough for proxies; an authored-Kinematic parented child made Dynamic would misbehave).
- **(d)** Both loops call `Internal::UpdateLayers` (`EventQueue.cpp`): every `OnUpdate`, the posted events, every `OnLateUpdate`. The pause rule holds because it replaces the old update call in place; the unit test covers the order, not the pause (no `Application` in unit tests).
- **Review fixes**: callbacks are off for the whole of `Clear` (a script `OnDestroy` destroying another entity there used to reach them); with a `RootId`, a file entity with no or a duplicate UUID refuses the instantiation instead of getting a random one; §3's client spawn flow now instantiates the prefab as the root (see above).
- **Not fixed (review lows)**: a callback that destroys its own entity recurses (the `///` forbids it); each callback is copied once per destroyed entity (cheap at expected sizes); the `OnLateUpdate` pause rule has no unit test.
- **Deferred**: the module's "engine ≥ 1.6.0" check goes in with the v1.6.0 `VERSION` bump.

### P2: Module skeleton, NetLayer, logging, loopback session (Opus: threading, lifetime; reviewer: engine-reviewer, effort high)
- `NetLayer`: `Host`, `Join`, `HostLoopback`, `Close`, state and seat queries, and the pump order from §2.
- Log routing, the background-update guard, and the `GetVersion` check.
- New `Dingo-NetTests` doctest project in `modules/Networking/test/`, built only when the package is present:
  - two Sessions over Loopback connect and exchange a router message;
  - closing the host times the client out in under 6 s of simulated time;
  - the log handler reaches the engine log.
- `docs/networking.md` covers the API, with a `///` line on every public declaration and an empty Doxygen warnings file.
- Needs N1, N2, N4, N6 and N7.

**As built (P2, 2026-12-09):**
- **API** (owner-approved before coding): `NetLayer(NetParams)` with `Host`/`Join` (UDP, port 27960), `HostLoopback`/`JoinLoopback(NetLayer&)`, `Close`; `GetState` (`Offline`/`Hosting`/`Joining`/`Joined`), `GetLocalSeat`, `GetSeatedCount`, `GetLastError`; `GetSession`, `GetRouter`; one `SetEventHandler` callback. Failures return false with the reason in `GetLastError`. `NetParams` carries name, seats, protocol/content hash, timeout (at least 0.5 s), lag/jitter/loss (a DingoNet Conditioner) and a clock for tests.
- **Pump order**: `OnUpdate` pumps, raises events, then dispatches messages; `OnLateUpdate` flushes. `OnLateUpdate` runs in push order, so games send from `OnUpdate` (documented on `NetLayer` and `Layer::OnLateUpdate`). A session serial drops the rest of a frame once a handler closes or reopens.
- **Process-wide state** is ref-counted across NetLayers: DingoNet's log handler (tag `Net`) and the background-update hold, which restores the pre-session setting when the last session closes. The version check logs an error on a mismatch with the pin.
- **M2 resolved**: on Linux the module project's target is the merged `.a` itself (prelink `rm -f`, in-place merge, archive removed if the merge fails); games link the project by name with `linkgroups "On"`, so a module change relinks them.
- **Tests**: `Dingo-NetTests`, 5 doctest cases on loopback with a fake clock (connect + message both ways, host close, silent host lost in 4-6 s, bad loopback joins, log routing with two layers).
- **Review (engine-reviewer)**: no High; the Medium (frame-order docs) and all six Lows fixed (loopback join checks the host is live, handler invoked through a copy, timeout clamp, merge cleanup, background restore only undoes its own change, `NetLayer` is `final`).
- **Docs**: `docs/networking.md`; the module headers are in `docs/Doxyfile` and trigger the API reference workflow.

### P3: Scene replication (Opus; reviewer: engine-reviewer)
- `NetScene`: `Bind`/`Unbind`, `Replicate`, the per-kind handlers, UUID↔NetId maps, despawn through the destroy callback, the fixed-system sampler, and the Mirror proxy writer.
- Ownership as in §3.
- Tests in `Dingo-NetTests` with two headless Scenes over Loopback plus a Conditioner (5% loss, 100 ms):
  - spawn creates the same UUID on the client;
  - destroying on the host despawns within 2 flushes;
  - a proxy's pose error stays within 0.1 units at steady speed;
  - ownership with `OwnerGen` rejects a stale owner;
  - an `InactiveComponent` root is skipped;
  - a prefab's children get the same UUIDs on both peers;
  - transferring a dynamic body's ownership flips it Kinematic on the old owner and back to Dynamic on the new one.
- Needs P1's seams.

**As built (P3, 2026-12-09):**
- **API** (owner-approved before coding): `NetScene(NetLayer&, NetSceneParams)` with `Bind`/`Unbind`, `RegisterKind(kind, NetKind{Spawn, SendPose, WriteTrack, ReadTrack})`, `Replicate(entity, kind, payload, owner)`, `RequestOwnership`/`ReleaseOwnership`/`Owns`/`OwnerOf`, `GetNetId`/`GetEntity`, one `SetEventHandler` (`Synced`, `OwnerChanged`, `OwnershipDenied`, `Reclaimed`, `Despawning`) and `GetReplicator()` for counters. Private state is a pimpl so `NetScene.h` pulls in no Mirror types.
- **Pump**: the NetLayer drives it. `OnUpdate` dispatches, then `NetScene::Receive` (events, tracks into a `RenderClock` + `Tracks<NetId, NetPose>`, proxies posed); `OnLateUpdate` runs `Flush` (`SendTracks` + `Replicator::Update`) before `Session::Update`. Sampling is a fixed system at `SendRate`; Kinematic proxies are moved by a second fixed system with `MoveKinematic`. The NetScene's `ReplicationParams` go into the content hash with `WithReplication`.
- **Track**: 13-byte pose (Coord24 ×3 + Quat32) then up to 242 game bytes; world settings carry the host tick (U64) before the game's bytes, and the client takes the tick on `Synced`. A client whose Scene already has the UUID adopts that entity instead of calling `Spawn`.
- **Tests** (7 + 1 regression, `NetSceneTests.cpp`): plan's list, with the despawn check at ≤12 frames (100 ms lag, so "2 flushes" was not measurable) and the steady-speed check as lag in (0.1, 0.5) s with ≤0.1 m spread rather than a raw pose error (the proxy is a constant render delay behind by design).
- **Review (engine-reviewer)**: H1 (game callbacks could change the object map mid-loop) fixed by iterating a snapshot of ids and re-finding each; M2 (the layer stack deletes the NetLayer first at exit) — the NetScene now detaches silently and the docs say so; M3 (proxies simulated until their first pose) — bodies switch to Kinematic on spawn, `Replicate` and `OwnerChanged`; M4 host `Unbind` now despawns; M5 pose is always 13 bytes when `SendPose` (identity without a Transform3D). Lows: DriveBodies skips owned objects and only moves the body it switched (L6); ownership gain carries the track's velocity (L7); doc fixes plus a `Bind` warning without `FixedTick` (L8); `Register` failure logged (L9); roots-only documented (L10); regression test for ReadTrack destroying its own proxy on entities without a Transform3D (L11). Not covered by a test: a `WriteTrack` that destroys entities (same snapshot path as ReadTrack).

### P4: Transports, LAN discovery, Steam option (Sonnet; reviewer: fresh-reviewer)
- UDP Host/Join, LAN browse, the Conditioner params, and Steam premake detection with `OnlineTransport` wiring.
- Tests:
  - a UDP 127.0.0.1 host/join in `Dingo-NetTests`, which runs fine in CI;
  - the LAN browser finds the host on localhost;
  - a no-SDK build succeeds on both OSes.
- Steam with a real SDK is owner-only (see Risks).

**As built (P4, 2026-12-09):**
- **API** (owner-approved before coding): UDP `Host`/`Join` and the Conditioner params already existed from P2. Added to `NetParams`: `LanPort` (27961; 0 = no advertising), `LanQueryAddress` (broadcast; tests use 127.0.0.1), `BeforePoll` (runs before the session pump, for `SteamAPI_RunCallbacks`). Added to `NetLayer`: `GetPort` (the bound UDP port, so tests host on 0), `SetLanGameData`, `StartBrowse`/`StopBrowse`/`IsBrowsing`/`GetLanHosts`, and `Host(unique_ptr<Transport>)`/`Join(unique_ptr<Transport>)` so the game hands in `HostOnline`/`JoinOnline`'s transport. The module stays Steam-free.
- **LAN**: a UDP `Host` opens a `LanHost` and refreshes its status (seats, accepting, game data) every `OnUpdate`; a LAN port that won't open only warns and leaves the reason in `GetLastError`. The browser is polled in `OnUpdate` even offline and is stopped by every Host/Join. The browser's hash is fixed at `StartBrowse` (make the NetScene first).
- **Steam premake**: `useDingoNetworking{ steam = true }` with `--steam-sdk=` / `--no-steam`; SDK found = `vendor/DingoNet/steam/*.cpp` compiled into the game, `DE_NET_STEAM=1`, `steam_api64`/`libsteam_api.so` linked and copied beside the exe (Linux rpath `$ORIGIN`); otherwise `DE_NET_STEAM=0` and "Steam: off (...)". An explicit `--steam-sdk=` that isn't an SDK errors. `/vendor/steam/` is gitignored. `Dingo-NetTests` uses `steam = true`, so with an SDK it also runs a HostOnline/JoinOnline-falls-back-to-UDP case (owner-only, not run).
- **Tests** (4 new, `NetTransportTests.cpp`, real sockets and time): UDP host/join + messages on 127.0.0.1, LAN browse finds and joins the host (LAN port 37961, not the default), advertising off + null-transport overloads, `DE_NET_STEAM == 0` without an SDK. 17/17 on Windows and Linux; full Linux `make config=debug` builds.
- **Review (fresh-reviewer)**: no High. M1 (a mistyped `--steam-sdk` silently built without Steam) now errors; M2 (a taken LAN test port failed as a 5 s timeout) now fails at once with the reason. Lows: `LanPort = 0` browsing the default and the NetScene-before-browse rule documented (L3, L4); `filter {}` at the top of `useDingoNetworking` (L5); limited broadcast leaving through one adapter documented (L6); the Steam test case is unverified without an SDK (L7, owner-only).
- **Not verified**: Doxygen (none on Windows; WSL's dpkg is mid-interrupted, left alone) — the PR's API reference workflow checks it; the `DE_NET_STEAM=1` build.

### P5: Hearthvale co-op, no late join (Opus for the authority split, then Sonnet; reviewer: engine-reviewer)
- Players join before day 1 starts.
- Commands, deltas, farmer and villager tracks, the digest compare, host leave, title-menu entries, the CLI flags, and the shared and per-player inventory split (I6). Guests are saved in the host save.
- **Test:** H1, H2, H4, H6 and H7 in `--check --net-loopback=4` on both OSes, one backend at a time.
- This phase is large. If it runs past one session, split it into P5a (commands, deltas and digest) and P5b (tracks, UI, save).

**P5 design (proposed 2026-12-09, awaiting the owner's approve):**
- **Where state changes today.** Every player action goes through `BuildController::Step` (`Placing/BuildController.cpp:97`, called at `HearthvaleLayer.cpp:302`), the tile handler (`PlaceInteract.cpp`, `TendPen` `:54`), talk/gift (`VillagerDialogue.cpp:15-58`) and the screens (`ScreenHostMenus.cpp`: board refresh `:56`, shop `:402/:407/:424`, bin `:466/:478`, board give `:508`, festival `:523`). The sim is `ValleyDirector::Step` (`ValleyDirector.cpp:100-137`) plus the day roll (`:146-156`). Weather is a pure hash of seed and day; animal wander is per-animal seeded and cosmetic (never hashed, `Animals.h:28`).
- **One authority.** The host runs the whole sim as today. A client runs no calendar advance, no day roll, no villager plans and no mutator: it is a mirror. Its own farmer moves locally (owner track); everything else it shows comes from the host.
- **Commands (client → host, reliable).** `ActionCmd` per sim step that has a pulse: the pulses (Use, Interact, rotate, cycle seed), `UseHeld`, mode, selected slot, buildable, rotation, seed, and the aimed tile. `ScreenCmd` for shop buy/sell, bin ship/retrieve, board give, gift, talk, festival ack. The host keeps one `BuildController` per seat over the shared grid and that seat's pack, rebuilds its aim from the aimed tile, and refuses a target more than reach + 1.5 tiles from the seat's farmer track. The client's own BuildController runs aim and preview only (a new `SetApplyActions(false)` gate), so the ghost and outline still draw at once.
- **Deltas (host → all, reliable, one `WorldDelta` per host frame with changes).** Found by diff, not by instrumenting every mutator: the host keeps a shadow copy of what it last sent and compares after the frame's sim steps — the grid tile by tile (96×96, about 10 µs), the occupant list by id, and the shared structs (bin, board, bonds, herd facts, wallet, plans) by their `Hash()`; a changed struct goes whole, through the existing `SaveCodec` encoders. Each seat's pack goes only to that seat, the same way. The clock rides every delta (day, tick of day, weather) and a `DayRolled` flag drives the client's fade. So any mutation path, present or future, replicates, and the digest proves it.
- **Tracks (NetScene).** Farmer kind: player-owned, 20 Hz, pose plus anim state, held item and facing (about 6 game bytes). Villager kind: host-owned, the 4 kinematic villagers posed from the track on clients. Animals stay a local cosmetic sim on clients (their facts come by delta).
- **Digest.** The host sends `HashGameState` (grid, bin, board, bonds, herd, wallet, time, and that seat's pack) every 600 ticks and after each day roll, on the same ordered channel as the deltas, so the client compares after applying everything before it. A mismatch logs `DE_ERROR_TAG("Net", "desync …")` with the part names; `--check` fails on it.
- **Shared and per-player (I6).** Coins move out of `Inventory` into a shared `Wallet` in `GameState`; `Inventory` keeps a pointer to it so `SpendCoins`/`AddCoins`/`GetCoins` and every mutator stay as they are. Packs: `GameState::Pack` stays the host's, plus `Guests` (seat → name + pack). Plans: see O1.
- **Sleep and time.** In co-op, screens never pause time (`ScreenHost.cpp:193`). Interact on the bed marks that seat in bed; the host rolls the day when every seated player is in bed (O2). Pass-out at 2:00 rolls for everyone.
- **Peers in one process (`--net-loopback=N`).** N `HearthvaleLayer`s, each after its own `NetLayer`, each with its own Scene and sims. Only peer 0 (the host) draws, plays audio and shows UI; peers 1..N−1 run "sim-only" (no ValleyWorld meshes, sky, lights, UI or audio; farmer controller, NetScene and mirror only), driven by their own autoplay bots under `--autoplay`, or by the net check script under `--check`. Clients never save. The two function-local statics in `ArtRegistry.cpp:29,:40` are read-only caches and are safe to share.
- **Host leave.** On `Disconnected`/timeout a client drops to the title with "Host left" or "Connection lost (timeout)"; in loopback the client peer logs it and the check counts it (H4).
- **Flags.** `--host[=port]`, `--join=<ip[:port]>`, `--lan`, `--name=<player>`, `--players=N` (2–4, default 4), `--net-loopback=N`, `--net-lag=`, `--net-jitter=`, `--net-loss=`, `--seconds=N` (scripted run length, for H2), `--net-close-host-at=<s>` (H4). No Steam flags (O3).
- **Save (H7).** Schema 2: `Wallet` (moved from the pack) and `Guests` (cleaned name → pack). `MigrateSave` 1 → 2 moves the coins and adds no guests. A guest who joins under a saved name gets their pack back; a new name gets the starter loadout.
- **Split.** P5a: wallet/pack split, commands, deltas, digest, farmer and villager tracks, loopback peers, CLI flags, host leave, the Net check suite (H1, H2, H4, H6). P5b: title-menu Host / Join LAN / Join IP, sleep-all, no-pause screens, guest saves (H7), README and `docs/networking.md`.

**Owner choices (2026-12-09):**
- O1 = A: learned building plans are shared (bought with the shared wallet).
- O2 = A: a player in bed sees "Waiting for N players"; Move gets them up.
- O3: **Hearthvale has no Steam co-op, only LAN** (UDP host, LAN browse, direct IP). No `--steam-*` flags and no `steam = true` in Hearthvale's premake; this overrides §5 "Sessions". The module's Steam option stays for other games.
- O4 = A: the daily talk bonus is once per villager per day for the whole farm.

**As built (P5a, 2026-12-09):**
- **Code.** `examples/Hearthvale/src/Net/` (`CoopMessages.h`, `CoopSession.h/.cpp`), `Farm/FarmActions.h/.cpp`, `Checks/NetChecks.h/.cpp`; edits to `ValleyDirector` (`SetMirror`, `SyncClock`), `BuildController` (`SetActionSink`), `Inventory` (`SwapContents`, `HashSlots`, `HashWallet`), `SaveGame` (`StatePart` encoders, wallet = coins + plans), `Autoplay` and `VillagerDialogue` (through `FarmActions`), `LaunchOptions`, `HearthvaleLayer`, `premake5.lua` (`useDingoNetworking()`, no Steam).
- **Wallet split.** Not a `Wallet` struct: the host's `State.Pack` is the host's pack and the farm wallet (coins, shared plans). A guest's slots and selection are swapped in (`Inventory::SwapContents`, RAII guard) for the length of that guest's action, so every existing mutator runs unchanged. A client's `State.Pack` is its own pack, with coins and plans from the host. Save schema 2 is P5b (H7).
- **Messages** (ids 0x40–0x4A): StartChunk, Ready, ActionCmd, FarmCmd, BedCmd, Pose and Poses (UnreliableSequenced, one stream per peer), WorldDelta, Digest, PackDelta, Say. Start is the compact save JSON in 60 KB chunks (a full save is ~110 KB, over UDP's 64 KB reliable cap).
- **Client mirror.** `ValleyDirector::SetMirror` drops sleep and day rolls and stops the clock at the day's end; the clock comes in every delta (`SyncClock`). No stage handler needed gating: FarmSim, EconomySim and AnimalSim write hashed state only in day-roll handlers. Client trades (`RemoteFarmActions`) predict locally and send a FarmCmd; the host resends that seat's pack and the parts the op touches, and the client compares digests only when its FarmCmd count matches the host's.
- **Tracks: not NetScene.** The Valley scene has no `FixedTick` (the director steps its own 60 Hz), so farmer poses are Hearthvale's own Pose/Poses messages at 20 Hz. Villagers are a local deterministic sim on the mirrored clock (not hashed), not host tracks.
- **Sleep-all** moved into P5a (autoplay bots sleep nightly): BedCmd; the host rolls the day when every seated player is in bed.
- **Net check suite** (`--check --net-loopback=N`): N headless `AutoplayRig` peers, each with its own NetLayer driven outside the layer stack and a simulated `NetParams::Clock` (1/60 s per frame; the Conditioner honours it), bots on every peer. It replaces the other suites in that mode. H4 runs only with `--net-close-host-at`; the H2 day-roll check only for runs ≥ 120 s; the H2 minimum is 80% of steps/600 digests per client; H1's 15-frame limit is enforced only without lag or loss.
- **Results (Debug).** Windows: `--seconds=120` 8/8 (2 day rolls, 39 compares, 0 mismatches, latency 1 frame); `--net-loss=5 --net-lag=100 --net-jitter=30 --seconds=600` 8/8 (15 day rolls, 203 compares, 0 mismatches, 0 disconnects, max 8 frames); `--net-close-host-at=60 --seconds=90` 8/8 ("Host left" in 0.02 s); plain `--check` 937/0 (H6). Linux (before the review fixes; the fixes were re-run on Windows only): full `make config=debug` clean; the same 120 s and host-close runs 8/8; plain `--check` 937/0 (one earlier run failed "UI: the clock runs again after the last screen closes", a frame-timing flake under Xvfb that did not repeat).
- **Review (engine-reviewer).** No High. M1 huge finite coordinates from a client (bounded in `Read`); M2 late joiners hung (`SetAccepting(false)` at start, kick a seatless join); M3 a failed start left the host paused (the client closes). Lows fixed: L1 unpause on host lost, L2 FarmCmd count clamped, L3 wallet part was the host's whole pack (coins + plans only; per-op forced parts), L4 failed sends force a resend of parts and pack, L5 DayRolled on the last split delta, L6 RAII pack swap, L7c pause changes send a clock delta at once. Left: tile/occupant shadows are not rolled back on a failed send (a reliable send fails only over the cap or a full queue; the digest flags it); reach is checked against the client's own pose (LAN only); a leaving guest's pack is dropped (H7, P5b).
- **Deferred to P5b.** Windowed `--host`/`--join`/`--lan` play (flags parsed; it logs "not wired yet (P5b)"): NetLayer pushed in `main.cpp`, CoopSession on the layer's sim, drawing the other farmers. Also ScreenHost trades through `FarmActions`, title menu, no-pause screens, guest saves (H7), README and `docs/networking.md`.

**As built (P5b, 2026-12-09):**
- **Windowed co-op.** `main.cpp` pushes a NetLayer (`Protocol = COOP_PROTOCOL`, name from `--name`, else the OS user name, else "Farmer") before `HearthvaleLayer` whenever the run is not scripted or a co-op flag is set. The layer owns the `CoopSession` and `Look/RemoteFarmers` (puppets for the other seats, eased poses, walk/idle). `--host`, `--join=host[:port]` and `--lan` start from `OnAttach`; the P5a "not wired yet" warning is gone. Teardown (leave, host lost, offline) is flagged in callbacks and done in `OnUpdate`: CoopSession first, then `Close()`, then back to the title with the reason.
- **Shutdown.** `LayerStack::Clear` deletes layers in push order, so the NetLayer is gone before `HearthvaleLayer::OnDetach`. The application calls `HearthvaleLayer::ShutdownCoop()` from `Application::OnDestroy()` instead (review H1); `docs/networking.md` says so.
- **Menus.** Title: Host co-op (picks a slot, `SlotMode::Host`), Join LAN game (browser; a row is joinable while accepting, same protocol and content, a free seat), Join by address (typed `[0-9A-Za-z.:-]`, up to 40 characters, `host[:port]`). Lobby: seat names, "Waiting for players: N of M", Start now from two players (`CoopSession::RequestStart`, cleared when seats drop under two), Leave. Pause gets Leave game; a guest can't save.
- **Play rules.** Screens don't pause time in co-op (`ScreenHost::SetPausesTime(false)`). Shop, bin and board trades go through `FarmActions` (local on the host, predicted + FarmCmd on a client). In bed: "Waiting for N more players"; Move gets the player up (O2).
- **Guest saves (H7).** Schema 2 adds `guests` (name → pack, at most `SAVE_GUEST_LIMIT` = 256, names 1–64 bytes); `MigrateSave` 1 → 2 adds an empty object. The host stores each guest's pack on every change; the start save sent to guests has no guests. A guest forgets its active slot at start (no autosave). A duplicate or empty name, or a full guest list, plays unsaved with a warning.
- **Checks.** Menus: co-op title, browser, address entry, lobby, pause and `FarmActions` routing, plus the layout audit of every new page. Save: guests round-trip, a reload gives a pack back, bad `guests` rejected.
- **Results (Debug).** Windows: windowed Vulkan `--check` 984/0, no VUID (P5a 937); windowed `--host` reaches the lobby and quits cleanly (exit 0); headless `--check` 910/0; `--net-loopback=4 --seconds=120` 8/8 (2 day rolls, 39 compares, 0 mismatches). Linux (WSL, llvmpipe): build with no warnings in changed files, headless `--check` 910/0, net check 8/8 (39 compares, 0 mismatches). Not run: two machines over a real LAN, and DX11/DX12.
- **Review (engine-reviewer).** H1 NetLayer use-after-free at quit (fixed: `OnDestroy`). M1 every unnamed peer was "Farmer", so guest packs collided (fixed: OS user name default and a warning). M2 the guest cap was checked on read only (fixed: enforced at seat time). Lows fixed: L1 `--lan` had no title under the browser; L2 a LAN pick re-read a list that may have changed (the pressed label must still match a joinable row); L3 a start with no seats left the host paused; L4 a stale Start now request.
- **Check fixes found in the run.** `TypedText` held a reference into a temporary `PageSpec`; the LAN layout audit called `back()` on an empty list; the bin routing check shipped item 0, which sells for nothing.
- **Needs a person.** Two windows or two PCs on a LAN: browse, join, Start now, sleeping together, a guest leaving, the host quitting mid-sleep, remote-farmer animation.

### P6: Hearthvale late join (DingoNet v0.6.0 pinned; API approved 2026-12-09)
- Joiners get the grid and `GameState` via the Replicator's chunked snapshot, using G1 and G3, with deltas ordered behind it (G2).
- **Test:** H3.
- Starts only once a DingoNet release with G1–G3 is pinned. The P0 scripts take the new version and build.

**Pin (2026-12-09).** DingoNet v0.6.0 build 106 (closes #28–#30) pinned in `modules/Networking/DingoNet.pin`. With no other change: Windows and Linux Debug `Dingo-NetTests` 17/17, Hearthvale headless `--check` 913/0, `--net-loopback=4 --seconds=120` 8/8. Protocol 4 broke nothing: only `WithReplication` hashes change, and Hearthvale has no Replicator yet.

**Owner choices (2026-12-09):**
- P6-1 = A: **NetScene forwards ordered messages.** `bool NetScene::SendOrdered(int slot, std::span<const uint8_t>)`, `int BroadcastOrdered(std::span<const uint8_t>, int exceptSlot = -1)`, plus typed `template<Net::NetMessage T>` overloads with DingoNet's `static_assert` (Reliable, not ToHost). Host only, false/0 with an error otherwise. On a client, NetScene dispatches each `Ordered` event to the layer's router (`Dispatch(HOST_SLOT, e.Initial, false)`) while it walks the replicator events, so a game's `router.On<T>` handlers run in order after `Synced` and `Spawned`.
- P6-2 = A: **NetScene::SetState.** `bool SetState(Dingo::Entity, std::span<const uint8_t> state)`, owner only (false with an error for an entity that is not replicated or not owned). A late joiner's `NetSpawn::Payload` is the latest state. New optional `NetKind::OnState` (`std::function<void(Dingo::Entity, std::span<const uint8_t>)>`), called on peers that receive `StateChanged` (clients only when `ReplicationParams::BroadcastState` is on; the host for a client owner's change).
- P6-3 = A: **Hearthvale late join by snapshot.** Lobby players keep the StartChunk start. Hearthvale binds a NetScene (no replicated entities) on every co-op peer; `WriteWorldSettings` writes the compact start save while a game runs (nothing in the lobby). A late joiner loads it on `Synced`, sends Ready, and gets its pack by `SendOrdered`. WorldDelta, Digest and PackDelta move to `BroadcastOrdered`/`SendOrdered`. The host keeps accepting after Start while a seat is free. `COOP_PROTOCOL` 1 → 2.
- Late-join check H3: `--check --net-loopback=4 --late-join-at=120`: peer 3 joins at 120 s simulated and must match the host digest within 15 s.

### P7: Soak, docs, roadmap, milestone review (Sonnet; reviewer: engine-reviewer, then the milestone review file)
- The 10-minute H2 soak runs in CI on Linux as a `smoke-test-linux.yml` job on master only.
- Final `docs/networking.md`, the Hearthvale README flags, the ROADMAP edit (§1), and `.claude/reviews/2026-12-xx-networking-review.md`.
- Tag `net-v0.1.0` per N6, after engine v1.6.0 is released.
- The owner runs H5 and the GPU list.

**As built (P7, 2026-12-09; done before P6 on the owner's word):**
- **Soak.** `scripts/ci/linux-smoke-test.sh` runs H2 (`--check --graphics=headless --net-loopback=4 --net-loss=5 --net-lag=100 --net-jitter=30 --seconds=600`) when `SMOKE_NET_SOAK=1`, which `smoke-test-linux.yml` sets for its Release leg (smoke tests run from `build.yml`, so on master only; 900 s budget). Not a separate job: it reuses the leg's downloaded executables. The script also runs `Dingo-NetTests` after the unit tests when it was built (review L7).
- **Docs.** `docs/networking.md` status (net-v0.1.0, unreleased, needs engine 1.6.0, late join waits for DingoNet), the CI soak, closing from a handler; Hearthvale README co-op check commands; ROADMAP status line and transport wording (§1); `build-details.md`.
- **Milestone review** `.claude/reviews/2026-12-09-networking-review.md` (engine-reviewer, Opus): High 0, Medium 2, Low 5, all fixed. M1: Hearthvale's opt-in stopped premake for the whole workspace without DingoNet (the root premake now includes it only when the package is there). M2: host world deltas skipped the save loader's range checks (shared `World/GridRules.h`). L3 start chunks capped at 16; L4 failed start send or a silent guest kicked after 30 s; L5–L7 docs and CI.
- **Results (Debug).** Windows: soak 8/8 (14 day rolls, 201 compares, 0 mismatches, 0 disconnects, 259 s wall time, before the review fixes); after the fixes headless `--check` 913/0 and `--net-loopback=4 --seconds=120` 8/8. Linux (WSL, after the fixes): build clean, `Dingo-NetTests` 17/17, headless `--check` 913/0, `--net-loopback=4 --seconds=120` 8/8 (39 compares, 0 mismatches). The CI soak step itself first runs on master.
- **Left.** The `net-v0.1.0` tag and the ROADMAP "Released" line wait for engine v1.6.0. H5 (two machines over a real LAN), DX11/DX12 and the Steamworks SDK build are the owner's.

**As built (P6, 2026-12-09):**
- **Module (P6-1, P6-2).** `NetScene::SendOrdered`/`BroadcastOrdered` (span and typed), `SetState` and `NetKind::OnState` as chosen. A Spawn's initial bytes and a `SetState` share one envelope (UUID + game bytes), so a joiner's `Spawned` decodes either. A client dispatches `Ordered` events to the layer's router inside `Receive`'s event walk, under the existing generation guard. New `NetSceneEvent::Kind::SyncFailed` (with `Failure`) on both sides (review M1). `Raise` copies the handler; a handler may Close the layer but must not destroy the NetScene. Docs: no order between ordered messages and direct `Session` sends; the game's world settings get `MaxWorldSettingsBytes - 8` (NetScene's tick prefix).
- **DingoNet behaviour vs P6-2's wording.** With `BroadcastState` off, a client still gets `OnState` for changes made while it is joining (until the host sees it ready). Documented and tested.
- **Hearthvale (P6-3).** `CoopNet` wraps an unbound NetScene per peer (`HearthvaleLayer` creates it before the co-op starts, resets it after `Close`). The host keeps accepting after Start up to `MaxPlayers` (`--players`, default 4); `ExpectedPlayers` only gates the lobby. On a late `Joined` the host sends existing seats a catch-up delta first, so the joiner's snapshot equals the shadow (a Debug `DE_ASSERT(ShadowMatchesWorld())` in `WriteWorldSettings` guards it). The settings are the compact save with no guests and an empty pack (review M3); the joiner refuses actions until its own pack arrives by `SendOrdered` after Ready, then gets a digest at once. WorldDelta, Digest and PackDelta go per seat with `SendOrdered` (a broadcast could reach a joiner whose `Joined` the host hasn't handled). Per-seat ready timeout. A farm over the settings cap kicks the joiner with a logged reason (L7). `COOP_PROTOCOL` 1 → 2. `--late-join-at=<s>` (run length max(seconds, late + 40 s)).
- **Check H3** (`--check --net-loopback=4 --late-join-at=120`, 13 checks): the late peer loads, matches the host digest within 15 s, starts with empty slots, leaves and rejoins under its name with its saved pack back, and matches again.
- **Results (Debug).** Windows: `Dingo-NetTests` 21/21 (234 assertions) ×5; H3 13/13 ×3 (load 0.07 s, first compare 0.10 s, 0 mismatches) and 13/13 with `--net-loss=5 --net-lag=100 --net-jitter=30`; `--net-loopback=4 --seconds=120` 8/8; headless `--check` 913/0. Linux (WSL): build with no warnings in changed files, `Dingo-NetTests` 21/21, net check 8/8, H3 13/13 (48 compares, 0 mismatches), headless `--check` 913/0. Not run: Doxygen (CI checks it), two PCs over a real LAN, DX11/DX12 (no rendering change).
- **Review (engine-reviewer).** No High. M1 silent sync failure (fixed: `SyncFailed` event, client abandons, host kicks). M2 docs said late join was missing (fixed). M3 joiner played with the host's pack (fixed: empty pack, actions blocked until its own). Lows all fixed: L1 snapshot-timing comment + Debug assert; L2 ordering doc; L3 handler copy; L4 dead `GuestSeat::Late`; L5 rejoin step in H3 and a lossy run; L6 test `reader.Ok()` and the joining-`OnState` case; L7 oversized farm kick; L8 cap and `SendOrdered` docs.
- **DingoNet gaps found** (no workaround): G6 and G7 below.

## DingoNet issues (G1–G3 filed 2026-12-09 as KingoBoiii/DingoNet #28–#30; G4–G7 still drafts)

**G1 (DingoNet #28). `Replicator::SetState(NetId, std::span<const uint8_t>)`: mutable per-object state for late join**
- **Why:** initial bytes are immutable after `Spawn` (`Replication.h:125`). A joiner gets stale spawn state, and any per-object state that changes (a crop, a building's contents) has no snapshot home. Games end up writing their own snapshot protocol, which is what Headstone's `SnapshotSync.h` does.
- **API:** `void SetState(NetId, std::span<const uint8_t>)`, owner or host only. It replaces the bytes sent in the late-join snapshot, and a `StateChanged` event tells current peers (optional, flag in `ReplicationParams`).
- **Target:** v0.5.x if additive with no protocol bump; otherwise v0.6.

**G2 (DingoNet #29). Reliable game messages ordered after a joiner's snapshot**
- **Why:** deltas sent while a joiner's chunked snapshot is in flight can arrive before it or be lost to it. A host-authoritative game can't tell which deltas the snapshot already includes.
- **API:** `Replicator::SendOrdered(seat, msg)` and `BroadcastOrdered(msg)`. They queue per joiner until its snapshot completes, then deliver in order. Or `Replicator::SnapshotBarrier(seat)` returns a sequence number that the game tags its deltas with.
- **Target:** v0.6 (changes the replication protocol, `k_ReplicationProtocol` 3 → 4).

**G3 (DingoNet #30). World settings larger than 64 KB**
- **Why:** `WriteWorldSettings` output is capped at 65000 B (`docs/replication.md:42`). Hearthvale's 96×96 grid (`GameTuning.h:16`, `TileGrid.h:22-53`) is about 120 KB raw.
- **API:** the cap lifts to a `ReplicationParams::MaxWorldSettingsBytes` (default 1 MiB), sent through the existing `ChunkBytes` chunking. Or a `WriteWorldSettings` overload taking a `ByteSink` that may stream in parts.
- **Target:** v0.5.x if chunking already covers settings; otherwise v0.6.

**G4. Debug-ASan package or a documented mapping**
- **Why:** consumers with an ASan config (DingoEngine `premake5.lua:3-13`) must guess whether the Debug lib is safe to link, especially on MSVC, where the annotation macros must match.
- **API:** a `README`/`scripts/README.md` note that Debug links into ASan builds with `_DISABLE_STRING_ANNOTATION` and `_DISABLE_VECTOR_ANNOTATION`, or a `Debug-ASan` package.
- **Target:** v0.5.x (docs) or v0.6 (package).

**G5. Log handler with a user pointer**
- **Why:** `SetLogHandler` takes a bare function pointer (`Log.h`), so an engine can't route per-session or per-layer, and two hosts in one process (loopback tests) can't be told apart.
- **API:** `SetLogHandler(LogHandler2, void* user)` with `LogHandler2 = void(*)(void*, LogLevel, std::string_view)`. The old overload stays.
- **Target:** v0.5.x (additive).

**G6. `Session::Kick(slot, reason)`**
- **Why:** `Kick(slot)` takes no reason, so a guest kicked for a failed sync or an oversized world only sees "Kicked by the host"; the reason is in the host's log only (Hearthvale P6, review M1/L7).
- **API:** `Session::Kick(int slot, std::string_view reason)` carrying the reason to the kicked client's leave event and text. The old overload stays.
- **Target:** v0.6.x if the leave message has room; otherwise v0.7.

**G7. Fail the sync when world settings exceed `MaxWorldSettingsBytes`**
- **Why:** over the cap, the host sends empty settings instead of failing the sync. The engine turns the missing tick into `SyncFailed(Malformed)`, but the real cause is lost.
- **API:** `SyncFailure::TooLarge`, raised on the host (and the client) when `WriteWorldSettings` output is over the cap.
- **Target:** v0.6.x (additive enum value) or v0.7.

## Risks

**Needs testing on a real GPU or owner hardware**
- **R1.** Windows host ↔ Linux client over real UDP (H5): endianness is fine (both x86-64), but firewall prompts, ENet MTU and WSL2 NAT are only seen on real machines.
- **R2.** The v143-built `DingoNet.lib` linking into v145 Debug, Debug-ASan, Release and Distribution.
  - Fine unless the package was built with `/GL`. LTCG objects are tied to one compiler version, so a `/GL` lib from v143 fails at link time in v145 (DingoNet's premake has no `linktimeoptimization` line, so this is not expected).
  - Checked in P0 on the owner's VS 2026.
- **R3.** Real LAN broadcast discovery across two machines, and Windows Defender firewall on 27960/27961.
- **R4.** Steam with a real SDK and app id (480 for testing): `OnlineTransport` Steam path, relay fallback to UDP, redistributable copy on both OSes.
- **R5.** Remote farmers on D3D11, D3D12 and Vulkan: proxy poses and animation drawn identically, no jitter at 144 Hz with 20 Hz tracks, and no pop when a proxy enters `InterpolatedView`.
- **R6.** A minimized or unfocused host on Windows keeps its clients connected for 10 minutes (the original Headstone failure).

**Design risks**
- **R7.** Seam (b)'s derived UUIDs could collide with a random UUID. The odds are 64-bit-collision small, and `CreateEntityWithUUID` already has to handle a taken id. P1 checks what it does then and documents it.
- **R8.** Hearthvale's sim may use unseeded or frame-dependent randomness off the host. Clients only mirror, so this is fine, but the digest compare will flag any client-side mutation that slipped through.
- **R9.** `--net-loopback=4` runs four Scenes in one process. Check memory and fixed-tick cost in Debug (Hearthvale Debug is about 10× slower than Release).
- **R10.** Cloud sessions may not reach GitHub release assets. The `--source` path must work there, or P0 is blocked for cloud work.

## Out of scope

- Dedicated servers, matchmaking, NAT punch-through beyond what Steam provides.
- Client-side prediction and rollback (Hearthvale's 20 Hz farmers and host-applied actions don't need them).
- Automatic per-component replication (N3 = C).
- WebSocket and browser transports.
- Voice, chat beyond a minimal log line, anti-cheat, encryption beyond what Steam provides.
- Any engine-side workaround for G1–G3.
