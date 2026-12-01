# 开发 GakuLoader 插件

新插件使用 [include/GakuPlugin.h](../include/GakuPlugin.h)，必须导出 `GakuPlugin_Query`，并可按需引入 [include/GakuPluginMetadata.h](../include/GakuPluginMetadata.h) 导出可选的 `GakuPlugin_QueryMetadata`。Loader 拥有进程生命周期、主线程投递、hook 租约、热键、Desktop UI 和配置；插件拥有自己的业务。旧 GML ABI 已整体删除，没有兼容层，`HOST_MIGRATION.md` 只是第一阶段的历史记录。

## 最小插件

下面的代码就是 `examples/minimal-plugin/MinimalPlugin.cpp`；`tools/test-docs.ps1` 校验文档与文件逐字一致，并通过 MSVC 编译和检查导出符号。

```cpp
// Minimal GakuLoader plugin. It negotiates ABI v1, exports optional metadata,
// writes to the loader log and keeps a frame counter. It is compiled by
// tools/test-docs.ps1 so the example in docs/PLUGIN_DEVELOPMENT.md cannot drift
// away from the headers.
#include "GakuPlugin.h"
#include "GakuPluginMetadata.h"
#include "GakuPaths.hpp"

namespace {
GakuLogService g_log{};
GakuPathsV1 g_paths{};
std::filesystem::path g_configRoot;

const char* const kMaintainers[] = {"GakuLoader Contributors"};
const GakuPluginLocalizedTextV1 kLocalizedSummaries[] = {
    {"en", "Minimal ABI v1 sample plugin with metadata."},
    {"zh-Hans", "包含可选元数据的最小 ABI v1 示例插件。"},
    {"zh-Hant", "包含可選中繼資料的最小 ABI v1 範例插件。"},
    {"ja", "オプションのメタデータを備えた最小 ABI v1 サンプルプラグイン。"},
};

void Log(GakuLogLevel level, const char* message) {
    if (g_log.write) g_log.write(g_log.context, level, message);
}

GakuStatus Activate(const GakuHostApi* host, void** pluginState) {
    if (!host || !pluginState) return GAKU_E_INVALID_ARGUMENT;
    if (host->abiVersion != GAKU_ABI_VERSION ||
        host->structSize < sizeof(GakuHostApi) || !host->queryService) {
        return GAKU_E_VERSION;
    }
    const auto status = host->queryService(host->hostContext, GAKU_SERVICE_LOG,
        GAKU_SERVICE_VERSION, sizeof(g_log), &g_log);
    if (status != GAKU_OK) return status;
    const auto pathsStatus = GakuPaths::Query(host, g_paths);
    if (pathsStatus == GAKU_OK) {
        const auto rootStatus = GakuPaths::GetRoot(g_paths, GAKU_PATH_CONFIGS, g_configRoot);
        if (rootStatus != GAKU_OK) return rootStatus;
        // Pure lookup: this counter-only sample has nothing to persist. A real
        // write calls ensureRoot first and checks its result; never fall back
        // to an old directory after a new-layout write fails.
    } else if (pathsStatus != GAKU_E_UNAVAILABLE) return pathsStatus;
    // Old hosts may lack this optional service. This sample has no saved data
    // to migrate or silently switch back; see docs/PLUGIN_PATHS.md for writers.
    // Activation runs before Unity exists. Only native work belongs here.
    *pluginState = nullptr;
    Log(GAKU_LOG_INFO, "example.minimal activated");
    return GAKU_OK;
}

void RuntimeReady(void*) {
    Log(GAKU_LOG_INFO, "example.minimal runtime ready");
}

unsigned long long g_ticks = 0;
void Tick(void*, float) {
    ++g_ticks;
}

void Shutdown(void*) {
    Log(GAKU_LOG_INFO, "example.minimal shutdown");
}
} // namespace

extern "C" GAKU_PLUGIN_EXPORT GakuStatus GakuPlugin_Query(
    uint32_t requestedAbi, uint32_t outputSize, GakuPluginDescriptor* output) {
    if (requestedAbi != GAKU_ABI_VERSION) return GAKU_E_VERSION;
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuPluginDescriptor)) return GAKU_E_SIZE;

    GakuPluginDescriptor descriptor{};
    descriptor.abiVersion = GAKU_ABI_VERSION;
    descriptor.structSize = sizeof(GakuPluginDescriptor);
    descriptor.id = "example.minimal";
    descriptor.name = "Minimal Example";
    descriptor.version = "1.0.0";
    descriptor.activate = Activate;
    descriptor.onRuntimeReady = RuntimeReady;
    descriptor.onTick = Tick;
    descriptor.shutdown = Shutdown;
    // Nothing is written before every check above passed.
    *output = descriptor;
    return GAKU_OK;
}

extern "C" GAKU_PLUGIN_EXPORT GakuStatus GakuPlugin_QueryMetadata(
    uint32_t requestedAbi, uint32_t outputSize, GakuPluginMetadataV1* output) {
    if (requestedAbi != GAKU_METADATA_ABI_VERSION) return GAKU_E_VERSION;
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuPluginMetadataV1)) return GAKU_E_SIZE;

    GakuPluginMetadataV1 metadata{};
    metadata.abiVersion = GAKU_METADATA_ABI_VERSION;
    metadata.structSize = sizeof(GakuPluginMetadataV1);
    metadata.originalAuthor = "GakuLoader Team";
    metadata.maintainerCount = static_cast<uint32_t>(sizeof(kMaintainers) / sizeof(kMaintainers[0]));
    metadata.maintainers = kMaintainers;
    metadata.subVersion = "build.1";
    metadata.releaseChannel = "stable";
    metadata.summary = "Minimal ABI v1 sample plugin with metadata.";
    metadata.localizedSummaryCount =
        static_cast<uint32_t>(sizeof(kLocalizedSummaries) / sizeof(kLocalizedSummaries[0]));
    metadata.localizedSummaries = kLocalizedSummaries;
    metadata.repositoryUrl = "https://github.com/GakuLoader/GakuLoader";
    metadata.releaseUrl = "https://github.com/GakuLoader/GakuLoader/releases";
    metadata.license = "MIT";
    metadata.minLoaderVersion = "1.1.0";
    // Nothing is written before every check above passed.
    *output = metadata;
    return GAKU_OK;
}
```

