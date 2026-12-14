// SPDX-License-Identifier: MIT

#include "CameraCoordinator.hpp"
#include "Host.hpp"
#include "HostContracts.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace GakuLoader::CameraCoord {

namespace {

constexpr uint32_t kAllKnownResources =
    GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS | GAKU_CAMERA_RES_FOCUS | GAKU_CAMERA_RES_CINEMACHINE;

struct ProviderEntry {
    void* owner{nullptr};
    std::string ownerId;
    std::string providerId;
    GakuCameraProviderCallbacksV1 callbacks{};
};

struct LeaseRecord {
    uint64_t leaseId{0};
    void* owner{nullptr};
    std::string ownerId;
    void* camera{nullptr};
    uint32_t resourceMask{0};
    uint32_t state{GAKU_CAMERA_LEASE_NONE};
    GakuCameraDesiredStateV1 desired{};
    bool hasDesired{false};
};

std::mutex g_coordMutex;
std::condition_variable g_callbackCv;
std::atomic<bool> g_requested{false};
RuntimeOps g_ops{};
uint64_t g_epoch{1};
uint64_t g_nextLeaseId{1};
uint32_t g_externalConflictCount{0};
std::vector<ProviderEntry> g_providers;
std::vector<void*> g_retiredOwners;
std::vector<std::pair<void*, std::thread::id>> g_activeCallbacks;
LeaseRecord g_activeLease{};
LeaseRecord g_pendingLease{};
bool g_hasBaseline{false};
void* g_baselineCamera{nullptr};
GakuCameraStateV1 g_nativeBaseline{};
bool g_pendingMainRestore{false};
void* g_pendingRestoreCam{nullptr};
GakuCameraStateV1 g_pendingRestoreState{};
bool g_pendingMainNotify{false};
uint64_t g_pendingNotifyEpoch{0};
std::atomic<bool> g_fastActive{false};
std::atomic<void*> g_fastTargetTransformSelf{nullptr};
std::atomic<void*> g_fastTargetCameraSelf{nullptr};
std::atomic<uint32_t> g_fastActiveMask{0};
thread_local int t_coordinatorWritingDepth = 0;

void ClearFastTargetCache() noexcept {
    g_fastActive.store(false, std::memory_order_release);
    g_fastTargetTransformSelf.store(nullptr, std::memory_order_release);
    g_fastTargetCameraSelf.store(nullptr, std::memory_order_release);
    g_fastActiveMask.store(0u, std::memory_order_release);
}

void RefreshFastTargetCacheLocked() noexcept {
    if (g_activeLease.state != GAKU_CAMERA_LEASE_ACTIVE || !g_activeLease.hasDesired) {
        ClearFastTargetCache();
        return;
    }
    const uint32_t effectiveMask = g_activeLease.desired.resourceMask & g_activeLease.resourceMask;
    if (!effectiveMask || !g_ops.isReady || !g_ops.isReady() || !g_activeLease.camera) {
        ClearFastTargetCache();
        return;
    }
    if (g_ops.isAlive && !g_ops.isAlive(g_activeLease.camera)) {
        ClearFastTargetCache();
        return;
    }
    void* tr = g_ops.getTransform ? g_ops.getTransform(g_activeLease.camera) : nullptr;
    void* camSelf = g_ops.selfPtr ? g_ops.selfPtr(g_activeLease.camera) : nullptr;
    void* trSelf = (tr && g_ops.selfPtr) ? g_ops.selfPtr(tr) : nullptr;
    g_fastTargetCameraSelf.store(camSelf, std::memory_order_release);
    g_fastTargetTransformSelf.store(trSelf, std::memory_order_release);
    g_fastActiveMask.store(effectiveMask, std::memory_order_release);
    g_fastActive.store(true, std::memory_order_release);
}

struct CoordinatorWritingGuard {
    CoordinatorWritingGuard() noexcept { ++t_coordinatorWritingDepth; }
    ~CoordinatorWritingGuard() noexcept {
        if (t_coordinatorWritingDepth > 0) --t_coordinatorWritingDepth;
    }
    CoordinatorWritingGuard(const CoordinatorWritingGuard&) = delete;
    CoordinatorWritingGuard& operator=(const CoordinatorWritingGuard&) = delete;
};

bool OnMainThreadAllowed(const RuntimeOps& ops) noexcept {
    return !ops.onMainThread || ops.onMainThread();
}

void WaitForForeignCallbacksLocked(std::unique_lock<std::mutex>& lock, void* owner) {
    const auto tid = std::this_thread::get_id();
    g_callbackCv.wait(lock, [owner, tid] {
        for (const auto& entry : g_activeCallbacks) {
            if (entry.first == owner && entry.second != tid) return false;
        }
        return true;
    });
}

void PopActiveCallback(void* owner, std::thread::id tid) noexcept {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    for (auto it = g_activeCallbacks.begin(); it != g_activeCallbacks.end(); ++it) {
        if (it->first == owner && it->second == tid) {
            g_activeCallbacks.erase(it);
            break;
        }
    }
    g_callbackCv.notify_all();
}

bool IsOwnerRetiredLocked(void* owner) noexcept {
    return std::find(g_retiredOwners.begin(), g_retiredOwners.end(), owner) != g_retiredOwners.end();
}

bool CheckOwnerActivePreLock(void* owner) noexcept {
    return owner && IsOwnerAccepting(owner);
}

bool CheckOwnerActiveLocked(void* owner) noexcept {
    return owner && !IsShuttingDown() && !IsOwnerRetiredLocked(owner);
}

std::string SafeProviderLabel(void* owner, const char* requestedId) {
    if (requestedId && requestedId[0]) {
        size_t len = 0;
        while (len < 63 && requestedId[len]) ++len;
        return std::string(requestedId, len);
    }
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "owner:%p", owner);
    return std::string(buf);
}

void CopyLabel(char (&dst)[64], const std::string& src) noexcept {
    std::memset(dst, 0, sizeof(dst));
    if (src.empty()) return;
    const size_t n = (std::min)(src.size(), sizeof(dst) - 1);
    std::memcpy(dst, src.data(), n);
}

const ProviderEntry* FindProviderLocked(void* owner) {
    for (const auto& p : g_providers) {
        if (p.owner == owner) return &p;
    }
    return nullptr;
}

std::string OwnerDisplayIdLocked(void* owner) {
    if (const auto* p = FindProviderLocked(owner)) {
        if (!p->providerId.empty()) return p->providerId;
    }
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "owner:%p", owner);
    return std::string(buf);
}

void CaptureBaselineIfNeededLocked(void* camera, const RuntimeOps& ops) {
    if (g_hasBaseline || !camera || !ops.readState) return;
    if (!OnMainThreadAllowed(ops)) return;
    if (ops.isAlive && !ops.isAlive(camera)) return;
    GakuCameraStateV1 snap{};
    snap.abiVersion = GAKU_CAMERA_VERSION;
    snap.structSize = sizeof(snap);
    if (ops.readState(camera, snap)) {
        g_nativeBaseline = snap;
        g_baselineCamera = camera;
        g_hasBaseline = true;
    }
}

void RestoreBaselineIfPresent(bool hasBaseline, void* camera, const GakuCameraStateV1& baseline, const RuntimeOps& ops) {
    if (!hasBaseline || !camera || !ops.writeState) return;
    if (!OnMainThreadAllowed(ops)) return;
    if (ops.isAlive && !ops.isAlive(camera)) return;
    CoordinatorWritingGuard guard;
    ops.writeState(camera, baseline, GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS);
}

void NotifyAuthorityAvailable(uint64_t epoch) {
    std::vector<void*> candidateOwners;
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        candidateOwners.reserve(g_providers.size());
        for (const auto& p : g_providers) {
            if (p.callbacks.onAuthorityAvailable) candidateOwners.push_back(p.owner);
        }
    }
    const auto tid = std::this_thread::get_id();
    for (void* candidate : candidateOwners) {
        void (*cb)(void*, uint64_t){nullptr};
        void* userData{nullptr};
        std::string providerId;
        {
            std::lock_guard<std::mutex> lock(g_coordMutex);
            if (IsShuttingDown() || IsOwnerRetiredLocked(candidate)) continue;
            if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) break;
            const ProviderEntry* p = FindProviderLocked(candidate);
            if (!p || !p->callbacks.onAuthorityAvailable) continue;
            cb = p->callbacks.onAuthorityAvailable;
            userData = p->callbacks.userData;
            providerId = p->providerId;
            g_activeCallbacks.emplace_back(candidate, tid);
        }
        try {
            cb(userData, epoch);
        } catch (...) {
            LogError("[CameraCoordinator] provider '%s' threw in onAuthorityAvailable", providerId.c_str());
        }
        PopActiveCallback(candidate, tid);
    }
}

void FlushDeferredMainWorkImpl() noexcept {
    RuntimeOps ops;
    bool restore{false};
    void* cam{nullptr};
    GakuCameraStateV1 baseline{};
    bool notify{false};
    uint64_t notifyEpoch{0};
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        ops = g_ops;
        if (!OnMainThreadAllowed(ops)) return;
        if (g_pendingMainRestore) {
            restore = true;
            cam = g_pendingRestoreCam;
            baseline = g_pendingRestoreState;
            g_pendingMainRestore = false;
            g_pendingRestoreCam = nullptr;
            g_pendingRestoreState = {};
        }
        if (g_pendingMainNotify) {
            if (g_activeLease.state == GAKU_CAMERA_LEASE_NONE ||
                g_activeLease.state == GAKU_CAMERA_LEASE_REVOKED) {
                notify = true;
                notifyEpoch = g_pendingNotifyEpoch;
            }
            g_pendingMainNotify = false;
            g_pendingNotifyEpoch = 0;
        }
    }
    if (restore) RestoreBaselineIfPresent(true, cam, baseline, ops);
    if (notify) NotifyAuthorityAvailable(notifyEpoch);
}

void FlushDeferredMainTask(void*) noexcept {
    FlushDeferredMainWorkImpl();
}

// ---- Low-level gakuloader.camera implementation ----

