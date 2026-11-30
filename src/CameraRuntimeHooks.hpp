// SPDX-License-Identifier: MIT
#pragma once

#include "GakuPlugin.h"
#include <cstdint>

namespace GakuLoader::CameraRuntime {

// Resolves IL2CPP camera/transform/Cinemachine/SRP symbols and installs the
// unified loader-owned CameraCoordinator hooks when needed.
// Must run on an IL2CPP-attached thread after GameAssembly domain is ready.
bool EnsureInstalled();
void Shutdown();

#if defined(GAKULOADER_TEST_SEAMS)
struct TestHookBackend {
    GakuStatus (*acquireBatch)(const GakuHookRequest* requests, uint32_t count){nullptr};
    GakuStatus (*acquireSingle)(void* target, void* detour, void** original){nullptr};
    GakuStatus (*releaseSingle)(void* target){nullptr};
};
void SetHookBackendForTest(const TestHookBackend* backend) noexcept;
bool InstallRequiredHooksForTest(const GakuHookRequest* requests, uint32_t count) noexcept;
void InvokeBeginRenderPairForTest(void* camera, void (*origBegin)(void*, void*, void*),
    void (*origManager)(void*, void*, void*)) noexcept;
void ResetForTest() noexcept;
#endif

} // namespace GakuLoader::CameraRuntime