Windows x64 DLL 放在 `GakuLoader/plugins/`。几条硬性规则：

- `GakuPlugin_Query` 只填描述符。不要在这里做 IL2CPP、UI、hook 或线程初始化，也不要返回指向临时缓冲的字符串。
- 先验证 `requestedAbi` 和 `outputSize`，再写 `*output`；尺寸不足时必须不写。描述符的 `abiVersion` / `structSize` 固定为 `GAKU_ABI_VERSION` / `sizeof(GakuPluginDescriptor)`。
- ABI 上不传 STL 对象、不跨 CRT 释放内存、不让异常越过回调边界。Loader 的 C++ `catch` 不等于能隔离原生访问违规。
- `id` 在进程内唯一；`GakuPlugin_Query` 返回失败只禁用这一个插件。

## 独立构建与首次验证

安装 VS 2022 / MSVC v143 或 VS 2026 / MSVC v145 的 C++ 桌面开发工作负载及 Windows SDK，
在仓库根目录执行：

```powershell
.\examples\minimal-plugin\build.ps1
.\examples\minimal-plugin\verify.ps1
```

不依赖 Loader 的构建产物、MinGW 或游戏。验证器在合成宿主中加载 DLL，检查 ABI 查询、
激活与生命周期日志。真正放入游戏时，按 [安装指南](../wiki/Installation.md) 操作，
从 `GakuLoader/Logs/gakuloader.log` 确认 `example.minimal activated`。

## 生命周期与线程

