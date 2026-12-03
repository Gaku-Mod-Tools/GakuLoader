# GakuLoader 宿主与插件统一 UI 设计基线 (`DESIGN.md`)

> 适用范围：GakuLoader 原生桌面窗口（Win32 + D3D11 + ImGui）、所有托管 WebView2 插件面板（`GakuMotion`、`GakuMarket`、`ScreenshotManager`、`VideoExporter`），以及共享宿主窗口的插件原生 ImGui 面板（`GakuAutoTools`、`GakuAudio` 等）。
> 复杂专业编辑器（如 `GakuMotion`）在此基线之上，以各自仓库的 `DESIGN.md` 补充模块级交互规范。

---

## 1. 产品定位与设计参照

- **Surface Mode**：Operate（桌面专业工具与插件控制台）。核心指标是操作效率、状态可见性、信息密度与跨插件一致性，**禁止套用营销页或通用 SaaS Dashboard 视觉模板**。
- **成熟参照**：
  - **网易云音乐桌面版**：列表行高、左侧导航分区、底部播放/控制条比例与可读字号（100% 缩放即可清晰阅读，见 [web-ui-guidance.md](docs/web-ui-guidance.md)）。
  - **Apple Desktop / VS Code**：中性分层表面、1px 细边框、克制圆角、单主色交互、紧凑设置项与树形结构。

---

## 2. 宿主注入契约（插件不可私自覆盖）

### 2.1 主题与色彩Token
- 宿主通过 `document.documentElement.dataset.gakuTheme` 同步 **5 套主题**：`dark`、`sapphire`、`paper`、`apple-light`、`apple-dark`。
- 插件必须消费语义 CSS 变量（`--background`、`--foreground`、`--primary`、`--primary-foreground`、`--secondary`、`--muted`、`--border` 等），**禁止自建独立的主题切换器**，也禁止硬编码深色/浅色文字颜色。
- **Tailwind Merge 铁律**：凡是在 `tailwind.config` 中使用 `--gaku-text-*` 自定义字号 Token（`text-gaku-micro` / `xs` / `sm` / `base` / `md` / `lg` / `title`），**必须**在 `src/lib/utils.ts` 中通过 `extendTailwindMerge` 将其全部加入 `classGroups['font-size']`。严禁使用默认 `twMerge`，否则 `text-gaku-*` 会误判为颜色类并剥离 `text-primary-foreground`，导致浅色主题（`paper`、`apple-light`）主按钮变黑字。

### 2.2 字体、尺度与边到边容器
- 宿主注入基线变量：`--gaku-font-sans`、`--gaku-font-mono`、`--gaku-ui-scale`、`--gaku-radius-panel: 0px`、`--gaku-control-height: 34px`、`--gaku-control-height-sm: 28px`、`--gaku-row-height: 56px`。
- 插件根面板必须 edge-to-edge 贴合 `##PluginContent`（外框圆角 `0px`），内部组件采用克制圆角（`0.375rem` / `4px–6px`），禁止大面积圆角、装饰渐变、发光与玻璃拟态。

### 2.3 四语本地化同步
- 所有面向用户的插件界面（WebView2 与 ImGui）均须支持 **4 门语言**：`en`（0）、`zh-Hans`（1）、`zh-Hant`（2）、`ja`（3），通过 `gakuloader.language`（[GakuLanguage.h](../../GakuLoader-API/include/GakuLanguage.h) 或对应仓库 `include/GakuLanguage.h`）随宿主实时同步。
- **插件不得在自身界面里维护独立的语言选择器**。

---

## 3. 信息架构与组件克制原则

1. **列表/表格优先于卡片**：曲目、插件目录、捕获记录、请求日志均优先使用紧凑行/表格与细分隔线，不默认把每个条目包进阴影卡片。
2. **克制标题与顶部栏**：
   - 面板标题直接用简短功能名词（如「插件市场」），禁止加插件英文前缀（如「GakuMarket 插件市场」）、装饰 Emoji、说明性副标题或与版本/队列无关的 Badge 堆叠。
3. **菜单与弹层节制**：
   - 选项列表（如镜头模式、音效预设）默认只保留名称与选中勾选态，**禁止在选项名下方附带陈述性说明小字**。
   - 高频次级控制（步进、步长、倍速预设等）优先使用标准 `DropdownMenu` 分组/子菜单；需要精确数值/文本输入时，从菜单项触发轻量 `Dialog`，避免铺开常驻巨型 Popover 遮挡工作区。
4. **ImGui 插件面板约定**（如 `GakuLoader` Manager、`GakuAutoTools`）：
   - 紧凑状态键值行 + 竖排勾选框（避免横向长串挤占），仅保留高频不可替代的操作按钮，去除冗余清理/调试按钮与未落实的依赖表占位展示。
   - 插件作者与简介严格区分 `originalAuthor` 与 `maintainers`，并与 `gakuloader-plugin.json` / Registry 保持一致性校验。

---

## 4. 界面文案底线

- 遵循 `professional-ui-writing` Skill：禁止「中文（English）」双语括号、Emoji 装饰、营销修饰词、机械空状态与无原因错误提示；四语文本保持同等级别简短。

---

## 5. 设计与构建验收清单

1. **静态/单测门禁**：
   - 存在 `utils.ts` 的 React 插件需有测试断言 `cn('bg-primary text-primary-foreground', 'text-gaku-base')` 保留 `text-primary-foreground`。
   - 可运行 `npx impeccable detect <frontend/src>` 检查新增硬编码色值、冗余嵌套与反模式。
2. **多主题实机视觉审查**：
   - 任何 UI 修改后，必须通过 `gaku_capture_window(method="present")` 或前端预览脚本覆盖检查 **至少深色（`dark`/`sapphire`）与浅色（`paper`/`apple-light`）** 两类主题，重点核验主按钮/选中态文字对比度、WebView2 与 ImGui 面板切换无画面残留、文本聚焦时 Win32 热键抑制正常。
