# GakuLoader Agent Guidelines

Active native `version.dll` proxy plugin loader repository (`git-work/GakuLoader`: `dev` integration worktree and `main` release-ready worktree).

## Branch & Release Model

GakuLoader follows the 5-tier promotion flow documented in [CONTRIBUTING.md](CONTRIBUTING.md):

- `feature/*` -> `dev` -> `main` -> `vX.Y.Z` tag -> GitHub Release.
- Land validated integration changes on `dev`, promote `dev` to `main` via `git merge --ff-only dev`, and never develop directly on `main` or rewrite shared history on `dev` / `main`.
- Keep build outputs, caches, and logs under gitignored `build/`.

## C ABI, Contract Sync & Build Rules

- **C ABI stability**: Preserve existing field offsets, enum values, and function signatures in [include/GakuPlugin.h](include/GakuPlugin.h) and released v1 headers. Extend capabilities via additive optional services or versioned structs rather than mutating frozen v1 layouts.
- **Canonical contract sync (`GakuLoader-API`)**: Public C/C++ contract headers under `include/` are canonically maintained in `../GakuLoader-API`. Verify and sync downstream headers using `..\sync-gakuloader-api.ps1 -Check` / `-Apply` instead of letting `GakuLoader/include/` diverge locally.
- **Compiler & CRT**: Build with MSVC v143 (VS 2022) or MSVC v145 (VS 2026), x64, C++20, UTF-8, and static CRT (`/MT`). Never enable Control Flow Guard (`/guard:cf`), as MinHook dynamic trampolines will abort under CFG.
- **Vendored dependencies**: `deps/imgui/`, `deps/minhook/`, `deps/nlohmann/`, and `deps/webview2/` are vendored with recorded `PROVENANCE.md` and licenses; do not silently replace them with upstream copies.

## Build & Verification Entrypoints

- **Host build**: `.\build.ps1` (`-Configuration Release|Debug`, optional `-PlatformToolset v143|v145`).
- **Documentation & link integrity**: `.\tools\test-docs.ps1 -StaticOnly` (static guide/ABI consistency and local Markdown link checks) or `.\tools\test-docs.ps1` (also compiles and checks `examples/minimal-plugin/MinimalPlugin.cpp`).
- **Headless source & ABI validation**: `.\tools\validate-source.ps1` (Release/Debug host builds, MSVC test build, headless suites, C ABI check, MinHook isolation, minimal-plugin check, and `tools/test-package.ps1`).
- **Full test runner**: `.\tests\run-all.ps1` (supports `-Configuration`, `-SkipBuild`, `-SkipFixtures`, `-Only <suite,...>`).
- **Host package verification**: `.\tools\test-package.ps1` and `.\tools\package-release.ps1`.
- **Isolated Manager prototype (`frontend/`)**: `npm ci`, `npm run typecheck`, `npm test`, `npm run build` inside `frontend/`.

## Documentation & Handoff Hygiene

- Keep only long-term persistent user, plugin, architecture, and build docs in `docs/` (indexed by [docs/README.md](docs/README.md)), `wiki/`, and [tests/DESKTOP_UI.md](tests/DESKTOP_UI.md).
- Do not add `docs/history/` or point-in-time stage/audit/handoff reports to tracked Git.
- Store local-only session handoffs, investigation notes, and superseded stage reports in `DevAgents/handoffs/` (gitignored via `.gitignore`).

## Safety, Scope & Reporting

- Do not install, deploy to game directories, start/control a game, access real user assets or personal configurations, publish a release, or push/modify remote repositories unless explicitly authorized by the current task.
- Preserve existing work and history; do not reset, overwrite, or delete unrelated files or commits.
- Report exact commands executed, actual results, and any skipped checks; local builds and synthetic tests do not substitute for in-game acceptance.