| 回调 | 线程与时机 | 允许做什么 |
|---|---|---|
| `GakuPlugin_Query` | Loader 启动线程，loader lock 外 | 只填描述符；宿主先 `LoadLibraryExW`，再在此协商 ABI |
| `GakuPlugin_QueryMetadata` | Loader 启动线程，紧接 `GakuPlugin_Query` | 可选导出，填写 `GakuPluginMetadataV1`（版本、依赖、作者与伴生库等静态元数据） |
| `activate(host, &state)` | Loader 启动线程，早于 runtime-ready | 连接服务、读配置、装进程级 hook；**不调用 IL2CPP、不建托管对象** |
| `onRuntimeReady(state)` | 可能是 loader worker 线程 | 解析导出/元数据、安装 detour；仍**不创建托管对象** |
| `onTick(state, dt)` | Unity 主线程，每帧至多一次 | 帧级工作；无 actor 的标题/登录界面同样执行 |
| `onActorTick(state, actor, dt)` | Unity 主线程，每个存活 actor 的原生 `LateUpdate` 之后 | actor 级工作；`actor` 是借用指针，跨场景不可缓存 |
| `onDesktopUi(state)` | Desktop UI 线程，已开始 ImGui frame | 只在选中面板的内容区绘制 |
| `shutdown(state)` | Unity 主线程，逆序 | 停止自有线程、释放自有资源 |

`onTick` / `onActorTick` 之前，主线程队列里的任务已经跑完。一次渲染帧可能有多个 actor 回调；`dt` 是宿主测得并钳制的回调间隔，不是 `Time.deltaTime`。回调必须短：不要在回调里等待另一个需要这些回调推进的线程。

## 服务

服务按**名字 + 精确版本**查询，table 以 `{abiVersion, structSize}` 开头。查询失败不修改输出；未知服务返回 `GAKU_E_UNAVAILABLE`，版本不符返回 `GAKU_E_VERSION`，缓冲区过小返回 `GAKU_E_SIZE`。`context` 是 owner token，不能转交或伪造。

```cpp
GakuLogService log{};
const auto status = host->queryService(host->hostContext, GAKU_SERVICE_LOG,
    GAKU_SERVICE_VERSION, sizeof(log), &log);
```

| 服务 | 职责 |
|---|---|
| `gakuloader.log` | UTF-8 纯文本写入 Loader 私有日志；不是 printf 格式串，也不走 Unity 日志 |
| `gakuloader.runtime` | 游戏根/本地/插件目录（绝对宽字符路径，进程生命周期有效）与 `getGameAssembly()`；后者在 GameAssembly 加载前为 NULL |
| `gakuloader.language` | 可选 v1，独立 `GakuLanguage.h`；轮询宿主界面语言偏好（`0` en、`1` zh-Hans、`2` zh-Hant、`3` ja） |
| `gakuloader.lifecycle` | 可选 v1，独立 `GakuLifecycle.h`；按 owner 查询 `GakuLifecycleServiceV1`。`isStopping(context)` 可在任意插件线程查询宿主退出请求或 owner 退休，不获取回调门闩；适合让耗时的 `onRuntimeReady` 等待主动取消。旧宿主缺少服务时插件自行选择回退策略 |
| `gakuloader.paths` | 可选 v1，独立 `GakuPaths.h`；按 owner 查询绝对 UTF-16 分类根、按需创建，见[数据路径](PLUGIN_PATHS.md)。不自动迁移旧数据 |
| `gakuloader.main-thread` | 有界 FIFO（1024）；`enqueue` 永不同步执行，shutdown 丢弃未执行任务；`isMainThread` 供线程判断 |
| `gakuloader.hooks` | 独占 detour 租约；冲突返回 `GAKU_E_CONFLICT`。`acquireBatch` 一次发布 1..256 个 original。不要调用 `MH_ALL_HOOKS` / `MH_Uninitialize` |
| `gakuloader.process-lifetime-hooks` | 可选 v1 扩展，声明在 `include/GakuProcessLifetimeHooks.h`；原子保留本 owner 已启用的指定 Hook，退役及退出收尾后继续生效 |
| `gakuloader.desktop-ui` | 在 `onDesktopUi` 内校验 ImGui 指纹并绑定 context/allocator |
| `gakuloader.appearance` | 查询宿主当前主题与 UI Scale 快照（`GakuAppearanceService`） |
| `gakuloader.desktop-window` | 宿主窗口 HWND、异步 `requestShow()`、`presentationKind`；不可销毁或 subclass |
| `gakuloader.file-dialog` | `beginOpen` 立即复制参数返回 ticket；UI 帧里 `poll`；`release` 释放。每 owner 一个未释放 ticket |
| `gakuloader.file-drop` | 可选 v1，独立 `GakuFileDrop.h`；选中面板在 `onDesktopUi` 每帧注册可见矩形并读取一批 UTF-8 文件路径。旧 v1 表布局保持不变 |
| `gakuloader.file-drag` | 可选 v1，同一头文件；只读的悬停状态（是否拖动、是否命中已注册目标、光标本帧客户端坐标、被拖文件列表）。独立表，`GakuFileDropService` 布局与大小不变 |
| `gakuloader.hotkeys` | 物理键边沿分发，只在主线程回调；同一组合被两个 owner 认领时两者一起失效并报冲突；F1 归 Loader |
| `gakuloader.actor-entry` | 共享 actor 更新入口的 before/after 参与者，见下节 |
| `gakuloader.render-frame` | 在 `RenderPipelineManager::DoRenderLoop_Internal`（或回退渲染边界）前后注册 `onBeforeRender` / `onAfterRender` 观测回调（`GakuRenderFrameService`） |
| `gakuloader.render-frame-status` | 查询渲染帧边界 Hook 当前状态：`GAKU_RENDER_FRAME_HOOK_PENDING` / `ACTIVE` / `UNAVAILABLE` |
| `gakuloader.plugins` | 可选 v1，独立 `GakuPluginMetadata.h`；只读查询宿主版本/ABI 以及所有已发现插件的状态快照（`GakuPluginsServiceV1`） |
| `gakuloader.shared-hooks` | Experimental v1（`GakuSharedHooks.h`）；共享 DXGI SwapChain Hook 链（`Present` / `Present1` / `ResizeBuffers`）、诊断日志观测与输入捕获探针 |
| `gakuloader.camera` | Developer Preview v1（`GakuCamera.h`）；Unity 主线程低层相机读写（`writeState` 受 Authority Lease 校验） |
| `gakuloader.camera-authority` | Developer Preview v1（`GakuCameraAuthority.h`）；跨插件相机控制权租约（Lease）、Handoff 移交与 DesiredState 仲裁 |
| `gakuloader.render-coordination` | Experimental v1（`GakuRenderCoordination.h`）；相机角色注册、共享 SRP/Cinemachine 事件多播与 `getEffectiveBaseView` |

