// SPDX-License-Identifier: MIT

#include "SwingCoordinator.hpp"
#include "Host.hpp"
#include "HostContracts.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace GakuLoader::SwingPhysics {

namespace {

constexpr size_t kMaxTargetSlots = 16;
constexpr size_t kMaxInjectors = 32;
constexpr size_t kMaxSolvers = 16;
constexpr uint32_t kKnownKindMaskBits =
    GAKU_SWING_TARGET_MASK_UNKNOWN |
    GAKU_SWING_TARGET_MASK_BURST |
    GAKU_SWING_TARGET_MASK_MANAGED;

using ProcessAnimationFn = void (*)(void* swingOrSkeleton, void* stream, void* extraArg);

struct TargetSlot {
    bool active{false};
    void* target{nullptr};
    uint32_t targetKind{GAKU_SWING_TARGET_UNKNOWN};
    ProcessAnimationFn original{nullptr};
    std::vector<void*> owners;
};

struct InjectorEntry {
    uint64_t registrationId{0};
    void* owner{nullptr};
    std::string injectorId;
    void* userData{nullptr};
    void* target{nullptr};
    uint32_t targetKindMask{GAKU_SWING_TARGET_MASK_ALL};
    GakuSwingBeforeProcessAnimationFn onBefore{nullptr};
    GakuSwingAfterProcessAnimationFn onAfter{nullptr};
};

struct SolverEntry {
    uint64_t registrationId{0};
    void* owner{nullptr};
    std::string solverId;
    void* userData{nullptr};
    void* target{nullptr};
    uint32_t targetKindMask{GAKU_SWING_TARGET_MASK_ALL};
    GakuSwingProcessAnimationFn onProcess{nullptr};
};

struct DispatchSnapshot {
    std::vector<InjectorEntry> injectors;
    std::vector<SolverEntry> solvers;
};

std::mutex g_swingMutex;
std::condition_variable g_swingCallbackCv;
std::array<TargetSlot, kMaxTargetSlots> g_targetSlots{};
std::vector<InjectorEntry> g_injectors;
std::vector<SolverEntry> g_solvers;
std::vector<void*> g_retiredOwners;
std::vector<std::pair<void*, std::thread::id>> g_activeCallbacks;
std::shared_ptr<const DispatchSnapshot> g_dispatchSnapshot = std::make_shared<DispatchSnapshot>();
uint64_t g_nextRegistrationId{1};
std::atomic<uint64_t> g_dispatchCount{0};
std::atomic<uint64_t> g_solverBypassCount{0};

#if defined(GAKULOADER_TEST_SEAMS)
HookInstallerFn g_testHookInstaller{nullptr};
#endif

uint32_t KindToMaskBit(uint32_t kind) noexcept {
    switch (kind) {
    case GAKU_SWING_TARGET_BURST: return GAKU_SWING_TARGET_MASK_BURST;
    case GAKU_SWING_TARGET_MANAGED: return GAKU_SWING_TARGET_MASK_MANAGED;
    case GAKU_SWING_TARGET_UNKNOWN:
    default:
        return GAKU_SWING_TARGET_MASK_UNKNOWN;
    }
}

uint32_t EffectiveMask(uint32_t mask) noexcept {
    return (mask == GAKU_SWING_TARGET_MASK_ALL) ? kKnownKindMaskBits : (mask & kKnownKindMaskBits);
}

bool MatchesEntry(const void* entryTarget, uint32_t entryMask, const void* target, uint32_t targetKind) noexcept {
    if (entryTarget != nullptr) {
        return entryTarget == target;
    }
    return (EffectiveMask(entryMask) & KindToMaskBit(targetKind)) != 0u;
}

std::string SafeLabel(void* owner, const char* requested, const char* prefix) {
    if (requested && requested[0]) {
        size_t len = 0;
        while (len < 63 && requested[len]) ++len;
        return std::string(requested, len);
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%s:%p", prefix, owner);
    return std::string(buf);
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

void WaitForForeignCallbacksLocked(std::unique_lock<std::mutex>& lock, void* owner) {
    const auto tid = std::this_thread::get_id();
    g_swingCallbackCv.wait(lock, [owner, tid] {
        for (const auto& entry : g_activeCallbacks) {
            if (entry.first == owner && entry.second != tid) return false;
        }
        return true;
    });
}

void RebuildSnapshotLocked() {
    auto next = std::make_shared<DispatchSnapshot>();
    next->injectors = g_injectors;
    next->solvers = g_solvers;
    g_dispatchSnapshot = std::move(next);
}

struct OriginalCallContext {
    ProcessAnimationFn original{nullptr};
    void* swingOrSkeleton{nullptr};
    void* stream{nullptr};
    void* extraArg{nullptr};
    uint64_t calls{0};
};

void GAKU_CALL InvokeOriginalTrampoline(void* rawCtx) {
    auto* ctx = static_cast<OriginalCallContext*>(rawCtx);
    if (!ctx || !ctx->original) return;
    ++ctx->calls;
    ctx->original(ctx->swingOrSkeleton, ctx->stream, ctx->extraArg);
}

void DispatchTargetImpl(
    void* target,
    uint32_t targetKind,
    ProcessAnimationFn original,
    void* swingOrSkeleton,
    void* stream,
    void* extraArg,
    uintptr_t callerReturnAddress) noexcept {
    if (!original) return;
    g_dispatchCount.fetch_add(1, std::memory_order_relaxed);

    if (IsShuttingDown()) {
        original(swingOrSkeleton, stream, extraArg);
        return;
    }

    std::shared_ptr<const DispatchSnapshot> snap;
    {
        std::lock_guard<std::mutex> lock(g_swingMutex);
        snap = g_dispatchSnapshot;
    }
    if (!snap || (snap->injectors.empty() && snap->solvers.empty())) {
        original(swingOrSkeleton, stream, extraArg);
        return;
    }

    // Select matching Layer 1 injectors and the highest-precedence Layer 2 solver.
    std::array<const InjectorEntry*, kMaxInjectors> matchedInjectors{};
    size_t injectorCount = 0;
    for (const auto& inj : snap->injectors) {
        if (MatchesEntry(inj.target, inj.targetKindMask, target, targetKind)) {
            if (injectorCount < matchedInjectors.size()) {
                matchedInjectors[injectorCount++] = &inj;
            }
        }
    }

    const SolverEntry* specificSolver = nullptr;
    const SolverEntry* wildcardSolver = nullptr;
    for (const auto& slv : snap->solvers) {
        if (slv.target != nullptr) {
            if (slv.target == target) {
                specificSolver = &slv;
                break;
            }
        } else if (!wildcardSolver && MatchesEntry(nullptr, slv.targetKindMask, target, targetKind)) {
            wildcardSolver = &slv;
        }
    }
    const SolverEntry* activeSolver = specificSolver ? specificSolver : wildcardSolver;

    if (injectorCount == 0 && !activeSolver) {
        original(swingOrSkeleton, stream, extraArg);
        return;
    }

    uint32_t baseFlags = GAKU_SWING_DISPATCH_NONE;
    if (targetKind == GAKU_SWING_TARGET_BURST) baseFlags |= GAKU_SWING_DISPATCH_TARGET_BURST;
    else if (targetKind == GAKU_SWING_TARGET_MANAGED) baseFlags |= GAKU_SWING_DISPATCH_TARGET_MANAGED;
    if (activeSolver) baseFlags |= GAKU_SWING_DISPATCH_HAS_SOLVER;

    const auto tid = std::this_thread::get_id();
    auto enterCallback = [tid](void* cbOwner) -> bool {
        std::lock_guard<std::mutex> lock(g_swingMutex);
        if (IsShuttingDown() || IsOwnerRetiredLocked(cbOwner)) return false;
        g_activeCallbacks.emplace_back(cbOwner, tid);
        return true;
    };
    auto leaveCallback = [tid](void* cbOwner) noexcept {
        std::lock_guard<std::mutex> lock(g_swingMutex);
        for (auto it = g_activeCallbacks.begin(); it != g_activeCallbacks.end(); ++it) {
            if (it->first == cbOwner && it->second == tid) {
                g_activeCallbacks.erase(it);
                break;
            }
        }
        g_swingCallbackCv.notify_all();
    };

    std::array<const InjectorEntry*, kMaxInjectors> enteredInjectors{};
    size_t enteredCount = 0;
    for (size_t i = 0; i < injectorCount; ++i) {
        const auto* inj = matchedInjectors[i];
        bool ran = false;
        if (inj->onBefore) {
            if (enterCallback(inj->owner)) {
                ran = true;
                try {
                    inj->onBefore(inj->userData, target, swingOrSkeleton, stream, callerReturnAddress, baseFlags);
                } catch (...) {
                    LogError("[SwingPhysics] injector '%s' threw in onBeforeProcessAnimation", inj->injectorId.c_str());
                }
                leaveCallback(inj->owner);
            }
        } else if (inj->onAfter) {
            ran = true;
        }
        if (ran) {
            enteredInjectors[enteredCount++] = inj;
        }
    }

    OriginalCallContext origCtx{original, swingOrSkeleton, stream, extraArg, 0};
    if (activeSolver && activeSolver->onProcess && enterCallback(activeSolver->owner)) {
        try {
            activeSolver->onProcess(
                activeSolver->userData, target, swingOrSkeleton, stream,
                callerReturnAddress, &InvokeOriginalTrampoline, &origCtx);
        } catch (...) {
            LogError("[SwingPhysics] solver '%s' threw in onProcessAnimation", activeSolver->solverId.c_str());
            if (origCtx.calls == 0) {
                InvokeOriginalTrampoline(&origCtx);
            }
        }
        leaveCallback(activeSolver->owner);
        if (origCtx.calls == 0) {
            g_solverBypassCount.fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        InvokeOriginalTrampoline(&origCtx);
    }

    const uint32_t afterFlags = baseFlags |
        ((origCtx.calls > 0) ? GAKU_SWING_DISPATCH_ORIGINAL_INVOKED : GAKU_SWING_DISPATCH_ORIGINAL_BYPASSED);
    for (size_t i = enteredCount; i-- > 0;) {
        const auto* inj = enteredInjectors[i];
        if (!inj->onAfter) continue;
        if (!enterCallback(inj->owner)) continue;
        try {
            inj->onAfter(inj->userData, target, swingOrSkeleton, stream, afterFlags);
        } catch (...) {
            LogError("[SwingPhysics] injector '%s' threw in onAfterProcessAnimation", inj->injectorId.c_str());
        }
        leaveCallback(inj->owner);
    }
}

void DispatchSlot(size_t slotIndex, void* swingOrSkeleton, void* stream, void* extraArg, uintptr_t caller) noexcept {
    void* target = nullptr;
    uint32_t kind = GAKU_SWING_TARGET_UNKNOWN;
    ProcessAnimationFn orig = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_swingMutex);
        const auto& slot = g_targetSlots[slotIndex];
        target = slot.target;
        kind = slot.targetKind;
        orig = slot.original;
    }
    DispatchTargetImpl(target, kind, orig, swingOrSkeleton, stream, extraArg, caller);
}

template <size_t Slot>
void TargetDetour(void* swingOrSkeleton, void* stream, void* extraArg) {
    const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    DispatchSlot(Slot, swingOrSkeleton, stream, extraArg, caller);
}

template <size_t... Is>
std::array<ProcessAnimationFn, sizeof...(Is)> MakeDetourTable(std::index_sequence<Is...>) noexcept {
    return { &TargetDetour<Is>... };
}

const auto kDetourTable = MakeDetourTable(std::make_index_sequence<kMaxTargetSlots>{});

GakuStatus InstallDetour(void* target, void* detour, void** original) {
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_testHookInstaller) {
        return g_testHookInstaller(target, detour, original);
    }
#endif
    return AcquireProcessLifetimeHostHook(target, detour, original);
}

uint32_t GAKU_CALL SpGetCapabilities(void* owner) {
    if (!CheckOwnerActivePreLock(owner)) return GAKU_SWING_CAP_NONE;
    std::lock_guard<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_SWING_CAP_NONE;
    return GAKU_SWING_CAP_POSE_INJECTOR |
           GAKU_SWING_CAP_SOLVER |
           GAKU_SWING_CAP_MULTI_TARGET |
           GAKU_SWING_CAP_LIFO_CLEANUP;
}

GakuStatus GAKU_CALL SpAcquireTarget(void* owner, const GakuSwingTargetDescV1* desc) {
    if (!owner || !desc) return GAKU_E_INVALID_ARGUMENT;
    if (desc->abiVersion != GAKU_SWING_PHYSICS_VERSION) return GAKU_E_VERSION;
    if (desc->structSize < sizeof(GakuSwingTargetDescV1)) return GAKU_E_SIZE;
    if (!desc->target || desc->flags != GAKU_SWING_TARGET_FLAG_NONE ||
        desc->targetKind > GAKU_SWING_TARGET_MANAGED) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    size_t candidateSlot = kMaxTargetSlots;
    {
        std::lock_guard<std::mutex> lock(g_swingMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        for (size_t i = 0; i < kMaxTargetSlots; ++i) {
            auto& slot = g_targetSlots[i];
            if (slot.active && slot.target == desc->target) {
                if (slot.targetKind == GAKU_SWING_TARGET_UNKNOWN && desc->targetKind != GAKU_SWING_TARGET_UNKNOWN) {
                    slot.targetKind = desc->targetKind;
                } else if (slot.targetKind != GAKU_SWING_TARGET_UNKNOWN &&
                           desc->targetKind != GAKU_SWING_TARGET_UNKNOWN &&
                           slot.targetKind != desc->targetKind) {
                    return GAKU_E_CONFLICT;
                }
                if (std::find(slot.owners.begin(), slot.owners.end(), owner) == slot.owners.end()) {
                    slot.owners.push_back(owner);
                }
                return GAKU_OK;
            }
            if (!slot.active && candidateSlot == kMaxTargetSlots) {
                candidateSlot = i;
            }
        }
        if (candidateSlot == kMaxTargetSlots) {
            return GAKU_E_LIMIT;
        }
        // Reserve slot before calling hook installer outside lock? Actually MinHook install
        // uses g_servicesMutex; avoid holding g_swingMutex across AcquireProcessLifetimeHostHook.
        g_targetSlots[candidateSlot].active = true;
        g_targetSlots[candidateSlot].target = desc->target;
        g_targetSlots[candidateSlot].targetKind = desc->targetKind;
        g_targetSlots[candidateSlot].original = nullptr;
        g_targetSlots[candidateSlot].owners.clear();
        g_targetSlots[candidateSlot].owners.push_back(owner);
    }

    void* orig = nullptr;
    const GakuStatus hookSt = InstallDetour(desc->target, reinterpret_cast<void*>(kDetourTable[candidateSlot]), &orig);

    std::lock_guard<std::mutex> lock(g_swingMutex);
    auto& slot = g_targetSlots[candidateSlot];
    if (hookSt != GAKU_OK || !orig) {
        slot = {};
        return (hookSt != GAKU_OK) ? hookSt : GAKU_E_UNAVAILABLE;
    }
    slot.original = reinterpret_cast<ProcessAnimationFn>(orig);
    LogInfo("[SwingPhysics] acquired process-lifetime target=%p kind=%u slot=%zu",
        desc->target, desc->targetKind, candidateSlot);
    return GAKU_OK;
}

GakuStatus GAKU_CALL SpReleaseTarget(void* owner, void* target) {
    if (!owner || !target) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::lock_guard<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto& slot : g_targetSlots) {
        if (slot.active && slot.target == target) {
            std::erase(slot.owners, owner);
            return GAKU_OK;
        }
    }
    return GAKU_E_UNAVAILABLE;
}

GakuStatus GAKU_CALL SpRegisterPoseInjector(
    void* owner,
    const GakuSwingPoseInjectorV1* injector,
    uint64_t* outRegistrationId) {
    if (!owner || !injector || !outRegistrationId) return GAKU_E_INVALID_ARGUMENT;
    if (injector->abiVersion != GAKU_SWING_PHYSICS_VERSION) return GAKU_E_VERSION;
    if (injector->structSize < sizeof(GakuSwingPoseInjectorV1)) return GAKU_E_SIZE;
    if (injector->flags != 0u || (!injector->onBeforeProcessAnimation && !injector->onAfterProcessAnimation)) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if ((injector->targetKindMask & ~kKnownKindMaskBits) != 0u) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    if (g_injectors.size() >= kMaxInjectors) return GAKU_E_LIMIT;

    const uint64_t regId = g_nextRegistrationId++;
    InjectorEntry entry{};
    entry.registrationId = regId;
    entry.owner = owner;
    entry.injectorId = SafeLabel(owner, injector->injectorId, "injector");
    entry.userData = injector->userData;
    entry.target = injector->target;
    entry.targetKindMask = injector->targetKindMask;
    entry.onBefore = injector->onBeforeProcessAnimation;
    entry.onAfter = injector->onAfterProcessAnimation;
    g_injectors.push_back(std::move(entry));
    RebuildSnapshotLocked();
    *outRegistrationId = regId;
    LogInfo("[SwingPhysics] registered pose injector '%s' (reg=%llu)",
        g_injectors.back().injectorId.c_str(), static_cast<unsigned long long>(regId));
    return GAKU_OK;
}

GakuStatus GAKU_CALL SpUnregisterPoseInjector(void* owner, uint64_t registrationId) {
    if (!owner || registrationId == 0) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::unique_lock<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto it = g_injectors.begin(); it != g_injectors.end(); ++it) {
        if (it->registrationId == registrationId && it->owner == owner) {
            g_injectors.erase(it);
            RebuildSnapshotLocked();
            WaitForForeignCallbacksLocked(lock, owner);
            return GAKU_OK;
        }
    }
    return GAKU_E_UNAVAILABLE;
}