uint32_t CamIsReady(void* owner) {
    if (!CheckOwnerActivePreLock(owner)) return 0u;
    std::lock_guard<std::mutex> lock(g_coordMutex);
    if (!CheckOwnerActiveLocked(owner)) return 0u;
    return (g_ops.isReady && g_ops.isReady()) ? 1u : 0u;
}

GakuStatus CamGetMainCamera(void* owner, void** outCamera) {
    if (!owner || !outCamera) return GAKU_E_INVALID_ARGUMENT;
    *outCamera = nullptr;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    RuntimeOps ops;
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
    }
    if (!ops.isReady || !ops.isReady() || !ops.getMainCamera) return GAKU_E_UNAVAILABLE;
    if (ops.onMainThread && !ops.onMainThread()) return GAKU_E_CAMERA_WRONG_THREAD;
    void* cam = ops.getMainCamera();
    if (!cam) return GAKU_E_UNAVAILABLE;
    *outCamera = cam;
    return GAKU_OK;
}

uint32_t CamIsAlive(void* owner, void* camera) {
    if (!camera || !CheckOwnerActivePreLock(owner)) return 0u;
    RuntimeOps ops;
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return 0u;
        ops = g_ops;
    }
    if (!ops.isAlive) return 0u;
    if (ops.onMainThread && !ops.onMainThread()) return 0u;
    return ops.isAlive(camera) ? 1u : 0u;
}

GakuStatus CamGetTransform(void* owner, void* camera, void** outTransform) {
    if (!owner || !camera || !outTransform) return GAKU_E_INVALID_ARGUMENT;
    *outTransform = nullptr;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    RuntimeOps ops;
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
    }
    if (!ops.isReady || !ops.isReady() || !ops.getTransform) return GAKU_E_UNAVAILABLE;
    if (ops.onMainThread && !ops.onMainThread()) return GAKU_E_CAMERA_WRONG_THREAD;
    void* tr = ops.getTransform(camera);
    if (!tr) return GAKU_E_UNAVAILABLE;
    *outTransform = tr;
    return GAKU_OK;
}

GakuStatus CamReadState(void* owner, void* camera, uint32_t outputSize, GakuCameraStateV1* outState) {
    if (!owner || !camera || !outState) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuCameraStateV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    RuntimeOps ops;
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
    }
    if (!ops.isReady || !ops.isReady() || !ops.readState) return GAKU_E_UNAVAILABLE;
    if (ops.onMainThread && !ops.onMainThread()) return GAKU_E_CAMERA_WRONG_THREAD;
    GakuCameraStateV1 tmp{};
    tmp.abiVersion = GAKU_CAMERA_VERSION;
    tmp.structSize = sizeof(tmp);
    if (!ops.readState(camera, tmp)) return GAKU_E_UNAVAILABLE;
    *outState = tmp;
    return GAKU_OK;
}

GakuStatus CamWriteState(void* owner, void* camera, const GakuCameraStateV1* state,
                         uint32_t resourceMask, uint64_t leaseId) {
    if (!owner || !camera || !state) return GAKU_E_INVALID_ARGUMENT;
    if (state->abiVersion != GAKU_CAMERA_VERSION) return GAKU_E_VERSION;
    if (state->structSize < sizeof(GakuCameraStateV1)) return GAKU_E_SIZE;
    const uint32_t masked = resourceMask & (GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS);
    if (!masked) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    RuntimeOps ops;
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!ops.isReady || !ops.isReady() || !ops.writeState) return GAKU_E_UNAVAILABLE;
        if (ops.onMainThread && !ops.onMainThread()) return GAKU_E_CAMERA_WRONG_THREAD;
        if (leaseId != 0) {
            // Non-zero leaseId must match the live active lease for this owner, camera, and resource mask.
            const bool leaseValid = g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE &&
                g_activeLease.leaseId == leaseId &&
                g_activeLease.owner == owner &&
                (!g_activeLease.camera || g_activeLease.camera == camera);
            if (!leaseValid) {
                ++g_externalConflictCount;
                return GAKU_E_CAMERA_STALE_LEASE;
            }
            if ((g_activeLease.resourceMask & masked) != masked) {
                ++g_externalConflictCount;
                return GAKU_E_CONFLICT;
            }
        } else if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) {
            const bool sameCamera = !g_activeLease.camera || g_activeLease.camera == camera;
            const bool overlapping = (g_activeLease.resourceMask & masked) != 0;
            if (sameCamera && overlapping) {
                ++g_externalConflictCount;
                return GAKU_E_CONFLICT;
            }
        }
    }

    CoordinatorWritingGuard guard;
    return ops.writeState(camera, *state, masked) ? GAKU_OK : GAKU_E_UNAVAILABLE;
}

// ---- Authority gakuloader.camera-authority implementation ----

GakuStatus AuthRegisterProvider(void* owner, const GakuCameraProviderCallbacksV1* callbacks) {
    if (!owner || !callbacks) return GAKU_E_INVALID_ARGUMENT;
    if (callbacks->abiVersion != GAKU_CAMERA_AUTHORITY_VERSION) return GAKU_E_VERSION;
    if (callbacks->structSize != sizeof(GakuCameraProviderCallbacksV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_coordMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    const std::string label = SafeProviderLabel(owner, callbacks->providerId);
    for (auto& p : g_providers) {
        if (p.owner == owner) {
            p.providerId = label;
            p.callbacks = *callbacks;
            p.callbacks.providerId = p.providerId.c_str();
            return GAKU_OK;
        }
    }
    ProviderEntry entry{};
    entry.owner = owner;
    entry.ownerId = label;
    entry.providerId = label;
    entry.callbacks = *callbacks;
    entry.callbacks.providerId = entry.providerId.c_str();
    g_providers.push_back(std::move(entry));
    LogInfo("[CameraCoordinator] registered provider '%s'", label.c_str());
    return GAKU_OK;
}

GakuStatus AuthUnregisterProvider(void* owner) {
    if (!owner) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    RuntimeOps ops{};
    bool restoreBaseline{false};
    void* baselineCam{nullptr};
    GakuCameraStateV1 baselineState{};
    bool shouldNotifyAvailable{false};
    uint64_t newEpoch{0};
    bool deferredOffThread{false};

    {
        std::unique_lock<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;

        bool erased = false;
        for (auto it = g_providers.begin(); it != g_providers.end(); ++it) {
            if (it->owner == owner) {
                LogInfo("[CameraCoordinator] unregistered provider '%s'", it->providerId.c_str());
                g_providers.erase(it);
                erased = true;
                break;
            }
        }
        if (!erased) return GAKU_E_CAMERA_NO_PROVIDER;

        WaitForForeignCallbacksLocked(lock, owner);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;

        if (g_pendingLease.owner == owner) {
            g_pendingLease = {};
            ++g_epoch;
        }
        if (g_activeLease.owner == owner) {
            ++g_epoch;
            newEpoch = g_epoch;
            if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING) {
                ClearFastTargetCache();
                if (OnMainThreadAllowed(ops) && g_hasBaseline && g_baselineCamera &&
                    g_pendingLease.camera && g_baselineCamera != g_pendingLease.camera) {
                    restoreBaseline = true;
                    baselineCam = g_baselineCamera;
                    baselineState = g_nativeBaseline;
                    g_hasBaseline = false;
                    g_baselineCamera = nullptr;
                    g_nativeBaseline = {};
                }
                g_activeLease = g_pendingLease;
                g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
                g_pendingLease = {};
            } else {
                if (g_hasBaseline) {
                    if (OnMainThreadAllowed(ops)) {
                        restoreBaseline = true;
                        baselineCam = g_baselineCamera;
                        baselineState = g_nativeBaseline;
                    } else {
                        g_pendingMainRestore = true;
                        g_pendingRestoreCam = g_baselineCamera;
                        g_pendingRestoreState = g_nativeBaseline;
                        deferredOffThread = true;
                    }
                    g_hasBaseline = false;
                    g_baselineCamera = nullptr;
                    g_nativeBaseline = {};
                }
                g_activeLease = {};
                ClearFastTargetCache();
                if (OnMainThreadAllowed(ops)) {
                    shouldNotifyAvailable = true;
                } else {
                    g_pendingMainNotify = true;
                    g_pendingNotifyEpoch = newEpoch;
                    deferredOffThread = true;
                }
            }
        }
    }

    if (restoreBaseline) {
        RestoreBaselineIfPresent(true, baselineCam, baselineState, ops);
        if (OnMainThreadAllowed(ops)) {
            std::lock_guard<std::mutex> lock(g_coordMutex);
            if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) {
                CaptureBaselineIfNeededLocked(g_activeLease.camera, g_ops);
            }
        }
    }
    if (deferredOffThread) {
        EnqueueHostMainTask(&FlushDeferredMainTask, nullptr);
    }
    if (shouldNotifyAvailable) {
        NotifyAuthorityAvailable(newEpoch);
    }
    return GAKU_OK;
}

