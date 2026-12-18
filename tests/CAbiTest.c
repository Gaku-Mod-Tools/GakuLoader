#include "GakuPlugin.h"
#include "GakuPluginMetadata.h"
#include "GakuPluginManagement.h"
#include "GakuFileDrop.h"
#include "GakuProcessLifetimeHooks.h"
#include "GakuPaths.h"
#include "GakuLanguage.h"
#include "GakuLifecycle.h"
#include "GakuCamera.h"
#include "GakuCameraAuthority.h"
#include "GakuRenderCoordination.h"
#include "GakuShadowPass.h"
#include "GakuSwingPhysics.h"
#include "GakuSwingPolicy.h"
#include <stddef.h>
_Static_assert(offsetof(GakuHostApi, abiVersion) == 0, "version must be first");
_Static_assert(offsetof(GakuHostApi, structSize) == sizeof(uint32_t), "size must be second");
_Static_assert(offsetof(GakuPluginDescriptor, structSize) == sizeof(uint32_t), "descriptor header");
_Static_assert(offsetof(GakuPluginDescriptor, activate) == 32, "activation follows identity");
_Static_assert(offsetof(GakuPluginDescriptor, onTick) == 48, "frame tick follows runtime-ready");
_Static_assert(offsetof(GakuPluginDescriptor, onActorTick) == 56, "actor tick follows frame tick");
_Static_assert(sizeof(GakuPluginDescriptor) == 80, "x64 v1 descriptor layout");
_Static_assert(sizeof(GakuServiceHeader) == 8, "table header layout");
_Static_assert(sizeof(GakuLogService) == 24, "log service layout");
_Static_assert(sizeof(GakuRuntimeService) == 40, "runtime service layout");
_Static_assert(sizeof(GakuPathsV1) == 32, "optional path service layout");
_Static_assert(offsetof(GakuPathsV1, context) == 8, "path service owner token");
_Static_assert(offsetof(GakuPathsV1, getRoot) == 16, "path service getter");
_Static_assert(offsetof(GakuPathsV1, ensureRoot) == 24, "path service creator");
_Static_assert(sizeof(GakuMainThreadService) == 32, "main-thread service layout");
_Static_assert(sizeof(GakuHookRequest) == 24, "hook request layout");
_Static_assert(sizeof(GakuHookService) == 40, "hook service layout");
_Static_assert(sizeof(GakuProcessLifetimeHooksV1) == 24, "process lifetime extension layout");
_Static_assert(sizeof(GakuHotkeyBinding) == 48, "hotkey binding layout");
_Static_assert(sizeof(GakuHotkeyService) == 32, "hotkey service layout");
_Static_assert(sizeof(GakuDesktopUiBinding) == 40, "ImGui binding layout");
_Static_assert(sizeof(GakuDesktopUiService) == 16, "ImGui service layout");
_Static_assert(sizeof(GakuFileDropTarget) == 24, "file drop target extension layout");
_Static_assert(sizeof(GakuFileDropResult) == 16, "file drop result extension layout");
_Static_assert(sizeof(GakuFileDropService) == 32, "file drop service extension layout");
_Static_assert(offsetof(GakuFileDropService, context) == 8, "file drop owner token");
_Static_assert(sizeof(GakuUiAppearanceV1) == 16, "appearance v1 layout");
_Static_assert(sizeof(GakuAppearanceService) == 16, "appearance service layout");
_Static_assert(GAKU_LANGUAGE_VERSION == 1u, "optional language service version");
_Static_assert(sizeof(GakuUiLanguageV1) == 16, "language value layout");
_Static_assert(offsetof(GakuUiLanguageV1, abiVersion) == 0, "language value version");
_Static_assert(offsetof(GakuUiLanguageV1, structSize) == 4, "language value size");
_Static_assert(offsetof(GakuUiLanguageV1, language) == 8, "language value choice");
_Static_assert(offsetof(GakuUiLanguageV1, reserved) == 12, "language value reserved");
_Static_assert(sizeof(GakuLanguageServiceV1) == 16, "optional language service layout");
_Static_assert(sizeof(GakuLifecycleServiceV1) == 24, "optional lifecycle service layout");
_Static_assert(offsetof(GakuLifecycleServiceV1, context) == 8, "lifecycle owner token");
_Static_assert(offsetof(GakuLifecycleServiceV1, isStopping) == 16, "lifecycle cancellation getter");
_Static_assert(offsetof(GakuLanguageServiceV1, getLanguage) == 8, "language service getter");
_Static_assert(GAKU_LANGUAGE_ENGLISH == 0u && GAKU_LANGUAGE_SIMPLIFIED_CHINESE == 1u &&
    GAKU_LANGUAGE_TRADITIONAL_CHINESE == 2u && GAKU_LANGUAGE_JAPANESE == 3u, "stable language ids");
