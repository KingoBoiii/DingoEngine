**Status**: ready (decisions S1–S8 accepted 2026-12-01: all A); next: Phase 1

# Scene files and prefabs

## Context

Every level is built in C++ today, usually in a controller script's `OnStart`. There's no way to save a scene, load one, or reuse an entity template. This plan adds both. A later editor needs them first.

**Where the engine stands (2026-12-01):**
- **A JSON layer already exists.** `SaveData` (`include/DingoEngine/Core/SaveData.h:35`) is a JSON DOM with `FromJson` (`:188`) and `ToJson`. The scene format builds on it, so no new dependency.
- **Entities have stable ids.** Every entity has an `IDComponent` (`Components.h:42`) with a `UUID`, found again with `Scene::GetEntityByUUID`. Two components refer to other entities by UUID: `ParticleEventComponent::Emitter` (`Components.h:818`) and `Constraint3DComponent::Other` (`Components.h:979`). The hierarchy is held through `Entity::SetParent` (`Entity.h:118`), including a joint name (`:125`).
- **The built-in component list is in one place.** `Internal::BuiltinComponents` (`ComponentStorage.h:47`) has 35 types. Game components go to a `CustomComponentPool`, with `ComponentTraits<T>` (`ComponentStorage.h:24`) as the per-type hook.
- **Resources are raw pointers, not handles.** This is the hard part:

  | Field | Where | What it can point at |
  |---|---|---|
  | `SpriteRendererComponent::Texture` | `Components.h:110` | asset or `Texture::Create` |
  | `TextComponent::Font` | `:141` | asset |
  | `SkyboxComponent::Environment` | `:405` | asset |
  | `MeshRendererComponent::Mesh` | `:655` | model submesh, `Mesh::CreateBox/CreateSphere` (`Mesh.h:49`), or game-built |
  | `MeshRendererComponent::Material`, `SkinnedMeshRendererComponent::Material` | `:666`, `:718` | always game-owned; no asset type exists |
  | `SkinnedMeshRendererComponent::Model` | `:713` | asset |
  | `MeshCollider3DComponent::Mesh` | `:950` | as `MeshRendererComponent::Mesh` |
  | `AudioSourceComponent::Clip` | `:1097` | `shared_ptr<AudioClip>` from `AudioEngine::LoadClip` |

- **Asset handles aren't stable across runs.** They last for the manager's lifetime (`docs/asset-pipeline.md` "Handles"). Files must name assets by path. `AssetManager::FindByPath` (`AssetManager.h:241`) and `GetAssetSource` (`:305`) do the conversion, but there is no pointer → handle lookup yet.
- **Animator and ragdoll already name things by string.** `AnimatorComponent::DefaultClip` (`:752`) and `RagdollComponent::Recipe` (`:1056`) serialize as plain strings.
- **Duplication exists.** `Scene::DuplicateEntity` (`Scene.h:136`) copies one entity in the same scene. Prefabs need a cross-file version with fresh UUIDs.

## Decisions (owner, 2026-12-01: all A)

| # | Question | Decision (A) | Rejected (B) |
|---|---|---|---|
| S1 | File format | JSON text through `SaveData`: diffable, readable, already in the engine. Extensions `.dscene` and `.dprefab`. | A binary format: faster, but needs its own reader and can't be diffed. Can be added later as a packed form. |
| S2 | How do files name resources? | A `SceneResources` table the game fills: `resources.Add("crate", mesh)`. Asset-backed pointers are written as `asset:<path>` automatically. Built-in primitives are written as `box:w,h,d` / `sphere:r,rings,segs`. An unknown pointer is written as null and logged once. | Make every resource an asset first (materials and meshes as files). Much bigger; that's editor-era work. |
| S3 | Game components | Opt-in: `SceneSerializer::RegisterComponent<T>("Name", write, read)`. An unregistered game component is skipped and logged once. | Reflection macros on every field. More magic, harder to debug. |
| S4 | Scripts (`ScriptableEntity`) | Not saved. A file can carry a `"Script": "Name"` string, and the game registers a factory per name. | Leave scripts out entirely; games attach them after load. |
| S5 | Prefab overrides | v1 has none: an instance is a plain copy, and editing the `.dprefab` changes new instances only. No nested prefabs. | Unity-style overrides and nesting. Several more phases; revisit with the editor. |
| S6 | Prefab UUIDs | Instantiate gives every entity a fresh UUID and remaps `Emitter`, `Other` and parent references inside the prefab. References out of the prefab stay as written. | Keep the file's UUIDs. Breaks the second instance. |
| S7 | Runtime state | Saved: what the components hold. Not saved: physics velocities, animator time, particle state, the camera's live matrices. A loaded scene starts as a fresh scene does. | Full snapshot (savegame-style). A separate plan if a game needs it. |
| S8 | Versioning | A top-level `"Version": 1`. A loader for version N reads every older version; unknown fields are ignored, missing fields keep the component default. | Strict: fail on any mismatch. |

