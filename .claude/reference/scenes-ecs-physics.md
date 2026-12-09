# Scenes, ECS & physics

Read on demand from CLAUDE.md. Scene lifecycle, scripts, components, lights, hierarchy, runtime handles and physics.

Index of `##` headings (Grep the heading, then Read just that range):

- Scene and physics worlds, Lifecycle, Scene rendering, Scripts.
- Fixed tick, Components, Lights, Fog.
- Hierarchy, Sockets, Active, Ragdolls.
- Character controllers, Runtime handles, Physics stepping, Physics shapes and queries, Breakable constraints, Scene files.

## Scene and physics worlds

- `Scene` owns entities (EnTT, PIMPL'd) and lazily-created per-dimension physics worlds:
- `Physics2D` (Box2D) / `Physics3D` (Jolt), reached via `Scene::GetPhysics2D()/GetPhysics3D()`.
- A scene only pays for the dimension it uses.

## Lifecycle

- `OnStart` → `OnUpdate` → `OnStop`, `IsRunning()`; `Clear()` also stops.
- `SceneManager` is the default driver: every `SetActiveScene` starts the scene (`OnStart` is idempotent; since v1.0 P9, A301, the first one too), and a switch runs `OnStop`(out)+`OnStart`(in); `CreateScene` never activates.
- `OnPhysicsStart/Stop` are deprecated (A310).
- Scripts can request a switch via `RequestSceneTransition(name)` (drained by `SceneManager::OnUpdate` after the active scene updates).
- Scene sits below Runtime, so it never calls `Application::Get()`: `SceneManager::OnRender`, `AudioSync` and the F9 scene tab read `Internal::GetSceneServices()` (`Scene/SceneServices.h`, engine-internal, main thread only): `Audio` and `Renderer`, which `Application::Initialize` sets once audio exists and `Destroy` clears after the layers detach, before audio is deleted. Null `Renderer` = headless (OnRender is a no-op); null `Audio` = no Application (a static-lifetime scene destroyed after it), and the audio calls are skipped.

## Scene rendering

- `SceneManager::OnRender()` → engine-owned `SceneRenderer`, which reads the primary `CameraComponent` (ortho view from 2D `TransformComponent`, perspective from `Transform3DComponent`), submits the scene's lights through `Scene::SubmitLights`, and draws the 3D pass then 2D as overlay.
- `Scene::RenderEntities/RenderEntities3D` stay public for custom passes.
- `Render(scene, target)` (v0.8.3, #89) renders into a `Framebuffer` (`SetRenderTarget` for the call, the previous target restored); the projections take the aspect of whatever is drawn into: the target, else the current render target, else the swap chain.
- `RenderEntities` (v0.8.3, #94) sorts sprites, circles and text into one stream by world z, then kind (sprite, circle, text: the old pass order), then hierarchy depth, and calls `Renderer2D::Flush()` at every change of kind, since each kind batches separately; text takes its world rotation (#93, `TextParameters::Rotation`).

## Scripts

- `ScriptableEntity` — `OnCreate` → `OnStart` (before physics bake) → `OnFixedUpdate(step)` (v1.0 P9: zero or more times an update from a scene accumulator, `Scene::SetFixedTimeStep` 1/60 s by default, at most 8 steps an update, `GetFixedTimeAlpha`; physics still steps once per update unless `SceneParams::FixedTick`, docs/versioning.md) → `OnUpdate` → `OnDestroy`.
- One script per entity: a second `AddScript` replaces the first after its `OnDestroy`, `Entity::RemoveScript` detaches it, and a detached script is freed at the end of the update (A302).
- A controller script can build the whole world in `OnStart`; keeps game layers tiny (DungeonCrawler3D is the showcase).
- Calling `DestroyEntity` from inside a script's `OnDestroy` is safe:
- `DetachScript` unregisters the script *before* running `OnDestroy`, and `Clear`/`StartScripts`/`OnUpdate`/`ForEachScript` all walk handle snapshots rather than the live script map.

## Fixed tick

- **Fixed tick** (#299, v1.1):
- `Scene(name, SceneParams{ FixedTick, InterpolatePhysics })`.
- Per tick in `Scene::OnUpdate`:
- `Scripts.FixedUpdate` → `RunFixedSystems` (`Scene::AddFixedSystem`, #328) → `FlushPendingDestroys` → `Interpolation.BeforeTick` → `Physics.Step(step)` → `Interpolation.AfterTick` → `++Tick`; the per-frame physics step is skipped.
- `PhysicsInterpolation` (`Scene/Systems/`) keeps `InterpolatedPose3D/2D` (runtime components) with the local pose physics wrote on the last two ticks; the RAII `Scene::InterpolatedView` (nests by depth) writes the blended pose into the transforms for drawing and restores the latest tick on exit.
- Every scene call that draws or reads a transform for the camera (render, lights, `GetCameraViewProjection`, ray/screen helpers, `AudioSync`) opens one, and a new such call must too.
- A pose differing from the stored one (game write, teleport via body/controller) drops the record so the next tick snaps.
- `StopPhysics` clears the records.

## Components

- 3D mirrors 2D — `Transform3DComponent` (pos, quat, scale), `MeshRendererComponent` (`Mesh*` + color + optional `Material*`; `Static` bakes it, v1.0 P5), `RigidBody3DComponent`, `Box/Sphere/CapsuleCollider3DComponent` (collider size = fraction of transform scale), `MeshCollider3DComponent` (v0.6.2: the mesh at the FULL transform scale, like the renderer; null `Mesh` = the entity's `MeshRendererComponent::Mesh`).
- New built-in components must be registered via `DE_INSTANTIATE_COMPONENT` in `src/.../Entity.cpp` and listed in `Internal::BuiltinComponents` (`Scene/ComponentStorage.h`); a static_assert checks the two agree. A type missing from the list goes to a game-component pool, where the engine never sees it. It also needs a `BuiltinSerializer<T>` row in `SceneSerializer.cpp` (a `static_assert` fails the build without one): see "Scene files".
- **Game components** (#328, v1.3): any other `T` in `Entity::AddComponent<T>` lives in a header-only `Internal::CustomComponentPool<T>` (sparse set over `Internal::PagedStorage<T>`, fixed pages so an append never moves a component; `ComponentTraits<T>::Copyable` opts a type out of duplication), one per type in `Scene::m_CustomPools`, indexed by `Internal::CustomComponentIndex<T>()`. EnTT stays out of the headers: the pool keys on the entity handle's slot bits (`k_EntitySlotMask`, static_asserted against EnTT's in `Entity.cpp`). `DestroyEntityNow` removes the entity from every pool, `Clear` clears them, `DuplicateSubtree` copies the copy-constructible ones.
- `Scene::View<Ts...>()` / `Each<Ts...>(fn)` walk the first type's dense array and test the others. While an Each runs its pools are locked: a removal marks the entry (`k_RemovedHandle`) and the erase lands at unlock, highest index first; additions append. `Scene::m_EachDepth` defers `DestroyEntity` like `Updating` does, flushed by the outermost `EndEach` outside an update pass; `FlushPendingDestroys` drains in batches and ignores a nested call (`FlushingDestroys`), since a script's `OnDestroy` can queue more from inside an Each. `SortComponents<T>` is a stable sort, so the order is the same on every standard library.

## Lights

- **Lights** (v0.7):
- `PointLightComponent`, `SpotLightComponent` (position from `Transform3DComponent`, world position under a parent since v0.7.1; spot aim = world `Rotation * Direction`; skipped without its own transform; `Enabled`), `AmbientLightComponent`, and `DirectionalLightComponent` + `Color`/`Intensity` (its legacy `Ambient` (deprecated and 0 by default since v1.0 P9, A305: an `AmbientLightComponent` gives the old look) adds white ambient AND scales the light by `1 - Ambient`, keeping the old `a + (1-a)·N·L` look; up to 4 count, each adding its `Ambient`; components go in entity order, roughly creation order).
- `SceneRenderer` calls `Scene::SubmitLights` (→ `Internal::LightSystem`); a custom 3D pass calls it itself.
- **Default-light rule**: only a registry with NO light component gets a default `DirectionalLightComponent` (a disabled one still counts; a point/spot without a `Transform3DComponent` doesn't, and warns once), and ambient is always set, so an all-lights-off scene goes dark.
- Registered in `DE_INSTANTIATE_COMPONENT`; no runtime handles.
- Gameplay queries:
- `GetLightAttenuation(light, point)` (`Light.h`) is the lit shader's per-light weight (falloff² · cone², no N·L, occlusion or budget) and `Point/SpotLightComponent::ToLight(transform)` builds the light `SubmitLights` submits from a world-space transform (`SubmitLights` passes the world pose; a game passes `GetWorldPosition/GetWorldRotation` under a parent), both on the renderer's own `Graphics/LightMath.h`.

## Fog

- **Fog** (#92):
- `Renderer3D::SetFog(Fog)` / `ClearFog` (`FogMode` and `Fog` in `Light.h`), scene-scoped like the lights and never a light (a fogged scene keeps the default light); `CameraData` appends `FogColor` (a = `MaxOpacity`) and `FogParams` (start, end, density, mode) at 1808 (1840 bytes); the lit shader mixes after the cascade tint, only for a perspective camera (`CameraPosition.w`), toward the target `LitMaterialData::Surface.w` picks from the material's blend mode (0 `FogColor`, 1 black for `Additive`, 2 white for `Multiply`, #152); `Statistics::Fogged`.
- `FogComponent { Fog Settings, UseClearColor, Enabled }` (instantiated, duplicated; `Settings` passes on whole, so a field added to `Fog` reaches the ECS, #163; `UseClearColor` takes `Scene::GetClearColor`):
- `LightSystem::SubmitLights` gets the clear colour and the camera (`Scene::SubmitLights(renderer, camera, shadowProbes)`, which `SceneRenderer` calls with its perspective camera; #168) and passes the camera entity's own enabled one, else the first enabled one in entity order on an entity without a `CameraComponent`, else, only when no camera is passed, the first on one with (a named camera never takes another camera's fog).
- Lighting Test `--fog`.
- See docs/lighting.md.

## Hierarchy

- **Hierarchy** (v0.7.1):
- `Entity::SetParent/RemoveParent/GetParent/GetChildren/FindChild`, `GetWorldTransform/Position/Rotation/Scale`, `SetWorldPosition/Rotation` (3D only: a node without a `Transform3DComponent` reports its parent's 3D world), and the 2D `GetWorldPosition2D/SetWorldPosition2D/GetWorldRotation2D/SetWorldRotation2D`.
- The links live in the engine-internal `Internal::HierarchyComponent` (`Scene/Systems/HierarchySystem.h`), emplaced on the first `SetParent` and never in `DE_INSTANTIATE_COMPONENT`.
- `Transform3DComponent` and `TransformComponent` are local to the parent (2D: position turns with the parent's rotation, z and rotation add, `Size` is never inherited; a parent counts as identity in a dimension it has no transform for); world values are computed on demand and never cached past one pass (the one exception, `SceneData::MeshMemo` in `RenderEntities3D`, reuses a root mesh entity's world matrix, and any mesh entity's world bounds, only while what they were computed from comes back bit-identical, #231), and a root returns its component's own values untouched, which is what keeps flat scenes bit-identical.
- Every world reader (`RenderEntities3D`, `RenderEntities`, `LightSystem`, `CameraUtils`, `AudioSync`, `PhysicsSync`) goes through `HierarchySystem`; a new reader that treats either transform as world space must too.
- A per-entity loop uses a `HierarchySystem::WorldMemo`:
- `Begin` per pass, then each linked entity's world is composed once, parents first, bit-identical to the on-demand functions (without a single link it is the plain component read).
- Sprites tie-break equal world z on depth (parent first).
- Destroy and duplicate take the subtree.
- Physics: bodies bake from the world pose and world scale; dynamic and controller children write back `local = inverse(parentWorld) × simulated`, shallowest first; kinematic children are `MoveKinematic`'d before each step to their end-of-step world pose, extrapolating the nearest ancestor that has a moving body or controller by its velocity (exact for a kinematic ancestor); static children don't follow.
- 2D does the same through `Physics2D::MoveKinematic`/`GetAngularVelocity` (Box2D's approximate trig leaves ~0.1° of angle error).
- Since v0.8 P6 a kinematic child's body ignores every ancestor's body (`Physics3D::IgnoreCollision`, a Jolt `GroupFilter` keyed by body-id pairs; a change wakes both) and every ancestor's character controller ignores it (`CharacterController3D::IgnoreBody`, a `BodyFilter` passed to `ExtendedUpdate`).
- `PhysicsSync::SyncAncestorFilters` works the pairs out at the start of every 3D step and diffs them against the last, so reparenting and runtime bodies take effect on the next step.
- Nothing else is filtered: dynamic and static children, siblings and 2D bodies still collide.

## Sockets

- **Sockets** (v0.8 P6):
- `SetParent(parent, "joint", keep)` (a `const char*` overload keeps a string literal off the bool one) stores an `Internal::SocketComponent` beside the link; world = parentWorld × joint frame × local, the joint frame being `AnimationSystem::JointFrame` (the animator's pose, or the rest pose; position and rotation only, so an FBX root's 0.01 scale isn't inherited).
- `HierarchySystem::LinkTransform` / `WorldMemo::LinkOf` are where a socket enters, so every reader and the physics prediction follow it; unsocketed links compose exactly as before.

## Active

- **Active** (v1.0 P9):
- `Entity::SetActive/IsActive/IsActiveInHierarchy`.
- An engine-internal `InactiveSelfComponent` holds the entity's own flag and a derived `InactiveComponent` marks it or any ancestor off, re-derived over the subtree on `SetActive`, `SetParent`, `RemoveParent` and duplicate.
- Every system skips an inactive entity (2D, 3D, skinned and static drawing, lights and fog, camera and listener picks, animation as a disabled animator, particles, scripts); its bodies and controllers are destroyed and rebuilt at the current transform on activation, a sound stops and `PlayOnStart` starts again, and a script on an inactive entity starts when the entity is first active.
- Hierarchy Test `HierarchyTestActive.cpp`.

## Ragdolls

- **Ragdolls** (#298, physics-coop P1):
- `RagdollComponent { Blend, Strength, DriveFrequency, DriveToAnimation, TotalMass, CollideWithinRagdoll, Recipe }` beside a `SkinnedMeshRendererComponent`.
- `Internal::RagdollSystem` (`Scene/Systems/RagdollSystem.h`, owned by `PhysicsSync::m_Ragdolls`) keeps `RagdollRuntime` (`Parts` parents first with body, joint to the parent part, the body's offset in its joint's rigid world frame, mass and subtree inertia; `PartOfJoint`; its own rest-pose `Animator` when there is no `AnimatorComponent`, which `AnimationSystem::BoundAnimator` falls back to for the palette; `SkeletonId/Revision`; one collision group; `FollowsRoot`).
- `Sync` runs in `PhysicsSync::Start` (dt 0, build only; a ragdoll alone starts the 3D world) and every `Step` after `SyncConstraints`: drops a ragdoll whose skeleton id/revision changed or lost a body, builds pending ones (excluding `InactiveComponent`) from the current animated pose, then sets motors (`k = I·(2π·DriveFrequency)²·Strength`, `I` the subtree's inertia about the joint, capped at `BodyInertia·(2π·0.25/dt)²` so a light body under a heavy subtree never rings above a quarter of the step rate, which is what swung the Fox's tail at 4 and 6 Hz before #307; damping `2√(k·I)`) and the root drive, which adds the root's correction to every part as one rigid motion, measured against the mass-weighted mean velocity; the target's own velocity (`RagdollRuntime::TargetPosition/Rotation`, skipped past a 0.5 m or 1 rad jump) is fed forward so a moving pose isn't trailed by v/ω.
- Under FixedTick the animator holds the interpolated bones, so joint reads and sockets on ragdoll bones lag up to a tick (noted in PhysicsInterpolation.h).
- `RagdollSystem::AfterStep` (end of `PhysicsSync::Step`) records each part's previous and current pose and moves a following entity by `HierarchySystem::SetWorldPosition`; `Scene::OnUpdate` calls `PhysicsSync::PoseRagdolls(alpha)` inside the `InterpolatedView`, which blends the recorded poses (`PhysicsInterpolation` tracks a `FollowsRoot` entity) into `Animator::BlendGlobalTransforms`.
- F9:
- `SceneDebug::RagdollView`/`WriteRagdoll` (Blend, Strength, DriveFrequency, Drive editable).
- A failed build destroys what it made and is rejected once per (skeleton id, revision).
- Dropped by `on_destroy<RagdollComponent>`, `DestroyBodiesForEntity` (destroy, `SetActive(false)`) and `Stop` (`Clear`).
- `EntityOfBody3D` accepts ragdoll bodies (`UserData` = entity); `Scene::GetRagdollBody(entity, joint)`.
- While `FollowsRoot`, `AnimationSystem::Update` skips root motion.
- A ray down from the root at the moment it goes limp stores the entity's height above ground (`GroundHeight`); `Drive` re-seats a `Carried` entity at that height above the ground under the hips when the ragdoll is driven again, eased at `k_SeatSpeed` 2 m/s (`Seating/SeatHeight`); `RagdollRuntime::DrivenFor` runs the first second after limp at `k_SoftStrength` 0.25 (a full-strength restart leaves the tail ringing).
- `RigidBodyParams3D::Mass` (dynamic only, `CalculateInertia` override).
- Recipes (P2):
- `<stem>.ragdoll` beside a model with a skeleton (`Internal::ParseRagdollRecipes`, `Graphics/RagdollRecipeFile.h`, unit-tested; `[name]` sections, the lines before the first one the default; `exclude`, per joint `shape/radius/mass/hinge/swing/twist`), read through `Model::FindRagdollRecipe`; `Model::GetRagdollRecipeRevision()` and `RagdollComponent::Recipe` join the rebuild key (`RagdollRuntime::Recipe/RecipeRevision`, `Rejection`).
- Radii are measured (`MeasureRadii`: 85th-percentile distance of the rest vertices each part moves most, from its bone, clamped to 0.08–0.6 × length, ≥ 8 samples), but mass splits by the automatic (P1) capsule volume, since measured fur made the Fox's tail tip outweigh the hips and the driven hold sagged.
- The AssetManager watches every `CompanionFile` in a policy's `Companions` (model: `.events` → `ReloadEvents`, `.ragdoll` → `ReloadRagdollRecipes`).
- Ragdoll Test `--test=ragdoll` (`RunRecipeChecks` edits a copy in the temp dir; P3 push, stairs and an 8-ragdoll crowd budget).
- A mesh collider added after `OnStart` needs `Scene::CreateRigidBody(entity)`.
- Plan:
- `.claude/plans/done/2026-10-27-physics-coop-plan.md`.

## Character controllers

- `CharacterController3DComponent` — `Scene::OnUpdate` calls `controller->Update(dt)` itself, so a script only *sets* velocity/direction; never step it by hand.
- Controllers are rebuilt on `OnStart`, so scripts must not cache a `CharacterController3D*` across an `OnStop`/`OnStart` cycle (use-after-free).

## Runtime handles

- **Runtime handles** (v0.6.3): public components hold settings only.
- An entity's live physics body (+ 2D shape ids), character-controller slot and playing sound are engine-internal EnTT components in `src/DingoEngine/Scene/Systems/RuntimeComponents.h`, present exactly while the thing they name is alive (emplaced on create, removed on destroy, `registry.clear<T>()` when the world stops).
- So copying, assigning or duplicating a component can never alias a body — never add a handle field back onto a public component, and never add the runtime structs to `DE_INSTANTIATE_COMPONENT`.
- Clients read handles via `Scene::GetRuntimeBody2D/3D`, `GetRuntimeSound`, `GetCharacterController`; 3D's "none" sentinel is `k_InvalidBody3D` = 0xFFFFFFFF, **not 0**.

## Physics stepping

- `Scene::OnUpdate` runs scripts, steps live worlds, writes simulated transforms back (2D → `TransformComponent`, 3D → `Transform3DComponent`).
- The 3D step takes `ceil(dt * 60 - 0.1)` Jolt collision steps, clamped to [1, 4] (v0.6.2; it was always 1, which let bodies tunnel through mesh colliders at 30 fps).
- `Scene::OnUpdate` caps its delta at `PhysicsSync::k_MaxStepTime` = 4/60 s and drops the rest.
- The cap covers scripts and both worlds alike, so `MoveKinematic` targets and controller velocities match what physics simulates, and a scene runs slow through a stall instead of tunnelling.
- Before it (K15), a cold shader cache's 1.3 s first frame dropped DungeonCrawler3D's player through the floor.
- Layers outside a scene still get the real delta.
- Jolt worlds step on the engine job pool (`Internal::Jobs::SharePool`, a `shared_ptr` the world holds, so `SetWorkerCount`/`Shutdown` only detach it; with 0 workers a world owns a thread-less pool). The step runs inside `Jobs::InlineScope`, and pool threads always run `ParallelFor` inline, so a physics job never waits on the pool. Each world still owns its 32 MB `TempAllocator`.
- 3D write-back (`PhysicsSync::Step`): an unparented body asleep at this and the last write-back gets the pose cached on `RigidBody3DRuntime` (`WrittenPosition`/`WrittenRotation`) instead of a Jolt read, so a script's edit to a sleeping body's `Transform3D` is still reverted. Parented bodies always read Jolt. Callers outside `Step` read poses with `GetPositionAndRotation` (no lock).

## Physics shapes and queries

- Shape is baked into the body at creation (no separate 3D shape handles).
- Mesh/ConvexHull shapes are cached per world by `Mesh::GetId()` — never by `Mesh*`, whose address a freed mesh can hand to a new one — and each body wraps the shared shape in its own `ScaledShape`.
- Physics sits below Graphics, so Jolt never includes `Mesh.h`: it reads `RigidBodyParams3D::Mesh` through `Internal::MeshColliderSource` (`Physics/3D/MeshColliderSource.h`, engine-internal: id, a copy of the positions, the index span), which `Graphics/Mesh.cpp` sets at static initialisation; `BuildMeshShape` takes position and index spans.
- Triangle meshes are Static/Kinematic only (Dynamic falls back to the hull) and one-sided; fast bodies against them need `ContinuousCollision` (Jolt `LinearCast`).
- Camera picking:
- `Scene::ScreenPointToRay(screenPos, viewportSize)` + `Ray::IntersectGroundPlane` (perspective cameras only).
- Sensors (#102):
- `IsSensor` bodies never collide, queries skip them by default, `Physics3D::GetSensorOverlaps` / `CharacterController3D::IsOverlapping` / `Scene::GetSensorOverlaps` ask what is inside; `QueryFilter3D` (ignored bodies, `QueryLayers` mask, sensors) on every query; Jolt user data = `QueryLayers << 32 | UserData`, and a Scene keeps the entity in `UserData` (`Scene::GetEntityFromBody3D`).
- Controllers block each other unless `CollideWithCharacters` is off (#101, one `CharacterVsCharacterCollisionSimple` per world).

## Breakable constraints

- `Constraint3DComponent::BreakForce/BreakTorque` (#309) go into `ConstraintParams3D` in `BuildConstraint`.
- Order inside `PhysicsSync::Step`: `SyncConstraints` → `Physics3D::Step` (Jolt's break pass destroys the joints) → `DrainBrokenConstraints`.
- `DrainBrokenConstraints` maps `ConstraintBreak3D::UserData` to the owning entity, checks `Constraint3DRuntime::Constraint` still matches, removes the `Constraint3DComponent` so `SyncConstraints` doesn't rebuild it, and queues a `BrokenConstraint{BodyA, BodyB (runtime Other), Info}`.
- `Scene::DeliverConstraintBreaks` runs after each `Physics.Step` (under FixedTick after `Interpolation.AfterTick`, before `++Tick`), sets `Updating` so destroys defer, and calls `ScriptSystem::DeliverConstraintBroken` for BodyA then BodyB.
- The reaction is read only from constraints active before `Update` (`ConstraintRecord::SolvedLastStep`): Jolt fixes its solved set when a step starts, so a pair woken mid-step still holds its pre-sleep lambda.
- The F9 Constraint3D section shows the limits and the live reaction.

## Scene files

User-facing guide: `docs/scene-files.md`. DungeonCrawler3D is the showcase (shell `.dscene` + prefabs, `--check`; walls spawn in C++ because Instantiate per wall was ~10x slower).

- `SceneSerializer` (`Scene/SceneSerializer.h`, `src/DingoEngine/Scene/SceneSerializer.cpp`; a `friend` of `Scene`): `ToSaveData`/`FromSaveData` (SaveData tree) and `Save`/`Load` (`Save` via `SaveData::WriteFile`; `Load` reads a packed file through the VFS bytes + `SaveData::FromJson`, a loose or missing one through `SaveData::ReadFile`, so `.bak`/`.tmp` recovery is free there, from the VFS root for a relative path that only has its `.tmp`/`.bak` left). Format version 1: `Version`, `Scene` (`ClearColor`, `Gravity2D`, `Gravity3D`), `Entities` in parent-before-child order (`UUID` decimal string, `Name`, `Parent`, `Joint`, `Active:false`, `Components` keyed by name).
- One `BuiltinSerializer<T>` row per type in `Internal::BuiltinComponents` (`Name`, `Kind` = Identity or Full, and one templated `Visit(io, c)` that both writes and reads, so the field list is written once). A `static_assert` fold over the list fails the build for a built-in without a row, and a `static_assert(sizeof(T) == N)` on every row or nested `Fields` type whose members are trivially copyable fails it when a struct grows a field (a new `bool` can hide in padding: BloomSettings, AmbientOcclusionSettings, VolumetricFog after `Temporal`, CharacterController3D, so review those by hand). Animator, Ragdoll and `ParticleEvent::Binding` hold strings and have no guard: `SceneFilesTest` sets every one of their fields to a non-default value; `TextComponent` holds a string, so its guard subtracts `sizeof(std::string)` (40 bytes in MSVC Debug).
- Resource references (Phase 2): `Scene/SceneResources.h` (pimpl `Internal::SceneResourcesData`) holds the name tables (`Add`, `Find<T>`, `FindAudioClip`, `NameOf<T>`, `Remove<T>`), the `AssetManager*` and `AudioEngine*` it is given (Scene must not include Application: `check-layers.py`), and the primitive meshes it owns (`GetBox`, `GetSphere`, keyed by their parameters). Mesh, Material and Texture are keyed by `GetId()`, the rest by address. `WriteCtx::Resources` and `ReadCtx::Resources` are null for the overloads without a `SceneResources`. `ResourceField<T>` marks a pointer field (`k_IsResource`); `ComputeReference` writes `res:` (`NameOf`) > `box:`/`sphere:` (`Mesh::GetPrimitive`) > `asset:` (`AssetManager::FindHandle`, `FindModelOfMesh` adds `#n` for a Mesh field only) > omit plus one warning naming the field; `ResolveReference` splits at the first `:` and reads failures as null plus one warning, and the component is still added. `AudioBusId` is written by `AudioEngine::GetBusName` (non-pure, empty by default, so an engine that does not name buses writes none) unless it is the master bus, and read with `FindBus` (a miss warns and uses `k_MasterBus`).
- Every field of a written component is written, keys sorted by SaveData (no sparse format; a missing key keeps the default on read). `IsDefault` exists only for Transform, which is skipped when all default; the deprecated `DirectionalLight::Ambient` is written only when != 0. `ReadIo` records the keys a `Visit` touches and `WarnUnknown` warns once per unknown key (component and path); `WriteIo` warns once for a NaN, infinity or unnamed enum value it has to drop. Floats go through `to_chars` (shortest round-trip text) and are widened to double in the DOM, because SaveData's own float widening writes 0.1f as 0.10000000149. Enums by enumerator name (unknown name: warn, keep the default). Quaternions `[x,y,z,w]`, read unnormalised.
- Save order: roots in `IDComponent` pool order, then a pre-order walk with children in `GetChildren()` order, so a re-save is byte-stable. Load order: refuse when updating, inside an Each, `FlushingDestroys` or `Scripts.InCallback()` (any script `CallScope`); validate `Version` and `Entities` (scene untouched on failure); `Clear()`; scene settings (reset to the `Scene` defaults, then the optional `Scene` block; `FixedTimeStep` is not saved); create every entity with `CreateEntityWithUUID` in file order (a zero or repeated UUID gets `UUID::Generate()`); apply parents and joints in file order with `SetParent(parent, joint, false)` after a cycle/self/missing-parent pre-check; then `SetActive(false)`. A loaded scene is stopped: the caller runs `OnStart`.
- Game components and scripts (Phase 3): `SceneSerializer::RegisterComponent<T>(name, write, read)` and `RegisterScript<T>(name)` (header templates over private `*Impl` statics; main thread, process-wide). Registries are function-local statics in `SceneSerializer.cpp` (`Custom()`, `Scripts()`): a `CustomRow` (`Has`/`Write`/`Read` type-erased over `Entity::HasComponent/GetComponent/AddComponent<T>`, keyed by name and by `Internal::CustomComponentIndex<T>()`) and a `ScriptRow` (name, `std::type_index`, `Attach` = `AddScript<T>`). A name is refused when it equals any `Rows()` name (Identity rows too), is already taken, or its type is. Save: custom rows after the built-ins under `Components`; `WriteEntity` then lists the entity's pools through `SceneSerializerAccess::ListCustomComponents` (scans `Scene::m_CustomPools`) and `WarnOnce`s per unregistered pool index (`WarnOnce` has no entity suffix, so it is once per save); the script is found with `entity.GetScript<ScriptableEntity>()` and `typeid(*script)` (exact type). Load: `ReadComponents` falls through to the custom rows; `ReadEntities` collects `"Script"` names into `ReadCtx::PendingScripts`, and `FromSaveDataImpl` calls `AttachPendingScripts` after the Active pass (Phase 4's `Instantiate` must do the same, last, after placement and bodies, parents first). The read callback's `SceneReadContext` wraps `ReadCtx::Remap` (`MapEntity`, identity when absent); it and `SceneSerializer` reach each other through `Internal::SceneSerializerAccess`, since the file-local helpers are not friends. A game component with no registration is dropped, so a scene with game state needs both.
- Entity-reference fields (`Constraint3D::Other`, `ParticleEvent` bindings) are UUIDs, valid because UUIDs round-trip.
- Prefabs (Phase 4): `Asset/Prefab.h` (`Prefab`: validated `SaveData` tree, name, id from an atomic counter, `Internal::PrefabAccess::Replace` for Reload; Asset can't include Scene, so `PrefabPlacement` lives in `Scene.h`). `AssetType::Prefab` / `.dprefab` is a policy row in `AssetManager.cpp` (Load via the VFS and `Prefab::Create`, ReloadInPlace keeps the pointer, `HotReloadWatched=true`). The reader is shared: `ReadEntities(..., ReadMode::Scene | Prefab)` returns the entities in file order; Prefab mode ignores the first entity's `Parent`/`Joint` and parents any other parentless or bad-parent entity to it with a warning. `SavePrefab`/`ToPrefabData*` run `WriteSubtree(..., writeRootParent=false)` with `WriteCtx::Subtree` set, so `NoteEntityReference` warns once per field for a built-in UUID field that leaves the subtree (registered components write refs through `UuidToSaveData` and are not covered).
- `Scene::Instantiate` is `InstantiateImpl` in `SceneSerializer.cpp` (private, so it can reach `m_Data`, `Entity::m_Handle` and `AudioSync`): version and parent refusal; a `Remap` pre-pass gives every file UUID a fresh one (UUID 0 is never remapped), so in-prefab references follow and outside ones keep their file UUID; `ReadEntities(Prefab)`; `SetParent` and placement on `Transform3D` else `Transform`; depth-ordered `CreateRigidBody` (physics running) and `AudioSync::PlaySource` for active `PlayOnStart` sources (running); `AttachPendingScripts` last, parents first (`HierarchyDepth` stable sort), so `OnCreate` sees parent and position and `OnStart` comes with the next update. `WarnSet::Shared` points at a static per-`Prefab::GetId()` set so a warning prints once per prefab, not per spawn (the map grows by one set per reload id).
- `PrefabsTest` (test app, `--test=prefabs`) saves a crate, loads it through the AssetManager and instantiates it three times into a running scene (parent, rotation, from a script's `OnUpdate`), then reloads; `PrefabTests.cpp` (doctest) covers the refusals, fresh UUIDs, placement, the outside-reference warning and script order.
- `SceneFilesTest` (test app) round-trips every Full row at non-default values through a `SceneResources` (assets, primitives, `res:` names, a bus) and runs and draws the loaded scene; `SceneSerializerTests.cpp` (doctest) covers the refusal and recovery paths and the reference grammar; both also cover a registered component with an entity reference and a registered script.
