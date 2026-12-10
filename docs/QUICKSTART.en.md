[简体中文](QUICKSTART.md) | **English** | [日本語](QUICKSTART.ja.md)

# Quickstart

GakuLoader is a native plugin host for *Gakuen Idolmaster* (PC DMM): `version.dll` in the game root forwards system version APIs and manages plugin lifecycles. For plugin authors, see [Plugin Development Guide](PLUGIN_DEVELOPMENT.md).

## Installation

Exit the game completely and back up any existing host files first. Place the built `build/version.dll` and the side-by-side `WebView2Loader.dll` into the game root directory alongside `gakumas.exe`; place plugins and their bundled Web UI assets (such as `GakuMotion.UI/` shipped by GakuMotion) into `GakuLoader/plugins/`. GakuLoader Manager still uses ImGui and only reads plugin-provided asset entry points via the `<pluginId>.web-panel/v1` service to render WebView2 in the plugin content area. For offline host packaging, see [WebView2 Build & Packaging](webview2-build.md).

```text
<Game Root Directory>/
├── gakumas.exe
├── version.dll                    GakuLoader
├── WebView2Loader.dll             WebView2 SDK loader (not the Evergreen Runtime)
└── GakuLoader\
    ├── Configs/gakuloader.ini     # Host settings (optional)
    ├── Logs/gakuloader.log        # Host log
    ├── WebView2\Shared\           # Shared browser user data, created at runtime
    └── plugins\
        ├── GakuMotion.dll
        ├── GakuMotion.UI\         # Offline React assets packaged by GakuMotion
        └── GakuLocalify.dll
```

`GakuLoader/Configs/gakuloader.ini` (all entries optional):

```ini
[plugins]
; Filenames are case-insensitive; enabled by default, skipped only when explicitly false
SomePlugin.dll=false

[hotkeys]
; Legacy key format <pluginId>.<actionId>; applies on unique match, empty unbinds
gakumotion.show-gui=Ctrl+Shift+M

[diagnostics]
; Enable to record more detailed diagnostic traces
trace=false

[host]
; Enable when a separate console window is needed
console=false
; Manager always uses ImGui. webview2 is only for plugin content areas that support web panels; imgui disables plugin web panels.
; Warns and falls back to ImGui in the Manager content area if Runtime/loader/UI assets are missing.
ui=webview2

[webview]
; Default (omitted or auto) aligns with the game/system GPU adapter; set to default to use WebView2's default adapter
gpu=auto

[log]
; debug | info (default) | warn | error
level=info

[startup]
; Timeout in ms to wait for plugins to become ready at the startup boundary; default: infinite
boundary_wait_ms=infinite

[appearance]
theme=Dark
scale=100
; en / zh-Hans / zh-Hant / ja; defaults to the Windows UI language
language=en
```

Manual edits to the configuration take effect after restarting the game; settings marked as immediate in Manager apply directly. Plugins do not support hot reload. `[plugins]` skips disabled entries before `LoadLibrary` while leaving files untouched on disk; `true/false`, `yes/no`, and `1/0` are supported, and empty values keep the default enabled state. `[hotkeys]` binds physical keys: if two owners claim the same combination, both are disabled and flagged as a conflict in the F1 Manager without silently double-triggering; `F1` is reserved by the Loader. Legacy data is not imported automatically; back up before migrating and follow each plugin's explicit migration guide.

Back up any existing `version.dll` and configuration before first-time installation. To uninstall, exit the game and remove the Loader's `version.dll`; if another proxy was present previously, restore its original backup. Plugins and configs may be kept.

## Manager Settings

Press **F1** to open the Manager, which provides four tabs in order:

- **Plugin List**: Registered plugins, versions, lifecycle states, and panels. "Activating" indicates the plugin has been activated and is waiting for runtime readiness; "Ready" indicates runtime callbacks are ready. Entries that are not ready yet show a spinner; "Failed" means failure and does not trigger automatic retries.
- **Appearance**: Theme, UI Scale, and language (`简体中文` / `繁體中文` / `日本語` / `English`), applied and saved immediately. The language is forwarded to opted-in plugins via an optional service; other plugins retain their own UI language. Matching versions of GakuLocalify are integrated, while game translation and asset selection remain independent.
- **Hotkeys**: Click the combo box or edit button to enter a key combination or record physical keys; supports unbinding and resetting to plugin defaults. Changes apply and save immediately. `F1` is reserved, and conflicting items pause triggering until reassigned. Saved entries distinguish dots and case in IDs and take precedence over legacy `pluginId.actionId` entries; legacy entries matching multiple actions are ignored and logged. "Reset to default" follows the plugin's currently declared default and does not delete legacy entries. Manually edited INI hotkeys require a restart; see [Hotkey Configuration](../wiki/Configuration.md#hotkeys-段) for format details.
- **Settings**: Console, diagnostic tracing, and enable toggles for discovered plugin DLLs—all take effect on the next game launch, including disabled or rejected DLLs. Motion's importer and BurstBridge are companion libraries and are not listed as standalone plugins.

When UI Scale or monitor DPI changes, fonts are re-rasterized off-frame at actual pixel dimensions. Full CJK font atlases are capped at 54px and 256 MiB RGBA; exceeding the limit keeps the last usable scale and displays a notice. The language service does not automatically translate third-party plugin text.