GakuStatus AuthAcquireLease(void* owner, void* camera, uint32_t resourceMask,
                            uint32_t acquireFlags,
                            uint64_t* outLeaseId, uint32_t* outLeaseState, uint64_t* outEpoch) {
    if (!owner || !outLeaseId || !outLeaseState) return GAKU_E_INVALID_ARGUMENT;
    *outLeaseId = 0;
    *outLeaseState = GAKU_CAMERA_LEASE_NONE;
    if (outEpoch) *outEpoch = 0;

    const uint32_t masked = resourceMask & kAllKnownResources;
    if (!masked) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    // Flush any deferred baseline restore from an off-thread retirement before reading baseline.
    FlushDeferredMainWorkImpl();

    RuntimeOps ops;
    void* targetCamera = camera;
    void (*releaseCb)(void*, uint64_t, uint32_t){nullptr};
    void* releaseUserData{nullptr};
    void* incumbentOwner{nullptr};
    std::string incumbentLabel;
    uint64_t incumbentLeaseId{0};
    uint64_t createdLeaseId{0};
    bool needNotifyIncumbent{false};
    bool needFlushBaselineSwitch{false};
    void* oldCam{nullptr};
    GakuCameraStateV1 oldBaseline{};

    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!OnMainThreadAllowed(ops)) return GAKU_E_CAMERA_WRONG_THREAD;
        if (!targetCamera && ops.isReady && ops.isReady() && ops.getMainCamera) {
            targetCamera = ops.getMainCamera();
        }
        const std::string requesterId = OwnerDisplayIdLocked(owner);

        // Same owner refreshing its own active lease updates mask/camera in place.
        if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE && g_activeLease.owner == owner) {
            if (targetCamera && g_activeLease.camera && targetCamera != g_activeLease.camera) {
                if (g_hasBaseline && g_baselineCamera == g_activeLease.camera) {
                    needFlushBaselineSwitch = true;
                    oldCam = g_baselineCamera;
                    oldBaseline = g_nativeBaseline;
                }
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
                g_nativeBaseline = {};
                g_activeLease.camera = targetCamera;
                g_activeLease.hasDesired = false;
                g_activeLease.desired = {};
                ClearFastTargetCache();
            } else if (!g_activeLease.camera && targetCamera) {
                g_activeLease.camera = targetCamera;
                CaptureBaselineIfNeededLocked(targetCamera, ops);
            }
            g_activeLease.resourceMask = masked;
            if (g_activeLease.hasDesired) {
                g_activeLease.desired.resourceMask &= masked;
                g_activeLease.desired.suppressMask &= masked;
            }
            RefreshFastTargetCacheLocked();
            *outLeaseId = g_activeLease.leaseId;
            *outLeaseState = GAKU_CAMERA_LEASE_ACTIVE;
            if (outEpoch) *outEpoch = g_epoch;
            if (!needFlushBaselineSwitch) return GAKU_OK;
        }
    }

    if (needFlushBaselineSwitch) {
        RestoreBaselineIfPresent(true, oldCam, oldBaseline, ops);
        std::lock_guard<std::mutex> lock(g_coordMutex);
        CaptureBaselineIfNeededLocked(targetCamera, ops);
        return GAKU_OK;
    }

    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!OnMainThreadAllowed(ops)) return GAKU_E_CAMERA_WRONG_THREAD;
        if (!targetCamera && ops.isReady && ops.isReady() && ops.getMainCamera) {
            targetCamera = ops.getMainCamera();
        }
        const std::string requesterId = OwnerDisplayIdLocked(owner);

        // Reject if another handoff is already pending with a different requester.
        if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING && g_pendingLease.owner != owner) {
            return GAKU_E_CAMERA_PENDING_BUSY;
        }

        // Idempotent retry by the same pending requester: return existing pending lease without re-firing release callback.
        if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING && g_pendingLease.owner == owner &&
            (acquireFlags & GAKU_CAMERA_ACQUIRE_FORCE_PREEMPT) == 0) {
            if (targetCamera) g_pendingLease.camera = targetCamera;
            g_pendingLease.resourceMask = masked;
            *outLeaseId = g_pendingLease.leaseId;
            *outLeaseState = GAKU_CAMERA_LEASE_PENDING;
            if (outEpoch) *outEpoch = g_epoch;
            return GAKU_OK;
        }

        if (g_activeLease.state == GAKU_CAMERA_LEASE_NONE || g_activeLease.state == GAKU_CAMERA_LEASE_REVOKED) {
            CaptureBaselineIfNeededLocked(targetCamera, ops);
            createdLeaseId = g_nextLeaseId++;
            ++g_epoch;
            g_activeLease = {};
            g_activeLease.leaseId = createdLeaseId;
            g_activeLease.owner = owner;
            g_activeLease.ownerId = requesterId;
            g_activeLease.camera = targetCamera;
            g_activeLease.resourceMask = masked;
            g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
            ClearFastTargetCache();
            *outLeaseId = createdLeaseId;
            *outLeaseState = GAKU_CAMERA_LEASE_ACTIVE;
            if (outEpoch) *outEpoch = g_epoch;
            LogInfo("[CameraCoordinator] lease granted id=%llu owner=%s mask=0x%x epoch=%llu",
                static_cast<unsigned long long>(createdLeaseId), requesterId.c_str(),
                masked, static_cast<unsigned long long>(g_epoch));
            return GAKU_OK;
        }

        // Another owner currently holds g_activeLease.
        if ((acquireFlags & (GAKU_CAMERA_ACQUIRE_REQUEST_HANDOFF | GAKU_CAMERA_ACQUIRE_FORCE_PREEMPT)) == 0) {
            return GAKU_E_CONFLICT;
        }

        const ProviderEntry* incumbent = FindProviderLocked(g_activeLease.owner);
        if (!incumbent || !incumbent->callbacks.onReleaseRequested) {
            if ((acquireFlags & GAKU_CAMERA_ACQUIRE_FORCE_PREEMPT) == 0) {
                return GAKU_E_CAMERA_NO_PROVIDER;
            }
            const std::string prevOwner = g_activeLease.ownerId;
            void* effectiveCam = targetCamera ? targetCamera : g_activeLease.camera;
            if (g_hasBaseline && g_baselineCamera && effectiveCam && g_baselineCamera != effectiveCam) {
                needFlushBaselineSwitch = true;
                oldCam = g_baselineCamera;
                oldBaseline = g_nativeBaseline;
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
                g_nativeBaseline = {};
            }
            createdLeaseId = g_nextLeaseId++;
            ++g_epoch;
            g_pendingLease = {};
            g_activeLease = {};
            g_activeLease.leaseId = createdLeaseId;
            g_activeLease.owner = owner;
            g_activeLease.ownerId = requesterId;
            g_activeLease.camera = effectiveCam;
            g_activeLease.resourceMask = masked;
            g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
            ClearFastTargetCache();
            *outLeaseId = createdLeaseId;
            *outLeaseState = GAKU_CAMERA_LEASE_ACTIVE;
            if (outEpoch) *outEpoch = g_epoch;
            LogWarn("[CameraCoordinator] force-preempted '%s' -> '%s' id=%llu epoch=%llu",
                prevOwner.c_str(), requesterId.c_str(),
                static_cast<unsigned long long>(createdLeaseId), static_cast<unsigned long long>(g_epoch));
        } else {
            if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING && g_pendingLease.owner == owner) {
                createdLeaseId = g_pendingLease.leaseId;
            } else {
                createdLeaseId = g_nextLeaseId++;
            }
            g_pendingLease = {};
            g_pendingLease.leaseId = createdLeaseId;
            g_pendingLease.owner = owner;
            g_pendingLease.ownerId = requesterId;
            g_pendingLease.camera = targetCamera ? targetCamera : g_activeLease.camera;
            g_pendingLease.resourceMask = masked;
            g_pendingLease.state = GAKU_CAMERA_LEASE_PENDING;

            incumbentOwner = g_activeLease.owner;
            incumbentLabel = g_activeLease.ownerId;
            incumbentLeaseId = g_activeLease.leaseId;
            releaseCb = incumbent->callbacks.onReleaseRequested;
            releaseUserData = incumbent->callbacks.userData;
            g_activeCallbacks.emplace_back(incumbentOwner, std::this_thread::get_id());
            needNotifyIncumbent = true;
            LogInfo("[CameraCoordinator] handoff requested by '%s' (pending id=%llu) from '%s' (id=%llu)",
                requesterId.c_str(), static_cast<unsigned long long>(createdLeaseId),
                incumbentLabel.c_str(), static_cast<unsigned long long>(incumbentLeaseId));
        }
    }

    if (!needNotifyIncumbent) {
        if (needFlushBaselineSwitch) {
            RestoreBaselineIfPresent(true, oldCam, oldBaseline, ops);
            std::lock_guard<std::mutex> lock(g_coordMutex);
            CaptureBaselineIfNeededLocked(targetCamera, g_ops);
        }
        return GAKU_OK;
    }

    try {
        releaseCb(releaseUserData, incumbentLeaseId, GAKU_CAMERA_RELEASE_HANDOFF);
    } catch (...) {
        LogError("[CameraCoordinator] incumbent '%s' onReleaseRequested threw during handoff", incumbentLabel.c_str());
    }
    PopActiveCallback(incumbentOwner, std::this_thread::get_id());

    std::lock_guard<std::mutex> lock(g_coordMutex);
    // If incumbent called confirmRelease synchronously inside onReleaseRequested,
    // g_pendingLease has already been promoted to g_activeLease!
    if (g_activeLease.leaseId == createdLeaseId && g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) {
        *outLeaseId = createdLeaseId;
        *outLeaseState = GAKU_CAMERA_LEASE_ACTIVE;
        if (outEpoch) *outEpoch = g_epoch;
        return GAKU_OK;
    }
    if ((acquireFlags & GAKU_CAMERA_ACQUIRE_FORCE_PREEMPT) != 0 &&
        g_pendingLease.leaseId == createdLeaseId) {
        const std::string prevOwner = g_activeLease.ownerId;
        ++g_epoch;
        g_activeLease = g_pendingLease;
        g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
        g_pendingLease = {};
        ClearFastTargetCache();
        *outLeaseId = createdLeaseId;
        *outLeaseState = GAKU_CAMERA_LEASE_ACTIVE;
        if (outEpoch) *outEpoch = g_epoch;
        LogWarn("[CameraCoordinator] incumbent '%s' did not sync-confirm; preempted to '%s' id=%llu epoch=%llu",
            prevOwner.c_str(), g_activeLease.ownerId.c_str(),
            static_cast<unsigned long long>(createdLeaseId), static_cast<unsigned long long>(g_epoch));
        return GAKU_OK;
    }
    if (g_pendingLease.leaseId == createdLeaseId) {
        *outLeaseId = createdLeaseId;
        *outLeaseState = GAKU_CAMERA_LEASE_PENDING;
        if (outEpoch) *outEpoch = g_epoch;
        return GAKU_OK;
    }
    return GAKU_E_CONFLICT;
}