_Static_assert(sizeof(GakuDesktopWindowService) == 40, "desktop window layout");
_Static_assert(sizeof(GakuFileDialogRequest) == 32, "file request layout");
_Static_assert(sizeof(GakuFileDialogResult) == 20, "file result layout");
_Static_assert(sizeof(GakuFileDialogService) == 40, "file service layout");
_Static_assert(sizeof(GakuRenderFrameBinding) == 40, "render frame binding layout");
_Static_assert(sizeof(GakuRenderFrameService) == 32, "render frame service layout");
_Static_assert(sizeof(GakuRenderFrameStatusService) == 16, "render frame status service layout");
_Static_assert(GAKU_METADATA_ABI_VERSION == 1u, "metadata abi version");
_Static_assert(GAKU_PLUGINS_SERVICE_VERSION == 1u, "plugins service version");
_Static_assert(GAKU_DEPENDENCY_REQUIRED == 1u && GAKU_DEPENDENCY_OPTIONAL == 2u &&
    GAKU_DEPENDENCY_CONFLICT == 3u, "stable dependency kinds");
_Static_assert(GAKU_PLUGIN_STATE_NOT_FOUND == 0u && GAKU_PLUGIN_STATE_DISABLED == 1u &&
    GAKU_PLUGIN_STATE_DEPENDENCY_ERROR == 2u && GAKU_PLUGIN_STATE_INCOMPATIBLE == 3u &&
    GAKU_PLUGIN_STATE_QUERIED == 4u && GAKU_PLUGIN_STATE_ACTIVATED == 5u &&
    GAKU_PLUGIN_STATE_RUNTIME_READY == 6u && GAKU_PLUGIN_STATE_FAILED == 7u, "stable plugin load states");
