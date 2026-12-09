# Scene files and prefabs

*(v1.4)*

A scene can be written to a JSON file and read back, and an entity tree can be saved as a **prefab** and spawned
into any scene. Together they let a level be data: a `.dscene` holds the static shell, `.dprefab` files hold the
things a game spawns, and the game's own components and scripts take part by name.

The pieces:

- **`SceneSerializer`**: `Save`, `Load`, `SavePrefab`, and the registration of game components and scripts.
- **`SceneResources`**: the names a file uses for the meshes, materials, textures, models and clips its components point at.
- **`Prefab`**: an asset (`.dprefab`) the AssetManager loads; `Scene::Instantiate` spawns it with a `PrefabPlacement`.

For the scene, entity and component model itself, see [Scenes & ECS](scenes-and-ecs.md). Everything is available
through `<DingoEngine.h>`.

## Saving and loading

`SceneSerializer` saves a `Scene` to a JSON file and builds one back from it: the scene's clear colour and gravity, every entity with its UUID, name, parent, joint and active flag, and its built-in components, including the meshes, materials, textures, fonts, models, skies, particle effects, audio clips and audio buses they point at (see [Resource references](#resource-references)).

```cpp
SceneSerializer::Save(scene, "levels/arena.dscene");

Scene loaded("Arena");
std::string error;
if (SceneSerializer::Load(loaded, "levels/arena.dscene", &error))
    loaded.OnStart();
else
    DE_ERROR("{}", error);
```

