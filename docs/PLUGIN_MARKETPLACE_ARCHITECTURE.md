# GakuLoader 插件市场架构与契约规范（v1）

本文档记录 **GakuLoader** 生态插件市场与自更新体系的正式架构与契约设计，涵盖系统插件角色、管理类宿主 API、仓库 `gakuloader-plugin.json` 清单、订阅源与 GitHub 自动发现机制、本地安装回执、混合事务落盘以及 SHA-256 完整性校验。

---

## 1. 总体定位与设计原则

1. **生态边界**：一期专注 GakuLoader 生态（`GakuLoader` 本体、`systemPlugin` 系统插件与原生插件）；注册表与商店前端在抽象层预留 `CatalogProvider / PackageAdapter` 扩展点，以便后续按需接入 `Gaku Localify RE` 等异构订阅源。
2. **系统插件模型**：沿用 `GakuLoader/plugins/` 扁平目录，通过可选导出 `GakuPlugin_QueryRole`（`GAKU_PLUGIN_ROLE_SYSTEM`）标记系统插件；用于 F1 侧栏置顶分组与 Settings 禁用二次提醒。管理类宿主服务 `gakuloader.plugin-management` 对所有插件开放，确保兼容性与可扩展性。
3. **UI 承载**：插件市场（例如独立仓库维护的 `GakuMarket`）以纯 WebView2 面板实现（复用 [GakuWebPanel.h](../include/GakuWebPanel.h) 与 [Web UI 样式规范](web-ui-guidance.md)），不维护第二套 ImGui 市场界面；缺少 WebView2 Runtime 时按既有宿主机理提示安装。
4. **独立打包与随包分发**：`GakuUpdater.exe` 随 `GakuLoader` 主仓库构建并发布；插件市场系统插件作为独立仓库维护并独立发版，`GakuLoader` 官方发布打包时拉取其最新稳定版随包内置。

---

## 2. 分层架构

```text
+-----------------------------------------------------------------------------+
| 远端数据源                                                                  |
|  - GakuLoader-Registry (main): official.json / curated.json / withdrawn.json|
|  - GakuLoader-Registry (dist): tagged.json (定时巡检快照) / changes.json    |
|  - 用户自定义 HTTPS 订阅源                                                   |
|  - GitHub API 回退 (Topics: gakumas, gakumas-plugin, gakuloader-plugin)     |
|  - 忠实镜像 (jsDelivr 等，仅用于公开只读索引/README；绝不发送 GitHub Token)  |
+--------------------------------------+--------------------------------------+
                                       |
                                       v
+-----------------------------------------------------------------------------+
| 游戏进程内 (gakumas.exe)                                                    |
|  1. version.dll (GakuLoader)                                                |
|     - Initialize() 后、ActivatePlugins() 前：Pre-Load 落盘纯插件更新事务    |
|     - Phase A 探测 GakuPlugin_QueryRole -> 标记 isSystemPlugin               |
|     - 暴露 gakuloader.plugin-management/v1 宿主服务                         |
|     - F1 侧栏系统插件置顶 + 底部待应用更新徽标                               |
|     - 退出前由 UnityQuit / QuitGuard 拉起武装好的 GakuUpdater.exe            |
|  2. GakuMarket.dll (系统插件) + GakuMarket.UI (WebView2 Panel)              |
|     - 混合发现、五级来源与 Origin Pinning、依赖解析、回执管理、暂存下载与校验 |
+--------------------------------------+--------------------------------------+
                                       |
                                       v
+-----------------------------------------------------------------------------+
| 退出期独立进程 (GakuLoader/tools/GakuUpdater.exe)                           |
|  - 等待 gakumas.exe 与关联 UnityCrashHandler64.exe 退出                     |
|  - 落盘前复验暂存文件 SHA-256 与目标路径白名单                              |
|  - 原子替换 version.dll / WebView2Loader.dll / GakuUpdater.exe / 插件       |
|  - 失败自动回滚并写入 GakuLoader/Staging/last-apply-result.json             |
+-----------------------------------------------------------------------------+
```

---

## 3. 仓库 Manifest：`gakuloader-plugin.json`

为避免与 Localify RE 生态通用的 `plugin.json` 混淆，GakuLoader 仓库根目录使用专用文件名 `gakuloader-plugin.json`（打包进 Release ZIP 时亦须在包内包含同一份 manifest）。

- **合法性判定**：
  - `schema` 必须为 `"gakuloader-plugin/1"`；
  - `id` 匹配 `^[a-z0-9][a-z0-9._-]{1,63}$`；
  - `kind` 为 `"plugin"`、`"system-plugin"` 或 `"loader"`；
  - 对于 `"plugin"` / `"system-plugin"`，`install.entryDll` 必须为非空纯文件名（无路径分隔符或 `..`）。
- **无 Release 兼容**：当 GitHub 仓库根目录存在合法 `gakuloader-plugin.json`、但尚无匹配的 GitHub Release 资产时，自动发现仍视为合法并展示卡片与详情页，仅禁用安装/下载按钮。