_Static_assert(sizeof(GakuPluginLocalizedTextV1) == 16, "localized text v1 layout");
_Static_assert(offsetof(GakuPluginLocalizedTextV1, languageTag) == 0, "localized text languageTag");
_Static_assert(offsetof(GakuPluginLocalizedTextV1, text) == 8, "localized text body");
_Static_assert(sizeof(GakuPluginDependencyV1) == 32, "dependency v1 layout");
_Static_assert(offsetof(GakuPluginDependencyV1, pluginId) == 0, "dependency pluginId");
_Static_assert(offsetof(GakuPluginDependencyV1, displayName) == 8, "dependency displayName");
_Static_assert(offsetof(GakuPluginDependencyV1, versionRange) == 16, "dependency versionRange");
_Static_assert(offsetof(GakuPluginDependencyV1, kind) == 24, "dependency kind");
_Static_assert(offsetof(GakuPluginDependencyV1, reserved) == 28, "dependency reserved");
_Static_assert(GAKU_METADATA_V1_BASE_SIZE == 144, "metadata v1 base size");
_Static_assert(sizeof(GakuPluginMetadataV1) == 152, "plugin metadata v1 layout");
_Static_assert(offsetof(GakuPluginMetadataV1, abiVersion) == 0, "metadata abiVersion");
_Static_assert(offsetof(GakuPluginMetadataV1, structSize) == 4, "metadata structSize");
_Static_assert(offsetof(GakuPluginMetadataV1, originalAuthor) == 8, "metadata originalAuthor");
_Static_assert(offsetof(GakuPluginMetadataV1, maintainerCount) == 16, "metadata maintainerCount");
_Static_assert(offsetof(GakuPluginMetadataV1, maintainers) == 24, "metadata maintainers");
_Static_assert(offsetof(GakuPluginMetadataV1, subVersion) == 32, "metadata subVersion");
_Static_assert(offsetof(GakuPluginMetadataV1, releaseChannel) == 40, "metadata releaseChannel");
_Static_assert(offsetof(GakuPluginMetadataV1, summary) == 48, "metadata summary");
_Static_assert(offsetof(GakuPluginMetadataV1, localizedSummaryCount) == 56, "metadata localizedSummaryCount");
_Static_assert(offsetof(GakuPluginMetadataV1, localizedSummaries) == 64, "metadata localizedSummaries");
_Static_assert(offsetof(GakuPluginMetadataV1, repositoryUrl) == 72, "metadata repositoryUrl");
_Static_assert(offsetof(GakuPluginMetadataV1, releaseUrl) == 80, "metadata releaseUrl");
_Static_assert(offsetof(GakuPluginMetadataV1, issuesUrl) == 88, "metadata issuesUrl");
_Static_assert(offsetof(GakuPluginMetadataV1, license) == 96, "metadata license");
_Static_assert(offsetof(GakuPluginMetadataV1, minLoaderVersion) == 104, "metadata minLoaderVersion");
_Static_assert(offsetof(GakuPluginMetadataV1, dependencyCount) == 112, "metadata dependencyCount");
_Static_assert(offsetof(GakuPluginMetadataV1, dependencies) == 120, "metadata dependencies");
_Static_assert(offsetof(GakuPluginMetadataV1, auxiliaryDllCount) == 128, "metadata auxiliaryDllCount");
_Static_assert(offsetof(GakuPluginMetadataV1, auxiliaryDlls) == 136, "metadata auxiliaryDlls");
_Static_assert(offsetof(GakuPluginMetadataV1, hasRevision) == 144, "metadata hasRevision");
_Static_assert(offsetof(GakuPluginMetadataV1, revision) == 148, "metadata revision");
_Static_assert(sizeof(GakuHostInfoV1) == 80, "host info v1 layout");
_Static_assert(offsetof(GakuHostInfoV1, abiVersion) == 0, "host info abiVersion");
_Static_assert(offsetof(GakuHostInfoV1, structSize) == 4, "host info structSize");
_Static_assert(offsetof(GakuHostInfoV1, pluginAbiVersion) == 8, "host info pluginAbiVersion");
_Static_assert(offsetof(GakuHostInfoV1, pluginCount) == 12, "host info pluginCount");
_Static_assert(offsetof(GakuHostInfoV1, loaderVersion) == 16, "host info loaderVersion");
_Static_assert(GAKU_PLUGINS_SUMMARY_V1_BASE_SIZE == 340, "plugin summary v1 base size");
_Static_assert(sizeof(GakuPluginSummaryV1) == 348, "plugin summary v1 layout");
_Static_assert(offsetof(GakuPluginSummaryV1, abiVersion) == 0, "plugin summary abiVersion");
_Static_assert(offsetof(GakuPluginSummaryV1, structSize) == 4, "plugin summary structSize");
_Static_assert(offsetof(GakuPluginSummaryV1, state) == 8, "plugin summary state");
_Static_assert(offsetof(GakuPluginSummaryV1, hasMetadata) == 12, "plugin summary hasMetadata");
_Static_assert(offsetof(GakuPluginSummaryV1, id) == 16, "plugin summary id");
_Static_assert(offsetof(GakuPluginSummaryV1, name) == 81, "plugin summary name");
_Static_assert(offsetof(GakuPluginSummaryV1, version) == 209, "plugin summary version");
_Static_assert(offsetof(GakuPluginSummaryV1, subVersion) == 273, "plugin summary subVersion");
_Static_assert(offsetof(GakuPluginSummaryV1, reservedPad) == 337, "plugin summary reservedPad");
_Static_assert(offsetof(GakuPluginSummaryV1, hasRevision) == 340, "plugin summary hasRevision");
_Static_assert(offsetof(GakuPluginSummaryV1, revision) == 344, "plugin summary revision");
_Static_assert(sizeof(GakuPluginsServiceV1) == 32, "plugins service v1 layout");
_Static_assert(offsetof(GakuPluginsServiceV1, abiVersion) == 0, "plugins service abiVersion");
_Static_assert(offsetof(GakuPluginsServiceV1, structSize) == 4, "plugins service structSize");
_Static_assert(offsetof(GakuPluginsServiceV1, getHostInfo) == 8, "plugins service getHostInfo");
_Static_assert(offsetof(GakuPluginsServiceV1, findPlugin) == 16, "plugins service findPlugin");
_Static_assert(offsetof(GakuPluginsServiceV1, getPluginAt) == 24, "plugins service getPluginAt");

