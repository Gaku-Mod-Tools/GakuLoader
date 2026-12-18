// SPDX-License-Identifier: MIT
//
// GakuLoader Swing Physics & Policy Coordinators.
// - SwingPhysics: single-detour ProcessAnimation arbitration (gakuloader.swing-physics v1)
// - SwingPolicy: lease-based solver policy & telemetry control plane (gakuloader.swing-policy v1)

#pragma once
#include "GakuSwingPhysics.h"
#include "GakuSwingPolicy.h"
#include <cstdint>

namespace GakuLoader::SwingPhysics {

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output);
void RetireOwner(void* owner, const char* ownerId = nullptr);
void Shutdown();

#if defined(GAKULOADER_TEST_SEAMS)
using HookInstallerFn = GakuStatus (*)(void* target, void* detour, void** original);
void BindHookInstallerForTest(HookInstallerFn installer) noexcept;
void InvokeTargetForTest(
    void* target,
    void* swingOrSkeleton,
    void* stream,
    uintptr_t callerReturnAddress,
    void (*original)(void*, void*, void*),
    void* extraArg = nullptr) noexcept;
void ResetForTest() noexcept;
#endif

} // namespace GakuLoader::SwingPhysics

namespace GakuLoader::SwingPolicy {

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output);
void RetireOwner(void* owner, const char* ownerId = nullptr);
void Shutdown();

#if defined(GAKULOADER_TEST_SEAMS)
void BindMainThreadCheckForTest(bool (*fn)()) noexcept;
void ResetForTest() noexcept;
#endif

} // namespace GakuLoader::SwingPolicy