示例：

```json
{
  "schema": "gakuloader-plugin/1",
  "id": "gaku.motion",
  "kind": "plugin",
  "systemPlugin": false,
  "name": "GakuMotion",
  "localizedNames": {
    "zh-CN": "GakuMotion 动作控制"
  },
  "summary": "Custom animation, facial and dance control for Gakumas.",
  "localizedSummaries": {
    "zh-CN": "面向学园偶像大师的动作、表情与舞蹈控制插件。"
  },
  "authors": ["Gaku-Mod-Tools"],
  "license": "MIT",
  "categories": ["animation", "camera"],
  "tags": ["dance", "vmd", "pose"],
  "icon": "assets/icon.png",
  "links": {
    "repository": "https://github.com/Gaku-Mod-Tools/GakuMotion",
    "issues": "https://github.com/Gaku-Mod-Tools/GakuMotion/issues",
    "homepage": "https://github.com/Gaku-Mod-Tools/GakuMotion"
  },
  "compatibility": {
    "minLoaderVersion": ">=1.2.0",
    "abiVersion": 1
  },
  "dependencies": [
    { "id": "gaku.burst-bridge", "versionRange": ">=0.4.0", "kind": "optional" }
  ],
  "conflicts": [],
  "release": {
    "provider": "github-releases",
    "assetPattern": "GakuMotion-*-win-x64.zip",
    "prereleaseAssetPattern": "GakuMotion-*-win-x64.zip",
    "checksumAsset": "SHA256SUMS.txt"
  },
  "install": {
    "layout": "plugins-root",
    "entryDll": "GakuMotion.dll",
    "auxiliaryDlls": ["GakuMotion.VmdImporter.Native.dll"],
    "preservePaths": []
  }
}
```

对于 `GakuLoader` 本体包：`id = "gakuloader.core"`、`kind = "loader"`、`install.layout = "game-root-allowlist"`，仅允许写入 `version.dll`、`WebView2Loader.dll`、`LICENSE`、`THIRD_PARTY_NOTICES.md`、`LICENSES/*`、`deps/*` 以及 `GakuLoader/tools/GakuUpdater.exe`。

---

## 4. 订阅源、自动发现与五级可信度

### 4.1 五级来源与 Origin Pinning
1. **官方（`official`）**：随 `GakuMarket` 内置及 `GakuLoader-Registry/main/official.json` 维护的核心与官方系统插件。
2. **精选社区（`curated`）**：`GakuLoader-Registry/main/curated.json` 人工审核收录的社区插件。
3. **用户自定义订阅源（`custom-feed`）**：用户手动添加的第三方 HTTPS 订阅源。
4. **GitHub 自动发现（`github-discovered`）**：按 `gakumas`、`gakumas-plugin`、`gakuloader-plugin` 三个 Topic 自动发现并校验根目录 `gakuloader-plugin.json` 的仓库，UI 显式标注“未审核”。
5. **本地手动（`local-manual`）**：用户自行放入 `GakuLoader/plugins/` 或本地 ZIP 导入的插件。

规则：
- **来源不可自封**：远端 JSON 不能将第三方或未审核仓库标为 `official`，最终可信等级由客户端根据订阅配置决定。
- **严格来源绑定（Origin Pinning）**：已安装插件仅从其安装来源检查更新；若需切换到其他来源（包括从自动发现切换到精选源或自定义源），必须经用户显式确认切换。
- **更新自动化策略**：默认对 `official` 与系统插件后台自动下载暂存并在下次启动/退出时应用（记录更新历史，支持关闭）；对其他来源仅提醒待更新并等待用户点击。支持全局/单插件 `Stable` / `Pre-release` 通道与版本锁定（Pin）。

### 4.2 混合自动发现与退避
- **优先读取预构建快照**：`GakuLoader-Registry` 的 `dist` 分支通过 GitHub Actions 定时巡检三个 Topic 并生成 `tagged.json` 与 `changes.json`。客户端优先拉取快照（开启国内镜像开关时可走 `jsDelivr` 等忠实镜像）。
- **直连回退与限流保护**：当快照缺失、超过 48 小时未更新或用户主动点击“实时扫描”时，客户端直连 GitHub Search/Raw/Releases API，支持用户配置个人 GitHub PAT；向镜像发请求时严格剥离所有 `Authorization` 凭据。
- **废弃/下架清单**：`withdrawn.json` 记录存在高风险或已迁移的插件；已安装用户看到风险提示与替代插件引导，未安装用户阻止安装。

---

## 5. 本地回执与目录契约

沿用 [目录布局与迁移](ROOT_LAYOUT.md) 与 [插件数据路径](PLUGIN_PATHS.md)，插件二进制继续保持在 `GakuLoader/plugins/` 扁平目录（零破坏兼容既有插件对 `plugins/libs/` 与同级 `*.UI/` 的路径假设）：