GakuStatus GAKU_CALL SpRegisterSolver(
    void* owner,
    const GakuSwingSolverV1* solver,
    uint64_t* outRegistrationId) {
    if (!owner || !solver || !outRegistrationId) return GAKU_E_INVALID_ARGUMENT;
    if (solver->abiVersion != GAKU_SWING_PHYSICS_VERSION) return GAKU_E_VERSION;
    if (solver->structSize < sizeof(GakuSwingSolverV1)) return GAKU_E_SIZE;
    if (solver->flags != 0u || !solver->onProcessAnimation) return GAKU_E_INVALID_ARGUMENT;
    if ((solver->targetKindMask & ~kKnownKindMaskBits) != 0u) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    if (g_solvers.size() >= kMaxSolvers) return GAKU_E_LIMIT;

    for (const auto& existing : g_solvers) {
        if (solver->target != nullptr && existing.target != nullptr) {
            if (existing.target == solver->target) return GAKU_E_CONFLICT;
        } else if (solver->target == nullptr && existing.target == nullptr) {
            if ((EffectiveMask(existing.targetKindMask) & EffectiveMask(solver->targetKindMask)) != 0u) {
                return GAKU_E_CONFLICT;
            }
        }
    }

    const uint64_t regId = g_nextRegistrationId++;
    SolverEntry entry{};
    entry.registrationId = regId;
    entry.owner = owner;
    entry.solverId = SafeLabel(owner, solver->solverId, "solver");
    entry.userData = solver->userData;
    entry.target = solver->target;
    entry.targetKindMask = solver->targetKindMask;
    entry.onProcess = solver->onProcessAnimation;
    g_solvers.push_back(std::move(entry));
    RebuildSnapshotLocked();
    *outRegistrationId = regId;
    LogInfo("[SwingPhysics] registered solver '%s' (reg=%llu)",
        g_solvers.back().solverId.c_str(), static_cast<unsigned long long>(regId));
    return GAKU_OK;
}

