# Asset Pipeline (v0.6)

The `AssetManager` is the engine's central registry and owner of file-backed
assets: textures, shaders, models, fonts, and audio clips. It replaces ad-hoc
calls to the raw `Create*()` factories with **stable UUID handles**, **path
deduplication**, **background loading**, and **hot-reload** of shaders, textures
and models during development.

The raw factories (`Texture::CreateFromFile`, `Model::LoadFromFile`,
`Font::Create`, `Shader::CreateFromFile`, `AudioEngine::LoadClip`) still exist
and are the right tool for *unmanaged* resources — render targets, generated
data, one-off internals. Everything a game loads from disk should go through
the manager.

## Setup

The manager is engine-owned; every `Application` has one. Configure it through
`ApplicationParams::Assets`:

```cpp
ApplicationParams params;
params.Assets.RootDirectory = "assets";   // default
params.Assets.EnableHotReload = true;     // development builds only
params.Assets.HotReloadInterval = 0.5f;   // seconds between file polls
```

Every asset path you pass to the manager is **relative to the root directory**.
A relative root is resolved against the working directory once at startup, so a
game can anchor it to the executable's directory (or a CLI argument) instead of
depending on where it was launched from — the classic cwd-relative asset trap.
If the root does not exist at startup, a warning is logged immediately.

Paths are text in UTF-8. On Windows `path::string()` and `std::filesystem::path(std::string)`
go through the ANSI code page, and `string()` throws on a name the code page can't map (a
Cyrillic user name under code page 1252 puts one in every `%TEMP%` path). Log, compare or store
a path with `FileSystem::PathToUtf8(path)` (or `PathToGenericUtf8` for `/` separators) and
build one from text with `FileSystem::PathFromUtf8(text)`. Strings the manager returns
(`GetAssetSource`) are UTF-8 already; `AssetMetadata::FilePath` (root-relative) is a path, so
convert it too.

To anchor to the executable (v0.6.2), `Platform::FindDirectoryUpward` searches the
exe's directory and up to 8 parents. The same line works for a build that ships a loose
`assets/` beside the exe and a dev build (exe under `build/bin/<Config>/`), and it
works no matter which directory Steam or a shortcut launches the game from (a game that
ships a `.dpak`, below, needs no root at all):

```cpp
#include <DingoEngine/Core/Platform.h>

params.Assets.SetRootDirectory(Platform::FindDirectoryUpward("assets").value_or("assets"));
```

`Platform::GetExecutablePath()` and `GetExecutableDirectory()` are also available.
A path given to the manager (`Load`/`LoadAsync`/`Import`) is always root-relative. The
raw factories (`Font::Create`, `Texture::CreateFromFile`, `Model::LoadFromFile`,
`Shader::CreateFromFile`, `AudioEngine::LoadClip`) look a relative path up under the
same root first (v0.6.3), falling back to the working directory only if no such file
exists there — a fallback for code written before the root existed, not a second meaning
for the path. So `Font::Create("fonts/x.ttf")` and `assets.Load("fonts/x.ttf")` open the
same file. Write such paths root-relative (`"fonts/x.ttf"`): the old
`"assets/fonts/x.ttf"` spelling still opens the file, because a path that starts with the
root folder's name has it stripped, but Debug builds warn once about it, and a package
names its entries root-relative. The shader and font-atlas `.cache` lives beside the executable (v0.6.2),
or under `Platform::GetUserDataDir("DingoEngine")/cache/<exe name>` when that directory is read-only.

Access it anywhere:

```cpp
AssetManager& assets = Application::Get().GetAssetManager();
```

## Handles

Assets are identified by `AssetHandle` — a random 64-bit UUID assigned when a
path is first registered. Handles are stable for the lifetime of the manager
and survive unload/reload cycles (including hot-reload), so game code can hold
handles instead of tracking raw pointers.

- `k_InvalidAsset` is the null handle; test with `IsValidAssetHandle(h)`. A
  default-constructed `AssetHandle` is `k_InvalidAsset` (v0.6.3 — before that it was
  a random value that passed the check), so an unset member reads as "no asset".
  `UUID::Generate()` makes a fresh id, from any thread; `UUID()` is 0.
- The same path always maps to the same handle: loading
  `"sprites/player.png"` twice returns the same handle *and the same loaded
  object* — no duplicate file reads, no duplicate GPU textures.
- Paths are matched by their normalized spelling, so an absolute path under the
  asset root, its relative form, and (on Windows, where the filesystem ignores
  case) `Sprites/Player.png` all name the same registration.
