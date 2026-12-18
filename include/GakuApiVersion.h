// SPDX-License-Identifier: MIT
//
// GakuLoader Public Plugin SDK
// See the applicable MIT license notice.

#ifndef GAKU_API_VERSION_H
#define GAKU_API_VERSION_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* GakuLoader-API release package version.
   Runtime ABI negotiation ALWAYS uses each service or descriptor struct's own
   abiVersion and structSize fields, never this header alone. */
#define GAKU_LOADER_API_VERSION_MAJOR 0u
#define GAKU_LOADER_API_VERSION_MINOR 2u
#define GAKU_LOADER_API_VERSION_PATCH 0u
#define GAKU_LOADER_API_VERSION_STRING "0.2.0"

/* Non-zero during 0.x Developer Preview releases. Before 1.0.0, any breaking
   change to a Preview or Experimental contract bumps both that service's
   abiVersion (e.g. v1 -> v2) and the GakuLoader-API minor version (e.g. 0.2.0). */
#define GAKU_LOADER_API_PREVIEW 1

#define GAKU_LOADER_API_MAKE_VERSION(major, minor, patch) \
    ((((uint32_t)(major)) << 22) | (((uint32_t)(minor)) << 12) | ((uint32_t)(patch)))

#define GAKU_LOADER_API_VERSION \
    GAKU_LOADER_API_MAKE_VERSION( \
        GAKU_LOADER_API_VERSION_MAJOR, \
        GAKU_LOADER_API_VERSION_MINOR, \
        GAKU_LOADER_API_VERSION_PATCH)

/* Contract stability tiers in 0.2.0:
   - Stable (v1): GakuPlugin.h, GakuPluginMetadata.h (base-size ABI negotiation for
     optional hasRevision/revision fields), GakuPaths.h, GakuLanguage.h,
     GakuLifecycle.h, GakuFileDrop.h, GakuProcessLifetimeHooks.h
   - Developer Preview (v1): GakuCamera.h, GakuCameraAuthority.h, GakuPluginManagement.h
   - Experimental (v1): GakuSharedHooks.h, GakuRenderCoordination.h, GakuSwingPhysics.h,
     GakuSwingPolicy.h, GakuWebPanel.h
   - Optional C++ Helper: GakuPaths.hpp */

#ifdef __cplusplus
}
#endif

#endif /* GAKU_API_VERSION_H */
