# Rendering notes

Read on demand from CLAUDE.md. Shaders, Renderer2D/3D, lighting, skinning and animation, render targets, post, shadows, compute, particles and the Vulkan/NVRHI rules behind them.

- DingoUI renderer · Shaders and cache · Renderer2D · Renderer3D and batching · Culling.
- Upload arena and instancing · Static batches · Translucency · Lighting and fog · Lit materials.
- Environment and skybox · Volumetric fog (and local volumes, raymarch, debug view) · Pipeline state and winding · Skinning · Animator · Animation events · Root motion · Model reload.
- Render targets and readback (incl. texture mips, arrays, cubes, volumes, HDR) · Post chain · Bloom and ambient occlusion · Shadows and probes.
- Compute (incl. mip, cube and 3D bindings) · Particles · Vulkan and NVRHI rules.

## DingoUI renderer

- **DingoUI renderer** (v1.0, `src/DingoEngine/UI/DingoUI/DingoUIBatcher.cpp`, `Shaders/DingoUI.glsl`): one shader and pipeline (embedded), SDF rounded rects with borders and MSDF text in one vertex stream, each quad clipped in the shader by its own rect, so a frame is one `Renderer::DrawIndexed` per batch (one for up to 32 textures).
- A volatile frame UBO (`1/size`) is written every frame the pass is bound.
- The vertex cache is keyed on a hash of the draw commands plus `Texture::GetId()`s and the target format; an unchanged hash skips the build and the upload.
- Replaced vertex/index buffers are retired for 8 frames (`k_RetireFrames`).
- A texture or font atlas destroyed in `NvrhiTexture.cpp` calls `Internal::NotifyTextureDestroyed` (`Graphics/TextureDestroyedHook.h`, engine-internal), which runs the one callback DingoUI's context sets in its constructor and clears in its destructor: it drops cached vertices and exiting-root commands that name the texture. Graphics never includes UI.
- GPU timer `DingoUI`; Tracy zones `DingoUI::*`.

## Shaders and cache