GakuStatus AuthGetLeaseState(void* owner, uint64_t leaseId, uint32_t* outLeaseState, uint64_t* outEpoch) {
    if (!owner || !leaseId || !outLeaseState) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::lock_guard<std::mutex> lock(g_coordMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    if (outEpoch) *outEpoch = g_epoch;
    if (g_activeLease.leaseId == leaseId && g_activeLease.owner == owner) {
        *outLeaseState = g_activeLease.state;
        return GAKU_OK;
    }
    if (g_pendingLease.leaseId == leaseId && g_pendingLease.owner == owner) {
        *outLeaseState = g_pendingLease.state;
        return GAKU_OK;
    }
    *outLeaseState = GAKU_CAMERA_LEASE_REVOKED;
    return GAKU_OK;
}

GakuStatus AuthConfirmRelease(void* owner, uint64_t leaseId, GakuStatus restoreStatus) {
    if (!owner || !leaseId) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    RuntimeOps ops;
    bool restoreBaseline{false};
    void* baselineCam{nullptr};
    GakuCameraStateV1 baselineState{};
    uint64_t newEpoch{0};
    bool shouldNotifyAvailable{false};

    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!OnMainThreadAllowed(ops)) return GAKU_E_CAMERA_WRONG_THREAD;
        if (g_activeLease.leaseId != leaseId || g_activeLease.owner != owner) {
            return GAKU_E_CAMERA_STALE_LEASE;
        }
        if (restoreStatus != GAKU_OK) {
            LogWarn("[CameraCoordinator] confirmRelease refused for id=%llu owner=%s status=%d",
                static_cast<unsigned long long>(leaseId), g_activeLease.ownerId.c_str(),
                static_cast<int>(restoreStatus));
            if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING) {
                g_pendingLease = {};
                ++g_epoch;
            }
            return restoreStatus;
        }
        const std::string prevOwner = g_activeLease.ownerId;
        ++g_epoch;
        newEpoch = g_epoch;
        if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING) {
            if (g_hasBaseline && g_baselineCamera && g_pendingLease.camera &&
                g_baselineCamera != g_pendingLease.camera) {
                restoreBaseline = true;
                baselineCam = g_baselineCamera;
                baselineState = g_nativeBaseline;
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
                g_nativeBaseline = {};
            }
            g_activeLease = g_pendingLease;
            g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
            g_pendingLease = {};
            ClearFastTargetCache();
            LogInfo("[CameraCoordinator] handoff confirmed '%s' -> '%s' id=%llu epoch=%llu",
                prevOwner.c_str(), g_activeLease.ownerId.c_str(),
                static_cast<unsigned long long>(g_activeLease.leaseId),
                static_cast<unsigned long long>(newEpoch));
        } else {
            // Pending handoff was cancelled before incumbent confirmed; restore native baseline so camera does not stay stranded.
            if (g_hasBaseline) {
                restoreBaseline = true;
                baselineCam = g_baselineCamera;
                baselineState = g_nativeBaseline;
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
                g_nativeBaseline = {};
            }
            g_activeLease = {};
            ClearFastTargetCache();
            shouldNotifyAvailable = true;
            LogInfo("[CameraCoordinator] lease confirmed released '%s' id=%llu epoch=%llu restore_baseline=%d",
                prevOwner.c_str(), static_cast<unsigned long long>(leaseId),
                static_cast<unsigned long long>(newEpoch), restoreBaseline ? 1 : 0);
        }
    }

    if (restoreBaseline) {
        RestoreBaselineIfPresent(true, baselineCam, baselineState, ops);
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) {
            CaptureBaselineIfNeededLocked(g_activeLease.camera, g_ops);
        }
    }
    if (shouldNotifyAvailable) {
        NotifyAuthorityAvailable(newEpoch);
    }
    return GAKU_OK;
}

GakuStatus AuthReleaseLease(void* owner, uint64_t leaseId, uint32_t releaseMode) {
    if (!owner || !leaseId) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    RuntimeOps ops;
    bool restoreBaseline{false};
    void* baselineCam{nullptr};
    GakuCameraStateV1 baselineState{};
    uint64_t newEpoch{0};
    bool shouldNotifyAvailable{false};

    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!OnMainThreadAllowed(ops)) return GAKU_E_CAMERA_WRONG_THREAD;
        // Canceling a still-pending lease request cleanly tears down only pending state.
        if (g_pendingLease.leaseId == leaseId && g_pendingLease.owner == owner) {
            LogInfo("[CameraCoordinator] cancelled pending lease id=%llu owner=%s",
                static_cast<unsigned long long>(leaseId), g_pendingLease.ownerId.c_str());
            g_pendingLease = {};
            ++g_epoch;
            return GAKU_OK;
        }
        if (g_activeLease.leaseId != leaseId || g_activeLease.owner != owner) {
            return GAKU_E_CAMERA_STALE_LEASE;
        }
        const std::string prevOwner = g_activeLease.ownerId;
        ++g_epoch;
        newEpoch = g_epoch;
        if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING) {
            if (g_hasBaseline && g_baselineCamera && g_pendingLease.camera &&
                g_baselineCamera != g_pendingLease.camera) {
                restoreBaseline = true;
                baselineCam = g_baselineCamera;
                baselineState = g_nativeBaseline;
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
                g_nativeBaseline = {};
            }
            g_activeLease = g_pendingLease;
            g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
            g_pendingLease = {};
            ClearFastTargetCache();
            LogInfo("[CameraCoordinator] lease released '%s' -> promoted '%s' id=%llu epoch=%llu",
                prevOwner.c_str(), g_activeLease.ownerId.c_str(),
                static_cast<unsigned long long>(g_activeLease.leaseId),
                static_cast<unsigned long long>(newEpoch));
        } else {
            if (releaseMode == GAKU_CAMERA_RELEASE_RESTORE_NATIVE && g_hasBaseline) {
                restoreBaseline = true;
                baselineCam = g_baselineCamera;
                baselineState = g_nativeBaseline;
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
                g_nativeBaseline = {};
            } else if (releaseMode == GAKU_CAMERA_RELEASE_RESTORE_NATIVE) {
                g_hasBaseline = false;
                g_baselineCamera = nullptr;
            }
            g_activeLease = {};
            ClearFastTargetCache();
            shouldNotifyAvailable = true;
            LogInfo("[CameraCoordinator] lease released '%s' id=%llu mode=%u epoch=%llu restore_baseline=%d",
                prevOwner.c_str(), static_cast<unsigned long long>(leaseId),
                releaseMode, static_cast<unsigned long long>(newEpoch), restoreBaseline ? 1 : 0);
        }
    }

    if (restoreBaseline) {
        RestoreBaselineIfPresent(true, baselineCam, baselineState, ops);
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) {
            CaptureBaselineIfNeededLocked(g_activeLease.camera, g_ops);
        }
    }
    if (shouldNotifyAvailable) {
        NotifyAuthorityAvailable(newEpoch);
    }
    return GAKU_OK;
}

GakuStatus AuthSubmitState(void* owner, uint64_t leaseId, const GakuCameraDesiredStateV1* desired) {
    if (!owner || !leaseId || !desired) return GAKU_E_INVALID_ARGUMENT;
    if (desired->abiVersion != GAKU_CAMERA_AUTHORITY_VERSION) return GAKU_E_VERSION;
    if (desired->structSize < sizeof(GakuCameraDesiredStateV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    RuntimeOps ops;
    void* cam{nullptr};
    GakuCameraStateV1 toWrite{};
    uint32_t writeMask{0};

    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!OnMainThreadAllowed(ops)) return GAKU_E_CAMERA_WRONG_THREAD;
        if (g_activeLease.state != GAKU_CAMERA_LEASE_ACTIVE ||
            g_activeLease.leaseId != leaseId ||
            g_activeLease.owner != owner) {
            return GAKU_E_CAMERA_STALE_LEASE;
        }
        if (!g_activeLease.camera && ops.isReady && ops.isReady() && ops.getMainCamera &&
            (!ops.onMainThread || ops.onMainThread())) {
            g_activeLease.camera = ops.getMainCamera();
            CaptureBaselineIfNeededLocked(g_activeLease.camera, ops);
        }
        GakuCameraDesiredStateV1 sanitized = *desired;
        sanitized.resourceMask &= g_activeLease.resourceMask;
        sanitized.suppressMask &= g_activeLease.resourceMask;
        g_activeLease.desired = sanitized;
        g_activeLease.hasDesired = true;
        RefreshFastTargetCacheLocked();
        cam = g_activeLease.camera;
        writeMask = sanitized.resourceMask & (GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS);
        if (cam && writeMask && ops.isReady && ops.isReady() && ops.writeState &&
            (!ops.onMainThread || ops.onMainThread())) {
            toWrite.abiVersion = GAKU_CAMERA_VERSION;
            toWrite.structSize = sizeof(toWrite);
            std::memcpy(toWrite.position, desired->position, sizeof(toWrite.position));
            std::memcpy(toWrite.rotation, desired->rotation, sizeof(toWrite.rotation));
            toWrite.fov = desired->fov;
            toWrite.orthographicSize = desired->orthographicSize;
            toWrite.nearClipPlane = desired->nearClipPlane;
            toWrite.farClipPlane = desired->farClipPlane;
            toWrite.stateFlags = desired->stateFlags;
        } else {
            cam = nullptr;
        }
    }

    if (cam && (!ops.isAlive || ops.isAlive(cam))) {
        CoordinatorWritingGuard guard;
        ops.writeState(cam, toWrite, writeMask);
    }
    return GAKU_OK;
}

GakuStatus AuthGetSnapshot(void* owner, uint32_t outputSize, GakuCameraAuthoritySnapshotV1* outSnapshot) {
    if (!owner || !outSnapshot) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuCameraAuthoritySnapshotV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    GakuCameraAuthoritySnapshotV1 tmp{};
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        tmp.abiVersion = GAKU_CAMERA_AUTHORITY_VERSION;
        tmp.structSize = sizeof(GakuCameraAuthoritySnapshotV1);
        tmp.epoch = g_epoch;
        tmp.activeLeaseId = g_activeLease.leaseId;
        tmp.pendingLeaseId = g_pendingLease.leaseId;
        tmp.activeResourceMask = g_activeLease.resourceMask;
        tmp.activeLeaseState = g_activeLease.state;
        tmp.externalConflictCount = g_externalConflictCount;
        tmp.hooksReady = (g_ops.isReady && g_ops.isReady()) ? 1u : 0u;
        tmp.capabilityMask = g_ops.capabilityMask ? g_ops.capabilityMask() : GAKU_CAMERA_CAP_AUTHORITY;
        CopyLabel(tmp.activeOwnerId, g_activeLease.ownerId);
        CopyLabel(tmp.pendingOwnerId, g_pendingLease.ownerId);
    }
    *outSnapshot = tmp;
    return GAKU_OK;
}

} // namespace

