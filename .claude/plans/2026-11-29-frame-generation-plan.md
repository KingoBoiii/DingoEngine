**Status**: ready (decisions F1–F8 accepted 2026-11-29); next: Phase 1

# Frame generation: motion vectors, FSR 3 and DLSS frame gen

## Context

Frame generation (FG) renders every second frame from the two real frames on either side of it, using motion vectors and depth. AMD's FSR 3 frame gen (FidelityFX SDK, MIT) and NVIDIA's DLSS frame gen (Streamline, signed DLLs) both need the same engine inputs:

- per-pixel motion vectors
- depth
- the final scene image without UI
- camera data and a reset flag
- control of the swapchain's present

**Where the engine stands (2026-11-29):**
- **No motion vectors, jitter or TAA.**
  - Renderer3D keeps no previous view-projection; `CameraData` is at `Renderer3D.h:921` and is uploaded at `Renderer3D.cpp:721`.
  - Objects have no previous-frame matrix: see `ObjectRecord` at `Renderer3D.h:1057` and `InstanceRecord` at `Renderer3D.h:1201`.
  - Scene physics interpolation (`Scene.cpp:406-408`) keeps tick states, not last frame's world transform.
- **Depth is ready.** The post chain's scene target is RGBA16F plus a sampleable D32 (`PostProcess.cpp:276`, `:494`).
- **The UI is already apart from the scene.** The 3D pass goes through `PostProcessStack::Begin/End` (`PostProcess.cpp:535`, `:694`). The 2D overlay, DingoUI (`Application.cpp:585`) and ImGui (`ImGuiLayer.cpp:117`) draw after it.
- **Present is in one place.** The render thread calls `SwapChain::Present` at `Renderer.cpp:336`. Each backend's swapchain is `SwapChain` (`SwapChain.h:48`) with backend subclasses: `VulkanSwapChain.cpp:312`, `DirectX12SwapChain.cpp:118`, `DirectX11SwapChain.cpp:125`.

**Platform support:**

| | FSR 3 frame gen | DLSS frame gen |
|---|---|---|
| DX12 | yes | yes |
| Vulkan | yes | yes |
| DX11 | no | no |
| Linux | not officially | no (Streamline is Windows-only) |
| GPU | any recent GPU | RTX 40/50 only |

**The owner's RX 7900 XTX cannot run DLSS frame gen.** Phase 5 needs a tester with an RTX 40/50 card.

## Decisions (owner, 2026-11-29: all A)

| # | Question | Decision |
|---|---|---|
| F1 | Scope: FSR 3 only first, or FSR 3 and DLSS together? | FSR 3 first (Phases 1–4). DLSS waits until Phase 5 has a tester. |
| F2 | Where do motion vectors live? | A second colour attachment, RG16F, on the post chain's scene target, written by every opaque, skinned and particle pipeline. Only while `PostProcessSettings::MotionVectors` (or frame gen) is on, so other targets keep one attachment. |
| F3 | How is the previous transform tracked? | Renderer3D keeps last frame's `ObjectRecord` model rows, keyed by the submission's stable id: the entity id for scenes, and a caller-given id for raw `DrawMesh`. No match means motion from the camera only. |
| F4 | Public API shape | `Settings::Display.FrameGeneration` = `Off` / `FSR` / `DLSS` (saved like VSync), plus `Renderer::IsFrameGenerationSupported(kind)`. `Scene` calls `Renderer3D::ResetHistory()` on camera cuts; `SetPrimaryCamera` calls it too. |
| F5 | How is the UI handled? | Hand FG the HUD-less scene, and compose the UI on top of every presented frame. FSR: its UI-texture path. DLSS: the `kBufferTypeUIColorAndAlpha` / HUD-less tags. UI is not interpolated. |
| F6 | New vendor dependencies (`vendor/` is denied to Claude) | The owner adds `vendor/FidelityFX-SDK` (pinned tag) and, in Phase 5, `vendor/Streamline`. Claude writes the premake. |
| F7 | Linux | Frame gen is off there (`IsFrameGenerationSupported` false). Revisit if the FidelityFX Vulkan backend builds on Linux. |
| F8 | Upscaling (TAA, FSR upscaling, DLSS Super Resolution) | Out of scope. Phase 1's motion vectors are the groundwork; jitter goes in a later plan. |

## Phases

One phase per session. Each ends with a review, docs and an `examples/` or test-app check.

### Phase 1: Motion vectors (engine core, Opus)
1. Add `PrevViewProjection` to `CameraData` (`Renderer3D.h:921`). Store last frame's matrix in `BeginSceneInternal` (`Renderer3D.cpp:601`), and on reset store the current one.
2. Store the previous model rows:
   - Add `PrevModelRows[3]` to `ObjectRecord` (`Renderer3D.h:1057`, GLSL `Renderer3DScene.glsl:15`) and `InstanceRecord` (`Renderer3D.h:1201`, GLSL `Instancing.glsl:17`). `InstanceRecord` grows from 128 to 176 bytes; update its `static_assert` and the upload arena sizing.
   - Fill them from a per-id history map (F3), updated after `DrawBatches` (`Renderer3D.cpp:763`).