GakuStatus GAKU_CALL SpUnregisterSolver(void* owner, uint64_t registrationId) {
    if (!owner || registrationId == 0) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::unique_lock<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (auto it = g_solvers.begin(); it != g_solvers.end(); ++it) {
        if (it->registrationId == registrationId && it->owner == owner) {
            g_solvers.erase(it);
            RebuildSnapshotLocked();
            WaitForForeignCallbacksLocked(lock, owner);
            return GAKU_OK;
        }
    }
    return GAKU_E_UNAVAILABLE;
}

GakuStatus GAKU_CALL SpGetSnapshot(
    void* owner,
    uint32_t outputSize,
    GakuSwingPhysicsSnapshotV1* outSnapshot) {
    if (!owner || !outSnapshot) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuSwingPhysicsSnapshotV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_swingMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;

    GakuSwingPhysicsSnapshotV1 snap{};
    snap.abiVersion = GAKU_SWING_PHYSICS_VERSION;
    snap.structSize = sizeof(GakuSwingPhysicsSnapshotV1);
    snap.capabilityMask = GAKU_SWING_CAP_POSE_INJECTOR |
                          GAKU_SWING_CAP_SOLVER |
                          GAKU_SWING_CAP_MULTI_TARGET |
                          GAKU_SWING_CAP_LIFO_CLEANUP;
    for (const auto& slot : g_targetSlots) {
        if (!slot.active) continue;
        ++snap.acquiredTargetCount;
        if (slot.targetKind == GAKU_SWING_TARGET_BURST) ++snap.burstTargetCount;
        else if (slot.targetKind == GAKU_SWING_TARGET_MANAGED) ++snap.managedTargetCount;
    }
    snap.poseInjectorCount = static_cast<uint32_t>(g_injectors.size());
    snap.solverCount = static_cast<uint32_t>(g_solvers.size());
    snap.dispatchCount = g_dispatchCount.load(std::memory_order_relaxed);
    snap.solverBypassCount = g_solverBypassCount.load(std::memory_order_relaxed);
    *outSnapshot = snap;
    return GAKU_OK;
}

} // namespace

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output) {
    if (!owner || !output) return GAKU_E_INVALID_ARGUMENT;
    if (version != GAKU_SWING_PHYSICS_VERSION) return GAKU_E_VERSION;
    const GakuSwingPhysicsServiceV1 table{
        GAKU_SWING_PHYSICS_VERSION,
        sizeof(GakuSwingPhysicsServiceV1),
        owner,
        SpGetCapabilities,
        SpAcquireTarget,
        SpReleaseTarget,
        SpRegisterPoseInjector,
        SpUnregisterPoseInjector,
        SpRegisterSolver,
        SpUnregisterSolver,
        SpGetSnapshot,
    };
    return CopyServiceTable(&table, sizeof(table), version, size, output);
}