void MarkRequested() noexcept {
    g_requested.store(true, std::memory_order_release);
}

bool IsRequested() noexcept {
    return g_requested.load(std::memory_order_acquire);
}

void BindRuntimeOps(const RuntimeOps& ops) noexcept {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    g_ops = ops;
}

void ClearRuntimeOps() noexcept {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    g_ops = {};
    ClearFastTargetCache();
}

GakuStatus GetCameraService(void* owner, uint32_t version, uint32_t size, void* output) {
    const GakuCameraServiceV1 table{
        GAKU_CAMERA_VERSION,
        sizeof(GakuCameraServiceV1),
        owner,
        CamIsReady,
        CamGetMainCamera,
        CamIsAlive,
        CamGetTransform,
        CamReadState,
        CamWriteState,
    };
    const GakuStatus st = CopyServiceTable(&table, sizeof(table), version, size, output);
    if (st == GAKU_OK) MarkRequested();
    return st;
}

GakuStatus GetAuthorityService(void* owner, uint32_t version, uint32_t size, void* output) {
    const GakuCameraAuthorityServiceV1 table{
        GAKU_CAMERA_AUTHORITY_VERSION,
        sizeof(GakuCameraAuthorityServiceV1),
        owner,
        AuthRegisterProvider,
        AuthUnregisterProvider,
        AuthAcquireLease,
        AuthGetLeaseState,
        AuthConfirmRelease,
        AuthReleaseLease,
        AuthSubmitState,
        AuthGetSnapshot,
    };
    const GakuStatus st = CopyServiceTable(&table, sizeof(table), version, size, output);
    if (st == GAKU_OK) MarkRequested();
    return st;
}

void RetireOwner(void* owner, const char*) {
    if (!owner) return;
    RuntimeOps ops;
    bool restoreBaseline{false};
    void* baselineCam{nullptr};
    GakuCameraStateV1 baselineState{};
    uint64_t newEpoch{0};
    bool shouldNotifyAvailable{false};
    bool deferredOffThread{false};

    {
        std::unique_lock<std::mutex> lock(g_coordMutex);
        ops = g_ops;
        if (!IsOwnerRetiredLocked(owner)) {
            g_retiredOwners.push_back(owner);
        }
        std::erase_if(g_providers, [owner](const ProviderEntry& p) { return p.owner == owner; });
        WaitForForeignCallbacksLocked(lock, owner);
        ops = g_ops;

        if (g_pendingLease.owner == owner) {
            g_pendingLease = {};
            ++g_epoch;
        }
        if (g_activeLease.owner == owner) {
            ++g_epoch;
            newEpoch = g_epoch;
            if (g_pendingLease.state == GAKU_CAMERA_LEASE_PENDING) {
                if (g_hasBaseline && g_baselineCamera && g_pendingLease.camera &&
                    g_baselineCamera != g_pendingLease.camera) {
                    if (OnMainThreadAllowed(ops)) {
                        restoreBaseline = true;
                        baselineCam = g_baselineCamera;
                        baselineState = g_nativeBaseline;
                    } else {
                        g_pendingMainRestore = true;
                        g_pendingRestoreCam = g_baselineCamera;
                        g_pendingRestoreState = g_nativeBaseline;
                        deferredOffThread = true;
                    }
                    g_hasBaseline = false;
                    g_baselineCamera = nullptr;
                    g_nativeBaseline = {};
                }
                g_activeLease = g_pendingLease;
                g_activeLease.state = GAKU_CAMERA_LEASE_ACTIVE;
                g_pendingLease = {};
            } else {
                if (g_hasBaseline) {
                    if (OnMainThreadAllowed(ops)) {
                        restoreBaseline = true;
                        baselineCam = g_baselineCamera;
                        baselineState = g_nativeBaseline;
                    } else {
                        g_pendingMainRestore = true;
                        g_pendingRestoreCam = g_baselineCamera;
                        g_pendingRestoreState = g_nativeBaseline;
                        deferredOffThread = true;
                    }
                    g_hasBaseline = false;
                    g_baselineCamera = nullptr;
                    g_nativeBaseline = {};
                }
                g_activeLease = {};
                ClearFastTargetCache();
                if (OnMainThreadAllowed(ops)) {
                    shouldNotifyAvailable = true;
                } else {
                    g_pendingMainNotify = true;
                    g_pendingNotifyEpoch = newEpoch;
                    deferredOffThread = true;
                }
            }
        }
    }

    if (restoreBaseline) {
        RestoreBaselineIfPresent(true, baselineCam, baselineState, ops);
        if (OnMainThreadAllowed(ops)) {
            std::lock_guard<std::mutex> lock(g_coordMutex);
            if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE) {
                CaptureBaselineIfNeededLocked(g_activeLease.camera, g_ops);
            }
        }
    }
    if (deferredOffThread) {
        EnqueueHostMainTask(&FlushDeferredMainTask, nullptr);
    }
    if (shouldNotifyAvailable) {
        NotifyAuthorityAvailable(newEpoch);
    }
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    g_providers.clear();
    g_retiredOwners.clear();
    g_activeCallbacks.clear();
    g_activeLease = {};
    g_pendingLease = {};
    g_hasBaseline = false;
    g_baselineCamera = nullptr;
    g_nativeBaseline = {};
    g_pendingMainRestore = false;
    g_pendingRestoreCam = nullptr;
    g_pendingRestoreState = {};
    g_pendingMainNotify = false;
    g_pendingNotifyEpoch = 0;
    g_ops = {};
    ClearFastTargetCache();
    g_callbackCv.notify_all();
}

bool IsCoordinatorWriting() noexcept {
    return t_coordinatorWritingDepth > 0;
}

void SetCoordinatorWriting(bool writing) noexcept {
    if (writing) {
        ++t_coordinatorWritingDepth;
    } else if (t_coordinatorWritingDepth > 0) {
        --t_coordinatorWritingDepth;
    }
}

bool FastMatchesTransformSelf(void* trSelf) noexcept {
    return trSelf &&
        g_fastActive.load(std::memory_order_acquire) &&
        (g_fastActiveMask.load(std::memory_order_acquire) & GAKU_CAMERA_RES_POSE) != 0 &&
        g_fastTargetTransformSelf.load(std::memory_order_acquire) == trSelf;
}

bool FastMatchesCameraSelf(void* camSelf, uint32_t anyResourceMask) noexcept {
    return camSelf &&
        g_fastActive.load(std::memory_order_acquire) &&
        (g_fastActiveMask.load(std::memory_order_acquire) & anyResourceMask) != 0 &&
        g_fastTargetCameraSelf.load(std::memory_order_acquire) == camSelf;
}

EnforcementState SnapshotEnforcement() noexcept {
    EnforcementState st{};
    std::lock_guard<std::mutex> lock(g_coordMutex);
    if (g_activeLease.state != GAKU_CAMERA_LEASE_ACTIVE) return st;
    st.active = true;
    st.leaseId = g_activeLease.leaseId;
    st.desired = g_activeLease.desired;
    if (!g_activeLease.hasDesired) {
        st.desired.resourceMask = 0;
        st.desired.suppressMask = 0;
    } else {
        st.desired.resourceMask &= g_activeLease.resourceMask;
        st.desired.suppressMask &= g_activeLease.resourceMask;
    }
    void* cam = g_activeLease.camera;
    if (!cam && g_ops.getMainCamera && OnMainThreadAllowed(g_ops)) {
        cam = g_ops.getMainCamera();
    }
    st.targetCamera = cam;
    if (cam && g_ops.isAlive && g_ops.isAlive(cam)) {
        if (g_ops.getTransform) st.targetTransform = g_ops.getTransform(cam);
        if (g_ops.selfPtr) {
            st.targetCameraSelf = g_ops.selfPtr(cam);
            if (st.targetTransform) st.targetTransformSelf = g_ops.selfPtr(st.targetTransform);
        }
    }
    if (const auto* provider = FindProviderLocked(g_activeLease.owner)) {
        if (provider->callbacks.onBeforeCameraRender) {
            st.hasRenderCallback = true;
            st.onBeforeCameraRender = provider->callbacks.onBeforeCameraRender;
            st.renderUserData = provider->callbacks.userData;
        }
    }
    return st;
}

void RecordExternalIntercept() noexcept {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    ++g_externalConflictCount;
}

bool ShouldSuppressVldof() noexcept {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    return g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE &&
        g_activeLease.hasDesired &&
        (g_activeLease.resourceMask & GAKU_CAMERA_RES_FOCUS) != 0 &&
        (g_activeLease.desired.suppressMask & GAKU_CAMERA_RES_FOCUS) != 0;
}

