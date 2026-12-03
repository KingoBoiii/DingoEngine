**Status**: in progress (#383 done; #382 open, waiting on the owner's decisions L1 to L3)

# PCSS second depth layer: non-casting receivers (#383) and point and spot lights (#382)

Follows `.claude/plans/done/2026-12-02-pcss-soft-shadows-plan.md` (Phase 4, O10, review M1).

## Owner decisions

None yet. #382 needs L1 to L3 below before any code; a routine run must not start Phase 2 until they are answered here.

## Phases

### Phase 1 — Non-casting receivers in the far pass (#383)

Done; see As built.

### Phase 2 — Second layer for point and spot lights (#382)

Each local shadow tile (a spot's one, a point's six) gets layer 2 the way cascades do: a far pass (where the light lands) and a layer pass (the lowest caster between layer 1 and that), sampled by `SampleShadowTileSoftLocal` (`Shadows.glsl:392`) through a local twin of `DE_ShadowHiddenBlockers` (`:214`) and `DE_ShadowFilterDiskLayer` (`:291`).

Questions for the owner (recommendation first):

- **L1. Storage.** *Recommend:* grow both layer targets to the whole atlas (`AtlasSize`²) once a local light with a radius is shadowed under PCSS. Every tile then shares its atlas texel grid and the shader needs no remap; 2 x 64 MB at the default 4096 atlas (from 2 x 16 MB). *Alternative:* a second, local-only pair of targets with a per-tile remap table in `ShadowData` (packed tiles, memory that follows the tile tiers, but a new allocator and a remap in both shaders).
- **L2. Depth space.** Perspective tiles store non-linear depth. *Recommend:* compare as today on raw depth in the layer pass (the slack becomes `2 fwidth(z) + 0.02 m` converted with the tile's near/far at that depth), and linearise in the sampler with `Params.w` (near) and `Position.w` (far), as `SampleShadowTileSoftLocal` already does for the blocker distance.
- **L3. Default.** *Recommend:* under the existing `SecondDepthLayer`, for lights whose `SourceRadius` > 0. *Alternative:* a separate `SecondDepthLayerLocal` setting, off by default, given the memory of L1.

Steps once decided: the layer views beyond the cascades in `ResolveShadowCache` (`m_LayerViewCount` counts only leading cascade entries today, `Renderer3D.cpp` `ResolveShadowCache`), the local keys gain `m_ShadowLayerSeed` and the receiver records (`ShadowCasterRecord::Receiver` reaches cascades only today), the guard band (`TileHalfAngleTangent`, `Renderer3D.cpp:273`) already covers the kernel; a Shadow Test hidden-caster scene under a spot light with PCF and layer-off byte-identical; memory and cost in `docs/shadows.md`.

## As built

### Phase 1 (2026-12-03, branch `feat/enhancement-pcss-second-layer`)

- `DrawShadowLayer`'s far pass also draws the `ShadowCasting::Off` chunk draws that `DrawsAsShadowReceiver` accepts: not translucent, a lit shader, so an unlit backdrop (a sky sphere) can't become "where the light lands". They draw with an all-groups mask (~0u), since a receiver's caster groups are normalised to 1 and mean nothing. The layer pass still draws casters only.
- Only camera-seen draws exist for `Off` (the lit slots), so the receiver set follows the camera. Their records (`ShadowCasterRecord::Receiver`, added only while `RecordsShadowReceivers`: cache on and the layer drawn this scene) go into cascade keys only, so local tiles are unaffected and PCF and layer-off scenes key exactly as before. A camera move that brings a receiver into view redraws the cascades it reaches; cascades redraw on camera moves anyway.
- Records are a superset of the draws (unlit `Off` meshes are recorded but not drawn): an extra redraw at most, never a stale tile.
- Under `CascadeUpdateInterval` > 1 a cascade kept on its off-turn keeps the receivers it was drawn with (documented in Limits).
- Non-casting skinned meshes are not receivers; a receiver with a casting surface below it still gets no help (the far pass finds that surface).
- Shadow Test: the `ShadowCasting::Off` floor scene now has to match the fix: 177 of 189 umbra points leak without the layer, none is brighter than PCF with it, and none differs from the casting floor's by more than 2/255 (97/97 on llvmpipe, Debug).
- Review (engine-reviewer): no High.
  - **M1, left for the owner.** A casting surface on a lit `Off` ground (a porch, a table top) under a roof now loses the help master gave it: far is the ground, so the layer stores the porch rather than the rail on it. One far depth per texel can't tell that case from #383's (rail over an `Off` floor). Never brighter than with the layer off. A fix needs a third target (the master far and the receiver far kept apart). Documented in Limits.
  - **Fixed:** L1, records now take the same material test as the draws (`IsShadowReceiverMaterial`). L2 (part), the `Off` floor scene matches with the cache on and off. L3 and L4: edge-of-screen lag documented, and the stale cost noted.
  - **Left:** L2's instanced and static-cell receiver variants, and the `Shadows` cost with receivers (GPU).
