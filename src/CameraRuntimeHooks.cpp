// SPDX-License-Identifier: MIT

#include "CameraRuntimeHooks.hpp"
#include "CameraCoordinator.hpp"
#include "GameHook.hpp"
#include "Host.hpp"
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace GakuLoader::CameraRuntime {

namespace {

struct Vec3 { float x, y, z; };
struct Quat { float x, y, z, w; };

Quat QuatNormalize(Quat q) noexcept {
    const float n = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!std::isfinite(n) || n < 1e-12f) return {0.f, 0.f, 0.f, 1.f};
    const float inv = 1.0f / std::sqrt(n);
    return {q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

Quat QuatInverse(Quat q) noexcept {
    const float n = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!std::isfinite(n) || n < 1e-12f) return {0.f, 0.f, 0.f, 1.f};
    const float inv = 1.0f / n;
    return {-q.x * inv, -q.y * inv, -q.z * inv, q.w * inv};
}

Quat QuatMul(Quat a, Quat b) noexcept {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

using ResolveIcallFn = void* (*)(const char*);
using FieldFromNameFn = void* (*)(void*, const char*);
using FieldGetTypeFn = void* (*)(void*);
using FieldGetFlagsFn = uint32_t (*)(void*);
using FieldGetOffsetFn = int (*)(void*);
using FieldGetValueFn = void (*)(void*, void*, void*);
using TypeGetCodeFn = int (*)(void*);
using MethodGetParamFn = void* (*)(const void*, uint32_t);
using ClassGetMethodFn = void* (*)(void*, const char*, int);

using GetMainFn = void* (*)(void*);
using OpImplicitFn = bool (*)(void*, void*);
using GetComponentTransformFn = void* (*)(void*, void*);
using GetComponentGameObjectFn = void* (*)(void*, void*);
using GetParentFn = void* (*)(void*, void*);
using GetVec3Fn = Vec3 (*)(void*, void*);
using GetQuatFn = Quat (*)(void*, void*);
using InversePointFn = void (*)(void*, Vec3*, Vec3*);
using SetVec3Fn = void (*)(void*, Vec3*);
using SetQuatFn = void (*)(void*, Quat*);
using SetPoseFn = void (*)(void*, Vec3*, Quat*);
using GetFloatFn = float (*)(void*);
using SetFloatFn = void (*)(void*, float);
using GetBoolFn = bool (*)(void*);
using SetBoolFn = void (*)(void*, bool);
using GetClipFn = float (*)(void*, void*);
using SetClipFn = void (*)(void*, float, void*);
using PushStateFn = void (*)(void*, void*, void*);
using GetOutputCameraFn = void* (*)(void*, void*);
using RenderBeginFn = void (*)(void*, void*, void*);
using VldofIsActiveFn = bool (*)(void*, void*);

std::mutex g_installMutex;
std::atomic<bool> g_ready{false};
bool g_attempted{false};
bool g_nativeSelf{false};

void* g_cachedPtrField{nullptr};
FieldGetValueFn g_fieldGetValue{nullptr};

GetMainFn g_getMain{nullptr};
OpImplicitFn g_alive{nullptr};
GetComponentTransformFn g_getTransform{nullptr};
GetComponentGameObjectFn g_getGameObject{nullptr};
GetParentFn g_getParent{nullptr};
GetVec3Fn g_getWorldPos{nullptr};
GetQuatFn g_getWorldRot{nullptr};
InversePointFn g_inversePoint{nullptr};
GetFloatFn g_getFov{nullptr};
GetFloatFn g_getOrthoSize{nullptr};
GetBoolFn g_getOrtho{nullptr};
GetClipFn g_getNearClip{nullptr};
SetClipFn g_setNearClip{nullptr};
GetClipFn g_getFarClip{nullptr};
SetClipFn g_setFarClip{nullptr};

SetVec3Fn g_origWorldPos{nullptr};
SetVec3Fn g_origLocalPos{nullptr};
SetQuatFn g_origWorldRot{nullptr};
SetQuatFn g_origLocalRot{nullptr};
SetPoseFn g_origWorldPose{nullptr};
SetPoseFn g_origLocalPose{nullptr};
SetFloatFn g_origSetFov{nullptr};
SetFloatFn g_origSetOrthoSize{nullptr};
SetBoolFn g_origSetOrtho{nullptr};
SetFloatFn g_origSetNearClip{nullptr};
SetFloatFn g_origSetFarClip{nullptr};
PushStateFn g_origPushState{nullptr};
GetOutputCameraFn g_getOutputCamera{nullptr};
RenderBeginFn g_origBeginRender{nullptr};
RenderBeginFn g_origManagerBeginRender{nullptr};
RenderBeginFn g_origEndRender{nullptr};
RenderBeginFn g_origManagerEndRender{nullptr};
VldofIsActiveFn g_origVldofIsActive{nullptr};

// Cinemachine CameraState unboxed offsets
int g_offLensFov{0x00};
int g_offRawPos{0x48};
int g_offRawRot{0x54};
int g_offDamping{0x64};
int g_offPosCorr{0x74};
int g_offRotCorr{0x80};
bool g_hasCinemachineOffsets{false};

std::vector<void*> g_installedTargets;

void* SelfPtr(void* managed) noexcept {
    if (!managed) return nullptr;
    if (!g_nativeSelf) return managed;
    if (!g_cachedPtrField || !g_fieldGetValue) return nullptr;
    void* native = nullptr;
    g_fieldGetValue(managed, g_cachedPtrField, &native);
    return native;
}

bool IsObjectAlive(void* obj) noexcept {
    return obj && g_alive && g_alive(obj, nullptr);
}

bool ReadCameraStateImpl(void* camera, GakuCameraStateV1& out) noexcept {
    if (!IsObjectAlive(camera) || !g_getTransform || !g_getWorldPos || !g_getWorldRot ||
        !g_getFov || !g_getOrthoSize || !g_getOrtho) {
        return false;
    }
    void* tr = g_getTransform(camera, nullptr);
    if (!IsObjectAlive(tr)) return false;
    void* camSelf = SelfPtr(camera);
    if (!camSelf) return false;
    const Vec3 p = g_getWorldPos(tr, nullptr);
    const Quat q = QuatNormalize(g_getWorldRot(tr, nullptr));
    const float fov = g_getFov(camSelf);
    const float orthoSize = g_getOrthoSize(camSelf);
    const bool ortho = g_getOrtho(camSelf);
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
        !std::isfinite(fov) || !std::isfinite(orthoSize)) {
        return false;
    }
    out.abiVersion = GAKU_CAMERA_VERSION;
    out.structSize = sizeof(GakuCameraStateV1);
    out.position[0] = p.x;
    out.position[1] = p.y;
    out.position[2] = p.z;
    out.rotation[0] = q.x;
    out.rotation[1] = q.y;
    out.rotation[2] = q.z;
    out.rotation[3] = q.w;
    out.fov = fov;
    out.orthographicSize = orthoSize;
    out.nearClipPlane = g_getNearClip ? g_getNearClip(camera, nullptr) : 0.0f;
    out.farClipPlane = g_getFarClip ? g_getFarClip(camera, nullptr) : 0.0f;
    out.stateFlags = (ortho ? GAKU_CAMERA_STATE_ORTHOGRAPHIC : 0u) |
        ((g_getNearClip && g_getFarClip) ? GAKU_CAMERA_STATE_HAS_CLIP : 0u);
    out.reserved = 0;
    return true;
}

bool WriteCameraStateImpl(void* camera, const GakuCameraStateV1& state, uint32_t resourceMask) noexcept {
    if (!IsObjectAlive(camera) || !g_getTransform) return false;
    void* tr = g_getTransform(camera, nullptr);
    if (!IsObjectAlive(tr)) return false;
    void* camSelf = SelfPtr(camera);
    void* trSelf = SelfPtr(tr);
    if (!camSelf || !trSelf) return false;

    if ((resourceMask & GAKU_CAMERA_RES_POSE) != 0) {
        if (!g_origLocalPose || !g_getParent || !g_inversePoint || !g_getWorldRot) return false;
        Vec3 pos{state.position[0], state.position[1], state.position[2]};
        Quat rot = QuatNormalize({state.rotation[0], state.rotation[1], state.rotation[2], state.rotation[3]});
        if (!std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z)) return false;
        if (void* parent = g_getParent(tr, nullptr); IsObjectAlive(parent)) {
            void* parentSelf = SelfPtr(parent);
            if (!parentSelf) return false;
            Vec3 local{};
            g_inversePoint(parentSelf, &pos, &local);
            pos = local;
            const Quat pRot = QuatNormalize(g_getWorldRot(parent, nullptr));
            rot = QuatNormalize(QuatMul(QuatInverse(pRot), rot));
        }
        g_origLocalPose(trSelf, &pos, &rot);
    }

    if ((resourceMask & GAKU_CAMERA_RES_LENS) != 0) {
        if (g_origSetOrtho) {
            g_origSetOrtho(camSelf, (state.stateFlags & GAKU_CAMERA_STATE_ORTHOGRAPHIC) != 0);
        }
        if (g_origSetOrthoSize && std::isfinite(state.orthographicSize) && state.orthographicSize > 0.0f) {
            g_origSetOrthoSize(camSelf, state.orthographicSize);
        }
        if (g_origSetFov && std::isfinite(state.fov) && state.fov >= 1.0f && state.fov <= 179.0f) {
            g_origSetFov(camSelf, state.fov);
        }
        if ((state.stateFlags & GAKU_CAMERA_STATE_HAS_CLIP) != 0) {
            if (std::isfinite(state.nearClipPlane) && state.nearClipPlane > 0.0f) {
                if (g_origSetNearClip) g_origSetNearClip(camSelf, state.nearClipPlane);
                else if (g_setNearClip) g_setNearClip(camera, state.nearClipPlane, nullptr);
            }
            if (std::isfinite(state.farClipPlane) && state.farClipPlane > 0.0f) {
                if (g_origSetFarClip) g_origSetFarClip(camSelf, state.farClipPlane);
                else if (g_setFarClip) g_setFarClip(camera, state.farClipPlane, nullptr);
            }
        }
    }
    return true;
}

void ReapplyPoseAfterExternalWrite(void* trSelf) noexcept {
    if (CameraCoord::IsCoordinatorWriting() ||
        !CameraCoord::FastMatchesTransformSelf(trSelf) ||
        !IsOnMainThread()) {
        return;
    }
    const auto st = CameraCoord::SnapshotEnforcement();
    if (!st.active || !st.targetCamera || !trSelf || trSelf != st.targetTransformSelf) return;
    if ((st.desired.resourceMask & GAKU_CAMERA_RES_POSE) == 0) return;

    CameraCoord::RecordExternalIntercept();
    GakuCameraStateV1 state{};
    std::memcpy(state.position, st.desired.position, sizeof(state.position));
    std::memcpy(state.rotation, st.desired.rotation, sizeof(state.rotation));
    CameraCoord::SetCoordinatorWriting(true);
    struct Reset { ~Reset() { CameraCoord::SetCoordinatorWriting(false); } } reset;
    WriteCameraStateImpl(st.targetCamera, state, GAKU_CAMERA_RES_POSE);
}

void Detour_WorldPos(void* trSelf, Vec3* p) {
    if (g_origWorldPos) g_origWorldPos(trSelf, p);
    ReapplyPoseAfterExternalWrite(trSelf);
}

void Detour_LocalPos(void* trSelf, Vec3* p) {
    if (g_origLocalPos) g_origLocalPos(trSelf, p);
    ReapplyPoseAfterExternalWrite(trSelf);
}

void Detour_WorldRot(void* trSelf, Quat* q) {
    if (g_origWorldRot) g_origWorldRot(trSelf, q);
    ReapplyPoseAfterExternalWrite(trSelf);
}

void Detour_LocalRot(void* trSelf, Quat* q) {
    if (g_origLocalRot) g_origLocalRot(trSelf, q);
    ReapplyPoseAfterExternalWrite(trSelf);
}

void Detour_WorldPose(void* trSelf, Vec3* p, Quat* q) {
    if (g_origWorldPose) g_origWorldPose(trSelf, p, q);
    ReapplyPoseAfterExternalWrite(trSelf);
}

void Detour_LocalPose(void* trSelf, Vec3* p, Quat* q) {
    if (g_origLocalPose) g_origLocalPose(trSelf, p, q);
    ReapplyPoseAfterExternalWrite(trSelf);
}

void Detour_SetFov(void* camSelf, float v) {
    if (!CameraCoord::IsCoordinatorWriting() &&
        CameraCoord::FastMatchesCameraSelf(camSelf, GAKU_CAMERA_RES_LENS) && IsOnMainThread()) {
        const auto st = CameraCoord::SnapshotEnforcement();
        if (st.active && (st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0 &&
            camSelf && camSelf == st.targetCameraSelf &&
            std::isfinite(st.desired.fov) && st.desired.fov >= 1.0f && st.desired.fov <= 179.0f) {
            CameraCoord::RecordExternalIntercept();
            v = st.desired.fov;
        }
    }
    if (g_origSetFov) g_origSetFov(camSelf, v);
}

void Detour_SetOrthoSize(void* camSelf, float v) {
    if (!CameraCoord::IsCoordinatorWriting() &&
        CameraCoord::FastMatchesCameraSelf(camSelf, GAKU_CAMERA_RES_LENS) && IsOnMainThread()) {
        const auto st = CameraCoord::SnapshotEnforcement();
        if (st.active && (st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0 &&
            camSelf && camSelf == st.targetCameraSelf &&
            std::isfinite(st.desired.orthographicSize) && st.desired.orthographicSize > 0.0f) {
            CameraCoord::RecordExternalIntercept();
            v = st.desired.orthographicSize;
        }
    }
    if (g_origSetOrthoSize) g_origSetOrthoSize(camSelf, v);
}

void Detour_SetOrtho(void* camSelf, bool v) {
    if (!CameraCoord::IsCoordinatorWriting() &&
        CameraCoord::FastMatchesCameraSelf(camSelf, GAKU_CAMERA_RES_LENS) && IsOnMainThread()) {
        const auto st = CameraCoord::SnapshotEnforcement();
        if (st.active && (st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0 &&
            camSelf && camSelf == st.targetCameraSelf) {
            CameraCoord::RecordExternalIntercept();
            v = (st.desired.stateFlags & GAKU_CAMERA_STATE_ORTHOGRAPHIC) != 0;
        }
    }
    if (g_origSetOrtho) g_origSetOrtho(camSelf, v);
}

void Detour_SetNearClip(void* camSelf, float v) {
    if (!CameraCoord::IsCoordinatorWriting() &&
        CameraCoord::FastMatchesCameraSelf(camSelf, GAKU_CAMERA_RES_LENS) && IsOnMainThread()) {
        const auto st = CameraCoord::SnapshotEnforcement();
        if (st.active && (st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0 &&
            (st.desired.stateFlags & GAKU_CAMERA_STATE_HAS_CLIP) != 0 &&
            camSelf && camSelf == st.targetCameraSelf &&
            std::isfinite(st.desired.nearClipPlane) && st.desired.nearClipPlane > 0.0f) {
            CameraCoord::RecordExternalIntercept();
            v = st.desired.nearClipPlane;
        }
    }
    if (g_origSetNearClip) g_origSetNearClip(camSelf, v);
}

void Detour_SetFarClip(void* camSelf, float v) {
    if (!CameraCoord::IsCoordinatorWriting() &&
        CameraCoord::FastMatchesCameraSelf(camSelf, GAKU_CAMERA_RES_LENS) && IsOnMainThread()) {
        const auto st = CameraCoord::SnapshotEnforcement();
        if (st.active && (st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0 &&
            (st.desired.stateFlags & GAKU_CAMERA_STATE_HAS_CLIP) != 0 &&
            camSelf && camSelf == st.targetCameraSelf &&
            std::isfinite(st.desired.farClipPlane) && st.desired.farClipPlane > 0.0f) {
            CameraCoord::RecordExternalIntercept();
            v = st.desired.farClipPlane;
        }
    }
    if (g_origSetFarClip) g_origSetFarClip(camSelf, v);
}

void Detour_PushStateToUnityCamera(void* self, void* state, void* methodInfo) {
    if (IsOnMainThread() && self && state && g_hasCinemachineOffsets && IsObjectAlive(self)) {
        const auto st = CameraCoord::SnapshotEnforcement();
        bool matchesTarget = false;
        if (st.active && st.targetCamera && IsObjectAlive(st.targetCamera) && g_getGameObject) {
            matchesTarget = g_getGameObject(self, nullptr) == g_getGameObject(st.targetCamera, nullptr);
        }
        if (matchesTarget &&
            ((st.desired.resourceMask & (GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS)) != 0 ||
             (st.desired.suppressMask & GAKU_CAMERA_RES_CINEMACHINE) != 0)) {
            auto* base = static_cast<unsigned char*>(state);
            if ((st.desired.resourceMask & GAKU_CAMERA_RES_POSE) != 0) {
                *reinterpret_cast<Vec3*>(base + g_offRawPos) = {
                    st.desired.position[0], st.desired.position[1], st.desired.position[2]};
                *reinterpret_cast<Quat*>(base + g_offRawRot) = QuatNormalize({
                    st.desired.rotation[0], st.desired.rotation[1], st.desired.rotation[2], st.desired.rotation[3]});
            }
            if ((st.desired.suppressMask & GAKU_CAMERA_RES_CINEMACHINE) != 0) {
                *reinterpret_cast<Vec3*>(base + g_offDamping) = {0.f, 0.f, 0.f};
                *reinterpret_cast<Vec3*>(base + g_offPosCorr) = {0.f, 0.f, 0.f};
                *reinterpret_cast<Quat*>(base + g_offRotCorr) = {0.f, 0.f, 0.f, 1.f};
            }
            if ((st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0 &&
                std::isfinite(st.desired.fov) && st.desired.fov >= 1.0f && st.desired.fov <= 179.0f) {
                *reinterpret_cast<float*>(base + g_offLensFov) = st.desired.fov;
            }
        }
        auto* base = static_cast<const unsigned char*>(state);
        const Vec3 rawPos = *reinterpret_cast<const Vec3*>(base + g_offRawPos);
        const Quat rawRot = QuatNormalize(*reinterpret_cast<const Quat*>(base + g_offRawRot));
        const float rawFov = *reinterpret_cast<const float*>(base + g_offLensFov);
        GakuCameraStateV1 effectiveBaseView{};
        bool hasEffectiveBaseView = false;
        if (std::isfinite(rawPos.x) && std::isfinite(rawPos.y) && std::isfinite(rawPos.z) &&
            std::isfinite(rawFov) && rawFov >= 1.0f && rawFov <= 179.0f) {
            effectiveBaseView.abiVersion = GAKU_CAMERA_VERSION;
            effectiveBaseView.structSize = sizeof(effectiveBaseView);
            effectiveBaseView.position[0] = rawPos.x;
            effectiveBaseView.position[1] = rawPos.y;
            effectiveBaseView.position[2] = rawPos.z;
            effectiveBaseView.rotation[0] = rawRot.x;
            effectiveBaseView.rotation[1] = rawRot.y;
            effectiveBaseView.rotation[2] = rawRot.z;
            effectiveBaseView.rotation[3] = rawRot.w;
            effectiveBaseView.fov = rawFov;
            if (matchesTarget && (st.desired.resourceMask & GAKU_CAMERA_RES_LENS) != 0) {
                effectiveBaseView.orthographicSize = st.desired.orthographicSize;
                effectiveBaseView.nearClipPlane = st.desired.nearClipPlane;
                effectiveBaseView.farClipPlane = st.desired.farClipPlane;
                effectiveBaseView.stateFlags = st.desired.stateFlags;
            }
            hasEffectiveBaseView = true;
        }
        RenderCoord::InvokeBeforePushCameraState(self, state, hasEffectiveBaseView ? &effectiveBaseView : nullptr);
    }
    if (g_origPushState) g_origPushState(self, state, methodInfo);
    if (IsOnMainThread() && self && IsObjectAlive(self)) {
        void* outputCamera = g_getOutputCamera ? g_getOutputCamera(self, nullptr) : nullptr;
        RenderCoord::InvokeAfterPushCameraState(self, outputCamera);
    }
}

namespace {
thread_local int t_beginRenderDepth = 0;
thread_local void* t_beginRenderOuterCamera = nullptr;
thread_local bool t_beginRenderFiredForOuter = false;
thread_local int t_endRenderDepth = 0;
thread_local void* t_endRenderOuterCamera = nullptr;
thread_local bool t_endRenderFiredForOuter = false;

void InvokeBeforeRenderDeduplicated(void* camera, void (*orig)(void*, void*, void*),
    void* context, void* methodInfo) {
    if (t_beginRenderDepth == 0) {
        t_beginRenderOuterCamera = camera;
        t_beginRenderFiredForOuter = false;
    }
    ++t_beginRenderDepth;
    struct Guard {
        ~Guard() {
            --t_beginRenderDepth;
            if (t_beginRenderDepth == 0) {
                t_beginRenderOuterCamera = nullptr;
                t_beginRenderFiredForOuter = false;
            }
        }
    } guard;
    const bool isMain = IsOnMainThread();
    const bool dispatchHere = isMain &&
        ((t_beginRenderDepth == 1 && !t_beginRenderFiredForOuter) ||
         (t_beginRenderDepth > 1 && camera != t_beginRenderOuterCamera));
    if (dispatchHere) {
        RenderCoord::InvokeBeginCameraPre(camera);
    }
    if (orig) orig(context, camera, methodInfo);
    if (!isMain) return;
    if (t_beginRenderDepth == 1) {
        if (!t_beginRenderFiredForOuter) {
            t_beginRenderFiredForOuter = true;
            CameraCoord::InvokeActiveBeforeRender(camera);
            RenderCoord::InvokeBeginCameraPost(camera);
        }
    } else if (camera != t_beginRenderOuterCamera) {
        CameraCoord::InvokeActiveBeforeRender(camera);
        RenderCoord::InvokeBeginCameraPost(camera);
    }
}

void InvokeEndRenderDeduplicated(void* camera, void (*orig)(void*, void*, void*),
    void* context, void* methodInfo) {
    if (t_endRenderDepth == 0) {
        t_endRenderOuterCamera = camera;
        t_endRenderFiredForOuter = false;
    }
    ++t_endRenderDepth;
    struct Guard {
        ~Guard() {
            --t_endRenderDepth;
            if (t_endRenderDepth == 0) {
                t_endRenderOuterCamera = nullptr;
                t_endRenderFiredForOuter = false;
            }
        }
    } guard;
    if (orig) orig(context, camera, methodInfo);
    if (!IsOnMainThread()) return;
    if (t_endRenderDepth == 1) {
        if (!t_endRenderFiredForOuter) {
            t_endRenderFiredForOuter = true;
            RenderCoord::InvokeEndCameraPost(camera);
        }
    } else if (camera != t_endRenderOuterCamera) {
        RenderCoord::InvokeEndCameraPost(camera);
    }
}
} // namespace

void Detour_BeginCameraRendering(void* context, void* camera, void* methodInfo) {
    InvokeBeforeRenderDeduplicated(camera, g_origBeginRender, context, methodInfo);
}

void Detour_ManagerBeginCameraRendering(void* context, void* camera, void* methodInfo) {
    InvokeBeforeRenderDeduplicated(camera, g_origManagerBeginRender, context, methodInfo);
}

void Detour_EndCameraRendering(void* context, void* camera, void* methodInfo) {
    InvokeEndRenderDeduplicated(camera, g_origEndRender, context, methodInfo);
}

void Detour_ManagerEndCameraRendering(void* context, void* camera, void* methodInfo) {
    InvokeEndRenderDeduplicated(camera, g_origManagerEndRender, context, methodInfo);
}

bool Detour_VldofIsActive(void* self, void* methodInfo) {
    if (IsOnMainThread() && CameraCoord::ShouldSuppressVldof()) return false;
    return g_origVldofIsActive ? g_origVldofIsActive(self, methodInfo) : false;
}

void* ResolveCameraIcall(ResolveIcallFn resolve, const char* signature) {
    if (!resolve || !signature) return nullptr;
    if (void* full = resolve(signature)) return full;
    const char* args = std::strchr(signature, '(');
    if (!args) return nullptr;
    const std::string shortName(signature, static_cast<size_t>(args - signature));
    return resolve(shortName.c_str());
}

void* FindClassOpt(const char* asmBase, const char* ns, const char* name) {
    const std::string withDll = std::string(asmBase) + ".dll";
    if (void* k = ResolveIl2cppClass(withDll.c_str(), ns, name)) return k;
    return ResolveIl2cppClass(asmBase, ns, name);
}

int UnboxedOffset(FieldGetOffsetFn getOffset, void* field) {
    if (!getOffset || !field) return -1;
    const int off = getOffset(field);
    return off >= 16 ? off - 16 : off;
}

#if defined(GAKULOADER_TEST_SEAMS)
TestHookBackend g_testBackend{};
bool g_hasTestBackend{false};
#endif

GakuStatus AcquireBatchBackend(const GakuHookRequest* requests, uint32_t count) {
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_hasTestBackend && g_testBackend.acquireBatch) return g_testBackend.acquireBatch(requests, count);
#endif
    return AcquireHostHookBatch(requests, count);
}

GakuStatus AcquireSingleBackend(void* target, void* detour, void** orig) {
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_hasTestBackend && g_testBackend.acquireSingle) return g_testBackend.acquireSingle(target, detour, orig);
#endif
    return AcquireHostHook(target, detour, orig);
}

void ReleaseSingleBackend(void* target) {
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_hasTestBackend && g_testBackend.releaseSingle) { (void)g_testBackend.releaseSingle(target); return; }
#endif
    (void)ReleaseHostHook(target);
}

void ShutdownLocked() noexcept {
    g_ready.store(false, std::memory_order_release);
    CameraCoord::ClearRuntimeOps();
    for (void* target : g_installedTargets) {
        if (target) ReleaseSingleBackend(target);
    }
    g_installedTargets.clear();
    g_hasCinemachineOffsets = false;
    g_origWorldPos = nullptr;
    g_origLocalPos = nullptr;
    g_origWorldRot = nullptr;
    g_origLocalRot = nullptr;
    g_origWorldPose = nullptr;
    g_origLocalPose = nullptr;
    g_origSetFov = nullptr;
    g_origSetOrthoSize = nullptr;
    g_origSetOrtho = nullptr;
    g_origSetNearClip = nullptr;
    g_origSetFarClip = nullptr;
    g_origPushState = nullptr;
    g_getOutputCamera = nullptr;
    g_origBeginRender = nullptr;
    g_origManagerBeginRender = nullptr;
    g_origEndRender = nullptr;
    g_origManagerEndRender = nullptr;
    g_origVldofIsActive = nullptr;
}

bool InstallCoordinatorHook(const char* label, void* target, void* detour, void** orig) {
    if (!target) {
        LogWarn("[CameraCoordinator] missing target for %s", label);
        return false;
    }
    const GakuStatus st = AcquireSingleBackend(target, detour, orig);
    if (st != GAKU_OK || !*orig) {
        LogWarn("[CameraCoordinator] failed to acquire host hook %s (%p): status=%d", label, target, static_cast<int>(st));
        return false;
    }
    g_installedTargets.push_back(target);
    return true;
}

bool InstallRequiredBatchLocked(const std::vector<GakuHookRequest>& requests, const std::vector<const char*>& labels) {
    if (requests.empty()) return false;
    for (size_t i = 0; i < requests.size(); ++i) {
        if (!requests[i].target || !requests[i].detour || !requests[i].original) {
            LogWarn("[CameraCoordinator] missing target for %s", labels[i]);
            return false;
        }
    }
    const GakuStatus st = AcquireBatchBackend(requests.data(), static_cast<uint32_t>(requests.size()));
    if (st != GAKU_OK) {
        LogWarn("[CameraCoordinator] batch hook installation failed: status=%d (count=%zu)", static_cast<int>(st), requests.size());
        return false;
    }
    for (const auto& r : requests) {
        g_installedTargets.push_back(r.target);
    }
    return true;
}

} // namespace

bool EnsureInstalled() {
    if (g_ready.load(std::memory_order_acquire)) return true;
    std::lock_guard<std::mutex> lock(g_installMutex);
    if (g_ready.load(std::memory_order_acquire)) return true;
    if (g_attempted) return false;
    g_attempted = true;

    HMODULE ga = GetModuleHandleW(L"GameAssembly.dll");
    if (!ga) {
        LogWarn("[CameraCoordinator] GameAssembly.dll missing during hook setup");
        return false;
    }

    auto resolveIcall = reinterpret_cast<ResolveIcallFn>(GetProcAddress(ga, "il2cpp_resolve_icall"));
    auto findField = reinterpret_cast<FieldFromNameFn>(GetProcAddress(ga, "il2cpp_class_get_field_from_name"));
    auto fieldType = reinterpret_cast<FieldGetTypeFn>(GetProcAddress(ga, "il2cpp_field_get_type"));
    auto fieldFlags = reinterpret_cast<FieldGetFlagsFn>(GetProcAddress(ga, "il2cpp_field_get_flags"));
    auto fieldOffset = reinterpret_cast<FieldGetOffsetFn>(GetProcAddress(ga, "il2cpp_field_get_offset"));
    auto typeCode = reinterpret_cast<TypeGetCodeFn>(GetProcAddress(ga, "il2cpp_type_get_type"));
    g_fieldGetValue = reinterpret_cast<FieldGetValueFn>(GetProcAddress(ga, "il2cpp_field_get_value"));
    auto getMethodParam = reinterpret_cast<MethodGetParamFn>(GetProcAddress(ga, "il2cpp_method_get_param"));
    auto getMethodFromName = reinterpret_cast<ClassGetMethodFn>(GetProcAddress(ga, "il2cpp_class_get_method_from_name"));

    void* cameraClass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Camera");
    void* objectClass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Object");
    void* transformClass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Transform");
    void* componentClass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine", "Component");
    if (!resolveIcall || !cameraClass || !objectClass || !transformClass || !componentClass) {
        LogWarn("[CameraCoordinator] missing core UnityEngine classes");
        return false;
    }

    g_getMain = reinterpret_cast<GetMainFn>(ResolveIl2cppMethod(cameraClass, "get_main", 0));
    g_alive = reinterpret_cast<OpImplicitFn>(ResolveIl2cppMethod(objectClass, "op_Implicit", 1));
    g_getTransform = reinterpret_cast<GetComponentTransformFn>(ResolveIl2cppMethod(componentClass, "get_transform", 0));
    g_getGameObject = reinterpret_cast<GetComponentGameObjectFn>(ResolveIl2cppMethod(componentClass, "get_gameObject", 0));
    g_getParent = reinterpret_cast<GetParentFn>(ResolveIl2cppMethod(transformClass, "get_parent", 0));
    g_getWorldPos = reinterpret_cast<GetVec3Fn>(ResolveIl2cppMethod(transformClass, "get_position", 0));
    g_getWorldRot = reinterpret_cast<GetQuatFn>(ResolveIl2cppMethod(transformClass, "get_rotation", 0));
    g_getNearClip = reinterpret_cast<GetClipFn>(ResolveIl2cppMethod(cameraClass, "get_nearClipPlane", 0));
    g_setNearClip = reinterpret_cast<SetClipFn>(ResolveIl2cppMethod(cameraClass, "set_nearClipPlane", 1));
    g_getFarClip = reinterpret_cast<GetClipFn>(ResolveIl2cppMethod(cameraClass, "get_farClipPlane", 0));
    g_setFarClip = reinterpret_cast<SetClipFn>(ResolveIl2cppMethod(cameraClass, "set_farClipPlane", 1));

    g_nativeSelf = ResolveIl2cppMethod(cameraClass, "get_fieldOfView_Injected", 1) != nullptr;
    if (g_nativeSelf) {
        if (!findField || !fieldType || !fieldFlags || !fieldOffset || !typeCode || !g_fieldGetValue || !getMethodParam || !getMethodFromName) {
            LogWarn("[CameraCoordinator] missing IL2CPP field exports for Unity 6 nativeSelf");
            return false;
        }
        g_cachedPtrField = findField(objectClass, "m_CachedPtr");
        void* t = g_cachedPtrField ? fieldType(g_cachedPtrField) : nullptr;
        const int code = t ? typeCode(t) : -1;
        const int off = g_cachedPtrField ? fieldOffset(g_cachedPtrField) : -1;
        if (!g_cachedPtrField || code != 0x18 || (fieldFlags(g_cachedPtrField) & 0x10u) != 0 || off < 0) {
            LogWarn("[CameraCoordinator] invalid Object.m_CachedPtr metadata (code=%d off=%d)", code, off);
            return false;
        }
    }

    auto resolveCall = [&](const char* legacy, const char* current) {
        return ResolveCameraIcall(resolveIcall, g_nativeSelf ? current : legacy);
    };

    g_inversePoint = reinterpret_cast<InversePointFn>(resolveCall(
        "UnityEngine.Transform::InverseTransformPoint_Injected(UnityEngine.Vector3&,UnityEngine.Vector3&)",
        "UnityEngine.Transform::InverseTransformPoint_Injected(System.IntPtr,UnityEngine.Vector3&,UnityEngine.Vector3&)"));
    g_getFov = reinterpret_cast<GetFloatFn>(resolveCall(
        "UnityEngine.Camera::get_fieldOfView()",
        "UnityEngine.Camera::get_fieldOfView_Injected(System.IntPtr)"));
    g_getOrthoSize = reinterpret_cast<GetFloatFn>(resolveCall(
        "UnityEngine.Camera::get_orthographicSize()",
        "UnityEngine.Camera::get_orthographicSize_Injected(System.IntPtr)"));
    g_getOrtho = reinterpret_cast<GetBoolFn>(resolveCall(
        "UnityEngine.Camera::get_orthographic()",
        "UnityEngine.Camera::get_orthographic_Injected(System.IntPtr)"));

    if (!g_getMain || !g_alive || !g_getTransform || !g_getParent || !g_getWorldPos || !g_getWorldRot ||
        !g_inversePoint || !g_getFov || !g_getOrthoSize || !g_getOrtho) {
        LogWarn("[CameraCoordinator] incomplete Camera/Transform readers");
        return false;
    }

    void* tWorldPos = resolveCall("UnityEngine.Transform::set_position_Injected(UnityEngine.Vector3&)",
                                  "UnityEngine.Transform::set_position_Injected(System.IntPtr,UnityEngine.Vector3&)");
    void* tLocalPos = resolveCall("UnityEngine.Transform::set_localPosition_Injected(UnityEngine.Vector3&)",
                                  "UnityEngine.Transform::set_localPosition_Injected(System.IntPtr,UnityEngine.Vector3&)");
    void* tWorldRot = resolveCall("UnityEngine.Transform::set_rotation_Injected(UnityEngine.Quaternion&)",
                                  "UnityEngine.Transform::set_rotation_Injected(System.IntPtr,UnityEngine.Quaternion&)");
    void* tLocalRot = resolveCall("UnityEngine.Transform::set_localRotation_Injected(UnityEngine.Quaternion&)",
                                  "UnityEngine.Transform::set_localRotation_Injected(System.IntPtr,UnityEngine.Quaternion&)");
    void* tWorldPose = resolveCall("UnityEngine.Transform::SetPositionAndRotation_Injected(UnityEngine.Vector3&,UnityEngine.Quaternion&)",
                                   "UnityEngine.Transform::SetPositionAndRotation_Injected(System.IntPtr,UnityEngine.Vector3&,UnityEngine.Quaternion&)");
    void* tLocalPose = resolveCall("UnityEngine.Transform::SetLocalPositionAndRotation_Injected(UnityEngine.Vector3&,UnityEngine.Quaternion&)",
                                   "UnityEngine.Transform::SetLocalPositionAndRotation_Injected(System.IntPtr,UnityEngine.Vector3&,UnityEngine.Quaternion&)");
    void* tSetFov = resolveCall("UnityEngine.Camera::set_fieldOfView(System.Single)",
                                "UnityEngine.Camera::set_fieldOfView_Injected(System.IntPtr,System.Single)");
    void* tSetOrthoSize = resolveCall("UnityEngine.Camera::set_orthographicSize(System.Single)",
                                      "UnityEngine.Camera::set_orthographicSize_Injected(System.IntPtr,System.Single)");
    void* tSetOrtho = resolveCall("UnityEngine.Camera::set_orthographic(System.Boolean)",
                                  "UnityEngine.Camera::set_orthographic_Injected(System.IntPtr,System.Boolean)");

    void* pipelineClass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine.Rendering", "RenderPipeline");
    void* managerClass = FindClassOpt("UnityEngine.CoreModule", "UnityEngine.Rendering", "RenderPipelineManager");
    void* beginPtr = pipelineClass ? ResolveIl2cppMethod(pipelineClass, "BeginCameraRendering", 2) : nullptr;
    void* managerBeginPtr = managerClass ? ResolveIl2cppMethod(managerClass, "BeginCameraRendering", 2) : nullptr;
    if (!beginPtr && !managerBeginPtr) {
        LogWarn("[CameraCoordinator] BeginCameraRendering not resolved");
        ShutdownLocked();
        return false;
    }

    std::vector<GakuHookRequest> reqs = {
        {tWorldPos, reinterpret_cast<void*>(&Detour_WorldPos), reinterpret_cast<void**>(&g_origWorldPos)},
        {tLocalPos, reinterpret_cast<void*>(&Detour_LocalPos), reinterpret_cast<void**>(&g_origLocalPos)},
        {tWorldRot, reinterpret_cast<void*>(&Detour_WorldRot), reinterpret_cast<void**>(&g_origWorldRot)},
        {tLocalRot, reinterpret_cast<void*>(&Detour_LocalRot), reinterpret_cast<void**>(&g_origLocalRot)},
        {tWorldPose, reinterpret_cast<void*>(&Detour_WorldPose), reinterpret_cast<void**>(&g_origWorldPose)},
        {tLocalPose, reinterpret_cast<void*>(&Detour_LocalPose), reinterpret_cast<void**>(&g_origLocalPose)},
        {tSetFov, reinterpret_cast<void*>(&Detour_SetFov), reinterpret_cast<void**>(&g_origSetFov)},
        {tSetOrthoSize, reinterpret_cast<void*>(&Detour_SetOrthoSize), reinterpret_cast<void**>(&g_origSetOrthoSize)},
        {tSetOrtho, reinterpret_cast<void*>(&Detour_SetOrtho), reinterpret_cast<void**>(&g_origSetOrtho)},
    };
    std::vector<const char*> labels = {
        "Transform::set_position_Injected",
        "Transform::set_localPosition_Injected",
        "Transform::set_rotation_Injected",
        "Transform::set_localRotation_Injected",
        "Transform::SetPositionAndRotation_Injected",
        "Transform::SetLocalPositionAndRotation_Injected",
        "Camera::set_fieldOfView",
        "Camera::set_orthographicSize",
        "Camera::set_orthographic",
    };
    if (beginPtr) {
        reqs.push_back({beginPtr, reinterpret_cast<void*>(&Detour_BeginCameraRendering), reinterpret_cast<void**>(&g_origBeginRender)});
        labels.push_back("RenderPipeline::BeginCameraRendering");
    }
    if (managerBeginPtr && managerBeginPtr != beginPtr) {
        reqs.push_back({managerBeginPtr, reinterpret_cast<void*>(&Detour_ManagerBeginCameraRendering), reinterpret_cast<void**>(&g_origManagerBeginRender)});
        labels.push_back("RenderPipelineManager::BeginCameraRendering");
    }

    if (!InstallRequiredBatchLocked(reqs, labels)) {
        ShutdownLocked();
        return false;
    }

    // Optional CinemachineBrain PushStateToUnityCamera hook (no unsafe hardcoded fallback offsets)
    g_hasCinemachineOffsets = false;
    if (void* brainClass = FindClassOpt("Cinemachine", "Cinemachine", "CinemachineBrain")) {
        void* pushPtr = ResolveIl2cppMethod(brainClass, "PushStateToUnityCamera", 1);
        g_getOutputCamera = reinterpret_cast<GetOutputCameraFn>(ResolveIl2cppMethod(brainClass, "get_OutputCamera", 0));
        void* stateClass = FindClassOpt("Cinemachine", "Cinemachine", "CameraState");
        void* lensClass = FindClassOpt("Cinemachine", "Cinemachine", "LensSettings");
        if (stateClass && lensClass && findField && fieldOffset) {
            int offLens = UnboxedOffset(fieldOffset, findField(stateClass, "<Lens>k__BackingField"));
            int offLensFov = UnboxedOffset(fieldOffset, findField(lensClass, "FieldOfView"));
            int offRawPos = UnboxedOffset(fieldOffset, findField(stateClass, "<RawPosition>k__BackingField"));
            int offRawRot = UnboxedOffset(fieldOffset, findField(stateClass, "<RawOrientation>k__BackingField"));
            int offDamp = UnboxedOffset(fieldOffset, findField(stateClass, "<PositionDampingBypass>k__BackingField"));
            int offPosCorr = UnboxedOffset(fieldOffset, findField(stateClass, "<PositionCorrection>k__BackingField"));
            int offRotCorr = UnboxedOffset(fieldOffset, findField(stateClass, "<OrientationCorrection>k__BackingField"));
            if (offLens >= 0 && offLensFov >= 0 && offRawPos >= 0 && offRawRot >= 0 &&
                offDamp >= 0 && offPosCorr >= 0 && offRotCorr >= 0) {
                g_offLensFov = offLens + offLensFov;
                g_offRawPos = offRawPos;
                g_offRawRot = offRawRot;
                g_offDamping = offDamp;
                g_offPosCorr = offPosCorr;
                g_offRotCorr = offRotCorr;
                g_hasCinemachineOffsets = true;
            } else {
                LogWarn("[CameraCoordinator] Cinemachine reflection offsets unavailable; PushStateToUnityCamera hook skipped");
            }
        }
        if (pushPtr && g_hasCinemachineOffsets) {
            InstallCoordinatorHook("CinemachineBrain::PushStateToUnityCamera", pushPtr,
                reinterpret_cast<void*>(&Detour_PushStateToUnityCamera), reinterpret_cast<void**>(&g_origPushState));
        }
    }

    // Optional clip plane hooks for strict near/far enforcement when HAS_CLIP is submitted
    if (void* tSetNearClip = resolveCall(
            "UnityEngine.Camera::set_nearClipPlane(System.Single)",
            "UnityEngine.Camera::set_nearClipPlane_Injected(System.IntPtr,System.Single)")) {
        InstallCoordinatorHook("Camera::set_nearClipPlane", tSetNearClip,
            reinterpret_cast<void*>(&Detour_SetNearClip), reinterpret_cast<void**>(&g_origSetNearClip));
    }
    if (void* tSetFarClip = resolveCall(
            "UnityEngine.Camera::set_farClipPlane(System.Single)",
            "UnityEngine.Camera::set_farClipPlane_Injected(System.IntPtr,System.Single)")) {
        InstallCoordinatorHook("Camera::set_farClipPlane", tSetFarClip,
            reinterpret_cast<void*>(&Detour_SetFarClip), reinterpret_cast<void**>(&g_origSetFarClip));
    }

    // Optional EndCameraRendering hooks for shared RenderCoordination multicast
    if (void* endPtr = pipelineClass ? ResolveIl2cppMethod(pipelineClass, "EndCameraRendering", 2) : nullptr) {
        InstallCoordinatorHook("RenderPipeline::EndCameraRendering", endPtr,
            reinterpret_cast<void*>(&Detour_EndCameraRendering), reinterpret_cast<void**>(&g_origEndRender));
    }
    if (void* managerEndPtr = managerClass ? ResolveIl2cppMethod(managerClass, "EndCameraRendering", 2) : nullptr) {
        if (!pipelineClass || managerEndPtr != ResolveIl2cppMethod(pipelineClass, "EndCameraRendering", 2)) {
            InstallCoordinatorHook("RenderPipelineManager::EndCameraRendering", managerEndPtr,
                reinterpret_cast<void*>(&Detour_ManagerEndCameraRendering), reinterpret_cast<void**>(&g_origManagerEndRender));
        }
    }

    // Optional VLDOF.IsActive hook
    if (void* vldofClass = FindClassOpt("Unity.RenderPipelines.Universal.Runtime", "VL.Rendering", "VLDOF")) {
        if (void* isActivePtr = ResolveIl2cppMethod(vldofClass, "IsActive", 0)) {
            InstallCoordinatorHook("VLDOF::IsActive", isActivePtr,
                reinterpret_cast<void*>(&Detour_VldofIsActive), reinterpret_cast<void**>(&g_origVldofIsActive));
        }
    }

    CameraCoord::RuntimeOps ops{};
    ops.isReady = []() -> bool { return g_ready.load(std::memory_order_acquire); };
    ops.onMainThread = []() -> bool { return IsOnMainThread(); };
    ops.getMainCamera = []() -> void* { return g_getMain ? g_getMain(nullptr) : nullptr; };
    ops.isAlive = [](void* obj) -> bool { return IsObjectAlive(obj); };
    ops.getTransform = [](void* comp) -> void* { return (g_getTransform && IsObjectAlive(comp)) ? g_getTransform(comp, nullptr) : nullptr; };
    ops.selfPtr = SelfPtr;
    ops.getGameObject = [](void* comp) -> void* { return (g_getGameObject && IsObjectAlive(comp)) ? g_getGameObject(comp, nullptr) : nullptr; };
    ops.readState = [](void* cam, GakuCameraStateV1& out) -> bool { return ReadCameraStateImpl(cam, out); };
    ops.writeState = [](void* cam, const GakuCameraStateV1& st, uint32_t mask) -> bool { return WriteCameraStateImpl(cam, st, mask); };
    ops.capabilityMask = []() -> uint32_t {
        uint32_t caps = GAKU_CAMERA_CAP_AUTHORITY;
        if (g_ready.load(std::memory_order_acquire)) caps |= GAKU_CAMERA_CAP_HOOKS_INSTALLED;
        if (g_origVldofIsActive) caps |= GAKU_CAMERA_CAP_FOCUS_SUPPRESS;
        if (g_hasCinemachineOffsets) caps |= GAKU_CAMERA_CAP_CINEMACHINE;
        return caps;
    };
    ops.renderCoordCapabilityMask = []() -> uint32_t {
        uint32_t caps = GAKU_RENDER_COORD_CAP_CAMERA_ROLES;
        if ((g_origBeginRender || g_origManagerBeginRender) && (g_origEndRender || g_origManagerEndRender)) {
            caps |= GAKU_RENDER_COORD_CAP_CAMERA_EVENTS;
        }
        if (g_origPushState && g_hasCinemachineOffsets) {
            caps |= GAKU_RENDER_COORD_CAP_PUSH_STATE;
        }
        if (g_ready.load(std::memory_order_acquire)) {
            caps |= GAKU_RENDER_COORD_CAP_EFFECTIVE_BASE_VIEW;
        }
        return caps;
    };
    CameraCoord::BindRuntimeOps(ops);

    g_ready.store(true, std::memory_order_release);
    LogInfo("[CameraCoordinator] unified camera gateway installed (nativeSelf=%d hooks=%zu cinemachine=%d)",
        g_nativeSelf ? 1 : 0, g_installedTargets.size(), g_hasCinemachineOffsets ? 1 : 0);
    return true;
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_installMutex);
    ShutdownLocked();
}

#if defined(GAKULOADER_TEST_SEAMS)
void SetHookBackendForTest(const TestHookBackend* backend) noexcept {
    std::lock_guard<std::mutex> lock(g_installMutex);
    if (backend) {
        g_testBackend = *backend;
        g_hasTestBackend = true;
    } else {
        g_testBackend = {};
        g_hasTestBackend = false;
    }
}

bool InstallRequiredHooksForTest(const GakuHookRequest* requests, uint32_t count) noexcept {
    std::lock_guard<std::mutex> lock(g_installMutex);
    if (!requests || !count) return false;
    std::vector<GakuHookRequest> reqs(requests, requests + count);
    std::vector<const char*> labels(count, "test.hook");
    if (!InstallRequiredBatchLocked(reqs, labels)) {
        ShutdownLocked(); // must never self-deadlock on g_installMutex
        return false;
    }
    g_ready.store(true, std::memory_order_release);
    return true;
}

static void (*g_testUserOrigBegin)(void*, void*, void*) = nullptr;
void NestedBeginWrapperForTest(void* ctx, void* cam, void* mtd) {
    if (g_testUserOrigBegin) g_testUserOrigBegin(ctx, cam, mtd);
    Detour_ManagerBeginCameraRendering(ctx, cam, mtd);
}

void InvokeBeginRenderPairForTest(void* camera, void (*origBegin)(void*, void*, void*),
    void (*origManager)(void*, void*, void*)) noexcept {
    g_testUserOrigBegin = origBegin;
    g_origBeginRender = &NestedBeginWrapperForTest;
    g_origManagerBeginRender = origManager;
    Detour_BeginCameraRendering(nullptr, camera, nullptr);
    g_testUserOrigBegin = nullptr;
    g_origBeginRender = nullptr;
    g_origManagerBeginRender = nullptr;
}

void ResetForTest() noexcept {
    std::lock_guard<std::mutex> lock(g_installMutex);
    ShutdownLocked();
    g_attempted = false;
    g_nativeSelf = false;
    g_testBackend = {};
    g_hasTestBackend = false;
}
#endif

} // namespace GakuLoader::CameraRuntime
