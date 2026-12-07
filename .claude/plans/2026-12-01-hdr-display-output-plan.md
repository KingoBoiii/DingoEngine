**Status**: done — Phases 1 to 4 built and reviewed; awaiting the milestone PR, the owner's real-HDR checks and the merge. The owner accepted every recommendation (O1–O10, D1–D6) on 2026-12-07.

# HDR display output: HDR10 and scRGB swap chains, display-aware tone curves

All three backends present 8-bit SDR only. D3D11 and D3D12 hard-code `DXGI_FORMAT_R8G8B8A8_UNORM` on creation and resize (`DirectX11SwapChain.cpp:107`, `:142`, `:173`; `DirectX12SwapChain.cpp:94`, `:142`, `:183`). Vulkan accepts only `eSrgbNonlinear` 8-bit formats (`VulkanSwapChain.cpp:39-52`), and its fallback takes whatever format the surface lists first (`:57-61`). The engine never asks whether the window's display is in HDR mode, its peak brightness or its SDR white level, and it never sets HDR metadata. The post chain's tone curves end at 1.0 because the target is 8-bit, so a game with HDR lighting, bloom and a bright procedural sky (Dustlight) still clips at SDR white on an HDR monitor, which Windows then shows at the SDR-content brightness. This plan adds opt-in HDR10 and scRGB output on all three backends. With HDR off (the default) every frame stays bit-identical to today.

Suggested branch `feat/hdr-display-output`, one PR with a phases checklist.

## Decisions (owner, 2026-12-07: all recommendations accepted)

- **O1. Which HDR formats.** *Recommend:* both HDR10 (RGB10A2 + ST.2084/Rec.2020) and scRGB (RGBA16F + linear Rec.709). The `Auto` mode prefers HDR10 and falls back to scRGB, then SDR. Why HDR10 first: half the back-buffer bandwidth, it's what the panel receives, it's what independent flip and exclusive fullscreen pass straight through, and Vulkan drivers list it most widely. scRGB covers drivers that list only it. *Alternative:* HDR10 only (one shader path less).
- **O2. Where highlights above paper white come from.** *Recommend:* only the post chain's `Soft`, `ACES` and `Neutral` curves use the headroom. `ToneMapOperator::None`, and any frame where the chain never tone-mapped into the screen, clip at paper white, so a game without the chain looks like its SDR self at paper-white brightness, unless it blends over light above 1.0 (emissive, a tint above 1, additive particles): the RGBA16F composite keeps that value between draws, so the blend comes out brighter than in SDR, still capped at paper white (owner, 2026-12-07: reword, don't clamp). *Alternative:* no clamp, so light above 1.0 in a no-chain 3D pass shows up to the display peak with no curve (harsh specular).
- **O3. What the tone curves become in HDR.** *Recommend:* each curve keeps its SDR shape up to its knee, and only the shoulder stretches to the display peak (Design → "Tone curves in HDR"). Everything under the knee is identical to SDR, so an existing game needs no re-tuning. *Alternatives:* a BT.2390 EETF on linear scene light (the standard, but every curve's look changes); the ACES 1.x RRT+ODT (heavy, and the look changes).
- **O4. Paper white.** *Recommend:* one paper-white value for the 3D scene's 1.0 and for all UI. Its default (`PaperWhiteNits = 0`) is Windows' "SDR content brightness" for that monitor, so the game's UI matches the desktop; where the OS doesn't report it (Linux), 203 nits (BT.2408). A separate UI brightness waits for a later plan. *Alternative:* a fixed 203 nits everywhere.
- **O5. Where the setting lives.** *Recommend:* follow VSync's pattern exactly. `WindowParams::HdrOutput` is the start value (so `ApplicationParams::Window.HdrOutput`), `Window::SetHdrOutput` switches it at runtime, `Settings::Display.HdrOutput` persists it, and the renderer queues the change to the render thread. A read-only `Renderer::GetHdrOutputStatus()` reports what is actually in use. *Rejected:* inside `PostProcessSettings` (it's per scene, while the output is per frame and per display) and inside `GraphicsParams` (that's fixed for the run).
- **O6. Launch flag** `--hdr=off|auto|hdr10|scrgb`, overriding the start value like `--no-vsync`, so the owner can try HDR in any example without code. *Recommend:* yes.
- **O7. Showcase.** *Recommend:* Dustlight's ImGui control panel (`examples/Dustlight/src/ControlPanel.cpp:115`): a mode combo (Off/Auto/HDR10/scRGB), paper-white and peak sliders, and a status line (active mode, the display's reported peak and SDR white). Not persisted, matching the AA combo.
- **O8. ImGui platform windows** (secondary viewports, `ImGuiLayer.cpp:192`) stay SDR. *Recommend:* yes; Windows maps SDR windows to the SDR white level on an HDR desktop anyway.
- **O9. Colour grading (sibling plan) must not depend on the display.** *Recommend:* the parametric grade (white balance, lift, gamma, gain, contrast) runs on scene values before the tone curve, in both modes. The 3D LUT is sampled after the curve, inside the tone-map pass, never in the output transform, and it works in both modes with the LUT delta formula (with `s` the LUT strength, `sdr = ToneMap(x)` and `hdr = ToneMapHdr(x)`):
  - SDR (`Output.y <= 1`): `mix(sdr, lut(sdr), s)`, as the grading plan has it.
  - HDR (`Output.y > 1`): `out = max(hdr + s * (lut(saturate(sdr)) - saturate(sdr)), 0)`. Below the curve's knee `hdr == sdr`, so this equals the SDR result there; above the knee the LUT's shift of the SDR value is added to the stretched shoulder, so highlights keep their headroom. At E = 1 it reduces to the SDR formula.
  - The pass's last stage clamps nothing; the output transform's clamp (`ClampMax`) handles the top.
- **O10. The simulated HDR10 target is RGBA16F.** *Recommend:* simulation draws the output transform's PQ codes into an RGBA16F target, and the tests compare `round(v * 1023)` against the expected 10-bit code. fp16 spacing below 1.0 is at most 1/2048, finer than one 10-bit code. There is no public `TextureFormat::RGB10A2_UNORM`, and no format table changes in Phase 2a.
- Off by default everywhere: no shipped game changes unless it opts in.

## Further decisions (designer's, adopted unless the owner objects)

- **D1. A composite target owned by the renderer, plus an output transform.** In HDR mode the frame draws into an engine-owned RGBA16F + D32 composite instead of the back buffer. Anything that targets "the swap chain" (3D pass, post chain, Renderer2D, DingoUI, ImGui main viewport) reaches the composite through `Renderer::GetSwapChainFramebuffer()`. The composite keeps today's encoding: display-referred sRGB-encoded values, 1.0 = paper white, extended above 1.0 by the sRGB power segment. So UI alpha-blends in exactly the space it does today; only the precision differs (fp16 vs unorm8). `Renderer::EndFrame` then records one fullscreen output transform from the composite into the real back buffer:
  - decode extended sRGB to linear Rec.709 (relative to paper white);
  - HDR10: Rec.709 → Rec.2020 matrix, then nits = linear × PaperWhite, then PQ, then optional 10-bit dither;
  - scRGB: linear × PaperWhite / 80.
  - *Rejected:* drawing straight into a PQ or linear back buffer. Every UI and 2D shader would need an encode, alpha blending in PQ is wrong, and blending in linear changes how anti-aliased text edges look.
