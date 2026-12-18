// SPDX-License-Identifier: MIT

#include "Host.hpp"
#include "DesktopUi.hpp"
#include "SwingCoordinator.hpp"
#include "GakuSwingPhysics.h"
#include "GakuSwingPolicy.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

// Production PluginHost + SwingCoordinator are linked; no game or UI windows are created.
namespace GakuLoader::DesktopUi {
bool Initialize() { return true; }
void Shutdown() {}
const GakuDesktopUiService* GetService() { return nullptr; }
const GakuDesktopWindowService* GetWindowService() { return nullptr; }
const GakuAppearanceService* GetAppearanceService() { return nullptr; }
GakuStatus SetFileDropTarget(const char*, const GakuFileDropTarget*) { return GAKU_E_UNAVAILABLE; }
GakuStatus PollFileDrop(const char*, uint32_t, GakuFileDropResult*, uint32_t, char*) { return GAKU_E_UNAVAILABLE; }
GakuStatus PeekFileDrag(const char*, uint32_t, GakuFileDragState*, uint32_t, char*) { return GAKU_E_UNAVAILABLE; }
GakuStatus RequestShowPanel(const char*) { return GAKU_E_UNAVAILABLE; }
void ToggleManager() {}
bool WantsTextInput() { return false; }
}
namespace GakuLoader::DesktopDialogs {
GakuFileDialogService ServiceForOwner(void*) { return {}; }
void CancelOwner(void*) {}
}

namespace {

volatile int g_realOrigCalls = 0;
volatile int g_lastSkelTag = 0;
volatile int g_lastStreamTag = 0;
volatile int g_lastExtraTag = 0;

__declspec(noinline) void RealMockProcessAnimation(void* skel, void* stream, void* extra) {
    g_realOrigCalls = g_realOrigCalls + 1;
    g_lastSkelTag = static_cast<int>(reinterpret_cast<uintptr_t>(skel));
    g_lastStreamTag = static_cast<int>(reinterpret_cast<uintptr_t>(stream));
    g_lastExtraTag = static_cast<int>(reinterpret_cast<uintptr_t>(extra));
}

__declspec(noinline) void CallRealMockProcessAnimation(void* skel, void* stream, void* extra) {
    RealMockProcessAnimation(skel, stream, extra);
}

const GakuLoader::LoadedPlugin& FindPlugin(const char* id) {
    for (const auto& p : GakuLoader::GetLoadedPlugins()) {
        if (p.id == id) return p;
    }
    assert(false && "expected fixture plugin not loaded");
    std::abort();
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) {
        std::fputs("usage: swing-coordinator-tests <test-root>\n", stderr);
        return 2;
    }
    const std::filesystem::path root(argv[1]);
    const auto local = root / L"GakuLoader";
    std::filesystem::create_directories(local / L"Configs");

    GakuLoader::DisableHotkeyPollerForTest();
    GakuLoader::Initialize(root, local);
    GakuLoader::ActivatePlugins();
    GakuLoader::NotifyRuntimeReady();
    assert(GakuLoader::BindMainThread(GetCurrentThreadId()));

    const auto& alpha = FindPlugin("paths.alpha");
    const auto& beta = FindPlugin("paths.beta");
    const auto& gamma = FindPlugin("Paths.Alpha");

    // 1. gakuloader.swing-physics: real process-lifetime MinHook detour + two-layer dispatch
    {
        GakuSwingPhysicsServiceV1 swA{}, swB{};
        assert(alpha.host.queryService(alpha.host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            2u, sizeof(swA), &swA) == GAKU_E_VERSION);
        assert(alpha.host.queryService(alpha.host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            GAKU_SWING_PHYSICS_VERSION, sizeof(swA) - 1, &swA) == GAKU_E_SIZE);
        assert(alpha.host.queryService(alpha.host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            GAKU_SWING_PHYSICS_VERSION, sizeof(swA), &swA) == GAKU_OK);
        assert(beta.host.queryService(beta.host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            GAKU_SWING_PHYSICS_VERSION, sizeof(swB), &swB) == GAKU_OK);

        void* const realTarget = reinterpret_cast<void*>(&RealMockProcessAnimation);
        GakuSwingTargetDescV1 desc{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingTargetDescV1),
            realTarget, GAKU_SWING_TARGET_UNKNOWN, 0u
        };
        assert(swA.acquireTarget(swA.context, &desc) == GAKU_OK);
        desc.targetKind = GAKU_SWING_TARGET_MANAGED;
        assert(swB.acquireTarget(swB.context, &desc) == GAKU_OK); // upgraded UNKNOWN -> MANAGED
        desc.targetKind = GAKU_SWING_TARGET_BURST;
        assert(swB.acquireTarget(swB.context, &desc) == GAKU_E_CONFLICT);

