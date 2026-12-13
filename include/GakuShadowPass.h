// SPDX-License-Identifier: MIT
//
// GakuLoader Public Plugin SDK
// See the applicable MIT license notice.

#ifndef GAKU_SHADOW_PASS_H
#define GAKU_SHADOW_PASS_H

#include "GakuPlugin.h"
#include <stdint.h>

#ifndef GAKU_CALL
#if defined(_WIN32) && !defined(_WIN64) && !defined(__x86_64__)
#define GAKU_CALL __cdecl
#else
#define GAKU_CALL
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Shared observer/bypass service for VL.Rendering.DrawActorShadowPass::AddRenderPasses.
   Plugins observe or request pass bypass without acquiring competing exclusive MinHooks. */
#define GAKU_SERVICE_SHADOW_PASS "gakuloader.shadow-pass"
#define GAKU_SHADOW_PASS_VERSION 1u

typedef struct GakuShadowPassCallbacksV1 {
    uint32_t abiVersion; /* GAKU_SHADOW_PASS_VERSION */
    uint32_t structSize; /* sizeof(GakuShadowPassCallbacksV1) */
    void* userData;
    /* Invoked on the render/main thread before forwarding to the original AddRenderPasses.
       All observers see `outBypass` initialized to 0; if any observer sets `*outBypass = 1`,
       the host dispatches all remaining before-observers, skips original AddRenderPasses,
       and skips after-observers. */
    void (GAKU_CALL *onBeforeAddRenderPasses)(
        void* userData,
        void* passSelf,
        void* renderer,
        void* renderingData,
        uint8_t* outBypass);
    /* Invoked in reverse registration order after original AddRenderPasses runs (when not bypassed). */
    void (GAKU_CALL *onAfterAddRenderPasses)(
        void* userData,
        void* passSelf,
        void* renderer,
        void* renderingData);
} GakuShadowPassCallbacksV1;

typedef struct GakuShadowPassServiceV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    void* context;
    /* Registers callbacks for the plugin represented by `context`. */
    GakuStatus (GAKU_CALL *registerObserver)(
        void* context,
        const GakuShadowPassCallbacksV1* callbacks);
    GakuStatus (GAKU_CALL *unregisterObserver)(void* context);
} GakuShadowPassServiceV1;

#ifdef __cplusplus
}
#endif

#endif
