# 配置文件

`GakuLoader/Configs/gakuloader.ini` 位于 Loader 数据根的 Configs 目录，用于设置界面外观、插件启闭、热键绑定与调试选项。所有段落与键值均为可选，文件不存在时加载器完全按默认值运行。

---

## 完整配置示例

```ini
; gakuloader.ini - GakuLoader 配置文件

[appearance]
; 界面主题：Dark | Sapphire | PaperAndInk | AppleLight | AppleDark（默认 Dark）
theme=Dark
; 界面缩放比例：百分比整数，范围 50 到 300（默认 100，即 1.0x 原始缩放）
scale=100
; 界面语言：en | zh-Hans | zh-Hant | ja（默认自动匹配系统区域语言，回落为 en）
language=zh-Hans

[plugins]
; 禁用指定插件。文件名不区分大小写。
; 设为 false、0 或 no 会在 LoadLibrary 之前跳过加载，文件仍保留在磁盘上。
SomePlugin.dll=false

[auxiliary]
; 声明位于 GakuLoader/plugins/ 顶层的原生伴生/辅助 DLL（文件名不区分大小写）。
; 设为 true、1 或 yes 时，加载器在扫描阶段直接跳过，不将其当作插件加载或执行 DllMain。
; 若将伴生库放入 GakuLoader/plugins/libs/ 子目录，则无需在此配置，扫描器默认不会进入该子目录。
SomeNativeHelper.dll=true

[hotkeys]
; 推荐在 F1 窗口的可视化 Hotkeys 面板中修改，系统会自动保存为高精度键名：
; v2:<pluginId十六进制>:<actionId十六进制>=<组合键> 或 <default>
; 同时也兼容旧版直接指定名称格式（仅在全进程唯一匹配时生效）：
gakumotion.show-gui=Ctrl+Shift+M
; 等号右边留空表示完全解绑该快捷键：
example.action=

[host]
; 设为 true 会在启动时调用 AllocConsole 打开控制台黑窗口，实时打印运行日志（默认 false）
console=false
; 插件内容区 UI 模式：webview2（默认，启用 WebView2 插件面板）| imgui（禁用插件 WebView2 面板）
; 注意：GakuLoader Manager 本身始终使用 ImGui
ui=webview2

[webview]
; WebView2 GPU 适配器对齐模式：默认（留空或 auto）对齐游戏/系统主独立 GPU 适配器；
; 设为 default 时交由 WebView2/Edge 使用系统默认适配器
gpu=auto

[log]
; 宿主与日志门槛级别：debug | info（默认）| warn（或 warning）| error
level=info

[startup]
; Unity 启动边界最长等待毫秒数：默认 infinite（等待所有插件完成 activate 与 onRuntimeReady，或收到退出请求）
; 可设为十进制非负整数毫秒值（例如 5000），非法值或超出 DWORD 上限均回落为 infinite
boundary_wait_ms=infinite

[diagnostics]
; 设为 true 会开启崩溃追踪，并在发生崩溃时生成 GakuLoader/Logs/crash.log（默认 false）
trace=false
```

修改配置文件后，需要重启游戏才能生效。若在 F1 界面中调整外观或热键，相关设置会立即生效并自动保存到此文件中。

---

## 布尔值与数值解析规则

- **布尔值**：`true`、`1`、`yes` 解析为真；`false`、`0`、`no` 解析为假（不区分大小写）。
- **缺省与错误容忍**：未填或无法识别的值保持默认行为，不会因拼写疏漏误关插件。

---

## 各配置段说明

### `[appearance]` 段

本段控制 F1 桌面控制窗口的视觉外观与语言偏好：

- `theme`：可选以下 5 套预设主题（不区分大小写）：
  - `Dark`（默认）：经典深色主题。
  - `Sapphire`：蓝宝石暗调主题。
  - `PaperAndInk`：纸墨明亮浅色主题。
  - `AppleLight`：清爽浅色主题。
  - `AppleDark`：深空灰暗色主题。
- `scale`：整型百分比（有效范围 `50` 到 `300`，默认 `100` 即 1.0x）。用于根据屏幕 DPI 与个人习惯调整文字与控件大小。系统会根据该比例自动栅格化矢量字体。
- `language`：界面语言代码（可选 `en`、`zh-Hans`、`zh-Hant`、`ja`）。
  > **注意**：此项用于设置 GakuLoader 控制面板以及调用了 `gakuloader.language` 服务的插件 UI 语言。游戏内卡面、剧情与界面的文本汉化属于汉化插件的独立职能，不受此项控制。

### `[plugins]` 段

本段用于单独禁用不需要加载的插件：

- 检查在 `LoadLibraryExW` 之前执行。被禁用的 DLL 不会被载入进程内存，其 `DllMain` 也不会执行。
- 键名为插件文件名（如 `GakuMotion.dll`），不区分大小写。

### `[auxiliary]` 段与 `plugins/libs/` 目录约定

部分插件需要携带非插件入口的原生辅助/伴生 DLL（例如底层编解码库、原生桥接模块等）。为避免加载器将其误判为缺少 `GakuPlugin_Query` 导出的损坏插件，推荐使用以下两种方式之一进行组织：