## Phases

One phase per session. Each ends with a review, docs and a test-app check. Phases 1 and 4 touch a save format, so they get the Opus row of the agent table: `engine-designer` for the design, `engine-reviewer` for the review.

### Phase 1: Serializer core, value components (Opus, about 1 session)
1. Add `include/DingoEngine/Scene/SceneSerializer.h` and `src/DingoEngine/Scene/SceneSerializer.cpp`: `Save(const Scene&, path)`, `Load(Scene&, path)`, `ToSaveData` / `FromSaveData` for in-memory use. `Load` into a running scene stops it first, as `Clear` does.
2. Write and read every built-in component that holds only values: `ID`, `Tag`, both transforms, `Camera`, `PostProcess`, the four lights, `Fog`, `FogVolume`, `DayNightCycle`, 2D and 3D rigid bodies, the box, circle, sphere and capsule colliders, `Constraint3D`, `CharacterController3D`, `Animator`, `Ragdoll`, `ParticleEmitter`, `ParticleEvent`, `AudioListener`. One write and one read function per type, keyed by a stable name rather than the type list's order.
3. Hierarchy: write the parent's UUID and joint; restore with `SetParent(parent, joint, keepWorldTransform=false)` after every entity exists.
4. A `static_assert` over `BuiltinComponents` so a new built-in component can't be added without a serializer row (as `DE_INSTANTIATE_COMPONENT` does in `Entity.cpp`).
5. Test case `Scene Files`: build a scene with one of each value component, save, load into a second scene, compare field by field.

### Phase 2: Resource references (Sonnet, about 1 session)
1. `SceneResources` (S2): name ↔ pointer table for `Mesh`, `Material`, `Texture`, `Font`, `Model`, `Environment`, `AudioClip`. Passed to `Save` / `Load`.
2. `AssetManager` gains a pointer → handle lookup so asset-backed pointers write as `asset:<path>` without the game registering them. Load resolves the path through `Load`, which is idempotent.
3. Primitive meshes: `Mesh` remembers its creation parameters so `box:` / `sphere:` round-trip. Load creates one per distinct parameter set and keeps it in the table.
4. Serialize the eight resource fields in the Context table, plus `SpriteRenderer`, `CircleRenderer`, `Text`, `Skybox`, `MeshRenderer`, `SkinnedMeshRenderer`, `MeshCollider3D`, `AudioSource`.
5. Extend the `Scene Files` test with assets, primitives and one game-registered material.

### Phase 3: Game components and scripts (Sonnet, about 1 session)
1. `SceneSerializer::RegisterComponent<T>(name, write, read)` (S3), with `SaveData` as the field type. Unregistered types are skipped with a one-time warning.
2. Script factories (S4): `RegisterScript<T>("Name")`, and the `"Script"` field on save and load.
3. Update `docs/scenes-and-ecs.md` with a "Scene files" section.

### Phase 4: Prefabs (Opus, about 1 session)
1. `Prefab` = a parsed `.dprefab` (one root entity and its children), cached by path through `AssetManager` as a new `AssetType::Prefab` (`AssetTypes.h:22`). Scenes are not assets; games load them by path.
2. `Scene::Instantiate(const Prefab&, parent = {}, transform = {})` returns the root `Entity`, with fresh UUIDs and the remap from S6.
3. `SceneSerializer::SavePrefab(Entity root, path)` writes a subtree.
4. Test case `Prefabs`: instantiate twice, check UUIDs differ, a `Constraint3D` between two children points at its own copy, and a reference out of the prefab is kept.

### Phase 5: Packing, hot reload and showcase (Sonnet, about 1 session)
1. `.dscene` and `.dprefab` go into `.dpak` packages like other assets (`docs/asset-pipeline.md` "Packages").
2. Hot reload for prefabs: a changed `.dprefab` reloads the cached `Prefab`; existing instances stay as they are (S5).
3. Showcase: move DungeonCrawler3D's level out of its controller script into `assets/scenes/dungeon.dscene` with prefabs for props and enemies. Add a `--check` mode that loads, saves to a temp file, reloads and compares.
4. New page `docs/scene-files.md`; `ROADMAP.md` entry for the release.

## Left out
- An editor, undo and gizmos: a later milestone, built on this.
- Binary scene format (S1 B), full-state snapshots (S7 B), prefab overrides and nesting (S5 B).
- Materials and procedural meshes as asset files.
