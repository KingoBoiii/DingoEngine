# Networking

The networking module adds online play to a DingoEngine game on top of
[DingoNet](https://github.com/KingoBoiii/DingoNet). It is opt-in: a game that does not ask for it
builds, links and ships exactly as before.

**Status:** in progress. In place: fetching DingoNet, opting a game in, a `NetLayer` that hosts
or joins a session, pumps it each frame and routes DingoNet's log into the engine log, and a
`NetScene` that replicates a Scene's entities over it. Player avatars, prediction and the showcase
come in later phases and are documented here when they land.

## Versions

- The module is versioned on its own, in `modules/Networking/VERSION` (0.1.0 for now), with its own
  `net-vX.Y.Z` tags. It is built from source with the game; the engine release packages don't carry it.
- It builds against the DingoNet release pinned in `modules/Networking/DingoNet.pin` (DingoNet 0.5.0,
  build 102 today).

## Getting DingoNet

The generate scripts fetch the pinned DingoNet release before running premake:
`Generate-Windows.bat` runs `scripts/fetch-dingonet.ps1` and `Generate-Linux.sh` runs
`scripts/fetch-dingonet.sh`. Run either script yourself after changing the pin:

```powershell
./scripts/fetch-dingonet.ps1
```

```sh
bash scripts/fetch-dingonet.sh
```

- The scripts download the release zips for Debug, Release and Distribution, check each against the
  SHA-256 in the pin file, keep them in `vendor/cache/`, and unpack headers and libraries into
  `vendor/DingoNet/`. Both folders are git-ignored. A second run with nothing to do says
  "up to date".
- `--source <path>` (`-Source <path>` in PowerShell) packages a DingoNet checkout instead of
  downloading, for a machine that can't reach the release assets or to try an unreleased DingoNet.
- `--force` (`-Force`) unpacks again even when `vendor/DingoNet` is current, reusing a cached zip whose hash still matches.
- Debug-ASan builds use the Debug package.

Without the package, or with a package whose major.minor.patch does not match the pin (premake ignores the build number; the fetch scripts don't), premake leaves the
`DingoEngine-Networking` project out and prints one line saying why. Everything else still
generates and builds.

## Opting a game in

Call `useDingoNetworking()` in the game's `premake5.lua`, next to `copyAssimpRuntime()`:

```lua
project "MyGame"
    kind "ConsoleApp"
    -- ...
    copyAssimpRuntime()
    useDingoNetworking()
```

- This adds the module's and DingoNet's include folders and links `DingoEngine-Networking`, which
  has DingoNet merged into it: don't link `DingoNet` yourself. On Windows it also links
  `ws2_32` and `winmm`.
- If the DingoNet package is missing or out of date, premake stops at that game with the fetch
  command to run.
- On Linux `libDingoEngine-Networking.a` is the project's own output, so a change to the module
  relinks every game that uses it. A new pin is safe too: the fetch stamps DingoNet's headers, so
  everything that includes them recompiles.

## NetLayer

`Dingo::Networking::NetLayer` (`#include <DingoEngine/Networking/NetLayer.h>`) is one peer of a
session. Push it before the game's own layer:

```cpp
using namespace Dingo::Networking;

NetParams params;
params.PlayerName = "Ada";
params.Protocol = 3;

auto* net = new NetLayer(params);
app.PushLayer(net);
app.PushLayer(new GameLayer(*net));

net->GetRouter().On<ChatLine>([](int seat, const ChatLine& line) { /* ... */ });
net->SetEventHandler([net](const Dingo::Net::Session::Event& e) { /* seat joined, left, lost... */ });

if (!net->Host())                       // or net->Join("192.168.1.20")
    DE_ERROR("{}", net->GetLastError());
```

- **Frame order.** `OnUpdate` receives: it pumps the session, calls the event handler for each
  session event, then dispatches that frame's game messages through the router. `OnLateUpdate`,
  after every layer's `OnUpdate`, sends what was queued so far, so send from the game's `OnUpdate`:
  that leaves the same frame. Layers run `OnLateUpdate` in push order, so a send from the game's
  own `OnLateUpdate` leaves a frame later.
- **Sessions.** `Host(port)` and `Join(address, port)` use UDP (default port 27960);
  `HostLoopback()` and `JoinLoopback(host)` run an in-process session between NetLayers in one
  program, for tests and split-screen. Each closes any open session first. `Close()` says goodbye and
  goes `Offline` without raising an event.
- **State.** `GetState()` is `Offline`, `Hosting`, `Joining` or `Joined`. `GetLocalSeat()` is 0 when
  hosting and -1 until seated. A client that is turned away or loses its host goes `Offline`, with
  the reason ("Host left", "Connection lost (timeout)", "Turned away: ...") in `GetLastError()` and
  the log.
- **Errors.** `Host`, `Join` and the loopback calls return false with the reason in
  `GetLastError()` and the engine log.
- **Messages.** Register handlers on `GetRouter()` once; the router lives as long as the layer.
  Send with `GetSession().Send`/`Broadcast` (DingoNet's API).
- **The event handler** may `Close()` or open a new session; that frame's remaining events and
  messages are dropped.

### NetParams

| Field | Default | Meaning |
|---|---|---|
| `MaxPlayers` | 4 | Seats in a hosted session, the host's included (1-32). |
| `PlayerName` | "Player" | The name the other peers see. |
| `Protocol`, `ContentHash` | 0 | A client whose values differ from the host's is turned away. |
| `Build` | "" | Build text shown in the log when a client is turned away. |
| `Timeout` | 5 s | Silence before a peer is dropped; also the handshake's limit. At least 0.5 s. |
| `LagMs`, `JitterMs`, `LossPercent` | 0 | Simulated bad network on what this peer sends (a DingoNet Conditioner). |
| `Clock` | steady_clock | The session's time source; tests drive it to simulate time. |

Changed params apply at the next `Host` or `Join`.

### Logging

While any NetLayer is attached, DingoNet's log goes to the engine log under the tag `Net`
(`[Net] ...` in `Dingo.log`), at the matching level. With none attached, DingoNet logs errors to
stderr on its own. On attach the layer also checks that the linked DingoNet matches the pin and
logs an error if not.

### Running in the background

While a session is open the application keeps updating when minimised or unfocused
(`Application::SetUpdateInBackground(true)`), so a minimised host doesn't time its clients out. When
the last session in the process closes, the setting goes back to what it was before the first one
opened; a game that wants background updates for good sets them again after that.

## NetScene

`Dingo::Networking::NetScene` (`#include <DingoEngine/Networking/NetScene.h>`) replicates the
entities of one Scene over a NetLayer's session, with DingoNet's `Replicator`. The host marks an
entity with `Replicate`; every client builds it under the same UUID; its owner samples it on the
Scene's fixed ticks and sends its track; every other peer draws it as a proxy, a little behind the
host's clock.

```cpp
using namespace Dingo::Networking;

NetScene replication(*net);                    // before Host or Join
replication.RegisterKind(Kinds::Crate, NetKind{
    .Spawn = [](Dingo::Scene& scene, const NetSpawn& spawn) {
        return scene.Instantiate(*crate, { .Position = ReadPosition(spawn.Payload), .RootId = spawn.EntityId });
    } });
replication.Bind(scene);                       // a Scene with SceneParams::FixedTick

// host, any time the session is open:
NetId id = replication.Replicate(crateEntity, Kinds::Crate, payloadBytes);
```

- **Setup order.** Make the NetScene before `Host` or `Join`: its message ids (`0xE0`-`0xE7` by
  default, `NetSceneParams::Replication.FirstMessageId`) and protocol go into the session's content
  hash, so a peer without one is turned away. One NetScene per NetLayer. If the layer goes first
  (the layer stack deletes layers in push order at exit), the NetScene stops replicating and
  `GetReplicator` may no longer be called. `Bind` a Scene with `SceneParams::FixedTick` before the
  session opens and `Unbind` before the Scene is destroyed or `Clear`ed (Clear does not report
  destroyed entities).
- **Kinds.** Register the same kinds on every peer. `NetKind::Spawn` runs on clients and must
  return an entity with the UUID `NetSpawn::EntityId`: `CreateEntityWithUUID`, or a prefab with
  `PrefabPlacement::RootId`, which gives every child the same UUID on every peer. A client whose
  Scene already holds that UUID (both peers loaded the same scene file) adopts that entity and
  skips Spawn. `NetSpawn::Payload` carries the host's bytes from `Replicate`.
- **Tracks.** By default a track is the root's `Transform3DComponent` local position and rotation
  (identity without one; 13 bytes: centimetre positions up to about ±83 km and a 32-bit rotation), sampled at
  `SendRate` (20 per second) on fixed ticks and drawn on proxies between samples, `RenderDelay`
  behind (default two send intervals). `NetKind::WriteTrack` and `ReadTrack` add up to 242 bytes of
  the game's own (animation state, health; 255 without the pose); `ReadTrack` gets the newest
  sample that has reached the render time, when it is newer than the last one read, and samples
  passed over in between are skipped. Replicate roots: a proxy's pose is applied as a world pose. `SendPose = false` sends only those bytes. An inactive entity
  (`IsActiveInHierarchy` false) is not sampled, so its proxy holds still.
- **Bodies.** A proxy's Dynamic `RigidBody3DComponent` body is switched to Kinematic and moved on
  fixed ticks with `MoveKinematic`, so local bodies and controllers still collide with it. When
  this peer gains ownership the body goes back to Dynamic with the velocity its track had, and
  simulates from there.
- **Ownership.** `RequestOwnership` asks the host (answer: an `OwnerChanged` or
  `OwnershipDenied` event); `ReleaseOwnership` gives it back; `Owns` and `OwnerOf` read it. Tracks
  a former owner sent before the change are dropped by DingoNet. `Replication.AllowTransfer` and
  `MinHold` decide contested requests on the host.
- **Despawn.** Destroying a replicated entity on the host despawns it everywhere; clients get a
  `Despawning` event, then the entity is destroyed. Destroying one on a client only stops tracking
  it there. The host's `Unbind` despawns every replicated entity on the clients.
- **Events** (`SetEventHandler`, raised in `NetLayer::OnUpdate`): `Synced` (client: the host's world
  arrived, the Scene's tick is the host's, `Settings` holds the game's `WriteWorldSettings` bytes;
  host: a seat finished joining), `OwnerChanged`, `OwnershipDenied`, `Reclaimed` (host: a leaving
  seat's object came back) and `Despawning`. The handler may `Close()` the layer.
- **Session end.** The replicated entities stay in the Scene; the NetScene forgets them and gives
  switched bodies their authored type back.
- **Counters.** `GetReplicator()` exposes DingoNet's sync state and drop counters
  (`DroppedStaleOwner`, `DroppedNotOwner`, ...).

## Tests

`Dingo-NetTests` (`modules/Networking/test/`) is a doctest program, generated only when the DingoNet
package is present. It runs loopback sessions on a simulated clock: a connect with a message each
way, a host that closes, a silent host that times its client out within 6 s, bad loopback joins, and
the log routing. The NetScene cases run two headless Scenes with 100 ms lag and 5% loss each way: a
spawn with its payload, a despawn, a proxy at a steady lag behind a moving entity, stale tracks
dropped after an ownership change, an inactive entity, a prefab's UUIDs, track bytes on entities without a `Transform3DComponent` whose `ReadTrack`
destroys them, and a Dynamic body handed from host to client.

```sh
make -j"$(nproc)" config=debug Dingo-NetTests
./build/bin/Debug-linux-x86_64/Dingo-NetTests/Dingo-NetTests
```
