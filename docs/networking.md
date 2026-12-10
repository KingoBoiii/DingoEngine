# Networking

The networking module adds online play to a DingoEngine game on top of
[DingoNet](https://github.com/KingoBoiii/DingoNet). It is opt-in: a game that does not ask for it
builds, links and ships exactly as before.

**Status:** part of the engine since v1.6.0; the release packages carry it from v1.6.1. In place: fetching DingoNet, opting a
game in, a `NetLayer` that hosts or joins a session (UDP, loopback, Steam, or any DingoNet transport such as TCP), finds LAN games,
pumps the session each frame and routes DingoNet's log into the engine log, and a `NetScene` that
replicates a Scene's entities over it, with late join: a client joining a running game gets the world
as a snapshot, then the object states and ordered messages behind it. Hearthvale's LAN co-op is the
showcase, late join included (`--late-join-at=<s>` tries it headless).

## Versions

- The module is versioned and released with the engine. From v1.6.1 every engine release package
  carries it: see [Using a prebuilt package](#using-a-prebuilt-package).
- It builds against the DingoNet release pinned in `modules/Networking/DingoNet.pin` (DingoNet 0.6.0,
  build 106 today).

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
`DingoEngine-Networking` project and Hearthvale out and prints one line for each saying why.
Everything else still generates and builds.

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
- If the DingoNet package is missing or out of date, `useDingoNetworking()` stops premake with the
  fetch command to run, for the whole workspace. Include a networked game only when the package is
  there (`if not DingoNetProblem then include "..." end`), as the root `premake5.lua` does for Hearthvale,
  so everything else still generates without it.
- On Linux `libDingoEngine-Networking.a` is the project's own output, so a change to the module
  relinks every game that uses it. A new pin is safe too: the fetch stamps DingoNet's headers, so
  everything that includes them recompiles.

### Steam

`useDingoNetworking{ steam = true }` also builds DingoNet's Steam transports into the game when a
Steamworks SDK is found. Steam's licence forbids redistributing the SDK, so no script fetches it:
place it yourself at `vendor/steam` (with `public/` and `redistributable_bin/`), or point premake at
it with `--steam-sdk=<path>`.

- **SDK found**: the game compiles `vendor/DingoNet/steam/*.cpp`, gets that folder and the SDK's
  `public/` on its include path, defines `DE_NET_STEAM=1`, links `steam_api64` (Windows) or
  `libsteam_api.so` (Linux, found beside the executable through `$ORIGIN`), and copies the
  redistributable next to the executable. premake prints `Steam: on (<path>)`.
- **No SDK, or `--no-steam`**: `DE_NET_STEAM=0`, nothing Steam is compiled, and the build succeeds
  with LAN and direct IP only. premake prints `Steam: off (no SDK at vendor/steam)`. A
  `--steam-sdk=` path without a usable SDK stops premake instead, so a typo never ships a build
  without Steam.

The module itself never touches Steam. The game makes the transport with DingoNet's `HostOnline` /
`JoinOnline` (`#include <OnlineTransport.h>`; Steam when it is up, UDP otherwise) and hands it to the
layer, and pumps Steam's callbacks from `NetParams::BeforePoll`, on the same thread and just before
the transport's `Poll`:

```cpp
#if DE_NET_STEAM
params.BeforePoll = [] { SteamAPI_RunCallbacks(); };
// ...
net->Host(Dingo::Net::HostOnline(SteamNetworkingSockets(), SteamNetworkingUtils(), allowed, NetLayer::DEFAULT_PORT));
net->Join(Dingo::Net::JoinOnline(SteamNetworkingSockets(), SteamNetworkingUtils(), lobbyOwner, Dingo::Net::OnlineAddress{ address, NetLayer::DEFAULT_PORT }));
#endif
```

Destroy the NetLayer's session (`Close()`) before `SteamAPI_Shutdown()`. Lobbies stay in the game.

## Using a prebuilt package

A game that links a prebuilt engine package ([Option B](getting-started.md#option-b--link-a-prebuilt-release-package))
needs no DingoNet fetch: from v1.6.1 each `DingoEngine-<version>-<Config>` package holds the module
built for that config, with DingoNet merged in. Packages exist for Debug, Release and Distribution;
Debug-ASan builds the module from source.

```
DingoEngine-Networking.lib           # libDingoEngine-Networking.a on Linux
include/DingoEngine/Networking/...   # the module's headers
include/DingoNet/...                 # DingoNet's public headers
DingoNet-steam/                      # DingoNet's Steam transports, as source
```

- Link `DingoEngine-Networking` next to `DingoEngine`; on Linux put it first on the command line
  (`libDingoEngine-Networking.a libDingoEngine.a`). Windows already needs `Ws2_32` and `Winmm` for
  the engine. The package's `include/` covers every header.
- For Steam, compile `DingoNet-steam/*.cpp` into the game with that folder and the SDK's `public/` on
  the include path, define `DE_NET_STEAM=1` and link the SDK's `steam_api`, as in [Steam](#steam).
  Without Steam, leave `DE_NET_STEAM` undefined: the module and the engine never read it, and an
  undefined macro is 0 in the game's own `#if DE_NET_STEAM`.
- DingoNet and ENet are in the package's `THIRD-PARTY-NOTICES.md`; a networked game ships those
  notices too.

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
- **Sessions.** `Host(port)` and `Join(address, port)` use UDP (default port 27960; `Host(0)` lets
  the system pick and `GetPort()` reports it); `HostLoopback()` and `JoinLoopback(host)` run an
  in-process session between NetLayers in one program, for tests and split-screen; `Host(transport)`
  and `Join(transport)` take a transport the game made, such as Steam's (see [Steam](#steam)). Each
  closes any open session and stops browsing first. `Close()` says goodbye and goes `Offline`
  without raising an event.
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

### LAN discovery

A UDP `Host` also answers LAN browsers on `NetParams::LanPort` (27961) with its name, seats,
whether it accepts players, and up to 256 bytes from `SetLanGameData` (a map name, say). If that
port can't be opened the session still runs; the reason is logged and left in `GetLastError()`.
`LanPort = 0` turns advertising off.

```cpp
net->StartBrowse();                       // asks once a second, from OnUpdate
for (const Dingo::Net::LanHostInfo& host : net->GetLanHosts())
    if (host.ProtocolMatches && host.ContentMatches && host.Accepting)
        ShowRow(host.Name, host.SeatsTaken, host.SeatsMax);
// on click:
net->Join(host.Address, host.GamePort);   // stops browsing
```

A host silent for 3 s drops off the list; `StopBrowse()` clears it. The browser asks the broadcast
address `255.255.255.255`, which leaves through the default network adapter only, so a machine on
two networks may miss hosts on the other; set `LanQueryAddress` to ask one machine or subnet (the
tests use `127.0.0.1`). The match flags compare against the hash at `StartBrowse`, so make the
`NetScene` before browsing.

### NetParams

| Field | Default | Meaning |
|---|---|---|
| `MaxPlayers` | 4 | Seats in a hosted session, the host's included (1-32). |
| `PlayerName` | "Player" | The name the other peers see. |
| `Protocol`, `ContentHash` | 0 | A client whose values differ from the host's is turned away. |
| `Build` | "" | Build text shown in the log when a client is turned away. |
| `Timeout` | 5 s | Silence before a peer is dropped; also the handshake's limit. At least 0.5 s. |
| `LagMs`, `JitterMs`, `LossPercent` | 0 | Simulated bad network on what this peer sends (a DingoNet Conditioner). |
| `LanPort` | 27961 | Where a host answers LAN browsers and browsers ask; 0 turns a host's advertising off (browsers then ask 27961). |
| `LanQueryAddress` | "255.255.255.255" | Where `StartBrowse` sends its query. |
| `BeforePoll` | null | Called in `OnUpdate` just before the session is pumped, while one is open (Steam's callbacks). |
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
  host: a seat finished joining), `SyncFailed` (`Failure` says why; client: the world did not arrive
  whole, so leave the session; host: seat `Owner` never finished joining, so kick it),
  `OwnerChanged`, `OwnershipDenied`, `Reclaimed` (host: a leaving seat's object came back) and
  `Despawning`. The handler may `Close()` the layer, but must not destroy the NetScene.
- **Late join and object state.** A client that joins a running game gets the world as DingoNet's
  snapshot: `Synced`, then a Spawn per object. `SetState(entity, bytes)` (the owner only: the host,
  or a client that `Owns` it) replaces an object's state, the bytes a later joiner's Spawn gets as
  `NetSpawn::Payload` in place of `Replicate`'s. A client's change goes to the host, whose
  `NetKind::OnState` gets it; clients get it through their `OnState` with
  `NetSceneParams::Replication.BroadcastState` on, and without it only for a change made while
  they were still joining (it follows their snapshot), until the host has seen them ready. The peer that set it gets no call. `SetState`
  returns false, with an error in the log, for an entity that is not replicated or not owned here.
  `Replication.MaxWorldSettingsBytes` (1 MB) caps the world settings; the NetScene puts the host's
  tick (8 bytes) ahead of the game's `WriteWorldSettings` bytes, so the game gets 8 bytes less.
  Over the cap the joiner gets `SyncFailed`.
- **Ordered messages.** The host's `SendOrdered(slot, message)` and `BroadcastOrdered(message,
  exceptSlot)` send a reliable game message (its id byte first, or a typed `NetMessage` that is
  `Reliable` and not `ToHost`) behind a joiner's snapshot and the NetScene's own messages. The
  client hands it to the layer's router while it walks the NetScene's events, so a handler for a
  message naming a `NetId` runs after that object's Spawn; a message sent with `Session::Send`
  has no such order and can reach a joiner before the object exists, or before or after an ordered
  message sent around it. On a client, or with no open session, they return false or 0 with an
  error in the log; `SendOrdered` returns false with no log for slot 0 or less, out of range, or
  an empty seat.

  ```cpp
  replication.BroadcastOrdered(OpenGate{ .Gate = gateId });   // host
  net->GetRouter().On<OpenGate>([&](int, const OpenGate& m) {   // client
      replication.GetEntity(m.Gate).GetComponent<GateComponent>().Open = true;
  });
  ```
- **Session end.** The replicated entities stay in the Scene; the NetScene forgets them and gives
  switched bodies their authored type back.
- **Counters.** `GetReplicator()` exposes DingoNet's sync state and drop counters
  (`DroppedStaleOwner`, `DroppedNotOwner`, ...).

## Example: Hearthvale co-op

Hearthvale (`examples/Hearthvale/src/Net/`) is the module's showcase: LAN co-op for two to four farmers, with
the host as the only authority. Its valley steps its own 60 Hz clock rather than the Scene's fixed tick,
so it binds no Scene and replicates no entities; it uses a NetScene for late join and ordered sends:

- `main.cpp` pushes a `NetLayer` before the game layer, with `NetParams::Protocol` set to the game's message
  version, so a peer on another version is turned away.
- `CoopSession` takes the layer's event handler and router ids 0x40–0x4A. The host runs the whole sim and
  sends the world as deltas; a client mirrors it, sends its actions and trades as commands, and checks a
  state digest the host sends every 600 ticks. Deltas, digests and packs go out with `SendOrdered`.
- A farmer may join a started game: its start save is the NetScene's world settings (`WriteWorldSettings`
  on the host, `Synced` on the client), with an empty pack; its own pack follows once it is ready, and
  it sends no farm or item commands until then. A `SyncFailed` ends the join on both sides.
- The menus browse with `StartBrowse`/`GetLanHosts` and list a host as joinable only while it is accepting,
  runs the same protocol and has a free seat. The lobby reads seats from `GetSession()` (`SlotTaken`,
  `NameOf`).
- The game tears the session down in its own `OnUpdate`: it destroys the `CoopSession` (which gives the
  event handler back), then calls `Close()`. A message handler may call `Close()` too (Hearthvale does when
  a start save can't be read); the layer drops the rest of that frame's messages.
- At quit the layer stack deletes layers in push order, so the NetLayer goes before the game layer's
  `OnDetach`. The game ends co-op from `Application::OnDestroy()`, while every layer is still alive.

`Hearthvale --check --net-loopback=4` runs four peers in one process on a simulated clock; see the game's
README for its flags. CI's Linux Release smoke test on master runs it for ten simulated minutes at 5% loss
and 100 ± 30 ms lag, and fails on any digest mismatch or disconnect.

## Tests

`Dingo-NetTests` (`modules/Networking/test/`) is a doctest program, generated only when the DingoNet
package is present. It runs loopback sessions on a simulated clock: a connect with a message each
way, a host that closes, a silent host that times its client out within 6 s, bad loopback joins, and
the log routing. The NetScene cases run two headless Scenes with 100 ms lag and 5% loss each way: a
spawn with its payload, a despawn, a proxy at a steady lag behind a moving entity, stale tracks
dropped after an ownership change, an inactive entity, a prefab's UUIDs, track bytes on entities without a `Transform3DComponent` whose `ReadTrack`
destroys them, a Dynamic body handed from host to client, ordered messages that reach a joining
client after the entities they name, and `SetState` reaching a joined client's `OnState`, a late
joiner's Spawn payload, and the host from a client owner; without `BroadcastState`, a joining client's
`OnState` for a change made while it synced and none after; and a world too large for the client
raising `SyncFailed` on it and, at the sync timeout, on the host. The transport cases use real UDP
sockets on `127.0.0.1` in real time: a host and client exchanging messages, the LAN browser finding
a host (on port 37961, not the default) and joining it, a host with advertising off, and the
transport overloads. Built with a Steamworks SDK, one more case checks that `HostOnline` /
`JoinOnline` fall back to UDP while Steam is down.

```sh
make -j"$(nproc)" config=debug Dingo-NetTests
./build/bin/Debug-linux-x86_64/Dingo-NetTests/Dingo-NetTests
```