_Static_assert(GAKU_CAMERA_VERSION == 1u, "camera abi version");
_Static_assert(GAKU_CAMERA_AUTHORITY_VERSION == 1u, "camera authority abi version");
_Static_assert(sizeof(GakuCameraStateV1) == 64, "camera state v1 layout");
_Static_assert(sizeof(GakuCameraStateV1) % 8 == 0, "camera state v1 8B aligned");
_Static_assert(offsetof(GakuCameraStateV1, abiVersion) == 0, "camera state abiVersion");
_Static_assert(offsetof(GakuCameraStateV1, structSize) == 4, "camera state structSize");
_Static_assert(offsetof(GakuCameraStateV1, position) == 8, "camera state position");
_Static_assert(offsetof(GakuCameraStateV1, rotation) == 20, "camera state rotation");
_Static_assert(offsetof(GakuCameraStateV1, fov) == 36, "camera state fov");
_Static_assert(offsetof(GakuCameraStateV1, orthographicSize) == 40, "camera state orthographicSize");
_Static_assert(offsetof(GakuCameraStateV1, nearClipPlane) == 44, "camera state nearClipPlane");
_Static_assert(offsetof(GakuCameraStateV1, farClipPlane) == 48, "camera state farClipPlane");
_Static_assert(offsetof(GakuCameraStateV1, stateFlags) == 52, "camera state stateFlags");
_Static_assert(offsetof(GakuCameraStateV1, reserved) == 56, "camera state reserved");
_Static_assert(offsetof(GakuCameraStateV1, reserved2) == 60, "camera state reserved2");

_Static_assert(sizeof(GakuCameraServiceV1) == 64, "camera service v1 layout");
_Static_assert(offsetof(GakuCameraServiceV1, context) == 8, "camera service context");
_Static_assert(offsetof(GakuCameraServiceV1, isReady) == 16, "camera service isReady");
_Static_assert(offsetof(GakuCameraServiceV1, getMainCamera) == 24, "camera service getMainCamera");
_Static_assert(offsetof(GakuCameraServiceV1, isCameraAlive) == 32, "camera service isCameraAlive");
_Static_assert(offsetof(GakuCameraServiceV1, getTransform) == 40, "camera service getTransform");
_Static_assert(offsetof(GakuCameraServiceV1, readState) == 48, "camera service readState");
_Static_assert(offsetof(GakuCameraServiceV1, writeState) == 56, "camera service writeState");

_Static_assert(sizeof(GakuCameraProviderCallbacksV1) == 48, "camera provider callbacks v1 layout");
_Static_assert(offsetof(GakuCameraProviderCallbacksV1, providerId) == 8, "callbacks providerId");
_Static_assert(offsetof(GakuCameraProviderCallbacksV1, userData) == 16, "callbacks userData");
_Static_assert(offsetof(GakuCameraProviderCallbacksV1, onReleaseRequested) == 24, "callbacks onReleaseRequested");
_Static_assert(offsetof(GakuCameraProviderCallbacksV1, onAuthorityAvailable) == 32, "callbacks onAuthorityAvailable");
_Static_assert(offsetof(GakuCameraProviderCallbacksV1, onBeforeCameraRender) == 40, "callbacks onBeforeCameraRender");