文件拖入扩展的 `setTarget` 使用当前单视口 ImGui 的客户端像素坐标。目标每个已完成 UI 帧失效，应与实际可见裁剪区域相交；弹窗或业务忙碌时传 `NULL` 关闭目标。`poll(0, NULL)` 查询字节数，随后用足够的缓冲一次读取 `fileCount` 条以 NUL 结尾的 UTF-8 路径并消费；短缓冲不消费。批次上限为 256 个文件 / 1 MiB。服务只传递路径，文件类型判断、表单与导入确认由插件负责。

拖动过程中的悬停预览由 `gakuloader.file-drag` 提供：`peek` 是非消费读取，返回 `GAKU_FILE_DRAG_ACTIVE` / `GAKU_FILE_DRAG_INSIDE_TARGET` 标志、`generation`（每次新的拖动递增，供插件只校验一次文件类型）、被拖路径与客户端坐标。宿主通过窗口上的 OLE `IDropTarget` 获得这些事件，因此坐标是无歧义的屏幕像素经一次 `ScreenToClient` 得到；投放本身仍走 `file-drop`，两条链路互不影响。

**OLE 目标只在宿主不高于 Explorer 完整性时才注册。** 窗口一旦注册 `IDropTarget`，Explorer 就不再为该窗口把文件投放转换成 `WM_DROPFILES`——无论完整性级别如何；而 UIPI 又会拦掉所有跨完整性级别的 `IDropTarget` 调用，`ChangeWindowMessageFilterEx` 无法放行（它只对 `WM_DROPFILES` 与 `WM_COPYGLOBALDATA` 生效）。两者叠加的结果是：提权宿主若注册 OLE 目标，既收不到 OLE 回调，也收不到原本还能送达的 `WM_DROPFILES`，投放彻底失效，系统光标显示禁止图标。因此宿主在启动时探测一次令牌完整性，仅在 `rid <= SECURITY_MEDIUM_RID` 且未提权时注册 OLE；否则保留 `WM_DROPFILES` 作为唯一传输，命中点由宿主在松开瞬间用物理光标注解。日志的 `transport=ole|wm-dropfiles` 字段说明当次运行实际使用的链路。

