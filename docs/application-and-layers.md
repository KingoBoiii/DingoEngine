# Application & Layers

This guide covers the backbone of every DingoEngine program: the entry point, the
`Application` object, the `Layer` stack, input polling, and the event system.

## The entry point

You do **not** write `main()`. The engine provides it in
`<DingoEngine/EntryPoint.h>` — include that header in **exactly one** translation
unit. It calls a factory function you implement:

```cpp
#include <DingoEngine/EntryPoint.h>
#include <DingoEngine.h>

Dingo::Application* Dingo::CreateApplication(Dingo::ApplicationCommandLineArgs args)
{
    Dingo::ApplicationParams params{ .CommandLineArgs = args };
    // ...configure params...
    return new MyApp(params);
}
```

The engine's `main()` runs a small loop: it creates your application, initializes it (window,
renderers, audio, assets, then your `OnInitialize`), runs it, and — if a graphics-API restart was
requested via `Application::RequestRestart(api)` — calls `CreateApplication` again, whose
application then starts on `api` whatever its params say. Return a heap-allocated `Application*`;
the engine deletes it.

## ApplicationParams

`CreateApplication` configures the app through an `ApplicationParams` struct:

```cpp
ApplicationParams params{
    .CommandLineArgs = args,
    .Window = {
        .Title      = "My Game",
        .Width      = 1600,
        .Height     = 900,
        .VSync      = true,
        .Resizable  = true,       // live window resizing works on every back-end
        .Mode       = WindowMode::Windowed,   // or BorderlessFullscreen, ExclusiveFullscreen
    },
    .Graphics = {
        .GraphicsAPI = GraphicsAPI::Vulkan,   // Vulkan is the active back-end
    },
    .EnableImGui = false,    // set true to get OnImGuiRender() callbacks
};
```

`.Graphics` may be left out: `GraphicsParams` defaults to `GraphicsAPI::Vulkan`. Asking for a back-end the platform lacks (DirectX on Linux) logs an error and stops
in `Application::Initialize`, in every configuration. `GraphicsAPI::Headless` runs without a
window or GPU: see [Headless](#headless).

### Logs and crashes

The log goes to `Dingo.log` in the game's per-user folder, `GetUserDataDir(Name)/logs`:
`%LOCALAPPDATA%\<Name>\logs` on Windows and `~/.local/share/<Name>/logs` (or under
`$XDG_DATA_HOME`) on Linux. The folder is `Name` made into one Windows can create, on every
platform: control characters, a backslash, a double quote and `<>:/|?*` become `_`, trailing
dots and spaces go, and a device name such as `CON` or `com1.save` gets a leading `_`. So
`"Hearthvale: The Hollow"` writes to `Hearthvale_ The Hollow`. A folder an earlier version
made under the unchanged name (`Studio/Game` nested, or a `:` on Linux) is still used while the
new one doesn't exist. A game installed under Program Files can't write beside itself,
and a player's bug report needs last session's log, so each run keeps the four before it as
`Dingo.1.log` (the last run) to `Dingo.4.log`. A second instance running at the same time
writes `Dingo-<pid>.log` instead of moving a log that is still open (the newest four of those
are kept too). Instances started together take turns choosing their file through `Dingo.lock`
in the same folder, so no two share a log; one that waits more than two seconds for its turn
writes `Dingo-<pid>.log` without rotating. A rotation that can't finish, say because a log viewer holds `Dingo.2.log`,
moves nothing it can't and leaves last run's log as `Dingo-<pid>-previous.log`.

```cpp
ApplicationParams params{
    .CommandLineArgs = args,
    .Name = "MyGame",               // the per-user folder; empty = the executable's name
    .LogDirectory = "",             // empty = GetUserDataDir(Name)/logs
};
```

On any app's command line, `--log-here` writes the log into the working directory (where it
used to go) and `--log-dir=<path>` anywhere else. What is logged before the `Application`
exists is kept in memory and lands at the top of the file. `Log::GetFilePath()` names the
file of this run.

A crash leaves its report there too:

