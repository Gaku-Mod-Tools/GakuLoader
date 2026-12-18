// SPDX-License-Identifier: MIT
//
// GakuLoader Public Plugin SDK
// See the applicable MIT license notice.

#ifndef GAKU_SWING_POLICY_H
#define GAKU_SWING_POLICY_H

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

/* Cooperative control-plane policy & telemetry service for swing physics
   solvers (companion to `gakuloader.swing-physics`).

   Architecture:
     - Solver Provider (e.g. Localify SwingPhysicsFix, or a dedicated physics
       plugin) registers callbacks on the Unity main thread and consumes the
       host-arbitrated effective policy snapshot (publishing a lock-free copy
       for Job System worker threads).
     - Policy Consumers (e.g. GakuStage, VideoExporter, GakuMotion) acquire
       scoped leases (global exclusive session override or per-slot
       `dynamicBones` NativeList targets), submit desired stepping/interpolation/
       seek-warm policies, and query runtime diagnostics.

   Thread discipline:
     - `registerProvider` and `unregisterProvider` may be called during
       `onRuntimeReady` or on the Unity main thread.
     - Consumer lease control calls (`acquireLease`, `submitPolicy`,
       `releaseLease`) MUST run on the Unity main thread (else
       `GAKU_E_UNAVAILABLE`).
     - `queryEffectivePolicy`, `publishStats`, `getSnapshot`, and
       `getRuntimeStats` are safe to call from main or diagnostic threads.
     - `onPolicyUpdated` is always invoked on the Unity main thread (deferred
       via main-thread task queue if triggered off-thread). */

#define GAKU_SERVICE_SWING_POLICY "gakuloader.swing-policy"
#define GAKU_SWING_POLICY_VERSION 1u

#define GAKU_SWING_POLICY_MIN_HZ 15u
#define GAKU_SWING_POLICY_MAX_HZ 240u
#define GAKU_SWING_POLICY_MAX_SLOTS 16u
#define GAKU_SWING_POLICY_MAX_BINDING_BYTES 4096u

typedef enum GakuSwingPolicyMode {
    GAKU_SWING_POLICY_MODE_DEFAULT     = 0u, /* Defer to provider's user configuration */
    GAKU_SWING_POLICY_MODE_AUTO_SMOOTH = 1u, /* Frame-rate-independent smooth physics (continuous or fixed+interp) */
    GAKU_SWING_POLICY_MODE_FIXED_HZ    = 2u, /* Fixed-timestep game solver at targetHz (+ optional interpolation) */
    GAKU_SWING_POLICY_MODE_CONTINUOUS  = 3u, /* Continuous substep custom solver (falls back to FIXED_HZ if unsupported) */
    GAKU_SWING_POLICY_MODE_NATIVE      = 4u, /* Bypass solver intervention; passthrough native game behavior */
} GakuSwingPolicyMode;

typedef enum GakuSwingPolicyFlags {
    GAKU_SWING_POLICY_FLAG_NONE         = 0u,
    GAKU_SWING_POLICY_FLAG_INTERPOLATE  = 1u << 0, /* Interpolate output poses on held frames (> targetHz) */
    GAKU_SWING_POLICY_FLAG_WARM_ON_SEEK = 1u << 1, /* Warm up solver state when seekGeneration advances */
} GakuSwingPolicyFlags;

typedef enum GakuSwingPolicyScope {
    GAKU_SWING_POLICY_SCOPE_GLOBAL = 0u, /* Applies globally across all actors (slotCount must be 0) */
    GAKU_SWING_POLICY_SCOPE_SLOTS  = 1u, /* Applies to submitted dynamicBones NativeList slot keys */
} GakuSwingPolicyScope;

typedef enum GakuSwingPolicyAcquireFlags {
    GAKU_SWING_POLICY_ACQUIRE_DEFAULT       = 0u,
    GAKU_SWING_POLICY_ACQUIRE_EXCLUSIVE     = 1u << 0, /* High-priority session override (shadows non-exclusive leases) */
    GAKU_SWING_POLICY_ACQUIRE_FORCE_PREEMPT = 1u << 1, /* Preempt an existing exclusive lease */
} GakuSwingPolicyAcquireFlags;

typedef enum GakuSwingPolicyLeaseState {
    GAKU_SWING_LEASE_NONE       = 0u,
    GAKU_SWING_LEASE_ACTIVE     = 1u, /* Lease is currently governing its scope */
    GAKU_SWING_LEASE_OVERRIDDEN = 2u, /* Valid lease temporarily shadowed by an exclusive lease */
    GAKU_SWING_LEASE_REVOKED    = 3u, /* Released, preempted, or owner retired */
} GakuSwingPolicyLeaseState;