3. Skinning: keep the previous joint palette per skinned instance next to `m_SkinnedJoints` (`Renderer3D.cpp:2106-2124`). Upload it as a second `SkinData` (`Renderer3D.h:1504`) in `BindSkinInstance` (`Renderer3D.cpp:2427`).
4. Particles: pass the previous position or velocity into `ParticleDraw.glsl` and write motion from it (`ParticleRenderer.cpp:244`).
5. Add the RG16F motion attachment to the post scene target (`PostProcess.cpp:276`/`:494`) and the material pipeline variants that write it.
   - Translucent pass (`Renderer3D.cpp:1970`): no motion write (FG handles it as background).
   - Skybox: motion from the camera only.
6. Debug and test:
   - an F4 "Motion vectors" view
   - a Motion Vector Test (`--test=motion`) that reads back known motion for a moving cube, a rotating camera and a skinned mesh
   - doctests for the history map.
7. Docs: `docs/post-processing.md`, plus `.claude/reference/rendering.md` sections "Post chain" and "Skinning".

### Phase 2: Frame-generation seam (Sonnet, design checked by Opus)
1. Add an internal `FrameGenerator` interface, `Graphics/FrameGeneration/`:
   - `Initialize(device, swapchain)`
   - `Dispatch(hudless, depth, motion, camera, dt, reset)`
   - `PresentUi(uiTexture)`
   - `Shutdown`
   - `IsSupported(api)`
2. Hook it in:
   - `SwapChain` gets `SetFrameGenerator`.
   - `Renderer.cpp:336` presents through it when one is set.
   - VSync and resize go through it.
3. Split the UI out:
   - When frame gen is on, the 2D overlay, DingoUI and ImGui draw into their own RGBA8 UI target instead of the backbuffer.
   - The post chain's tone-map writes the HUD-less colour.
   - A null generator composes UI over scene and presents, so the split can be tested on every backend, Linux included.
4. Add the F4 option `Settings::Display.FrameGeneration`, saved to settings (F4).

### Phase 3: FSR 3 frame gen on DX12 (Opus: swapchain and threading)
1. Premake for the FidelityFX SDK (after F6).
2. `DirectX12SwapChain` creates its swapchain through FidelityFX's frame-interpolation swapchain (`ffxCreateFrameinterpolationSwapchainForHwndDX12`) in place of `CreateSwapChainForHwnd` (`DirectX12SwapChain.cpp:151`).
3. Hand FidelityFX the NVRHI resources and the queue through `getNativeObject`, with D3D12 resource states put back (#154 rule).
4. Pass the camera's near/far/FOV (`PerspectiveCamera.h:88`), and set the reset flag on resize and camera cuts.
5. Checks:
   - the Motion Vector Test with frame gen on
   - Dustlight `--framegen=fsr`
   - the F4 timer for the FG dispatch.

### Phase 4: FSR 3 frame gen on Vulkan
1. `VulkanSwapChain` goes through FidelityFX's replacement swapchain (`ffxReplaceSwapchainForFrameinterpolationVK`). Enable the device extensions it asks for (`VulkanGraphicsContext.h:74-102`).
2. Rework the acquire/present semaphore handling (`VulkanSwapChain.cpp:251`) for the extra presented frames.
3. Run the Vulkan validation layer clean on Dustlight `--framegen=fsr`.

### Phase 5: DLSS frame gen and Reflex via Streamline (needs an RTX 40/50 tester)
1. Premake for Streamline (after F6). Run `slInit` before device creation:
   - D3D12: proxy DXGI factory (`DirectX12GraphicsContext.cpp:119`)
   - Vulkan: Streamline's layer and extensions (`VulkanGraphicsContext.cpp:283`, `:492`).
2. Add the Reflex markers in the frame loop: simulation start/end (`Application.cpp:549`), render submit, and present (`Renderer.cpp:336`).
3. Tag resources: depth, motion, HUD-less, UI colour and alpha. Pass constants each frame.
4. Packaging: ship the `sl.*.dll` and `nvngx_dlssg.dll` files unmodified in `build-release.yml` (the release asset count grows). Add NVIDIA's license notice.

### Phase 6: Showcase and milestone review
1. Dustlight:
   - an F-key frame gen toggle and an FPS readout of real versus presented frames
   - a `--check` mode that confirms frame gen started and presented ≥ 1.8× the real frame count.
2. Write a `docs/frame-generation.md` page.
3. Write the milestone review file and run `pr-writeup`.

## Needs testing on a real GPU
- Phases 3–4: the owner's RX 7900 XTX on DX12 and Vulkan.
- Phase 5: an RTX 40/50 card on DX12 and Vulkan. No Claude session can claim these.

## As built
(added per phase)