- To go from a loaded object back to its handle, `FindHandle(ptr)` takes a
  `Texture*`, `Model*`, `Font*`, `Environment*` or `AudioClip*` (pass `clip.get()`)
  and returns `k_InvalidAsset` when no registered asset holds that object. It
  compares addresses and never dereferences, so a stale pointer is just a miss.
  `FindModelOfMesh(mesh, &index)` finds the loaded model that owns a `Mesh*` and
  its submesh index. Both are linear scans for the main thread, for saving and
  tools, not for every frame; scene files use them to write `asset:<path>`
  ([Resource references](scene-files.md#resource-references)).

## Loading

```cpp
// Synchronous - Ready when the call returns:
AssetHandle tex  = assets.Load("sprites/player.png");
AssetHandle font = assets.Load("fonts/Inter-Bold.ttf");

Texture* texture = assets.GetTexture(tex);      // or assets.Get<Texture>(tex)
Font*    hud     = assets.GetFont(font);
std::shared_ptr<AudioClip> clip = assets.GetAudioClip(assets.Load("audio/shoot.wav"));
```

Asset types are inferred from the file extension:

| Type | Extensions |
|---|---|
| `Texture2D` | `.png` `.jpg` `.jpeg` `.tga` `.bmp` |
| `Shader` | `.glsl` `.shader` |
| `Model` | `.obj` `.gltf` `.glb` `.fbx` |
| `Font` | `.ttf` `.otf` |
| `AudioClip` | `.wav` `.ogg` `.mp3` |
| `Environment` | `.hdr` (v1.3: a panorama baked to a cube map, see [Environment](environment.md); packs like any file) |
| `IrradianceVolume` | `.dgi` (a baked irradiance volume, see [Global illumination](global-illumination.md); packs like any file) |
| `ColourLut` | `.cube` (a colour look-up table as an RGBA16F `Texture3D` for `ColourGradeSettings::Lut`, see [Colour LUTs](textures.md#colour-luts); get it with `GetColourLut`; packs like any file). A strip-image LUT is a `.png`, so it loads as a `Texture2D`: use `Texture::CreateColourLutFromFile` for those. |
| `Prefab` | `.dprefab` (an entity tree saved by `SceneSerializer::SavePrefab` and spawned with `Scene::Instantiate`, see [Scene files and prefabs](scene-files.md#prefabs); packs like any file) |

A submesh's `DiffuseTexture` is its material's first diffuse image, from a file
beside the model or embedded in it (a GLB's images, an FBX's embedded files);
`Model::Reload` re-reads an embedded one with its model and keeps its `Texture*`.
The mesh UVs are kept as the file stores them, so the texture lands the way the
modelling tool shows it; before 1.0 it was sampled upside down (#272).
Its `BaseColor` is the material's colour: glTF's `baseColorFactor`, else the
diffuse colour with the material's opacity as alpha, white when the file has
neither (OBJ's importer fills in 0.6 grey for a material without `Kd`). Nothing
applies it, so existing scenes look the same: pass it as the mesh colour
(`MeshRendererComponent::Color`, `SubmitMesh`'s colour) for a colour-only pack.

`ModelLoadParams().SetPbrMaterials(true)` turns each material into a metallic-roughness PBR material with
the file's five images (base colour, normal, metallic-roughness, occlusion, emissive), mip chains and
factors, for `Renderer3D` to draw: see [PBR materials](pbr.md#importing-a-gltf-model). Off, a material
has only the diffuse image, as before.

A model whose meshes have bones loads its skeleton, skin weights and animation
clips: `Model::IsSkinned()`, `GetSkeleton()`, `GetAnimation(i)` and
`FindAnimation(name)`. A file with clips but no meshes is a clip library, so
several characters can share one set of animations; `Load(path, ModelLoadParams().SetClipsOnly(true))`
(and `LoadAsync`) loads a library that carries a preview mesh without it. Each skinned `Mesh` keeps its
rest pose in `GetVertices()`, so physics and `Renderer3D::SubmitMesh` see the
character standing in that pose. A model without bones loads exactly as before:
every mesh is pre-transformed into model space, and any clips it has are dropped
with a warning, unless `ModelLoadParams().SetAnimateNodes(true)` loads clips that move its nodes. Drawing and animating skinned models is covered in
[Animation & Skinned Models](animation.md).

A model with clips also reads a text file of clip events beside it, named after it
(`Fox.gltf` → `Fox.events`) if there is one: one event per line, `<clip> <seconds>
<event>` or `<clip> <begin>..<end> <event>`, `#` for comments. A line that doesn't
parse or names a missing clip warns with its line number. See
[Animation events](animation.md#events).

`Load` is synchronous with one caveat: if the same path already has a
`LoadAsync` in flight it does **not** block on it — the call returns the handle
and the background pass publishes as usual, so poll `IsReady(handle)` when you
mix the two for one asset.

**Ownership**: the manager owns everything it loads and frees it all at
shutdown (or on `Unload`/`Remove`). Never `Destroy()`/`delete` a managed asset.
Typed getters return borrowed pointers — `AudioClip` is the exception and is
shared (`std::shared_ptr`), matching how `AudioSourceComponent` holds clips.

**Threading**: the manager is main-thread-only — the thread that drives
`Application::Run`, where the per-frame pump finalizes background loads. The
only exceptions are `GetPendingCount()` and `GetReloadingCount()`, which read
atomics. Decoding happens on an internal worker thread, but that thread never
touches the registry or a loaded object, so calling a getter from your own job
thread races the pump.

**Failure contract**: a failed load logs an error and keeps the asset
registered with `State == Failed`; the typed getters return `nullptr`. A later
`Reload(handle)` — or a hot-reload after the file is fixed — recovers without
re-registering.

## Background loading

```cpp
// Kick everything off at startup - returns immediately:
m_Player  = assets.LoadAsync("sprites/player.png");
m_Music   = assets.LoadAsync("audio/theme.ogg");
m_Duck    = assets.LoadAsync("models/duck.gltf");

// Each frame, until done:
if (assets.GetPendingCount() == 0) { /* everything Ready - start the game */ }
float progress = 1.0f - (float)assets.GetPendingCount() / (float)totalQueued;
```

- **Textures, audio clips, environments, irradiance volumes and colour LUTs** decode on
  a background loader thread; the GPU upload / publish happens on the main thread inside
  the engine's per-frame pump, so no game code ever races the renderer.
- **Shaders, models, fonts and prefabs** load on the main thread instead,
  amortized **one asset per frame** so a
  loading screen keeps animating between them.
- Typed getters return `nullptr` until the asset is `Ready` — draw a
  placeholder or a loading screen, and poll `IsReady(handle)` /
  `GetPendingCount()`.
- `GetPendingCount()` counts `LoadAsync` requests only. Hot-reloads are counted
  by `GetReloadingCount()` instead, so a mid-game reload cannot stall a loading
  bar gating on the former.
- Query the lifecycle with `GetState(handle)`:
  `Unloaded -> Queued/Loading -> Ready | Failed`, plus `Ready -> Reloading ->
  Ready` for an in-place reload (see below).

## Hot-reload (shaders, textures, models & prefabs)

With `EnableHotReload` on, the manager polls the source files of every loaded
**texture**, **shader**, **model** and **prefab** and reloads them in place when they change on disk:

- **Textures** re-decode on the loader thread and swap their contents inside
  the *same* `Texture` object — every `Texture*` held by game code (and every
  cached binding set, through `Texture::GetGeneration`) keeps working, even if the new image
  has different dimensions. `GetId()` stays the same; `GetGeneration()` changes.
- **Shaders** recompile from source, bypassing and rewriting the bytecode disk
  cache. On success the shader's *generation* is bumped and every `Pipeline` /
  `RenderPass` built from it lazily rebuilds on its next bind — no game code
  involved. On a **compile error** the previous program keeps running and the
  error is logged; fix the file and save again.
- **Models** (v0.8) reload into the *same* `Model`, and so does a save of the
  model's `.events` or `.ragdoll` file. See [Model hot-reload](#model-hot-reload-v08).
- **Prefabs** (`.dprefab`) reload on the main thread into the *same* `Prefab`: the pointer
  stays, `GetId()` changes, and entities already instantiated are left unchanged. A file that
  is no longer valid logs a warning and keeps the previous tree and id.

Environments, irradiance volumes and colour LUTs re-decode on the loader thread the
same way. While a texture re-decodes, its state is `Reloading` rather than `Loading`: the
previously loaded object keeps serving, so `IsReady(handle)` stays **true** and
the typed getters keep returning the same live pointer. A save by an artist
never makes a sprite blink out for a few frames.

Only file-backed shaders can hot-reload (`Shader::CreateFromSource` inline
shaders have no file to watch). Fonts and audio clips are not watched.

The one shader the manager watches without owning it is the engine's own lit 3D shader,
`Renderer3D_Lit.glsl`. In a Debug build of the engine made from source it loads from that file
rather than the copy compiled into the library, so the same poll recompiles it when you save, with
the same keep-the-old-program-on-error rule. It is not a registered asset: it has no row in the
Assets tab and no handle. Release and Distribution builds always run the embedded copy, and so
does a Debug build whose source file isn't on disk. See [Lighting](lighting.md).

Hot-reload is a development feature: it costs a timestamp poll every
`HotReloadInterval` seconds — leave `EnableHotReload = false` in shipping
builds.

`AssetManager::Reload(handle)` applies the same in-place refresh for textures,
shaders, models, environments and prefabs, so you can force a reload from your own code (or the debug
panel below) without invalidating anything. Fonts and audio clips are destroyed
and recreated by `Reload`, which *does* invalidate borrowed pointers. It is a
no-op while a load or hot-reload of that asset is already in flight — cancelling
one would only throw away a decode that is about to publish the same file.

### Model hot-reload (v0.8)

A model reloads on the main thread, in the frame its file (or its `.events` or
`.ragdoll` file) has settled. It reads the file into a new model and moves the result into the
existing one, so everything game code may hold keeps working:

| Object | After a reload |
|---|---|
| `Model*` | Same pointer. `GetGeneration()` counts the reloads. |
| `Mesh*` (`SubMesh::Mesh`) | Same object per submesh index, with the new vertices and a new `GetId()`. Extra submeshes are added; missing ones become empty. |
| `Material*` (`SubMesh::Material`) | Same object; slot 0 takes the new diffuse texture. |
| `SubMesh::BaseColor` | The new file's colour per submesh index; white for one that became empty. |
| `Texture*` (`SubMesh::DiffuseTexture`) | Same object per image file, re-read in place when the image file changed, so a material you built from it keeps drawing. A texture the file stopped using stays alive. |
| `AnimationClip*` | Same object per name, with the new keys and events, so an `Animator` playing it keeps playing at its time. A clip that disappeared becomes zero-length; a new one is added. |
| `Skeleton*` | Same object while every joint keeps its name and parent: the rest pose updates and animators keep playing. If the joints changed, a new `Skeleton` replaces it, the old one stays alive (an `Animator` bound to it keeps working), and a `Scene`'s animators start over on the new one with their `DefaultClip`. |

A save of the `.events` file alone only replaces the clips' events (`Model::ReloadEvents()`),
and a save of the `.ragdoll` file alone only the ragdoll recipes (`Model::ReloadRagdollRecipes()`,
[Ragdoll recipes](animation.md#ragdoll-recipes)); the model's ragdolls rebuild.
A file that no longer loads logs an error and leaves the model as it was. Events a
game added with `AddEvent` are replaced by the file's and its `.events` file's, so add
them again when `GetGeneration()` changes. A paused `AnimatorComponent` is posed
again so it shows the new keys. Physics bodies already built from a mesh keep their
shape; a body made after the reload gets the new one, because Jolt's shape cache is
keyed by `Mesh::GetId()`.

Only the model file and its `.events` and `.ragdoll` files are watched. A glTF's `.bin` buffer
isn't, but exporters rewrite the `.gltf` with it. An unmanaged model reloads the
same way with `Model::Reload()`.

## Packages (.dpak)

Every engine file read goes through a virtual file system: the asset root is one mount and
an asset package is another. A shipped game carries `<Game>.dpak` beside its executable
instead of a loose `assets/` folder; the manager mounts it at start-up with the key from
`AssetManagerParams::PackageKey` and stops reading the loose root, and every `Load` and raw
factory call reads from it unchanged. [Shipping a Game](distribution.md) covers the
workflow (the key, `embedPackKey()`, the DingoPack tool), the options and the threat model.
`Package` always leaves out `*.bak` and `*.tmp` files (what `SaveData::WriteFile` leaves
beside a scene or prefab), at any depth, before `Exclude` and `.dpakignore` apply. A `.dscene`
packs like any file, and `SceneSerializer::Load` reads through the same virtual file system,
so a mounted package shadows a loose scene of the same path. A loose scene is read with
`SaveData::ReadFile`, so its `.tmp` / `.bak` recovery still applies.

```cpp
PackageResult result = AssetManager::Package(PackageParams()
    .SetSourceDirectory("assets").SetOutputPath("out/MyGame.dpak").SetKey(key));

PackageHandle dlc = assets.Unpackage("dlc/ForestPack.dpak", key);  // mounted on top
assets.ClosePackage(dlc);
```

`Unpackage` imports every asset the package holds and overrides the root and earlier
packages; assets already loaded from a file it overrides are reloaded. Closing it removes
the registrations it made (their objects freed, so pointers to them go stale) unless
another mounted package holds the same file, and reloads the rest from whatever now wins. Packed files have no write time, so hot-reload never
fires for them.

## The Assets debug panel

Press **F6** for the Assets tab of the engine's built-in Debug window. It shows the asset
root, live registered/loaded/in-flight counts with a load-progress bar, per-type
and per-state breakdowns, and every registration in a filterable table with its
state, type, path and source (the loose root or the package it is read from).

It is also a control surface: toggle hot-reload for the session, press **Reload**
on a texture, shader or model row (in place, so it is safe while the game is
running), or retry everything that failed. **Reload** is disabled for fonts and
audio clips - reloading those destroys and recreates the object, which would
invalidate pointers game code is holding - and **"Reload all loaded"** skips
them for the same reason. There is deliberately no Unload button — unloading
frees the object while game code may still hold the pointer it was handed.

## API summary

| Call | Effect |
|---|---|
| `Import(path)` | Register only (no load). `k_InvalidAsset` for unknown extensions. |
| `Load(path)` | Register + load now (unless a background load is already in flight). |
| `LoadAsync(path)` | Register + load in the background. |
| `Reload(handle)` | Synchronous reload. Textures, colour LUTs, shaders, models, environments, irradiance volumes and prefabs refresh **in place** (pointers stay valid); fonts and audio clips are recreated. No-op while a load is in flight. |
| `Unload(handle)` | Free the object, keep the registration. Invalidates borrowed pointers. |
| `Remove(handle)` | Free + forget. |
| `GetTexture/GetShader/GetModel/GetFont/GetEnvironment/GetIrradianceVolume/GetColourLut/GetPrefab/GetAudioClip(handle)` | Typed access; `nullptr`/empty until the asset has a loaded object. An in-place reload keeps serving the live pointer. |
| `Get<T>(handle)` | Template form of the above (not for `AudioClip`). |
| `IsReady/GetState/GetMetadata(handle)`, `FindByPath(path)` | Queries. `IsReady` stays true across an in-place reload. |
| `FindHandle<T>(ptr)`, `FindModelOfMesh(mesh, &submesh)` | Reverse lookups from a loaded object (Texture, including a `ColourLut`, Model, Font, Environment, IrradianceVolume, AudioClip) or a model's mesh to its handle. Linear; not per frame. |
| `GetRegisteredCount/GetLoadedCount/GetPendingCount/GetReloadingCount()` | Stats (debug/loading UI). |
| `AssetManager::Package(PackageParams)` | Static: pack a directory into a `.dpak` (`PackageResult`: `Success`, `Error`, `FileCount`, `RawBytes`, `PackedBytes`, `Warnings`). |
| `Unpackage(path, key)` | Mount a package in memory on top of what is mounted; returns a `PackageHandle` (invalid on failure, logged). |
| `GetPackageAssets(handle)`, `IsPackageMounted(handle)`, `ClosePackage(handle)` | The registrations a package's files have; whether it is still mounted; unmount it. |
| `GetAssetSource(handle)` | `"loose"`, the package's file name, or `"missing"`. |

The showcase for all of this is
[examples/ArenaShooter](../examples/ArenaShooter/) — a wave-based top-down
shooter that async-loads everything behind a progress bar and demonstrates
live shader + texture editing.

## Limits

- The manager is main-thread-only (`GetPendingCount()` and `GetReloadingCount()` aside). Only
  textures, audio clips, environments, irradiance volumes and colour LUTs decode on the loader
  thread; shaders, models, fonts and prefabs load on the main thread, one per frame when loaded
  asynchronously.
- Hot-reload watches textures, shaders, environments (`.hdr`, reloaded in place and baked again at the next use), irradiance volumes (`.dgi`, reloaded in place), colour LUTs (`.cube`, reloaded in place: same pointer and `GetId`, the frame after the loader thread finishes grades with the new table) and models with their `.events` and `.ragdoll` files. Fonts and audio
  clips are not watched, `Reload` recreates them (invalidating borrowed pointers), a `.dprefab` is watched like a texture (a scene file is not), a glTF's `.bin`
  is not watched, and a file read from a package never reloads.
- Inline shaders (`Shader::CreateFromSource`) have no file to watch.
- A package is read-only and in memory: DLC and patches are mounted on top with `Unpackage`, and
  closing one frees the objects it registered ([Shipping a Game](distribution.md) has its threat
  model).
- Physics bodies built from a model keep their shape through a reload; only bodies made after it
  see the new mesh.