_Static_assert(sizeof(GakuCameraDesiredStateV1) == 72, "camera desired state v1 layout");
_Static_assert(sizeof(GakuCameraDesiredStateV1) % 8 == 0, "camera desired state v1 8B aligned");
_Static_assert(offsetof(GakuCameraDesiredStateV1, resourceMask) == 8, "desired resourceMask");
_Static_assert(offsetof(GakuCameraDesiredStateV1, suppressMask) == 12, "desired suppressMask");
_Static_assert(offsetof(GakuCameraDesiredStateV1, position) == 16, "desired position");
_Static_assert(offsetof(GakuCameraDesiredStateV1, rotation) == 28, "desired rotation");
_Static_assert(offsetof(GakuCameraDesiredStateV1, fov) == 44, "desired fov");
_Static_assert(offsetof(GakuCameraDesiredStateV1, orthographicSize) == 48, "desired orthographicSize");
_Static_assert(offsetof(GakuCameraDesiredStateV1, nearClipPlane) == 52, "desired nearClipPlane");
_Static_assert(offsetof(GakuCameraDesiredStateV1, farClipPlane) == 56, "desired farClipPlane");
_Static_assert(offsetof(GakuCameraDesiredStateV1, stateFlags) == 60, "desired stateFlags");
_Static_assert(offsetof(GakuCameraDesiredStateV1, reserved) == 64, "desired reserved");
_Static_assert(offsetof(GakuCameraDesiredStateV1, reserved2) == 68, "desired reserved2");

_Static_assert(sizeof(GakuCameraAuthoritySnapshotV1) == 184, "camera authority snapshot v1 layout");
_Static_assert(sizeof(GakuCameraAuthoritySnapshotV1) % 8 == 0, "snapshot v1 8B aligned");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, epoch) == 8, "snapshot epoch");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, activeLeaseId) == 16, "snapshot activeLeaseId");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, pendingLeaseId) == 24, "snapshot pendingLeaseId");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, activeResourceMask) == 32, "snapshot activeResourceMask");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, activeLeaseState) == 36, "snapshot activeLeaseState");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, externalConflictCount) == 40, "snapshot externalConflictCount");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, hooksReady) == 44, "snapshot hooksReady");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, capabilityMask) == 48, "snapshot capabilityMask");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, reserved) == 52, "snapshot reserved");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, activeOwnerId) == 56, "snapshot activeOwnerId");
_Static_assert(offsetof(GakuCameraAuthoritySnapshotV1, pendingOwnerId) == 120, "snapshot pendingOwnerId");

_Static_assert(sizeof(GakuCameraAuthorityServiceV1) == 80, "camera authority service v1 layout");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, context) == 8, "authority context");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, registerProvider) == 16, "authority registerProvider");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, unregisterProvider) == 24, "authority unregisterProvider");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, acquireLease) == 32, "authority acquireLease");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, getLeaseState) == 40, "authority getLeaseState");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, confirmRelease) == 48, "authority confirmRelease");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, releaseLease) == 56, "authority releaseLease");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, submitState) == 64, "authority submitState");
_Static_assert(offsetof(GakuCameraAuthorityServiceV1, getSnapshot) == 72, "authority getSnapshot");

_Static_assert(GAKU_RENDER_COORDINATION_VERSION == 1u, "render coordination abi version");
_Static_assert(sizeof(GakuRenderCoordinationCallbacksV1) == 64, "render coord callbacks v1 layout");
_Static_assert(sizeof(GakuRenderCoordinationServiceV1) == 72, "render coord service v1 layout");

