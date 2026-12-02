# DungeonCrawler3D

A procedurally generated 3D dungeon crawler: rooms and corridors on a seeded grid, a player, skeleton enemies
and treasure on the Jolt-backed `Physics3D`, melee combat, and a follow camera. It is also the scene-files and
prefabs showcase: the scene is a `.dscene` file, the dungeon's building blocks are `.dprefab` files, and the game
code is scripts the scene file attaches by name.

Run it with its own directory as the working directory, so `assets/` resolves:

```
cd examples/DungeonCrawler3D
../../build/bin/Debug-windows-x86_64/DungeonCrawler3D/DungeonCrawler3D.exe
```

On Linux the executable is `build/bin/Debug-linux-x86_64/DungeonCrawler3D/DungeonCrawler3D`.

## Controls

| Action | Input |
|---|---|
| Move | WASD |
| Attack | Space |
| New dungeon | R (reloads the scene file and rolls a fresh seed) |
| Quit | Escape |

## Flags

| Flag | Effect |
|---|---|
| `--seed=<n>` | Generates the dungeon from that seed (the same seed gives the same walls, enemies and treasure) |
| `--night` | Dark dungeon lit by a lantern on the player, with a point light on each treasure |
| `--check` | Loads the scene and prefabs into scratch scenes, round-trips the scene file, compares the live dungeon with the generator, logs `[PASS]`/`[FAIL]` lines and `DUNGEON CHECK: N passed, M failed`, then closes (seed 1 unless `--seed` is given) |
| `--hot-reload` | Turns on asset hot reload, so rewriting a `.dprefab` while the game runs reloads it in place (new instances use the new version, existing ones are untouched) |

The engine's own flags apply too (`--graphics=vulkan|dx11|dx12`, `--window=WxH`, ...).

## Scene and prefabs

| File | Holds |
|---|---|
| `assets/scenes/dungeon.dscene` | Settings, the `Camera`, the `Sun` (directional and ambient light), `GameController` (script `DungeonController`) and `Hud` (script `Hud`) |
| `assets/prefabs/floor.dprefab` | The floor slab |
| `assets/prefabs/wall.dprefab` | A wall block: static box collider (the controller builds the ~300 walls directly, because instantiating them costs several times more; `--check` instantiates the prefab) |
| `assets/prefabs/player.dprefab` | The player: body, collider and the `Player` script |
| `assets/prefabs/skeleton.dprefab` | An enemy with the `Enemy` script |
| `assets/prefabs/treasure.dprefab` | A treasure with the `Treasure` script and the `res:treasure-glow` material |

The layer registers the scripts and the `treasure-glow` material, loads the scene and the prefabs, and
only drives update and render. The controller reads the seed, generates the layout and spawns each prefab with
a `PrefabPlacement` position. `--night` is applied in C++ after the scene loads.

## Assets

`assets/models/parts/` holds the character parts, built by `assets/models/generate_models.js`. The font is Inter
(`assets/LICENSE-Inter.txt`).