typedef enum GakuSwingPolicyCapabilityFlags {
    GAKU_SWING_POLICY_CAP_NONE           = 0u,
    GAKU_SWING_POLICY_CAP_FIXED_HZ       = 1u << 0, /* Fixed-timestep solving at targetHz */
    GAKU_SWING_POLICY_CAP_INTERPOLATE    = 1u << 1, /* Pose interpolation on non-stepped frames */
    GAKU_SWING_POLICY_CAP_CONTINUOUS     = 1u << 2, /* Custom continuous substep solver */
    GAKU_SWING_POLICY_CAP_WARM_ON_SEEK   = 1u << 3, /* Seek reset & warm-up support */
    GAKU_SWING_POLICY_CAP_SLOT_SCOPING   = 1u << 4, /* Per-slot filtering via dynamicBones NativeList key */
    GAKU_SWING_POLICY_CAP_BINDING_REPAIR = 1u << 5, /* Supports opaque manageProperty binding repair */
} GakuSwingPolicyCapabilityFlags;

typedef enum GakuSwingBindingKind {
    GAKU_SWING_BINDING_NONE                  = 0u,
    GAKU_SWING_BINDING_ACTOR_MANAGE_PROPERTY = 1u, /* Opaque ActorAnimationManageProperty value-type bytes */
} GakuSwingBindingKind;

typedef struct GakuSwingSlotTargetV1 {
    uint32_t abiVersion;     /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize;     /* sizeof(GakuSwingSlotTargetV1) */
    const void* listKey;     /* ActorAnimationSwingJobSkeleton.dynamicBones NativeList header pointer */
    const void* bindingData; /* Optional opaque binding bytes (copied by host); may be NULL */
    uint32_t bindingSize;    /* Byte length of bindingData (0 when bindingData == NULL) */
    uint32_t bindingKind;    /* GakuSwingBindingKind */
} GakuSwingSlotTargetV1;

typedef struct GakuSwingPolicyRequestV1 {
    uint32_t abiVersion;               /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize;               /* sizeof(GakuSwingPolicyRequestV1) */
    uint32_t mode;                     /* GakuSwingPolicyMode */
    uint32_t targetHz;                 /* Fixed step Hz (15..240), or 0 for provider default (60) */
    uint32_t policyFlags;              /* GakuSwingPolicyFlags */
    uint32_t warmSteps;                /* Optional warm-up step hint on seek, or 0 for default */
    uint64_t seekGeneration;           /* Increment to signal timeline jump/seek reset */
    const GakuSwingSlotTargetV1* slots;/* Required when scope == SLOTS; NULL for GLOBAL */
    uint32_t slotCount;                /* Entry count in `slots` (0 for GLOBAL) */
    uint32_t reserved;                 /* Must be 0 */
} GakuSwingPolicyRequestV1;

typedef struct GakuSwingEffectivePolicyV1 {
    uint32_t abiVersion;               /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize;               /* sizeof(GakuSwingEffectivePolicyV1) */
    uint64_t policyRevision;           /* Monotonic host revision on effective policy change */
    uint32_t mode;                     /* Arbitrated GakuSwingPolicyMode */
    uint32_t targetHz;                 /* Arbitrated targetHz (0 = provider default) */
    uint32_t policyFlags;              /* Arbitrated GakuSwingPolicyFlags */
    uint32_t warmSteps;                /* Arbitrated warmSteps hint */
    uint64_t seekGeneration;           /* Monotonic aggregate seek counter */
    const GakuSwingSlotTargetV1* slots;/* Valid during callback or populated from caller buffer */
    uint32_t slotCount;                /* Arbitrated slot count (0 = global scope) */
    uint32_t hasActiveLease;           /* Non-zero while at least one consumer lease governs */
} GakuSwingEffectivePolicyV1;

typedef struct GakuSwingRuntimeStatsV1 {
    uint32_t abiVersion;    /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize;    /* sizeof(GakuSwingRuntimeStatsV1) */
    uint32_t available;     /* Non-zero when solver layout & hooks are ready */
    uint32_t smooth;        /* Non-zero when pose interpolation is active */
    uint32_t boundCount;    /* Currently matched/bound actor skeletons */
    uint32_t effectiveMode; /* Actual GakuSwingPolicyMode executing in provider */
    uint32_t effectiveHz;   /* Actual fixed step Hz (0 if native/continuous) */
    uint32_t reserved;      /* Tail alignment padding (0) */
    uint64_t matches;       /* ProcessAnimation invocations matching policy/slots */
    uint64_t steps;         /* Physics steps executed */
    uint64_t holds;         /* High-FPS frames held/interpolated without stepping */
    uint64_t repaired;      /* Opaque binding repairs performed */
    uint64_t warmSteps;     /* Warm-up steps executed on seek/reset */
    uint64_t invalid;       /* Invalid/fallback invocations */
    uint64_t duplicates;    /* Duplicate/nested invocations skipped */
} GakuSwingRuntimeStatsV1;