## Appearance

Under **Manager → Appearance → Theme** in the F1 Manager, you can choose `Dark`, `Sapphire`, `Paper & Ink`, `Apple Light`, or `Apple Dark`.
Appearance and scale take effect immediately and are saved to `[appearance]` in `gakuloader.ini`; the two Apple themes correspond to `theme=AppleLight` / `theme=AppleDark`, and scale is saved as a percentage such as `scale=100`.
Plugins share the host's ImGui theme, so GakuMotion switches along with it.

The Apple-style skins refer to [Apple Design Resources](https://developer.apple.com/cn/design/resources/) and [apple-design skill](https://github.com/emilkowalski/skills/tree/main/skills/apple-design):
they use neutral layering, blue accents, rounded controls, clear hover/pressed feedback, and DPI-scaled spacing.
They are currently solid ImGui-rendered surfaces without background blur or Liquid Glass rendering, and do not bundle SF Pro or SF Symbols assets.

## Verifying Host Startup

`GakuLoader/Logs/gakuloader.log` should contain, in order:

```text
Roots ready: gameRoot=... localRoot=...; native plugin activation starts before the game runtime
Scanning ...\GakuLoader\plugins (GakuLoader ABI v1)
Activated GakuMotion v... (native; runtime callbacks deferred)
Runtime ready on thread=...; dispatching onRuntimeReady (metadata/hooks only)
Frame readers ready; Unity window messages will drive actor-independent work
Successfully hooked CampusActorController::LateUpdate (...)
[DesktopUI] independent Win32/D3D11 control window ready ...
```

The Desktop control window title is `GakuLoader`; the plugin list displays discovery, activation, and runtime states. The frame pump is decoupled from actors: `onTick` advances even on screens without actors such as Title or Login, while `onActorTick` runs only when a live actor exists. Entering a scene with an actor for the first time logs:

```text
First LateUpdate intercepted on actor ...; actor tick active.
```

DLL discovery, plugin activation, and frame/actor processing are three distinct milestones; UI readability, subtitles, and motions still require in-game verification.

## Troubleshooting and Exit

| Symptom | What to check |
|---|---|
| No `Scanning` line | Verify `version.dll` is in the game root and was not replaced by another proxy or antivirus |
| Plugin is not `Activated` | Verify the DLL exports `GakuPlugin_Query` and matches ABI/size; the log records the rejection reason |
| `diagnostic boundary unavailable` | Affects only Unity log isolation; plugins continue running normally and no action is needed unless diagnosing log forwarding |
| Hotkey does not trigger | Check whether `[hotkeys]` was cleared or conflicts with another plugin (shown in the F1 Manager) |
| Legacy DLL logs only `rebuild against GakuPlugin.h` | The DLL uses the removed GML ABI and must be rebuilt against the current header |
| Control window closed but game is still running | Closing the control window via `X` / `Alt+F4` hides it to the tray (or minimizes if tray is unavailable); exit the game through the game's own quit option |

Normal shutdown follows the game's exit flow: Desktop presentation stops first, then plugin `shutdown` is called in reverse order, and each plugin's hooks, tasks, and hotkeys are reclaimed. A watchdog remains as a forced-termination fallback; plugin cleanup is not guaranteed on forced exit, so do not rely solely on exit callbacks to persist unique data.

The diagnostic boundary (`DebugLogHandler.Internal_Log` / `Internal_LogException`) performs local isolation only: it does not forward to official sinks and does not alter networking or other telemetry. Installation failure only logs a `WARN`.

## Building from Source

Install VS 2022 / MSVC v143 or VS 2026 / MSVC v145 with the Desktop development with C++ workload and a Windows SDK.
Run from the repository root:

```powershell
.\build.ps1
.\examples\minimal-plugin\build.ps1
.\examples\minimal-plugin\verify.ps1
.\tools\test-docs.ps1
```

`build.ps1` locates MSBuild via `vswhere`, builds `GakuLoader.vcxproj`, and automatically selects an installed v143/v145 toolset.
Release outputs `build/version.dll`, Debug outputs `build/debug/version.dll`, and vendored `WebView2Loader.dll` is copied alongside each. Both are local-only builds;
optional `-OutputDll` copies the candidate DLL and loader without auto-discovering a game directory or deploying automatically. The full solution entry point is `GakuLoader.slnx`.
Offline host packages are created with `.\tools\package-release.ps1` (containing only `version.dll` and `WebView2Loader.dll`); GakuMotion's frontend is built and packaged in the GakuMotion repository, while `frontend/` in the Loader repository retains only an isolated Manager prototype—see [WebView2 Build & Packaging](webview2-build.md).

Minimal plugin verification uses a synthetic host and does not depend on the game, Loader build, or MinGW. Full host tests require additional cross-compiler fixtures;
see [Building & Testing](../wiki/Building.md). Fixtures, WARP, and synthetic host checks do not replace actual in-game behavior verification.

For matching installation, upgrade, and rollback procedures, see [Installation & Uninstallation](../wiki/Installation.md); for all chapters, see [Wiki Home](../wiki/Home.md).

[All Docs](README.en.md) · [Project Home](../README.en.md)
