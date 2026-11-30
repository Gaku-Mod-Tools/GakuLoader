// SPDX-License-Identifier: MIT
//
// GakuLoader Public Plugin SDK
// See the applicable MIT license notice.

#ifndef GAKU_CAMERA_AUTHORITY_H
#define GAKU_CAMERA_AUTHORITY_H

#include "GakuCamera.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GAKU_SERVICE_CAMERA_AUTHORITY "gakuloader.camera-authority"
#define GAKU_CAMERA_AUTHORITY_VERSION 1u

typedef enum GakuCameraAcquireFlags {
    GAKU_CAMERA_ACQUIRE_DEFAULT         = 0u,
    GAKU_CAMERA_ACQUIRE_REQUEST_HANDOFF = 1u << 0, /* Ask current holder to yield for handoff */
    GAKU_CAMERA_ACQUIRE_FORCE_PREEMPT   = 1u << 1, /* Preempt even if incumbent refuses */
} GakuCameraAcquireFlags;

typedef enum GakuCameraReleaseMode {
    GAKU_CAMERA_RELEASE_RESTORE_NATIVE = 0u, /* Restore native baseline on transition to Native */
    GAKU_CAMERA_RELEASE_HANDOFF        = 1u, /* Keep live Pose/FOV, restore only auxiliary overrides */
} GakuCameraReleaseMode;

typedef enum GakuCameraLeaseState {
    GAKU_CAMERA_LEASE_NONE    = 0u,
    GAKU_CAMERA_LEASE_PENDING = 1u, /* Waiting for incumbent provider to confirm release */
    GAKU_CAMERA_LEASE_ACTIVE  = 2u, /* Leaseholder owns the requested resources */
    GAKU_CAMERA_LEASE_REVOKED = 3u, /* Released, preempted, or retired */
} GakuCameraLeaseState;

typedef enum GakuCameraCapabilityFlags {
    GAKU_CAMERA_CAP_NONE            = 0u,
    GAKU_CAMERA_CAP_AUTHORITY       = 1u << 0, /* Lease & handoff coordination */
    GAKU_CAMERA_CAP_FOCUS_SUPPRESS  = 1u << 1, /* VLDOF suppression available */
    GAKU_CAMERA_CAP_CINEMACHINE     = 1u << 2, /* Cinemachine PushState suppression available */
    GAKU_CAMERA_CAP_HOOKS_INSTALLED = 1u << 3, /* Unified camera runtime hooks installed */
} GakuCameraCapabilityFlags;

typedef struct GakuCameraProviderCallbacksV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    const char* providerId; /* Diagnostic identifier, copied immediately */
    void* userData;
    /* Called on Unity main thread when another requester asks for Handoff or preempts.
       Provider must stop camera writes and call confirmRelease(leaseId, status)
       either synchronously inside this callback or on a later main-thread tick. */
    void (GAKU_CALL *onReleaseRequested)(void* userData, uint64_t leaseId, uint32_t releaseMode);
    /* Optional: called on Unity main thread when a lease finishes and authority
       is available again (epoch incremented). */
    void (GAKU_CALL *onAuthorityAvailable)(void* userData, uint64_t epoch);
    /* Optional: called on Unity main thread at BeginCameraRendering ONLY while
       this provider holds the currently ACTIVE lease on `camera`. */
    void (GAKU_CALL *onBeforeCameraRender)(void* userData, uint64_t leaseId, void* camera);
} GakuCameraProviderCallbacksV1;

/* Desired pose/lens/suppression state submitted by the ACTIVE leaseholder.
   Uses the same Unity coordinate, degree FOV, and clip plane units as GakuCameraStateV1. */
typedef struct GakuCameraDesiredStateV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    uint32_t resourceMask; /* GakuCameraResourceFlags active in this submission */
    uint32_t suppressMask; /* GAKU_CAMERA_RES_FOCUS (VLDOF off), GAKU_CAMERA_RES_CINEMACHINE (zero Brain damping/corr) */
    float position[3];
    float rotation[4];
    float fov;
    float orthographicSize;
    float nearClipPlane;   /* <= 0 leaves unchanged */
    float farClipPlane;    /* <= 0 leaves unchanged */
    uint32_t stateFlags;   /* GakuCameraStateFlags */
    uint32_t reserved;
    uint32_t reserved2;    /* explicit tail padding to 8-byte alignment (72 bytes) */
} GakuCameraDesiredStateV1;

typedef struct GakuCameraAuthoritySnapshotV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    uint64_t epoch;
    uint64_t activeLeaseId;
    uint64_t pendingLeaseId;
    uint32_t activeResourceMask;
    uint32_t activeLeaseState;      /* GakuCameraLeaseState */
    uint32_t externalConflictCount; /* Intercepted game/external writes during active lease */
    uint32_t hooksReady;
    uint32_t capabilityMask;        /* GakuCameraCapabilityFlags */
    uint32_t reserved;
    char activeOwnerId[64];
    char pendingOwnerId[64];
} GakuCameraAuthoritySnapshotV1;

typedef struct GakuCameraAuthorityServiceV1 {
    uint32_t abiVersion;
    uint32_t structSize;
    void* context;
    GakuStatus (GAKU_CALL *registerProvider)(void* context, const GakuCameraProviderCallbacksV1* callbacks);
    GakuStatus (GAKU_CALL *unregisterProvider)(void* context);
    /* Must run on Unity main thread (else GAKU_E_CAMERA_WRONG_THREAD).
       Returns GAKU_E_CONFLICT if held with ACQUIRE_DEFAULT, GAKU_E_CAMERA_NO_PROVIDER if
       REQUEST_HANDOFF cannot reach a cooperative provider, and GAKU_E_CAMERA_PENDING_BUSY
       if another handoff transaction is already pending. */
    GakuStatus (GAKU_CALL *acquireLease)(void* context, void* camera, uint32_t resourceMask,
                                         uint32_t acquireFlags,
                                         uint64_t* outLeaseId, uint32_t* outLeaseState, uint64_t* outEpoch);
    GakuStatus (GAKU_CALL *getLeaseState)(void* context, uint64_t leaseId,
                                          uint32_t* outLeaseState, uint64_t* outEpoch);
    GakuStatus (GAKU_CALL *confirmRelease)(void* context, uint64_t leaseId, GakuStatus restoreStatus);
    GakuStatus (GAKU_CALL *releaseLease)(void* context, uint64_t leaseId, uint32_t releaseMode);
    GakuStatus (GAKU_CALL *submitState)(void* context, uint64_t leaseId, const GakuCameraDesiredStateV1* desired);
    /* Populates a snapshot; outputSize must be >= sizeof(GakuCameraAuthoritySnapshotV1).
       On failure `outSnapshot` is left untouched. */
    GakuStatus (GAKU_CALL *getSnapshot)(void* context, uint32_t outputSize,
                                        GakuCameraAuthoritySnapshotV1* outSnapshot);
} GakuCameraAuthorityServiceV1;

#ifdef __cplusplus
}
#endif

#endif /* GAKU_CAMERA_AUTHORITY_H */