- Shaders are authored as GLSL, compiled to SPIR-V (ShaderC) and cross-compiled to HLSL/DXBC for D3D.
- `GLM_FORCE_DEPTH_ZERO_TO_ONE` is workspace-global: SPIR-V already emits [0,1] depth — never enable SPIRV-Cross `fixup_clipspace`.
- Depth targets must set `isShaderResource = false`.
- **Shader disk cache** (`.cache/shaders/` beside the executable since v0.6.2 — `CacheManager` falls back to `GetUserDataDir("DingoEngine")/cache/<exe stem>` when that is read-only; it used to follow the cwd) is validated at load: each `.spv`/`.dxbc` carries a header with a source hash (+ entry point/shader model) and a format version, so edited inline or file shaders recompile automatically — no manual cache clearing.
- Bump `k_ShaderCacheFormatVersion` (now 3) in `NvrhiShader.cpp` when compile options or the shader toolchain change.
- **Shader `#include`**: `Internal::ExpandShaderIncludes` pastes `"rel.glsl"` (next to the file; asset root then cwd for inline shaders) and `<DingoEngine/Name.glsl>` (`Internal::EngineShaders`: `DE_ENGINE_SHADER_DIR` in Debug, else the embedded index `s_EmbeddedShaders` in `EngineShaders.cpp`, which every new engine shader must join) per stage after `PreProcess` splits on `#type` (so a file both stages include reaches both), before hashing, once per file a stage; `Shader::GetIncludedFiles` feeds the hot-reload watch (managed and unmanaged: newest write time of the file and its includes).
- `k_ShaderCacheFormatVersion` stays 2: a source without includes hashes as before.
- `PreProcess` splits on `#type` anywhere in the shader's own file, comments included.
- `Fullscreen.glsl` is the vertex stage of a fullscreen pass (`v_TexCoord` (0,0) = the target's first row).
- Vulkan enables `shaderClipDistance` when the GPU has it; without it `GraphicsContext::SupportsClipDistance()` is false and Renderer3D draws no shadows, warning once (#134).

## Renderer2D

- **Renderer2D**: auto-batching quads/circles/MSDF text; default 2000 quads per batch, overflow flushes (configurable via `ApplicationParams`).
- `EndScene` draws quads, then circles, then text; `Flush()` (v0.8.3) draws what is queued so far.
- Each flush claims another batch vertex buffer from a pool sized for `MaxQuads`, so a stream that switches kind often costs buffers, not just draw calls.
- One renderer runs at most `k_MaxScenesPerFrame` (32) `BeginScene`s a frame, the room its volatile camera buffer has on Vulkan (it was 8 before v0.8.3).
- Each batch pass keeps a pipeline per target format (`Internal::GetFramebufferFormatKey`, `Graphics/FramebufferFormat.h`), picked at flush from the current target: a render target need not match the swap chain, which is BGRA8 on most Linux drivers (L16; before it, 2D drawn into an RGBA8 target there was `VUID-vkCmdDrawIndexed-renderPass-02684`).
- Examples whose HUD text must stay above a fade or a flying body give it a `HUD_TEXT_Z` (AngryBirds 0.5), since text no longer always draws last; Marionette and Candlewick draw their HUDs with DingoUI (#251).

## Renderer3D and batching

- **Renderer3D**: CPU-transforms every vertex it batches every frame (an instanced mesh is placed on the GPU, below).
- Since v1.0 P2 `SubmitMesh` only records a `StaticSubmission` (the mesh must stay alive and unchanged until `EndScene`; one with no vertices or no indices is dropped there and not counted, #202); `EndScene` culls, then transforms.
- Batches are grouped per `Material*` (null = built-in default) into `DrawSlot`s in `m_DrawOrder` order; `MaxVertices`/`MaxIndices` (default 64k/96k, configurable) cap one chunk = one draw, and a slot that outgrows it spills into another chunk (v0.6.3).
- Only a single mesh bigger than a whole chunk is dropped, at submit (warn once, `Statistics::DroppedMeshes`).
- `MeshRendererComponent::Visible = false` is per-entity culling.

## Culling

- **Culling** (`Frustum`/`AABB`, `Graphics/Frustum.h`, public; Candlewick's light LOD uses them): world bounds = `AABB::Transformed` (Arvo) padded by 1e-5 of magnitude (`WorldBounds` repeats its arithmetic in the same order, fused with the padding, in SSE lanes), `BoxBehindPlane` with a relative tolerance (`PrepareSceneBounds` tests the camera's four sides as the lanes of one SSE register, `SidePlanes`, each lane in `BoxBehindPlane`'s order, so it culls exactly what the scalar test does; the scalar `CameraSees` stays for skinned submissions, #231); the camera tests its 4 side planes, the far plane only for a material with `DepthTest` + `DepthCompare::Less` into a target with depth (D3D clamps depth to 1, which never passes `Less`), never the near plane (D3D depth clip is off); a non-affine transform is never culled.
- A caster enters the shadow pass only if its caster mask matches a view and its bounds touch a cascade's side planes, or a local light's cube [pos ± reach] (reach = the farthest far corner of its views, past the range for a spot's cone and a face's guard band) and then a view's; the caster AABB the cascades' depth range uses stays exact over every caster, culled or not, and is folded only when a light casts.
- Skinned: rest bounds placed by 8 corners and padded by half (`Bounds`, the casters' box as before), and for culling padded by half the longest side on every axis (`CullBounds`): a pose reaching farther, or hips travelling without root motion, can be culled while visible; an instance with no live mesh takes no budget.
- `MaterialParams::FrustumCulled = false` exempts a material from the camera cull (vertex displacement); the shadow pass never runs a material's shader, so casters cull anyway.
- The far plane also needs zero depth bias (D3D biases before clamping).
- `CullDistance` (both renderer components, the last argument of `SubmitMesh`/`SubmitSkinnedMesh`; perspective only) drops a mesh from drawing and shadows, never from the caster AABB (cascades don't refit when a prop crosses it).
- `SetCullingEnabled(false)` draws everything as before, `SetCullingFrozen` keeps each scene of the frame (by `BeginScene` order) on the `CullView` it had (F4 checkboxes); `Statistics::CulledMeshes/CulledSkinned/CulledCasters`, and `VertexCount/IndexCount` count what was transformed.
- Culling must never change a pixel: the Throughput Test renders the held frame with culling off and on and requires 0 px (its props use a one-sided lit-shader material, and the first frame requires its view at `Less` and `LessEqual` to match at 0 px, since two-sided faces tie at silhouettes and a GPU breaks the ties either way, #224), and requires ≥ 85% culled over the lap of `mixed` and `shadow` (8 frames of `visible_pct`'s window); skinned, with at most a third of the budget in foxes, from a camera among them.

## Upload arena and instancing

- **Upload arena**: one vertex and one 32-bit index buffer for every static chunk of a frame, each scene appending after the last with one upload per buffer (`Renderer::Upload` takes an offset); indices are pre-offset to arena positions; when full it grows to `max(2×, used + need, 64k)` and retires the old pair for 8 frames.
- Lit, shadow and translucent draws are ranged `DrawIndexed`s into it.
- **Instancing** (v1.0 P4): `LayoutStaticSubmissions` first picks every submission's slot (`StaticSubmission::Slot`, shadow-only slots acquired in the old order), then `GroupInstances` counts each (batch, `Mesh::GetId()`)'s copies before culling (`m_InstanceCopies`) and instances them, in every slot they reach, at ≥ `InstanceThreshold` (8) copies or more than `MaxVertices` together, if `Capabilities.Instancing` (`SetInstancingEnabled`, F4) and the material is lit or has `MaterialParams::Instancing` (the count must not depend on the cull, or culling would move a copy between the GPU's and the CPU's rounding); instanced submissions group by (slot, mesh) (`m_InstanceGroupLookup`, with `DrawSlot::LastGroup` skipping the hash for runs; both lookups are `FrameLookup`s, open-addressed tables that `Clear()` by stamp, so a frame of thousands of distinct meshes allocates nothing, #231); the rest are `PlaceInSlot`ed in submission order, so a scene with nothing instanced lays out exactly as before.
- An instanced group is a `ChunkDraw::Group` after its slot's chunks: one `DrawIndexed` from the mesh's own `m_StaticVertexBuffer/IndexBuffer` (`EnsureStaticBuffers`, freed in `~Mesh`/`Reinitialize`, the skinned buffers' lifecycle) with `m_MeshLayout` (`MeshVertex`: `a_Position`, `a_Normal`, `a_TexCoord`), reading 128 B `InstanceRecord`s (model rows, normal-matrix columns, colour, `Misc.x` = ObjectIndex; `TransformStaticSubmissions` writes them) from `m_InstanceBuffer` (storage, from 0 per scene, grown like the object buffer and retired with the arena) at `DE_InstanceDraw.x + gl_InstanceIndex`.
- That base is set before every instanced draw, so every draw starts at instance 0 (D3D's `SV_InstanceID` leaves out the base instance): pushed (`Material::SetDrawConstants`, `Renderer3D::SetInstanceDraw`) when the shader takes `DE_InstanceDraw` as a push-constant block (`DE_INSTANCE_DRAW_PUSH`, the built-in lit and shadow variants, #201), else a 16 B volatile UBO write, which on Vulkan ends the render pass.
- The draws are a frame budget, `k_MaxInstancedDrawsPerFrame` (512), booked per `InstanceCopies` entry (batch × mesh) before culling, in submission order (#199).
- An entry books `LitWrites` (1, +1 if it casts) for its lit slot's group and `CasterWrites` (1 if it casts) for the shadow-only group of its culled casters.
- A forced entry's `LitWrites` book first, since they have no CPU path, and its `CasterWrites` book with the rest.
- Any other entry books both or neither.
- Unspent bookings stay spent, so neither the camera's culling nor the culling toggle moves a mesh between the GPU and CPU transforms.
- Three things still do: scenes earlier in the frame (every scene of a renderer shares the budget), and `shadows` turning on or off, since a scene with only local shadow lights loses its shadows when the camera culls them.
- An entry that doesn't fit batches on the CPU.
- An `Instancing` custom material's lit copies are dropped instead (`DroppedInstancedMeshes`), and its culled casters cast from the CPU.
- `Instancing.glsl` (engine include) places a copy with `InstanceWorldPosition/Normal`, which sum in glm's `mat4 * vec4` order under `precise` so the GPU lands on the CPU batch's exact bits (the dot-product form flipped 18 edge pixels by 138/255 on a real GPU), and the lit and shadow shaders' `ProjectPosition` writes the projection out as multiply-adds under `precise` in every variant, so no driver fuses the two programs' `ViewProjection * world` differently (a plain `mat4 * vec4` loses `precise` in SPIRV-Cross's HLSL, #228); it declares `DE_InstanceData` (binding 9) and `DE_InstanceDraw` (10, or a push-constant block with `DE_INSTANCE_DRAW_PUSH`), found by name (`Material::SetInstanceBuffers`, records re-pointed like the object buffer, the draw UBO in the pass cache key).
- Lit materials draw through an instanced twin (`m_InstancedTwins`, the skinned twins' `GetTwin`/`ReleaseIdleTwins`) on `Renderer3D_Lit.glsl` built with `DE_INSTANCED`; the shadow pass draws a group with `Renderer3D_Shadow.glsl` `DE_INSTANCED` (`GetShadowMaterial(ShadowVariant, groups)`, `m_MeshShadowLayout`), `instanceCount = copies × views`, copy = `gl_InstanceIndex / views`.
- A custom material with `MaterialParams::Instancing` draws every mesh instanced even with instancing off; one whose shader lacks the blocks or puts one on a bound texture's or sampler's binding (Vulkan numbers them together), or that is translucent, draws nothing (warned once).
- Translucent and skinned meshes are never instanced.
- `Statistics::InstancedMeshes/InstancedDraws/InstancedShadowDraws`; `VertexCount` excludes instanced meshes.
- The gate (D2) is against forced-CPU: no channel off by more than 2/255, at most 0.1% of pixels, no coverage change; the Throughput Test checks it by readback in every mode but skinned (static: 0 px), plus `repeat` ≤ 15 draws, and the Batch Test has a custom instanced shader (`k_InstancedShader`).

## Static batches

- **Static batches** (v1.0 P5): `Renderer3D::CreateStaticBatch(StaticBatchParams)` → `std::shared_ptr<StaticBatch>` (`Graphics/StaticBatch.h`; `Add/Update/Remove(StaticMeshId, StaticMesh)`, internals in `src/.../Graphics/StaticBatchData.h`), `SubmitStaticBatch(batch)` in a scene, `OwnsStaticBatch` (another renderer's draws nothing, warned once).
- Entries go `Pending` and are placed at the next submission into a cell of a `CellSize` (32) world grid by their padded bounds' centre, or kept *loose* (resubmitted through `SubmitMesh` every scene: translucent, skinned-only and `Instancing` materials, larger than one draw, non-affine); a live entry whose `Mesh::GetId()` changed (hot reload) is re-placed.
- A dirty cell rebakes (`BakeStaticCell`): members in id order grouped by (material, shadows, groups), chunked by `MaxVertices/MaxIndices` into `StaticCellRange`s (bounds, exact caster min/max, `Meshes`, `Surfaces`), vertices through the same `Renderer3D::TransformVertices` as the CPU batches (so 0 px), its own VB/IB, the old ones retired with the arena's.
- `LayoutStaticBatches` (after the lit slots are acquired) puts each range in view into its slot's `DrawSlot::StaticDraws` (drawn before the chunks; `ChunkDraw::VertexBuffer/IndexBuffer`), culled casters reaching a shadow view and `ShadowsOnly` ranges into `m_StaticShadowDraws`; `PrepareSceneBounds` folds the ranges' caster boxes.
- Baked surface overrides live at fixed records `[1, S)` of the object buffer (`Internal::StaticBatchShared`, shared with every batch so one may outlive the renderer: first-fit `Allocate/Release`, `Revision`, re-uploaded only when it moves or the buffer grows), the scene's own records after them (`DynamicObjectIndex`).
- `Statistics::StaticMeshes/StaticDraws/StaticCellsBaked`.
- Scene: `MeshRendererComponent::Static` (without a `CullDistance`) goes through `Internal::StaticGeometry` (`SceneData::StaticMeshes`, a bake per renderer, at most 4), which compares each entity's draw state every pass, `Update`s on a change (a moved transform warns once a scene) and `Remove`s entities not seen.
- Batch Test and Throughput Test check 0 px against `SubmitMesh`; the Throughput Test takes `--static`.
- *Candlewick*'s `SpawnDecor` (floors, walls, caps, brazier stands, sconces, candles, flask parts) is `Static`.
- `Scene::RenderEntities` culls sprites and circles by a bounding square in clip space (`Renderer2D::Statistics::CulledQuads`, `Renderer2D::SetCullingEnabled`), never text.
- A batch whose material drew nothing for 300 scenes in a row (`k_MaxIdleBatchScenes`) is released.
- `EnqueueBatch` keeps its last key and answer for the scene (`m_LastBatch`, reset in `BeginScene` and wherever `m_Batches` loses entries), so a run of submissions sharing a material skips the hash (#231).
- A submission is a 64 B hot `StaticSubmission` (bounds, mesh, batch, slot/copies/group/chunk, `Seen`: the camera test, made in `PrepareSceneBounds`) plus a `StaticSubmissionData` at the same index of `m_StaticSubmissionData` (transform, colour, material, cull distance, translucent/object/instance indices, chunk offsets), so EndScene's passes stream only the hot records and a culled mesh's cold one is read by the bounds pass alone; `Scene::RenderEntities3D` submits through `Internal::Renderer3DAccess::SubmitMesh` (`Graphics/Renderer3DAccess.h`, a friend like `MaterialAccess`) with bounds it took from `Renderer3DAccess::WorldBounds` (`IsAffine` + `WorldBounds`, what `PrepareSceneBounds` would compute), marked `StaticSubmissionData::BoundsGiven` so `PrepareSceneBounds` skips them; the scene's `SceneData::MeshMemo` reuses a root's world matrix while its position, rotation and scale are bit-identical and the world bounds while the world and the mesh's bounds are, so a still root costs no matrix or bounds work and a child, whose world is composed every pass, reuses only its bounds (#231); `Batch == nullptr` means translucent, and `MaterialBatch::Material` is the batch key's material (#231).

## Translucency

- **Translucent pass** (Headstone #91): a `MaterialParams::Translucent` material's meshes (not `ShadowsOnly`, which batch as before) skip `m_DrawOrder` (`MaterialBatch::Translucent`); `SubmitMesh` adds a `TranslucentSubmission` (so it keeps its place among skinned ones) and `EndScene` transforms a visible one into `m_TranslucentVertices/Indices`, keyed by the transformed centroid (`TranslucentSortKey`: squared eye distance, or `-dot(centre, CameraPosition.xyz)` orthographic), and a translucent `SubmitSkinnedMesh` marks its `SkinnedSubmission::Translucent` and adds one keyed by its rest bounds' centre (an instance's later translucent meshes reuse its first key, so they stay adjacent and upload once).
- `PrepareTranslucentPass` (after the static transform, before the arena upload and the shadow pass) drops culled entries, `stable_sort`s far to near, repacks the static ones in that order into `m_TranslucentChunks`, appended to the arena (one ranged `DrawIndexed` per run of one material in one buffer; a `CullMode::None` material's mesh, every lit one, puts its triangles facing away from the camera by vertex normal first, #150) and, for a shadowed scene, the casting ones again as `ChunkDraw::Translucent` entries the shadow pass draws and the lit pass skips.
- `DrawTranslucentPass` runs after the opaque skinned draws and before particles (in a post scene it calls `ApplyAmbientOcclusion` first, as particles do) (`DrawSkinnedSubmission` is the shared skinned body; a translucent two-sided one draws twice through `Renderer::DrawIndexed(material, cullMode, ...)`, `CullMode::Front` then `Back`, swapped for a mirrored transform, which `Material::GetOrCreateRenderPass(layout, target, cullMode)` caches beside the material's own passes; particles never join the translucent sort, so one behind glass draws over it, a documented limitation); the skin buffer holds 3 writes an instance (shadow, opaque, translucent).
- `Statistics::TranslucentMeshes/TranslucentDraws`.
- Batch Test (`--test=batch`) checks it by stats and readback, `--batch-alpha=<a>` draws three overlapping translucent boxes.
- Checks read what a submission did through `StaticBatch::GetLastBakedCells()` (cells baked by the last `PrepareStaticBatch`, cleared at its start), `GetMeshCell(id)` (nullopt for a removed or unplaced mesh) and `GetCellSize()` (#268).

## Lighting and fog

- **Lighting** (v0.7): `Renderer3D::SubmitLight(Directional/Point/Spot)` + `SetAmbientLight` are scene-scoped (cleared at each `EndScene`); one renderer runs at most `k_MaxScenesPerFrame` (32) scenes a frame, the room its volatile scene buffer has on Vulkan.
- A scene that submits nothing gets `Renderer3DParams`' default light (`SetDirectionalLight` replaces it), pixel-identical to pre-v0.7; any submitted light, even an ignored one, switches it off.
- ≤ 4 directional; point + spot share `GetLocalLightBudget()` (`MaxLocalLights`, capped at 32): frustum-culled, then ranked with ties to the nearer light (distance / range), then submission order (still scenes never flicker), warn once on overflow.
- `Renderer3DCapabilities::LightBudgetFade` (v0.9 P6, #75; 0 = off, the default, so nothing changes) ranks by one continuous `Priority` = score / (1 + nearness) instead and dims each drawn light by a smoothstep of its priority over the first dropped light's (`BudgetFade`), so lights trading places at the edge are both dark when they trade; `SetLightBudgetFade`, `Statistics::FadedLights`.
- Point/spot lights with intensity/range ≤ 0 or non-finite values are ignored; directional lights only reject non-finite ones.
- No tone mapping until v0.9: lights clip (K17) and pop at the budget edge (K16).
- **Lit shader file** (v0.7): `src/DingoEngine/Graphics/Shaders/Renderer3D_Lit.glsl`, embedded into `DingoEngine.lib` by a premake rule running `scripts/embed.lua`; Release/Distribution always use that copy.
- Debug/Debug-ASan load it from `DE_ENGINE_SHADER_DIR` (silently using the embedded copy if the file is missing) and hot-reload it via `Internal::WatchUnmanagedShader` (`Graphics/UnmanagedShaderWatch.h`, which registers a stamp-and-reload callback with the Core file-watch registry `Core/FileWatch.h`; `AssetManager::Update` polls the registry with its own hot-reload poll, and `ConsumeSettledStamp` there is the shared settle rule), only while the AssetManager's opt-in `EnableHotReload` is on.
- **Pitfall**: an OLD Debug exe runs the CURRENT .glsl; hide the file to A/B old code.

## Lit materials

- **Lit materials** (v0.7): `Renderer3D::CreateLitMaterial(MaterialParams)` (lit shader, `CullMode::None`) with per-material `Emissive*`, `Roughness` (0.5) and `Specular` (0 = off); `GetDefaultMaterial()` is shared by every mesh without its own.
- **Surface overrides** (v1.0 P3, `Graphics/SurfaceOverride.h`): `MeshRendererComponent::Surface` (`std::optional`, `SetSurface`/`ClearSurface`) or `SubmitMesh`'s last argument replaces all four for one static mesh on a lit material (a custom shader's or skinned mesh ignores it), so meshes differing only in those share a batch.
- `SubmitMesh` sanitises it into a 32 B `ObjectRecord` (`m_ObjectRecords`, record 0 never read); the arena `Vertex` is 52 B with a trailing `ObjectIndex`, read only through `m_LitLayout` (lit draws; custom and shadow draws keep the 4-attribute `m_Layout`); `UploadObjectRecords` writes a scene's records from 0 into `m_ObjectBuffer` (storage, `DE_ObjectData` block found by name: `Material::SetObjectBuffer`, binding 8 in the lit shader; only its presence joins the pass cache key, and another buffer re-points the cached passes' binding sets, so growing it, mid-frame with the old one retired with the arena's, builds no pipelines), only when the scene has any; the fragment stage reads the record when `v_ObjectIndex != 0`, else the material's UBO, so a scene without overrides is bit-identical.
- The skinned vertex stage writes index 0.
- One material's meshes draw in submission order, so a level folded into one batch can resolve exact depth ties differently (*Candlewick* rooms 1 and 2: one pixel each, where a sconce's flame sphere cuts its cup).
- `Statistics::SurfaceOverrides`.
- *Candlewick* and EchoVault draw their surfaces this way (EchoVault `--freeze` holds the course after 600 fixed steps).
- Texture/sampler **slot 0 only** (anything else warns once and the material is skipped: Vulkan would not reject the invalid binding set); alpha comes from the mesh colour only (ordinary lit draws are unsorted and write depth; `MaterialParams::Translucent`, Headstone #91, turns the depth write off whatever `DepthWrite` says, the twin inherits it, and Renderer3D draws it in the sorted translucent pass under Renderer3D above).
- `EndScene` rebuilds each drawn lit material's binding 1 from its settings every scene (the surface setters don't call `SetUniform`); any `Renderer3D` may draw one; the caller deletes it before the creating renderer shuts down.
- A custom shader brings its own emissive/specular.
- `Material::SetTexture/SetSampler` rebuild the cached passes when a slot's pointer changes, or for a sampler its `GetId()` (#229).
- A texture created at a freed one's address is still caught at bind time, because every texture draws `GetGeneration()` from one shared counter (v0.8.3, #77, formerly K18).

## PBR materials

PBR materials were added in v1.3 Phase 2 (`docs/pbr.md`).

**Shaders**
- The engine owns the PBR shaders (`Graphics/PbrShaders.{h,cpp}`):
  - `Internal::GetPbrShader(Static|Skinned|Instanced)` creates each variant lazily, with hot reload through `WatchUnmanagedShader`;
  - `DestroyPbrShaders` runs first in `Renderer::Destroy`;
  - `Internal::CreatePbrMaterial` needs no renderer, so `Model` can call it.

**Treated as lit**
- `IsLitShader` is true for PBR shaders too. Layout, object records, instancing, translucency and static batches therefore take the lit path.
- `PrepareLitMaterial` branches to `Internal::PreparePbrMaterial`:
  - empty slots 0..4 get the white texture and `GetPbrSampler()` (repeat, trilinear, 8× anisotropic);
  - the 64 B `PbrMaterialData` at binding 1 is written only when it changed.
- `BindsPastItsSlots` checks 5 slots for PBR and 1 for lit.
- `GetTwin` re-copies all 5 slots and the PBR fields on each resolve. A cached twin with the wrong shader is rebuilt.
- PBR honours `MaterialParams::CullMode`. Lit forces None.

**Bindings**

| Binding | Resource |
|---|---|
| 0 | Camera |
| 1 | PbrMaterialData |
| 2–11 | slot texture/sampler pairs |
| 12 | ShadowData |
| 13 | shadow sampler |
| 16 | atlas |
| 17 | ObjectData (`DE_OBJECT_DATA_BINDING`) |
| 18 | instance data |
| 19 | skin palette |
| 14 | `u_EnvironmentSampler` (clamp, for 20 and 21) |
| 15 | `DE_EnvironmentSh` (`readonly` std430 buffer: 9 SH irradiance coefficients) |
| 20 | `u_EnvironmentSpecular` (cube, 6 mips) |
| 21 | `u_EnvironmentBrdf` (128² LUT) |
| 22 | `u_VolumetricFog` (3D, the froxel volume; `DE_VOLUMETRIC_FOG_BINDING 22`, sampler aliased to `u_EnvironmentSampler`) |

- D3D11 limits: constant buffers b0, b1, b2 (push constants) and b12; samplers ≤ s15.

**Shader files**
- `Renderer3D_Lit.glsl` takes its vertex stage from `Renderer3D_MeshVertex.glsl` and its scene declarations from `Renderer3DScene.glsl`. `Renderer3D_Pbr.glsl` includes the same two.
- `Brdf.glsl` is a GLSL subset that also compiles as C++. `BrdfTests.cpp` and `PbrMaterialTest.cpp` include it for their CPU references.

**Colour space**
- Albedo, emissive, the mesh colour, the ambient colour and every light colour are authored in sRGB like lit and decoded in the shader (`SrgbToLinear`). Lighting is linear, with light colours × π, so a white surface under a full-strength white light or ambient matches lit; mid-tone light colours and falloff come out brighter than lit (gamma-correct).
- Mips of albedo and emissive maps are filtered in linear space (`MipFilter::Srgb`, cache suffix `|mips-srgb`); normal maps average as vectors.
- `LinearToSrgb` is applied before the cascade tint and fog, so post effects see display-space values, like lit.
- Hook points: `PbrAmbient` (IBL, Phase 4) and `ApplySceneFog` (distance fog, and the froxel volume when `VolumeParams.x > 0.5`).

**Normal maps**
- The frame comes from screen derivatives, with `sign(det)` so mirrored UVs and the D3D y flip both work. Without UVs it falls back to the geometric normal.
- All texture samples and derivatives are taken before any branch (FXC X3570/X4014).
- Shadow bias uses the geometric normal.

**Import**
- `ModelLoadParams::SetPbrMaterials(true)` turns on the glTF import (`Model.cpp` `LoadMaterialTexture`, `CreateImportedPbrMaterial`, `CopyPbrMaterial` on reload).
- assimp 6.0.4 stores the occlusion strength as `"$tex.file.strength"`, not `AI_MATKEY_GLTF_TEXTURE_STRENGTH`.
- CPU mip chains come from `Graphics/MipChain.h`; normal maps are renormalised.

## Environment and skybox

- `Environment` (`Graphics/Environment.cpp`, `EnvironmentAccess.h` for the asset manager, `EnvironmentLayout.h` for the face-size rule): the `.hdr` is decoded to RGBA16F halves at `Create`, a cube (RGBA16F, storage, full mips) and a 2D equirect texture are made, nothing is uploaded yet. `AssetManager` uses it through `AssetType::Environment` (load, async decode, `ReloadInPlace` via `EnvironmentAccess::Reload`, which `Reinitialize`s the cube so its `GetId()` stays).
- **Bake** (`Environment::Prepare`, needs a recording command list and not `IsFrameSkipped`): `UploadSubresource` of the halves into the equirect in the frame's list, then `Shaders/EnvironmentBake.glsl` compute: `DE_ENV_EQUIRECT` writes mip 0 (2 x 2 taps, repeat-U/clamp-V sampler), then `DE_ENV_DOWNSAMPLE` per mip reads mip N-1 as a `textureCube` at the shared texel corner and writes mip N (one pass each; push constant x = mip size; z = face). The temporary equirect and `ComputePass`es go to `Renderer::RunAfterFrame`. The conventions (`DE_EquirectUv`, `DE_RotateY`) live in `Shaders/Environment.glsl`, written so `EnvironmentTests.cpp` compiles it as C++ over GLM.
- **`Renderer3D::EndScene` order**: `ResolveSceneLights`, then `m_PendingEnvironment` is copied (before `ClearSceneLights`/the end-of-scene `ClearEnvironment`) and `Prepare()` runs if not ready (counts `EnvironmentBakes`), then fog and shadow preparation, shadow pass, opaque batches, skinned, then `DrawSkybox`, then translucents. A render target without depth (`EnableDepth` false) draws the sky first, before the opaque batches. A scene skipped for the frame draws none. Only a perspective camera (`CameraPosition.w`) draws it.
- **Draw** (`Renderer3D::DrawSkybox`, `Shaders/Skybox.glsl`): one `Renderer::Draw(material, 3)` fullscreen triangle at z = w = 1, `DepthCompare::LessEqual`, no depth write, no culling, opaque. The ray is `normalize(unproject(ndc, 1) - unproject(ndc, 0))` with the inverse view-projection computed in double; the engine has no reverse-Z. Output is `LinearToSrgb(radiance * intensity)`.
- **Bindings**: UBO `SkyboxData` at 0 (std140, 96 bytes: inverse view-projection, `Params` = cos/sin of the turn `-Rotation` and intensity, reserved), the cube at 1, `Renderer::GetClampSampler()` at 2.
- **Material cache**: `m_SkyboxMaterials`, keyed by the cube's `Texture::GetId()` (an in-place reload keeps it), each with `SetUniformWritesPerFrame(k_MaxScenesPerFrame)`; one not used for more than `k_MaxIdleBatchScenes` scenes is destroyed by `ReleaseIdleSkyboxes` (called from `BeginSceneInternal`, next to `ReleaseIdleTwins`), so a deleted `Environment` leaves nothing but a short-lived material. All are freed in the destructor.
- **Scene side**: `LightSystem::SubmitSkybox` (called at the end of `SubmitLights`) picks the `SkyboxComponent` like the fog and calls `SetEnvironment`; `Visible` becomes `DrawSkybox`.
- **Hooks**: `ApplySkyFog(color, dir)` in `Skybox.glsl` samples the volume's last slice (see Volumetric fog); `Visible = false` keeps the environment for IBL.

**Image-based lighting** (v1.3 Phase 4, `Shaders/Ibl.glsl`, `docs/environment.md`)
- `SceneEnvironment` and `SkyboxComponent` carry `Lighting` (default true) and `LightingIntensity` (default 1). `LightSystem::SubmitSkybox` copies both; `Visible = false` still lights.
- **Bake** (inside `Environment::Prepare`, after the cube mips): SH9 radiance coefficients into `m_Irradiance` (a `GraphicsBuffer`) and a GGX prefiltered 128 cube (6 mips, roughness m/5) into `m_Specular`. `m_BakeGeneration` changes on each bake. The shared 128² BRDF LUT (`Internal::GetBrdfLut`) bakes lazily on the first Environment bake inside a frame. No multiscatter. `IsReady()` covers all of it.
- **Renderer copy** (`PrepareEnvironmentLighting`): `Renderer3D` owns `m_IblSpecular` and `m_IblIrradiance` and copies the environment's in via `CommandList::CopyTexture` / `CopyBuffer` when `m_IblSourceId` or `m_IblSourceGeneration` changes (`EnvironmentLightingCopies`). Materials bind only these (`MaterialAccess::SetEnvironmentResources`, names `k_Environment*Name`), never the Environment's own textures, so cached binding sets stay valid.
- **Copy-restore rule**: a copy into a texture or buffer that stable binding sets sample must put it back in its usual state afterwards (`NvrhiCommandList::CopyTexture`/`CopyBuffer` do), or the sets go stale. `CopyTexture`'s source goes back to each subresource's prior state (its initial state if NVRHI reports `Unknown` or `Common`) and `ResolveTexture`'s to subresource (0,0)'s prior state, not to their initial state (`CopyBuffer`'s source still goes to its initial state): an attachment of a framebuffer drawn into again in the same list must still be a render target, since D3D12's `setGraphicsState` dedupes the framebuffer and won't re-transition it.
- `CameraData::EnvironmentParams` (last member, after `FogParams`): x = 1 when lit by the environment, y = `Intensity` x `LightingIntensity`, z/w = cos/sin of the lookup's turn (`DE_RotateY`). The static_assert in `Renderer3D.h` pins it; custom materials only see the frozen prefix. `VolumeParams` (@1856) and `VolumeGrid` (@1872) follow it (x = 1 when the froxel volume is sampled; Phase 5), making the block 1888 bytes.
- **Shader** (`PbrAmbient`): every fetch happens before the final select between the IBL result and the flat path (`EnvBRDFApprox`, unchanged), so derivatives stay uniform. Diffuse = irradiance x AO; specular = prefiltered x (F0 x A + B) x Lagarde specular occlusion (`DE_SpecularOcclusion(NoV, ao, a)`) x a horizon fade. Radiance enters undecoded and is encoded with the rest.
- **Include preprocessor**: it pastes each include once and ignores `#if`, so put includes at the top of the file; an include inside a conditional is pasted regardless. `Ibl.glsl` does not pull in `Brdf.glsl` (which has no guard): include `Brdf.glsl` first.
- IBL resources are internal only; there is no new exposure control (post exposure acts on the encoded sky and PBR alike). Stats: `EnvironmentLighting`, `EnvironmentLightingCopies`.

**Procedural sky** (v1.3 Phase 8, `Shaders/Atmosphere.glsl`, `ProceduralSky.glsl`, `docs/environment.md`)
- `Environment::CreateProcedural` makes the same class with `m_Procedural`; `Prepare` is split into a source stage (`.hdr`: equirect upload and `DE_ENV_EQUIRECT`; procedural: the sky stages) and the shared `RecordDerivedStages` (downsample, BRDF LUT, SH, prefilter).
- The `.hdr` keeps transient passes and `RunAfterFrame`; a procedural environment keeps about 20 persistent `ComputePass` members and only re-pushes constants. Stages: transmittance LUT 256x64, multiple-scattering LUT 32x32 (both only when the atmosphere parameters change), sky-view LUT 192x108, then the cube. One bake per environment per frame (`m_LastBakeFrame`).
- `EnvironmentAccess::NeedsBake` (`!m_Ready || m_SkyDirty`) and `SetSunDirection` (the `RebakeAngle` threshold) are what `Renderer3D::EndScene` uses after it applies `FollowSun`; `TintSun` rewrites the main light colour in `m_CameraData` before the upload, in the encoded domain.
- `Atmosphere.glsl` is written in the GLSL subset that also compiles as C++ over GLM; `Environment.cpp` includes it for `GetSunTransmittance` (the first engine `.cpp` to include a `.glsl`).
- `SkyboxData` is 176 B (sun disc, `Moon`/`MoonDisc`, `Stars`); the discs and stars are added in `Skybox.glsl` after the cube lookup, with the CPU's transmittance at the live light direction. `SceneEnvironment::Moon`/`Stars` come from `DayNightCycleComponent` in `LightSystem` (the sun is always submitted first so FollowSun keeps following it; the moon is a second directional light that casts only with `MoonCastShadows` while it lights the scene). Stars and `NightAmbient*` fade on the CPU with the sun's elevation; the per-cycle math is the pure `Internal::EvaluateDayNight` (`Scene/Systems/DayNightLighting.h`), unit-tested in `DayNightCycleTests.cpp`.
- Scene side: `SkyboxComponent::FollowSun`/`TintSun` go through `LightSystem::SubmitSkybox`; no save-format change.

## Volumetric fog

Froxel fog, v1.3 Phase 5 (`docs/volumetrics.md`; local volumes, raymarch and the debug view are the subsection below; code in `Graphics/Renderer3DVolumetrics.cpp`, `VolumetricShaders.{h,cpp}`).

**Passes** (`Renderer3D::EndScene`)
- `PrepareVolumetrics(perspective)` runs before the fog block: active = `Capabilities.Volumetrics` + `SetVolumetricFog` + perspective + not `IsFrameSkipped`. It zeroes `FogColor`/`FogParams` (no distance fog, no AO fog), writes `VolumeParams`/`VolumeGrid`, picks the history parity and uploads the 240 B `VolumetricData` (volatile UBO, one write per dispatching scene).
- `DispatchVolumetrics(shadowAtlas)` runs after the shadow pass and before the sky and opaque draws, in GPU timer `Volumetrics`: **inject** (`VolumetricInject.glsl`, 4x4x4 groups; writes `Scatter[w]` = (sigmaS L, sigmaT), blends with the reprojected `Scatter[1-w]` at 0.1) then **integrate** (`VolumetricIntegrate.glsl`, 8x8x1, loops the slices; writes `m_VolumetricIntegrated`: rgb in-scatter, a transmittance). If either dispatch fails, the camera data is already uploaded, so it clears `m_VolumetricIntegrated` to (0,0,0,1) with `CommandList::ClearTexture` instead of leaving undefined memory for the scene to sample (#342). The integrate step is two functions in `VolumetricMath.glsl` (`DE_SliceTransmittance`, `DE_SliceInScatterFactor`).
- Resources: `m_VolumetricIntegrated` is 1x1x1 until a scene is active, then `Reinitialize`d in place (same id, new generation, so cached sets re-point); `m_VolumetricScatter[2]` is the history pair. Only the first temporal scene of a frame touches the history; later scenes write the free half without swapping.
- `VolumetricData` (`Renderer3D.h`, static_assert) mirrors into both kernels: `ScatterTint` at 224 (rgb tint, a = `OutsideShadowLight`). SetVolumetricFog rejects negative Density, HeightFalloff, intensities and ScatterTint.
- The sun shadow tap is `DE_DirectionalShadowVolume(world, outside)` in `Shadows.glsl`: one `textureLod` compare, no normal bias, fades the last cascade over `(end - start) * CascadeBlend` to `outside`; a light with `ShadowCounts.x == 0` returns 1. Only the inject kernel calls it.
- `ShadowSoftness` (#365): `VolumetricData.CameraPosition.w` (global) and `FogVolumeRecord.HeightBand.z` (per volume). `DE_DirectionalShadowVolumePartsSoft(world, radius, rotation)` (`VolumetricMedia.glsl`) averages 8 Vogel-disc taps of `DE_DirectionalShadowVolumeParts` across the shadowed light; radius 0 is the single tap, so the default path is unchanged. Inject: the fast path branches on the global radius, the media path takes the max radius of the media with sigma > 0 at the sample; rotation = IGN of the froxel + `Slices.w`. Raymarch: the volume's radius, rotation from the per-texel jitter and the step.

**Bindings**
- Lit: texture 12, sampler 13 (`GetClampSampler`). PBR: 22 with `u_EnvironmentSampler`. Particles: 7 with `u_SpriteSampler`. Sky: 3 with `u_Sampler`. Custom: `Volumetrics.glsl` with `DE_VOLUMETRIC_FOG_BINDING`, `DE_VOLUMETRIC_FOG_SAMPLER_BINDING` or `DE_VOLUMETRIC_FOG_SAMPLER`.
- Bound by name `u_VolumetricFog` (`Material::SetVolumetricResources`, both ids in `MakeCacheKey`); the sampler only if the shader declares it.
- `CameraData` ends with `VolumeParams` (1856) and `VolumeGrid` (1872), 1888 B, in `Renderer3DCamera.glsl` (append-only). Custom shaders mirror the 96 B prefix.

**Gotchas**
- Includes are pasted once and ignore `#if`: `Volumetrics.glsl` and the camera block sit at the top of every shader that uses them, and a new include needs an `.inl` and an `s_EmbeddedShaders` row.
- No `imageLoad` on `rgba16f` (not a readable format on every backend): the history is a sampled texture, the kernel only `imageStore`s. The integrate kernel uses `texelFetch` (`GL_EXT_samplerless_texture_functions`).
- `textureLod` only inside the uniform `VolumeParams.x` branch; X3570/X4014 do not apply.
- A custom shader's world-space vertex stage: `Renderer3D_MeshVertex.glsl` needs `a_ObjectIndex`, so test shaders (Froxel Fog Test check 12) write their own.
- History: `m_VolumetricHistoryFrame == frame - 1` and unchanged grid/Near/Far; `ResetVolumetricHistory()` (and `CameraComponent::ResetVolumetricHistory`, consumed in `SceneRenderer`) sets it to none.
- The on-screen view's grid is 64x36x32 until the checks finish, then the default (it exercises `SetVolumetricGrid`).

### Local volumes, raymarch and debug view (v1.3 Phase 6)

Code in `Graphics/Renderer3DVolumetrics.cpp`, `VolumetricMedia.glsl`, `VolumeRaymarch.glsl`, `VolumeRaymarchComposite.glsl`, `VolumetricSlice.glsl`; `docs/volumetrics.md` has the user view.

**Pass order** (`Renderer3D::EndScene`)
- `PrepareVolumetrics` -> `CullFogVolumes` (frustum, gap ranking, `MaxFogVolumes` <= 16 and <= 4 Raymarch, fallbacks to froxel without the post scene target) -> records into `m_FogVolumeData` (froxel first, then Raymarch) and `Global.z` = debug view -> `PrepareFroxelFog` (global fog or a froxel volume, H15) + `PrepareRaymarch`.
- `DispatchVolumetrics` uploads `FogVolumeData` once per scene, runs inject + integrate, then `DispatchVolumetricSlice` (one-shot `RequestVolumetricSlice`; not counted in `VolumetricDispatches`). `ResetLightScatter()` runs after it, not before, because the inject reads `DirectionalScatter`/`LocalScatter`.
- `DrawVolumeRaymarch` after the sky, before the translucent pass, in GPU timer `VolumeRaymarch`: AO first, `PostProcessAccess::RefreshSceneDepth` (re-copies the depth even if an earlier scene of the `Begin` did, unless AO's copy was just made; the timer starts after AO). The low-res scatter/depth pair is cached per scene target's depth-copy id (`AcquireRaymarchTarget`, idle pairs freed after 120 frames); binding sets rebind only when that id changes, compute march, fullscreen composite (`BlendMode::Alpha`, `(L/(1-T), 1-T)`).

**Bindings**
- Inject: b0 camera, b1 `VolumetricData`, b2 shadow data, t3/s4 atlas, b8 `FogVolumeData`, t9/s10 noise (`VolumetricMedia.glsl`, 32^3 R8 from `Internal::GenerateVolumeNoise`, Wrap sampler), t5/s6 history, u7 scatter, t13 `m_IblIrradiance` (SH, read-only).
- Ambient: `DE_VolumeAmbient()` (`VolumetricMedia.glsl`, inject and raymarch) is `EnvironmentParams.x > 0.5 ? LinearToSrgb(Sh[0] * 0.282095 * EnvironmentParams.y) : AmbientColor` (#344); the select keeps the flat path bit-identical and ignores a stale SH buffer. Both kernels bind `m_IblIrradiance` at 13 always, so `EnsureVolumetricResources`/`EnsureRaymarchResources` fail without it.
- `FogVolumeData` (b8, 3744 B, std140, volatile: `SetMaxWritesPerFrame(k_MaxScenesPerFrame)` and written every frame it is bound): `Global` (x local-light intensity, y `MaxInScatter`, z debug view, w any noise), `DirectionalScatter`, `LocalScatter[8]`, 16 x 224 B records.
- Raymarch (compute): b0 camera, b1 `RaymarchData`, b2 shadow data, t3/s4 atlas, t5 depth copy (`texelFetch`), u6 `r32f` view distance, u7 `rgba16f` L/T, b8/t9/s10 media, t11/s12 froxel volume (`DE_VOLUMETRIC_FOG_BINDING 11`), t13 SH. Samplers <= 15, UAVs < 8.
- Composite (fullscreen material): b0 data, t1/s2 scatter, t3/s4 ray depth, t5/s6 scene depth.
- Slice (compute): b1 `SliceData`, t5 source volume (`texelFetch`), u7 `rgba16f` 2D out.

**Debug view**: `MediaGlobal.z > 0.5` makes `DE_FroxelMediaSample` and `DE_RaymarchSource` return `DE_ShadowSampleColor(world) * mean(coefficient)` instead of the lit sum; the inject takes the media path when it is set, so with `None` the Phase 5 fast path and its 88 checks are bit-identical.

**Gotchas**
- GLSL record members are `VolumeAlbedo`, `VolumeTint`, `VolumeLight` and `MediaGlobal` (the C++ names clash with locals in the shaders). `Intensities.w` gates the local-light loop (0 unless a medium and a light both scatter locally).
- Raymarch textures are declared `.SetDimension(Texture2D)`; without it NVRHI makes them 3D.
- Textures `Reinitialize` in place on a resize or a knob change, so ids stay stable; descriptor sets re-bind only when `GetId()` changes.
- `Renderer3D::k_MaxPendingFogVolumes` = 256 caps the submissions held per scene.
- Known limits: reprojection under strong anisotropy is less exact (0.012 vs 0.0078 at g other than 0); the march ignores local lights and does no near-fade clipping of the ray start; a failed raymarch shader drops the volumes with one logged error; translucents and particles do not see raymarch volumes; froxel haze in front of a raymarch box also takes the box's T.

## Pipeline state and winding

- **Blending** (`NvrhiPipeline`, every pipeline): straight-alpha "over", colour `SrcAlpha`/`OneMinusSrcAlpha` and alpha `One`/`OneMinusSrcAlpha`, so a target stays as opaque as what lies under a translucent draw.
- Before v0.8.2 the alpha factor was `Zero`: text quads (alpha 0 outside the glyph, no discard) made the test app's viewport framebuffer see-through, and ImGui showed its panel as a box around each letter.
- Swap chains ignore alpha, so games drawing to the window never showed it.
- **Winding** (v0.8.1, GitHub #68/#69): `CreateBox` and `CreateSphere` are counter-clockwise seen from outside (so are well-formed model files; the loader keeps a file's winding), and `MaterialParams` defaults to `CullMode::Back` + `FrontCounterClockwise = true` (`PipelineParams` too since v1.0 P9, A208; Renderer2D's batch pipelines set `false`, since their quads wind clockwise and the text pass culls back faces).
- NVRHI flips the Vulkan viewport to D3D's, so the flag means the same on all three backends.
- Before v0.8.1 `Material` dropped the flag (clockwise fronts) and `CreateSphere` was wound inward, so `CullMode::Back` drew boxes and models inside out.
- `CreateLitMaterial` (and so the default material) still forces `CullMode::None`; skinned and instanced twins keep their source's cull mode, so a one-sided lit-shader material culls the same on every path (#224).
- Renderer3D keeps a mirrored (negative-determinant) transform's index order, so a culling material draws such an entity inside out.
- The Mesh 3D Test (`--test=mesh`, `--mesh=box|sphere`, `--mesh-angle=<deg>`) checks both primitives' winding at start.
- Prefer `RGBA8_UNORM` for standard color textures.

## Skinning

- **Skinned models** (v0.8 P4): `Model::LoadFromFile` reads once (`ReadFile(path, 0)`) and applies the static flags (`PreTransformVertices` included, byte-identical to before) unless a mesh has bones or the file is a clip library (clips, no meshes).
- `ModelLoadParams::ClipsOnly` (#100; `LoadFromFile` and the AssetManager's `Load`/`LoadAsync` overloads, kept across reloads) skips a skinned file's meshes; on a boneless file it fails, unless `ModelLoadParams::AnimateNodes` (#267) is set: then a bone-less file with clips takes the skinned path, its skeleton is the animated nodes' subtree and each mesh follows its node as a rigid joint (off by default, so existing models load as before).
- Textures embedded in a GLB (`*N`) or FBX load through `FileSystem::ReadImageFromMemory`, keyed `modelPath#name` and dated by the model file (#99).
- Skinned files get a `Skeleton` (the subtree under the common ancestor of every bone and animated node; joints a skin vertex can reach come first and `GetSkinJointCount()` is the palette size; `Joint::RestPose`, `InverseBind`, `GetRootTransform()`), skinned `Mesh`es (`HasSkin`, `GetSkinVertices`, 56 B `SkinnedMeshVertex`; `GetVertices()` stays the rest pose in model space for Jolt and `SubmitMesh`) and `AnimationClip`s (T/R/S tracks in seconds, `GetSourceSkeleton`).
- Assimp gives every imported channel all three tracks.
- Details: the v0.8 plan's "As built in P4".
- **GPU skinning** (v0.8 P5): `Renderer3D::SubmitSkinnedMesh(mesh, transform, palette, color, material)` draws one skinned mesh per call after the opaque static batches (a translucent material's in the sorted translucent pass instead), from a `Mesh`-owned immutable VB/IB (made on the first draw, freed in `~Mesh`, so a `Mesh` is non-copyable).
- The palette (`Skeleton::GetRestPalette`, or `ComputeGlobalTransforms` + `ComputeSkinningPalette`) is copied at submit.
- An *instance* is a run of calls with the same palette, transform and colour (a model's submeshes).
- Since v1.0 P6 `UploadSkinPalette` (after `ResolveSkinnedBudget`) packs every live, in-budget instance into the scene's **skin arena** `m_SkinPaletteBuffer` (storage, `vec4`s: Model's 4 columns, the normal matrix's 3, Color, then 4 per joint; `SkinnedInstance::PaletteBase`; grown ×2 from 16384, retired with the arena, `Statistics::SkinPaletteBytes`), uploaded once; each draw pushes only a 16 B `DE_SkinDraw` push constant (x = PaletteBase, set by `BindSkinInstance` through `Material::SetDrawConstants`, applied by the command list's `SetPushConstants`), which records no buffer write, so the instances of a pass share one Vulkan render pass; a culled instance is neither drawn nor uploaded.
- `Skinning.glsl` with `DE_SKIN_PALETTE` (the engine's lit and shadow shaders) reads them (`DE_SkinPalette` at 11, `DE_SkinDraw` a push-constant block; `SkinModel/SkinNormalMatrix/SkinColor/SkinJoint`), `Material::SetSkinPaletteBuffer`, found by name.
- Each instance counts once against `Renderer3DCapabilities::MaxSkinnedInstances` (1024, at most `k_MaxSkinnedInstancesLimit` 4096), the per-frame budget; an instance past it is dropped whole (warn once, `Statistics::DroppedSkinnedDraws`).
- The arena path is 0 px against the old `SkinData` one (the Animation Test's palette ghost reads both back).
- At most `k_MaxSkinJoints` (128) joints a draw; past that, without a skin, or with too few joints passed, it falls back to `SubmitMesh` (rest pose, with the default material if the given one is skinned-only).
- `SubmitMesh` itself checks each material once a scene and draws a skinned-only one's static meshes with the default material (warn once), so a `SkinnedMeshRendererComponent`'s custom skinned material never builds a static pipeline.
- The skinned lit shader (`Renderer3D_Lit.glsl` built with `ShaderParams::AddDefine("DE_SKINNED")`, vertex stage only, `DE_SkinDraw` a push constant and `DE_SkinPalette` at 11) and the skin buffers are made on the first skinned draw, so apps that never skin don't compile it.
- Skinned normals use the cofactor of the blended joint matrix, and the loader poses rest normals the same way.
- A lit material draws through a "skinned twin" keyed by `Material::GetId()` (never reused; `Material` is non-copyable) and resynced every draw; `Material::SetSampler` compares `Sampler::GetId()` as well as the pointer, so a sampler made at a freed one's address reaches the twin (#229).
- A custom skinned shader declares either Skinning.glsl's `DE_SKIN_PALETTE` blocks (`DE_SKIN_PALETTE_BINDING` moves the palette; `DE_SkinDraw` is a push constant) or the older `SkinData` block (`Renderer3D::SkinData`: Model, NormalMatrix, Color, 128 joints; bound by `Material::SetSkinUniformBuffer` to the lazily made `m_SkinBuffer`, uploaded per draw only as far as the mesh's last joint, whole on D3D11; at most `k_MaxSkinDataInstances` 256 instances a frame, admitted whole in `ResolveSkinnedBudget` (`m_SkinnedInstanceSkinData`, only for materials `HasUsableSkinBlock` keeps, #207) so every pass agrees, the rest dropped with a warning), found by name (static batches bind none, `IsSkinningShader`/`UsesSkinPalette`), a `SkinData` block at a binding from 2 to 13 (D3D11's constant-buffer slots) and `DE_SkinPalette`/`SkinData` at bindings its textures and samplers leave free, else it draws with the default lit material and a warning.
- Shader defines enter the bytecode-cache hash and file stem only when present, so define-less caches stayed valid (`k_ShaderCacheFormatVersion` unchanged).
- `SkinnedMeshRendererComponent { Model*, Color, Material*, Visible }` draws a model through it, posed by its animator (rest palette without one).
- Animation Test: `--test=anim`, `--anim=bind|bindstatic|pose|clip|blend|layers|events|crowd`, `--anim-clip=Survey|Walk|Run`, `--anim-time=S` (clip, layers: freeze), `--anim-speed=X` and `--anim-phase=F` (blend: the Speed parameter, a frozen phase), `--anim-count=N`, `--anim-static`, `--anim-skeleton` (bones as boxes in a see-through Fox), `--anim-reload` (clip: edits a managed copy on disk); the test app also takes `--no-vsync`.

## Animator

- **Animator** (v0.8 P6, layers and blends P7): `Graphics/Animator.h`, usable without a scene.
- `AnimationState::Clip(clip)` or `Blend1D(parameter, {{value, clip}...})` (two neighbouring clips by `SetFloat` value, synced on normalised phase: a blend's `Time` is the shared 0–1 phase advanced at the lerped cycle length).
- Layers: `m_Layers[0]` full body from the rest pose; `SetLayer(i, AnimationLayer().SetMask(root).Exclude(j).SetWeight(w))` overrides masked joints in index order, every sample starting from the pose underneath so unanimated joints keep it; a null clip on a layer above 0 is "transparent" (the pose below), which is how a layer fades in from nothing and how `Stop` fades out.
- `PlayOneShot(clip, in, out, layer)` keeps a copy of the interrupted state advancing (time only) and pushes it back `out` seconds before the clip ends (`IsOneShotPlaying` until then; `Stop` always cancels it; marks in the last `out` seconds don't fire); a public `Play` of that same state is a no-op, of anything else cancels the return.
- Layer 0 samples straight into `m_LocalPoses`; while upper layers apply, its own result is copied to `m_Layers[0].Pose` so an overflow freeze of layer 0 never bakes the upper layers in.
- A blend side with zero length (no clip, one key) takes the other side's cycle.
- `Play(state, fadeSeconds, layer)` pushes onto that layer's stack of at most 4 states, each fading in over the ones below (lerp/shortest-path nlerp of local T/R/S); past 4 the current pose is frozen into one entry (`FreezeSource`; a layer above 0 that the last `Evaluate` skipped, at weight 0, is `PoseStale` and is evaluated then, over the layers below re-applied from their cached `Pose` at their `AppliedWeight`, v0.8.3, #82).
- Playing the state that already plays (even a finished one-shot) is a no-op, so scripts may call it every frame; with fade 0 it completes that state's fade-in.
- Key cursors per channel step forward and binary-search on a jump.
- At most `k_MaxLayers` (32) layers: a larger index is ignored with a warning, once per animator.
- A non-looping state catches up from `CatchUpFrom` (its start, or its latest seek) when it first leads, and its pending one-shot copy shares its `Led`.
- `AnimationClip` trims tracks whose times and values differ in count.
- A clip whose `GetSourceSkeleton()` isn't the animator's skeleton is retargeted by name: rotations from the clip, translation only on root-most moving joints (a translation track holding only its rest offset, as exporters key a still `root`, moves nothing and never shadows the hips; `targetRest + (key − sourceRest) × ratio`, ratio = the two rest offsets of that joint from its parent, so units and root scale cancel), every other joint at the target's rest translation and scale.
- ECS: `AnimatorComponent { DefaultClip, PlayOnStart, Speed, Enabled }` (in `DE_INSTANTIATE_COMPONENT` and the duplicate list) + engine-internal `AnimatorRuntime { unique_ptr<Animator>, SkeletonId }` (`RuntimeComponents.h`), made by `AnimationSystem` on the first `Scene::GetAnimator` or update, or before a body is built (`EnsureAnimators` in `OnPhysicsStart`, `EnsureAncestorAnimators` in `CreateRigidBody`, so a body on a socket starts at `DefaultClip`'s first frame), rebound (back to `DefaultClip`, evaluated at once) when the model's `Skeleton::GetId()` changes (ids, never addresses: a reloaded model can land at the old one's), surviving `OnStop`/`OnStart`, freed by an `on_destroy<AnimatorComponent>` hook (its pool is created in `Connect` so the hook never creates a pool mid-destroy).
- `Scene::OnUpdate`: scripts → destroy flush → `AnimationSystem::Update` (dt × Speed while Enabled; then each entity's events, copied, to `ScriptableEntity::OnAnimationEvent` via `ScriptSystem::DeliverAnimationEvent`, started scripts only, with `Updating` set so destroys defer) → destroy flush → physics → audio.
- `Animator::GetStates(layer)` reports a layer's states (clip or blend, fade weight, time) for tooling; the F7 tab lists every live scene's animators (`Scene` joins `Internal::SceneDebug`'s live-scene list, which the F9 Scene tab reads too, at its first `OnUpdate`, under a mutex its destructor takes too, v1.0 P1) and its last 20 events, which `AnimationSystem::Update` records into a per-scene ring (`EventScratch::Recent`).
- **Culled animators** (v1.0 P6): `AnimatorComponent::CullingMode` (`AlwaysAnimate` default, `PauseWhenCulled`, `ReduceWhenCulled` = every 4th update, offset by entity) calls `Animator::Update(dt, false)` (time, fades, events and root motion move on, no `Evaluate`) while no renderer that drew the scene drew the entity's palette in this frame or the last: `Renderer3D` records each live skinned instance's `Source` palette pointer after `CullSkinnedSubmissions` (before the budget) into a shared `Internal::SkinnedVisibility` (`GetSkinnedVisibility`, two frame slots of reused vectors, sorted on the first lookup, #209), `RenderEntities3D` adds the renderer to `SceneData::SkinnedViews` (weak), and with none alive, or when the scene's last `RenderEntities3D` (`SceneData::SkinnedViewFrame`) is older than the frame before, every animator counts as seen; a skipped frame (`Renderer::IsFrameSkipped()`) doesn't stamp it (`SkinnedViewStamp`, #206).
- A skinned mesh `SubmitSkinnedMesh` hands to `SubmitMesh` (no skin, too many joints) counts its palette as seen (`m_UnskinnedPalettes`).
- `AnimatorRuntime::Culled/CulledUpdates`; F7 marks it.
- **Ragdoll pose** (#298): `Animator::BlendGlobalTransforms(globals, weights)` overrides `m_Globals` in `GetGlobalTransforms`' space (relative to the root transform): per joint, weight ≥ 1 takes the given matrix, ≤ 0 composes the posed local onto the (possibly overridden) parent, between mixes T/S linearly and R by slerp; then `ComputeSkinningPalette`.
- Applied over `m_LocalPoses`, so a repeat replaces; the next `Update`/`Evaluate` discards it.
- `RagdollSystem::Pose` builds the globals as `inverse(entityWorld · RootTransform) · rigid body frame · animated joint scale`.
- Blend 0 returns before touching the animator, so its palette stays bit-identical.
- **Marionette** (v0.8 P13, `examples/Marionette`): one `ArenaDirector` script owns the order (brains → fighters → combat → camera → HUD, reading last frame's poses); `Fighter` is one class for the player and the AI, each brain writing a `FighterIntent`.
- Every combat window is a clip event from the `.events` files beside the five KayKit `Rig_Medium` libraries (`windup`, `hitbox`, `combo`, `dash`, `iframes`, `parry`, `step_l/r`; `Moveset` is the data, `ValidateMoveset` warns about a window that ends after its one-shot's `duration − fadeOut`, where it never fires).
- Hits are game-side swept spheres on joint sockets, counted only while the attacker is in `Attack` (controllers aren't bodies, so no cast finds a fighter).
- Block is layer 1 masked from `spine` (`Melee_Block` non-looping so its t≈0 `parry` fires), death a non-looping `Play`, locomotion a `Blend1D` on `Move`.
- Each PNG goes into a lit material on slot 0 (the loader skipped GLB-embedded textures until #99).
- `GameAssets::PollEventChanges` watches `AnimationClip::GetEventRevision()` to re-validate on a live edit.
- Flags: `--check` (asset, movement, combat and AI checks, read from the log; a failure doesn't change the exit code), `--drive=duel|ramp|circle|strafe|wall`, `--autoplay`, `--tournament=N` (with `--seed` and `--player-tier=1..3`: the stronger tier must win 8 of 10, a mirror is logged only), `--fixed-dt=<s>`, `--steps-per-frame=K` (with `--fixed-dt` and `--autoplay`), `--freeze` with `--pose=<clip>@<s>` / `--move` / `--phase`, `--debug-hitbox`, `--break-hitbox`, `--bout=1..3`, `--lineup`, `--overview`, `--end`, `--hot-reload`, `--live-edit-demo`, `--perf` (with `--autoplay`: mean frame, `Scene::OnUpdate` and render ms over 600 frames), `--graphics=`, `--vsync=`.
- `--freeze` implies a fixed delta (frozen captures on a real delta differ run to run as the controllers settle).
- Scripted and `--hot-reload` runs set `UpdateInBackground`, since an unfocused app pauses (a long check hangs; an edit made in another window wouldn't land).

## Animation events

- **Animation events** (v0.8 P8): `AnimationClip::AddEvent(t, name)` / `AddEventRange(a, b, name)`, kept as time-sorted `EventMark`s (end before instant before begin at one time).
- `Model::LoadFromFile` reads `<model stem>.events` beside a model with clips (`Model::LoadEvents`: `<clip> <seconds> <event> [payload]` or `<clip> <a>..<b> <event> [payload]`, `#` comments, quoted names; the payload (#103) is interned `key=value`/flag text, read through `AnimationEvent::Payload` (`AnimationEventPayload::GetFloat/GetInt/GetString/Has`), and a `RangeEnd` carries its begin's; bad lines warn with their number).
- Per layer each `Update`, only the dominant contribution fires (`Animator::Dominant`: the largest fold share `w × Π(1 − w above)`, ties to the newer state; a one-shot's pushed-back `Resume` is flagged `Returning` and takes over at once, after the one-shot's own marks for that frame are collected; a blend's heavier side; a layer above 0 only at weight ≥ 0.5): marks crossed in `(PreviousTime, Time]` (inclusive on a state's first `Update` or after a seek, `Fresh`; a non-looping state catches up from its start the first time it leads, `Led`), with loop wrap (`Wrapped`, set in `Advance` from the unwrapped target, so a step longer than the clip still laps) and reversed playback (begin/end swap).
- A zero step never touches `Time`.
- Seeks (`MarkSeek`) close the leading state's ranges at the next `Update`.
- `OpenRange` keeps the begin's interned name and end time, so every early close sends its `RangeEnd`; when the dominant clip's `GetEventRevision()` moves (a reload, `ClearEvents`), a range whose event is gone or renamed ends at once, and a range matches its marks by index and name.
- The (state `Serial`, clip) pair identifies the contribution; when it changes, open ranges get a `RangeEnd` (`CloseRanges`), and an end with no begin fires nothing.
- `AnimationEvent::Name` views an interned copy (`EventMark::Name`, never freed), so a held name outlives `ClearEvents` and a model reload.
- `GetEventsThisFrame`, `ForEachEventThisFrame`, `IsEventActive`.
- `AnimationSystem::EnsureAnimator` poses a new or rebound animator with the public `Evaluate()` (no time, no events), so its first real update still fires the clip's start.
- Delivery copies every event (`EventScratch::Deliveries`) before any handler runs; events for a script that hasn't started (spawned this frame) wait in `EventScratch::Waiting`, as do the `RangeEnd`s the `on_destroy<AnimatorComponent>` hook queues for an animator removed mid-range (`Animator::GetOpenRangeEnds`).
- `SetSkeleton` (a rebind) keeps the open ranges with a null `Clip` (the old model may be freed) and sets `CloseRangesOnUpdate`, so they end at the next `Update`, which runs `CollectEvents` for them even with no skeleton bound (v0.8.3, #80).
- The Fox's `test/assets/models/Fox/Fox.events` holds its real footfalls (each foot's lowest point) and a Survey range.

## Root motion

- **Root motion** (#104): `Animator::SetRootMotion(RootMotionMode::Off|XZ|Full)` (`Graphics/Enums/RootMotion.h`; Off, the default, is bit-identical to before).
- Each `ClipBinding` gets a `RootChannel` (`BindRootMotion`): the root-most bound joint whose translation track moves (the retargeting test, against the source rest when retargeted), or `SetRootMotionJoint(name)`'s (clears the bindings), with that joint's parent frame taken at REST (`RootTransform × restGlobal[parent]`) and its model-space pose at t = 0.
- `SampleClip` ends with `HoldRoot`, which takes the root's travel and turn since the start out of the pose on every layer (XZ: horizontal position and the yaw of `rotation × start⁻¹`, height and tilt stay; Full: the whole frame).
- `Update` resets `GetRootMotionDelta()` and, before `Evaluate`, `CollectRootMotion` folds layer 0's states like the pose (each over the ones before at its fade weight; a blend mixes its two sides at `T`; frozen/transparent states move nothing): per state `ClipMotion(PreviousTime → UnwrappedTime)` (`Advance` keeps the unwrapped target), out to the loop's edge, whole laps (≤ 64), then in from the other edge; `SegmentMotion` = `Frame(start)·Frame(a)⁻¹·Frame(b)·Frame(start)⁻¹`, so a turn pivots about the held root.
- Only played time counts: a seek or a new state moves nothing; `SetSkeleton` clears it.
- `AnimatorComponent::RootMotion` (pushed to the animator by `EnsureAnimator` every pass) + `ApplyRootMotion` (default true): `AnimationSystem::Update` (now taking the `PhysicsSync`) applies it after the animator's `Update`, as `local × delta`: a controller gets `SetLinearVelocity(worldRot × (worldScale × T) / dt)` (XZ keeps its y velocity) and `SetRotation`; a kinematic root body `MoveKinematic`; a dynamic or static body warns once and stays; anything else (a kinematic child too) its `Transform3DComponent`.
- A controller it stops driving (`AnimatorRuntime::DroveController`) gets its horizontal velocity zeroed once; a disabled animator's delta is cleared (`ClearRootMotionDelta`) like its events.
- Warned once: an unknown `SetRootMotionJoint` name, and a clip keying a joint above its root joint (measured at rest, so those keys stay in the pose).
- Animation Test: `RunRootMotionChecks` (clips built from Walk with travelling, bobbing or turning hips) and `--anim=root` (a Fox walking a circle).
- docs/animation.md "Root motion".

## Model reload

- **Model hot-reload** (v0.8 P9): `Model::Reload()` reads `GetFilePath()` (absolute, set by `LoadFromFile`) into a temporary model (`Model::Load(path, refresh)`) and `Adopt`s it, so every object a game holds survives: `Mesh` per submesh index (`Mesh::Reinitialize`: new `GetId()`, GPU skin copy freed; extra submeshes appended, missing ones `Clear()`ed), `Material` per index (slot 0 retargeted), textures per resolved path (the loader's `TextureCache::Reusable` re-reads them in place with `Texture::Reinitialize`; unused ones stay alive, since games copy `DiffuseTexture` into their own materials), clips per name, n-th to n-th (`AnimationClip::Reinitialize`: new id, keys, events; a vanished clip is `Clear()`ed to zero length; new ones appended), and the `Skeleton` while every joint keeps its name and parent (`Skeleton::Reinitialize`, same id, `GetRevision()` bumped; otherwise the old one moves to `m_RetiredSkeletons` and a new one with a new id is adopted, so a Scene rebinds its animators to `DefaultClip`).
- `GetGeneration()` counts successful reloads; a file that fails to load changes nothing.
- The Animator takes a reload up by itself: `SyncSkeleton` (rest poses, bindings cleared on a revision change) at the top of `Update`/`Evaluate`, `SampleClip` binds by id on demand, `Sample` resizes key cursors when a clip's channel count changed, and `Advance` wraps a state whose clip shrank under it before stepping (no burst of marks).
- `AnimatorRuntime::ModelGeneration` makes `EnsureAnimator` re-`Evaluate` a paused animator.
- The AssetManager's Model policy has `ReloadInPlace` and is watched, with `<stem>.events` and `<stem>.ragdoll` as `Companions` (`CompanionFile` rows, each watched by an `Internal::CompanionWatch`; a missing file reads as the epoch) whose change alone runs that row's `Reload`: `Model::ReloadEvents()` (events only, meshes untouched) or `Model::ReloadRagdollRecipes()`.
- A reload re-reads a texture only when its file's write time moved; reused textures sit in the temporary model as `Borrowed` (never freed by it). Code-added events are dropped by a reload; bodies already built keep their old shape.
- Animation Test: `RunReloadChecks` edits a copy in `%TEMP%/DingoAnimationTest`, and `--anim=clip --anim-reload` edits a managed copy on disk while it plays.

## Render targets and readback

- **Render targets** (v0.9 P2): `TextureFormat` adds `RGBA16F`, `R11G11B10F`, `R8`, `R16F`, `R32F`, `D32` (`GetBytesPerPixel` sizes uploads; RGBA32F used to upload with pitch 0).
- `FramebufferParams::SetDepthSampleable` wraps the depth in a D32 `Texture` (`GetDepthAttachment`), typeless with an SRV (`TextureParams::IsShaderResource`); every depth is an `NvrhiTexture` now, built exactly as before when not sampleable.
- No colour attachments + depth = a depth-only target, and `Clear` skips the colour.
- `Clear` writes the colour's alpha as given (#183: it used to force 1).
- `Framebuffer::Resize` reinitializes the same `Texture`s in place (new generation, so cached passes rebind) and attachments are created once (`Texture::Create` initializes; `CreateAttachments` used to initialize again).
- A material's pipeline cache keys a framebuffer by its never-reused `Framebuffer::GetId()` (#113: by address, a freed scene target's address could hand a new target of other formats the old pipelines), and the shadow atlas and shadow sampler by `Texture::GetId()`/`Sampler::GetId()` (#223; a texture keeps its id across `Reinitialize`, so an atlas resize still rebinds through the generation, not a new cache entry).
- `Renderer::SetViewport/ResetViewport/GetViewport` (+ `CommandList::SetViewport`, scissor too; `SetRenderTarget` drops it; clears ignore it).
- Engine passes that switch target (the shadow atlas, every `DrawFullscreen`) go through `Internal::RenderTargetScope`, which puts back the target *and* the viewport; the post chain inside a viewport renders at its size and tone-maps into it, and `SceneRenderer::Render(scene)` takes its aspect.
- `PipelineParams`/`MaterialParams`: `BlendMode` (Alpha default, Additive, Opaque), `DepthCompare`, `DepthBias` + `SlopeScaledDepthBias` (Vulkan enables bias only while the constant is not 0), and a shader without a fragment stage builds a depth-only pipeline.
- No `DepthClip` option: NVRHI's D3D default is depth clip *off* and its Vulkan path can't clamp.
- `SamplerParams`: `AddressU/V/W` (`SetAddressMode` sets all), `BorderColor` (Vulkan: nearest of transparent black, opaque black, opaque white), `Compare` (NVRHI hard-wires `Less` on all three backends), `MaxAnisotropy`; `Sampler::Create` and `RenderPass::Create` initialize.
- `Renderer::Draw(Material*, n)` / `Draw(RenderPass*, n)` draw without vertex buffers (no input layout: D3D11 has none with zero elements); `DrawIndexed` takes an `instanceCount` and (Headstone #91) a `firstIndex` (`NvrhiCommandList` → `startIndexLocation`; `indexCount = 0` is then the rest of the buffer, `Renderer::GetIndexCount(buffer, firstIndex)`, which the Mesh 3D Test checks as a number since D3D reads past the end as index 0, #156).
- `Texture::ReadPixels` reads every colour format (`TexturePixels::Format`, `GetPixel` decodes halves and R11G11B10F); `SaveToFile` stays RGBA8.
- Tests share `Tests/TestChecks.h`; the Render Target Test (`--test=target`) checks the groundwork by readback.
- **Readback** (v0.8.3, #90): `Texture::ReadPixels(done)` records a copy into a staging texture.
- Inside a frame it joins the frame list (never a list of its own mid-frame: D3D11's `ClearState`), puts back the texture's previous resource state (D3D12 caches the state a framebuffer or binding set left it in) and `done` runs through the private `Renderer::RunAfterFrame` at the next `BeginFrame`/`SkipFrame` (before `Begin`, render thread parked) or at `Shutdown`.
- Outside a frame it executes its own list and resolves at once, but only while `Renderer::IsRenderThreadParked()` (from `BeginFrame`/`SkipFrame` to `EndFrame`, and before the first frame); between frames (event handlers, post-execution callbacks, `OnDestroy`) the render thread may be submitting, so the whole copy waits in `RunAfterFrame`.
- `Texture::Upload` follows the same timing (#337): the frame's list inside a frame, its own list while parked, else a copy of the pixels uploaded in `RunAfterFrame`, as `GraphicsBuffer::UploadStorage` does. `IsRenderThreadParked()` is true before `Initialize`, after `Shutdown` (parked) and after `Destroy` (no renderer).
- NVRHI's `mapStagingTexture` waits for the copy on every backend.
- Row 0 is the texture's first row: the top of a render target, the bottom of a file image (`ReadImage` flips on load).
- `SaveToFile` flips non-render-targets back, and `FileSystem::WriteImage` (stb_image_write v1.16, `vendor/stb/include`, encoded to memory and written through `std::ofstream` for Unicode paths) takes its own `flipVertically`.
- A render target drawn on a Renderer2D quad needs a negative height to stand upright.
- **Texture foundations** (v1.3 P1, docs/textures.md): `TextureDimension::TextureCube` (faces +X -X +Y -Y +Z -Z = layers 0..5), `TextureParams::Depth/MipLevels/ArrayLayers` (+ setters; `MipLevels` 0 = full chain, `GetMipLevelCount(w, h, d)` in `Texture.h`; `ArrayLayers` > 1 on `Texture2D` = `Texture2DArray`).
- `Graphics/TextureLayout.h` (`GetMipExtent`, `GetSubresourceBytes`, `GetTextureArrayLayers`, `NormalizeTextureParams`): `Texture::Create` and `NvrhiTexture::Reinitialize` validate first (cube square + 6 layers; Depth > 1 only 3D; layers > 1 only 2D/cube; render target and D32 single-layer 2D, D32 one mip); a bad set logs and `Create` returns nullptr.
- `Texture::Upload`/`InitialData` = mip 0 of every layer in order; `UploadSubresource(data, mip, layer)` (3D: all slices of the mip, layer 0). Both go through `NvrhiTexture::UploadLayers` and `CommandList::UploadTexture(tex, data, mip, layer, rowPitch, depthPitch)`, which restores only that subresource's state (#154 rule).
- `ReadSubresource(mip, layer, done)` (layer = array layer, cube face or 3D z slice); `ReadPixels` = `ReadSubresource(0, 0)` on every dimension but 1D. Shared `DescribeSubresource`/`RecordSubresourceCopy` (2D staging of the mip extent, 3D `w*h*1` staging + `setOrigin(0,0,z)`) put back only that subresource's prior state; `NvrhiTextureReadback` uses them for mip 0 layer 0.
- `Texture::CreateFromHdrFile(path, RGBA16F|RGBA32F)`: `Internal::ReadImageHdr[FromMemory]` (`stbi_loadf` under `s_StbMutex`, flipped like `ReadImage`) through the VFS (packs work); `Internal::FloatToHalf` in `Graphics/HalfFloat.h` (RNE, NaN/negative -> 0, clamp 65504). `CreateFromFile` and the AssetManager still load `.hdr` as RGBA8 until Phase 3.
- Cube and 3D textures can't go to Renderer2D, ImGui or DingoUI (their views are 2D).
- Texture Subresource Test (`--test=subresource`), doctests in `test/UnitTests/src/TextureLayoutTests.cpp`.
- **Multisampled targets** (anti-aliasing P2a, internal): `Internal::CreateMultisampleFramebuffer(params, samples)` (`FramebufferFormat.h`) builds a framebuffer whose colour and depth are `Texture2DMS`; there is no public `FramebufferParams::SampleCount`. `NvrhiTexture::m_SampleCount` lives outside `TextureParams` (`Reinitialize` replaces the params), survives `Reinitialize` and `Resize`, and `Internal::GetTextureSampleCount` reads it. A framebuffer's count is fixed for its life: pipelines key by `Framebuffer::GetId()`, so the id implies the count and `GetFramebufferFormatKey` already mixes `sampleCount` in. `NvrhiPipeline` sets `multisampleEnable` from the framebuffer's `sampleCount > 1`.
- `CommandList::ResolveTexture(dst, src)` resolves colour only (depth needs a shader), src N-sample and dst 1-sample (one mip, same layer count) of the same size and format, else `DE_CORE_ERROR` and nothing recorded. It uses `setTextureState` + `commitBarriers`, puts dst back to its initial state and src to the state it was in before (so a later draw into the same multisample framebuffer in the same list, which D3D12 `setGraphicsState` dedupes, still finds it as a render target; NVRHI's Vulkan `resolveTexture` doesn't add its textures to the command buffer's references, so the barrier call is what keeps them alive), and counts as an upload for the next draw's binding-state refresh.
- A multisampled texture is refused, with a `DE_CORE_ERROR`, in `ReadPixels`/`ReadSubresource` (`DescribeSubresource`), `Upload`/`UploadSubresource` (`UploadLayers`), `TextureReadback::Read` and the public `Material::SetTexture`; `CopyTexture` asserts equal sample counts. Resolve it into a 1x texture and use that. The engine's own passes (Phase 2b's resolve and depth-copy shaders) bind one for `texelFetch` through `Internal::MaterialAccess::BindTexture`, which skips the refusal; a slot also remembers whether its texture was multisampled, so swapping between the two rebuilds the pipelines. One validator (`ValidateMultisampleParams`, `NvrhiTexture.cpp`) serves `CreateMultisampleTexture` and `Reinitialize`: a count in the format's own mask, a render-target or D32 format, Texture2D with one layer and one mip, no storage view and no initial data. `CreateMultisampleFramebuffer` returns nullptr if any attachment's format (or D32 depth) lacks the count.
- `Internal::PickSampleCount(requested, mask)` (`Graphics/SampleCount.h`; doctests in `SampleCountTests.cpp`): 1 or less is off, else the highest supported count at or below the request, else the lowest above it, else 1. The mask uses `VkSampleCountFlags` bits (bit N set = N samples, bit 1 always set), is queried once per context (`NvrhiGraphicsContext::GetSupportedSampleCounts`, `Internal::GetSupportedSampleCounts()`, logged as "supported MSAA sample counts") and is kept per `TextureFormat` (`Internal::GetSupportedSampleCounts(format)`; the no-argument form is the AND over RGBA8_UNORM, RGBA16F and D32, which the post chain and the test use; formats that differ are logged): Vulkan from the device limits and `getImageFormatProperties` (try/catch, exceptions are on), D3D11/D3D12 from `CheckFormatSupport`/`CheckMultisampleQualityLevels` for 2..16 samples. The 7900 XTX reports 1 2 4 8 on all three backends; llvmpipe 1 4.
- The Render Target Test also draws a diagonal triangle into a 16x16 4x framebuffer, resolves it into a 1x target and checks solid, clear and edge-blended pixels, then checks the three refusals (their three expected `[error]` lines are in `gpu-test.ps1`'s known list; the test announces them without the text the runner and CI grep for) and draws into the 4x target again after the resolve to check the state restore.

## Post chain

- **Post chain** (v0.9 P3, #76): `PostProcessStack` (`Graphics/PostProcess.h`, `Renderer::GetPostProcessStack()`, owned by `RendererData`, `Shutdown` in `Renderer::Destroy`).
- `Begin(settings)` with `Enabled` (false by default; also a no-op in a skipped frame, and so is its `End`) swaps the render target for an RGBA16F + sampleable-D32 scene target sized to the current target; `End` restores it, draws `PostToneMap.glsl` into it and, when the caller has a depth, writes the scene depth into it (`PostDepthCopy.glsl` with `DE_DEPTH_RESTORE`: `gl_FragDepth`, `DepthCompare::Always`, colour through a `Multiply` of white; #125).
- Scene targets are cached per output size, one per `Begin` of a frame (#112: a target two scenes shared swapped its bloom slot and AO size every frame; one no `Begin` of this frame uses is resized in place, freed after 300 idle frames), each with its own tone-map material so pipelines are never rebuilt for a texture swap; its UBO is only rewritten on a change.
- `SceneRenderer` wraps the 3D pass (not the 2D overlay) for a primary perspective camera with `PostProcessComponent` (`DE_INSTANTIATE_COMPONENT` + the duplicate list).
- Curves in `ToneMapping.glsl` (engine include): `Soft` = identity to `Knee` 0.8, then Reinhard-extended on the max channel rescaled to leave the knee with slope 1 and hit 1 at `WhitePoint` 4, other channels scaled with it; `ACES` (Narkowicz), `Neutral` (Khronos PBR Neutral), `None`.
- Exposure is `2^EV`.
- With `None` the chain is within 1/255 of no chain (16F rounding).
- `Internal::FullscreenShader` + `DrawFullscreen` (`Graphics/FullscreenPass.h`) are the engine's fullscreen passes.
- GPU timer `Post`, F4 "Post chain" rows, Post Test (`--test=post`, `--tonemap=`, `--exposure=`, `--post-off`).
- **Anti-aliasing** (`PostProcessSettings::AntiAliasing`, FXAA 3.11 in `PostFxaa.glsl`, presets 10/12/29 via `DE_FXAA_PRESET` and `Internal::GetFxaaPreset`, `Graphics/FxaaPreset.h`): `Begin` runs for `Enabled || AntiAliasing.Mode != None`. HDR + FXAA tone maps into a per-target RGBA8 `Ldr` that FXAA reads; AA alone (`Enabled` false) draws into a scene target of the caller's colour format (swap chain taken as RGBA8_UNORM; sRGB can be several steps off in dark tones) and FXAA reads it directly. The target cache key is kind (`Hdr`) + `Format` as well as size. FXAA's early exit returns the centre texel, so flat pixels are bit-exact. GPU timer `AA` inside `Post`; the depth restore runs as in the chain.
- `Internal::PostProcessAccess::HasHdrSceneTarget` (chain `Enabled` and current target) gates five sites that only the HDR chain serves: whether raymarch volumes are available and the AO volume hand-off (`Renderer3DVolumetrics.cpp`), soft particles (`ParticleRenderer.cpp`), and the AO fog hand-off and the AO apply before the translucent pass (`Renderer3D.cpp`). Bloom and the tone map are gated by `target.Hdr` in `End`, AO by `Settings.Enabled` in `Begin`. AA-only scenes are plain LDR for them. The Ldr intermediate is always RGBA8, so HDR + FXAA clamps to 0..1. A depth-only caller target is skipped with one warning.
- **MSAA** (anti-aliasing P2b, `AntiAliasingMode::MSAA`, `MsaaSamples` 2..8, `Statistics::MsaaSamples` = the count used): `PickMsaaSamples` returns 1 with one warning for a format `IsMsaaResolvableFormat` rejects (none of today's `TextureFormat`s are integer, so this is defensive); otherwise it rounds the request through `Internal::ChooseMsaaSamples(requested, mask(colour) & mask(D32))` (`Graphics/SceneTargetKey.h`), one warning per distinct (request, mask); a pick of 1 skips AA-only and runs the chain single-sample; if the multisampled framebuffer can't be made the HDR chain retries at 1.
- The target cache key is `SceneTargetKind { Hdr, Format, Samples }` plus size (`MatchSceneTarget`: Exact, Resize in place only within the same kind, format and count, else None; doctest `SceneTargetKeyTests.cpp`). `AcquireTarget` returns `SceneTarget*` (nullptr = not creatable; a failed multisample creation is remembered per kind and size in `MsaaFailed`, not retried), and frees an idle target of the same kind and size at another sample count before building a new one. A skipped `Begin` resets `Stats.MsaaSamples` and `AntiAliasing`.
- HDR chain: the multisampled target is resolved by `PostResolve.glsl` (`DE_RESOLVE_SAMPLES` 2/4/8, `texelFetch` over `texture2DMS`, Karis weight `1/(1+luma*exposure)` with `exp2(Tone.Exposure)` in a `ResolveData` uniform (binding 0) written by `SetUniformIfChanged` in `End`, NaN read as black and Inf clamped to 65504, needs `GL_EXT_samplerless_texture_functions`) into a single-sample `Resolved` of the same format; bloom's first downsample and the tone map read `Resolved`. GPU timer `MSAA` inside `Post`.
- AA-only: `ResolveIntoCaller` calls `CommandList::ResolveTexture` straight into the caller's colour when it exists, has no `CallerViewport`, is single-sample, and has the scene target's format and size (exact); else it resolves into `Resolved` and copies it with `DE_RESOLVE_COPY` (viewport-aware `DrawFullscreen`). Needed for the swap chain (not a resolve destination), a viewport, and format or size mismatches. Timer `AA`.
- Depth: `PostDepthCopy.glsl` with `DE_DEPTH_MULTISAMPLE` (`texelFetch` sample 0) fills the R32F `DepthCopy`; AO and the depth restore bind that copy under MSAA, and `End` refreshes it (`DepthCopied` cleared) before the restore.
- Guards: `Internal::MultisampledBindingScope` (`Graphics/SampleCount.h`, thread-local depth, opened by `Material`'s two internal `SetTexture` loops) lets `Material` bind a multisampled texture; `NvrhiRenderPass`/`NvrhiComputePass::SetTexture` refuse one outside it (one error per pass, then the white texture is bound in its place so the binding set stays complete), and `Renderer2D::GetTextureIndex`, `DingoUIBatcher` and `ImGuiRenderer` check at their entry and fall back to the white texture or the font atlas, logging once per site (Renderer2D's line is in `gpu-test.ps1` `$knownErrors`).
- `TargetBytes` = w*h*samples*(bpp(colour)+4) + `Resolved` + `Ldr` + bloom + AO + depth copy; F4 shows the sample count.
- Antialiasing Test (`--test=antialias`, `--aa=off|msaa2|msaa4|msaa8`, `--aa-quality=`), `FxaaPresetTests.cpp`, `SceneTargetKeyTests.cpp` (unit).
- docs/post-processing.md.

## Bloom and ambient occlusion

- **Bloom** (P4, `BloomSettings`, off by default): per scene target a `BloomChain` of 6 R11G11B10F levels from half size (`PostBloom.glsl` with `DE_BLOOM_PREFILTER` = threshold + 13-tap + Karis' average, `DE_BLOOM_DOWNSAMPLE` = 13-tap, `DE_BLOOM_UPSAMPLE` = 3x3 tent blended additively into the level above), one material per pass so nothing rebinds, levels resized with their target.
- The threshold is a hard zero at `Threshold` with a quadratic over `Knee` above it, so a 0..1 scene gains exactly nothing.
- GPU timer `Bloom` inside `Post`.
- Post Test `--post=bloom`/`--bloom`; Lighting Test `--post`/`--bloom`.
- **AO** (P8, `AmbientOcclusionSettings`, off by default): SAO from the scene depth (`PostAmbientOcclusion.glsl`: `DE_AO_SAMPLE` 12 spiral taps with depth-reconstructed normals (best of two neighbours), `DE_AO_BLUR` 9 taps weighted by relative view depth, `DE_AO_APPLY` through the new `BlendMode::Multiply` = colour `DstColor`/`Zero`, alpha `Zero`/`One`, upsampling the four nearest AO texels weighed by bilinear / (1e-3 + relative view-depth difference), from the R32F depth copy since the scene target it draws into has its depth bound; #127); per scene target an `AmbientOcclusionChain` (two R8 targets, half size by default, four materials).
- It needs the projection: `Begin(settings, projection)` (`SceneRenderer` passes the camera's; `Begin(settings)` skips AO and warns once).
- `ApplyAmbientOcclusion()` runs it once per `Begin` with the scene target unbound for the depth reads; `End` calls it if nothing did, before bloom.
- The apply pass fades AO by the scene's fog factor (`AmbientOcclusionData::Fog/FogOpacity`, from `SetAmbientOcclusionFog`, which `Renderer3D::EndScene` calls for a fogged scene drawn into the scene target and `Begin` clears; #151), so fogged geometry meets the background without creases.
- Under the froxel volume it also fades by T (on top of the distance fog's factor when the scene has both): `open = mix(1, open, T)` at the pixel's view depth (`AmbientOcclusionData::VolumeParams/VolumeGrid`, t5/s6 the volume; #341). `PrepareFroxelFog` hands `m_VolumetricIntegrated` over through `Internal::PostProcessAccess::SetAmbientOcclusionVolume` when the scene draws into the post scene target, and `DropAmbientOcclusionVolume` forgets it when the same renderer then fills the volume for another target; `Begin` clears it, and without one the slot holds the 1x1x1 `ClearVolume` (RGBA16F 3D like the real one, so a switch only re-bakes the set).
- GPU timer `AO`; Post Test room checks (`--post=ao`), Lighting Test `--ao`.

## Shadows and probes

- **Shadows** (v0.9 P5): the first directional light with `CastShadows` (`DirectionalLight`/`DirectionalLightComponent`, + `ShadowStrength`; a second warns once) gets up to 4 cascades (`Renderer3DParams::Shadows` = `Renderer3DShadowSettings`, `SetShadowSettings` clamps; biases are baked into the shadow materials, which a change recreates).
- `ShadowCasting { On, Off, ShadowsOnly }` on `MeshRendererComponent`/`SkinnedMeshRendererComponent::Shadows` and `SubmitMesh`/`SubmitSkinnedMesh`; batches are keyed by `(Material*, ShadowCasting, ShadowGroups)` (`BatchKey`), so default scenes batch exactly as before.
- `EndScene` now uploads every chunk first (`m_ChunkDraws`), then `DrawShadowPass` (atlas: depth-only sampleable `Framebuffer`, `AtlasSize`², made on the first casting scene; `Renderer3D_Shadow.glsl`, vertex-only, instanced once per cascade, `ShadowViews` UBO at 0, clip distances at the tile edges; skinned with `DE_SKINNED`, its `DE_SkinDraw` pushed again; `ResolveSkinnedBudget` decides drops once for both passes), then the lit draws.
- Cascades: practical splits (`SplitLambda`) up to `MaxDistance`, sphere-fit per slice (radius rounded up to 1/16), texel-snapped, depth range back to the casters' AABB (`m_CasterMin/Max`, skinned = rest pose padded by half), tiles from `ShadowAtlasAllocator`.
- The lit shader includes `Shadows.glsl` (`ShadowData` b5, `u_ShadowAtlas` t6, `u_ShadowSampler` s7, all found by name: `Material::SetShadowResources`, `Shader::FindTextureBinding/FindSamplerBinding`); Lookup: cascade by depth along the view from `ShadowOrigin`, normal offset `NormalBias` texels, 3x3 `textureLod` of a `Less` comparison sampler (= `SampleCmpLevelZero`), clamped inside the tile, `CascadeBlend` fade into the next (the last fades to lit), multiplied into that light's `N.L` only (`ShadowCounts.y`); a scene with `ShadowCounts.x == 0` takes no branch, so it renders as before.
- Skinning moved into `Skinning.glsl` (shared by the lit and shadow shaders).
- Stats `ShadowViews/ShadowCasters/ShadowDrawCalls/ShadowCascadeEnds`, F4 "Renderer3D shadows" (cascade tint checkbox, atlas viewer), GPU timer `Shadows`.
- Shadow Test (`--test=shadow`, `--shadow=sun|acne|skinned|spot|point|budget`, `--shadow-cascades`, `--shadow-pan`), Animation Test `--anim-shadow`.
- docs/shadows.md.
- **Local shadows** (P6): `CastShadows`/`ShadowStrength` appended to `PointLight`/`SpotLight` and their components (`ToLight` copies them).
- After `ResolveSceneLights`, `PrepareLocalShadows` gives the drawn casting lights whose range touches the casters' AABB `MaxShadowedLocalLights` slots (8, at most `k_MaxShadowedLocalLights` 16) in slot (budget) order; the rest count as `UnshadowedLights` (warn once).
- A spot light is one perspective tile (outer angle + 2 texels), a point light (or a spot wider than 75 degrees) six cube faces (+x -x +y -y +z -z, each `TileHalfAngleTangent` wider than 90 degrees); tile tier by rank (0-1, 2-5, 6+: `LocalShadowResolution` 1024 >> tier, point faces half), held while the rank stays within one of a tier boundary (`m_LocalShadowTiers`, by submission index, reset when the light count changes, one table per scene of the frame in `BeginScene` order, #136); a failed allocation halves down to 64, else the light is unshadowed (`m_AtlasFullWarned`).
- Allocation is cascades first, then lights by rank, into `Internal::ShadowAtlasAllocator` (`Graphics/ShadowAtlasAllocator.h` since v1.0 P7, unit-tested).
- `ShadowData` became `Tiles[k_MaxShadowTiles = 100]` (cascades first; `Params.z = 1` for perspective, `Params.y` per unit distance) + `LocalShadows[32]` (`Record` first tile / count / strength, `Position`), 10688 B; `ShadowViews` holds 100 views; `ShadowCounts.w` = shadowed local lights gates the lit shader's `LocalLightShadow` (face by major axis).
- Stats `ShadowCascades/ShadowedLights/UnshadowedLights`; F4 adds a shadow-slot bar.
- **Shadow probes** (P7): `Renderer3D::GetLastSubmittedLight()` (a `ShadowProbeLight`: directional index or local submission index, set by every `SubmitLight`), `AddShadowProbe(light, point, key)` (cleared with the lights; at most `k_MaxShadowProbes` 256) and `GetShadowProbeResult(key)` (optional; answers older than 600 frames pruned).
- `ResolveShadowProbes` (before `ClearSceneLights`) answers 1 at once for a light without a shadow and packs the rest (`w` = -1 directional, else the local slot) into `ShadowProbeData`; `DrawShadowProbes` (after the atlas) draws `Renderer3D_ShadowProbe.glsl` (fullscreen, `DirectionalShadow`/`LocalLightShadow` with a zero normal) into a 256 x 1 R8 `Framebuffer` and reads it through a free `Internal::TextureReadback` (`m_ProbeReadbacks`, at most 16; none free = no probes that scene), the callback holding a `weak_ptr` to `m_ProbeAnswers`.
- `TextureReadback` (NVRHI: `NvrhiTextureReadback`) records the copy in the frame, sets an event query at the next frame start and maps only once it has signalled (or at `Renderer::Shutdown`, which sets the private `IsShuttingDown`), so it never waits on the GPU the way `ReadPixels`' map at the next frame start does.
- Scene: `GetLightVisibility(light, point, key)` queues into `SceneData::ShadowProbes` (`LightSystem::ShadowProbeState`: `Pending` by `entity << 32 | key`, `Answers`, a per-scene `Salt` mixed into the renderer key) and returns the latest answer (1 before one); `LightSystem::SubmitLights` notes each probed entity's `GetLastSubmittedLight`, issues the probes and pulls the answers; `GetShadowedLightAttenuation` = `GetLightAttenuation(ToLight(world))` × visibility (directional: visibility).
- Shadow Test `--shadow=probe`.
- **Caster groups and probe clearance** (#137): a mesh's `ShadowGroups` (component field or `SubmitMesh`/`SubmitSkinnedMesh`'s argument after `shadows`, default 1; `BatchKey` and `SkinnedSubmission` carry it, `Off` batches normalise it to 1; translucent casters are chunked once per mask) casts for a light only when it shares a bit with the light's `ShadowCasterGroups` (all bits by default, on every light struct and component, copied by `ToLight`).
- `ShadowViewData` gained `uvec4 Casters` (96 B); `Renderer3D_Shadow.glsl` reads the batch's mask from a `ShadowCaster` UBO at binding 1 and clips every vertex of a view it doesn't cast for.
- The shadow materials are per mask (`m_ShadowMaterials`/`m_SkinnedShadowMaterials`, `GetShadowMaterial`, `DestroyShadowMaterials` on a bias change).
- `AddShadowProbe`/`GetLightVisibility`/`GetShadowedLightAttenuation` take a trailing `clearance`: `ResolveShadowProbes` moves the point that far toward the light (at most up to it) first.

## Compute

- **Compute and storage buffers** (v0.9 P9, docs/compute.md): `#type compute` maps to `nvrhi::ShaderType::Compute` (HLSL `cs_5_x`).
- `ComputePass` (`Graphics/ComputePass.h`, `NvrhiComputePass`: pipeline rebuilt on a shader generation change, bindings re-pointed on a texture generation change) with `SetUniformBuffer/SetStorageBuffer/SetTexture/SetStorageTexture/SetSampler` by GLSL binding; `ComputePass::SetPushConstants` (see Push constants), `Renderer::Dispatch(pass, x, y, z)` / `CommandList::Dispatch` (`setComputeState`, then `setPushConstants` for a shader with a block; every draw re-sets the graphics state anyway).
- `GraphicsBuffer::CreateStorageBuffer(size, name, initialData)` (`BufferType::StorageBuffer`: initial state `ShaderResource`, kept, `canHaveUAVs` + `canHaveRawViews`, never volatile; its `Upload` copies the bytes and writes them with `ReadBack`'s timing, #115, and keeps no `GetData()`); `TextureParams::IsStorage` (`isUAV`).
- Reflection: `ShaderStorageBinding { ReadOnly }` for `StorageBuffers` (`NonWritable` block flag) and `StorageImages`; a block every stage declares readonly is `RawBuffer_SRV` (SPIRV-Cross `ByteAddressBuffer`, `t`), otherwise `RawBuffer_UAV` (`u`); images `Texture_UAV`.
- `Shader::FindStorageBufferBinding/FindStorageImageBinding/IsStorageBufferReadOnly`.
- The Vulkan binding offsets are all 0 now (the UAV offset was NVRHI's 384), so GLSL bindings are one numbering.
- `RenderPass::SetStorageBuffer`, `Material::SetStorageBuffer(binding, buffer)` (at most 4; adding or clearing one invalidates the pass cache, replacing one, compared by `GraphicsBuffer::GetId()`, re-points and re-bakes the cached passes' binding sets, #140).
- Each storage item's SRV/UAV type is re-derived from the current reflection when a binding set is built, so a hot-reload that adds or drops `readonly` takes effect (#138).
- Draws only read storage buffers: no `fragmentStoresAndAtomics` on Vulkan (#139); Vulkan enables `shaderStorageImageExtendedFormats` where present (R8/R16F/R11G11B10F storage images).
- Writes belong in compute (D3D11: no vertex-stage UAVs, 8 compute UAV slots).
- NVRHI places a binding set's barriers only when the bound sets change, so `NvrhiCommandList::Dispatch`, and a draw whose `RenderPass` has storage items, require every storage item's state (`RequireStorageStates`) before setting the state, and `GraphicsBuffer::ReadBack` puts the buffer's state back after its copy (#114).
- Instancing needed nothing new (P2's `instanceCount`).
- **Mips, cubes, volumes** (v1.3 P1): `SetTexture(binding, tex, baseMip = 0, mipCount = 0)` gives the SRV `TextureSubresourceSet(baseMip, mipCount or AllMipLevels, 0, AllArraySlices)`; `SetStorageTexture(binding, tex, mip = 0)` the UAV `(mip, 1, 0, All)`, with `Texture2DArray` dimension for a cube (else Vulkan makes an `eCube` storage view). `NvrhiComputePass::Binding` keeps `BaseMip/MipCount`; an out-of-range request logs and binds nothing, and `Prepare` drops a binding a `Reinitialize` made too big.
- A compute pass also collects `Texture_SRV` items into `m_StorageItems`, and `RequireStorageStates` moves them to `ShaderResource`, so a mip written by one dispatch is a readable SRV in the next, and tracking per mip lets one pass read mip N-1 and write N.
- Shader rules: cube mip = `writeonly image2DArray` (z = face), 3D = `writeonly image3D`; no `imageLoad` on `rgba16f/rgba32f/rgba8` (FXC X3676 on SM5.0/5.1; `r32f` is fine); `GL_EXT_samplerless_texture_functions` for `texelFetch/textureSize` on a bare `texture2D/3D`.
- Engine include `<DingoEngine/CubeMap.glsl>` (`DE_CubeFaceDirection(face, uv)`, D3D/Vulkan convention) is in `EngineShaders.cpp`'s embedded list.
- Compute Test (`--test=compute`).

## Particles

- **GPU particles** (v0.9 P10, docs/particles.md): `Graphics/Particles.h` (`ParticleEffectParams`/`ParticleEffect`, plain data the game owns; `ParticleEmitter`, a ring of the pool, `std::shared_ptr` from `Renderer3D::CreateParticleEmitter`, its destructor returns the ring to the shared `Internal::ParticlePool`, so it may outlive the renderer).
- `Internal::ParticleRenderer` (`ParticleRenderer.cpp`, a `unique_ptr` in Renderer3D; the Renderer3D constructor moved to the cpp for it) holds the pool (`MaxParticles` 65536 × 48 B storage buffer, made at the first `EndScene` with a submission), an emitter-record buffer (32 B header + 288 B a record, ≤ 256 a scene) and a spawn buffer (≤ 1024 records); `SubmitParticles` queues, and `EndScene` (after the skinned draws) uploads, dispatches `ParticleSimulate.glsl` `DE_PARTICLE_SIMULATE` over every slot then `DE_PARTICLE_EMIT` over the new particles (CPU-owned ring heads; a new emitter's first record carries a clear flag), then draws `ParticleDraw.glsl` once per run of emitters sharing (blend, sprite) (`DrawKey` materials with the sprite at slot 0, the depth copy or white at slot 1, pool at 5, records at 6 — `ParticleCommon.glsl` declares the record block at `DE_PARTICLE_EMITTERS_BINDING`).
- Camera right/up come from the view-projection's rows.
- In an active post scene `Renderer3D::EndScene` has applied AO before it (#153) and, for soft particles, it calls `PostProcessStack::CopySceneDepth()` (`PostDepthCopy.glsl` into an R32F target, once per Begin).
- ECS: `ParticleEmitterComponent { Effect, Playing, RateScale, WorldSpace }` (instantiated, in the duplicate list) + `Internal::ParticleEmitterRuntime` (emitter, owner renderer, effect, pending time capped at 0.1 s, bursts queued before the emitter exists) driven by `Internal::ParticleSync` (`Connect` drops the runtime with the component; `Update` in `Scene::OnUpdate` after animation; `Submit` at the end of `RenderEntities3D`); `Scene::EmitParticles/EmitParticlesAt/GetParticleEmitter`.
- Stats `ParticleEmitters/Slots/Spawned/DroppedParticleSpawns/ParticleDrawCalls`, F4 "Renderer3D particles", GPU timer `Particles`.
- `GraphicsBuffer::ReadBack` (P10, `ReadPixels`' timing) reads the pool for the Particle Test (`--test=particle`, `--particles=fountain|burst|soft|budget|events`).
- **From animation events** (P11): `ParticleEventComponent { Bindings }` (`Bind(event, emitterUUID, count)`, `BindRange(event, emitterUUID)`; instantiated, in the duplicate list; emitters by UUID through `SceneData::EntityMap`).
- `AnimationSystem::Update` copies each frame's events of entities with one into `EventScratch::ParticleEvents` (the same dominant events scripts get; `DropRuntime` queues an animator's open `RangeEnd`s into `ParticleWaiting` for the next frame), and `Scene::OnUpdate` runs `ParticleSync::ApplyAnimationEvents` right after it: an instant bursts the emitter (`ParticleSync::Emit`), a range sets its `ParticleEmitterComponent::Playing`.
- An `on_destroy<ParticleEventComponent>` hook (payload: the entity map) stops every range emitter it binds.

## Vulkan and NVRHI rules

- **Swap-chain render pass** (`VulkanFramebuffer::CreateRenderPass`): a frame is many instances of it — NVRHI ends the pass on every buffer write — so colour is `eLoad`/`eStore` and depth `eLoad`/`eStore` (v0.6.3).
- Never go back to `eNone`/`eDontCare`: the HUD blends over the 3D world and later batches depth-test against earlier ones.
- The clears run outside the pass.
- **Swap-chain acquire** (Vulkan, v0.8.3, #79): NVRHI attaches a queued semaphore wait to the next submission from *any* command list, so `VulkanSwapChain::AcquireNextImage` only marks the wait pending and `SwapChain::QueueImageWait()` queues it just before the commands that draw into the image execute: `Renderer::Execute` on the render thread, `ImGuiRenderer::RenderToSwapchain` for a viewport's own list, and `Present` as a fallback.
- Never queue it at the acquire again.
- GPU submissions the main thread makes between `EndFrame` and the next `BeginFrame` (event handlers, post-execution callbacks) still race the render thread, the wait included.
- A failed acquire (a minimized window) leaves `IsImageAcquired()` false; the next `BeginFrame` applies the pending resize and acquires on the main thread while the render thread is parked, or skips the frame (`IsFrameSkipped()`, though the command list is open; ImGui's main viewport isn't drawn), and an ImGui viewport without an image draws nothing.
- The render thread acquires right after each present, so at teardown the last acquire is still signalling: `VulkanSwapChain::Destroy` consumes it (`m_AcquireSignalPending`, set by a successful acquire and cleared by `Present`'s submit) with `QueueImageWait()` plus an empty `executeCommandLists` before its `waitIdle`, since `waitIdle` doesn't cover an acquire (#182).
- `VulkanSwapChain::Resize` keeps the chain when the surface extent (`Utils::ChooseExtent`) and VSync match the ones it was made with, so a restore from minimized creates nothing unless the driver reports the chain out of date or suboptimal, in which case acquire or present re-creates it (their warnings name which). Re-creating on every restore crashed in AMD's driver under the Steam overlay layer (#333).
- An ImGui viewport's window destroys its own swap chain (#181).
- **X11 window surface** (#186): on X11, `VulkanSwapChain::CreateWindowSurface` makes a `VK_KHR_xcb_surface` on a connection of its own (`CreateXcbSurface`, `VulkanXcbSurface.cpp`, libxcb loaded with `dlopen`), so the driver's present thread (Mesa's `WSI swapchain q`) never shares the connection GLFW reads events from; `Destroy` closes it after the surface. ImGui viewport windows take the same path: `ImGuiRenderer_CreateWindow` leaves `SwapChainParams::VulkanSurface` null. Without X11, `VK_KHR_xcb_surface` or libxcb it warns and falls back to `glfwCreateWindowSurface`. The device-selection probe surface stays on GLFW's connection, since nothing presents to it.
- **Small Vulkan buffer writes**: NVRHI's `writeBuffer` records a write of up to 64 KiB to a non-volatile buffer with `vkCmdUpdateBuffer`, rounded up to a multiple of 4 bytes read from the source and written to the buffer.
- `NvrhiGraphicsBuffer` allocates its Vulkan buffers rounded up to 4 bytes, and `NvrhiGraphicsBuffer::Write`, which every `GraphicsBuffer` upload goes through, pads a source whose size isn't a multiple of 4 (v0.8.3).
- Raw NVRHI buffers pad their own (the ImGui index buffer, #86); volatile buffers are copied byte for byte.
- After the write, a non-volatile buffer is put back into its initial state (#145): NVRHI moves vertex and index buffers out of `CopyDest` only when the bound buffer changes, so a scene that rewrites the batch buffers the last scene left bound drew without a barrier; a pending barrier would be ORed with the next state, which D3D12 rejects for a read state plus a write state.
- A frame's list batches that barrier (`NvrhiCommandList::WriteBuffer`): `setBufferState` is queued and the next write's own `commitBarriers()` carries it, so on D3D12 N writes commit N+1 times, not 2N. Vulkan's command stream is unchanged: the engine never enables `KHR_synchronization2`, so NVRHI issues one `vkCmdPipelineBarrier` per stage pair either way, and the saving is D3D12-only. `FlushBufferBarriers()` commits what is left before anything that could require another state of the buffer: a second write to the same buffer, `BeginDraw`, `Dispatch`, `CopyBuffer`, `ReadBack`, `Close` and `GetNvrhiHandle()` (so a raw-handle user cannot OR a state into a pending restore). A new `NvrhiCommandList` method that requires buffer states flushes first. A list made for one write (`Upload` Direct, the off-frame `UploadStorage`) commits at once.
- Padding for those writes goes through the list's `m_WriteScratch`, reused across writes.
- `NvrhiCommandList::UploadTexture` puts a texture back into its initial state at once, not batched (#154: a mid-frame `Texture::Upload` between two draws of one binding set left it in `CopyDest`; the Render Target Test draws one material twice around an upload). `NvrhiCommandList::ClearTexture` (colour storage textures only; D3D12's RTV clear would miss mips and 3D slices) does the same after `clearTextureFloat`, which on Vulkan is also what keeps the texture referenced.
- **Clears keep their target alive**: NVRHI's Vulkan `clearTexture`/`clearDepthStencilTexture` don't add the texture to the command buffer's references (D3D12's do), so `NvrhiCommandList::Clear` calls `setTextureState` on each attachment it clears (the colour one after the clear, with the state the clear left it in, so no backend records a barrier; requiring `CopyDest` first doubled every clear's barrier on D3D12, whose clear needs `RenderTarget`). Without it a framebuffer only cleared in a frame, then resized or destroyed by a post-execution callback, was freed while the GPU cleared it (`VUID-vkDestroyImage-image-01000`, the Skybox Test's first frame). A new raw NVRHI clear does the same.
- Custom material shader binding convention: **0** = scene UBO, **1** = the material's own `SetUniform` params, **2+** = textures/samplers, interleaved.
- The binding set must match shader reflection exactly.
- The scene UBO (`Renderer3D::CameraData`, std140, volatile, uploaded at the top of `EndScene`) starts with a frozen 96-byte prefix (`ViewProjection`, `LightDirection`, `Ambient`) that custom shaders may declare alone; the lights follow, then the fog, mirrored by `CameraData` in `Renderer3D_Lit.glsl`.
- Only ever append.
- The prefix carries only the first directional light.
- A binding reflected by more than one stage enters the layout once (`NvrhiShader::CreateBindingLayoutHandle`).
- Every binding set is sorted by slot before NVRHI makes it (`NvrhiCommandList::SortBySlot`, render and compute passes, v1.0 P6): NVRHI's Vulkan backend passes volatile buffers' dynamic offsets in the desc's order and Vulkan applies them in binding order, so a material adding a volatile block at a lower binding after a higher one (P6's `DE_SkinDraw` UBO at 4 after `ShadowData` at 5) swapped their versions; llvmpipe then shaded the Fox with another block's light counts and stalled.
- `DE_SkinDraw` is a push constant now (#188), so the Animation Test's ghost keeps `ShadowData` at 1 beside it.
- **Volatile uniform buffers** (`CreateUniformBuffer`, every `Material` UBO, both renderers' camera/scene UBOs) must be written in every frame that binds them (unwritten, Vulkan reads a stale version and D3D12 removes the device).
- `Renderer::DrawIndexed(Material*)` does this for materials — it re-uploads a material's UBO on its first draw of each frame (`Renderer::Begin` bumps a frame index) and after every `SetUniform` — so a game sets params only when they change; a raw `CreateUniformBuffer` needs its own `Renderer::Upload` every frame it is bound.
- On Vulkan each holds `GraphicsBufferParams::MaxWritesPerFrame` (default 8; a material's from `MaterialParams::UniformWritesPerFrame`, which the particle draw materials set to `k_MaxScenesPerFrame`) × 4 versions — NVRHI can't recycle a version until it has seen the GPU finish that frame, and up to four frames can look unfinished.
- A write beyond that is dropped (`[NVRHI] ... maxVersions = N, which is insufficient`) and later draws read the earlier data; before this was sized, a second `Renderer3D` pass in one frame drew with the first pass's camera and lights.
- D3D11/12 have no such limit.
- **Push constants** (#188): a shader's push-constant block is reflected per stage (`Shader::FindPushConstantBlockSize`); every stage that declares one declares the same one, at most `nvrhi::c_MaxPushConstantSize` (128 B), a multiple of 4, else the build fails.
- The renderer owns `DE_SkinDraw` (`Material::SetDrawConstants`, which writes the first 16 bytes of the material's 128-byte store before each draw); any other block belongs to the user: `Material::SetPushConstants(data, size)` and `ComputePass::SetPushConstants` (checks in `Internal::CopyPushConstants`, `Graphics/PushConstants.h`: no block, larger than the block, or a `DE_SkinDraw` material is refused with an error, #221).
- A draw pushes the store as it is when it is recorded (`Renderer::Draw` at the call, `Renderer3D` at `EndScene`, one value per scene); a dispatch pushes its pass's own bytes right after `setComputeState` (NVRHI requires it for every compute shader with a block, and a compute binding set carries the push item for D3D11).
- Vulkan records `vkCmdPushConstants`, which doesn't end the render pass the way NVRHI's `writeBuffer` does.
- On D3D11/D3D12 the block takes the lowest constant-buffer register b0 to b13 that no uniform block uses, in the HLSL remap, the binding layout and the binding set alike (it used to be the reflected 0, which collided with the scene UBO); a shader whose uniform blocks fill b0 to b13 fails to build.
- The renderer also owns a push-constant `DE_InstanceDraw` (#201): `SetPushConstants` refuses it as it does `DE_SkinDraw`.
- **D3D12 clear values** (#236): every depth target the D3D backends create (`NvrhiTexture` D32, the D3D11/D3D12 swap-chain depth) carries `k_DepthClearValue` (`NvrhiTexture.h`, 1.0, stencil 0) as its optimized clear value, and `NvrhiCommandList::Clear` clears depth to it.
- A new depth target or depth clear uses the same constant, or D3D12's warning #821 (`CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE`) returns on every clear.
- Colour targets have none (clears take a runtime colour; DXGI back buffers can't carry one), so Debug denies #820 (`CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE`) in the D3D12 info queue (`DirectX12GraphicsContext::Initialize`).