- **D2. The composite is created, resized and freed on the main thread** in `Renderer::BeginFrame`, after the `FrameConsumed` wait (render thread parked), not by the swap chain on the render thread. This avoids a dangling texture pointer in the output material when the render thread recreates the chain. NVRHI keeps the old textures alive for in-flight command buffers.
- **D3. HDR curves live in a new include `HdrOutput.glsl`.** `ToneMapping.glsl` stays byte-identical. There is one tone-map shader and one material per target (shared `ToneMapData`, `Output` vec4 appended by the dither plan): `Output.y` is the encoded peak E, and `PostToneMap.glsl` branches `Output.y > 1.0 ? ToneMapHdr(...) : ToneMap(...)`. The branch is uniform, and when E <= 1 it runs the old expression, so SDR output stays bit-identical. There is no `DE_TONEMAP_HDR` define, no `ToneMapHdrData` and no `target.ToneMapHdr` material.
- **D4. Display probing** (DXGI output + DisplayConfig SDR white on Windows; Vulkan surface formats everywhere) runs in `BeginFrame` while the render thread is parked. A change is queued and applied on the render thread after `Present`, exactly like a resize. It reacts one frame late.
- **D5. Dithering at 10 bits.** HDR10's output transform adds triangular-PDF noise of ±1 LSB at 1/1023 in PQ code values, after the encode and before the write. It includes the engine's `<DingoEngine/Dither.glsl>` (registered in `s_EmbeddedShaders` by the dither plan's Phase 1) and has an internal off switch for tests. The noise is static, so there is no frame index. scRGB doesn't dither. The tone-map pass's 8-bit dither step comes from the destination's real format (`GetDitherStep(Ldr's format)`): it is 0 whenever the destination is not 8-bit UNORM, so it never runs into the RGBA16F composite or an RGBA16F `Ldr`.
- **D6. Auto-exposure is unaffected.** It meters and applies before the curve, and the curves are identical under the knee, so the same EV gives the same mid-tones in SDR and HDR. Its `Key` (0.46, encoded units) is not scaled by paper white: the composite is relative to paper white, so metering stays in the same display-referred units. The E maths (decode with `SrgbToLinearExt` before PQ, E ≈ 1.995 for 1000/203 nits, PQ reference points, code 594, the ACES junction) matches the review's recomputation.

---

## Design

### Current code

- **Swap chain base** (`src/DingoEngine/Graphics/SwapChain.h`):
  - `SwapChainParams` (`:14-46`) has handle, size and VSync.
  - `GetCurrentFramebuffer()` is pure virtual (`:81`).
  - `OwnsFramebuffer` (`:86`, impl `VulkanSwapChain.cpp:391-400`).
  - `GetResizeGeneration` (`:92`).
  - `SetVSync` / `SetVSyncFlag` (`:75`, `:78`): render thread only, or main thread while parked.
- **D3D11** (`DirectX11SwapChain.cpp`):
  - created as `IDXGISwapChain1` (`.h:41`) with `FLIP_DISCARD` (`:147`), 2 buffers;
  - resize does waitForIdle + ClearState + GC, then `ResizeBuffers` (`:103-107`);
  - back buffer wrapped as `RGBA8_UNORM` (`:173`);
  - one framebuffer with depth (`:186-195`).
  - The factory is `IDXGIFactory2`, taken from the adapter's parent (`DirectX11GraphicsContext.cpp:93-100`, `.h:22`).
- **D3D12** (`DirectX12SwapChain.cpp`):
  - `IDXGISwapChain3` (`.h:43`), `k_BufferCount` 3 (`.h:41`);
  - resize waits on the fences, then NVRHI idle + GC (`:75-92`) and `ResizeBuffers` (`:94`);
  - wrap (`:183`), framebuffers (`:197-209`).
  - Factory `IDXGIFactory4` (`DirectX12GraphicsContext.h:20`).
- **Vulkan** (`VulkanSwapChain.cpp`):
  - `ChooseSurfaceFormat` (`:34-63`) accepts only `eSrgbNonlinear` and falls back to `available[0]` (`:57-61`);
  - `VkToNvrhiFormat` maps four 8-bit formats only (`:113-124`);
  - `Resize` keeps the chain when the extent and VSync match (`:225-231`, #333);
  - acquire/present recreate on out-of-date or suboptimal (`:271-279`, `:362-370`);
  - `CreateSwapChain` queries the surface on every creation (`:438-440`, `:454-455`) and passes format + colour space (`:491-492`), image usage colour + transferDst + sampled (`:495`);
  - wraps images with `m_SwapChainTextureFormat` (`:514`);
  - `VulkanFramebuffer` takes its render-pass format from the texture (`VulkanFramebuffer.cpp:92`), so 10-bit and 16F formats work as they are.
  - Extensions: required and optional lists in `VulkanGraphicsContext.h:72-103`. There is no `VK_EXT_swapchain_colorspace` and no `VK_EXT_hdr_metadata`.
- **NVRHI**: `R10G10B10A2_UNORM` ↔ `VK_FORMAT_A2B10G10R10_UNORM_PACK32` (`vendor/nvrhi/src/vulkan/vulkan-constants.cpp:64`); `RGBA16_FLOAT` (`:76`); DXGI `R10G10B10A2` (`vendor/nvrhi/src/common/dxgi-format.cpp:54`). There is no BGR 10-bit format, so on Vulkan only `A2B10G10R10` is usable.
- **Renderer frame and threading** (`Renderer.cpp`):
  - pending changes taken and applied at `:91-118`;
  - `BeginFrame` waits for `FrameConsumed`, then applies a pending change and acquires while the render thread is parked, when no image was acquired (`:196-227`);
  - `EndFrame` closes the list (`:263-274`);
  - the render thread runs `Execute` → `Present` (`:332-337`), then applies queued resize/VSync (`:344-351`), then acquires (`:353`);
  - `GetCurrentTarget` (`:415-420`), `GetSwapChainFramebuffer` (`:688-692`), `IsSwapChainFramebuffer` (`:694-697`), `GetSwapChainResizeGeneration` (`:699-702`).
  - Frame order in `Application.cpp`: `BeginFrame` (`:570`), layers (`:597-601`), DingoUI (`:606`), ImGui main viewport (`:611-630`, through `ImGuiLayer.cpp:120`), `EndFrame` (`:634`).
  - Swap chain created at `Application.cpp:244-249`; VSync callback seam at `:229-233`.
- **Things keyed on the swap-chain framebuffer**:
  - `NvrhiPipeline::Initialize` re-resolves a swap-chain pipeline to `Renderer::GetSwapChainFramebuffer()` (`NvrhiPipeline.cpp:112-115`);
  - `Material` evicts its pipeline cache on a generation change (`Material.cpp:376-381`);
  - the ImGui cache is per swap chain, per image index and per generation (`ImGuiRenderer.cpp:448-470`), and it targets `swapchain->GetCurrentFramebuffer()` (`:365`, `:467`);
  - Renderer2D (`Renderer2D.cpp:238`) and DingoUI (`DingoUIContext.cpp:656`, `:828`) resolve to `Renderer::GetSwapChainFramebuffer()`.
- **Post chain** (`PostProcess.cpp`):
  - `ToneMapData` UBO (`:23-27`), mirrored in `PostToneMap.glsl:14-18`; the dither, auto-exposure and grading plans append to it (`Tone`, `Bloom`, `Output`, `Exposure`, grade vec4s), and this plan fills `Output.y`;
  - tone-map shader and per-target material made at `:727-742`;
  - AA-only takes the swap chain as `RGBA8_UNORM` (`:813-830`);
  - FXAA's `Ldr` is always RGBA8 (`:531-541`, bytes at `:516`);
  - `End` switches the bloom slot (`:1047-1051`), writes `toneData` (`:1053-1064`) and draws into `Ldr` or the caller (`:1065-1070`);
  - the depth restore treats a null caller as the swap chain (`:1095`).
  - FXAA luma is an unclamped `dot` (`PostFxaa.glsl:43-46`) with a relative threshold (`:72`), so values above 1 still find edges.
- **Colour encoding**: the engine is display-referred. Lit writes sRGB-encoded values directly; PBR and the sky light linearly and re-encode with `LinearToSrgb` (`Brdf.glsl:41-47`, `Renderer3D_Pbr.glsl:244`, `Skybox.glsl:137`) before fog and post. The curves in `ToneMapping.glsl:19-70` work on these encoded values: `Soft` knee 0.8 and white 4 are encoded values.
- **Settings**: keys with defaults (`Settings.cpp:144` writes `vsync`, `:183` reads it with a default), so new keys need no format-version bump (`k_FormatVersion` `:15`). `Window::SetVSync` → callback (`Window.cpp:201-208`); `WindowParams::VSync` (`Window.h:26`); `DisplaySettings` (`Settings.h:17-23`).
- **Tests**: `ToneMappingTests.cpp:11-26` compiles the engine's GLSL include as C++ over GLM (the model for the HDR maths). The test app includes engine `src/` headers (`test/premake5.lua:14-20`; `AntiAliasingTest.cpp:3-5`).

### Gaps found

1. No display query exists. Nothing reads `IDXGIOutput6::GetDesc1` (HDR on/off, `MaxLuminance`, `MinLuminance`, `MaxFullFrameLuminance`) or the SDR white level (`DisplayConfigGetDeviceInfo`, `DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL`). Vulkan has no luminance query at all; on Windows the DXGI probe serves all three backends.
2. The DXGI factories in both contexts go stale after an HDR toggle or display change: `IDXGIFactory1::IsCurrent()` becomes false and old outputs report old colour spaces. The probe needs its own factory, recreated when it isn't current.
3. The swap chains have no colour-space call. D3D needs `IDXGISwapChain3::CheckColorSpaceSupport` + `SetColorSpace1` (D3D11 only holds `IDXGISwapChain1`, `.h:41`) and `IDXGISwapChain4::SetHDRMetaData`. Vulkan needs `VK_EXT_swapchain_colorspace` (instance) before the driver lists HDR colour spaces, and `VK_EXT_hdr_metadata` (device) for `vkSetHdrMetadataEXT`.
4. Vulkan's fallback `available[0]` (`VulkanSwapChain.cpp:57-61`) could pick an HDR entry once the colour-space extension is on. It must take the first `eSrgbNonlinear` entry instead.
5. `Resize`'s keep-chain test (`:225-231`) compares only extent and VSync, so a wanted format change would be skipped.
6. `NvrhiPipeline`'s `m_TargetsSwapChain` (`NvrhiPipeline.cpp:112-115`) re-resolves any swap-chain pipeline to `GetSwapChainFramebuffer()`. Once that returns the composite, a pipeline built for the back buffer (the output transform) would rebuild against the wrong format.
7. ImGui's main viewport draws into `swapchain->GetCurrentFramebuffer()` (`ImGuiRenderer.cpp:365`, `:467`), which bypasses the renderer, so it would skip the composite.
8. AA-only assumes the swap chain is RGBA8 (`PostProcess.cpp:813-820`). FXAA's `Ldr` is always RGBA8 (`:539`), which would clamp HDR at 1.0.
9. `Renderer::GetSwapChainResizeGeneration` (`Renderer.cpp:699-702`) doesn't change when the composite appears or disappears, so `Material` caches (`Material.cpp:376`) would keep pipelines built for the old target.

### Public API

`include/DingoEngine/Windowing/DisplayMode.h`, appended (Windowing layer, beside `WindowMode`; `ToString` in `DisplayMode.cpp:12` style):

```cpp
enum class HdrOutputMode : uint8_t { Off, Auto, HDR10, ScRGB };
const char* ToString(HdrOutputMode mode);
struct HdrOutputSettings {
    HdrOutputMode Mode = HdrOutputMode::Off;
    float PaperWhiteNits = 0.0f;  // 0 = the OS's SDR white for that display, else 203; clamped 80..PeakNits
    float PeakNits = 0.0f;        // 0 = the display's reported peak, else 1000; clamped PaperWhite..10000
    bool operator==(const HdrOutputSettings&) const = default;
};
```

- `WindowParams::HdrOutput` + `SetHdrOutput` (`Window.h:20-60`).
- `Window::SetHdrOutput(const HdrOutputSettings&)` and `GetHdrOutput()` (the request), with a callback seam like `SetVSyncCallback` (`Window.h:177`).
- `DisplaySettings::HdrOutput` (`Settings.h:17-23`), keys `hdr`, `hdrPaperWhite`, `hdrPeak`.
- New `include/DingoEngine/Graphics/HdrOutput.h`:
  ```cpp
  struct HdrOutputStatus {
      HdrOutputMode Active;        // Off / HDR10 / ScRGB
      bool DisplayHdr;
      float DisplayPeakNits;       // 0 = unknown
      float DisplaySdrWhiteNits;   // 0 = unknown
      float PeakNits;              // in use
      float PaperWhiteNits;        // in use
  };
  ```
  Read it through `Renderer::GetHdrOutputStatus()`, from the main thread; it is updated at `BeginFrame`.
- No new `TextureFormat`: the HDR10 simulation uses RGBA16F (O10).
- Internal only:
  - `Internal::HdrOutputAccess` (`src/DingoEngine/Graphics/HdrOutputAccess.h`): `Simulate(std::optional<HdrSimulation>)` and `SetDither(bool)`, for tests;
  - `RendererBackend::QueueHdrOutput`, `GetSwapChainBackBuffer()`, `IsHdrComposite(const Framebuffer*)`;
  - `RendererBackend::GetSwapChainColorFormat()`, which the dither plan adds (`Caller` is null for the swap chain, `PostProcess.cpp:813-816`); this plan extends it to return RGBA16F while the composite exists.

### Tone curves in HDR (O3)

Everything happens in the composite's encoded space. Let `P = Peak/PaperWhite` (linear, ≥ 1) and `E = LinearToSrgbExt(P)` (≥ 1). For 1000/203 nits, E ≈ 1.995. SDR is the special case E = 1, but the SDR shader keeps its own unchanged code (D3).

| Operator | HDR variant (`HdrOutput.glsl`) |
|---|---|
| `None` | clip at 1.0 (O2) |
| `Soft` | `ToneMapSoft`'s formula with the target 1.0 replaced by E: `headroom = E - knee`, `w = max(max(white - knee, 1e-4) / headroom, 1.0)`. The `max(…, 1)` stops a white point below E from brightening. Identical under `Knee`; reaches E at `max(WhitePoint, E)`. |
| `Neutral` | Khronos PBR Neutral with 1.0 replaced by E: `d = E - startCompression`, `newPeak = E - d²/(peak + d - startCompression)`, same toe offset and desaturation. Identical below 0.76. |
| `ACES` | Narkowicz per channel up to the junction x_J ≈ 0.98236 (output 0.8, slope s ≈ 0.21863), then per channel `0.8 + (E - 0.8)·t/(1 + t)` with `t = s(x - x_J)/(E - 0.8)`. C1 at the junction; identical below it. Both constants are `const` in the GLSL and checked by doctest. |

Exposure (`2^EV`), bloom and auto-exposure all apply before the curve and are unchanged. The output transform clamps the composite to `ClampMax`. `ClampMax` = E when the HDR tone map with `Soft`, `ACES` or `Neutral` drew into the composite this frame (a per-frame flag set in `PostProcessStack::End`), else 1.0 (O2).

### Maths (all in `src/DingoEngine/Graphics/Shaders/HdrOutput.glsl`, GLM-compatible subset)

- **`SrgbToLinearExt` / `LinearToSrgbExt`**: `Brdf.glsl:33-47`'s curves without the upper clamp (they already have none above 1, but are re-declared here so the include is self-contained). They are `max(c, 0)`-guarded.
- **Rec.709 → Rec.2020** (BT.2087), rows:
  - (0.627404, 0.329283, 0.043313)
  - (0.069097, 0.919540, 0.011362)
  - (0.016391, 0.088013, 0.895595)
  - Write it so GLSL's column-major `mat3` constructor gives these rows: build it from `transpose(...)` or from explicit columns. The doctest catches a transpose.
- **PQ**: m1 = 2610/16384, m2 = 2523/32, c1 = 3424/4096, c2 = 2413/128, c3 = 2392/128. `PQ(Y = nits/10000) = ((c1 + c2·Y^m1)/(1 + c3·Y^m1))^m2`. Reference points: 0 → 7.3e-7, 100 → 0.5081, 203 → 0.5807 (10-bit code 594), 1000 → 0.7517, 10000 → 1.0.
- **scRGB**: `linear709 · PaperWhite / 80` (203 nits → 2.5375 for encoded 1.0).
- **C++ helpers** (no GPU) in `src/DingoEngine/Graphics/HdrOutputMath.h`, namespace `Internal`:
  - `ResolveHdrNits(settings, displayInfo) -> {peak, paperWhite}`: 0 → the OS value → 1000 / 203; paper white clamped to [80, peak]; peak to [paper white, 10000]; non-finite input → default.
  - `EncodedPeak(peak, paperWhite)`.
  - `ChooseHdrOutput(mode, displayHdrOn, hasHdr10, hasScRgb) -> {Sdr, Hdr10, ScRgb}`:
    - `Off` → Sdr.
    - `Auto` or explicit on an SDR display (`displayHdrOn` false) → Sdr, logged once at info.
    - `Auto` → Hdr10, else ScRgb, else Sdr.
    - `HDR10` → Hdr10, else ScRgb, else Sdr (warn once). `ScRGB` likewise in mirror order.

### Display detection, display changes and the OS toggle

- **`Internal::DisplayHdrProbe`** (new, Graphics-private: `src/DingoEngine/Graphics/DisplayHdrProbe.h`, `DisplayHdrProbe_Windows.cpp`, `DisplayHdrProbe_Linux.cpp`; premake filters by system). `Probe(GLFWwindow*) -> DisplayHdrInfo {bool Known, bool HdrOn, float Peak, Min, FullFrame, SdrWhite}`.
  - **Windows:**
    1. Find the window's monitor with `MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)`.
    2. Walk the probe's own `CreateDXGIFactory1` → `EnumAdapters1` → `EnumOutputs`, and match `DXGI_OUTPUT_DESC::Monitor`. All adapters, since hybrid laptops wire outputs to the iGPU.
    3. Query `IDXGIOutput6::GetDesc1`. `HdrOn = ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020`; the luminance fields come from the same desc.
    4. SDR white: `GetMonitorInfoW` device name → `QueryDisplayConfig` path whose source `viewGdiDeviceName` matches → `DisplayConfigGetDeviceInfo(DISPLAYCONFIG_SDR_WHITE_LEVEL)` → `SDRWhiteLevel · 80 / 1000`.
    5. No `IDXGIOutput6` (pre-1709) → `Known` false → Sdr.
  - **Linux:** `Known` false and no luminance (Wayland colour management isn't reachable through GLFW X11). Whether HDR is on is inferred from the surface's formats.
  - `Changed(hwnd)` is cheap: the monitor handle differs from last time, or the probe factory's `IsCurrent()` is false (then recreate the factory and re-probe).
- **Polling:** `Renderer::BeginFrame` polls after the `s_Data->Mutex` scope (`Renderer.cpp:200-213`) closes, never inside it, with the render thread parked after the `FrameConsumed` wait (`:202`). It calls `Changed` every frame while the request isn't `Off` (two Win32 calls). On a change, it re-probes and sets `HasPendingHdr` with the new display info. `SyncHdrComposite` stays after the acquire (`:217-221`).
- **Applying:** `ApplySwapChainChange` (`:108-121`) carries the HDR request, so a resize and an HDR change in the same frame go through one recreation (two in a row is the #333 crash pattern). The render thread applies it at `:344-351`. It recreates the chain only if `ChooseHdrOutput` gives a different format; otherwise it just updates the metadata.
- **Vulkan driver hints:** a Vulkan out-of-date or suboptimal result already recreates (`:271-279`, `:362-370`). `CreateSwapChain` re-runs the choice from fresh surface formats plus the last probe, so a driver that reports the toggle corrects itself.
- **Vulkan on Windows:** "display HDR on" comes from the DXGI probe, because some drivers list HDR colour spaces even with Windows HDR off. "Can present it" comes from the surface formats.
- **Linux:** "HDR on" = the surface lists `eHdr10St2084EXT` or `eExtendedSrgbLinearEXT`.

### Backends

- **D3D11 and D3D12:**
  - Format table: Sdr → `R8G8B8A8_UNORM` + `G22_NONE_P709`; Hdr10 → `R10G10B10A2_UNORM` + `G2084_NONE_P2020`; ScRgb → `R16G16B16A16_FLOAT` + `G10_NONE_P709`.
  - Creation (`:142` in both files) and `ResizeBuffers` (D3D11 `:107`, D3D12 `:94`) use the chosen format.
  - After every create or resize: `CheckColorSpaceSupport` must return `DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT`, else go back to Sdr (resize again with RGBA8). Then `SetColorSpace1`. Always set G22 explicitly when going back to SDR.
  - The NVRHI wrap (`:173`, `:183`) uses the matching `nvrhi::Format`.
  - D3D11: QI `IDXGISwapChain3` / `IDXGISwapChain4` from `m_SwapChain` (`.h:41`). D3D12: QI `IDXGISwapChain4` from `m_SwapChain`.
  - A format change goes through the existing idle / ClearState / GC / `ResizeBuffers` path (D3D11 `:96-117`, D3D12 `:73-103`) and bumps `m_ResizeGeneration`.
  - Metadata: `SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, …)` with Rec.2020 primaries and D65 white (×50000), `MaxMasteringLuminance` = peak ×10000 (both mastering values are in 0.0001-nit units), `MinMasteringLuminance` = display min ×10000, `MaxContentLightLevel` = peak (the curve guarantees the output stays at or below it), `MaxFrameAverageLightLevel` = min(full-frame, peak). Sent on create and when the nits change. `TYPE_NONE` in SDR.
- **Vulkan:**
  - Add `VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME` to the optional instance list (`VulkanGraphicsContext.h:87-91`) and `VK_EXT_HDR_METADATA_EXTENSION_NAME` to the optional device list (`:95-103`). Store whether each got enabled.
  - `ChooseSurfaceFormat(available, wanted)` (`VulkanSwapChain.cpp:34-63`):
    - Sdr: today's loop, unchanged.
    - Hdr10: `{eA2B10G10R10UnormPack32, eHdr10St2084EXT}`.
    - ScRgb: `{eR16G16B16A16Sfloat, eExtendedSrgbLinearEXT}`.
    - Missing pair → `ChooseHdrOutput`'s next option.
    - The fallback picks the first `eSrgbNonlinear` entry (gap 4).
    - Without the instance extension, HDR is never chosen.
  - `VkToNvrhiFormat` (`:113-124`) gains the two formats.
  - `m_SwapChainOutput` is stored beside `m_SwapChainVSync` (`.h:53`). `Resize`'s keep-chain test (`:225`) also requires `m_SwapChainOutput == wanted`.
  - New `SetHdrRequest(mode, displayInfo)` recreates like `SetVSync` (`:236-244`).
  - After `createSwapchainKHR` (`:505`) and on a nits change: `vkSetHdrMetadataEXT` through the dynamic dispatcher, only when the extension is on, `VkHdrMetadataEXT` in nits with 0..1 chromaticities.
  - Check `surfaceCaps.supportedUsageFlags` for the image usages (`:495`) on HDR formats. If sampled or transferDst is missing, drop those bits. The output pass only renders into the image.
- **Swap chain base** (`SwapChain.h`):
  - `SwapChainParams::HdrOutput` (default `Off`, so ImGui viewports stay SDR, O8);
  - `virtual HdrOutputFormat GetOutputFormat() const` (Sdr by default);
  - `virtual void SetHdrRequest(HdrOutputMode, const DisplayHdrInfo&)` and `virtual void SetHdrMetadata(float peak, float min, float fullFrame)` (both no-ops by default);
  - `GetCurrentFramebuffer()` stays "the back buffer". The composite is the renderer's (D2).

### Renderer seam (Graphics layer)

- **`RendererData`:**
  - `HdrComposite` (Framebuffer*, RGBA16F + D32, debug name "HDR composite");
  - `HdrOutputGeneration` (a counter);
  - `HdrStatus`;
  - the pending HDR request and display info (beside `PendingVSync`, `Renderer.cpp:~80-101`);
  - `HdrHeadroomUsedThisFrame`, reset to false in `BeginFrame` and set by `PostProcessStack::End`.
- **`BeginFrame`** (`:196-227`), after the optional acquire at `:217-221` and before `Begin()` at `:224`, calls `SyncHdrComposite()`:
  - Wanted = the swap chain's `GetOutputFormat() != Sdr`, or the simulation is on.
  - Create when missing.
  - `Resize` in place when the back buffer's size changed (the id is kept).
  - Delete when SDR.
  - Bump `HdrOutputGeneration` on create and delete.
  - Refresh `HdrStatus` from the swap chain and the nits.
- **Generation:** `GetSwapChainResizeGeneration` (`:699-702`) returns `swapGen + HdrOutputGeneration`, which is monotonic.
- **Redirects:**
  - `GetCurrentTarget` (`:415-420`) and `GetSwapChainFramebuffer` (`:688-692`) return the composite when it exists.
  - `IsSwapChainFramebuffer` (`:694-697`) is true for the composite too.
  - New `RendererBackend::GetSwapChainBackBuffer()` = `SwapChain->GetCurrentFramebuffer()`.
  - `GetSwapChainColorFormat()` (added by the dither plan) is extended: `RGBA16F` with the composite, else `RGBA8_UNORM`.
- **`NvrhiPipeline`** (`NvrhiPipeline.cpp:112-115`, `.h:38`): `bool m_TargetsSwapChain` → `enum class SwapChainTarget : uint8_t { None, Draw, BackBuffer }`. Set it by comparing against the composite (Draw) or `OwnsFramebuffer` (BackBuffer). Re-resolve with the matching getter. In SDR, Draw and BackBuffer resolve to the same object.
- **ImGui main viewport:** `ImGuiLayer.cpp:120` passes the main swap chain; `RenderToSwapchain` (`ImGuiRenderer.cpp:359-366`) and `GetOrCreatePipeline` (`:448-470`) target `Renderer::GetSwapChainFramebuffer()` when `swapchain == RendererBackend::GetSwapChain()`. The cache key adds `Renderer::GetSwapChainResizeGeneration()` in place of the swap chain's own for the main window. Platform windows are unchanged.
- **Output transform** in `Renderer::EndFrame` (`:263-266`), before `GpuTimers.EndFrame`: if not skipped and the composite exists, run `Internal::HdrOutputPass::Record()` (new `src/DingoEngine/Graphics/HdrOutputPass.{h,cpp}`):
  - GPU timer `HDR output`.
  - `FullscreenShader("HdrOutput", "HdrOutput.glsl", {DE_HDR_OUTPUT_PQ | DE_HDR_OUTPUT_SCRGB})`, created lazily, one material per format.
  - Slot 0 = the composite's attachment 0 with the point sampler. Re-`SetTexture` when `HdrOutputGeneration` changes.
  - UBO `HdrOutputData { vec4 Nits; }`: x = paper white, y = peak, z = `ClampMax`, w = dither amplitude (0 or 1/1023). The noise is the static `<DingoEngine/Dither.glsl>` pattern, so there is no frame index. Written with `SetUniformIfChanged`; the material path re-uploads each frame (volatile rule).
  - `DrawFullscreen(material, backBuffer)` with no viewport, so every back-buffer pixel is written and no clear is needed.
  - Under simulation it draws into `SimulatedBackBuffer` (RGBA16F, window-sized; the HDR10 simulation stores the PQ code as a float, so a test reads `round(v * 1023)`), then a `DE_HDR_OUTPUT_PREVIEW` copy of `min(c, 1)` into the real SDR back buffer.
- **Vulkan back-buffer depth:** in HDR mode the back buffers' own D32 goes unused. Optional step: create back-buffer framebuffers with `SetEnableDepth(false)` while HDR is active (`VulkanSwapChain.cpp:535-538`, D3D `:188-191` / `:202-205`), saving about 3 × 33 MB at 4K. Do it only if `VulkanFramebuffer::CreateRenderPass` handles no depth cleanly; otherwise list it under Limits.

### Post chain changes (`PostProcess.cpp`)

- **`End`**, at `:1053`: `hdrOut = RendererBackend::IsHdrComposite(data.Caller ? data.Caller : Renderer::GetSwapChainFramebuffer())`.
  - The same shader and the same per-target material serve both modes (D3). `End` writes `Output.y = hdrOut ? E : 0` into the shared `ToneMapData`; the shader's uniform branch picks `ToneMapHdr` when `Output.y > 1.0`, else the old `ToneMap` expression.
  - The LUT stage uses the delta formula in O9 when `Output.y > 1.0`.
  - When `hdrOut`, `Output.x` (the 8-bit dither amplitude) is 0, because the destination is not 8-bit UNORM (D5).
  - Set the renderer's `HdrHeadroomUsedThisFrame` when the operator isn't `None`.
  - The bloom-slot switch at `:1047-1051`, the LUT slot and the exposure-buffer re-point stay per target, with no second material to keep in sync.
- **FXAA:** `EnsureLdr` (`:531-541`) takes a format: RGBA16F when `hdrOut`; a mismatch recreates `Ldr`. `TargetBytes` (`:516`) uses `Ldr`'s real format, and the dither step is `GetDitherStep(Ldr's format)`. The FXAA shader is unchanged (gap 8 note).
- **AA-only** (`:813-820`): when `data.Caller` is null, `format = RendererBackend::GetSwapChainColorFormat()`. Fix the comment.
- **Pass order** (shared with the sibling plans): tone-map pass (scene + bloom, exposure, grade, curve, LUT, 8-bit dither, write); FXAA reads `Ldr`; UI draws into the composite; the output transform does clamp, decode, PQ, 1/1023 dither.

### Invariants

- **SDR is bit-identical** when the request is `Off`, or the display or backend gives Sdr:
  - no composite;
  - `GetSwapChainFramebuffer()` is the back buffer;
  - no output pass;
  - the swap-chain format and colour space are today's (D3D RGBA8 + G22; Vulkan `ChooseSurfaceFormat`'s unchanged SDR loop);
  - `PostToneMap.glsl` with `Output.y <= 1` runs the old tone-map expression through a uniform branch, so its output is bit-identical;
  - `ToneMapping.glsl` is byte-identical;
  - `Ldr` is RGBA8;
  - `NvrhiPipeline` resolves to the same framebuffer;
  - the generation sum is unchanged, since `HdrOutputGeneration` stays 0.
  - The only Sdr-path differences: Vulkan enables one more optional instance extension (which adds entries to the surface-format list the SDR loop filters out), and `Settings` saves three new keys.
- **Threading:**
  - Swap chains are recreated (format or colour space) only on the render thread after `Present` (`Renderer.cpp:344-351`), or on the main thread while that thread is parked (`:217-221`).
  - `SetHDRMetaData` and `vkSetHdrMetadataEXT` run on those same threads.
  - Probing, the composite's lifetime and the output material run on the main thread in `BeginFrame` / `EndFrame`.
  - Never call any swap-chain method from the main thread while the render thread runs (rendering rule).
- The Vulkan acquire wait stays queued just before `Execute` (`:407`). The output pass is part of the frame's command list, so it needs no extra wait.
- **Resource states:** the composite is an ordinary engine framebuffer (RenderTarget ↔ ShaderResource through NVRHI tracking). The back buffer keeps `initialState = Present` + `keepInitialState` (`:516-518`, D3D `:174-175` / `:184-185`).
- **Binding layouts:** `HdrOutput.glsl` slot 0 = UBO, 1 = texture, 2 = sampler (FullscreenShader convention). `PostToneMap` is unchanged by this plan: it only reads `Output.y` from the shared UBO.
- **Shaders:** `HdrOutput.glsl` (the pass), the `HdrOutput.glsl` include (under `DingoEngine/`) and the `DE_HDR_OUTPUT_*` defines are registered in `s_EmbeddedShaders` (`EngineShaders.cpp`); `<DingoEngine/Dither.glsl>` is already registered by the dither plan. No compile-option change for the post chain, so no `k_ShaderCacheFormatVersion` bump.
- **Layers:** Windowing (1) holds `HdrOutputSettings`, Graphics (2) reads it, Runtime (7) shows it in F4, ImGui (6) calls a Graphics getter. All of these are downward includes. Nothing goes into `layer-exceptions.txt`.

### D3D11 / D3D12 / Vulkan differences

| | D3D11 | D3D12 | Vulkan |
|---|---|---|---|
| HDR10 format | `R10G10B10A2_UNORM` + `G2084_NONE_P2020` | same | `A2B10G10R10_UNORM_PACK32` + `HDR10_ST2084_EXT` |
| scRGB | `R16G16B16A16_FLOAT` + `G10_NONE_P709` | same | `R16G16B16A16_SFLOAT` + `EXTENDED_SRGB_LINEAR_EXT` |
| Support check | `CheckColorSpaceSupport` after `ResizeBuffers` | same | the pair is listed by `getSurfaceFormatsKHR` (needs `VK_EXT_swapchain_colorspace`) |
| Format change | `ResizeBuffers` + `SetColorSpace1` (after idle + ClearState + GC) | `ResizeBuffers` + `SetColorSpace1` (after fences + idle + GC) | recreate the swap chain |
| Metadata | `IDXGISwapChain4::SetHDRMetaData` | same | `vkSetHdrMetadataEXT` (optional extension) |
| Display HDR on / luminance | DXGI probe | DXGI probe | DXGI probe on Windows; surface formats only on Linux (no luminance) |
| Change trigger | probe poll | probe poll | probe poll + out-of-date / suboptimal recreation |

### Linux and Wayland

- The engine runs GLFW on X11 or XWayland (`docs/getting-started.md:21`; native Wayland is L27, not planned). Mesa's X11 WSI lists only `SRGB_NONLINEAR`, so `Auto` ends at Sdr with one info line. That is correct behaviour, not a failure.
- gamescope (SteamOS, Steam Deck OLED) lists HDR10 colour spaces to X11 clients through its WSI layer, so the generic surface-format path should work there. It is untested and goes under Limits.
- A future native-Wayland build gets HDR through the same path wherever Mesa and the compositor implement the Wayland colour-management protocol.
- Linux never gets a luminance or SDR-white query, so it uses 1000 / 203 unless the player sets them.
- **CI and cloud sessions (llvmpipe, no HDR surface):** the doctests cover all the maths and the choice logic. `--test=hdr` runs the simulated path: composite → output transform into an offscreen RGBA16F target → `ReadPixels`.

---

## Phases

One phase per session; each ends with a fresh review agent, docs and a check.

### Phase 1: Maths and pure logic (Sonnet, medium)

1. Create the `src/DingoEngine/Graphics/Shaders/HdrOutput.glsl` include, written in the subset `ToneMappingTests.cpp:11-26`'s shim compiles (add shim overloads as needed):
   - `SrgbToLinearExt`, `LinearToSrgbExt`;
   - `Rec709ToRec2020`, `Rec2020ToRec709`;
   - `PqEncode` and `PqDecode` (both work on nits/10000);
   - `ToneMapHdr(color, op, knee, white, encodedPeak)`, with `ToneMapSoftHdr`, `ToneMapNeutralHdr`, `ToneMapAcesHdr` and the constants `k_AcesJunction` and `k_AcesJunctionSlope`.
   - Register it as an engine include in `EngineShaders.cpp`.
2. `src/DingoEngine/Graphics/HdrOutputMath.h`: `HdrOutputFormat {Sdr, Hdr10, ScRgb}`, `DisplayHdrInfo`, `ResolveHdrNits`, `EncodedPeak`, `ChooseHdrOutput` (header-only, no device).
3. `HdrOutputMode`, `HdrOutputSettings` and `ToString` in `DisplayMode.h` / `DisplayMode.cpp` (needed by step 2), with `///` docs.
4. Doctest `test/UnitTests/src/HdrOutputTests.cpp` (the list under Tests).
5. Doxygen clean.

### Phase 2a: Composite, output transform, simulation (Opus, high: renderer seam)

1. Renderer seam: `RendererData` fields, `SyncHdrComposite` in `BeginFrame`, the generation sum, the redirects, `RendererBackend` getters (`RendererBackend.h:20-26`) and the `GetSwapChainColorFormat()` extension.
2. `NvrhiPipeline` `SwapChainTarget` (gap 6).
3. ImGui main-viewport target and cache key (gap 7).
4. `HdrOutputPass` + `HdrOutput.glsl` pass shader (PQ / scRGB / preview variants, 10-bit dither through `<DingoEngine/Dither.glsl>`); recorded from `EndFrame`; GPU timer.
5. `Internal::HdrOutputAccess::Simulate` / `SetDither` and the RGBA16F simulated back buffer.
6. `HdrOutputTest` (`--test=hdr`), registered in `TestLayer.cpp:89`'s list, with tests 1, 2, 3, 5 and 6.

### Phase 2b: Post chain and F4 (Opus, high: shader maths and bindings)

1. Post chain: `Output.y` = E, the uniform branch in `PostToneMap.glsl`, the `Ldr` format, the AA-only format, the headroom flag (gap 8).
2. The LUT delta formula (O9) and the identity-LUT and inverted-LUT tests, once the grading plan's LUT slot exists; check the grading plan's as-built order (grade before the curve, LUT after it, X3).
3. Gate the 8-bit dither on the destination's real format (D5): `Output.x` is 0 when `Ldr` or the target is RGBA16F.
4. F4 rows in `ImGuiDebugPanels.cpp` near `:520`: active mode, peak, paper white, display peak and SDR white, composite MB.
5. Tests 4 and 7 in `HdrOutputTest`.

### Phase 3a: Public API and Vulkan (Opus, high: swap chain + threading)

1. `WindowParams::HdrOutput`, `Window::SetHdrOutput` / `GetHdrOutput`, the callback via `WindowAccess` (`WindowAccess.h:17-18` pattern). `Settings` Capture/Apply/ToWindowParams/Save/Load (`Settings.cpp:65`, `:110`, `:131`, `:144`, `:183`).
2. `Renderer::QueueHdrOutput` (`:299-307` pattern), `SwapChainChange` gaining `HasHdr` / `Hdr` + display info (`:80-118`), `ApplySwapChainChange` (`:108-121`) applying a resize and the HDR request in one recreation, and the render-thread apply.
3. The `--hdr=` flag at `Application.cpp:229-248` (O6), and `SwapChainParams::HdrOutput` at `:244`.
4. `Renderer::GetHdrOutputStatus()` + `include/DingoEngine/Graphics/HdrOutput.h`.
5. Vulkan: the extensions, `ChooseSurfaceFormat` (gap 4), `VkToNvrhiFormat`, the keep-chain condition (gap 5), `SetHdrRequest`, metadata, the usage-flag check.
6. `DisplayHdrProbe` interface + Linux stub; the `BeginFrame` poll.
7. Linux check: `--test=hdr` and `--hdr=auto` fall back to SDR cleanly on llvmpipe.

### Phase 3b: Windows display probe, D3D11 and D3D12 (Opus, high)

1. `DisplayHdrProbe_Windows.cpp` (gap 1 and gap 2; links `dxgi.lib`, plus `user32` for DisplayConfig, which is already linked).
2. D3D11 and D3D12 format, colour space and metadata (gap 3), on creation and in `ResizeBuffers`, with the generation bump.
3. Vulkan on Windows uses the probe as its "display HDR on" input.
4. MSVC syntax via `lint.yml`. The cloud can't build this code, so every runtime result is the owner's.

### Phase 4: Showcase, docs, milestone review (Sonnet, medium)

1. The Dustlight panel (O7), plus a `--check` row: under `--hdr=auto` on a non-HDR device, `GetHdrOutputStatus().Active == Off` with no errors.
2. Docs (below), the `.claude/reference/rendering.md` section, and the milestone review file.

## Tests

**Unit (doctest, `HdrOutputTests.cpp`, the GLSL compiled as C++):**

- **PQ:** the reference points above within 1e-4; `PqDecode(PqEncode(x)) ≈ x` over 0..10000; strictly increasing.
- **Matrix:** white (1,1,1) maps to itself within 1e-5; pure red gives (0.6274, 0.0691, 0.0164), which catches a transposed `mat3`; `Rec2020ToRec709 ∘ Rec709ToRec2020` = identity.
- **Extended sRGB:** round trip over 0..8; `LinearToSrgbExt(4.92611) ≈ 1.9951`; `EncodedPeak(1000, 203) ≈ 1.995`.
- **Curves:**
  - `ToneMapSoftHdr` equals `ToneMapSoft` exactly for peak ≤ knee, and within 1e-6 when E = 1;
  - `ToneMapNeutralHdr` equals `ToneMapNeutral` below 0.76;
  - `ToneMapAcesHdr` equals `ToneMapACES` below x_J, with `ToneMapACES(k_AcesJunction) ≈ 0.8` and a finite-difference slope ≈ `k_AcesJunctionSlope`;
  - every operator is monotonic, ≤ E, C1 at its junction (left and right difference quotients within 1e-3);
  - `None` clips at 1;
  - NaN and Inf input → finite.
- **Choice:** `ChooseHdrOutput` over the full table (5 modes × display on/off × hdr10/scrgb availability).
- **Nits:** `ResolveHdrNits` defaults, clamps and NaN handling.
- **Settings:** a save with the three keys round-trips; an old save without them loads `Off` / 0 / 0 (in `SaveDataTests.cpp` if Settings parsing is testable there, else in the test app's settings case).

**Test app, `HdrOutputTest` (`--test=hdr`), Linux llvmpipe in the cloud:**

1. **Off:** `GetSwapChainFramebuffer()` is `RendererBackend::GetSwapChainBackBuffer()`; no composite exists; F4 statistics show no output pass.
2. **Simulate HDR10** (paper white 203, peak 1000, dither off). Draw Renderer2D patches into the screen, then read back `SimulatedBackBuffer` (RGBA16F; the test compares `round(v * 1023)`). Expected codes come from the same formulas, ±1 LSB:
   - white 1.0 → code 594 on all three channels;
   - grey 0.5 → `PQ(SrgbToLinear(0.5) · 203)`;
   - red (1, 0, 0) → the Rec.2020 components.
3. **No-chain clamp (O2):** a quad of 2.0 drawn without the chain reads the same as white.
4. **Post chain `Soft` on a scene patch of 3.0:** reads `PQ(nits(ToneMapSoftHdr(3.0)))`, above code 594 and at most PQ(1000). The same patch with `None` reads 594.
5. **Simulate scRGB:** white → 2.5375 within fp16 rounding.
6. **Toggles:** Off → HDR10 → scRGB → Off in consecutive frames gives no `VUID-`, no `LOG ERROR`, and the composite freed again (statistics).
7. **Combined passes:** FXAA and MSAA 4x under HDR10 simulation keep a value above paper white (FXAA `Ldr` is RGBA16F).
   - **Identity LUT:** with the grading plan's LUT slot bound to an identity LUT at strength 1, the simulated codes equal the no-LUT codes.
   - **Inverted LUT below the knee:** an inverted LUT on a scene patch below the curve's knee gives the same result under HDR10 simulation as in SDR (`hdr == sdr` there, so the delta formula reduces to the SDR one).
8. **Real swap chain under llvmpipe:** `--hdr=auto` gives `Active == Off` with one info line.

**Regression:** `--test=post` and `--test=antialias` pass unchanged (the SDR-identical check on Linux).

## Docs

- `docs/post-processing.md`:
  - new "## HDR displays" section after "## The tone curves" (`:49-62`): the mode table, paper white and peak, the HDR curve table above, the O2 clip rule, dithering at 10 bits, FXAA/MSAA under HDR;
  - Limits (`:301+`) additions;
  - the "For custom shaders" section (`:292`) mentions `<DingoEngine/HdrOutput.glsl>`.
- `docs/application-and-layers.md` "### VSync" (`:193`): a sibling "### HDR output" (`WindowParams::HdrOutput`, `Window::SetHdrOutput`, `Renderer::GetHdrOutputStatus`, `--hdr=`).
- `docs/saves-and-settings.md` (`:105`, `:127`): the `Display.HdrOutput` keys and the flag.
- `.claude/reference/rendering.md`: a new "## HDR output" section (composite, output pass, generations, threading, `SwapChainTarget`); a Vulkan-rules bullet on the colour-space extension and the SDR fallback rule; a Post-chain bullet on `Output.y` (encoded peak) and the uniform branch in the shared tone-map shader.
- `LINUX-SUPPORT.md`: one line saying X11 has no HDR.

## Showcase

Dustlight's control panel (O7): the combo, two sliders (paper white 80..500, peak 400..4000, 0 = auto shown as "display"), and a status line from `GetHdrOutputStatus()`. Its sun disc, sky and bloomed emissives are the HDR content. Pair `--check` with `--hdr=auto` so the fallback runs in CI.

## Needs testing on a real GPU

The owner, RX 7900 XTX, Windows, HDR monitor:

1. HDR10 on Vulkan, D3D11 and D3D12:
   - UI and SDR-range content look the same brightness as an SDR window beside them at the default paper white (O4);
   - highlights go above it;
   - red is red, not orange or pink (matrix orientation);
   - no posterisation in Dustlight's dark sky (10-bit dither).
2. scRGB on all three backends.
3. Toggle Windows HDR (Win+Alt+B) while running: it switches within about 1 s with no device removal, no `VUID-`, and no crash under the Steam overlay (#333 history).
4. Window dragged between an HDR and an SDR monitor, both ways (if a second monitor is available); borderless and exclusive fullscreen.
5. Whether AMD Vulkan lists HDR10 surface formats with Windows HDR off (does gating on the DXGI probe hold).
6. Minimize, restore and resize in HDR (the keep-chain path).
7. ImGui platform windows stay correct SDR on an HDR desktop.
8. DXGI `MaxLuminance` and SDR white plausibility against the Windows HDR Calibration app.
9. The "HDR output" GPU timer at 4K (expected ~0.1-0.2 ms) and the extra ~100 MB at 4K.
10. SDR default: the `pr-gpu-test` runner on all three backends against master shows no pixel differences (the uniform branch in the tone-map shader runs the old expression).
11. If frame generation (FSR 3) has landed: HDR + FG together (see Limits).

## Limits

- The main window only; ImGui platform windows are always SDR (O8).
- Highlights above paper white come only from the post chain's `Soft`, `ACES` and `Neutral` curves. A frame that mixes a chain scene with a no-chain 3D scene (split screen) shows the no-chain scene's values above 1.0 up to the peak, because the clamp is decided per frame. A Renderer2D or DingoUI tint above 1.0 in such a frame shows above paper white too.
- One paper white for the scene and the UI.
- Content is Rec.709. Rec.2020 is the container only; there are no wide-gamut assets.
- The HDR metadata is static (MaxCLL = the peak in use), not per-frame content analysis.
- Linux: X11 and XWayland never offer HDR. gamescope is untested. Linux has no luminance or SDR-white query.
- Windows older than 10 1709 (no `IDXGIOutput6`) falls back to SDR.
- A readback of the swap-chain framebuffer (`GetSwapChainFramebuffer()`) in HDR mode returns the composite's encoded RGBA16F values, not the PQ image.
- FXAA under HDR finds edges with an unclamped luma; its thresholds are relative, so detection holds, but edges between two regions above paper white are tuned for SDR luma ranges.
- Display changes are picked up one frame late (the probe runs in `BeginFrame` and the apply after the next present).
- Cross-plan risk with `.claude/plans/2026-11-29-frame-generation-plan.md`. Its Phases 3 and 4 replace the swap chain (`ffxCreateFrameinterpolationSwapchainForHwndDX12`, `ffxReplaceSwapchainForFrameinterpolationVK`) and compose the UI separately. Whichever plan lands second must pass the HDR format and colour space through FidelityFX's swap chain, and must make the null generator's UI composition happen in the composite, before the output transform.
- With the composite, the back buffers' own depth sits unused, about 3 × 33 MB at 4K, unless Phase 2a's optional step lands.

## Review (2026-12-02)

Source: `.claude/reviews/2026-12-02-hdr-pipeline-plans-review.md`. Applied here:

- **X1 (High):** `ToneMapHdrData`, `DE_TONEMAP_HDR` and `target.ToneMapHdr` are gone; the shared `ToneMapData` carries `Output.y` = encoded peak E and the shader branches on `Output.y > 1.0`, SDR bit-identical. In D3, "Current code" (Post chain), "Post chain changes", Invariants (SDR identical, binding layouts), Docs, Phase 2b step 1 and Needs-testing 10.
- **X3 (High):** O9 and Phase 2b step 2 use the LUT delta formula; the identity-LUT and inverted-LUT-below-knee tests are test 7 sub-items.
- **X4 (Medium):** the `Frame` vec4 is deleted from `HdrOutputData` ("Output transform"); D5 reuses `<DingoEngine/Dither.glsl>` and takes the 8-bit step from the destination's real format; the pass order is stated under "Post chain changes".
- **X6 (High):** D6 records that the E maths is confirmed and that `Key` is not scaled by paper white.
- **X7 (Low):** `GetSwapChainColorFormat()` is the dither plan's accessor, extended here ("Public API", "Renderer seam").
- **Split Phase 2 (Medium):** Phase 2a (seam, composite, `SwapChainTarget`, ImGui, output pass, simulation, tests 1, 2, 3, 5, 6) and Phase 2b (post chain, `Ldr` and AA-only formats, headroom flag, LUT delta, dither gate, F4, tests 4 and 7).
- **O10 (Medium):** the alternative is taken: RGBA16F simulation compared with `round(v * 1023)`; `RGB10A2_UNORM` is removed from the API, gap 10, the phases and the tests.
- **Probe poll (Low):** after the `s_Data->Mutex` scope (`Renderer.cpp:200-213`), `SyncHdrComposite` after the acquire ("Display detection").
- **`ApplySwapChainChange` (Low):** a resize carries the HDR request in one recreation, #333 ("Applying", Phase 3a step 2).
- **`HdrHeadroomUsedThisFrame` (Low):** reset in `BeginFrame` ("Renderer seam").

## As built

### Phase 1 (2026-12-07)

- `src/DingoEngine/Graphics/Shaders/HdrOutput.glsl`, registered in `EngineShaders.cpp`. It needs `<DingoEngine/ToneMapping.glsl>` included first (it reuses `FiniteColor`, `ToneMapACES` and the `TONEMAP_*` numbers) instead of including it itself, so the doctest can compile both into one namespace. Nothing compiles it as GLSL yet; Phase 2a's pass shader is the first.
- `ToneMapNeutralHdr` spells its shared prefix (start compression, desaturation, toe offset) with the same unsuffixed literals as `ToneMapNeutral`: compiled as C++ those are doubles, and `f` literals gave results one ulp off the SDR curve below the knee. In GLSL both are float.
- The sRGB helpers select with `lessThanEqual` (a `bvec3` mix), not `step`, so a huge or infinite input can't make `inf * 0` = NaN.
- `HdrOutputMath.h` (`Dingo::Internal`): `HdrOutputFormat`, `DisplayHdrInfo` (`Known`, `HdrOn`, `Peak`, `Min`, `FullFrame`, `SdrWhite`), `HdrNits`, `ResolveHdrNits`, `EncodedPeak`, `ChooseHdrOutput`.
  - `ResolveHdrNits` clamps the peak to 80..10000 first, then lowers paper white to 80..peak (a paper white above the peak gives peak = paper white = the peak, not a raised peak); the `///` text says so.
  - `EncodedPeak` returns exactly 1.0 when the peak is at or below paper white or the ratio isn't finite, since the shaders read `Output.y > 1` as HDR (float maths gave 0.99999994).
  - `ChooseHdrOutput` is pure and logs nothing: the "info once" / "warn once" lines belong to Phase 3a's caller, which compares the request with the result.
- `HdrOutputMode`, `ToString(HdrOutputMode)` and `HdrOutputSettings` in `DisplayMode.h` / `.cpp`. No docs page yet: nothing reads the types until Phase 3a, which adds the docs listed under Docs.
- `test/UnitTests/src/HdrOutputTests.cpp`: PQ, matrices, extended sRGB, the three curves (SDR-identical below knee/junction, monotonic, ≤ E, C1 via second-order one-sided quotients), `None` clip, non-finite input, the full `ChooseHdrOutput` table (plus an out-of-range mode), `ResolveHdrNits`, names. The Settings round-trip test moves to Phase 3a with the keys.
- Doxygen isn't installed on the Windows box; the PR's `API reference` check covers the new `///` lines.

### Phase 2a (2026-12-07)

- The pass shader is `Shaders/HdrOutputPass.glsl` (Phase 1's `HdrOutput.glsl` is the include it uses), registered in `EngineShaders.cpp`. `Internal::HdrOutputPass` (`HdrOutputPass.h/.cpp`) holds one `FullscreenShader` + opaque `Material` per encoding (PQ, scRGB, preview), built lazily; its uniform is written only when it changes, since `Material` uploads it in every frame that binds it. The texture is set every call (`BindTexture` skips same pointer + id), so a composite freed and reallocated at the same address can't leave a stale binding.
- Renderer seam (`Renderer.cpp`): `SyncHdrComposite` runs in `BeginFrame` after the acquire. The format comes from `SwapChain::GetOutputFormat()` (new virtual, `Sdr` by default until Phase 3a) or the simulation; nits come from `ResolveHdrNits` with the simulation's paper white and peak, else `HdrNits{}`. The composite is RGBA16F + D32 at the back buffer's size. `HdrOutputGeneration` bumps when the composite or the simulated back buffer is created or freed (not on resize: the swap-chain generation covers that). `RecordHdrOutput` is the first thing in `EndFrame`, under the GPU timer "HDR output", with `ClampMax` = `EncodedPeak` only when `MarkHdrHeadroomUsed` was called that frame.
- Nothing calls `MarkHdrHeadroomUsed` yet (2b's post chain does), and nothing in the engine clears the composite: apps clear the current target as they did the back buffer.
- `Internal::HdrOutputAccess` (`HdrOutputAccess.h`) reaches `s_Data` through a new `RendererBackend::GetData()`, so `Renderer.h` is unchanged. Its `GetSwapChainFramebuffer` and `GetSwapChainResizeGeneration` `///` text doesn't mention the composite yet: Phase 3a updates it with the public API.
- The public `HdrOutputStatus` / `GetHdrOutputStatus` move to 3a; 2a reads state through `HdrOutputAccess` only.
- `NvrhiPipeline`: `SwapChainTarget` `None` / `Draw` / `BackBuffer`; `BackBuffer` is only the output pass's pipelines (classified when the target is the swap chain's framebuffer but not `GetSwapChainFramebuffer()`). `SetPipeline` rebuilds a swap-chain pipeline when the HDR generation changed.
- ImGui: the main viewport draws into `Renderer::GetSwapChainFramebuffer()` with pipeline index 0 while the composite exists, keyed by the summed generation; secondary viewports are unchanged.
- Not done: the optional no-depth back buffers (see Limits).
- `HdrOutputTest` (`--test=hdr`, 19 checks):
  - The maths use the test's own pass and RGBA16F targets with five patches, not patches on the screen. The test app draws into its own output framebuffer and ImGui's dockspace covers the screen.
  - The redirect check draws the patches with the render target reset and reads the composite mid-frame: 2.0 must arrive unclipped.
  - The seam is checked by reading the composite and the simulated back buffer from `SubmitPostExecution`, so both hold the whole frame.
  - A last stage waits up to 120 frames for every readback, so a callback that never fires fails.
  - Tests 4 and 7 are 2b's.
  - The test app's `GetResult()` samples `GetSwapChainFramebuffer()`, which is the composite while HDR is simulated.
- Verified on the RX 7900 XTX with `gpu-test.ps1` on Vulkan, DX11 and DX12, all with simulated HDR on an SDR swap chain:
  - hdr 19/19, post 34/34, antialias 39/39, grading 26/26.
  - No VUIDs, and the D3D12 debug layer is clean.
  - HDR10 white is code 594. The worst maths error is 0.32 code. 2.0 with 1000-nit headroom gives code 769. scRGB white is 2.537.
  - The seam's worst error is 0.32 code for HDR10 and 0.09 for scRGB.
  - Unit tests: 434/434.
- Review (engine-reviewer, Opus): no High findings.
  - M1, fixed: the output materials now use opaque blending. With the default alpha blend they read the destination back, and a NaN in fresh memory would have come through as `NaN*0`.
  - L1 and L2, fixed: the stale texture binding, and the generation bump on the simulated back buffer.
  - L3, fixed: the redirect check and the readback-completion check.
  - L4: the header comments move to 3a.
- Needs a real GPU: whether NaN in fresh memory can still show on the first frame, the preview pass into a BGRA8 back buffer on all three backends, and an HDR toggle during a resize on D3D12.

### Phase 2b (2026-12-07)

- `PostToneMap.glsl` branches on `Output.y` (E, 0 in SDR): above 1 it runs `ToneMapHdr` and adds the LUT's shift of the clamped SDR value (O9, `max(hdr + s*(lut(sdr) - sdr), 0)`); otherwise it runs the old SDR path unchanged.
- `End` sets `Output.y` only when the destination is the composite, and calls `MarkHdrHeadroomUsed` only for a curve other than None (O2). E comes from a new `RendererBackend::GetHdrEncodedPeak()`. The dither amplitude comes from the real destination format, so it is 0 into RGBA16F (D5).
- `Ldr` is RGBA16F while FXAA draws for the composite, RGBA8 otherwise (`EnsureLdr` rebuilds it and the FXAA materials on a format change). `AcquireTarget` prefers a target whose `Ldr` already has the wanted format (review M1), so two outputs sharing a target kind don't flip it every frame.
- The AA-only path picks RGBA16F only when `GetSwapChainColorFormat()` is RGBA16F, so SDR output allocates exactly as before.
- The headroom flag is per frame, not per output: a curve drawing into the composite lets every other draw into it that frame use the headroom too. Phase 4's docs say so.
- F4: a new "HDR output" section (mode, simulated or not, nits, encoded peak, headroom used or clipped, composite memory), through `HdrOutputAccess::IsHeadroomUsedThisFrame()`. The display's peak and SDR-white rows wait for Phase 3a's probe.
- `HdrOutputTest` adds tests 4 and 7 (28 checks): six post frames into the simulated HDR10 composite (Soft, None, FXAA, MSAA 4x, identity LUT, inverted LUT) against an owned RGBA16F target. On Vulkan, Soft maps 3.0 to 1.7725 (CPU 1.7733) and leaves 0.5 alone; None clips to 1.0 with the flag clear; FXAA and MSAA keep 1.7725; the identity LUT changes nothing; the inverted LUT maps 0.3 to 0.7002 on both branches; no scene is dithered.
- Verified on the RX 7900 XTX with `gpu-test.ps1` on Vulkan, DX11 and DX12, simulated HDR on an SDR swap chain: hdr 28/28, post 34/34, antialias 39/39, grading 26/26, no VUIDs, D3D12 debug layer clean. One earlier run flagged dx11-post as exited early with every check passed; the rerun after the review fixes was clean.
- Review (engine-reviewer, Opus): no High findings. M1 (the `Ldr` format flip) fixed. Lows: the per-frame headroom flag (kept, documented above), the missing F4 headroom row (fixed), the flag's reset timing (tests read it right after `End`, fine).
- Needs a real GPU: SDR output byte-identical to master on all three backends (FXC/DXC may restructure the branch) and the branch's cost there; FXAA on an RGBA16F `Ldr` above 1 on a real HDR display; the hitch when the `Ldr` format changes.

### Phase 3a (2026-12-07)

- Public API: `WindowParams::HdrOutput`, `Window::SetHdrOutput`/`GetHdrOutput`, `DisplaySettings::HdrOutput` (save keys `hdr`, `hdrPaperWhite`, `hdrPeak`; nits clamped 0..10000, a bad mode keeps the default), `Renderer::GetHdrOutputStatus()` returning `HdrOutputStatus` (new `include/DingoEngine/Graphics/HdrOutput.h`, in the umbrella header).
- `--hdr=off|auto|hdr10|scrgb` holds for the whole run like `--no-vsync` (not only the start value): `Application::Initialize` wraps the HDR callback and the first `SwapChainParams`, so `GetHdrOutput()` and `Settings::Capture()` keep the player's request. The values are lowercase; the save file uses `ToString` (`HDR10`, `ScRGB`).
- Swap-chain changes: `SwapChainChange` carries the HDR request with the resize and VSync. `ApplySwapChainChange` sets every flag first (`SetHdrRequestFlag`), then `Resize`/`SetVSync` recreates once, then `SetHdrRequest` recreates only if the wanted output still differs; a nits-only change refreshes the metadata. `Resize`'s keep-the-chain test (#333) also compares the wanted output, and skips the surface query while the request is Off.
- Vulkan: `VK_EXT_swapchain_colorspace` (instance) and `VK_EXT_hdr_metadata` (device) are enabled when listed. HDR10 = `A2B10G10R10_UNORM_PACK32` + `HDR10_ST2084` → `R10G10B10A2_UNORM`; scRGB = `R16G16B16A16_SFLOAT` + `EXTENDED_SRGB_LINEAR` → `RGBA16_FLOAT`. The SDR choice is unchanged. Metadata: Rec.2020 primaries, D65, MaxCLL = peak, MaxFALL = the display's full-frame value capped at the peak; cached on peak, paper white, display min and full-frame.
- `DisplayHdrProbe` (main thread, pImpl) with Linux and Windows stubs returning `Known = false`. With an unknown display, a surface that lists an HDR pair counts as an HDR display, so on Windows `Auto` can choose HDR10 with Windows HDR off on a driver that always lists it. Phase 3b's probe must land before this merges (review L2).
- Status and logging: `RefreshHdrStatus` runs in `BeginFrame` and logs once per (mode, format) change, never while a change is pending (read after `RunPendingAfterFrame`, review L1). An explicit mode that ends at SDR logs an info line, not the plan's warning: SDR is the documented fallback for every mode; only HDR10↔scRGB substitution warns (review L5).
- The display fields of `HdrOutputStatus` are filled only while an HDR mode is requested; the `///` says so (review L8). F4 shows the request (with `--hdr=` when forced), the display's HDR state, peak and SDR white ("unknown" at 0).
- Verified on the RX 7900 XTX with `gpu-test.ps1` on Vulkan, DX11 and DX12: hdr 28/28, post 34/34, antialias 39/39, grading 26/26, and `--test=hdr --hdr=auto` 28/28 with one "using SDR" info line on each backend (the runner's hidden desktop lists no HDR surface format, so the real HDR chain did not run). No VUIDs, D3D12 debug layer clean. 434 unit tests pass, the Settings round-trip and clamp cases now cover the HDR keys.
- Review (engine-reviewer, Opus): no High or Medium. Lows fixed: L1 log timing, L3 metadata cache key, L4 surface query while Off, L7 F4 forced mode, L9 docs wording. Kept: L2 (above), L5 (above), L6 two swap-chain creations at start-up once 3b's probe reports `Known` (3b fills `SwapChainParams::HdrDisplay` before `Initialize`), L8 (documented).
- Needs a real GPU: HDR10 and scRGB chains with Windows HDR on; Off↔HDR toggles, also during a resize and a minimize-restore; the output pass into `R10G10B10A2` and `RGBA16F` back buffers; `vkSetHdrMetadataEXT` under validation; whether a driver reports `SUBOPTIMAL` on every present of an HDR chain (that would recreate it each frame); ImGui over the composite on a real HDR chain.

### Phase 3b (2026-12-07)

- `DisplayHdrProbe_Windows.cpp`: the window's monitor → every adapter's outputs (loops stop on any failed `EnumAdapters1`/`EnumOutputs`, not only `NOT_FOUND`, since Session 0 returns `NOT_CURRENTLY_AVAILABLE`) → `IDXGIOutput6::GetDesc1` for HDR on, peak, min and full-frame; DisplayConfig's target for the monitor → SDR white. `Changed()`: another monitor, a stale factory (`IsCurrent()`), or, at most once a second, a new SDR white level (Windows' SDR brightness slider leaves the factory current). A failed factory creation doesn't re-probe every frame. `dxgi.lib` was already linked.
- Vulkan on Windows: an unknown display counts as SDR (`Known && HdrOn`), so `Auto` never picks HDR10 with Windows HDR off; the surface-format inference stays for Linux. Closes 3a review L2.
- D3D11 and D3D12 (`DxgiHdrOutput.h` shared): Sdr → RGBA8 + G22, Hdr10 → `R10G10B10A2_UNORM` + G2084/P2020, scRGB → `R16G16B16A16_FLOAT` + G10/P709. `ResizeBuffers` tries the wanted format, then the other HDR one, then SDR, keeping the first that `CheckColorSpaceSupport` can present; SDR is tried once. A chain that has left SDR sets the colour space after every resize; an SDR-only chain never calls `SetColorSpace1` or `SetHDRMetaData`, so Off makes the same calls as before plus one `QueryInterface` for `IDXGISwapChain4` (none on old Windows: SDR only). `GetColorFormat`: RGBA8, Unknown (HDR10), RGBA16F (scRGB), as on Vulkan.
- `SetHdrRequest` rebuilds the buffers when the wanted output changes, or when a fallback is active and the display info changed; otherwise it only refreshes the metadata (nits-slider drags never rebuild). Metadata: HDR10 type with Rec.2020 primaries for both HDR formats (matches Vulkan; the mastering primaries describe the display, not the encoding), cache reset on each format change, `TYPE_NONE` on the way back to SDR.
- D3D12 resize no longer restarts `m_NextFenceValue` at 1 (the fence's completed value was already past it, so the first waits after a resize never blocked).
- Review L6 of 3a: `Application` probes once and fills `SwapChainParams::HdrDisplay` before `Initialize`, so start-up builds the right chain once; `Renderer::Initialize`'s re-probe gives the same display and only touches metadata.
- Verified on the RX 7900 XTX with `gpu-test.ps1` on Vulkan, DX11 and DX12, before and after the review fixes: hdr 28/28, post 34/34, antialias 39/39 (the expected Renderer2D refusal), grading 26/26, `--test=hdr --hdr=auto` 28/28 with one "using SDR" info line each (the hidden desktop has no HDR output). No VUIDs, D3D12 debug layer clean. 434 unit tests pass.
- Review (engine-reviewer, Opus): no High. Fixed M1 (null output on a failed enumeration), M2 (`MaxMasteringLuminance` sent in nits, not 0.0001 nits), L1 (a fallback stuck until a resize), L2 (repeated SDR `ResizeBuffers` on failure), L3 (a failed `SetColorSpace1` recorded as set), L4 (metadata cache across format changes), L5 (SDR slider), L6 (failed factory re-probe), L7 (Vulkan guessing HDR on Windows), L8 (D3D12 fence counter). Kept: scRGB metadata primaries (above).
- Needs a real GPU: everything with Windows HDR on: HDR10 and scRGB on D3D11 and D3D12 (`R10G10B10A2` and `RGBA16F` back buffers through NVRHI), the colour space surviving a window resize, Win+Alt+B toggles (also a burst of `IsCurrent` flips: two rebuilds in a row), moving the window between an HDR and an SDR monitor, the SDR brightness slider changing paper white within a second, and the probe's peak/SDR white in F4 against Windows' display settings.

### Phase 4 (2026-12-07)

- Dustlight: an *HDR output* section in the control panel (mode combo, paper white and peak sliders whose leftmost notch is "display", the active output and nits, the display's HDR state, peak and SDR white, and the `HDR output` timer). `--check` gains two stages: request `Auto` and check the status (an HDR display gets HDR10 or scRGB with paper white ≥ 80 and peak ≥ paper white; otherwise `Active` is Off with 0 nits), then restore the launch request and check it again. README covers both and suggests `--check --hdr=auto`.
- Docs: `docs/post-processing.md` "HDR displays" (E, per-curve behaviour, only curves make highlights, LUT delta, dither, FXAA/MSAA, the timer), the `HdrOutput.glsl` include for custom shaders, Limits; `rendering.md` "HDR output" section and a Vulkan colour-space bullet; `LINUX-SUPPORT.md` (Linux always ends at SDR).
- `RefreshHdrStatus` reports the display fields only while a mode is requested (Dustlight review High): before, an Auto → Off change left the last probe in them, against `HdrOutput.h`. HDR Output Test checks it ("Auto then Off leaves no display fields behind"), skipped when a mode is already requested at that point (`--hdr=`).
- `scripts/check-layers.py` lists `DisplayHdrProbe.h` and `HdrOutputAccess.h` as engine-internal (milestone M1: lint would have failed).
- The composite doesn't clamp between draws (milestone M2): documented in the docs above instead of clamping, so a blend over light above 1.0 is brighter than in SDR. The owner chose to reword O2 rather than clamp (2026-12-07).
- Review: `.claude/reviews/2026-12-07-hdr-display-output-review.md` (High 1, Medium 2, Low 4, all fixed or documented; no issue opened).
- Verified on the RX 7900 XTX with `gpu-test.ps1` on Vulkan, DX11 and DX12 (hidden desktops, SDR): hdr 29/29, post 34/34, antialias 39/39 (the expected refusal), grading 26/26, Dustlight `--check --hdr=auto` 96/96. No VUIDs; D3D12 only the known shadow-atlas barrier warning.
- Needs a real GPU: the plan's list above plus 3a and 3b's items; Dustlight's panel and `--check` on an HDR display (the HDR branch of the stages); M2's blend difference.
