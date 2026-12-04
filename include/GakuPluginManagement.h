// SPDX-License-Identifier: MIT
//
// GakuLoader Public Plugin SDK
// See the applicable MIT license notice.

#pragma once
/* Optional plugin role declaration and host plugin-management service
   for GakuLoader ABI v1.

   All existing GakuPlugin.h and GakuPluginMetadata.h v1 layouts remain
   unchanged.

   To declare a system plugin role, a plugin DLL exports:
     GakuStatus GakuPlugin_QueryRole(
         uint32_t requestedAbi, uint32_t outputSize, GakuPluginRoleV1* output);

   Rules for GakuPlugin_QueryRole:
     - Called once outside the loader lock immediately after GakuPlugin_Query.
     - Do not initialize IL2CPP, UI, hooks, or worker threads here.
     - Validate requestedAbi == GAKU_PLUGIN_ROLE_ABI_VERSION, output != NULL,
       and outputSize >= sizeof(GakuPluginRoleV1) before writing *output. */

#include "GakuPlugin.h"
#include "GakuPluginMetadata.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAKU_PLUGIN_ROLE_ABI_VERSION 1u

#define GAKU_PLUGIN_ROLE_STANDARD 0u
#define GAKU_PLUGIN_ROLE_SYSTEM   1u

typedef struct GakuPluginRoleV1 {
    uint32_t abiVersion; /* GAKU_PLUGIN_ROLE_ABI_VERSION */
    uint32_t structSize; /* sizeof(GakuPluginRoleV1) */
    uint32_t role;       /* GAKU_PLUGIN_ROLE_STANDARD or GAKU_PLUGIN_ROLE_SYSTEM */
    uint32_t flags;      /* Reserved; must be 0. */
} GakuPluginRoleV1;

/* Optional DLL export signature. */
typedef GakuStatus (*FnGakuPlugin_QueryRole)(
    uint32_t requestedAbi, uint32_t outputSize, GakuPluginRoleV1* output);

#define GAKU_SERVICE_PLUGIN_MANAGEMENT "gakuloader.plugin-management"
#define GAKU_PLUGIN_MANAGEMENT_VERSION 1u

/* Bitflags for GakuPluginFileEntryV1.flags. */
#define GAKU_PLUGIN_FILE_FLAG_CONFIGURED_ENABLED (1u << 0)
#define GAKU_PLUGIN_FILE_FLAG_AUXILIARY          (1u << 1)
#define GAKU_PLUGIN_FILE_FLAG_SYSTEM_PLUGIN      (1u << 2)
#define GAKU_PLUGIN_FILE_FLAG_HAS_WEB_PANEL      (1u << 3)
#define GAKU_PLUGIN_FILE_FLAG_HAS_IMGUI_PANEL    (1u << 4)

typedef struct GakuHostBuildInfoV1 {
    uint32_t abiVersion;         /* GAKU_PLUGIN_MANAGEMENT_VERSION */
    uint32_t structSize;         /* sizeof(GakuHostBuildInfoV1) */
    uint32_t pluginAbiVersion;   /* GAKU_ABI_VERSION */
    uint32_t updaterPresent;     /* 1 if GakuLoader/tools/GakuUpdater.exe exists */
    uint32_t pendingUpdateCount; /* Number reported via setPendingUpdateBanner */
    uint32_t updaterArmedOnExit; /* 1 if GakuUpdater.exe is armed for exit */
    char loaderVersion[64];
    char gameRoot[512];
    char localRoot[512];
    char pluginsRoot[512];
    char stagingRoot[512];
    char updaterPath[512];
} GakuHostBuildInfoV1;

typedef struct GakuPluginFileEntryV1 {
    uint32_t abiVersion; /* GAKU_PLUGIN_MANAGEMENT_VERSION */
    uint32_t structSize; /* sizeof(GakuPluginFileEntryV1) or GAKU_PLUGIN_FILE_ENTRY_V1_BASE_SIZE */
    GakuPluginLoadState state;
    uint32_t flags;      /* GAKU_PLUGIN_FILE_FLAG_* */
    char dllFilename[260];
    char pluginId[65];
    char name[128];
    char version[64];
    char subVersion[64];
    char statusReason[256];
    char reservedPad[3]; /* Must be 0. */
    uint32_t hasRevision; /* 0 = unknown/unspecified, 1 = revision is valid */
    uint32_t revision;    /* Non-negative release revision (0 is valid when hasRevision == 1) */
} GakuPluginFileEntryV1;

#define GAKU_PLUGIN_FILE_ENTRY_V1_BASE_SIZE ((uint32_t)offsetof(GakuPluginFileEntryV1, hasRevision))

typedef struct GakuPluginManagementServiceV1 {
    uint32_t abiVersion; /* GAKU_PLUGIN_MANAGEMENT_VERSION */
    uint32_t structSize; /* sizeof(GakuPluginManagementServiceV1) */

    GakuStatus (*getHostBuildInfo)(uint32_t outputSize, GakuHostBuildInfoV1* output);
    GakuStatus (*getPluginFileCount)(uint32_t* outCount);
    GakuStatus (*getPluginFileAt)(uint32_t index, uint32_t outputSize, GakuPluginFileEntryV1* output);
    GakuStatus (*setPluginEnabled)(const char* dllFilename, uint32_t enabled);
    GakuStatus (*setPendingUpdateBanner)(
        uint32_t pendingCount, uint32_t requiresCoreUpdater, const char* summaryUtf8);
    GakuStatus (*armUpdaterOnExit)(uint32_t armed);
    GakuStatus (*requestExitAndApplyUpdates)(uint32_t launchUpdaterOnExit);
} GakuPluginManagementServiceV1;

#ifdef __cplusplus
}
#endif