_Static_assert(GAKU_SHADOW_PASS_VERSION == 2u, "shadow pass abi version");
_Static_assert(sizeof(GakuShadowPassCallbacksV2) == 32, "shadow pass callbacks v2 layout");
_Static_assert(offsetof(GakuShadowPassCallbacksV2, userData) == 8, "shadow pass userData");
_Static_assert(offsetof(GakuShadowPassCallbacksV2, onBeforeAddRenderPasses) == 16, "shadow pass onBeforeAddRenderPasses");
_Static_assert(offsetof(GakuShadowPassCallbacksV2, onAfterAddRenderPasses) == 24, "shadow pass onAfterAddRenderPasses");
static void GAKU_CALL TestShadowBeforeCb(void* ud, void* pass, void* r, void* data, uint8_t* outBypass) {
    (void)ud; (void)pass; (void)r; (void)data; (void)outBypass;
}
static void GAKU_CALL TestShadowAfterCb(void* ud, void* pass, void* r, void* data, uint8_t bypassed) {
    (void)ud; (void)pass; (void)r; (void)data; (void)bypassed;
}
static const GakuShadowPassCallbacksV2 g_testShadowPassCallbacks = {
    GAKU_SHADOW_PASS_VERSION, sizeof(GakuShadowPassCallbacksV2), NULL, TestShadowBeforeCb, TestShadowAfterCb
};
_Static_assert(sizeof(GakuShadowPassServiceV2) == 32, "shadow pass service v2 layout");
_Static_assert(offsetof(GakuShadowPassServiceV2, context) == 8, "shadow pass service context");
_Static_assert(offsetof(GakuShadowPassServiceV2, registerObserver) == 16, "shadow pass service registerObserver");
_Static_assert(offsetof(GakuShadowPassServiceV2, unregisterObserver) == 24, "shadow pass service unregisterObserver");

_Static_assert(GAKU_PLUGIN_ROLE_ABI_VERSION == 1u, "plugin role abi version");
_Static_assert(GAKU_PLUGIN_ROLE_STANDARD == 0u && GAKU_PLUGIN_ROLE_SYSTEM == 1u, "stable plugin roles");
_Static_assert(sizeof(GakuPluginRoleV1) == 16, "plugin role v1 layout");
_Static_assert(offsetof(GakuPluginRoleV1, abiVersion) == 0, "role abiVersion");
_Static_assert(offsetof(GakuPluginRoleV1, structSize) == 4, "role structSize");
_Static_assert(offsetof(GakuPluginRoleV1, role) == 8, "role value");
_Static_assert(offsetof(GakuPluginRoleV1, flags) == 12, "role flags");
_Static_assert(GAKU_PLUGIN_MANAGEMENT_VERSION == 1u, "plugin management service version");
_Static_assert(sizeof(GakuHostBuildInfoV1) == 2648, "host build info v1 layout");
_Static_assert(offsetof(GakuHostBuildInfoV1, loaderVersion) == 24, "host build info loaderVersion");
_Static_assert(offsetof(GakuHostBuildInfoV1, updaterPath) == 2136, "host build info updaterPath");
_Static_assert(GAKU_PLUGIN_FILE_ENTRY_V1_BASE_SIZE == 856, "plugin file entry v1 base size");
_Static_assert(sizeof(GakuPluginFileEntryV1) == 864, "plugin file entry v1 layout");
_Static_assert(offsetof(GakuPluginFileEntryV1, state) == 8, "file entry state");
_Static_assert(offsetof(GakuPluginFileEntryV1, flags) == 12, "file entry flags");
_Static_assert(offsetof(GakuPluginFileEntryV1, dllFilename) == 16, "file entry dllFilename");
_Static_assert(offsetof(GakuPluginFileEntryV1, statusReason) == 597, "file entry statusReason");
_Static_assert(offsetof(GakuPluginFileEntryV1, reservedPad) == 853, "file entry reservedPad");
_Static_assert(offsetof(GakuPluginFileEntryV1, hasRevision) == 856, "file entry hasRevision");
_Static_assert(offsetof(GakuPluginFileEntryV1, revision) == 860, "file entry revision");
_Static_assert(sizeof(GakuPluginManagementServiceV1) == 64, "plugin management service v1 layout");
_Static_assert(offsetof(GakuPluginManagementServiceV1, getHostBuildInfo) == 8, "mgmt getHostBuildInfo");
_Static_assert(offsetof(GakuPluginManagementServiceV1, getPluginFileCount) == 16, "mgmt getPluginFileCount");
_Static_assert(offsetof(GakuPluginManagementServiceV1, getPluginFileAt) == 24, "mgmt getPluginFileAt");
_Static_assert(offsetof(GakuPluginManagementServiceV1, setPluginEnabled) == 32, "mgmt setPluginEnabled");
_Static_assert(offsetof(GakuPluginManagementServiceV1, setPendingUpdateBanner) == 40, "mgmt setPendingUpdateBanner");
_Static_assert(offsetof(GakuPluginManagementServiceV1, armUpdaterOnExit) == 48, "mgmt armUpdaterOnExit");
_Static_assert(offsetof(GakuPluginManagementServiceV1, requestExitAndApplyUpdates) == 56, "mgmt requestExitAndApplyUpdates");