```text
GakuLoader/
├── plugins/                              # 扁平插件 DLL、*.UI/、libs/
├── Configs/gakuloader.ini                # 宿主配置与 [plugins] 开关
├── PluginData/gaku.market/
│   ├── receipts/<id>.json                # 安装回执（来源、版本、SHA256、ownedFiles[]）
│   └── feeds-cache/                      # 订阅源与 README/媒体缓存
├── Staging/
│   ├── pending-updates.json              # schema: "gakuloader-staging/1" 事务队列
│   ├── last-apply-result.json            # 最近一次落盘/回滚结果报告
│   ├── payloads/<txId>/                  # 已下载并通过校验的待落盘文件
│   └── backups/<txId>/                   # 事务执行期自动备份（完成即清理）
└── tools/
    └── GakuUpdater.exe                   # 退出期原子更新助手
```

- **文件所有权冲突防护**：安装或升级前对照所有 `receipts/*.json` 的 `ownedFiles[]`，若目标文件已被另一已安装插件占有，则拦截安装并提示冲突。
- **用户数据安全边界**：升级与卸载默认严禁删除 `Configs/<id>/`、`PluginData/<id>/`、`UserData/<id>/`。

---

## 6. 宿主 C ABI 扩展：`GakuPluginManagement.h`

通过新增 [GakuPluginManagement.h](../include/GakuPluginManagement.h) 保持对 `GakuPlugin.h` v1 内存布局的 100% 向后兼容：

1. **可选导出 `GakuPlugin_QueryRole`**：
   - `GakuPluginRoleV1` 声明 `GAKU_PLUGIN_ROLE_STANDARD (0)` 或 `GAKU_PLUGIN_ROLE_SYSTEM (1)`。
   - 宿主在 Phase A 读取该导出并写入 `LoadedPlugin::isSystemPlugin` 与 F1 界面快照。
2. **宿主服务 `gakuloader.plugin-management` (v1)**：
   - `getHostBuildInfo`：返回宿主版本、根目录、`Staging` 路径、`GakuUpdater.exe` 存在状态、待应用更新数与退出武装状态。
   - `getPluginFileCount` / `getPluginFileAt`：枚举全部发现的 DLL（含已禁用未加载 DLL、辅助 DLL、`isSystemPlugin`、面板能力标志与状态原因）。
   - `setPluginEnabled`：严格校验纯 `.dll` 文件名（拒绝路径穿越），原子写入 `gakuloader.ini` 的 `[plugins]` 段并刷新 F1 配置快照代数。
   - `setPendingUpdateBanner`：在 F1 主界面底部显示待应用更新提示。
   - `armUpdaterOnExit` / `requestExitAndApplyUpdates`：武装退出期更新器，并触发 [QuitGuard.cpp](../src/QuitGuard.cpp) / [UnityQuit.cpp](../src/UnityQuit.cpp) 干净退出并在进程终止前脱离作业对象拉起 `GakuUpdater.exe`。

---

## 7. 安全边界、完整性校验与原子自更新状态机

1. **信任模型与安全边界**：
   - **信任根**：发行平台（HTTPS 传输与托管平台 TLS/认证机制，如 GitHub）及对应仓库的维护者账号本身即发行信任根；生态不维护独立于发行平台之外的 PKI、离线签名私钥或公钥轮换基础设施，以保持长期维护与交接的简单可靠。
   - **SHA-256 定位**：`SHA256SUMS.txt` 与 Release 资产摘要用于**完整性校验**（检测下载损坏或与声明清单不一致），**不提供独立于发行源的真实性保证**。
   - **分层校验与防护**：
     - **GakuLoader 本体与全部受管包**：强制通过 HTTPS 拉取并校验发行来源绑定（Origin Pinning）、ZIP 归档 SHA-256（若提供 `SHA256SUMS.txt` 或平台摘要则一并核对）、`gakuloader-plugin.json` 清单一致性、严格 ZIP 安全解包（防 Zip-Slip、符号链接/重解析点、Windows 保留设备名、核心文件覆盖）、目标目录白名单与全文件所有权检查。
     - **`GakuUpdater.exe` 落盘复验**：应用事务前重新校验暂存文件 SHA-256、目标根路径允许清单及重解析点防护，失败即原子回滚。
2. **双阶段混合落盘**：
   - **启动前落盘（`Main.cpp`）**：在 `Initialize()` 之后、`ActivatePlugins()` 之前扫描 `Staging/pending-updates.json`，直接对仅涉及插件的事务执行“预校验 → 备份旧文件 → 替换/删除/更新回执与 INI → 清理暂存；失败即逆序还原备份”。核心包或标记 `requiresCoreUpdater` 的事务保持 `deferred`。
   - **退出期落盘（`GakuUpdater.exe`）**：等待 `gakumas.exe` 退出、清理残余 `UnityCrashHandler*` 锁文件、若更新自身 `GakuUpdater.exe` 先重命名为 `GakuUpdater.exe.old` 后写入新文件、执行完整事务并在异常时回滚，最终生成 `last-apply-result.json`。