- **Linux**: SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT and SIGTRAP write a backtrace into
  `Dingo.log` and stderr, then end the process as the signal would (exit code 128 + the
  signal, core dump included). Every frame of the game carries `executable(+offset)`, which
  `addr2line -C -f -e <executable> <offset>` turns into a function and line given the same
  build with symbols (shared libraries' frames name their own functions). Under
  AddressSanitizer the engine leaves the signals to ASan's report.
- **Windows**: an unhandled exception (a stack overflow included), `abort()`, a pure virtual
  call or an invalid C runtime parameter writes `Dingo-<date>-<time>-<pid>.dmp` beside the log
  (the newest five are kept)
  and a line into it. Open the dump in Visual Studio or WinDbg with the build's PDBs. A
  Distribution build also shows a message box naming the folder.
- **Both**: an uncaught exception logs its `what()` before the report. A second thread that
  crashes while the first is reporting waits for the exit, so the report is the first crash's.

`FatalError(message)` (`DingoEngine/Core/FatalError.h`) is the way out of an error the game
can't go on from: it logs the message with the file and line it was called from, flushes the
log, shows a message box (Windows Distribution builds) and exits with code 1. In Distribution
builds a failed `DE_VERIFY` / `DE_CORE_VERIFY` ends there too, rather than breaking into a
debugger that isn't there. The test app's `--crash=segv|thread|engine-thread|engine-throw|engine-stack|prepared-throw|prepared-stack|render-throw|render-stack|asset-throw|physics-stack|threads|segv-after-info|abort|terminate|throw|stack|verify|fatal`
crashes on purpose, which is how CI checks all of this.

### Crash and error reports

The engine can send crash and error reports to a Sentry-compatible server (Sentry, or a
self-hosted [GlitchTip](https://glitchtip.com)) through
[sentry-native](https://github.com/getsentry/sentry-native). It is compiled into every Release and
Distribution build, and into Debug and Debug-ASan only with premake's `--crash-reporting`; where it
isn't compiled in, the calls below do nothing. Compiled in, it still stays off until the game gives
it a DSN and the player opts in. On Linux those builds link the system `libcurl`.

```cpp
params.CrashReporting = {
    .Dsn = "https://<key>@glitchtip.example.com/<project id>",
    .Enabled = settings.Game["crash_reports"].AsBool(),   // the player's choice; off by default
    .Environment = "playtest",                            // empty = development (Debug) or production
};
// later, from the game's privacy setting:
Application::Get().SetCrashReportingEnabled(true);
```

- **Errors.** Every `Error` or `Fatal` log line becomes an event. Each distinct message is sent
  once per run, and 25 at most, so an error logged every frame costs one event. Lower levels become
  the breadcrumbs sent with the next event (the last 100). `FatalError` waits up to 2 s for its
  event to be uploaded before the process exits.
- **Crashes.** The engine's own crash handler stays in charge: sentry runs with no crash handler
  of its own, and nothing is uploaded from a crashed process. On the next launch, each earlier
  run's log that ends in a crash report is sent as a fatal event carrying the report and the 100
  lines before it, but only if reports were on when that run crashed: turning them on never
  uploads an older crash. `Dingo-reported-crashes.txt` beside the logs remembers which crashes
  were handled, and a report that can't be sent (offline) is retried on a later launch.
  `SendAttachments = true` also attaches that log and, on Windows, its minidump (as
  `event.minidump`). It is off by default and only useful with a server that stores attachments,
  such as Sentry: GlitchTip accepts the report but discards its attachments, and some GlitchTip
  versions reject a report that carries a binary one. The report's text extras arrive either way,
  and the dumps stay on disk, to open in Visual Studio with the build's PDBs. With attachments on,
  closing the game waits up to 10 s (not 2 s) for an upload in progress, since a minidump is several
  megabytes; one still unfinished is sent again on the next launch.
- **Privacy.** Reports are off until the game enables them, so players opt in. No user, user id,
  IP address or host name is sent, and the module list (install paths) is dropped. The player's
  home folder becomes `~` in every message, breadcrumb and attached log, and its user name is
  masked in an attached minidump. This is best effort: a short (8.3) form of the path isn't
  caught. The server still sees the connection's IP address.
- **Release.** Reports are filed under `<Name>@<engine major.minor.patch>` (plus `+<build>`), or
  under `CrashReporting.Release`. sentry keeps its queue in `crash-reports/` beside the log.

The Flappy Bird example shows both paths. Run it with `--sentry-dsn=<dsn>` (or `DE_SENTRY_DSN`)
and `--crash-demo`: F10 logs an error, F11 calls `FatalError` and F12 crashes, which is reported
on the next launch. `--crash-demo=error|fatal|crash` does one of them on the first frame, and
`--sentry-attachments` turns on `SendAttachments`.

### Window modes

`WindowParams::Mode` sets the start mode, and the window switches at runtime between three:

| `WindowMode` | |
|---|---|
| `Windowed` | A normal window. `SetSize(w, h)` sets its client size. |
| `BorderlessFullscreen` | A fullscreen window at the monitor's desktop mode: the display mode never changes. |
| `ExclusiveFullscreen` | A fullscreen window that switches the monitor to a display mode. |

```cpp
Window& window = Application::Get().GetWindow();
window.ToggleFullscreen();                               // e.g. bound to F11: borderless or windowed
window.SetWindowMode(WindowMode::BorderlessFullscreen);
window.SetWindowMode(WindowMode::ExclusiveFullscreen, { 1920, 1080, 144 });
window.SetWindowMode(WindowMode::Windowed);              // back to the windowed position and size

for (const DisplayMode& mode : window.GetDisplayModes())   // largest first, for an options screen
    AddRow(std::format("{} x {} @ {} Hz", mode.Width, mode.Height, mode.RefreshRate));
```

Everything happens on the monitor the window is on. Exclusive fullscreen takes the listed mode
nearest the one asked for (`ChooseDisplayMode`: the size if listed, else the nearest; then the
refresh rate, 0 = the highest) and reports it through `GetFullscreenDisplayMode()`; an invalid mode
means the desktop's. `GetDesktopDisplayMode()` keeps reporting the monitor's own mode meanwhile.
`SetSize` while fullscreen changes the size the window returns to, and `GetWindowedWidth/Height`
read it. The swap chain follows through the ordinary resize path on every back-end, and
`WindowResizeEvent` reaches the layers, so cameras can update their aspect there. Both fullscreen
modes are a GLFW fullscreen window, which an alt-tab minimizes: see
[In the background](#in-the-background). A [`Settings`](saves-and-settings.md#settings) slot saves the
mode and starts the window in it. The test app's Display Mode Test (`--test=display`) walks every
mode and checks the window and swap-chain sizes; `--display-exclusive=next` or `=<W>x<H>[@<Hz>]`
makes its exclusive step change the display mode. On Windows it does so only on the desktop taking
input; on a private one, such as the GPU runner's, it logs `[SKIP]` and keeps the desktop's mode.

### VSync

`WindowParams::VSync` sets the start value; the window switches it at runtime:

```cpp
Window& window = Application::Get().GetWindow();
window.SetVSync(!window.IsVSync());   // e.g. a Settings menu row
```

`SetVSync` is safe from event handlers and layers alike. It goes through the same queue
as a resize: the swap chain takes the new flag after the next present, so while the window
is minimized or paused it waits for the first frame after the restore. D3D11 and D3D12 read it on every
present; Vulkan bakes it into the present mode, so it recreates the swap chain as a resize does. `IsVSync()` reports the requested value
at once. The F3 Engine tab has a VSync checkbox.

Limits:

- With VSync off, Vulkan picks Mailbox, else Immediate, else FIFO (the only mode every
  driver has), so on some drivers "off" stays capped.
- The D3D swap chains are made without `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`, so a windowed
  D3D app with VSync off may still be paced by the compositor.
- While an ImGui window is dragged outside the main one, its own swap chain stays vsynced
  and paces the whole frame, so VSync off has no effect.
- `RequestRestart` rebuilds the app, so the window starts from `WindowParams::VSync` again.
- Started with `--no-vsync`, the swap chain stays off whatever is asked; `IsVSync()` still
  reports the request (see [Command-line arguments](#command-line-arguments)).

### HDR output

HDR output is opt-in. `WindowParams::HdrOutput` sets the start value; the window changes it at runtime:

```cpp
Window& window = Application::Get().GetWindow();
window.SetHdrOutput({ .Mode = HdrOutputMode::Auto, .PaperWhiteNits = 0.0f, .PeakNits = 0.0f });

// Off while SDR: the display isn't in HDR mode, or the driver offers no HDR swap chain.
const bool hdrActive = Renderer::GetHdrOutputStatus().Active != HdrOutputMode::Off;
```

| `HdrOutputMode` | Swap chain |
|---|---|
| `Off` (default) | 8-bit SDR: the same format, colour space and images as before. |
| `Auto` | HDR10 if the display is in HDR mode and the driver lists it, else scRGB, else SDR. |
| `HDR10` | 10-bit ST.2084 PQ in Rec.2020, else scRGB, else SDR. |
| `ScRGB` | 16-bit float, linear Rec.709 (1.0 = 80 nits), else HDR10, else SDR. |

`PaperWhiteNits` is the brightness of the frame's 1.0 (the scene's white and all UI); 0 means the
display's SDR white, else 203. `PeakNits` is how bright the tone curves may go; 0 means the display's
reported peak, else 1000. With HDR on, the frame is tone mapped
into a float composite and converted for the display in a last pass; with it `Off`, SDR output is
unchanged.

`SetHdrOutput` goes through the same queue as a resize and `SetVSync`: a change of format recreates
the swap chain once, after the next present; a change of nits alone only updates the HDR metadata.
`GetHdrOutputStatus()` reports what the swap chain really runs (`Active`), the display's HDR state,
peak and SDR white (0 when unknown) and the nits in use; it trails a change by one frame. A mode that
falls back logs one info line; an explicit mode that got the other HDR format logs a warning.

Limits:

- On Windows the engine reads the display the window is on (Windows' HDR switch, its peak, minimum
  and full-frame brightness, and the SDR content brightness slider) on every back-end, and follows
  the window to another display or a toggle of the switch. With Windows HDR off, every mode ends at
  SDR. Without the Windows 10 1709 display API, the display counts as SDR.
- D3D11 and D3D12 fall back from a format the swap chain can't present to the other HDR format,
  then to SDR.
- On Linux the engine runs GLFW on X11 or XWayland, whose Vulkan surfaces list only SDR formats, so
  every mode ends at SDR with one info line.
- Started with `--hdr=<mode>`, the swap chain uses that mode for the whole run, whatever is asked;
  `GetHdrOutput()` still reports the request (see [Command-line arguments](#command-line-arguments)).
- The F4 panel's "HDR output" section shows the request, the display and the nits in use.
- The float composite doesn't clamp between draws as an 8-bit back buffer does, so anything blended
  over light above 1.0 comes out brighter than in SDR (see
  [Post-processing](post-processing.md#limits)).

### Command-line arguments

The engine reads a few standard flags itself at start-up, so they override what
`CreateApplication` put in `ApplicationParams`:

| Flag | Does |
|---|---|
| `--graphics=vulkan\|dx11\|dx12\|headless` | Sets `Graphics.GraphicsAPI` (`directx11` and `directx12` work too). DirectX on Linux, or any other value, is ignored with a warning. `RequestRestart`'s back-end still wins on a restart. `headless` only suits an app written to run [headless](#headless); the examples aren't. |
| `--window=WxH` | Starts windowed at a `W`x`H` client size, over `Window.Width`, `Height` and `Mode` and a `SettingsSlot`'s display settings. Ignored with a warning outside 640x360 to 16384x16384 or when it doesn't read as `WxH`. For the whole run `Settings::Apply` leaves the window alone and `Settings::Capture` returns what the game asked for (see [Saves & Settings](saves-and-settings.md)); the game's own `Window::SetSize` and `SetWindowMode` still change the window, but `Settings::Capture` doesn't see them. |
| `--hdr=off\|auto\|hdr10\|scrgb` | The swap chain uses this [HDR output](#hdr-output) mode for the whole run, whatever `WindowParams::HdrOutput` and later `Window::SetHdrOutput` calls ask for; the nits still follow them. `GetHdrOutput()` still reports the request, so a settings screen saves the player's own choice. Any other value is ignored with a warning. |
| `--no-vsync` | The swap chain runs without VSync for the whole run, whatever `WindowParams::VSync` and later `Window::SetVSync` calls ask for. `IsVSync()` still reports the request, so a settings screen saves the player's own choice; the F3 tab's VSync checkbox says "off: --no-vsync". `--no-vsync=off` (or `false`, `0`, `no`) leaves VSync alone. |
| `--mute` | Silences the audio output device for the whole run, below the master volume, so `SetMasterVolume` and a settings slot can't unmute it. Sounds still play, mix and report as playing. `--mute=off` (or `false`, `0`, `no`) leaves audio alone. |
| `--log-here`, `--log-dir=<path>` | Where the log goes (see [Logs and crashes](#logs-and-crashes)). |
| `--save-dir=<path>` | Where `SaveSlots` keeps its files (see [Saves & Settings](saves-and-settings.md)). |
| `--vulkan-validation[=off]` | Loads the Vulkan validation layer in any configuration (see [Getting Started](getting-started.md)). |

For the game's own flags, `ApplicationCommandLineArgs::Get(name)` parses `--name` flags and
`--name=value` pairs, returning a `std::optional<std::string_view>`: `nullopt` when absent, empty
for a bare flag.

```cpp
const ApplicationCommandLineArgs& args = Application::Get().GetCommandLineArgs();
const bool debugDraw = args.Get("debug-draw").has_value();   // --debug-draw
if (auto seed = args.Get("seed"))                             // --seed=42
    std::from_chars(seed->data(), seed->data() + seed->size(), m_Seed);   // m_Seed kept on bad text
```

On a machine without a GPU (a virtual machine, a build server), DirectX 11 and DirectX 12 run on
WARP, Windows' software rasterizer: DirectX 12 falls back to it with a warning when no hardware
adapter supports feature level 12_0 (since v0.8.2). Vulkan needs an installed driver; without one,
start-up stops with an error that names the missing instance extensions. WARP draws on the CPU, so
it is slow: fine for running a game, not for measuring it.

## The Application object

Subclass `Application` and override `OnInitialize()` to push your layers:

```cpp
class MyApp : public Application
{
public:
    MyApp(const ApplicationParams& params) : Application(params) {}

    void OnInitialize() override   // called after the window + renderer are ready
    {
        PushLayer(new GameLayer());
    }

    void OnDestroy() override {}   // once, when Run() returns - layers and renderer still live
};
```

Useful members (access the singleton anywhere with `Application::Get()`):

| Member | Purpose |
|---|---|
| `PushLayer(Layer*)` / `PushOverlay(Layer*)` | Add a layer (overlays update/draw on top). The app takes ownership. |
| `GetRenderer2D()` | The batched 2D renderer (see [2D Rendering](rendering-2d.md)). |
| `GetWindow()` | Window info — `GetWidth()`, `GetHeight()` — and runtime switches: `SetWindowMode`, `SetFullscreen`, `SetSize`, `SetVSync` (see [Window modes](#window-modes), [VSync](#vsync)). |
| `GetSaveDirectory()` | Where `SaveSlots` keeps its files (see [Saves & Settings](saves-and-settings.md)). |
| `IsHeadless()` | True when started with `GraphicsAPI::Headless` (see [Headless](#headless)). |
| `Close()` | Request shutdown after the current frame. |
| `IsMinimized()` | True while the window is minimized: nothing renders (see [In the background](#in-the-background)). |
| `SetUpdateInBackground(bool)` / `IsUpdatingInBackground()` | Keep updating while minimized or unfocused, or pause there (the default). |
| `RequestRestart(GraphicsAPI)` | Tear down and recreate the app on a different back-end. |
| `GetEngineVersion()` / `GetEngineBuildNumber()` | Packed engine version (decode with `DE_VERSION_MAJOR/MINOR/PATCH`). |
| `GetName()` | `ApplicationParams::Name`, or the executable's name: the per-user folder logs go to (see [Logs and crashes](#logs-and-crashes)). |

### The frame loop

Once running, each frame the `Application`:

1. Waits for the render thread to present the last frame and acquire the next image, so the input
   read next is as fresh as the frame allows (skipped while paused or minimized).
2. `Input::Update()` — snapshots current vs. previous key/mouse state.
3. Polls window events (which fan out through `OnEvent`).
4. Begins the frame: opens the frame's command list (engine-internal;
   `Renderer::IsFrameSkipped()` says when there is nothing to draw into). It waits for the render
   thread only when step 1 didn't, as in the first frame after a pause or a restore.
5. Calls `OnUpdate(deltaTime)` on every layer, bottom to top, between the start and the end of
   the game UI's frame (DingoUI, not with `GraphicsAPI::Headless`). Events posted with
   `PostEvent` are delivered just before and just after this step
   ([Your own event types](#your-own-event-types-v14)). Then calls `OnLateUpdate(deltaTime)` on
   every layer in the same order (v1.6), for work that needs the whole frame's updates done, such
   as sending network state. An event posted from `OnLateUpdate` arrives at the next frame's
   first delivery.
6. If ImGui is enabled, calls `OnImGuiRender()` on every layer.
7. Ends the frame: hands the command list to the render thread, which submits and presents it.

`deltaTime` is seconds since the previous frame.

#### In the background

The window is in the background while it is minimized (a `WindowResizeEvent` with a zero width or
height; an alt-tab out of exclusive fullscreen minimizes it too) or unfocused. What happens then is
set by `ApplicationParams::UpdateInBackground`, which `Application::SetUpdateInBackground` changes
at runtime (v0.7.2; v0.7.0 and v0.7.1 always paused while minimized, and never while unfocused):

- **Off (the default): the app pauses.** No `OnUpdate`, no `OnLateUpdate`, no `OnImGuiRender`, nothing renders, and
  `AssetManager` loads and hot-reload wait; an unfocused window keeps showing its last frame. The
  loop sleeps on window events, the paused time is left out of the `deltaTime`s after it, and audio
  keeps playing. The first frame runs even without focus, so a window that opens unfocused is not
  left blank.
- **On: layers keep updating**, for a game that must not stop there, such as one that pumps a
  network or a simulation in `OnUpdate`. They get the real `deltaTime`, and `AssetManager` carries
  on. An unfocused window renders as usual. A minimized one has no swap-chain image to render into,
  so its frames update but render nothing:
  - The loop waits on window events between updates instead of spinning, aiming at 60 a second;
    with Windows' default 15.6 ms timer it gets about 35.
  - Step 3 skips the frame (`Renderer::IsFrameSkipped()` is true), and steps 5–6 are skipped: no `OnImGuiRender`, no debug
    window.
  - `Renderer` uploads, clears and draws, `Renderer2D` and `Renderer3D` scenes and
    `SceneRenderer::Render` are no-ops, so a layer that renders inside `OnUpdate` needs no guard of
    its own. A dropped `Renderer::Upload` is not redone after the restore, so data written once
    belongs in a `BufferUpload::Direct` buffer.
  - `Window::GetWidth()`/`GetHeight()` read 0, so an aspect ratio worked out from them every frame
    divides by zero. `Window::GetAspectRatio()` keeps the last one (since v0.8.3; before, it returned
    NaN), and `Renderer2D::GetViewportSize()` keeps the swap chain's size.
  - The restore logs how many updates ran meanwhile.

Either way, every key and button edge reaches exactly one `OnUpdate`. After a pause, the first
`OnUpdate` sees what changed during it, gamepads included; the scroll and cursor motion an inactive
window collected meanwhile are dropped.

### Headless

`GraphicsAPI::Headless` starts the app with no window, graphics context, swap chain, renderers or
ImGui, and GLFW is never initialised, so it runs on a machine with no display or GPU, such as a
dedicated server or a CI job (v1.0):

```cpp
params.Graphics.GraphicsAPI = GraphicsAPI::Headless;
```

or, on any app's command line, `--graphics=headless`.

- `OnInitialize`, `OnAttach`, `OnDetach` and `OnDestroy` run as usual, and `Run()` calls every
  layer's `OnUpdate(deltaTime)` 60 times a second on average. The loop sleeps to a running
  deadline, so individual deltas vary with the OS timer (Windows' default ticks every 15.6 ms).
  There is no `OnImGuiRender`, no debug window and no window or input events (events posted
  with `PostEvent` are delivered as usual); `EnableImGui` and
  `EnableDebugOverlays` are ignored.
- There is no window to close, so `Close()` is the only way out of the loop. `RequestRestart`
  works, to or from Headless. Ctrl+C, `SIGTERM` (Linux) and a console close (Windows) end the run
  through `Close()` too, so `OnDetach` and `OnDestroy` run and the process exits with code 0; a
  second signal while it shuts down kills it at once. Windows allows a closing console about five
  seconds, then ends the process. A signal that was ignored at start-up (a job started in the
  background of a script) stays ignored.
- The `AssetManager`, `AudioEngine`, scenes, scripts and physics all work. `SceneManager::OnRender`
  does nothing. GPU resources can't be made: the `Texture`, `Shader`, `Sampler`, `Framebuffer`,
  `GraphicsBuffer`, `RenderPass`, `ComputePass` and `Font` factories return `nullptr` with one
  error, and an `AssetManager` load of a texture, shader or font logs one error and leaves the
  asset `Failed` (`Get*` returns `nullptr`). Meshes, materials and models still load, models
  without their textures, so mesh colliders, skeletons and animation clips work.
- `GetWindow()`, `GetGraphicsContext()`, `GetRenderer2D()`, `GetRenderer3D()` and
  `GetSceneRenderer()` must not be called (they assert in Debug), nor anything on `Renderer`.
  Check `Application::Get().IsHeadless()` in code a client and a server share.
- `Settings` work without the display part: `Capture` keeps its base's `Display`, `Apply` skips
  it, and a `SettingsSlot`'s display settings are read but unused.
- `Input` is never updated: every key, button and gamepad reads as up.
- Headless is the last `GraphicsAPI` value, so `GraphicsAPI{}` is Vulkan. Store a back-end by
  name, not by its integer value.

## Layers

A `Layer` is where your code lives. Subclass it and override the hooks you need:

```cpp
class GameLayer : public Layer
{
public:
    GameLayer() : Layer("Game Layer") {}   // pass a debug name to the base ctor

    void OnAttach() override {}                 // pushed onto the stack
    void OnDetach() override {}                 // removed / app shutting down
    void OnUpdate(float deltaTime) override {}  // once per frame
    void OnLateUpdate(float deltaTime) override {} // after every layer's OnUpdate
    void OnEvent(Event& e) override {}          // input/window events
    void OnImGuiRender() override {}            // only if EnableImGui == true
};
```

Layers update in push order; overlays sit on top. Multiple layers are handy for
separating, say, gameplay from a debug HUD.

## Input

Poll input anywhere (typically in `OnUpdate`) via the static `Input` class.

All state is a frame-coherent snapshot taken once per frame. The naming follows
the common convention and applies uniformly to keys, mouse buttons and gamepad
buttons (reworked in v0.5.1 — earlier versions had `Pressed`/`Down` swapped):

| Function | Meaning |
|---|---|
| `Is...Pressed(x)` | **Edge** — true only on the frame it became pressed ("just pressed"). |
| `Is...Down(x)` | **Held** — true every frame it is down. |
| `Is...Released(x)` | **Edge** — true only on the frame it was let go. |
| `Is...Up(x)` | Not held. |

Use `Down` for continuous actions (movement) and `Pressed` for one-shot actions
(jump, shoot, confirm).

Mouse extras: `GetMousePosition()` (window pixels, top-left origin, +Y down),
`GetMouseDelta()` (movement since last frame) and `GetMouseScrollDelta()`
(wheel movement this frame, +Y = up).

```cpp
void OnUpdate(float dt) override
{
    // Held: move while the key is down.
    if (Input::IsKeyDown(Key::A) || Input::IsKeyDown(Key::Left))  m_X -= speed * dt;
    if (Input::IsKeyDown(Key::D) || Input::IsKeyDown(Key::Right)) m_X += speed * dt;

    // Edge: fire once per press.
    if (Input::IsKeyPressed(Key::Space))
        Fire();

    if (Input::IsMouseButtonPressed(MouseButton::Left))
        Click();
}
```

Key codes live in `Key::` (`Key::Space`, `Key::Escape`, `Key::A`–`Key::Z`,
`Key::Left/Right/Up/Down`, `Key::Enter`, …) and mouse buttons in `MouseButton::`
(`MouseButton::Left`, `MouseButton::Right`, `MouseButton::Middle`).

For "press any key" screens, or to notice that the player switched from a gamepad back
to keyboard and mouse, use `IsAnyKeyPressed()` / `IsAnyKeyDown()` /
`IsAnyMouseButtonPressed()` / `IsAnyMouseButtonDown()` (v0.6.2).

### Cursor modes (v0.6.2)

`Input::SetCursorMode` controls the cursor for the whole window:

| Mode | Behaviour |
|---|---|
| `CursorMode::Normal` | Visible and free (default). |
| `CursorMode::Hidden` | Invisible over the window, still free to leave it. For a custom crosshair or gamepad play. |
| `CursorMode::Locked` | Invisible and confined, with unbounded motion. For mouse-look: read `GetMouseDelta()`. |

```cpp
void Capture() { Input::SetCursorMode(CursorMode::Locked); }
void Release() { Input::SetCursorMode(CursorMode::Normal); }

void OnUpdate(float dt) override
{
    if (Input::GetCursorMode() == CursorMode::Locked)
    {
        const glm::vec2 look = Input::GetMouseDelta() * m_Sensitivity;
        m_Yaw -= look.x;
        m_Pitch = glm::clamp(m_Pitch - look.y, -89.0f, 89.0f);
    }
}
```

- Changing the mode moves the cursor, so `GetMouseDelta()` reads zero for the next
  2 frames (also after a Locked window regains focus). Capturing never kicks the
  camera, and you don't need to skip frames yourself.
- While `Locked`, ImGui ignores the mouse, so the invisible cursor can't click debug
  widgets. `GetMousePosition()` is an unbounded virtual position until you unlock.
- While `Locked`, raw mouse motion (no OS pointer acceleration) is on wherever the
  platform supports it. Toggle it with `SetRawMouseMotion(bool)`, and query it with
  `IsRawMouseMotionSupported()`.
- On alt-tab the OS frees the cursor, and it is locked again when the window
  regains focus. The mode itself never changes on its own. If your game pauses on
  focus loss, handle `WindowFocusEvent` (see [Events](#events)) and set `Normal`
  there, or the pause menu comes back with a locked cursor.
- The debug window's **F5** Input tab shows the current mode, focus and raw-motion
  state. The test app's **Cursor Test** (`--test=Cursor`) lets you try all three.

### Input and the UI (v1.0)

The debug UI and the game UI take the presses meant for them, so a click on a button doesn't also
fire the gun.

- **ImGui wins.** While an ImGui window holds the mouse (the pointer is over it, or a widget is
  being dragged), a mouse press or scroll is marked `Handled` before it reaches your layers, and
  the button reads as up to every `Input` query until it is released, the release frame included.
  The keyboard is held only while a widget is active (a text field being typed into) or a modal is
  open, not because a window has focus, so an always-visible debug panel doesn't eat your
  controls. Presses that started before ImGui took the device stay yours, releases always reach
  the game, and the F3–F9 debug keys answer either way. ImGui reports this a frame late, so a
  press can reach the game on the frame the pointer first enters a window.
- **`ImGuiParams::BlockGameInput`** (default `true`) turns this off when `false`: for a tool whose
  game view is itself an ImGui window, where ImGui always holds the mouse.
- **`UI::WantsKeyboard()` and `UI::WantsMouse()`** (`DingoEngine/UI/UI.h`, v1.5) say whether ImGui
  holds the keyboard or the mouse, with the same frame-late answer as above. Call them from
  `OnUpdate` to skip a shortcut while a text field or a Ctrl-clicked slider is being typed into,
  most of all when `BlockGameInput` is `false`. Both are `false` while the ImGui backend isn't
  running (`EnableImGui` and `EnableDebugOverlays` both `false`, or headless).
- **DingoUI** (`ApplicationParams::DingoUI`, a `DingoUIParams`; `Enabled` by default) sits under
  ImGui and over the overlays you push in the constructor or `OnInitialize`: a press or scroll over
  one of its blocking panels is marked `Handled`. Both engine layers are pushed at the end of
  start-up, so an overlay you push later (from `OnUpdate`, say) sits above them and sees a press
  first; the polled `Input` queries are protected either way. `DingoUI::IsPointerOverUI()` and `DingoUI::IsCapturingInput()` say whether it has the
  pointer; both are `false` headless or with `Enabled = false`.

```cpp
ApplicationParams params{
    .EnableImGui = true,
    .ImGui = { .BlockGameInput = false },   // the game view is an ImGui window
    .DingoUI = { .Enabled = true },
};
```

### Gamepads (v0.5.1)

Controllers are polled every frame; any device GLFW recognises as a gamepad
(XInput pads, DualShock/DualSense, most USB/Bluetooth pads) works out of the
box. Up to 16 pads are tracked; every call takes an optional gamepad index
defaulting to `0` (the first pad).

```cpp
if (Input::IsGamepadConnected())
{
    glm::vec2 stick = Input::GetGamepadLeftStick();   // radial deadzone, +Y down
    m_Velocity = glm::vec3(stick.x, 0.0f, stick.y) * speed;

    if (Input::IsGamepadButtonPressed(GamepadButton::A))
        Jump();

    float aim = Input::GetGamepadAxis(GamepadAxis::RightTrigger); // 0..1
}
```

- Buttons (`GamepadButton::`): `A/B/X/Y` (with `Cross/Circle/Square/Triangle`
  aliases), `LeftBumper/RightBumper`, `Back/Start/Guide`,
  `LeftThumb/RightThumb`, `DPadUp/Down/Left/Right` — same
  `Pressed/Down/Released` split as keys.
- Axes (`GamepadAxis::`): `LeftX/LeftY/RightX/RightY` in [-1, 1] and
  `LeftTrigger/RightTrigger` remapped to [0, 1]. `GetGamepadAxis` applies the
  deadzone (default 0.15, tune via `SetGamepadDeadzone`); `GetGamepadAxisRaw`
  does not. `GetGamepadLeftStick/RightStick` return a deadzone-filtered
  `glm::vec2`.
- Connection changes arrive as `GamepadConnectedEvent` /
  `GamepadDisconnectedEvent` (see Events below), which carry the slot id plus
  the detected `GetGamepadType()` and `GetGamepadName()` — ready to use inside
  the handler. These fire only for changes after startup — a pad already
  plugged in at launch produces no event, so check `IsGamepadConnected` for
  the initial state. The same `Input::GetGamepadName`/`GetGamepadType`
  (`Xbox` / `PlayStation` / `Nintendo` / `Steam` / `Unknown`, detected from
  the USB vendor id with a name fallback) cover polling, e.g. for
  button-prompt glyphs.

**Rumble (v0.8.3).** `Input::SetGamepadRumble(lowFrequency, highFrequency, seconds, gamepad)`
runs the pad's two motors, each from 0 to 1 (`lowFrequency` the heavy left one, `highFrequency`
the light right one), for `seconds`; setting it again replaces the last, and `StopGamepadRumble`
or 0 seconds stops it. It stops on time even while the app is paused in the background, and when
the app closes.

```cpp
void Player::OnHit()
{
    Input::SetGamepadRumble(0.6f, 0.3f, 0.25f);   // a short thump on pad 0
}
```

**Simulated pads.** For tests and demos, `Input::SetGamepadSimulated(slot, true)`
makes a slot a pad you feed from code: it reads connected at once ("Simulated Gamepad", type
`Unknown`, everything up), and a real pad in that slot is ignored until you turn it off again: it sends
no events and gets no rumble (the
slot is then polled from the device from the next frame; no connect or disconnect event is sent either
way). `Input::SetSimulatedGamepadButton` and `SetSimulatedGamepadAxis` set what the pad reports. They
take effect at the next frame's input snapshot, like a real pad being polled: a press set in `OnUpdate`
of frame N reads as `IsGamepadButtonPressed` in frame N + 1, DingoUI's navigation sees it too, and the
value stays until it is set again. `IsGamepadSimulated(slot)` says whether a slot is simulated. It
needs a window: a [headless](#headless) app takes no input snapshot, so the setters never reach it. A
graphics-API restart turns simulation off.

```cpp
Input::SetGamepadSimulated(0, true);
Input::SetSimulatedGamepadButton(GamepadButton::A, true);        // pressed edge next frame
Input::SetSimulatedGamepadAxis(GamepadAxis::LeftX, 1.0f);        // raw; the deadzone applies in the getters
// ... later, to hand the slot back to the device:
Input::SetGamepadSimulated(0, false);
```

GLFW's gamepad API is input only, so rumble goes around it. On Windows, Xbox-compatible pads rumble
through XInput, and DualShock 4 and DualSense pads (Edge included) on a USB cable through their
own output report (#326). On Linux any pad whose driver offers rumble does: `xpad` and the
`hid-playstation` and `hid-sony` drivers all do, over USB and Bluetooth, if the user can write to
the pad's `/dev/input/event*` node, which desktop systems allow the logged-in user. On any other pad,
or platform, it does nothing and returns false;
`Input::IsGamepadRumbleSupported(gamepad)` says which, e.g. to hide a VIBRATION setting. The F5
Input tab has a button to try each motor.

## Events

Beyond polling, layers receive discrete events through `OnEvent`. Events propagate
**top-down** (overlays first); setting `Handled` stops further propagation. Use an
`EventDispatcher` to route by type:

```cpp
void OnEvent(Event& e) override
{
    EventDispatcher dispatcher(e);
    dispatcher.Dispatch<WindowResizeEvent>(DE_BIND_EVENT_FN(OnResize));
    dispatcher.Dispatch<KeyPressedEvent>(DE_BIND_EVENT_FN(OnKeyPressed));
}

// Return true to mark the event handled (stops it reaching lower layers).
bool OnResize(WindowResizeEvent& e)
{
    RebuildCamera(e.GetWidth(), e.GetHeight());
    return false;   // let others see it too
}

bool OnKeyPressed(KeyPressedEvent& e)
{
    if (e.GetKeyCode() == Key::P) TogglePause();
    return false;
}
```

`DE_BIND_EVENT_FN(fn)` wraps a member function as the callback. Event types include
`WindowResizeEvent`, `WindowFocusEvent` (v0.6.2), `KeyPressedEvent`,
`KeyReleasedEvent`, `KeyTypedEvent`, `MouseButtonPressedEvent`, and `MouseButtonReleasedEvent`.
`KeyTypedEvent::GetCodepoint()` is one typed character (UTF-32) after the keyboard layout, dead keys and
IME, also for a held key's repeats: use it for text, and `KeyPressedEvent` for keys. A DingoUI
[text field](game-ui.md#text-fields) that is being edited marks both handled. The application
handles `WindowCloseEvent` itself (it stops the loop) and marks it handled, so layers never see it;
finish up in `OnDetach`. Ctrl+C in the terminal, `SIGTERM` (Linux) and a console close (Windows)
stop a windowed app the same way, through `Close()`, as they do a [headless](#headless) one.

`WindowFocusEvent::IsFocused()` tells you whether the window gained or lost focus, which
is the natural place to auto-pause and release a locked cursor. To poll instead, use
`Application::Get().GetWindow().IsFocused()`.

```cpp
bool OnFocus(WindowFocusEvent& e)
{
    if (!e.IsFocused() && m_State == State::Playing)
    {
        Input::SetCursorMode(CursorMode::Normal);
        Pause();
    }
    return false;
}
```

> For most gameplay, polling with `Input` is simpler than handling key events. Reach
> for events when you need the exact press/release moment, repeat counts
> (`KeyPressedEvent::IsRepeat()`), or window-level notifications like resize.

### Your own event types (v1.4)

A layer, an engine system or a game can add its own event type and post it with `PostEvent`
(`DingoEngine/Events/EventQueue.h`). Use one for a notification several layers care about, such
as "level finished" or "player died"; a call between two pieces of code that already know each
other stays a plain function call.

```cpp
class LevelFinishedEvent : public Event
{
public:
    explicit LevelFinishedEvent(uint32_t level) : m_Level(level) {}
    uint32_t GetLevel() const { return m_Level; }

    DE_CUSTOM_EVENT_CLASS(LevelFinishedEvent)
    DE_EVENT_CLASS_CATEGORY(None)

private:
    uint32_t m_Level;
};

PostEvent(std::make_unique<LevelFinishedEvent>(3));   // from any thread

void OnEvent(Event& e) override
{
    EventDispatcher dispatcher(e);
    dispatcher.Dispatch<LevelFinishedEvent>(DE_BIND_EVENT_FN(OnLevelFinished));
}
```

- `DE_CUSTOM_EVENT_CLASS(Name)` gives the class its own type id (`GetStaticTypeId()`,
  `GetTypeId()`), which `EventDispatcher` matches on; no central list names it.
  `GetEventType()` returns `EventType::Custom` for every such class, so route with the dispatcher
  or compare `GetTypeId()`, not `GetEventType()`. `EventCategory` is a fixed set; most custom
  events use `None`.
- A posted event holds values or never-reused ids (an entity's `UUID`, `Mesh::GetId()`), never
  pointers: it is delivered later, when what a pointer named may be gone.
- `PostEvent` only queues the event, from any thread. The main thread delivers the queue at fixed
  points in each frame, in posting order:
  1. after `AssetManager` finishes loads and polls hot-reload, before the layers' `OnUpdate`;
  2. after every layer's `OnUpdate`, before the game UI's layout and `OnImGuiRender`.

  The same two points run in a [headless](#headless) app's loop, and while the app is paused in
  the background the queue is delivered once per loop iteration, after the window's events. An
  event posted while the queue is delivered (from an `OnEvent`, say) waits for the next point.
  Events still queued when the app shuts down, before `OnDetach`, are dropped.
- A posted event reaches **every** layer, top-down (overlays first); `Handled` does not stop it.
  Window and input events keep their immediate, top-down, stop-at-`Handled` delivery.
- These delivery points are part of the 1.x timing promise ([versioning](versioning.md)).

## Limits

- One window, one `Application` and one graphics back-end per run; `RequestRestart` rebuilds the
  app to change the back-end.
- A headless app can't load GPU assets and has no `Input`; its loop averages 60 updates
  a second ([Headless](#headless)).
- Rumble works on Xbox-compatible pads and wired PlayStation pads on Windows, and on Linux
  ([Gamepads](#gamepads-v051)). A PlayStation pad on Bluetooth gets none on Windows: its first output
  report switches it to input reports DirectInput can't read, and two identical PlayStation pads
  there may have their rumble swapped, since Windows names no link between a GLFW joystick and its
  device. Up to 16 pads are tracked.
- Both fullscreen modes are GLFW fullscreen windows, which an alt-tab minimizes. Exclusive
  fullscreen switches the display mode on the window's monitor only.
- A crash report is a backtrace on Linux (none under AddressSanitizer) and a minidump on Windows;
  neither is uploaded anywhere ([Logs and crashes](#logs-and-crashes)).
- The VSync limits above apply: "off" can stay capped on some drivers and D3D compositors.
- Update ordering is variable-step: `OnUpdate` gets the frame's delta. `Scene` scripts have a
  fixed-step hook ([Scenes & ECS](scenes-and-ecs.md#behaviours-scriptableentity)), layers do not.

---

Next: [2D Rendering](rendering-2d.md).