        static std::vector<std::string> events;
        static uintptr_t seenCallerBefore = 0;
        static uintptr_t seenCallerSolver = 0;
        static uint32_t seenAfterFlags = 0;
        static bool bypassOrig = false;
        static bool throwInBefore = false;

        GakuSwingPoseInjectorV1 injA{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingPoseInjectorV1),
            "gbb.layer1", nullptr, nullptr, GAKU_SWING_TARGET_MASK_ALL, 0u,
            [](void*, void* tgt, void*, void*, uintptr_t caller, uint32_t flags) {
                assert(tgt == reinterpret_cast<void*>(&RealMockProcessAnimation));
                seenCallerBefore = caller;
                events.push_back("before.A");
                assert((flags & GAKU_SWING_DISPATCH_TARGET_MANAGED) != 0);
                if (throwInBefore) throw 1;
            },
            [](void*, void*, void*, void*, uint32_t flags) {
                seenAfterFlags = flags;
                events.push_back("after.A");
            }
        };
        GakuSwingPoseInjectorV1 injB{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingPoseInjectorV1),
            "aux.layer1", nullptr, realTarget, 0u, 0u,
            [](void*, void*, void*, void*, uintptr_t, uint32_t) { events.push_back("before.B"); },
            [](void*, void*, void*, void*, uint32_t) { events.push_back("after.B"); }
        };
        uint64_t regInjA = 0, regInjB = 0;
        assert(swA.registerPoseInjector(swA.context, &injA, &regInjA) == GAKU_OK && regInjA != 0);
        assert(swB.registerPoseInjector(swB.context, &injB, &regInjB) == GAKU_OK && regInjB != 0);

        GakuSwingSolverV1 wildSolver{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingSolverV1),
            "localify.managed", nullptr, nullptr, GAKU_SWING_TARGET_MASK_MANAGED, 0u,
            [](void*, void*, void*, void*, uintptr_t caller, GakuSwingInvokeOriginalFn invokeOrig, void* origCtx) {
                seenCallerSolver = caller;
                events.push_back("solver.wild");
                if (!bypassOrig) invokeOrig(origCtx);
            }
        };
        uint64_t regWild = 0;
        assert(swB.registerSolver(swB.context, &wildSolver, &regWild) == GAKU_OK && regWild != 0);

        // Normal invocation through real MinHook detour preserving 3 x64 register args (RCX/RDX/R8)
        events.clear();
        CallRealMockProcessAnimation(
            reinterpret_cast<void*>(11), reinterpret_cast<void*>(22), reinterpret_cast<void*>(33));
        assert(g_realOrigCalls == 1 && g_lastSkelTag == 11 && g_lastStreamTag == 22 && g_lastExtraTag == 33);
        assert(seenCallerBefore != 0 && seenCallerBefore == seenCallerSolver);
        assert((seenAfterFlags & GAKU_SWING_DISPATCH_ORIGINAL_INVOKED) != 0);
        assert((events == std::vector<std::string>{"before.A", "before.B", "solver.wild", "after.B", "after.A"}));

        // Solver bypasses original -> LIFO cleanup still runs with ORIGINAL_BYPASSED
        bypassOrig = true;
        events.clear();
        CallRealMockProcessAnimation(
            reinterpret_cast<void*>(44), reinterpret_cast<void*>(55), reinterpret_cast<void*>(66));
        assert(g_realOrigCalls == 1);
        assert((seenAfterFlags & GAKU_SWING_DISPATCH_ORIGINAL_BYPASSED) != 0);
        assert((events == std::vector<std::string>{"before.A", "before.B", "solver.wild", "after.B", "after.A"}));

        // Exception in Layer 1 Before is contained and LIFO After still runs
        throwInBefore = true;
        bypassOrig = false;
        events.clear();
        CallRealMockProcessAnimation(
            reinterpret_cast<void*>(77), reinterpret_cast<void*>(88), reinterpret_cast<void*>(99));
        assert(g_realOrigCalls == 2 && g_lastExtraTag == 99);
        assert((events == std::vector<std::string>{"before.A", "before.B", "solver.wild", "after.B", "after.A"}));
        throwInBefore = false;

        GakuSwingPhysicsSnapshotV1 snap{};
        assert(swA.getSnapshot(swA.context, sizeof(snap), &snap) == GAKU_OK);
        assert(snap.acquiredTargetCount == 1 && snap.managedTargetCount == 1);
        assert(snap.poseInjectorCount == 2 && snap.solverCount == 1);
        assert(snap.dispatchCount == 3 && snap.solverBypassCount == 1);

        assert(swA.unregisterPoseInjector(swA.context, regInjA) == GAKU_OK);
        assert(swB.unregisterPoseInjector(swB.context, regInjB) == GAKU_OK);
        assert(swB.unregisterSolver(swB.context, regWild) == GAKU_OK);
        assert(swA.releaseTarget(swA.context, realTarget) == GAKU_OK);
        assert(swB.releaseTarget(swB.context, realTarget) == GAKU_OK);
    }

    // 2. gakuloader.swing-policy: worker-thread provider registration -> main-thread push,
    //    multi-slot merge, exclusive session shadow/restore, owner retirement cleanup
    {
        GakuSwingPolicyServiceV1 polA{}, polB{}, polC{};
        assert(alpha.host.queryService(alpha.host.hostContext, GAKU_SERVICE_SWING_POLICY,
            GAKU_SWING_POLICY_VERSION, sizeof(polA), &polA) == GAKU_OK);
        assert(beta.host.queryService(beta.host.hostContext, GAKU_SERVICE_SWING_POLICY,
            GAKU_SWING_POLICY_VERSION, sizeof(polB), &polB) == GAKU_OK);
        assert(gamma.host.queryService(gamma.host.hostContext, GAKU_SERVICE_SWING_POLICY,
            GAKU_SWING_POLICY_VERSION, sizeof(polC), &polC) == GAKU_OK);

        static DWORD pushThread = 0;
        static uint64_t pushCount = 0;
        static GakuSwingEffectivePolicyV1 lastEff{};
        static std::vector<const void*> lastSlotKeys;
        static std::vector<uint8_t> lastBinding;
        pushThread = 0; pushCount = 0; lastEff = {}; lastSlotKeys.clear(); lastBinding.clear();

        GakuSwingPolicyProviderCallbacksV1 provCb{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingPolicyProviderCallbacksV1),
            "localify.swing-provider", nullptr,
            GAKU_SWING_POLICY_CAP_FIXED_HZ | GAKU_SWING_POLICY_CAP_INTERPOLATE |
            GAKU_SWING_POLICY_CAP_CONTINUOUS | GAKU_SWING_POLICY_CAP_WARM_ON_SEEK |
            GAKU_SWING_POLICY_CAP_SLOT_SCOPING | GAKU_SWING_POLICY_CAP_BINDING_REPAIR,
            0u,
            [](void*, const GakuSwingEffectivePolicyV1* eff) {
                pushThread = GetCurrentThreadId();
                ++pushCount;
                lastEff = *eff;
                lastSlotKeys.clear();
                lastBinding.clear();
                for (uint32_t i = 0; i < eff->slotCount; ++i) {
                    lastSlotKeys.push_back(eff->slots[i].listKey);
                    if (eff->slots[i].bindingData && eff->slots[i].bindingSize > 0) {
                        const auto* bytes = static_cast<const uint8_t*>(eff->slots[i].bindingData);
                        lastBinding.insert(lastBinding.end(), bytes, bytes + eff->slots[i].bindingSize);
                    }
                }
            },
            nullptr
        };

        // Register provider from a simulated onRuntimeReady worker thread -> deferred to main thread
        uint64_t provReg = 0;
        std::thread workerReg([&] {
            assert(polB.registerProvider(polB.context, &provCb, &provReg) == GAKU_OK && provReg != 0);
        });
        workerReg.join();
        assert(pushCount == 0);
        GakuLoader::DispatchMainThreadTasks();
        assert(pushCount == 1 && pushThread == GetCurrentThreadId());

        // Worker thread must be rejected for consumer lease acquisition
        std::thread workerBadLease([&] {
            uint64_t l = 0; uint32_t s = 0;
            assert(polA.acquireLease(polA.context, "stage", GAKU_SWING_POLICY_SCOPE_SLOTS,
                GAKU_SWING_POLICY_ACQUIRE_DEFAULT, &l, &s) == GAKU_E_UNAVAILABLE);
        });
        workerBadLease.join();

        // Two disjoint SLOTS leases merge cleanly; overlapping listKey is rejected
        uint64_t leaseStage = 0, leaseMotion = 0, leaseVideo = 0;
        uint32_t stateStage = 0, stateMotion = 0, stateVideo = 0;
        assert(polA.acquireLease(polA.context, "gakustage", GAKU_SWING_POLICY_SCOPE_SLOTS,
            GAKU_SWING_POLICY_ACQUIRE_DEFAULT, &leaseStage, &stateStage) == GAKU_OK);
        assert(polC.acquireLease(polC.context, "gakumotion", GAKU_SWING_POLICY_SCOPE_SLOTS,
            GAKU_SWING_POLICY_ACQUIRE_DEFAULT, &leaseMotion, &stateMotion) == GAKU_OK);

        const uint8_t bindA[3] = {1, 2, 3};
        const void* key1 = reinterpret_cast<const void*>(0x10001);
        const void* key2 = reinterpret_cast<const void*>(0x10002);
        GakuSwingSlotTargetV1 slot1{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingSlotTargetV1),
            key1, bindA, sizeof(bindA), GAKU_SWING_BINDING_ACTOR_MANAGE_PROPERTY
        };
        GakuSwingSlotTargetV1 slot2{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingSlotTargetV1),
            key2, nullptr, 0u, GAKU_SWING_BINDING_NONE
        };
        GakuSwingPolicyRequestV1 reqA{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingPolicyRequestV1),
            GAKU_SWING_POLICY_MODE_FIXED_HZ, 60u,
            GAKU_SWING_POLICY_FLAG_INTERPOLATE | GAKU_SWING_POLICY_FLAG_WARM_ON_SEEK, 1u, 1u,
            &slot1, 1u, 0u
        };
        assert(polA.submitPolicy(polA.context, leaseStage, &reqA) == GAKU_OK);

        GakuSwingPolicyRequestV1 reqOverlap = reqA;
        assert(polC.submitPolicy(polC.context, leaseMotion, &reqOverlap) == GAKU_E_CONFLICT);
        reqOverlap.slots = &slot2;
        assert(polC.submitPolicy(polC.context, leaseMotion, &reqOverlap) == GAKU_OK);
        assert(lastEff.slotCount == 2 && (lastSlotKeys == std::vector<const void*>{key1, key2}));
        assert((lastBinding == std::vector<uint8_t>{1, 2, 3}));

        // Exclusive VideoExporter lease shadows both, and retiring owner C leaves only Stage on release
        assert(polA.acquireLease(polA.context, "videoexporter", GAKU_SWING_POLICY_SCOPE_GLOBAL,
            GAKU_SWING_POLICY_ACQUIRE_EXCLUSIVE, &leaseVideo, &stateVideo) == GAKU_OK);
        GakuSwingPolicyRequestV1 reqVid{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingPolicyRequestV1),
            GAKU_SWING_POLICY_MODE_AUTO_SMOOTH, 60u, GAKU_SWING_POLICY_FLAG_INTERPOLATE, 4u, 1u,
            nullptr, 0u, 0u
        };
        assert(polA.submitPolicy(polA.context, leaseVideo, &reqVid) == GAKU_OK);
        assert(lastEff.mode == GAKU_SWING_POLICY_MODE_AUTO_SMOOTH && lastEff.slotCount == 0);
        assert(polC.getLeaseState(polC.context, leaseMotion, &stateMotion) == GAKU_OK &&
               stateMotion == GAKU_SWING_LEASE_OVERRIDDEN);

        // Publish stats via push path and read back
        GakuSwingRuntimeStatsV1 pushedStats{};
        pushedStats.abiVersion = GAKU_SWING_POLICY_VERSION;
        pushedStats.structSize = sizeof(GakuSwingRuntimeStatsV1);
        pushedStats.available = 1u;
        pushedStats.smooth = 1u;
        pushedStats.effectiveMode = GAKU_SWING_POLICY_MODE_AUTO_SMOOTH;
        pushedStats.effectiveHz = 60u;
        pushedStats.steps = 777u;
        assert(polB.publishStats(polB.context, provReg, &pushedStats) == GAKU_OK);
        GakuSwingRuntimeStatsV1 readBack{};
        assert(polA.getRuntimeStats(polA.context, sizeof(readBack), &readBack) == GAKU_OK);
        assert(readBack.steps == 777u && readBack.available == 1u);

        // Retire gamma owner while overridden, then release VideoExporter -> only alpha's slot1 survives
        GakuLoader::RetireOwnerForTest(gamma.owner);
        assert(polA.releaseLease(polA.context, leaseVideo) == GAKU_OK);
        assert(lastEff.mode == GAKU_SWING_POLICY_MODE_FIXED_HZ && lastEff.slotCount == 1);
        assert((lastSlotKeys == std::vector<const void*>{key1}));

        // Retire provider owner -> snapshot reflects providerAvailable == 0, stats unavailable
        GakuLoader::RetireOwnerForTest(beta.owner);
        GakuSwingPolicySnapshotV1 psnap{};
        assert(polA.getSnapshot(polA.context, sizeof(psnap), &psnap) == GAKU_OK);
        assert(psnap.providerAvailable == 0u && psnap.activeLeaseCount == 1u);
        assert(polA.getRuntimeStats(polA.context, sizeof(readBack), &readBack) == GAKU_E_UNAVAILABLE);
    }

    GakuLoader::Shutdown();
    std::puts("PASS: real MinHook swing-physics two-layer dispatch + LIFO + bypass + exception containment; "
              "swing-policy worker-thread provider defer, slot merge, conflict detection, exclusive shadow/restore, "
              "stats push, and owner retirement cleanup");
    return 0;
}
