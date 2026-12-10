**简体中文** | [English](ROOT_LAYOUT.en.md) | [日本語](ROOT_LAYOUT.ja.md)

# GakuLoader 数据根目录与显式迁移

代理 `version.dll` 仍位于 `gakumas.exe` 同级目录。全新安装时，宿主仅从 `GakuLoader/plugins/` 发现插件，从 `GakuLoader/Configs/gakuloader.ini` 读取可选配置，并将日志写入 `GakuLoader/Logs/gakuloader.log`。`gakuloader.runtime.localRoot` 为 `GakuLoader`；路径服务基于该根目录为各插件派生归属各自的 `Configs`、`PluginData`、`UserData`、`Logs`、`Cache` 和 `Temp` 目录分类。`tools` 也位于该根目录下。C ABI 本身保持不变。

提供可选 `<pluginId>.web-panel/v1` Web 面板的插件（例如 GakuMotion）还需要在 `version.dll` 同级目录放置 `WebView2Loader.dll`，并将插件自身打包的已编译 Web UI 目录放入 `GakuLoader/plugins/`（例如 `GakuLoader/plugins/GakuMotion.UI/`）。GakuLoader Manager 本身仍基于 ImGui。浏览器用户数据会创建在 `GakuLoader/WebView2/Shared/` 下，而非插件资产目录内部。这些运行时文件不会改变插件发现机制或既有 C ABI；详见 [WebView2 构建与打包](webview2-build.md)。

加载器不会自动扫描、复制、删除或迁移旧的 `gakumas-local` 数据或旧版根目录 INI。若需迁移现有环境，请先关闭游戏并做好独立备份，再显式将核对过的 `gakuloader.ini` 复制到新的 `Configs` 目录，并将目标插件 DLL 复制到新的 `plugins` 目录。未经核对切勿合并或覆盖已有文件。插件数据及旧版 Localify 资源必须遵循各插件文档说明的迁移流程；仅更改宿主根目录不会转移或选中插件自身的数据。在确认迁移后的安装运行正常前，请保留原始数据。

`GakuBurstBridge.dll` 与 `GakuMotion.VmdImporter.Native.dll` 是 Motion 的伴生辅助库，而非宿主插件。它们可以存放在 `plugins` 目录中，但会被排除在插件发现之外，仅由其使用方按需加载。
