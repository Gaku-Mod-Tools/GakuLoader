# Contributing to GakuLoader

This document defines the branch promotion workflow, ABI stability rules, and local verification expectations for `GakuLoader`. See [AGENTS.md](AGENTS.md) for agent and repository operational boundaries.

## Branch & Release Model (5-Tier Promotion Flow)

Changes move strictly forward through five tiers:

```text
feature/*  -->  dev  -->  main  -->  vX.Y.Z tag  -->  GitHub Release
```

| Tier | Purpose & Rules |
| --- | --- |
| `feature/*` | Short-lived topic or fix branches branched from `dev` for isolated implementation, tests, or documentation updates. Verify locally before merging back to `dev`. |
| `dev` | Primary integration branch where validated features, bug fixes, and documentation governance updates converge prior to release. |
| `main` | Stable, release-ready branch. Promoted from `dev` (typically via `git merge --ff-only dev`) once integration checks and documentation are aligned. |
| `vX.Y.Z` tag | Immutable SemVer tag (for example `v1.1.0`) created on a validated `main` commit. |
| GitHub Release | Published release anchored to the `vX.Y.Z` tag, attaching host release artifacts produced by `tools/package-release.ps1` and release notes. |

- Do not develop directly on `main` or rewrite shared history on `dev` / `main`.
- Keep `GakuLoader/include/` public C-ABI headers synchronized with `GakuLoader-API` when introducing or updating SDK contracts.

## Coding, ABI, and Build Constraints

- **C ABI stability**: Preserve existing field offsets, enum values, and function signatures in `include/GakuPlugin.h` and released v1 headers. Extend capabilities via additive optional services or versioned structs rather than mutating frozen v1 layouts.
- **Compiler & CRT**: Build with MSVC v143 (VS 2022) or MSVC v145 (VS 2026), x64, C++20, UTF-8, and static CRT (`/MT`). Never enable Control Flow Guard (`/guard:cf`), as MinHook dynamic trampolines will abort under CFG.
- **Vendored dependencies**: `deps/imgui/`, `deps/minhook/`, `deps/nlohmann/`, and `deps/webview2/` are vendored with recorded provenance and licenses; do not silently replace them.
- **Keep build outputs local**: Place build products and logs under `build/` (ignored by git).

## Verification Before Commit / Promotion

- **Documentation & link integrity**:
  ```powershell
  .\tools\test-docs.ps1 -StaticOnly
  ```
  Run `.\tools\test-docs.ps1` (without `-StaticOnly`) when MSVC is available to also compile and verify `examples/minimal-plugin/MinimalPlugin.cpp`.
- **Headless source & ABI validation**:
  ```powershell
  .\tools\validate-source.ps1
  ```
- **Host release staging check**:
  ```powershell
  .\tools\test-package.ps1
  ```
- **Isolated Manager prototype frontend** (when touching `frontend/`):
  ```powershell
  cd frontend
  npm ci
  npm run typecheck
  npm test
  npm run build
  ```