- **`GakuLoader/plugins/libs/` 子目录约定（推荐）**：将伴生 DLL 统一放入 `GakuLoader/plugins/libs/` 目录中。GakuLoader 插件扫描器仅扫描 `plugins/` 顶层目录，不会递归进入 `libs/`，因此无需额外配置即可由所属插件按路径自行按需加载。
- **`[auxiliary]` 配置段**：当伴生 DLL 因历史路径或第三方打包原因必须留在 `GakuLoader/plugins/` 顶层目录、且所属插件尚未通过 `GakuPluginMetadataV1::auxiliaryDlls` 元数据声明时，可在 `[auxiliary]` 段中将该文件名设为 `true`（或 `1` / `yes`，文件名不区分大小写）。加载器会在发现阶段跳过该文件，不执行 `LoadLibraryExW` 或 `GakuPlugin_Query` 探测。
  - 若需临时取消伴生标记，删除对应键值或设为 `false` 并重启游戏即可。
  - 宿主已知内置伴生库（如 `GakuBurstBridge.dll`、`GakuMotion.VmdImporter.Native.dll`）及插件在 `GakuPlugin_QueryMetadata` 中声明的 `auxiliaryDlls` 也会自动按伴生库处理。

### `[hotkeys]` 段

本段用于管理插件快捷键绑定。整段最大长度为 32768 个字符：

- **推荐修改方式**：按 **F1** 打开控制窗口，在 **Hotkeys** 页签中直接点击组合键或“修改”按钮进行可视化录入。界面修改立即生效，并自动按高精度格式保存回 INI 文件。
- **高精度格式**：`v2:<pluginId十六进制>:<actionId十六进制>=<按键组合>`。由 F1 界面自动维护，区分原始标识符大小写与点号。等号后为 `<default>` 时表示跟随插件升级后的默认按键。
- **旧版格式兼容**：`<pluginId>.<actionId>=<按键组合>`。不区分大小写，但仅在当前注册的动作中唯一匹配时生效；若存在歧义则忽略该项并在日志中提示，避免误绑定。
- **按键解绑**：等号右侧留空即表示彻底解除绑定。
- **支持的按键语法**：
  - 修饰符（用 `+` 连接，不区分大小写）：`Ctrl`, `Shift`, `Alt`, `Win`
  - 字母与数字：`A` - `Z`, `0` - `9`
  - 功能键：`F1` - `F24`
  - 常用控制键：`Space`, `Tab`, `Enter` / `Return`, `Esc` / `Escape`, `Backspace`, `Insert`, `Delete` / `Del`, `Home`, `End`, `PageUp`, `PageDown`, `Up`, `Down`, `Left`, `Right`
  - 符号键：`Comma`, `Period`, `Minus`, `Plus`, `Equal`, `Slash`, `Backslash`, `Semicolon`, `Quote`, `LeftBracket`, `RightBracket`, `Grave`
- **保留按键**：**F1 键被加载器保留用于呼出/隐藏控制面板，插件不能注册 F1**。
- **冲突处理**：两个插件注册相同按键时，双方均不会触发，并在界面中标记为 `conflict`。在 F1 界面重新改键即可恢复。

### `[host]`、`[webview]`、`[log]`、`[startup]` 与 `[diagnostics]` 段

- `[host] console`：设为 `true` 时，会在游戏启动时通过 `AllocConsole()` 弹出一个名为 `GakuLoader` 的黑窗口，实时输出加载器与各插件的合并日志，便于即时调试（默认 `false`）。
- `[host] ui`：控制支持 `<pluginId>.web-panel/v1` 的插件内容区呈现方式（不区分大小写，需重启游戏生效）。默认为 `webview2`（任意非 `imgui` 值均启用 WebView2 面板，浏览器用户数据位于 `GakuLoader/WebView2/Shared/`）；设为 `imgui` 时禁用插件 WebView2 面板并回退 ImGui。Manager 主体始终保持原生 ImGui。
- `[webview] gpu`：控制 WebView2 环境的 GPU 适配器对齐策略（不区分大小写）。默认为对齐游戏/系统 GPU 适配器（向 WebView2 传递 `--use-angle=d3d11 --use-adapter-luid=...`）；显式设为 `default` 时关闭宿主的适配器对齐，由 WebView2 自行选择适配器。
- `[log] level`：设置写入 `GakuLoader/Logs/gakuloader.log` 与控制台的最低日志级别，可选 `debug`、`info`（默认）、`warn`（或 `warning`）、`error`（不区分大小写，自动忽略首尾空白；无法识别时回落为 `info`）。
- `[startup] boundary_wait_ms`：设置启动边界阻塞等待所有插件完成 `activate` 与 `onRuntimeReady` 的最大毫秒数，默认为 `infinite`（无限等待直至完成或收到退出请求）。可填写非负十进制整数（毫秒）；`infinite`（不区分大小写）、空值、无法解析的字符串或大于等于 `DWORD` 最大值的值均视为 `infinite`。
- `[diagnostics] trace`：设为 `true` 时开启追踪记录。若运行中发生崩溃，会在 `GakuLoader/Logs/crash.log` 记录异常发生时的线程堆栈与寄存器上下文（默认 `false`）。

---

## 旧版配置迁移

旧版配置和数据不会自动导入；需要迁移时先备份，再显式复制配置并按各插件迁移指南处理数据。

---

[Wiki 首页](Home.md) · [全部章节](_Sidebar.md) · [项目首页](../README.md)