typedef struct GakuSwingPolicyProviderCallbacksV1 {
    uint32_t abiVersion;     /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize;     /* sizeof(GakuSwingPolicyProviderCallbacksV1) */
    const char* providerId;  /* Diagnostic identifier, copied immediately */
    void* userData;
    uint32_t capabilityMask; /* GakuSwingPolicyCapabilityFlags */
    uint32_t flags;          /* Reserved (must be 0) */
    /* Invoked on Unity main thread whenever the effective arbitrated policy changes.
       `effective` and its nested `slots`/`bindingData` pointers are valid ONLY for
       the duration of this callback; copy what is needed to a lock-free snapshot. */
    void (GAKU_CALL *onPolicyUpdated)(
        void* userData,
        const GakuSwingEffectivePolicyV1* effective);
    /* Optional pull callback for live solver stats (may be invoked on main or
       diagnostic threads; implementation MUST be thread-safe). */
    GakuStatus (GAKU_CALL *readStats)(
        void* userData,
        GakuSwingRuntimeStatsV1* outStats);
} GakuSwingPolicyProviderCallbacksV1;

typedef struct GakuSwingPolicySnapshotV1 {
    uint32_t abiVersion;             /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize;             /* sizeof(GakuSwingPolicySnapshotV1) */
    uint64_t policyRevision;         /* Current host policy revision */
    uint32_t providerAvailable;      /* Non-zero if a policy provider is registered */
    uint32_t providerCapabilityMask; /* GakuSwingPolicyCapabilityFlags */
    uint32_t activeLeaseCount;       /* Count of active (non-overridden) consumer leases */
    uint32_t effectiveMode;          /* Current arbitrated GakuSwingPolicyMode */
    uint32_t effectiveHz;            /* Current arbitrated targetHz */
    uint32_t effectiveFlags;         /* Current arbitrated GakuSwingPolicyFlags */
    uint64_t activeExclusiveLeaseId; /* Non-zero if an exclusive lease currently governs */
    uint64_t effectiveSeekGeneration;/* Current monotonic aggregate seek counter */
    char providerId[64];
    char activeOwnerId[64];
} GakuSwingPolicySnapshotV1;

typedef struct GakuSwingPolicyServiceV1 {
    uint32_t abiVersion; /* GAKU_SWING_POLICY_VERSION */
    uint32_t structSize; /* sizeof(GakuSwingPolicyServiceV1) */
    void* context;
    /* Register the active physics policy provider (at most one active provider;
       returns GAKU_E_CONFLICT if another provider is already registered). */
    GakuStatus (GAKU_CALL *registerProvider)(
        void* context,
        const GakuSwingPolicyProviderCallbacksV1* callbacks,
        uint64_t* outRegistrationId);
    GakuStatus (GAKU_CALL *unregisterProvider)(
        void* context,
        uint64_t registrationId);
    /* Pull the current arbitrated effective policy into caller-owned buffers.
       `outSlots` and `bindingBuffer` are optional; if `slotCapacity` is too
       small for `outRequiredSlots`, returns GAKU_E_SIZE with counts populated. */
    GakuStatus (GAKU_CALL *queryEffectivePolicy)(
        void* context,
        GakuSwingEffectivePolicyV1* outEffective,
        GakuSwingSlotTargetV1* outSlots,
        uint32_t slotCapacity,
        uint32_t* outRequiredSlots,
        void* bindingBuffer,
        uint32_t bindingBufferCapacity,
        uint32_t* outRequiredBindingBytes);
    /* Optional push update from the registered provider for runtime stats. */
    GakuStatus (GAKU_CALL *publishStats)(
        void* context,
        uint64_t registrationId,
        const GakuSwingRuntimeStatsV1* stats);
    /* Consumer lease lifecycle (Unity main thread). */
    GakuStatus (GAKU_CALL *acquireLease)(
        void* context,
        const char* ownerId,
        uint32_t scope,
        uint32_t acquireFlags,
        uint64_t* outLeaseId,
        uint32_t* outLeaseState);
    GakuStatus (GAKU_CALL *submitPolicy)(
        void* context,
        uint64_t leaseId,
        const GakuSwingPolicyRequestV1* request);
    GakuStatus (GAKU_CALL *getLeaseState)(
        void* context,
        uint64_t leaseId,
        uint32_t* outLeaseState);
    GakuStatus (GAKU_CALL *releaseLease)(
        void* context,
        uint64_t leaseId);
    /* Diagnostic queries (`outputSize` must be >= sizeof(struct)). */
    GakuStatus (GAKU_CALL *getSnapshot)(
        void* context,
        uint32_t outputSize,
        GakuSwingPolicySnapshotV1* outSnapshot);
    GakuStatus (GAKU_CALL *getRuntimeStats)(
        void* context,
        uint32_t outputSize,
        GakuSwingRuntimeStatsV1* outStats);
} GakuSwingPolicyServiceV1;

#ifdef __cplusplus
}
#endif

#endif /* GAKU_SWING_POLICY_H */