宿主用两个常驻标志（无拖动时也置位）说明悬停能力：`GAKU_FILE_DRAG_HOST_BLOCKED` 表示宿主无法提供悬停事件，`GAKU_FILE_DRAG_HOST_ELEVATED` 单独标注原因是提权。插件应据此解释预览为何不亮，而不是等待永远不会到达的悬停事件；只有置位了 `ELEVATED` 时才可以把原因说成「管理员权限运行」。

自定义服务用 `registerService(hostContext, name, tableSize, table)` 发布：宿主复制字节，不接管指针指向的资源；`gakuloader.` 前缀保留；名字最长 127 字节、进程最多 64 个自定义服务、table 最大 64 KiB。owner 退役（shutdown，或某个回调抛异常导致该 owner 被退役）时宿主一并撤下它的服务、任务、热键、participant 和 hook 租约，provider 不需要自己反注册。没有依赖排序，不要依赖扫描顺序。

需要在 owner 退役后持续工作的保护 Hook，可查询 `GakuProcessLifetimeHooksV1`，先固定插件模块和 detour 状态的进程生命周期，再调用 `retainOwnedHooks(context, count, targets)`。目标必须全部属于本 owner、已启用、非空且互不重复（1..256 项）；任一目标校验失败，整批均不提升。成功后这些 Hook 不随 owner 退役或退出批次停用，插件 `release()` 返回 `GAKU_E_CONFLICT`；此提升不可撤销，detour 和 trampoline 状态必须一直保留。普通 `GakuHookService` v1 布局未变，旧宿主缺少此可选服务时返回 `GAKU_E_UNAVAILABLE`。

## 共享 actor 入口

`CampusActorController::LateUpdate` 全进程只有一个 detour，属于 Loader。需要在这个入口工作的插件不要 `acquire` 该地址（会冲突），而是注册参与者：

```cpp
GakuActorEntryBinding binding{};
binding.abiVersion = GAKU_ABI_VERSION;
binding.structSize = sizeof(binding);
binding.phase = GAKU_ACTOR_ENTRY_BEFORE;   // 或 GAKU_ACTOR_ENTRY_AFTER
binding.name = "example.subtitles";
binding.callback = [](void* userData, void* actor) { /* Unity main thread */ };
binding.userData = state;
const auto status = actorEntry.registerEntry(actorEntry.context, &binding);
```

原生函数每次调用恰好执行一次，顺序是：全部 before 参与者（按注册序）→ 原生 `LateUpdate` → 全部 after 参与者 → Loader 的 `onTick`/`onActorTick`。每个 owner 每个 phase 只有一个绑定，重注册会原位替换；回调内重注册从下一次调用生效。参与者回调不要调用原函数，也不要假设它已经跑过。

参与者与 `onTick` / `onDesktopUi` 共用同一把宿主回调门：同一 phase 的全部参与者在该门下连续执行，桌面 UI 帧不会插进来，所以参与者可以读插件里同时被 GUI 复选框写的字段（例如自由相机开关），不需要自己加锁。原生 `LateUpdate` 不在这把门里——它在两个 phase 之间、门之外执行。门保证的只是「描述符回调与 actor 参与者互斥」；它不覆盖插件自己安装的业务 detour、worker 线程，也不覆盖原生函数内部再次进入的插件代码。这些路径若也写同一份状态，锁仍然要你自己加。

## Desktop UI

`onDesktopUi` 在宿主窗口的内容区绘制，宿主已经 `NewFrame`。不要创建/销毁 ImGui context，不要调用 `NewFrame` / `Render` / `Present`，也不要混用私有字体或 allocator。若插件静态链接自己的 ImGui，必须与 `deps/imgui/` 同一 revision 和 `imconfig.h`，并在回调内绑定：

