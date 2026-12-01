# GakuLoader 代理开发指南

活跃的原生 `version.dll` 代理插件加载器仓库（`git-work/GakuLoader`：包含 `dev` 集成工作树与 `main` 待发布工作树）。

## 分支与发布模型

GakuLoader 遵循 [CONTRIBUTING.md](CONTRIBUTING.md) 中规定的五层晋升流程：

- `feature/*` -> `dev` -> `main` -> `vX.Y.Z` Tag -> GitHub Release。
- 经过验证的集成修改合入 `dev`，通过 `git merge --ff-only dev` 将 `dev` 晋升至 `main`；严禁直接在 `main` 上开发或重写 `dev` / `main` 的共享历史。
- 将构建产物、缓存与日志保留在受 `.gitignore` 忽略的 `build/` 目录下。

## C ABI、契约同步与构建规则

- **C ABI 稳定性**：保留 [include/GakuPlugin.h](include/GakuPlugin.h) 及已发布的 v1 头文件中的既有字段偏移、枚举值与函数签名。通过新增可选服务（optional services）或带版本号的新结构体来扩展能力，而不是修改已冻结的 v1 内存布局。
- **权威契约同步（`GakuLoader-API`）**：`include/` 下的公共 C/C++ 契约头文件以 `../GakuLoader-API` 为权威来源。应使用 `..\sync-gakuloader-api.ps1 -Check` / `-Apply` 校验并同步下游头文件，不要让 `GakuLoader/include/` 在本地产生分叉。
- **编译器与 CRT**：使用 MSVC v143（VS 2022）或 MSVC v145（VS 2026）、x64、C++20、UTF-8 与静态 CRT（`/MT`）构建。严禁启用控制流防护（Control Flow Guard，`/guard:cf`），否则 MinHook 动态跳板（trampolines）会在 CFG 下中止运行。
- **随附（Vendored）第三方依赖**：`deps/imgui/`、`deps/minhook/`、`deps/nlohmann/` 与 `deps/webview2/` 为已记录 `PROVENANCE.md` 与许可证的随附依赖，请勿擅自将其替换为上游副本。

## 构建与验证入口

- **宿主构建**：`.\build.ps1`（支持 `-Configuration Release|Debug` 与可选的 `-PlatformToolset v143|v145`）。
- **文档与链接完整性检查**：`.\tools\test-docs.ps1 -StaticOnly`（静态指南/ABI 一致性与本地 Markdown 链接检查）或 `.\tools\test-docs.ps1`（同时编译并检查 `examples/minimal-plugin/MinimalPlugin.cpp`）。
- **无头源码与 ABI 校验**：`.\tools\validate-source.ps1`（包含 Release/Debug 宿主构建、MSVC 测试构建、无头测试套件、C ABI 校验、MinHook 隔离检查、最小插件校验及 `tools/test-package.ps1`）。
- **完整测试运行器**：`.\tests\run-all.ps1`（支持 `-Configuration`、`-SkipBuild`、`-SkipFixtures`、`-Only <suite,...>`）。
- **宿主打包验证**：`.\tools\test-package.ps1` 与 `.\tools\package-release.ps1`。
- **独立管理器原型（`frontend/`）**：在 `frontend/` 目录内执行 `npm ci`、`npm run typecheck`、`npm test`、`npm run build`。

## 文档与交接规范

- 仅将长期有效的用户、插件、架构与构建文档保留在 `docs/`（由 [docs/README.md](docs/README.md) 索引）、`wiki/` 以及 [tests/DESKTOP_UI.md](tests/DESKTOP_UI.md) 中。
- 不要将 `docs/history/` 或阶段性/审计/交接报告提交至 Git 跟踪范围。
- 仅限本地保存的会话交接、调研笔记与已被取代的阶段性报告请存放在 `DevAgents/handoffs/` 中（已通过 `.gitignore` 忽略）。

## 安全、作用域与汇报规则

- **实机部署与游戏控制边界**：当具备自动化实机验收条件（如已知游戏目录与 `GakuAutoTools` 自动化工具）时，可先将目标文件备份至 `backup/{timestamp}/`（不得提交进 Git），再部署至游戏目录尝试自行实机验收；若为不稳定的新功能探索，默认需在验收完毕后还原环境；若为针对已知问题的修复，验收通过后可默认留在游戏目录。不具备自动化实机验收条件时，仍不得擅自部署或控制游戏。
- 除非当前任务明确授权，否则严禁访问真实用户资产或个人配置、发布 Release，或推送/修改远程仓库。
- **Git 检查点与工作区策略**：`feat/<name>` 与 `fix/<name>` 分支在完成一轮修改后即自动本地提交作为检查点，保持工作区干净；`dev` 分支仅在实机验收已通过时自动本地提交作为检查点，若仅通过离线测试则保留改动在工作区（文档契约或治理修订经用户明确授权后可本地提交）。
- **外部/上游 PR 过滤**：若向外部/上游仓库提交 PR，默认不要把 `AGENTS.md`、`DevAgents/` 等本地代理工作规约一并带入 PR。
- 保持既有工作成果与提交历史完整；不要重置、覆盖或删除无关文件或提交。
- 必须如实汇报实际执行的命令、真实结果以及任何被跳过的检查项；本地构建与合成测试不能替代游戏内实机验收。
