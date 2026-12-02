---
paths:
  - "src/DingoEngine/Scene/**"
  - "include/DingoEngine/**"
  - "src/DingoEngine/Asset/**"
  - "src/DingoEngine/UI/**"
  - "src/DingoEngine/Core/**"
  - "src/DingoEngine/Physics/**"
  - "scripts/check-layers.py"
---

**Engine invariants**
- A new built-in component is registered with `DE_INSTANTIATE_COMPONENT` in `src/DingoEngine/Scene/Entity.cpp` and listed in `Internal::BuiltinComponents` (`include/DingoEngine/Scene/ComponentStorage.h`), or clients can't use it (or it lands in a game-component pool the engine never reads), and added to `Scene::DuplicateSubtree`'s `CopyComponentIfExists` list (`Scene.cpp`), or duplicates silently drop it. It also needs a `BuiltinSerializer<T>` row in `src/DingoEngine/Scene/SceneSerializer.cpp` (a `static_assert` fails the build without one), or scene files drop it; if the type holds a resource pointer, its field goes through `SceneResources` (a `res:`, `box:`/`sphere:` or `asset:` reference, see `.claude/reference/scenes-ecs-physics.md` "Scene files"), and a new resource type needs a `SceneResources` table and an `AssetManager::FindHandle` case. Engine-internal components (`RuntimeComponents.h`, `HierarchyComponent`, `SocketComponent`) are never registered there. `Scene::Instantiate`'s post-read pass (bodies, `PlayOnStart` audio, scripts; `InstantiateImpl` in `SceneSerializer.cpp`) mirrors what `DuplicateSubtree` and `OnStart` do for a new entity in a running scene: a runtime resource a new component gets there needs the same call in both.
- Public components hold settings only. Never put a live handle (body, controller, sound) on one; those live in `Scene/Systems/RuntimeComponents.h`.
- Caches and lookups key on never-reused ids (`Mesh::GetId()`, `Material::GetId()`, `Framebuffer::GetId()`, `Texture::GetId()`, `Sampler::GetId()`, `Skeleton::GetId()`, `AnimationClip::GetId()`), never on addresses: a freed object's address gets reused.
- The 3D "no body" handle is `k_InvalidBody3D` (0xFFFFFFFF), not 0.
- Scripts never step a character controller and never keep a `CharacterController3D*` across `OnStop`/`OnStart`: controllers are rebuilt on `OnStart`.
- The `AssetManager` owns what it loads: never `Destroy()` or `delete` a managed asset.
- `Application::OnDestroy()` stays in `Run()`'s exit path, never in `Destroy()`, where virtual dispatch no longer reaches the override. GPU teardown goes in `Layer::OnDetach`.
- Any new code that reads a transform as world space goes through `HierarchySystem`.
- A factory returns a ready object or `nullptr`, and `delete` frees everything; engine-only surface is private or under `Internal` (docs/conventions.md). SemVer from 1.0.0 (docs/versioning.md): an API addition waits for a minor release, a removal or rename for a major one.
- A new scene system skips entities carrying `InactiveComponent`, as every existing one does (`.claude/reference/scenes-ecs-physics.md` "Active").
- A scene call that draws or reads transforms for the camera runs inside a `Scene::InterpolatedView`, or it sees the latest tick instead of the blended pose.

**Layers** (one project; the folders are the layers). A file includes only its own layer or a lower one; siblings on one level never include each other.

| Level | Folder |
|---|---|
| 0 | `Core/`, `Events/`, root headers (`Log.h`, `Assertion.h`, `Version.h`, `Common.h`, `BuildInfo.h`), the pch |
| 1 | `Windowing/`, `Audio/`, `Physics/` |
| 2 | `Graphics/` |
| 3 | `Asset/` |
| 4 | `Scene/` |
| 5 | `UI/` |
| 6 | `ImGui/` |
| 7 | `Runtime/` (Application, Settings, the entry point, the debug panels) and `EntryPoint.h` |

- Three header tiers per layer: public (`include/DingoEngine/<Layer>/`), engine-internal (a named list in `scripts/check-layers.py` that higher layers may include from `src/`; `Graphics/Renderer3DAccess.h` is the model; a lower class's private members reach a higher layer through such an access class, never a `friend` of the higher class) and private (the rest of `src/<Layer>/`, that layer only).
- `python3 scripts/check-layers.py` (text scan, no build; CI runs it in `lint.yml`) fails on an upward, sibling or private include not listed in `scripts/layer-exceptions.txt`, and on a listed line that no longer occurs. Fix the include rather than adding a line; delete a line when you fix one. `--stats` lists every violation.
- `include/DingoEngine/Core/Application.h` and `Settings.h` are one-line forwarding headers to `Runtime/` (removed in 2.0); the exceptions file lists them.
