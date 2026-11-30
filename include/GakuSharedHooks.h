// SPDX-License-Identifier: MIT
//
// GakuLoader Public Plugin SDK
// See the applicable MIT license notice.

#pragma once
#include "GakuPlugin.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GAKU_SERVICE_SHARED_HOOKS "gakuloader.shared-hooks"
#define GAKU_SHARED_HOOKS_VERSION 1u

typedef void (*GakuDiagnosticLogObserverFn)(
    void* userData, int32_t logType, int32_t logOption,
    void* il2cppMessage, void* il2cppContext, void* methodInfo);

typedef uint32_t (*GakuInputCaptureProbeFn)(void* userData);

enum GakuSharedSwapChainFlags {
    GAKU_SHARED_SWAPCHAIN_DEFAULT = 0u,
    // Schedule this hook after capture/telemetry hooks, immediately before
    // the underlying DXGI SwapChain::Present / ResizeBuffers implementation.
    GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL = 1u << 0,
};

/* Experimental contract (GakuLoader-API 0.1.0 Developer Preview).
   Optional service table extending host interoperability without changing
   GakuPlugin.h; layout and semantics may evolve prior to stabilization in 1.0.0. */
typedef struct GakuSharedHooksV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    void* context;
    /* Acquire a cooperative DXGI swap-chain hook (Present, Present1, ResizeBuffers).
       Returns GAKU_E_UNAVAILABLE when `target` is not one of those swap-chain methods. */
    GakuStatus (*acquireSwapChain)(
        void* context, void* target, void* detour, void** original, uint32_t flags);
    GakuStatus (*releaseSwapChain)(void* context, void* target);
    /* Attach an observer to the host's process-lifetime DebugLogHandler::Internal_Log
       boundary without invoking Unity's original official diagnostic sink. */
    GakuStatus (*registerLogObserver)(
        void* context, void* target, GakuDiagnosticLogObserverFn observer,
        void* userData, void** noopOriginalOut);
    GakuStatus (*unregisterLogObserver)(void* context);
    /* Report whether an external in-game overlay inside Unity currently captures
       keyboard/text input so loader hotkeys remain suppressed while typing. */
    GakuStatus (*registerInputCaptureProbe)(
        void* context, GakuInputCaptureProbeFn probe, void* userData);
    GakuStatus (*unregisterInputCaptureProbe)(void* context);
} GakuSharedHooksV1;

#ifdef __cplusplus
}
#endif
