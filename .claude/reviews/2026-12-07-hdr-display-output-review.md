# HDR display output review (branch `feat/hdr-display-output`)

Two fresh reviewers with no context from the work:
- **Milestone** (engine-reviewer, Opus, effort high): `git diff 8f523dba...HEAD` (Phases 1, 2a, 2b, 3a, 3b) plus Phase 4's working tree. Per-phase findings were already fixed in each phase (plan "As built"), so this pass looked at the SDR path staying unchanged, threading, composite lifetime, ordering, the layer check and docs against code.
- **Dustlight** (fresh-reviewer, Sonnet, effort medium): Phase 4's working tree: the *HDR output* panel, the `--check` HDR stages, README, `docs/post-processing.md`, `rendering.md` and `LINUX-SUPPORT.md`.

Counts: **High 1, Medium 2, Low 4.** All fixed or documented; no issue opened.

## Fix status

| # | Finding | Status |
|---|---|---|
| D-H1 | `HdrOutputStatus`'s display fields kept the last probe after the request went back to Off, so Dustlight's restore stage would fail on a real HDR display launched without `--hdr=`, and `HdrOutput.h`'s "false and 0 while Off" was untrue (also milestone L2) | Fixed: `RefreshHdrStatus` reports them only while a mode is requested; regression check "Auto then Off leaves no display fields behind" in HDR Output Test |
| M1 | `Application.cpp` and `ImGuiDebugPanels.cpp` include the private `DisplayHdrProbe.h` and `HdrOutputAccess.h`, so `scripts/check-layers.py` (lint.yml) failed | Fixed: both added to the engine-internal list; the check passes |
| M2 | The RGBA16F composite doesn't clamp between draws, so a blend over a value above 1 (emissive without the chain, a tint above 1, additive particles) differs from SDR; the docs said 2D and UI "blend exactly as before" | Documented, not clamped: `rendering.md` HDR section, a `docs/post-processing.md` Limits bullet and the "Only the curves make highlights" bullet, `docs/application-and-layers.md` HDR Limits. Plan O2's "exactly like its SDR self" is left to the owner |
| L1 | "Off = every call as before" is too strong: Vulkan enables the colour-space extensions when listed and its fallback takes the first sRGB-nonlinear format, D3D queries `IDXGISwapChain4`, D3D12 keeps its fence counter across resizes. Pixels are unchanged | Fixed in the docs: "SDR output is unchanged (same format, colour space and images)" plus the differences in `rendering.md` |
| D-L1 | `NitsSlider` showed "display" for a stored value below the slider's minimum (the engine clamps it up) | Fixed: a stored value is clamped into the slider's range for display; only 0 shows "display" |
| D-L2 | The `--check` HDR stages pass by construction where no HDR display is reported (Linux, the runner, `--hdr=off`) | Kept: the stage checks the SDR branch there, which is the right answer; README says to pair it with `--hdr=auto` and the real-HDR branch is under "Needs testing on a real GPU" |

Checked with no finding: the SDR path (`PostToneMap.glsl`'s else branch is the old code with `Output.y` = 0; `Ldr` and AA-only stay RGBA8; the target pick and dither destination are unchanged; the generation sum adds 0; ImGui's key and pipeline index unchanged; no `SetColorSpace1`/`SetHDRMetaData` in SDR; Vulkan skips the surface query while Off); threading (HDR fields main-thread only, swap-chain reads while the render thread is parked, the `--hdr=` wrapper and Settings round trip); lifetime (composite and simulated back buffer freed only in `BeginFrame` or `Destroy`, generation bumps invalidate Material and ImGui caches, the output pass sets its texture before every draw, teardown order); ordering (ImGui and DingoUI draw into the composite before the output pass; shaders embedded); public API docs against `ChooseHdrOutput`/`ResolveHdrNits`, `Window`, `Renderer.h` and `Settings.h`; the D3D format and colour-space table and metadata units; Dustlight ImGui IDs, the shared `launch` capture and the 8-frame settle.

## Verification

On the RX 7900 XTX with `gpu-test.ps1`, Vulkan, DX11 and DX12, hidden desktops (SDR only): hdr 28/28 (29/29 with the new check), post 34/34, antialias 39/39 (the expected Renderer2D refusal), grading 26/26, Dustlight `--check --hdr=auto` 96/96. No VUIDs; the D3D12 debug layer shows only the known shadow-atlas barrier warning. Nothing here covers a real HDR display.
