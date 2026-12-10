[简体中文](ROOT_LAYOUT.md) | **English** | [日本語](ROOT_LAYOUT.ja.md)

# GakuLoader data root and explicit migration

The proxy `version.dll` stays beside `gakumas.exe`. On a fresh installation the host discovers plugins only in `GakuLoader/plugins/`, reads its optional settings from `GakuLoader/Configs/gakuloader.ini`, and writes its log to `GakuLoader/Logs/gakuloader.log`. `gakuloader.runtime.localRoot` is `GakuLoader`; the paths service derives plugin-owned `Configs`, `PluginData`, `UserData`, `Logs`, `Cache`, and `Temp` categories from this root. `tools` is also under this root. The C ABI itself is unchanged.

Plugins that expose an optional `<pluginId>.web-panel/v1` web panel (such as GakuMotion) additionally require `WebView2Loader.dll` beside `version.dll` and their own compiled web UI directory packaged by the plugin itself under `GakuLoader/plugins/` (for example `GakuLoader/plugins/GakuMotion.UI/`). The GakuLoader Manager itself remains ImGui. Browser user data is created under `GakuLoader/WebView2/Shared/`, not inside plugin asset directories. These runtime files do not change plugin discovery or the existing C ABI; see [WebView2 build and packaging](webview2-build.md).

The loader does not automatically scan, copy, delete, or migrate old `gakumas-local` data or the old root INI. To migrate an existing setup, close the game, make an independent backup, and explicitly copy a reviewed `gakuloader.ini` into the new `Configs` directory and intended plugin DLLs into the new `plugins` directory. Do not merge or overwrite existing files without review. Plugin data and legacy Localify assets must follow each plugin's own documented migration procedure; a host root change alone does not transfer or select a plugin's data. Retain the original data until the migrated installation has been verified.

`GakuBurstBridge.dll` and `GakuMotion.VmdImporter.Native.dll` are Motion auxiliary libraries, not host plugins. They may reside in `plugins` but are excluded from plugin discovery and loaded only by their consumer.
