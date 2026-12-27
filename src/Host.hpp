// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#pragma once
#include "GakuPlugin.h"
#include "GakuPluginMetadata.h"
#include "GakuPluginManagement.h"
#include "GakuWebPanel.h"
#include <filesystem>
#include <string>
#include <utility>
#include <vector>
#include <windows.h>

namespace GakuLoader {

struct LocalizedReason {
    uint32_t key{0}; // 0 = raw string fallback; non-zero = ManagerStrings::Key index
    std::string arg0;
    std::string arg1;
    std::string arg2;
    bool IsSet() const { return key != 0; }
};

struct DesktopDependencyInfo {
    uint32_t kind{0};
    std::string pluginId;
    std::string displayName;
    std::string versionRange;
    uint32_t targetState{GAKU_PLUGIN_STATE_NOT_FOUND};
    std::string actualVersion;
    bool satisfied{true};
    bool cycleDegraded{false};
    std::string diagnostic;
    LocalizedReason diagnosticCode;
};

struct LoadedPlugin {
    std::wstring dllPath;
    std::string dllFilename;
    HMODULE handle{nullptr};
    std::string id, name, version;
    GakuPluginDescriptor descriptor{};
    GakuHostApi host{};
    void* state{nullptr};
    void* owner{nullptr};
    bool activated{false};
    bool runtimeReady{false};
    bool failed{false};
    bool isSystemPlugin{false};
    uint32_t loadState{GAKU_PLUGIN_STATE_QUERIED};
    std::string statusReason;
    bool hasMetadata{false};
    bool hasRevision{false};
    uint32_t revision{0};
    std::string originalAuthor;
    std::vector<std::string> maintainers;
    std::string subVersion;
    std::string releaseChannel;
    std::string summary;
    std::vector<std::pair<std::string, std::string>> localizedSummaries;
    std::string repositoryUrl;
    std::string releaseUrl;
    std::string issuesUrl;
    std::string license;
    std::string minLoaderVersion;
    std::vector<DesktopDependencyInfo> dependencies;
    std::vector<std::string> auxiliaryDlls;
    LocalizedReason statusReasonCode;
};

// Roots only. Plugin DLLs are not touched until ActivatePlugins().
void Initialize(const std::filesystem::path& gameRoot, const std::filesystem::path& localRoot);
// Early native activation: loads every enabled DLL and calls its activate
// callback before the game runtime is resolvable. Never call from DllMain.
void ArmGameDeviceProtection();
void ActivatePlugins();
// IL2CPP/GameAssembly became resolvable. Safe from a loader worker thread; the
// plugin contract forbids managed-object work here.
void NotifyRuntimeReady();
// Existing queue dispatch at a known Unity-thread startup boundary. This does
// not synthesize a frame or invoke plugin ticks, and is not a plugin ABI phase.
void DispatchMainThreadTasks();
// Infrastructure supplies an independently confirmed Unity window thread id;
// a plugin frame callback never gets to claim main-thread identity.
bool BindMainThread(DWORD threadId);
bool IsOnMainThread() noexcept;
// Unity main thread, at most once per frame, with or without actors.
void TickFrame(float deltaTime);
// Unity main thread, once per live actor after its native LateUpdate.
void TickActor(void* activeActor, float deltaTime);
bool IsRuntimeReady();
bool IsShuttingDown();
// Publish cancellation without taking callback gates or invoking plugin code.
// Exit workers must observe this before the host waits for them to stop.
void RequestShutdown();

// Non-blocking plugin UI admission. The manager renders independently; selected
// plugin pages retain their complete image while this gate is busy.
bool TryDispatchDesktopFrame(void (*buildFrame)(void*), void* userData);
// Loader-internal, not part of the plugin ABI: runs `body` inside the same gate
// that serializes tick and desktop callbacks. The shared actor entry uses it so
// a participant can never read a field while the desktop UI writes it. The game
// original is deliberately not covered - it is not plugin state and must not
// extend the gate. Announcing a main-thread waiter makes desktop frames yield
// instead of starving the actor.
void RunInCallbackGate(void (*body)(void*), void* userData);
struct DesktopPluginPanel {
    std::string id, name, version;
    bool activated{false}, runtimeReady{false}, failed{false}, hasPanel{false}, isSystemPlugin{false};
    uint32_t loadState{GAKU_PLUGIN_STATE_NOT_FOUND};
    std::string dllFilename;
    std::string statusReason;
    bool hasMetadata{false};
    bool hasRevision{false};
    uint32_t revision{0};
    std::string originalAuthor;
    std::vector<std::string> maintainers;
    std::string subVersion;
    std::string releaseChannel;
    std::string summary;
    std::vector<std::pair<std::string, std::string>> localizedSummaries;
    std::string repositoryUrl;
    std::string releaseUrl;
    std::string issuesUrl;
    std::string license;
    std::string minLoaderVersion;
    std::vector<DesktopDependencyInfo> dependencies;
    LocalizedReason statusReasonCode;
};
struct DesktopHostSnapshot {
    std::vector<DesktopPluginPanel> plugins;
    bool runtimeReady{false}, shuttingDown{false}, activated{false};
    std::vector<std::wstring> pluginFiles; // discovered DLL filenames, including disabled/rejected DLLs
    std::vector<std::wstring> auxiliaryFiles; // skipped auxiliary DLL filenames
    uint32_t pluginConfigGeneration{0};
    uint32_t pendingUpdateCount{0};
    bool pendingCoreUpdater{false};
    std::string pendingUpdateSummary;
    // Startup failures before a descriptor existed, independent of next-start settings.
    std::vector<std::wstring> rejectedPluginFiles;
};
// Non-blocking copies and selected-panel dispatch; UI never borrows the list.
bool SnapshotDesktopHost(DesktopHostSnapshot& output);
void DispatchDesktopPanel(const char* pluginId);
// Loader-internal optional web-panel discovery. The public plugin ABI is unchanged.
// Validates that <pluginId>.web-panel/v1 is registered by that plugin's owner and
// that the owner is still accepting work.
GakuStatus QueryWebPanelService(const char* pluginId, GakuWebPanelServiceV1* output);
// On other threads this requests shutdown; callbacks run at next main dispatch.
// UnityQuit calls this on the main thread before disabling owned hooks.
void Shutdown();

// These helpers are for loader-owned infrastructure only. Plugins use
// gakuloader.hooks.
GakuStatus AcquireHostHook(void* target, void* detour, void** original);
GakuStatus AcquireHostHookBatch(const GakuHookRequest* requests, uint32_t count);
// Narrow diagnostic seams remain protected until the process has exited.
GakuStatus AcquireProcessLifetimeHostHook(void* target, void* detour, void** original);
GakuStatus ReleaseHostHook(void* target);
bool IsOwnerAccepting(void* owner) noexcept;
void EnqueueHostMainTask(void (*callback)(void*), void* userData) noexcept;
// Main-thread exit only. Releases and owner retirement immediately bypass
// ordinary detours; DisableOwnedHooksForExit restores the patches together.
void BeginExitTeardown();
void DisableOwnedHooksForExit();
void NotifyDiagnosticLogObservers(int32_t logType, int32_t logOption,
    void* il2cppMessage, void* il2cppContext, void* methodInfo);
bool CanShutdownOnCurrentThread();
// Non-blocking snapshot for QuitGuard: never acquires callback/service gates.
void LogShutdownProgress();

using ExitRequesterFn = bool (*)();
void SetExitRequester(ExitRequesterFn requester);
void LaunchUpdaterIfArmed();

void LogInfo(const char* fmt, ...);
void LogWarn(const char* fmt, ...);
void LogError(const char* fmt, ...);
// Host-only. Never crosses the plugin ABI; suppressed unless
// gakuloader.ini [log] level=debug.
void LogDebug(const char* fmt, ...);
std::filesystem::path LogPath();
std::filesystem::path ConfigPath();
const std::vector<LoadedPlugin>& GetLoadedPlugins();

#if defined(GAKULOADER_TEST_SEAMS)
// Compiled only by the host contract tests: the real poller owns a Win32 thread
// and would make key assertions non-deterministic.
namespace Hotkeys { struct PollContext; }
void DisableHotkeyPollerForTest();
// Runs exactly the production poll->dispatch path once; returns the F1 edge.
bool PumpHotkeysForTest(const Hotkeys::PollContext& context);
void SetHookEnableObserverForTest(void (*observer)(uint32_t enabledCount));
void FailHookEnableForTest(uint32_t oneBasedIndex);
void FailHookDisableForTest(void* target);
void SetPresentHookTargetForTest(void* target);
// Runs between the owner-acceptance check and the participant insert, inside
// the same critical section. The interleave test parks here while another
// thread retires the owner.
void SetActorEntryRegisterObserverForTest(void (*observer)());
// Production owner retirement (services, hotkeys, participants, hook leases).
void RetireOwnerForTest(void* owner);
#endif
}