void RetireOwner(void* owner, const char*) {
    if (!owner) return;
    std::unique_lock<std::mutex> lock(g_swingMutex);
    if (!IsOwnerRetiredLocked(owner)) {
        g_retiredOwners.push_back(owner);
    }
    for (auto& slot : g_targetSlots) {
        if (slot.active) std::erase(slot.owners, owner);
    }
    std::erase_if(g_injectors, [owner](const InjectorEntry& e) { return e.owner == owner; });
    std::erase_if(g_solvers, [owner](const SolverEntry& e) { return e.owner == owner; });
    RebuildSnapshotLocked();
    WaitForForeignCallbacksLocked(lock, owner);
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_swingMutex);
    g_injectors.clear();
    g_solvers.clear();
    g_retiredOwners.clear();
    g_activeCallbacks.clear();
    for (auto& slot : g_targetSlots) slot = {};
    RebuildSnapshotLocked();
    g_dispatchCount.store(0, std::memory_order_relaxed);
    g_solverBypassCount.store(0, std::memory_order_relaxed);
    g_swingCallbackCv.notify_all();
}

#if defined(GAKULOADER_TEST_SEAMS)
void BindHookInstallerForTest(HookInstallerFn installer) noexcept {
    std::lock_guard<std::mutex> lock(g_swingMutex);
    g_testHookInstaller = installer;
}

void InvokeTargetForTest(
    void* target,
    void* swingOrSkeleton,
    void* stream,
    uintptr_t callerReturnAddress,
    void (*original)(void*, void*, void*),
    void* extraArg) noexcept {
    uint32_t kind = GAKU_SWING_TARGET_UNKNOWN;
    {
        std::lock_guard<std::mutex> lock(g_swingMutex);
        for (const auto& slot : g_targetSlots) {
            if (slot.active && slot.target == target) {
                kind = slot.targetKind;
                break;
            }
        }
    }
    DispatchTargetImpl(target, kind, original, swingOrSkeleton, stream, extraArg, callerReturnAddress);
}

void ResetForTest() noexcept {
    std::lock_guard<std::mutex> lock(g_swingMutex);
    g_injectors.clear();
    g_solvers.clear();
    g_retiredOwners.clear();
    g_activeCallbacks.clear();
    for (auto& slot : g_targetSlots) slot = {};
    g_testHookInstaller = nullptr;
    g_nextRegistrationId = 1;
    RebuildSnapshotLocked();
    g_dispatchCount.store(0, std::memory_order_relaxed);
    g_solverBypassCount.store(0, std::memory_order_relaxed);
    g_swingCallbackCv.notify_all();
}
#endif

} // namespace GakuLoader::SwingPhysics

