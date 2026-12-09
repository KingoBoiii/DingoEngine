# Networking module review (branch `feat/networking-module`)

One fresh reviewer with no context from the work: **engine-reviewer** (Opus, effort high) read `git diff origin/master...HEAD` (P0–P5b) plus P7's working tree (the soak step, docs, ROADMAP). Each phase's own findings were already fixed (plan "As built"), so this pass looked at the milestone as a whole: the P1 seams against how NetScene and Hearthvale use them, NetLayer lifetime and shutdown across P2/P4/P5b, every decoder that reads network input, the premake opt-in, CI, and docs against code. Nothing was built or run by the reviewer.

Counts: **High 0, Medium 2, Low 5.**

## Fix status

| # | Finding | Status |
|---|---|---|
| M1 | Hearthvale's `useDingoNetworking()` `error()`s when DingoNet is missing, which stops premake for the whole workspace; the docs, both Generate scripts and the build reference said everything else still generates | Fixed: the root `premake5.lua` includes Hearthvale only when `DingoNetProblem` is nil and prints one line otherwise; docs, Generate scripts and `build-details.md` say so |
| M2 | `WorldDeltaMsg::Read` didn't apply the save loader's range checks (crop def and stage, occupant def, size, rotation), so a bad host delta could read out of bounds in `GetCropDef`/`GetBuildDef` on a guest | Fixed: `World/GridRules.h` (`DefLimit`, `CropFieldsValid`, `OccupantFieldsValid`) shared by the save decoder and `WorldDeltaMsg::Read`, which also bounds `Built` and part ids; the other host messages already decode through `DecodeStatePart`/`DecodePack`. Regression checks in the save suite's wire checks |
| L3 | Start-save reassembly took any chunk count (65535 × 60 KB ≈ 4 GB held before rejecting) | Fixed: `COOP_MAX_START_CHUNKS` = 16 and a blob of at most one chunk in `StartChunkMsg::Read` (960 KB cap); regression check |
| L4 | A failed start-chunk send, or a guest that never sends Ready, left the host paused in the lobby | Fixed: a failed send (or a save over the chunk cap) kicks that peer; a guest not Ready 30 s of sim steps after the start is stored, kicked and dropped, and the host unpauses. No dedicated check (exercised only by the loopback run) |
| L5 | `docs/networking.md` said "never close inside an event callback", but `AbandonStart` closes from a message handler (safe: the layer drops the rest of that frame) | Fixed in the doc |
| L6 | "UDP, TCP, loopback or Steam" implied a TCP convenience API | Fixed: the doc says "any DingoNet transport such as TCP" (`Host(transport)`/`Join(transport)`); DingoNet ships `TcpTransport.h` |
| L7 | `Dingo-NetTests` was built in CI but never run | Fixed: `linux-smoke-test.sh` runs it after the unit tests when it was built |

Checked with no finding: `///` on the P1 seams (`AddDestroyCallback`, `RootId`, `SetBodyType`, `OnLateUpdate`); destroy callbacks off while `Clearing` and iterated over a copy; `OnLateUpdate` in both loops; NetLayer destructor, session serial, log-handler and background-update refcounts; NetScene `Ok()` before `subspan`, UUID/NetId maps cleaned on destroy, layer destroy and session end; `ShutdownCoop` from `Application::OnDestroy` before `LayerStack::Clear`, `CoopSession` hands back router ids and the event handler; client→host messages bounds-checked, router enforces `Ok()` and no trailing bytes; guest names capped at 16 characters, guest cap at seat time, save 1 → 2 migration; DingoNet cache key on the pin, smoke tarball without `.a`; the soak runs in Release only on a simulated clock and its pass pattern; scripted runs without a co-op flag push no NetLayer; `--players` and `--net-loopback` clamped to 2..4.

## Soak (P7)

`--check --graphics=headless --net-loopback=4 --net-loss=5 --net-lag=100 --net-jitter=30 --seconds=600`, Windows Debug: 8 passed, 0 failed; 14 day rolls, 201 digest compares (fewest 67, required 48), 0 mismatches, 0 disconnects, apply latency max 8 frames; 259 s wall time. CI runs it in the Linux Release smoke leg on master (`SMOKE_NET_SOAK=1`, 900 s budget).

## Needs a person

Two machines over a real LAN (browse, join, Start now, sleeping together, a guest leaving, the host quitting mid-sleep, remote-farmer animation); Hearthvale co-op on D3D11 and D3D12; a Steamworks SDK build of the module.