void InvokeActiveBeforeRender(void* camera) noexcept {
    if (!camera) return;
    FlushDeferredMainWorkImpl();

    RuntimeOps ops;
    EnforcementState st{};
    void* callbackOwner{nullptr};
    void (*renderCb)(void*, uint64_t, void*){nullptr};
    void* renderUserData{nullptr};
    uint64_t leaseId{0};
    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (g_activeLease.state != GAKU_CAMERA_LEASE_ACTIVE) return;
        ops = g_ops;
        void* targetCam = g_activeLease.camera;
        if (!targetCam && ops.getMainCamera && OnMainThreadAllowed(ops)) {
            targetCam = ops.getMainCamera();
        }
        if (!targetCam || targetCam != camera) return;
        RefreshFastTargetCacheLocked();

        st.active = true;
        st.leaseId = g_activeLease.leaseId;
        st.targetCamera = targetCam;
        st.desired = g_activeLease.desired;
        if (!g_activeLease.hasDesired) {
            st.desired.resourceMask = 0;
            st.desired.suppressMask = 0;
        } else {
            st.desired.resourceMask &= g_activeLease.resourceMask;
            st.desired.suppressMask &= g_activeLease.resourceMask;
        }
        if (const auto* provider = FindProviderLocked(g_activeLease.owner)) {
            if (provider->callbacks.onBeforeCameraRender &&
                !IsShuttingDown() && !IsOwnerRetiredLocked(g_activeLease.owner)) {
                callbackOwner = g_activeLease.owner;
                renderCb = provider->callbacks.onBeforeCameraRender;
                renderUserData = provider->callbacks.userData;
                leaseId = g_activeLease.leaseId;
                g_activeCallbacks.emplace_back(callbackOwner, std::this_thread::get_id());
            }
        }
    }

    if (ops.isAlive && !ops.isAlive(camera)) {
        if (callbackOwner) PopActiveCallback(callbackOwner, std::this_thread::get_id());
        return;
    }

    const uint32_t writeMask = st.desired.resourceMask & (GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS);
    if (writeMask && ops.writeState) {
        GakuCameraStateV1 state{};
        state.abiVersion = GAKU_CAMERA_VERSION;
        state.structSize = sizeof(state);
        std::memcpy(state.position, st.desired.position, sizeof(state.position));
        std::memcpy(state.rotation, st.desired.rotation, sizeof(state.rotation));
        state.fov = st.desired.fov;
        state.orthographicSize = st.desired.orthographicSize;
        state.nearClipPlane = st.desired.nearClipPlane;
        state.farClipPlane = st.desired.farClipPlane;
        state.stateFlags = st.desired.stateFlags;
        CoordinatorWritingGuard guard;
        ops.writeState(camera, state, writeMask);
    }

    if (renderCb) {
        try {
            renderCb(renderUserData, leaseId, camera);
        } catch (...) {
            LogError("[CameraCoordinator] active provider threw in onBeforeCameraRender");
        }
        PopActiveCallback(callbackOwner, std::this_thread::get_id());
    }
}

GakuStatus ComputeEffectiveBaseView(void* owner, void* camera, uint32_t outputSize, GakuCameraStateV1* outState) {
    if (!owner || !outState) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuCameraStateV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    RuntimeOps ops;
    void* targetCam = camera;
    bool hasDesired = false;
    GakuCameraDesiredStateV1 desired{};
    uint32_t effectiveMask = 0;

    {
        std::lock_guard<std::mutex> lock(g_coordMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        ops = g_ops;
        if (!ops.isReady || !ops.isReady()) return GAKU_E_UNAVAILABLE;
        if (!OnMainThreadAllowed(ops)) return GAKU_E_CAMERA_WRONG_THREAD;
        if (!targetCam && ops.getMainCamera) {
            targetCam = ops.getMainCamera();
        }
        if (!targetCam) return GAKU_E_UNAVAILABLE;
        if (g_activeLease.state == GAKU_CAMERA_LEASE_ACTIVE && g_activeLease.hasDesired &&
            (!g_activeLease.camera || g_activeLease.camera == targetCam)) {
            effectiveMask = g_activeLease.desired.resourceMask & g_activeLease.resourceMask;
            if (effectiveMask != 0) {
                hasDesired = true;
                desired = g_activeLease.desired;
            }
        }
    }

    GakuCameraStateV1 tmp{};
    tmp.abiVersion = GAKU_CAMERA_VERSION;
    tmp.structSize = sizeof(tmp);
    const bool readOk = ops.readState && ops.readState(targetCam, tmp);
    if (!readOk && (!hasDesired || (effectiveMask & (GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS)) != (GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS))) {
        return GAKU_E_UNAVAILABLE;
    }

    if (hasDesired) {
        if ((effectiveMask & GAKU_CAMERA_RES_POSE) != 0) {
            std::memcpy(tmp.position, desired.position, sizeof(tmp.position));
            std::memcpy(tmp.rotation, desired.rotation, sizeof(tmp.rotation));
        }
        if ((effectiveMask & GAKU_CAMERA_RES_LENS) != 0) {
            tmp.fov = desired.fov;
            tmp.orthographicSize = desired.orthographicSize;
            if ((desired.stateFlags & GAKU_CAMERA_STATE_HAS_CLIP) != 0) {
                if (desired.nearClipPlane > 0.0f) tmp.nearClipPlane = desired.nearClipPlane;
                if (desired.farClipPlane > 0.0f) tmp.farClipPlane = desired.farClipPlane;
            }
            tmp.stateFlags = (tmp.stateFlags & ~GAKU_CAMERA_STATE_ORTHOGRAPHIC) |
                             (desired.stateFlags & (GAKU_CAMERA_STATE_ORTHOGRAPHIC | GAKU_CAMERA_STATE_HAS_CLIP));
        }
    }
    *outState = tmp;
    return GAKU_OK;
}

#if defined(GAKULOADER_TEST_SEAMS)
void ResetForTest() noexcept {
    std::lock_guard<std::mutex> lock(g_coordMutex);
    g_requested.store(false, std::memory_order_release);
    g_ops = {};
    g_epoch = 1;
    g_nextLeaseId = 1;
    g_externalConflictCount = 0;
    g_providers.clear();
    g_retiredOwners.clear();
    g_activeCallbacks.clear();
    g_activeLease = {};
    g_pendingLease = {};
    g_hasBaseline = false;
    g_baselineCamera = nullptr;
    g_nativeBaseline = {};
    g_pendingMainRestore = false;
    g_pendingRestoreCam = nullptr;
    g_pendingRestoreState = {};
    g_pendingMainNotify = false;
    g_pendingNotifyEpoch = 0;
    ClearFastTargetCache();
    g_callbackCv.notify_all();
}
#endif

} // namespace GakuLoader::CameraCoord

namespace GakuLoader::RenderCoord {

namespace {

struct CameraRoleEntry {
    void* owner{nullptr};
    void* camera{nullptr};
    uint32_t role{GAKU_CAMERA_ROLE_UNKNOWN};
};

struct RenderObserverEntry {
    void* owner{nullptr};
    std::string observerId;
    GakuRenderCoordinationCallbacksV1 callbacks{};
};

std::mutex g_renderMutex;
std::condition_variable g_renderCallbackCv;
std::vector<CameraRoleEntry> g_cameraRoles;
std::vector<RenderObserverEntry> g_renderObservers;
std::vector<void*> g_renderRetiredOwners;
std::vector<std::pair<void*, std::thread::id>> g_renderActiveCallbacks;

bool IsRenderOwnerRetiredLocked(void* owner) noexcept {
    return std::find(g_renderRetiredOwners.begin(), g_renderRetiredOwners.end(), owner) != g_renderRetiredOwners.end();
}

bool CheckRenderOwnerActivePreLock(void* owner) noexcept {
    return owner && IsOwnerAccepting(owner);
}

bool CheckRenderOwnerActiveLocked(void* owner) noexcept {
    return owner && !IsShuttingDown() && !IsRenderOwnerRetiredLocked(owner);
}

void WaitForForeignRenderCallbacksLocked(std::unique_lock<std::mutex>& lock, void* owner) {
    const auto tid = std::this_thread::get_id();
    g_renderCallbackCv.wait(lock, [owner, tid] {
        for (const auto& entry : g_renderActiveCallbacks) {
            if (entry.first == owner && entry.second != tid) return false;
        }
        return true;
    });
}

void PopRenderActiveCallback(void* owner, std::thread::id tid) noexcept {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    for (auto it = g_renderActiveCallbacks.begin(); it != g_renderActiveCallbacks.end(); ++it) {
        if (it->first == owner && it->second == tid) {
            g_renderActiveCallbacks.erase(it);
            break;
        }
    }
    g_renderCallbackCv.notify_all();
}

std::string SafeObserverLabel(void* owner, const char* requestedId) {
    if (requestedId && requestedId[0]) {
        size_t len = 0;
        while (len < 63 && requestedId[len]) ++len;
        return std::string(requestedId, len);
    }
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "owner:%p", owner);
    return std::string(buf);
}

uint32_t ResolveCameraRoleLocked(void* camera, const CameraCoord::RuntimeOps& ops) noexcept {
    if (!camera) return GAKU_CAMERA_ROLE_UNKNOWN;
    for (const auto& entry : g_cameraRoles) {
        if (entry.camera == camera) return entry.role;
    }
    if (ops.isReady && ops.isReady() && ops.getMainCamera && (!ops.onMainThread || ops.onMainThread())) {
        if (ops.getMainCamera() == camera) return GAKU_CAMERA_ROLE_NORMAL_MAIN;
    }
    return GAKU_CAMERA_ROLE_UNKNOWN;
}

CameraCoord::RuntimeOps SnapshotCameraOps() noexcept {
    GakuCameraStateV1 unused{};
    (void)unused;
    // Reuse CameraCoord::g_ops safely by checking SnapshotEnforcement / helper.
    // Since CameraCoord is in the same translation unit, access g_coordMutex/g_ops directly.
    std::lock_guard<std::mutex> lock(CameraCoord::g_coordMutex);
    return CameraCoord::g_ops;
}

uint32_t GAKU_CALL RcGetCapabilities(void* owner) {
    if (!CheckRenderOwnerActivePreLock(owner)) return GAKU_RENDER_COORD_CAP_NONE;
    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (!CheckRenderOwnerActiveLocked(owner)) return GAKU_RENDER_COORD_CAP_NONE;
    }
    const auto ops = SnapshotCameraOps();
    uint32_t caps = GAKU_RENDER_COORD_CAP_CAMERA_ROLES;
    if (ops.renderCoordCapabilityMask) {
        caps |= ops.renderCoordCapabilityMask();
    }
    if (ops.readState) {
        caps |= GAKU_RENDER_COORD_CAP_EFFECTIVE_BASE_VIEW;
    }
    return caps;
}