namespace GakuLoader::SwingPolicy {

namespace {

constexpr uint32_t kAllPolicyFlags =
    GAKU_SWING_POLICY_FLAG_INTERPOLATE | GAKU_SWING_POLICY_FLAG_WARM_ON_SEEK;
constexpr uint32_t kAllAcquireFlags =
    GAKU_SWING_POLICY_ACQUIRE_EXCLUSIVE | GAKU_SWING_POLICY_ACQUIRE_FORCE_PREEMPT;
constexpr uint32_t kAllCapabilityFlags =
    GAKU_SWING_POLICY_CAP_FIXED_HZ |
    GAKU_SWING_POLICY_CAP_INTERPOLATE |
    GAKU_SWING_POLICY_CAP_CONTINUOUS |
    GAKU_SWING_POLICY_CAP_WARM_ON_SEEK |
    GAKU_SWING_POLICY_CAP_SLOT_SCOPING |
    GAKU_SWING_POLICY_CAP_BINDING_REPAIR;

struct StoredSlot {
    const void* listKey{nullptr};
    uint32_t bindingKind{GAKU_SWING_BINDING_NONE};
    std::vector<uint8_t> bindingBytes;
};

struct PolicyLease {
    uint64_t leaseId{0};
    void* owner{nullptr};
    std::string ownerId;
    uint32_t scope{GAKU_SWING_POLICY_SCOPE_GLOBAL};
    bool exclusive{false};
    uint32_t state{GAKU_SWING_LEASE_ACTIVE};
    bool hasSubmitted{false};
    uint64_t submitOrder{0};
    uint32_t mode{GAKU_SWING_POLICY_MODE_DEFAULT};
    uint32_t targetHz{0};
    uint32_t policyFlags{0};
    uint32_t warmSteps{0};
    uint64_t lastSubmittedSeek{0};
    std::vector<StoredSlot> slots;
};

struct PolicyProvider {
    bool active{false};
    uint64_t registrationId{0};
    void* owner{nullptr};
    std::string providerId;
    void* userData{nullptr};
    uint32_t capabilityMask{0};
    void (GAKU_CALL *onPolicyUpdated)(void* userData, const GakuSwingEffectivePolicyV1* effective){nullptr};
    GakuStatus (GAKU_CALL *readStats)(void* userData, GakuSwingRuntimeStatsV1* outStats){nullptr};
};

struct EffectiveState {
    uint64_t policyRevision{1};
    uint32_t mode{GAKU_SWING_POLICY_MODE_DEFAULT};
    uint32_t targetHz{0};
    uint32_t policyFlags{0};
    uint32_t warmSteps{0};
    uint64_t seekGeneration{0};
    bool hasActiveLease{false};
    uint64_t activeExclusiveLeaseId{0};
    std::string activeOwnerId;
    uint32_t activeLeaseCount{0};
    std::vector<StoredSlot> slots;
};

std::mutex g_policyMutex;
std::condition_variable g_policyCallbackCv;
PolicyProvider g_provider{};
std::vector<PolicyLease> g_leases;
std::vector<void*> g_policyRetiredOwners;
std::vector<std::pair<void*, std::thread::id>> g_policyActiveCallbacks;
EffectiveState g_effective{};
GakuSwingRuntimeStatsV1 g_cachedStats{};
bool g_hasCachedStats{false};
bool g_pendingMainPush{false};
uint64_t g_nextPolicyId{1};
uint64_t g_submitSeq{1};

#if defined(GAKULOADER_TEST_SEAMS)
bool (*g_mainThreadCheckTest)(){nullptr};
#endif

bool OnMainThread() noexcept {
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_mainThreadCheckTest) return g_mainThreadCheckTest();
#endif
    return IsOnMainThread();
}

bool IsOwnerRetiredLocked(void* owner) noexcept {
    return std::find(g_policyRetiredOwners.begin(), g_policyRetiredOwners.end(), owner) != g_policyRetiredOwners.end();
}

bool CheckOwnerActivePreLock(void* owner) noexcept {
    return owner && IsOwnerAccepting(owner);
}

bool CheckOwnerActiveLocked(void* owner) noexcept {
    return owner && !IsShuttingDown() && !IsOwnerRetiredLocked(owner);
}

void WaitForForeignCallbacksLocked(std::unique_lock<std::mutex>& lock, void* owner) {
    const auto tid = std::this_thread::get_id();
    g_policyCallbackCv.wait(lock, [owner, tid] {
        for (const auto& entry : g_policyActiveCallbacks) {
            if (entry.first == owner && entry.second != tid) return false;
        }
        return true;
    });
}

void CopyFixedLabel(char (&dst)[64], const std::string& src) noexcept {
    std::memset(dst, 0, sizeof(dst));
    if (src.empty()) return;
    const size_t n = (std::min)(src.size(), sizeof(dst) - 1);
    std::memcpy(dst, src.data(), n);
}

std::string SafePolicyLabel(void* owner, const char* requested, const char* prefix) {
    if (requested && requested[0]) {
        size_t len = 0;
        while (len < 63 && requested[len]) ++len;
        return std::string(requested, len);
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%s:%p", prefix, owner);
    return std::string(buf);
}

void RecomputeEffectiveLocked(bool bumpSeekOnTransition) {
    const PolicyLease* exclusive = nullptr;
    for (const auto& lease : g_leases) {
        if (lease.exclusive && lease.state != GAKU_SWING_LEASE_REVOKED) {
            exclusive = &lease;
            break;
        }
    }

    const uint64_t prevRev = g_effective.policyRevision;
    const uint64_t prevSeek = g_effective.seekGeneration;
    EffectiveState next{};
    next.policyRevision = prevRev + 1;
    next.seekGeneration = prevSeek + (bumpSeekOnTransition ? 1u : 0u);

    if (exclusive && exclusive->hasSubmitted) {
        for (auto& lease : g_leases) {
            if (!lease.exclusive && lease.state != GAKU_SWING_LEASE_REVOKED) {
                lease.state = GAKU_SWING_LEASE_OVERRIDDEN;
            }
        }
        next.mode = exclusive->mode;
        next.targetHz = exclusive->targetHz;
        next.policyFlags = exclusive->policyFlags;
        next.warmSteps = exclusive->warmSteps;
        next.hasActiveLease = true;
        next.activeExclusiveLeaseId = exclusive->leaseId;
        next.activeOwnerId = exclusive->ownerId;
        next.activeLeaseCount = 1u;
        next.slots = exclusive->slots;
    } else {
        const PolicyLease* governing = nullptr;
        uint32_t activeCount = 0;
        for (auto& lease : g_leases) {
            if (lease.state == GAKU_SWING_LEASE_REVOKED) continue;
            if (!lease.exclusive) {
                lease.state = GAKU_SWING_LEASE_ACTIVE;
            }
            if (!lease.hasSubmitted) continue;
            ++activeCount;
            if (!governing || lease.submitOrder > governing->submitOrder) {
                governing = &lease;
            }
            if (lease.scope == GAKU_SWING_POLICY_SCOPE_SLOTS) {
                for (const auto& s : lease.slots) {
                    if (next.slots.size() < GAKU_SWING_POLICY_MAX_SLOTS) {
                        next.slots.push_back(s);
                    }
                }
            }
        }
        if (governing) {
            next.mode = governing->mode;
            next.targetHz = governing->targetHz;
            next.policyFlags = governing->policyFlags;
            next.warmSteps = governing->warmSteps;
            next.hasActiveLease = true;
            next.activeOwnerId = governing->ownerId;
            next.activeLeaseCount = activeCount;
            if (governing->scope == GAKU_SWING_POLICY_SCOPE_GLOBAL) {
                // Most recent global non-exclusive lease governs globally unless slot leases exist;
                // if slot leases exist alongside global, slot list stays merged while mode/hz apply.
            }
        }
    }

    g_effective = std::move(next);
}

void BuildCallbackPayload(
    const EffectiveState& eff,
    GakuSwingEffectivePolicyV1& outHeader,
    std::vector<GakuSwingSlotTargetV1>& outSlots) {
    outSlots.clear();
    outSlots.reserve(eff.slots.size());
    for (const auto& s : eff.slots) {
        GakuSwingSlotTargetV1 item{};
        item.abiVersion = GAKU_SWING_POLICY_VERSION;
        item.structSize = sizeof(GakuSwingSlotTargetV1);
        item.listKey = s.listKey;
        item.bindingData = s.bindingBytes.empty() ? nullptr : s.bindingBytes.data();
        item.bindingSize = static_cast<uint32_t>(s.bindingBytes.size());
        item.bindingKind = s.bindingKind;
        outSlots.push_back(item);
    }
    outHeader = {};
    outHeader.abiVersion = GAKU_SWING_POLICY_VERSION;
    outHeader.structSize = sizeof(GakuSwingEffectivePolicyV1);
    outHeader.policyRevision = eff.policyRevision;
    outHeader.mode = eff.mode;
    outHeader.targetHz = eff.targetHz;
    outHeader.policyFlags = eff.policyFlags;
    outHeader.warmSteps = eff.warmSteps;
    outHeader.seekGeneration = eff.seekGeneration;
    outHeader.slots = outSlots.empty() ? nullptr : outSlots.data();
    outHeader.slotCount = static_cast<uint32_t>(outSlots.size());
    outHeader.hasActiveLease = eff.hasActiveLease ? 1u : 0u;
}

void PushEffectiveToProvider() noexcept {
    void* provOwner = nullptr;
    std::string provId;
    void* userData = nullptr;
    void (GAKU_CALL *cb)(void*, const GakuSwingEffectivePolicyV1*) = nullptr;
    EffectiveState effCopy;
    const auto tid = std::this_thread::get_id();

    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (IsShuttingDown() || !g_provider.active || !g_provider.onPolicyUpdated ||
            IsOwnerRetiredLocked(g_provider.owner)) {
            g_pendingMainPush = false;
            return;
        }
        if (!OnMainThread()) {
            g_pendingMainPush = true;
            return;
        }
        g_pendingMainPush = false;
        provOwner = g_provider.owner;
        provId = g_provider.providerId;
        userData = g_provider.userData;
        cb = g_provider.onPolicyUpdated;
        effCopy = g_effective;
        g_policyActiveCallbacks.emplace_back(provOwner, tid);
    }

    std::vector<GakuSwingSlotTargetV1> slotBuf;
    GakuSwingEffectivePolicyV1 header{};
    BuildCallbackPayload(effCopy, header, slotBuf);
    try {
        cb(userData, &header);
    } catch (...) {
        LogError("[SwingPolicy] provider '%s' threw in onPolicyUpdated", provId.c_str());
    }

    std::lock_guard<std::mutex> lock(g_policyMutex);
    for (auto it = g_policyActiveCallbacks.begin(); it != g_policyActiveCallbacks.end(); ++it) {
        if (it->first == provOwner && it->second == tid) {
            g_policyActiveCallbacks.erase(it);
            break;
        }
    }
    g_policyCallbackCv.notify_all();
}

void FlushDeferredPolicyTask(void*) noexcept {
    PushEffectiveToProvider();
}

void NotifyOrDeferPolicyPush(bool wasOnMain) noexcept {
    if (wasOnMain) {
        PushEffectiveToProvider();
    } else {
        {
            std::lock_guard<std::mutex> lock(g_policyMutex);
            g_pendingMainPush = true;
        }
        EnqueueHostMainTask(&FlushDeferredPolicyTask, nullptr);
    }
}

GakuStatus GAKU_CALL PolRegisterProvider(
    void* owner,
    const GakuSwingPolicyProviderCallbacksV1* callbacks,
    uint64_t* outRegistrationId) {
    if (!owner || !callbacks || !outRegistrationId) return GAKU_E_INVALID_ARGUMENT;
    if (callbacks->abiVersion != GAKU_SWING_POLICY_VERSION) return GAKU_E_VERSION;
    if (callbacks->structSize < sizeof(GakuSwingPolicyProviderCallbacksV1)) return GAKU_E_SIZE;
    if (callbacks->flags != 0u || (callbacks->capabilityMask & ~kAllCapabilityFlags) != 0u) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if (!callbacks->onPolicyUpdated && !callbacks->readStats) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    uint64_t regId = 0;
    std::string providerLabel;
    bool hasOnPolicy = false;
    const bool onMain = OnMainThread();
    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        if (g_provider.active) return GAKU_E_CONFLICT;
        regId = g_nextPolicyId++;
        g_provider.active = true;
        g_provider.registrationId = regId;
        g_provider.owner = owner;
        providerLabel = SafePolicyLabel(owner, callbacks->providerId, "provider");
        g_provider.providerId = providerLabel;
        g_provider.userData = callbacks->userData;
        g_provider.capabilityMask = callbacks->capabilityMask;
        g_provider.onPolicyUpdated = callbacks->onPolicyUpdated;
        g_provider.readStats = callbacks->readStats;
        g_hasCachedStats = false;
        g_cachedStats = {};
        hasOnPolicy = (callbacks->onPolicyUpdated != nullptr);
    }
    *outRegistrationId = regId;
    LogInfo("[SwingPolicy] registered provider '%s' (reg=%llu)",
        providerLabel.c_str(), static_cast<unsigned long long>(regId));
    if (hasOnPolicy) {
        NotifyOrDeferPolicyPush(onMain);
    }
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolUnregisterProvider(void* owner, uint64_t registrationId) {
    if (!owner || registrationId == 0) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::unique_lock<std::mutex> lock(g_policyMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    if (!g_provider.active || g_provider.owner != owner || g_provider.registrationId != registrationId) {
        return GAKU_E_UNAVAILABLE;
    }
    g_provider = {};
    g_hasCachedStats = false;
    g_cachedStats = {};
    g_pendingMainPush = false;
    WaitForForeignCallbacksLocked(lock, owner);
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolQueryEffectivePolicy(
    void* owner,
    GakuSwingEffectivePolicyV1* outEffective,
    GakuSwingSlotTargetV1* outSlots,
    uint32_t slotCapacity,
    uint32_t* outRequiredSlots,
    void* bindingBuffer,
    uint32_t bindingBufferCapacity,
    uint32_t* outRequiredBindingBytes) {
    if (!owner || !outEffective) return GAKU_E_INVALID_ARGUMENT;
    if (outEffective->abiVersion != 0 && outEffective->abiVersion != GAKU_SWING_POLICY_VERSION) {
        return GAKU_E_VERSION;
    }
    if (outEffective->structSize != 0 && outEffective->structSize < sizeof(GakuSwingEffectivePolicyV1)) {
        return GAKU_E_SIZE;
    }
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    EffectiveState effCopy;
    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        effCopy = g_effective;
    }

    const uint32_t reqSlots = static_cast<uint32_t>(effCopy.slots.size());
    uint32_t reqBytes = 0;
    for (const auto& s : effCopy.slots) {
        reqBytes += static_cast<uint32_t>(s.bindingBytes.size());
    }
    if (outRequiredSlots) *outRequiredSlots = reqSlots;
    if (outRequiredBindingBytes) *outRequiredBindingBytes = reqBytes;

    outEffective->abiVersion = GAKU_SWING_POLICY_VERSION;
    outEffective->structSize = sizeof(GakuSwingEffectivePolicyV1);
    outEffective->policyRevision = effCopy.policyRevision;
    outEffective->mode = effCopy.mode;
    outEffective->targetHz = effCopy.targetHz;
    outEffective->policyFlags = effCopy.policyFlags;
    outEffective->warmSteps = effCopy.warmSteps;
    outEffective->seekGeneration = effCopy.seekGeneration;
    outEffective->slotCount = reqSlots;
    outEffective->hasActiveLease = effCopy.hasActiveLease ? 1u : 0u;

    if (reqSlots > 0 && (!outSlots || slotCapacity < reqSlots)) {
        outEffective->slots = nullptr;
        return GAKU_E_SIZE;
    }
    if (reqBytes > 0 && bindingBuffer && bindingBufferCapacity < reqBytes) {
        outEffective->slots = nullptr;
        return GAKU_E_SIZE;
    }

    uint32_t byteOffset = 0;
    auto* dstBytes = static_cast<uint8_t*>(bindingBuffer);
    for (uint32_t i = 0; i < reqSlots; ++i) {
        const auto& src = effCopy.slots[i];
        GakuSwingSlotTargetV1 slot{};
        slot.abiVersion = GAKU_SWING_POLICY_VERSION;
        slot.structSize = sizeof(GakuSwingSlotTargetV1);
        slot.listKey = src.listKey;
        slot.bindingKind = src.bindingKind;
        if (!src.bindingBytes.empty() && dstBytes) {
            std::memcpy(dstBytes + byteOffset, src.bindingBytes.data(), src.bindingBytes.size());
            slot.bindingData = dstBytes + byteOffset;
            slot.bindingSize = static_cast<uint32_t>(src.bindingBytes.size());
            byteOffset += slot.bindingSize;
        } else {
            slot.bindingData = nullptr;
            slot.bindingSize = 0u;
        }
        outSlots[i] = slot;
    }
    outEffective->slots = (reqSlots > 0) ? outSlots : nullptr;
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolPublishStats(
    void* owner,
    uint64_t registrationId,
    const GakuSwingRuntimeStatsV1* stats) {
    if (!owner || registrationId == 0 || !stats) return GAKU_E_INVALID_ARGUMENT;
    if (stats->abiVersion != GAKU_SWING_POLICY_VERSION) return GAKU_E_VERSION;
    if (stats->structSize < sizeof(GakuSwingRuntimeStatsV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_policyMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    if (!g_provider.active || g_provider.owner != owner || g_provider.registrationId != registrationId) {
        return GAKU_E_UNAVAILABLE;
    }
    g_cachedStats = *stats;
    g_cachedStats.abiVersion = GAKU_SWING_POLICY_VERSION;
    g_cachedStats.structSize = sizeof(GakuSwingRuntimeStatsV1);
    g_hasCachedStats = true;
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolAcquireLease(
    void* owner,
    const char* ownerId,
    uint32_t scope,
    uint32_t acquireFlags,
    uint64_t* outLeaseId,
    uint32_t* outLeaseState) {
    if (!owner || !outLeaseId || !outLeaseState) return GAKU_E_INVALID_ARGUMENT;
    *outLeaseId = 0;
    *outLeaseState = GAKU_SWING_LEASE_NONE;
    if (scope > GAKU_SWING_POLICY_SCOPE_SLOTS || (acquireFlags & ~kAllAcquireFlags) != 0u) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    if (!OnMainThread()) return GAKU_E_UNAVAILABLE;

    bool shouldPush = false;
    uint64_t createdId = 0;
    uint32_t createdState = GAKU_SWING_LEASE_ACTIVE;
    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        const bool wantExclusive = (acquireFlags & GAKU_SWING_POLICY_ACQUIRE_EXCLUSIVE) != 0u;
        const bool wantPreempt = (acquireFlags & GAKU_SWING_POLICY_ACQUIRE_FORCE_PREEMPT) != 0u;

        bool hasExclusive = false;
        size_t exclusiveIdx = 0;
        bool hasNonExclusiveGlobal = false;
        for (size_t i = 0; i < g_leases.size(); ++i) {
            const auto& l = g_leases[i];
            if (l.state == GAKU_SWING_LEASE_REVOKED) continue;
            if (l.exclusive) {
                hasExclusive = true;
                exclusiveIdx = i;
            } else if (l.scope == GAKU_SWING_POLICY_SCOPE_GLOBAL) {
                hasNonExclusiveGlobal = true;
            }
        }

        if (wantExclusive) {
            if (hasExclusive) {
                if (!wantPreempt) return GAKU_E_CONFLICT;
                const bool oldHadSubmitted = g_leases[exclusiveIdx].hasSubmitted;
                g_leases.erase(g_leases.begin() + static_cast<ptrdiff_t>(exclusiveIdx));
                if (oldHadSubmitted) {
                    RecomputeEffectiveLocked(true);
                    shouldPush = true;
                }
            }
        } else {
            if (scope == GAKU_SWING_POLICY_SCOPE_GLOBAL && hasNonExclusiveGlobal) {
                return GAKU_E_CONFLICT;
            }
            if (hasExclusive) {
                createdState = GAKU_SWING_LEASE_OVERRIDDEN;
            }
        }

        createdId = g_nextPolicyId++;
        PolicyLease lease{};
        lease.leaseId = createdId;
        lease.owner = owner;
        lease.ownerId = SafePolicyLabel(owner, ownerId, "consumer");
        lease.scope = scope;
        lease.exclusive = wantExclusive;
        lease.state = createdState;
        g_leases.push_back(std::move(lease));
    }

    *outLeaseId = createdId;
    *outLeaseState = createdState;
    LogInfo("[SwingPolicy] lease acquired '%s' id=%llu scope=%u flags=0x%x state=%u",
            SafePolicyLabel(owner, ownerId, "consumer").c_str(),
            static_cast<unsigned long long>(createdId),
            static_cast<unsigned>(scope),
            static_cast<unsigned>(acquireFlags),
            static_cast<unsigned>(createdState));
    if (shouldPush) {
        PushEffectiveToProvider();
    }
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolSubmitPolicy(
    void* owner,
    uint64_t leaseId,
    const GakuSwingPolicyRequestV1* request) {
    if (!owner || leaseId == 0 || !request) return GAKU_E_INVALID_ARGUMENT;
    if (request->abiVersion != GAKU_SWING_POLICY_VERSION) return GAKU_E_VERSION;
    if (request->structSize < sizeof(GakuSwingPolicyRequestV1)) return GAKU_E_SIZE;
    if (request->reserved != 0u ||
        request->mode > GAKU_SWING_POLICY_MODE_NATIVE ||
        (request->policyFlags & ~kAllPolicyFlags) != 0u) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if (request->targetHz != 0u &&
        (request->targetHz < GAKU_SWING_POLICY_MIN_HZ || request->targetHz > GAKU_SWING_POLICY_MAX_HZ)) {
        return GAKU_E_INVALID_ARGUMENT;
    }
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    if (!OnMainThread()) return GAKU_E_UNAVAILABLE;

    std::vector<StoredSlot> validatedSlots;
    bool needPush = false;
    uint32_t submitMode = 0;
    uint32_t submitHz = 0;
    uint32_t submitFlags = 0;
    uint32_t submitSlots = 0;
    uint64_t submitSeek = 0;
    std::string submitOwner;
    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;

        PolicyLease* targetLease = nullptr;
        for (auto& l : g_leases) {
            if (l.leaseId == leaseId && l.owner == owner && l.state != GAKU_SWING_LEASE_REVOKED) {
                targetLease = &l;
                break;
            }
        }
        if (!targetLease) return GAKU_E_UNAVAILABLE;

        if (targetLease->scope == GAKU_SWING_POLICY_SCOPE_GLOBAL) {
            if (request->slotCount != 0u) return GAKU_E_INVALID_ARGUMENT;
        } else {
            if (request->slotCount == 0u || request->slotCount > GAKU_SWING_POLICY_MAX_SLOTS || !request->slots) {
                return GAKU_E_INVALID_ARGUMENT;
            }
            validatedSlots.reserve(request->slotCount);
            for (uint32_t i = 0; i < request->slotCount; ++i) {
                const auto& inSlot = request->slots[i];
                if (inSlot.abiVersion != GAKU_SWING_POLICY_VERSION) return GAKU_E_VERSION;
                if (inSlot.structSize < sizeof(GakuSwingSlotTargetV1)) return GAKU_E_SIZE;
                if (!inSlot.listKey) return GAKU_E_INVALID_ARGUMENT;
                if (inSlot.bindingData) {
                    if (inSlot.bindingSize == 0u || inSlot.bindingSize > GAKU_SWING_POLICY_MAX_BINDING_BYTES) {
                        return GAKU_E_INVALID_ARGUMENT;
                    }
                } else if (inSlot.bindingSize != 0u) {
                    return GAKU_E_INVALID_ARGUMENT;
                }
                for (const auto& seen : validatedSlots) {
                    if (seen.listKey == inSlot.listKey) return GAKU_E_INVALID_ARGUMENT;
                }
                if (!targetLease->exclusive) {
                    for (const auto& other : g_leases) {
                        if (other.leaseId == leaseId || other.exclusive || !other.hasSubmitted ||
                            other.scope != GAKU_SWING_POLICY_SCOPE_SLOTS) {
                            continue;
                        }
                        for (const auto& os : other.slots) {
                            if (os.listKey == inSlot.listKey) return GAKU_E_CONFLICT;
                        }
                    }
                }
                StoredSlot stored{};
                stored.listKey = inSlot.listKey;
                stored.bindingKind = inSlot.bindingKind;
                if (inSlot.bindingData && inSlot.bindingSize > 0) {
                    const auto* bytes = static_cast<const uint8_t*>(inSlot.bindingData);
                    stored.bindingBytes.assign(bytes, bytes + inSlot.bindingSize);
                }
                validatedSlots.push_back(std::move(stored));
            }
        }

        const bool firstSubmit = !targetLease->hasSubmitted;
        const bool seekAdvanced = (!firstSubmit && request->seekGeneration > targetLease->lastSubmittedSeek) ||
                                  (firstSubmit && request->seekGeneration > 0);
        targetLease->hasSubmitted = true;
        targetLease->submitOrder = g_submitSeq++;
        targetLease->mode = request->mode;
        targetLease->targetHz = request->targetHz;
        targetLease->policyFlags = request->policyFlags;
        targetLease->warmSteps = request->warmSteps;
        targetLease->lastSubmittedSeek = request->seekGeneration;
        targetLease->slots = std::move(validatedSlots);
        submitOwner = targetLease->ownerId;
        submitMode = targetLease->mode;
        submitHz = targetLease->targetHz;
        submitFlags = targetLease->policyFlags;
        submitSlots = static_cast<uint32_t>(targetLease->slots.size());
        submitSeek = targetLease->lastSubmittedSeek;

        if (targetLease->state == GAKU_SWING_LEASE_ACTIVE || targetLease->exclusive) {
            RecomputeEffectiveLocked(firstSubmit || seekAdvanced);
            needPush = true;
        }
    }

    LogInfo("[SwingPolicy] lease submit '%s' id=%llu mode=%u hz=%u flags=0x%x slots=%u seek=%llu push=%d",
            submitOwner.c_str(),
            static_cast<unsigned long long>(leaseId),
            static_cast<unsigned>(submitMode),
            static_cast<unsigned>(submitHz),
            static_cast<unsigned>(submitFlags),
            static_cast<unsigned>(submitSlots),
            static_cast<unsigned long long>(submitSeek),
            needPush ? 1 : 0);
    if (needPush) {
        PushEffectiveToProvider();
    }
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolGetLeaseState(void* owner, uint64_t leaseId, uint32_t* outLeaseState) {
    if (!owner || leaseId == 0 || !outLeaseState) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    std::lock_guard<std::mutex> lock(g_policyMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
    for (const auto& l : g_leases) {
        if (l.leaseId == leaseId && l.owner == owner) {
            *outLeaseState = l.state;
            return GAKU_OK;
        }
    }
    *outLeaseState = GAKU_SWING_LEASE_REVOKED;
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolReleaseLease(void* owner, uint64_t leaseId) {
    if (!owner || leaseId == 0) return GAKU_E_INVALID_ARGUMENT;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;
    if (!OnMainThread()) return GAKU_E_UNAVAILABLE;

    bool needPush = false;
    std::string releasedOwner;
    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        for (auto it = g_leases.begin(); it != g_leases.end(); ++it) {
            if (it->leaseId == leaseId && it->owner == owner) {
                const bool affected = it->hasSubmitted || it->exclusive;
                releasedOwner = it->ownerId;
                g_leases.erase(it);
                if (affected) {
                    RecomputeEffectiveLocked(true);
                    needPush = true;
                }
                goto found;
            }
        }
        return GAKU_E_UNAVAILABLE;
    }
found:
    LogInfo("[SwingPolicy] lease released '%s' id=%llu push=%d",
            releasedOwner.c_str(),
            static_cast<unsigned long long>(leaseId),
            needPush ? 1 : 0);
    if (needPush) {
        PushEffectiveToProvider();
    }
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolGetSnapshot(
    void* owner,
    uint32_t outputSize,
    GakuSwingPolicySnapshotV1* outSnapshot) {
    if (!owner || !outSnapshot) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuSwingPolicySnapshotV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    std::lock_guard<std::mutex> lock(g_policyMutex);
    if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;

    GakuSwingPolicySnapshotV1 snap{};
    snap.abiVersion = GAKU_SWING_POLICY_VERSION;
    snap.structSize = sizeof(GakuSwingPolicySnapshotV1);
    snap.policyRevision = g_effective.policyRevision;
    snap.providerAvailable = g_provider.active ? 1u : 0u;
    snap.providerCapabilityMask = g_provider.active ? g_provider.capabilityMask : 0u;
    snap.activeLeaseCount = g_effective.activeLeaseCount;
    snap.effectiveMode = g_effective.mode;
    snap.effectiveHz = g_effective.targetHz;
    snap.effectiveFlags = g_effective.policyFlags;
    snap.activeExclusiveLeaseId = g_effective.activeExclusiveLeaseId;
    snap.effectiveSeekGeneration = g_effective.seekGeneration;
    if (g_provider.active) CopyFixedLabel(snap.providerId, g_provider.providerId);
    CopyFixedLabel(snap.activeOwnerId, g_effective.activeOwnerId);
    *outSnapshot = snap;
    return GAKU_OK;
}

GakuStatus GAKU_CALL PolGetRuntimeStats(
    void* owner,
    uint32_t outputSize,
    GakuSwingRuntimeStatsV1* outStats) {
    if (!owner || !outStats) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuSwingRuntimeStatsV1)) return GAKU_E_SIZE;
    if (!CheckOwnerActivePreLock(owner)) return GAKU_E_SHUTTING_DOWN;

    void* provOwner = nullptr;
    std::string provId;
    void* userData = nullptr;
    GakuStatus (GAKU_CALL *readCb)(void*, GakuSwingRuntimeStatsV1*) = nullptr;
    GakuSwingRuntimeStatsV1 cached{};
    bool hasCached = false;
    const auto tid = std::this_thread::get_id();

    {
        std::lock_guard<std::mutex> lock(g_policyMutex);
        if (!CheckOwnerActiveLocked(owner)) return GAKU_E_SHUTTING_DOWN;
        if (!g_provider.active) return GAKU_E_UNAVAILABLE;
        if (g_provider.readStats && !IsOwnerRetiredLocked(g_provider.owner)) {
            provOwner = g_provider.owner;
            provId = g_provider.providerId;
            userData = g_provider.userData;
            readCb = g_provider.readStats;
            g_policyActiveCallbacks.emplace_back(provOwner, tid);
        }
        cached = g_cachedStats;
        hasCached = g_hasCachedStats;
    }

    if (readCb) {
        GakuSwingRuntimeStatsV1 pulled{};
        pulled.abiVersion = GAKU_SWING_POLICY_VERSION;
        pulled.structSize = sizeof(GakuSwingRuntimeStatsV1);
        GakuStatus st = GAKU_E_INTERNAL;
        try {
            st = readCb(userData, &pulled);
        } catch (...) {
            LogError("[SwingPolicy] provider '%s' threw in readStats", provId.c_str());
        }
        {
            std::lock_guard<std::mutex> lock(g_policyMutex);
            for (auto it = g_policyActiveCallbacks.begin(); it != g_policyActiveCallbacks.end(); ++it) {
                if (it->first == provOwner && it->second == tid) {
                    g_policyActiveCallbacks.erase(it);
                    break;
                }
            }
            g_policyCallbackCv.notify_all();
        }
        if (st == GAKU_OK) {
            pulled.abiVersion = GAKU_SWING_POLICY_VERSION;
            pulled.structSize = sizeof(GakuSwingRuntimeStatsV1);
            *outStats = pulled;
            return GAKU_OK;
        }
        if (!hasCached) return st;
    }

    if (hasCached) {
        *outStats = cached;
        return GAKU_OK;
    }
    GakuSwingRuntimeStatsV1 zero{};
    zero.abiVersion = GAKU_SWING_POLICY_VERSION;
    zero.structSize = sizeof(GakuSwingRuntimeStatsV1);
    *outStats = zero;
    return GAKU_OK;
}

} // namespace

GakuStatus GetService(void* owner, uint32_t version, uint32_t size, void* output) {
    if (!owner || !output) return GAKU_E_INVALID_ARGUMENT;
    if (version != GAKU_SWING_POLICY_VERSION) return GAKU_E_VERSION;
    const GakuSwingPolicyServiceV1 table{
        GAKU_SWING_POLICY_VERSION,
        sizeof(GakuSwingPolicyServiceV1),
        owner,
        PolRegisterProvider,
        PolUnregisterProvider,
        PolQueryEffectivePolicy,
        PolPublishStats,
        PolAcquireLease,
        PolSubmitPolicy,
        PolGetLeaseState,
        PolReleaseLease,
        PolGetSnapshot,
        PolGetRuntimeStats,
    };
    return CopyServiceTable(&table, sizeof(table), version, size, output);
}

void RetireOwner(void* owner, const char*) {
    if (!owner) return;
    bool needPush = false;
    bool onMain = false;
    {
        std::unique_lock<std::mutex> lock(g_policyMutex);
        if (!IsOwnerRetiredLocked(owner)) {
            g_policyRetiredOwners.push_back(owner);
        }
        if (g_provider.active && g_provider.owner == owner) {
            g_provider = {};
            g_hasCachedStats = false;
            g_cachedStats = {};
            g_pendingMainPush = false;
        }
        const size_t before = g_leases.size();
        bool anySubmitted = false;
        for (const auto& l : g_leases) {
            if (l.owner == owner && (l.hasSubmitted || l.exclusive)) {
                anySubmitted = true;
            }
        }
        std::erase_if(g_leases, [owner](const PolicyLease& l) { return l.owner == owner; });
        if (g_leases.size() != before && anySubmitted) {
            RecomputeEffectiveLocked(true);
            needPush = g_provider.active && g_provider.onPolicyUpdated != nullptr;
            onMain = OnMainThread();
        }
        WaitForForeignCallbacksLocked(lock, owner);
    }
    if (needPush) {
        NotifyOrDeferPolicyPush(onMain);
    }
}

void Shutdown() {
    std::lock_guard<std::mutex> lock(g_policyMutex);
    g_provider = {};
    g_leases.clear();
    g_policyRetiredOwners.clear();
    g_policyActiveCallbacks.clear();
    g_effective = {};
    g_cachedStats = {};
    g_hasCachedStats = false;
    g_pendingMainPush = false;
    g_policyCallbackCv.notify_all();
}

#if defined(GAKULOADER_TEST_SEAMS)
void BindMainThreadCheckForTest(bool (*fn)()) noexcept {
    std::lock_guard<std::mutex> lock(g_policyMutex);
    g_mainThreadCheckTest = fn;
}

void ResetForTest() noexcept {
    std::lock_guard<std::mutex> lock(g_policyMutex);
    g_provider = {};
    g_leases.clear();
    g_policyRetiredOwners.clear();
    g_policyActiveCallbacks.clear();
    g_effective = {};
    g_cachedStats = {};
    g_hasCachedStats = false;
    g_pendingMainPush = false;
    g_nextPolicyId = 1;
    g_submitSeq = 1;
    g_mainThreadCheckTest = nullptr;
    g_policyCallbackCv.notify_all();
}
#endif

} // namespace GakuLoader::SwingPolicy
