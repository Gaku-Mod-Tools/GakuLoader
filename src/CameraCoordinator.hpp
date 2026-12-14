// SPDX-License-Identifier: MIT
//
// GakuLoader Camera & Authority Coordinator (Prototype v1).
// Owns the single runtime gateway when enabled and enforces gakuloader.camera
// and gakuloader.camera-authority contracts across plugins.

#pragma once
#include "GakuCamera.h"
#include "GakuCameraAuthority.h"
#include "GakuRenderCoordination.h"
#include "GakuShadowPass.h"
#include <cstdint>
#include <string>

namespace GakuLoader::CameraCoord {

struct RuntimeOps {
    bool (*isReady)(){nullptr};
    bool (*onMainThread)(){nullptr};
    void* (*getMainCamera)(){nullptr};
    bool (*isAlive)(void* obj){nullptr};
    void* (*getTransform)(void* component){nullptr};
    void* (*selfPtr)(void* managedObj){nullptr};
    void* (*getGameObject)(void* component){nullptr};
    bool (*readState)(void* camera, GakuCameraStateV1& outState){nullptr};
    bool (*writeState)(void* camera, const GakuCameraStateV1& state, uint32_t resourceMask){nullptr};
    uint32_t (*capabilityMask)(){nullptr};
    uint32_t (*renderCoordCapabilityMask)(){nullptr};
};

// Marks that at least one plugin queried camera or camera-authority services,
// so GameHook installs the unified camera gateway before RuntimeReady.
void MarkRequested() noexcept;
bool IsRequested() noexcept;

// Called by CameraRuntimeHooks after resolving IL2CPP & installing hooks,
// or by unit tests with synthetic ops.
void BindRuntimeOps(const RuntimeOps& ops) noexcept;
void ClearRuntimeOps() noexcept;

// Service entry points bound to PluginOwner in PluginHost::QueryService.
GakuStatus GetCameraService(void* owner, uint32_t version, uint32_t size, void* output);
GakuStatus GetAuthorityService(void* owner, uint32_t version, uint32_t size, void* output);

// Lifecycle cleanup when a plugin retires or loader shuts down.
void RetireOwner(void* owner, const char* ownerId = nullptr);
void Shutdown();

// Hook gateway callbacks invoked by CameraRuntimeHooks on the Unity main thread.
struct EnforcementState {
    bool active{false};
    void* targetCamera{nullptr};
    void* targetTransform{nullptr};
    void* targetCameraSelf{nullptr};
    void* targetTransformSelf{nullptr};
    GakuCameraDesiredStateV1 desired{};
    bool hasRenderCallback{false};
    uint64_t leaseId{0};
    void (*onBeforeCameraRender)(void* userData, uint64_t leaseId, void* camera){nullptr};
    void* renderUserData{nullptr};
};

bool IsCoordinatorWriting() noexcept;
void SetCoordinatorWriting(bool writing) noexcept;
bool FastMatchesTransformSelf(void* trSelf) noexcept;
bool FastMatchesCameraSelf(void* camSelf, uint32_t anyResourceMask) noexcept;
EnforcementState SnapshotEnforcement() noexcept;
void RecordExternalIntercept() noexcept;
bool ShouldSuppressVldof() noexcept;
void InvokeActiveBeforeRender(void* camera) noexcept;
GakuStatus ComputeEffectiveBaseView(void* owner, void* camera, uint32_t outputSize, GakuCameraStateV1* outState);

#if defined(GAKULOADER_TEST_SEAMS)
void ResetForTest() noexcept;
#endif

} // namespace GakuLoader::CameraCoord

namespace GakuLoader::RenderCoord {

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output);
void RetireOwner(void* owner, const char* ownerId = nullptr);
void Shutdown();

void InvokeBeginCameraPre(void* camera) noexcept;
void InvokeBeginCameraPost(void* camera) noexcept;
void InvokeEndCameraPost(void* camera) noexcept;
void InvokeBeforePushCameraState(void* brain, void* cameraState, const GakuCameraStateV1* effectiveBaseView) noexcept;
void InvokeAfterPushCameraState(void* brain, void* outputCamera) noexcept;

#if defined(GAKULOADER_TEST_SEAMS)
void ResetForTest() noexcept;
#endif

} // namespace GakuLoader::RenderCoord

namespace GakuLoader::ShadowPass {

using EnsureHookFn = GakuStatus (*)();

void BindHookInstaller(EnsureHookFn installer) noexcept;
bool HasObservers() noexcept;
GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output);
void RetireOwner(void* owner, const char* ownerId = nullptr);
void Shutdown();

void InvokeAddRenderPasses(
    void* passSelf,
    void* renderer,
    void* renderingData,
    void (*original)(void*, void*, void*, void*),
    void* methodInfo) noexcept;

#if defined(GAKULOADER_TEST_SEAMS)
void ResetForTest() noexcept;
#endif

} // namespace GakuLoader::ShadowPass