GakuStatus GAKU_CALL RcRegisterCameraRole(void* owner, void* camera, uint32_t cameraRole) {
    if (!owner || !camera || cameraRole > GAKU_CAMERA_ROLE_UI_OVERLAY) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckRenderOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (!CheckRenderOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto& entry : g_cameraRoles) {
        if (entry.camera == camera) {
            if (entry.owner != owner) return GAKU_E_CONFLICT;
            entry.role = cameraRole;
            return GAKU_OK;
        }
    }
    g_cameraRoles.push_back({owner, camera, cameraRole});
    return GAKU_OK;
}

GakuStatus GAKU_CALL RcUnregisterCameraRole(void* owner, void* camera) {
    if (!owner || !camera) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckRenderOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (!CheckRenderOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto it = g_cameraRoles.begin(); it != g_cameraRoles.end(); ++it) {
        if (it->camera == camera) {
            if (it->owner != owner) return GAKU_E_CONFLICT;
            g_cameraRoles.erase(it);
            return GAKU_OK;
        }
    }
    return GAKU_OK;
}

uint32_t GAKU_CALL RcGetCameraRole(void* owner, void* camera) {
    if (!camera || !CheckRenderOwnerActivePreLock(owner)) return GAKU_CAMERA_ROLE_UNKNOWN;
    const auto ops = SnapshotCameraOps();
    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (!CheckRenderOwnerActiveLocked(owner)) return GAKU_CAMERA_ROLE_UNKNOWN;
    return ResolveCameraRoleLocked(camera, ops);
}

GakuStatus GAKU_CALL RcRegisterObserver(void* owner, const GakuRenderCoordinationCallbacksV1* callbacks) {
    if (!owner || !callbacks) return GAKU_E_INVALID_ARGUMENT;
    if (callbacks->abiVersion != GAKU_RENDER_COORDINATION_VERSION) return GAKU_E_VERSION;
    if (callbacks->structSize != sizeof(GakuRenderCoordinationCallbacksV1)) return GAKU_E_SIZE;
    if (!CheckRenderOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_renderMutex);
    if (!CheckRenderOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    const std::string label = SafeObserverLabel(owner, callbacks->observerId);
    for (auto& obs : g_renderObservers) {
        if (obs.owner == owner) {
            obs.observerId = label;
            obs.callbacks = *callbacks;
            obs.callbacks.observerId = obs.observerId.c_str();
            return GAKU_OK;
        }
    }
    RenderObserverEntry entry{};
    entry.owner = owner;
    entry.observerId = label;
    entry.callbacks = *callbacks;
    entry.callbacks.observerId = entry.observerId.c_str();
    g_renderObservers.push_back(std::move(entry));
    LogInfo("[RenderCoordination] registered observer '%s'", label.c_str());
    return GAKU_OK;
}

GakuStatus GAKU_CALL RcUnregisterObserver(void* owner) {
    if (!owner) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckRenderOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::unique_lock<std::mutex> lock(g_renderMutex);
    if (!CheckRenderOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto it = g_renderObservers.begin(); it != g_renderObservers.end(); ++it) {
        if (it->owner == owner) {
            LogInfo("[RenderCoordination] unregistered observer '%s'", it->observerId.c_str());
            g_renderObservers.erase(it);
            WaitForForeignRenderCallbacksLocked(lock, owner);
            return GAKU_OK;
        }
    }
    return GAKU_E_UNAVAILABLE;
}

GakuStatus GAKU_CALL RcGetEffectiveBaseView(void* owner, void* camera, uint32_t outputSize, GakuCameraStateV1* outState) {
    return CameraCoord::ComputeEffectiveBaseView(owner, camera, outputSize, outState);
}

template<typename Fn>
void DispatchCameraEvent(void* camera, Fn&& selectFn, const char* phaseLabel) noexcept {
    if (!camera) return;
    const auto ops = SnapshotCameraOps();
    std::vector<void*> owners;
    uint32_t role = GAKU_CAMERA_ROLE_UNKNOWN;
    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (IsShuttingDown() || g_renderObservers.empty()) return;
        role = ResolveCameraRoleLocked(camera, ops);
        owners.reserve(g_renderObservers.size());
        for (const auto& obs : g_renderObservers) {
            if (selectFn(obs.callbacks) != nullptr) owners.push_back(obs.owner);
        }
    }
    const auto tid = std::this_thread::get_id();
    for (void* obsOwner : owners) {
        void (GAKU_CALL *cb)(void*, void*, uint32_t){nullptr};
        void* userData{nullptr};
        std::string label;
        {
            std::lock_guard<std::mutex> lock(g_renderMutex);
            if (IsShuttingDown() || IsRenderOwnerRetiredLocked(obsOwner)) continue;
            for (const auto& obs : g_renderObservers) {
                if (obs.owner == obsOwner) {
                    cb = selectFn(obs.callbacks);
                    userData = obs.callbacks.userData;
                    label = obs.observerId;
                    if (cb) g_renderActiveCallbacks.emplace_back(obsOwner, tid);
                    break;
                }
            }
        }
        if (!cb) continue;
        try {
            cb(userData, camera, role);
        } catch (...) {
            LogError("[RenderCoordination] observer '%s' threw in %s", label.c_str(), phaseLabel);
        }
        PopRenderActiveCallback(obsOwner, tid);
    }
}

} // namespace

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output) {
    const GakuRenderCoordinationServiceV1 table{
        GAKU_RENDER_COORDINATION_VERSION,
        sizeof(GakuRenderCoordinationServiceV1),
        owner,
        RcGetCapabilities,
        RcRegisterCameraRole,
        RcUnregisterCameraRole,
        RcGetCameraRole,
        RcRegisterObserver,
        RcUnregisterObserver,
        RcGetEffectiveBaseView,
    };
    const GakuStatus st = CopyServiceTable(&table, sizeof(table), version, size, output);
    if (st == GAKU_OK) CameraCoord::MarkRequested();
    return st;
}

void RetireOwner(void* owner, const char*) {
    if (!owner) return;
    std::unique_lock<std::mutex> lock(g_renderMutex);
    if (!IsRenderOwnerRetiredLocked(owner)) {
        g_renderRetiredOwners.push_back(owner);
    }
    std::erase_if(g_renderObservers, [owner](const RenderObserverEntry& e) { return e.owner == owner; });
    std::erase_if(g_cameraRoles, [owner](const CameraRoleEntry& e) { return e.owner == owner; });
    WaitForForeignRenderCallbacksLocked(lock, owner);
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    g_renderObservers.clear();
    g_cameraRoles.clear();
    g_renderRetiredOwners.clear();
    g_renderActiveCallbacks.clear();
    g_renderCallbackCv.notify_all();
}

void InvokeBeginCameraPre(void* camera) noexcept {
    DispatchCameraEvent(camera, [](const GakuRenderCoordinationCallbacksV1& c) { return c.onBeginCameraPre; }, "onBeginCameraPre");
}

void InvokeBeginCameraPost(void* camera) noexcept {
    DispatchCameraEvent(camera, [](const GakuRenderCoordinationCallbacksV1& c) { return c.onBeginCameraPost; }, "onBeginCameraPost");
}

void InvokeEndCameraPost(void* camera) noexcept {
    DispatchCameraEvent(camera, [](const GakuRenderCoordinationCallbacksV1& c) { return c.onEndCameraPost; }, "onEndCameraPost");
}

void InvokeBeforePushCameraState(void* brain, void* cameraState, const GakuCameraStateV1* effectiveBaseView) noexcept {
    if (!brain) return;
    std::vector<void*> owners;
    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (IsShuttingDown() || g_renderObservers.empty()) return;
        owners.reserve(g_renderObservers.size());
        for (const auto& obs : g_renderObservers) {
            if (obs.callbacks.onBeforePushCameraState != nullptr) owners.push_back(obs.owner);
        }
    }
    const auto tid = std::this_thread::get_id();
    for (void* obsOwner : owners) {
        void (GAKU_CALL *cb)(void*, void*, void*, const GakuCameraStateV1*){nullptr};
        void* userData{nullptr};
        std::string label;
        {
            std::lock_guard<std::mutex> lock(g_renderMutex);
            if (IsShuttingDown() || IsRenderOwnerRetiredLocked(obsOwner)) continue;
            for (const auto& obs : g_renderObservers) {
                if (obs.owner == obsOwner) {
                    cb = obs.callbacks.onBeforePushCameraState;
                    userData = obs.callbacks.userData;
                    label = obs.observerId;
                    if (cb) g_renderActiveCallbacks.emplace_back(obsOwner, tid);
                    break;
                }
            }
        }
        if (!cb) continue;
        try {
            cb(userData, brain, cameraState, effectiveBaseView);
        } catch (...) {
            LogError("[RenderCoordination] observer '%s' threw in onBeforePushCameraState", label.c_str());
        }
        PopRenderActiveCallback(obsOwner, tid);
    }
}

void InvokeAfterPushCameraState(void* brain, void* outputCamera) noexcept {
    if (!brain) return;
    std::vector<void*> owners;
    {
        std::lock_guard<std::mutex> lock(g_renderMutex);
        if (IsShuttingDown() || g_renderObservers.empty()) return;
        owners.reserve(g_renderObservers.size());
        for (const auto& obs : g_renderObservers) {
            if (obs.callbacks.onAfterPushCameraState != nullptr) owners.push_back(obs.owner);
        }
    }
    const auto tid = std::this_thread::get_id();
    for (void* obsOwner : owners) {
        void (GAKU_CALL *cb)(void*, void*, void*){nullptr};
        void* userData{nullptr};
        std::string label;
        {
            std::lock_guard<std::mutex> lock(g_renderMutex);
            if (IsShuttingDown() || IsRenderOwnerRetiredLocked(obsOwner)) continue;
            for (const auto& obs : g_renderObservers) {
                if (obs.owner == obsOwner) {
                    cb = obs.callbacks.onAfterPushCameraState;
                    userData = obs.callbacks.userData;
                    label = obs.observerId;
                    if (cb) g_renderActiveCallbacks.emplace_back(obsOwner, tid);
                    break;
                }
            }
        }
        if (!cb) continue;
        try {
            cb(userData, brain, outputCamera);
        } catch (...) {
            LogError("[RenderCoordination] observer '%s' threw in onAfterPushCameraState", label.c_str());
        }
        PopRenderActiveCallback(obsOwner, tid);
    }
}

