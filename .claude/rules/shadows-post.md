---
paths:
  - "**/Shadow*"
  - "**/Post*"
  - "**/FullscreenPass*"
  - "**/Renderer3D_Shadow*.glsl"
  - "**/Shadows.glsl"
  - "**/ToneMapping.glsl"
  - "**/Fullscreen.glsl"
---

**Shadows and post**
- `ShadowData` is uploaded every `EndScene`, and before the first casting scene a 1x1 placeholder depth texture is bound.
- The shadow atlas is not cleared whole each scene: tiles whose key (`ResolveShadowCache`) is unchanged are kept. Anything that changes what a tile draws must reach its key (a caster record, the view bytes, a shadow shader generation) or bump `m_ShadowCacheEpoch` (`InvalidateShadowCache`); `ShadowViews` stays a volatile UBO and is still written in every scene that draws.
- The second depth layer is drawn only with a cascade's layer-1 tile: anything new that decides a cascade's layer pixels must reach `m_ShadowLayerSeed` (folded into cascade keys and `CascadeStore::LayerSeed`) or the cascade's key.
- `CascadeUpdateInterval` above 1 reuses a cascade's stored view-projection and key between turns (`CascadeStoreHolds`); anything new that decides a cascade tile's pixels must either reach its key or fail that check. At 1 nothing is stored.
- The tone map's slot 1 holds level 0, or a 1x1 black texture while bloom is off (switched only on a toggle, since it rebuilds the material's pipelines), times `Bloom.Intensity` (0 when off).
