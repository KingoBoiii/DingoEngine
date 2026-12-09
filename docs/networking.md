# Networking

The networking module adds online play to a DingoEngine game on top of
[DingoNet](https://github.com/KingoBoiii/DingoNet). It is opt-in: a game that does not ask for it
builds, links and ships exactly as before.

**Status:** in progress. The build side is in place: fetching DingoNet, opting a game in, and the
`DingoEngine-Networking` library. The module's own API (`Dingo::Networking`, a `NetLayer`, scene
replication and transports) comes in later phases and is documented here when it lands.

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
- On Linux a game is not relinked when only `libDingoEngine-Networking.a` changes and none of its own
  sources do; delete the game's executable and build it again after such a change. A new pin is safe: the fetch
  stamps DingoNet's headers, so everything that includes them recompiles.