```cpp
GakuImGuiAbi abi{IMGUI_VERSION_NUM, sizeof(ImGuiIO), sizeof(ImGuiStyle),
    sizeof(ImDrawVert), sizeof(ImDrawIdx), sizeof(ImWchar)};
GakuDesktopUiBinding binding{};
if (desktop.bind(&abi, sizeof(binding), &binding) != GAKU_OK) return;
ImGui::SetAllocatorFunctions(binding.alloc, binding.free, binding.allocatorUserData);
ImGui::SetCurrentContext(static_cast<ImGuiContext*>(binding.imguiContext));
```

`bind` 只在当前选中插件的桌面回调期间成功，ABI 不匹配时不返回 context。控件触发的 Unity 修改应投递到 `gakuloader.main-thread`；不要在回调里等待原生模态窗口或主线程结果。

## 可选界面语言服务

独立头文件 `GakuLanguage.h` 定义 `gakuloader.language` v1，不修改冻结的原 C ABI。插件在 activate 时按版本和完整表尺寸查询 `GakuLanguageServiceV1`；旧宿主返回不可用时保留自身默认语言。

服务的 `getLanguage(sizeof(GakuUiLanguageV1), &value)` 可在任意线程轮询；成功时返回完整 POD 快照：`0` English、`1` 简体中文、`2` 繁體中文、`3` 日本語，`reserved=0`。空指针返回 INVALID_ARGUMENT，短输出返回 SIZE 且不改写输出。调用侧只在成功后使用结果并校验版本、尺寸和语言范围。建议在每次 `onDesktopUi` 绘制文案前读取，切换自身持有的静态词典；没有跨模块字符串、内存所有权或语言变更回调。

宿主偏好是界面语言，不自动选择游戏译文、字幕或资源包。GakuLocalify 配套版本复用原有四语言 GUI 词典接入本服务，其它插件可以逐个接入。切换 UI Scale／DPI 时宿主会重建字体；使用当前回调的默认字体，不缓存宿主字体指针跨帧。

## 插件元数据、依赖与两阶段拓扑加载

[include/GakuPluginMetadata.h](../include/GakuPluginMetadata.h) 为 ABI v1 提供可选的插件元数据、SemVer 2.0.0 依赖声明与只读注册表扩展；未导出 `GakuPlugin_QueryMetadata` 的旧插件仍可正常加载。

- **元数据导出 (`GakuPlugin_QueryMetadata`)**：紧跟 `GakuPlugin_Query` 在 loader lock 外调用一次。函数必须先校验 `requestedAbi == GAKU_METADATA_ABI_VERSION`、`output != NULL` 且 `outputSize >= sizeof(GakuPluginMetadataV1)`，再写入 `*output`；禁止在此初始化 IL2CPP、UI、Hook 或工作线程。`GakuPluginMetadataV1` 中的全部字符串指针与数组指针（`originalAuthor`、`maintainers`、`subVersion`、`releaseChannel`、`summary`、`localizedSummaries`、`repositoryUrl`、`releaseUrl`、`issuesUrl`、`license`、`minLoaderVersion`、`dependencies`、`auxiliaryDlls`）必须指向静态或模块生命周期存储，宿主会在 `activate()` 或 `FreeLibrary()` 之前完成深拷贝。`subVersion` 仅作展示标签（如 `"build.42"`），不参与 SemVer 比较。
- **最低宿主版本 (`minLoaderVersion`)**：可填写单个版本号（如 `"1.1.0"`，裸版本号等价于 `>=1.1.0`）或 SemVer 2.0.0 范围表达式。宿主将其与当前 `GAKU_LOADER_VERSION` 比较；不满足时该插件标记为 `GAKU_PLUGIN_STATE_INCOMPATIBLE`，不会进入 `activate()`。
- **SemVer 2.0.0 依赖边 (`GakuPluginDependencyV1`)**：支持 `versionRange`（如 `">0.2.0-beta.1"`、`">=1.0.0 <2.0.0"`、`^0.2.0`、`~0.2.1"`，以及 `"*"` / `NULL` / `""` 表示任意版本），`kind` 分为三类：
  - `GAKU_DEPENDENCY_REQUIRED`（`1`）：目标插件必须存在、未禁用、通过兼容性与依赖校验且满足 `versionRange`，否则本插件标记为 `GAKU_PLUGIN_STATE_DEPENDENCY_ERROR` 并跳过激活。
  - `GAKU_DEPENDENCY_OPTIONAL`（`2`）：若目标插件不存在或被禁用，本插件仍可激活；若目标插件存在且已启用，则需满足 `versionRange` 并优先在其之后激活。
  - `GAKU_DEPENDENCY_CONFLICT`（`3`）：若目标插件存在、已启用且命中 `versionRange`（默认任意版本），则判定存在冲突，阻止激活并报告诊断信息。