#if defined(GAKULOADER_TEST_SEAMS)
void ResetForTest() noexcept {
    std::lock_guard<std::mutex> lock(g_renderMutex);
    g_cameraRoles.clear();
    g_renderObservers.clear();
    g_renderRetiredOwners.clear();
    g_renderActiveCallbacks.clear();
    g_renderCallbackCv.notify_all();
}
#endif

} // namespace GakuLoader::RenderCoord

namespace GakuLoader::ShadowPass {

namespace {

struct ShadowObserverEntry {
    void* owner{nullptr};
    GakuShadowPassCallbacksV2 callbacks{};
};

std::mutex g_shadowMutex;
std::condition_variable g_shadowCallbackCv;
std::vector<ShadowObserverEntry> g_shadowObservers;
std::vector<void*> g_shadowRetiredOwners;
std::vector<std::pair<void*, std::thread::id>> g_shadowActiveCallbacks;
EnsureHookFn g_shadowHookInstaller{nullptr};
bool g_shadowHookInstalled{false};

bool IsShadowOwnerRetiredLocked(void* owner) noexcept {
    return std::find(g_shadowRetiredOwners.begin(), g_shadowRetiredOwners.end(), owner) != g_shadowRetiredOwners.end();
}

bool CheckShadowOwnerActivePreLock(void* owner) noexcept {
    return owner && IsOwnerAccepting(owner);
}

bool CheckShadowOwnerActiveLocked(void* owner) noexcept {
    return owner && !IsShuttingDown() && !IsShadowOwnerRetiredLocked(owner);
}

void WaitForForeignShadowCallbacksLocked(std::unique_lock<std::mutex>& lock, void* owner) {
    const auto tid = std::this_thread::get_id();
    g_shadowCallbackCv.wait(lock, [owner, tid] {
        for (const auto& entry : g_shadowActiveCallbacks) {
            if (entry.first == owner && entry.second != tid) return false;
        }
        return true;
    });
}

void PopShadowActiveCallback(void* owner, std::thread::id tid) noexcept {
    std::lock_guard<std::mutex> lock(g_shadowMutex);
    for (auto it = g_shadowActiveCallbacks.begin(); it != g_shadowActiveCallbacks.end(); ++it) {
        if (it->first == owner && it->second == tid) {
            g_shadowActiveCallbacks.erase(it);
            break;
        }
    }
    g_shadowCallbackCv.notify_all();
}

GakuStatus GAKU_CALL SpRegisterObserver(void* owner, const GakuShadowPassCallbacksV2* callbacks) {
    if (!owner || !callbacks) return GAKU_E_INVALID_ARGUMENT;
    if (callbacks->abiVersion != GAKU_SHADOW_PASS_VERSION) return GAKU_E_VERSION;
    if (callbacks->structSize < sizeof(GakuShadowPassCallbacksV2)) return GAKU_E_SIZE;
    if (!callbacks->onBeforeAddRenderPasses && !callbacks->onAfterAddRenderPasses) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if (!CheckShadowOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    EnsureHookFn installer = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_shadowMutex);
        if (!CheckShadowOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        if (!g_shadowHookInstalled) {
            installer = g_shadowHookInstaller;
        }
    }

    if (installer) {
        const GakuStatus hookStatus = installer();
        if (hookStatus != GAKU_OK) {
            return hookStatus;
        }
    }

    std::lock_guard<std::mutex> lock(g_shadowMutex);
    if (!CheckShadowOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    if (installer) {
        g_shadowHookInstalled = true;
    }
    for (auto& obs : g_shadowObservers) {
        if (obs.owner == owner) {
            obs.callbacks = *callbacks;
            return GAKU_OK;
        }
    }
    ShadowObserverEntry entry{};
    entry.owner = owner;
    entry.callbacks = *callbacks;
    g_shadowObservers.push_back(entry);
    LogInfo("[ShadowPass] registered observer owner=%p (observers=%zu)", owner, g_shadowObservers.size());
    return GAKU_OK;
}

GakuStatus GAKU_CALL SpUnregisterObserver(void* owner) {
    if (!owner) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckShadowOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::unique_lock<std::mutex> lock(g_shadowMutex);
    if (!CheckShadowOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto it = g_shadowObservers.begin(); it != g_shadowObservers.end(); ++it) {
        if (it->owner == owner) {
            g_shadowObservers.erase(it);
            LogInfo("[ShadowPass] unregistered observer owner=%p (observers=%zu)", owner, g_shadowObservers.size());
            WaitForForeignShadowCallbacksLocked(lock, owner);
            return GAKU_OK;
        }
    }
    return GAKU_E_UNAVAILABLE;
}

} // namespace

void BindHookInstaller(EnsureHookFn installer) noexcept {
    std::lock_guard<std::mutex> lock(g_shadowMutex);
    g_shadowHookInstaller = installer;
    if (!installer) {
        g_shadowHookInstalled = false;
    }
}

bool HasObservers() noexcept {
    std::lock_guard<std::mutex> lock(g_shadowMutex);
    return !g_shadowObservers.empty();
}

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output) {
    if (!owner || !output) return GAKU_E_INVALID_ARGUMENT;
    if (version != GAKU_SHADOW_PASS_VERSION) return GAKU_E_VERSION;
    const GakuShadowPassServiceV2 table{
        GAKU_SHADOW_PASS_VERSION,
        sizeof(GakuShadowPassServiceV2),
        owner,
        SpRegisterObserver,
        SpUnregisterObserver,
    };
    return CopyServiceTable(&table, sizeof(table), version, size, output);
}

void RetireOwner(void* owner, const char*) {
    if (!owner) return;
    std::unique_lock<std::mutex> lock(g_shadowMutex);
    if (!IsShadowOwnerRetiredLocked(owner)) {
        g_shadowRetiredOwners.push_back(owner);
    }
    std::erase_if(g_shadowObservers, [owner](const ShadowObserverEntry& e) { return e.owner == owner; });
    WaitForForeignShadowCallbacksLocked(lock, owner);
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_shadowMutex);
    g_shadowObservers.clear();
    g_shadowRetiredOwners.clear();
    g_shadowActiveCallbacks.clear();
    g_shadowHookInstaller = nullptr;
    g_shadowHookInstalled = false;
    g_shadowCallbackCv.notify_all();
}

void InvokeAddRenderPasses(
    void* passSelf,
    void* renderer,
    void* renderingData,
    void (*original)(void*, void*, void*, void*),
    void* methodInfo) noexcept {
    std::vector<void*> owners;
    bool fastForward = false;
    {
        std::lock_guard<std::mutex> lock(g_shadowMutex);
        if (IsShuttingDown() || g_shadowObservers.empty()) {
            fastForward = true;
        } else {
            owners.reserve(g_shadowObservers.size());
            for (const auto& obs : g_shadowObservers) {
                owners.push_back(obs.owner);
            }
        }
    }
    if (fastForward) {
        if (original) original(passSelf, renderer, renderingData, methodInfo);
        return;
    }

    uint8_t bypassed = 0;
    std::vector<void*> enteredBefore;
    enteredBefore.reserve(owners.size());
    const auto tid = std::this_thread::get_id();
    for (void* obsOwner : owners) {
        void (GAKU_CALL *cb)(void*, void*, void*, void*, uint8_t*){nullptr};
        void* userData{nullptr};
        {
            std::lock_guard<std::mutex> lock(g_shadowMutex);
            if (IsShuttingDown() || IsShadowOwnerRetiredLocked(obsOwner)) continue;
            for (const auto& obs : g_shadowObservers) {
                if (obs.owner == obsOwner) {
                    cb = obs.callbacks.onBeforeAddRenderPasses;
                    userData = obs.callbacks.userData;
                    if (cb) g_shadowActiveCallbacks.emplace_back(obsOwner, tid);
                    break;
                }
            }
        }
        if (!cb) continue;
        enteredBefore.push_back(obsOwner);
        uint8_t passBypass = bypassed;
        try {
            cb(userData, passSelf, renderer, renderingData, &passBypass);
        } catch (...) {
            LogError("[ShadowPass] observer owner=%p threw in onBeforeAddRenderPasses", obsOwner);
        }
        PopShadowActiveCallback(obsOwner, tid);
        if (passBypass != 0) {
            bypassed = 1;
        }
    }

    if (!bypassed) {
        if (original) original(passSelf, renderer, renderingData, methodInfo);
    }

    for (size_t i = owners.size(); i-- > 0;) {
        void* obsOwner = owners[i];
        const bool ranBefore = std::find(enteredBefore.begin(), enteredBefore.end(), obsOwner) != enteredBefore.end();
        if (bypassed && !ranBefore) continue;
        void (GAKU_CALL *cb)(void*, void*, void*, void*, uint8_t){nullptr};
        void* userData{nullptr};
        {
            std::lock_guard<std::mutex> lock(g_shadowMutex);
            if (IsShuttingDown() || IsShadowOwnerRetiredLocked(obsOwner)) continue;
            for (const auto& obs : g_shadowObservers) {
                if (obs.owner == obsOwner) {
                    cb = obs.callbacks.onAfterAddRenderPasses;
                    userData = obs.callbacks.userData;
                    if (cb) g_shadowActiveCallbacks.emplace_back(obsOwner, tid);
                    break;
                }
            }
        }
        if (!cb) continue;
        try {
            cb(userData, passSelf, renderer, renderingData, bypassed);
        } catch (...) {
            LogError("[ShadowPass] observer owner=%p threw in onAfterAddRenderPasses", obsOwner);
        }
        PopShadowActiveCallback(obsOwner, tid);
    }
}

#if defined(GAKULOADER_TEST_SEAMS)
void ResetForTest() noexcept {
    std::lock_guard<std::mutex> lock(g_shadowMutex);
    g_shadowObservers.clear();
    g_shadowRetiredOwners.clear();
    g_shadowActiveCallbacks.clear();
    g_shadowHookInstaller = nullptr;
    g_shadowHookInstalled = false;
    g_shadowCallbackCv.notify_all();
}
#endif

} // namespace GakuLoader::ShadowPass