`ToSaveData` and `FromSaveData` do the same through a `SaveData` tree, for a caller that keeps the data in memory or inside a bigger file. `Save` goes through `SaveData::WriteFile`, so it creates the folder and leaves the previous file as `<path>.bak`; `Load` reads a file packed in a mounted `.dpak` through the virtual file system (see [Packing](#packing)); a loose file goes through `SaveData::ReadFile`, so when `<path>` is missing it reads a complete `<path>.tmp` (a write stopped between its two renames) and then `<path>.bak`, and when it is unreadable it reads the `.bak`, as a save slot does.

## File format

```json
{
  "Entities": [
    { "Components": { "Transform": { "Position": [1.0, 2.0, 3.0], "Rotation": 0.0, "Size": [1.0, 1.0] } },
      "Name": "Rig", "UUID": "7421903315670190382" },
    { "Active": false, "Components": { "AudioListener": { "Primary": true } },
      "Name": "Ears", "Parent": "7421903315670190382", "UUID": "1893002266118440912" }
  ],
  "Scene": { "ClearColor": [0.1, 0.12, 0.2, 1.0], "Gravity2D": [0.0, -9.81], "Gravity3D": [0.0, -9.81, 0.0] },
  "Version": 1
}
```

- Entities are written parents first, children in `GetChildren()` order, so a file loads in one pass and saving a loaded scene again gives the same bytes. A UUID is a decimal string (a JSON number is not exact above 2^53); the reader also takes an integer.
- A component is written only when it is on the entity, and then every one of its fields is written, with the keys of every object sorted alphabetically (the file does not depend on the platform). A field the file lacks keeps its default when loading, so a file written by hand or by an older build can name only what it changes. Two exceptions: a `Transform` with every value at its default is left out (the entity already has one), and the deprecated `DirectionalLight::Ambient` is written only when it is not 0. Enums are written by enumerator name, quaternions as `[x, y, z, w]`, and a float as the shortest text that reads back to the same value (`0.1`, `1.0`).
- A value that cannot be written (a NaN or infinite float, an enum value with no name) is left out with one warning that names the component and field.
- Loading clears the scene first (it stops it and removes every entity), so call `Scene::OnStart` afterwards: a loaded scene is stopped, and no body, controller, animator pose or script instance is ever saved. It also puts the clear colour and both gravities back to the `Scene` defaults before it reads the file's `Scene` block, so a key the block lacks means the default. The scene's name, its `SceneParams` and the fixed time step (`FixedTimeStep`) are not saved.
- A file that is not an object with an integer `Version` from 1 to `SceneSerializer::k_FormatVersion` and an `Entities` array is refused with the reason in `error`, and so is a load into a scene that is updating, inside a view's `Each`, flushing its queued destroys or inside a script callback (`OnCreate`, `OnStart`, `OnDestroy`, an event or physics callback); the scene stays as it was. A script that wants to load a scene defers the `Load` to the next frame, outside the callbacks (a callback that is not a script's, such as a UI button, is not detected: call `Load` there only between updates). Past that check loading never fails: an unknown field, component or enum name is ignored with one warning (an unknown field names its component and path, as in `PostProcess.Settings.Bloom`), an entity with a missing or repeated UUID gets a new one, and a parent that is missing, is the entity itself or would make a cycle leaves the entity a root.
- Game components and scripts are saved only when registered ([Game components and scripts](#game-components-and-scripts)); anything else is skipped with a warning.

## Game components and scripts

A game component is part of scene files once the game registers it with a name and two callbacks. Register at start-up, on the main thread, before the first save or load; the registration lasts for the process.

```cpp
struct Cargo { int Count = 0; float Weight = 1.0f; UUID Target; };

SceneSerializer::RegisterComponent<Cargo>("Cargo",
    [](const Cargo& cargo, SaveData& out)
    {
        out["Count"] = cargo.Count;
        out["Weight"] = SaveData(static_cast<double>(cargo.Weight));
        out["Target"] = SceneSerializer::UuidToSaveData(cargo.Target);
    },
    [](Cargo& cargo, const SaveData& in, const SceneReadContext& context)
    {
        cargo.Count = in.Get("Count", 0);
        cargo.Weight = static_cast<float>(in.Get("Weight", 1.0));
        cargo.Target = context.MapEntity(SceneSerializer::UuidFromSaveData(in.Find("Target")));
    });

SceneSerializer::RegisterScript<Greeter>("Greeter");
```

- The write callback fills an empty object that is written under `Components.<name>`. The read callback gets a default-constructed `T` (so a field the file lacks keeps the default), then the component is added to the entity. `T` must be default-constructible and, as for every game component, move-constructible and move-assignable.
- `RegisterComponent` returns false, with a warning and nothing registered, for an empty name, a name equal to a built-in component's JSON name (`Transform`, `Transform3D`, `ID`, `Tag`, `MeshRenderer`, and so on: the keys under `Components` in a saved file), a name or type that is already registered, or an empty callback.
- A component or script on a saved entity with no registration is skipped with one warning per type. For a component the warning names the type's pool index (`Internal::CustomComponentIndex`), not its C++ name, which the engine does not know. An unknown component or script name in a file is ignored with one warning.
- Entity references: store the other entity's UUID (`UuidToSaveData` / `UuidFromSaveData`) and pass it through `SceneReadContext::MapEntity` on read. In a plain scene load the UUIDs are the file's and `MapEntity` returns its argument unchanged; a loader that gives entities new UUIDs (prefab instances) remaps them there, so a game component that skips `MapEntity` points at the wrong entity in that case. Register components and scripts before the first load: a registration made from inside a read callback or a script's `OnCreate` is safe, but a file loaded earlier did not see it.
- A script is saved as `"Script": "<name>"` beside `Components`, for an entity whose attached script is exactly a registered type (a subclass needs its own registration). Loading attaches a new instance with `Entity::AddScript<T>()` after every entity, component, parent and active flag is in place, so `OnCreate` sees the finished scene and `OnStart` runs with `Scene::OnStart` as usual. The script's own members are not saved: put what it needs in a registered component.

## Resource references

A component that holds a pointer (`SpriteRenderer`, `Text`, `Skybox`, `GIVolume`, `MeshRenderer`, `SkinnedMeshRenderer`, `MeshCollider3D`, `ParticleEmitter`) or a shared clip and bus (`AudioSource`) is written as text, and read back through a `SceneResources`. Pass one to `Save` and `Load` (or `ToSaveData` and `FromSaveData`):

```cpp
AssetManager& assets = Application::Get().GetAssetManager();
SceneResources resources(&assets, &Application::Get().GetAudioEngine());
resources.Add("crate-material", crateMaterial);    // built in code, so it needs a name
resources.Add("sparks", sparksEffect);

SceneSerializer::Save(scene, "levels/arena.dscene", resources);

Scene loaded("Arena");
if (SceneSerializer::Load(loaded, "levels/arena.dscene", resources, &error))
    loaded.OnStart();
```

A field is written as one of four references, tried in this order, and a null pointer is left out:

| Reference | When | Reads back as |
|---|---|---|
| `res:<name>` | the object is registered with `SceneResources::Add` | the registered object |
| `box:w,h,d` / `sphere:r,rings,segments` | the mesh came from `Mesh::CreateBox` or `Mesh::CreateSphere` (`Mesh::GetPrimitive`) | a mesh owned by the `SceneResources`, one per distinct set of numbers and shared by every field that names it. Sizes go up to `SceneResources::k_MaxPrimitiveExtent` and rings and segments to `SceneResources::k_MaxSphereDivisions` (1024); a bigger number reads as null with a warning, and a bigger primitive mesh is written like any unregistered mesh |
| `asset:<path>` | the AssetManager loaded it (`AssetManager::FindHandle`): a texture, colour LUT (`.cube`, only in a `Lut` field), font, model, environment, irradiance volume (`.dgi`) or audio clip | `AssetManager::Load(path)`, which returns the loaded object when it is already loaded |
| `asset:<path>#<n>` | a `Mesh` field whose mesh is the n-th submesh of a loaded model (`AssetManager::FindModelOfMesh`) | the model's n-th mesh, so a `MeshCollider3D` or a `MeshRenderer` can use a model's geometry |

An object that has no reference (a mesh from `Mesh::Create`, a material or effect never registered) is left out with one warning per entity that names the field and the entity, and the file has no such key. A warning raised while a scene is saved or loaded ends with the entity it concerns, its name and UUID, e.g. `[entity 'Crate' 4471092815]`. An `AudioSource` bus is written by its name (`"Bus": "SFX"`) unless it is the master bus, and read with `AudioEngine::FindBus`; a bus that no longer exists reads as the master bus with one warning.

Reading never fails because of a reference. One that cannot be resolved (an unknown `res:` name, a file that will not load, a submesh index out of range, a malformed `box:` or `sphere:`, a prefix that is not one of the four, or an `asset:` with no AssetManager) leaves that field null with one warning, and the component is still added, so the scene loads with a hole instead of losing the entity. A reference that names the wrong kind of asset (a font where a texture goes) is the same case.

- The overloads without a `SceneResources` write and read only primitive meshes and null references, and warn once per field for everything else. A `Mesh`, `Material` or `Texture` is identified by `GetId()` and the other types by address, so call `Remove` before you delete a registered object, or a later object at the same address would take its name.
- `SceneResources` owns only the primitive meshes it makes. The registered objects, the AssetManager and the AudioEngine must outlive it, and it must outlive every scene loaded through it and every frame that draws them: delete the scenes first, then the `SceneResources`. It is movable, not copyable, and main thread only; a moved-from one is empty (its accessors return null or false) and a scene saved or loaded through it behaves as if no resources were given.
- `asset:` calls `AssetManager::Load`, so a file that is not loaded yet is loaded on the spot; an asset still in flight from `LoadAsync`, or one that fails to load, reads as null with one warning. Wait for the assets a scene file names before loading it.
- A `#` in a file name is read as a submesh suffix only when what follows it is all digits.

## Prefabs

A prefab is one entity and its descendants saved to a `.dprefab` file, to be spawned any number of times into a running or stopped scene. Build the tree in a scene, save it from its root, and load it through the AssetManager:

```cpp
SceneSerializer::SavePrefab(crate, "prefabs/crate.dprefab", resources);   // crate and everything under it

AssetHandle handle = assets.Load("prefabs/crate.dprefab");
Prefab* prefab = assets.GetPrefab(handle);                               // or assets.Get<Prefab>(handle)

PrefabPlacement at;
at.Parent = platform;                        // optional; Joint names a model joint to attach to
at.Position = glm::vec3(0.0f, 1.0f, 0.0f);   // local to Parent; Rotation (3D) or Rotation2D (degrees)
Entity spawned = scene.Instantiate(*prefab, resources, at);   // the root, or an invalid Entity if refused
```

The file is the scene format with only `Version` and `Entities` (no `Scene` block), so `SceneSerializer::Load` also reads it as a scene with one root. `ToPrefabData(root)` gives the same tree as a `SaveData`. The root's own `Parent` and `Joint` are left out so the file has one root; its `Active` flag is kept. `.dprefab` is a normal asset type: it packs, mounts from a `.dpak` and loads like any other file, and `Reload(handle)` re-reads it.

`Instantiate` gives every entity a fresh UUID and makes each reference inside the prefab (a child's parent, a `Constraint3D` partner, a `ParticleEvent` emitter, a registered component's `MapEntity`) point at the new copy. A reference to an entity outside the prefab keeps its file UUID, so it finds an entity of that UUID in the scene (a tether to a fixed anchor, say) and is dangling otherwise. `SavePrefab` warns once per field when it writes one. A placement only sets the root: `Position` and `Rotation` go to its `Transform3D` (or `Rotation2D` to its `Transform`), and its scale is kept. A tree whose entities don't all descend from the first one is attached to it with a warning, and a prefab from a newer format version, or a `Parent` that is not in the scene, is refused and logged.

`PrefabPlacement::RootId` (v1.6) fixes the instance's UUIDs instead: the root gets `RootId`, and each other entity a UUID derived from `RootId` and its UUID in the file, so the same prefab with the same `RootId` gets the same UUIDs in every scene (two peers or a save and its reload agree without sending them). Zero, the default, keeps fresh random UUIDs. If any of the derived UUIDs is already in use in the scene, the instantiation is refused and logged.

Spawning is safe from a script's `OnStart` or `OnUpdate`, between updates and while the scene is stopped (main thread only). An `Instantiate` made from an `OnDestroy` that runs during `Clear` or the scene's teardown is dropped.

- In a running scene the active bodies are built at once (`Scene::GetRuntimeBody3D` is valid on return), their joints at the next physics step, and a `PlayOnStart` audio source plays (a spawn from a script's `OnStart` leaves that to `Scene::OnStart`, so it plays once); an inactive entity stays inactive and has no body.
- Scripts attach after everything else, parents before children, so `OnCreate` already sees the parent and the placed position. `OnStart` runs at `Scene::OnStart` when the scene is stopped, and at the next update when it is running. Only `OnCreate` is ordered parent-first: the `OnStart` order among an instance's scripts is not.
- Warnings about a prefab's contents (an unknown component, an unresolved `res:` name) are logged once per prefab, not once per spawn.

`Reload` keeps the `Prefab*` and swaps the tree inside; `Prefab::GetId()` changes, and instances already made are not touched. A prefab is data, not a live link: editing the file does not change spawned entities, and there are no overrides, variants or nested prefabs. See [Hot reload](#hot-reload) for the watched reload.

## Hot reload

A `.dprefab` is watched when the AssetManager has hot reload on (see [Asset Pipeline](asset-pipeline.md#hot-reload-shaders-textures-models--prefabs)). A saved change reloads on the main thread into the same `Prefab`: the pointer stays, `GetId()` changes, entities already instantiated are untouched, and the next `Instantiate` uses the new tree. A file that is no longer valid logs a warning and keeps the previous tree and id. A scene file is not watched: call `Load` again.

## Packing

`AssetManager::Package` packs `.dscene` and `.dprefab` files like any other file. `SceneSerializer::Load` reads through the virtual file system first, so:

- A `.dscene` packed in a mounted `.dpak` is read from the package and **shadows** a loose file of the same path, as it does for assets. A JSON error in the packed file is final: it does not fall back to a loose copy.
- A loose scene, or an absolute path, is read from disk with `SaveData::ReadFile`, which keeps the `.tmp` and `.bak` recovery described above.
- `*.bak` and `*.tmp` files (what `SaveData::WriteFile` leaves beside a scene) are never packed, at any depth, whatever `Exclude` and `.dpakignore` say.

See [Asset Pipeline](asset-pipeline.md#packages-dpak) and [Asset Packages](distribution.md) for the package workflow.

## Showcase: DungeonCrawler3D

The `DungeonCrawler3D` example is built on these files. Its level is still generated from a seed, so the layout is code, but the pieces are data:

- `assets/scenes/dungeon.dscene` is the static shell: scene settings, the `Camera`, the `Sun` (directional and ambient light), a `GameController` entity with the `DungeonController` script and a `Hud` entity with the `Hud` script.
- `assets/prefabs/` holds `floor`, `wall`, `player`, `skeleton` and `treasure`. The generator spawns the floor, player, enemies and treasure through `Scene::Instantiate` with a `PrefabPlacement` position. The glow material is registered as `res:treasure-glow` in a `SceneResources`, and the scripts are registered with `RegisterScript` before the first `Load`.
- Walls are the exception: the dungeon has about 300, and instantiating them costs roughly ten times a direct build, so the controller creates them in C++. `wall.dprefab` is kept as the reference for the wall's shape, and the check instantiates it.
- `--hot-reload` turns on asset hot reload, so editing a `.dprefab` while the game runs changes what spawns next. `R` reloads the scene file and rolls a new seed.
- `--check` loads the scene and prefabs into scratch scenes, saves and loads the scene again to confirm the bytes are identical, and compares the live counts with the generator for the seed (1 unless `--seed` is given). It logs `[PASS]` and `[FAIL]` lines and `DUNGEON CHECK: N passed, M failed`, then closes.

The example's README lists every flag.

## Tests

The test app has three cases: `--test=files` (scene files, resource references, game components and scripts), `--test=prefabs` (save, load, instantiate, hot reload) and `--test=pack` (a scene and prefab packed and read through a mounted package). The doctests in the unit-test project cover the serializer and the prefab rules, and `DungeonCrawler3D --check` covers the whole path.