- **两阶段拓扑加载与 Optional 环路降级**：
  1. **第一阶段（发现与元数据查询）**：扫描 `GakuLoader/plugins/` 顶层 DLL，跳过 `[plugins]` 禁用的插件以及配置或元数据声明的伴生库，执行 `LoadLibraryExW`、`GakuPlugin_Query` 与可选的 `GakuPlugin_QueryMetadata`，完成字符串拷贝、`minLoaderVersion` 校验与重复 `id` 检查。
  2. **第二阶段（依赖求值与拓扑激活）**：校验全部 `Required` / `Optional` / `Conflict` 边与版本约束，按拓扑序依次调用 `activate`（保证被依赖方先于依赖方激活；退出时按严格逆序调用 `shutdown`）。若依赖图中出现环路：含 `Required` 边的环路无法排序，涉及插件进入 `DEPENDENCY_ERROR`；若环路可通过忽略 `Optional` 边的排序约束打破，宿主会将该 `Optional` 边降级处理（保留诊断记录），使相关插件仍能按有效拓扑序激活。
- **只读插件注册表 (`gakuloader.plugins`)**：通过 `GAKU_SERVICE_PLUGINS`（`GAKU_PLUGINS_SERVICE_VERSION = 1`）查询 `GakuPluginsServiceV1`，提供 `getHostInfo`（返回 `GakuHostInfoV1`，含 `loaderVersion`、`pluginAbiVersion` 与 `pluginCount`）、`findPlugin` 和 `getPluginAt`（返回 `GakuPluginSummaryV1`，含 `state`、`hasMetadata`、`id`、`name`、`version`、`subVersion`），方便插件之间探测环境或其它插件的加载状态（`GakuPluginLoadState`）。
- **原生伴生 DLL (`plugins/libs/`、`auxiliaryDlls` 与 `[auxiliary]`)**：仅供插件内部调用的原生辅助库（非插件入口 DLL）不应作为插件被扫描或调用 `DllMain`。建议将此类文件放入 `GakuLoader/plugins/libs/` 子目录（扫描器不会进入该子目录），或在插件元数据 `GakuPluginMetadataV1::auxiliaryDlls` 中显式列出文件名；对于无法修改代码的第三方顶层伴生 DLL，也可在 `gakuloader.ini` 的 `[auxiliary]` 段声明跳过，见 [配置文件](../wiki/Configuration.md)。

## 退出与模块

正常退出在主线程收尾：先停 Desktop presentation，再逆序 `shutdown`，然后 `RetireOwner` 回收该插件普通 hook / 主线程任务 / 热键 / 对话框。已提升的进程生命周期 Hook 继续工作。模块和 trampoline 保留到进程退出，不支持 hot unload/restart；不要在 `DllMain` 里调用插件、等待线程或释放 D3D。强制结束或崩溃时不能保证 `shutdown`，不要把唯一的一份数据只放在退出回调里保存。

诊断边界（`DebugLogHandler.Internal_Log` / `Internal_LogException`）是 Loader 自己的兼容策略：它不转发官方 sink、只保留有界私有细节。安装失败只记 WARN，不阻止插件激活。

## 验证

```powershell
# 通过 MSVC 编译本文档附带的最小插件并检查导出
.\tools\test-docs.ps1

# 完整宿主契约需先构建 MinGW 夹具，详见 Building
# 激活/生命周期/服务/hook/热键/退出
.\tests\test-host.ps1
.\tools\test-package.ps1
```

本地包检查不部署；可选 MinGW 兼容矩阵的依赖见 [Building](../wiki/Building.md)。

这些测试不替代实机验收：插件是否真的拿到 actor、画面/字幕/输入是否正确，仍要在游戏里看。