_Static_assert(GAKU_SWING_PHYSICS_VERSION == 1u, "swing physics abi version");
_Static_assert(sizeof(GakuSwingTargetDescV1) == 24, "swing target desc v1 layout");
_Static_assert(sizeof(GakuSwingPoseInjectorV1) == 56, "swing pose injector v1 layout");
_Static_assert(sizeof(GakuSwingSolverV1) == 48, "swing solver v1 layout");
_Static_assert(sizeof(GakuSwingPhysicsSnapshotV1) == 48, "swing physics snapshot v1 layout");
_Static_assert(sizeof(GakuSwingPhysicsServiceV1) == 80, "swing physics service v1 layout");

_Static_assert(GAKU_SWING_POLICY_VERSION == 1u, "swing policy abi version");
_Static_assert(sizeof(GakuSwingSlotTargetV1) == 32, "swing slot target v1 layout");
_Static_assert(offsetof(GakuSwingSlotTargetV1, listKey) == 8, "slot listKey");
_Static_assert(offsetof(GakuSwingSlotTargetV1, bindingData) == 16, "slot bindingData");
_Static_assert(offsetof(GakuSwingSlotTargetV1, bindingSize) == 24, "slot bindingSize");
_Static_assert(offsetof(GakuSwingSlotTargetV1, bindingKind) == 28, "slot bindingKind");
_Static_assert(sizeof(GakuSwingPolicyRequestV1) == 48, "swing policy request v1 layout");
_Static_assert(offsetof(GakuSwingPolicyRequestV1, seekGeneration) == 24, "request seekGeneration");
_Static_assert(offsetof(GakuSwingPolicyRequestV1, slots) == 32, "request slots");
_Static_assert(sizeof(GakuSwingEffectivePolicyV1) == 56, "swing effective policy v1 layout");
_Static_assert(offsetof(GakuSwingEffectivePolicyV1, policyRevision) == 8, "effective policyRevision");
_Static_assert(offsetof(GakuSwingEffectivePolicyV1, seekGeneration) == 32, "effective seekGeneration");
_Static_assert(offsetof(GakuSwingEffectivePolicyV1, slots) == 40, "effective slots");
_Static_assert(sizeof(GakuSwingRuntimeStatsV1) == 88, "swing runtime stats v1 layout");
_Static_assert(offsetof(GakuSwingRuntimeStatsV1, matches) == 32, "stats matches");
_Static_assert(offsetof(GakuSwingRuntimeStatsV1, duplicates) == 80, "stats duplicates");
_Static_assert(sizeof(GakuSwingPolicyProviderCallbacksV1) == 48, "swing policy provider callbacks v1 layout");
_Static_assert(sizeof(GakuSwingPolicySnapshotV1) == 184, "swing policy snapshot v1 layout");
_Static_assert(offsetof(GakuSwingPolicySnapshotV1, providerId) == 56, "policy snapshot providerId");
_Static_assert(offsetof(GakuSwingPolicySnapshotV1, activeOwnerId) == 120, "policy snapshot activeOwnerId");
_Static_assert(sizeof(GakuSwingPolicyServiceV1) == 96, "swing policy service v1 layout");

int main(void) {
    return (GAKU_ABI_VERSION == 1u && g_testShadowPassCallbacks.abiVersion == GAKU_SHADOW_PASS_VERSION) ? 0 : 1;
}
