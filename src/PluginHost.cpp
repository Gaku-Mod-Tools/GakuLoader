// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#include "Host.hpp"
#include "GameDevice.hpp"
#include "HostContracts.hpp"
#include "HostConfig.hpp"
#include "LoaderVersion.h"
#include "LogLevel.hpp"
#include "ActorEntry.hpp"
#include "CameraCoordinator.hpp"
#include "SwingCoordinator.hpp"
#include "DesktopUi.hpp"
#include "DesktopDialogs.hpp"
#include "Hotkeys.hpp"
#include "Trace.hpp"
#include "CrashTrace.hpp"
#include "GakuProcessLifetimeHooks.h"
#include "GakuSharedHooks.h"
#include "GakuShadowPass.h"
#include "GakuLifecycle.h"
#include "PluginPaths.hpp"
#include "PluginMetadata.hpp"
#include "LanguageSettings.hpp"
#include "ManagerStrings.hpp"
#include <minhook.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <cstdio>
#include <cstdarg>
#include <atomic>
#include <algorithm>
#include <array>
#include <cwctype>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <cstring>

namespace GakuLoader {
namespace {
std::vector<std::wstring> g_pluginFiles;
std::vector<std::wstring> g_rejectedPluginFiles;
std::vector<std::wstring> g_auxiliaryFiles;
struct PluginOwner {
    std::string id;
    std::atomic_bool accepting{true};
    PluginPaths::State paths;
};
struct RegisteredService { PluginOwner* owner; std::vector<unsigned char> table; };
struct QueuedTask { PluginOwner* owner; GakuTaskFn callback; void* userData; };
struct alignas(16) HostHookSlot {
    uint8_t jmpOpcode[2];      // FF 25 (jmp qword ptr [rip + 2])
    uint8_t disp32[4];         // 02 00 00 00
    uint8_t pad[2];            // CC CC
    std::atomic<void*> detour; // +8: 8-byte aligned target detour
};
static_assert(sizeof(HostHookSlot) == 16);
static_assert(offsetof(HostHookSlot, detour) == 8);
static_assert(std::atomic<void*>::is_always_lock_free && sizeof(std::atomic<void*>) == 8);
struct HookLease {
    PluginOwner* owner{nullptr};
    void* detour{nullptr};
    void* original{nullptr};
    HostHookSlot* slot{nullptr};
    bool enabled{false};
    bool processLifetime{false};
    bool quarantined{false};
};
std::vector<LoadedPlugin> g_plugins;
// Owner tokens and loaded modules remain valid until process exit. Services
// cannot leave dangling code pointers through an unsupported hot-unload path.
std::vector<std::unique_ptr<PluginOwner>> g_owners;
PluginOwner g_hostOwner{"gakuloader", true};
std::recursive_mutex g_callbacks;
std::atomic_uint g_mainWaiters{0};
std::mutex g_servicesMutex, g_logMutex, g_pluginRegistryMutex, g_mgmtMutex;
std::wstring g_gameRootW, g_localRootW, g_pluginsRootW;
std::filesystem::path g_configPath, g_logPath;
std::vector<GakuPluginSummaryV1> g_pluginRegistry;
std::vector<GakuPluginFileEntryV1> g_pluginFileRegistry;
std::atomic<uint32_t> g_pluginConfigGeneration{0};
uint32_t g_pendingUpdateCount{0};
bool g_pendingCoreUpdater{false};
std::string g_pendingUpdateSummary;
std::atomic_bool g_updaterArmedOnExit{false};
std::atomic_bool g_updaterLaunched{false};
std::atomic<ExitRequesterFn> g_exitRequester{nullptr};
std::map<std::string, RegisteredService> g_services;
std::map<void*, HookLease> g_hooks;
std::vector<HostHookSlot*> g_freeHookSlots;
std::vector<void*> g_hookSlotPages;
std::deque<QueuedTask> g_tasks;
bool g_initialized = false, g_activated = false;

namespace {
constexpr size_t kMaxSwapChainSlots = 16;
enum class SwapChainKind : size_t { Present = 0, ResizeBuffers = 1, Present1 = 2, Count = 3 };

using SwapPresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using SwapResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using SwapPresent1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);

struct SwapChainSlot {
    PluginOwner* owner{nullptr};
    void* detour{nullptr};
    bool enabled{false};
    bool overlayTail{false};
    bool processLifetime{false};
};

struct SwapChainChannel {
    void* target{nullptr};
    void* realOriginal{nullptr};
    bool hookCreated{false};
    bool hookEnabled{false};
    bool deviceGuard{false}; // root remains armed even without plugin slots
    std::array<SwapChainSlot, kMaxSwapChainSlots> slots{};
    std::array<uint8_t, kMaxSwapChainSlots> order{};
    uint8_t orderCount{0};
};

struct SwapChainSnapshot {
    uint8_t count{0};
    std::array<uint8_t, kMaxSwapChainSlots> slotIds{};
    std::array<void*, kMaxSwapChainSlots> detours{};
    void* realOriginal{nullptr};
};

template <size_t KindIndex>
inline thread_local SwapChainSnapshot tl_swapChainSnapshot{};

std::array<SwapChainChannel, static_cast<size_t>(SwapChainKind::Count)> g_swapChannels{};
SRWLOCK g_swapChainLock = SRWLOCK_INIT;
std::once_flag g_swapChainProbeOnce;

template <size_t KindIndex>
struct ScopedSwapChainSnapshot {
    SwapChainSnapshot previous;
    explicit ScopedSwapChainSnapshot(const SwapChainSnapshot& current)
        : previous(tl_swapChainSnapshot<KindIndex>) {
        tl_swapChainSnapshot<KindIndex> = current;
    }
    ~ScopedSwapChainSnapshot() {
        tl_swapChainSnapshot<KindIndex> = previous;
    }
};

SwapChainSnapshot CaptureSwapChainSnapshot(size_t kindIndex) {
    SwapChainSnapshot snap{};
    AcquireSRWLockShared(&g_swapChainLock);
    const auto& ch = g_swapChannels[kindIndex];
    snap.realOriginal = ch.realOriginal;
    snap.count = ch.orderCount;
    for (uint8_t i = 0; i < ch.orderCount; ++i) {
        const uint8_t slotId = ch.order[i];
        snap.slotIds[i] = slotId;
        snap.detours[i] = ch.slots[slotId].detour;
    }
    ReleaseSRWLockShared(&g_swapChainLock);
    return snap;
}

void* NextSwapChainTarget(const SwapChainSnapshot& snap, uint8_t currentSlotId) {
    for (uint8_t i = 0; i < snap.count; ++i) {
        if (snap.slotIds[i] == currentSlotId) {
            return (i + 1 < snap.count) ? snap.detours[i + 1] : snap.realOriginal;
        }
    }
    return snap.realOriginal;
}

void ProtectUnityDevice(IDXGISwapChain* chain, const char* path) {
    HWND window = nullptr;
    const auto result = GameDevice::Protect(chain, window);
    using State = GameDevice::State;
    if (result == State::Protected || result == State::AlreadyProtected)
        LogInfo("[GameD3D11] %s hwnd=%p thread=%lu multithread before=%d after=1",
            path, static_cast<void*>(window), GetCurrentThreadId(), int(result == State::AlreadyProtected));
    else if (result == State::Unsupported || result == State::Failed)
        LogWarn("[GameD3D11] %s hwnd=%p multithread protection %s",
            path, static_cast<void*>(window), result == State::Unsupported ? "unsupported" : "failed");
}

HRESULT STDMETHODCALLTYPE RootSwapPresent(IDXGISwapChain* chain, UINT sync, UINT flags) {
    ProtectUnityDevice(chain, "Present");
    const auto snap = CaptureSwapChainSnapshot(static_cast<size_t>(SwapChainKind::Present));
    ScopedSwapChainSnapshot<static_cast<size_t>(SwapChainKind::Present)> scope(snap);
    void* entry = snap.count > 0 ? snap.detours[0] : snap.realOriginal;
    return entry ? reinterpret_cast<SwapPresentFn>(entry)(chain, sync, flags) : E_FAIL;
}

HRESULT STDMETHODCALLTYPE RootSwapResizeBuffers(
    IDXGISwapChain* chain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) {
    ProtectUnityDevice(chain, "ResizeBuffers");
    const auto snap = CaptureSwapChainSnapshot(static_cast<size_t>(SwapChainKind::ResizeBuffers));
    ScopedSwapChainSnapshot<static_cast<size_t>(SwapChainKind::ResizeBuffers)> scope(snap);
    void* entry = snap.count > 0 ? snap.detours[0] : snap.realOriginal;
    return entry ? reinterpret_cast<SwapResizeBuffersFn>(entry)(chain, count, width, height, format, flags) : E_FAIL;
}

HRESULT STDMETHODCALLTYPE RootSwapPresent1(
    IDXGISwapChain1* chain, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    ProtectUnityDevice(chain, "Present1");
    const auto snap = CaptureSwapChainSnapshot(static_cast<size_t>(SwapChainKind::Present1));
    ScopedSwapChainSnapshot<static_cast<size_t>(SwapChainKind::Present1)> scope(snap);
    void* entry = snap.count > 0 ? snap.detours[0] : snap.realOriginal;
    return entry ? reinterpret_cast<SwapPresent1Fn>(entry)(chain, sync, flags, params) : E_FAIL;
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE PresentChainStub(IDXGISwapChain* chain, UINT sync, UINT flags) {
    const auto& snap = tl_swapChainSnapshot<static_cast<size_t>(SwapChainKind::Present)>;
    void* next = NextSwapChainTarget(snap, static_cast<uint8_t>(Slot));
    return next ? reinterpret_cast<SwapPresentFn>(next)(chain, sync, flags) : E_FAIL;
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE ResizeBuffersChainStub(
    IDXGISwapChain* chain, UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags) {
    const auto& snap = tl_swapChainSnapshot<static_cast<size_t>(SwapChainKind::ResizeBuffers)>;
    void* next = NextSwapChainTarget(snap, static_cast<uint8_t>(Slot));
    return next ? reinterpret_cast<SwapResizeBuffersFn>(next)(chain, count, width, height, format, flags) : E_FAIL;
}

template <size_t Slot>
HRESULT STDMETHODCALLTYPE Present1ChainStub(
    IDXGISwapChain1* chain, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    const auto& snap = tl_swapChainSnapshot<static_cast<size_t>(SwapChainKind::Present1)>;
    void* next = NextSwapChainTarget(snap, static_cast<uint8_t>(Slot));
    return next ? reinterpret_cast<SwapPresent1Fn>(next)(chain, sync, flags, params) : E_FAIL;
}

template <size_t... Is>
std::array<void*, kMaxSwapChainSlots> MakePresentStubs(std::index_sequence<Is...>) {
    return { reinterpret_cast<void*>(&PresentChainStub<Is>)... };
}
template <size_t... Is>
std::array<void*, kMaxSwapChainSlots> MakeResizeStubs(std::index_sequence<Is...>) {
    return { reinterpret_cast<void*>(&ResizeBuffersChainStub<Is>)... };
}
template <size_t... Is>
std::array<void*, kMaxSwapChainSlots> MakePresent1Stubs(std::index_sequence<Is...>) {
    return { reinterpret_cast<void*>(&Present1ChainStub<Is>)... };
}

void* SwapChainStubFor(size_t kindIndex, size_t slotIndex) {
    static const auto kPresentStubs = MakePresentStubs(std::make_index_sequence<kMaxSwapChainSlots>{});
    static const auto kResizeStubs = MakeResizeStubs(std::make_index_sequence<kMaxSwapChainSlots>{});
    static const auto kPresent1Stubs = MakePresent1Stubs(std::make_index_sequence<kMaxSwapChainSlots>{});
    switch (kindIndex) {
        case static_cast<size_t>(SwapChainKind::Present): return kPresentStubs[slotIndex];
        case static_cast<size_t>(SwapChainKind::ResizeBuffers): return kResizeStubs[slotIndex];
        case static_cast<size_t>(SwapChainKind::Present1): return kPresent1Stubs[slotIndex];
        default: return nullptr;
    }
}

void* SwapChainRootDetourFor(size_t kindIndex) {
    switch (kindIndex) {
        case static_cast<size_t>(SwapChainKind::Present): return reinterpret_cast<void*>(&RootSwapPresent);
        case static_cast<size_t>(SwapChainKind::ResizeBuffers): return reinterpret_cast<void*>(&RootSwapResizeBuffers);
        case static_cast<size_t>(SwapChainKind::Present1): return reinterpret_cast<void*>(&RootSwapPresent1);
        default: return nullptr;
    }
}

bool MayBeSwapChainTarget(void* target) {
    if (!target) return false;
    HMODULE dxgiMod = GetModuleHandleW(L"dxgi.dll");
    HMODULE d3d11Mod = GetModuleHandleW(L"d3d11.dll");
    if (!dxgiMod || !d3d11Mod) return false;
    HMODULE targetMod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(target), &targetMod)) {
        return false;
    }
    return targetMod == dxgiMod || targetMod == d3d11Mod;
}

void ProbeSwapChainTargetsOnce() {
    std::call_once(g_swapChainProbeOnce, []() {
        HMODULE d3d11Mod = GetModuleHandleW(L"d3d11.dll");
        if (!d3d11Mod) return;
        const auto createFn = reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(
            GetProcAddress(d3d11Mod, "D3D11CreateDeviceAndSwapChain"));
        if (!createFn) return;
        HWND hwnd = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW,
            0, 0, 8, 8, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd) return;
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 1;
        desc.BufferDesc.Width = 8;
        desc.BufferDesc.Height = 8;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = hwnd;
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        IDXGISwapChain* chain = nullptr;
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
        HRESULT hr = createFn(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &desc, &chain, &device, &level, &context);
        if (FAILED(hr) || !chain) {
            hr = createFn(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                D3D11_SDK_VERSION, &desc, &chain, &device, &level, &context);
        }
        if (SUCCEEDED(hr) && chain) {
            void* const* vtable = *reinterpret_cast<void* const* const*>(chain);
            void* presentPtr = vtable[8];
            void* resizePtr = vtable[13];
            void* present1Ptr = nullptr;
            IDXGISwapChain1* chain1 = nullptr;
            if (SUCCEEDED(chain->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&chain1))) && chain1) {
                void* const* vtable1 = *reinterpret_cast<void* const* const*>(chain1);
                present1Ptr = vtable1[22];
                chain1->Release();
            }
            AcquireSRWLockExclusive(&g_swapChainLock);
            g_swapChannels[static_cast<size_t>(SwapChainKind::Present)].target = presentPtr;
            g_swapChannels[static_cast<size_t>(SwapChainKind::ResizeBuffers)].target = resizePtr;
            g_swapChannels[static_cast<size_t>(SwapChainKind::Present1)].target = present1Ptr;
            ReleaseSRWLockExclusive(&g_swapChainLock);
        }
        if (chain) chain->Release();
        if (context) context->Release();
        if (device) device->Release();
        DestroyWindow(hwnd);
    });
}

bool FindSwapChainChannel(void* target, size_t& outKindIndex) {
    if (!target) return false;
    AcquireSRWLockShared(&g_swapChainLock);
    for (size_t i = 0; i < g_swapChannels.size(); ++i) {
        if (g_swapChannels[i].target == target) {
            ReleaseSRWLockShared(&g_swapChainLock);
            outKindIndex = i;
            return true;
        }
    }
    ReleaseSRWLockShared(&g_swapChainLock);
    return false;
}

void RebuildSwapChainOrderLocked(SwapChainChannel& ch) {
    ch.orderCount = 0;
    for (uint8_t i = 0; i < kMaxSwapChainSlots; ++i) {
        if (ch.slots[i].owner && ch.slots[i].enabled && !ch.slots[i].overlayTail) {
            ch.order[ch.orderCount++] = i;
        }
    }
    for (uint8_t i = 0; i < kMaxSwapChainSlots; ++i) {
        if (ch.slots[i].owner && ch.slots[i].enabled && ch.slots[i].overlayTail) {
            ch.order[ch.orderCount++] = i;
        }
    }
}

bool ChannelHasEnabledSlotsLocked(const SwapChainChannel& ch) {
    return ch.orderCount > 0;
}

struct DiagnosticLogObserverEntry {
    PluginOwner* owner{nullptr};
    void* target{nullptr};
    GakuDiagnosticLogObserverFn fn{nullptr};
    void* userData{nullptr};
};
SRWLOCK g_logObserverLock = SRWLOCK_INIT;
std::vector<DiagnosticLogObserverEntry> g_logObservers;

void NoopDiagnosticLogSink(int32_t, int32_t, void*, void*, void*) {}

struct InputCaptureProbeEntry {
    PluginOwner* owner{nullptr};
    GakuInputCaptureProbeFn probe{nullptr};
    void* userData{nullptr};
};
std::vector<InputCaptureProbeEntry> g_inputCaptureProbes;

bool AnyExternalOverlayCapturesInput() {
    std::array<InputCaptureProbeEntry, 8> snapshot{};
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(g_servicesMutex);
        for (const auto& entry : g_inputCaptureProbes) {
            if (!entry.owner || !entry.owner->accepting || !entry.probe) continue;
            if (count < snapshot.size()) snapshot[count++] = entry;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        try {
            if (snapshot[i].probe(snapshot[i].userData) != 0) return true;
        } catch (...) {}
    }
    return false;
}
} // namespace
std::atomic_bool g_runtimeReady{false};
std::atomic_bool g_shutdownRequested{false};
// Published only while holding g_callbacks. The desktop shell must be able to
// copy status while a lifecycle callback holds that gate for several seconds.
std::atomic<std::shared_ptr<const DesktopHostSnapshot>> g_desktopSnapshot;
void RefreshDependencyTargetStates() {
    for (auto& plugin : g_plugins) {
        for (auto& dep : plugin.dependencies) {
            for (const auto& candidate : g_plugins) {
                if (candidate.id == dep.pluginId) {
                    dep.targetState = candidate.loadState;
                    if (!candidate.version.empty()) dep.actualVersion = candidate.version;
                    break;
                }
            }
        }
    }
}
template <size_t N>
void CopyFixedString(char (&dst)[N], const std::string& src) {
    std::memset(dst, 0, N);
    if (N == 0) return;
    const size_t count = (std::min)(src.size(), N - 1);
    if (count > 0) std::memcpy(dst, src.data(), count);
    dst[count] = '\0';
}
void SyncPluginRegistry() {
    std::vector<GakuPluginSummaryV1> entries;
    entries.reserve(g_plugins.size());
    std::vector<bool> hasWebPanels;
    hasWebPanels.reserve(g_plugins.size());
    for (const auto& plugin : g_plugins) {
        GakuWebPanelServiceV1 webPanel{};
        const bool hasWebPanel = plugin.handle != nullptr && !plugin.failed &&
            QueryWebPanelService(plugin.id.c_str(), &webPanel) == GAKU_OK;
        hasWebPanels.push_back(hasWebPanel);

        GakuPluginSummaryV1 summary{};
        summary.abiVersion = GAKU_PLUGINS_SERVICE_VERSION;
        summary.structSize = sizeof(GakuPluginSummaryV1);
        summary.state = static_cast<GakuPluginLoadState>(plugin.loadState);
        summary.hasMetadata = plugin.hasMetadata ? 1u : 0u;
        summary.hasRevision = plugin.hasRevision ? 1u : 0u;
        summary.revision = plugin.hasRevision ? plugin.revision : 0u;
        CopyFixedString(summary.id, plugin.id);
        CopyFixedString(summary.name, plugin.name);
        CopyFixedString(summary.version, plugin.version);
        CopyFixedString(summary.subVersion, plugin.subVersion);
        entries.push_back(summary);
    }

    auto narrowPathUtf8 = [](const std::wstring& wide) -> std::string {
        if (wide.empty()) return {};
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
            nullptr, 0, nullptr, nullptr);
        if (bytes <= 0) return {};
        std::string out(static_cast<size_t>(bytes), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), bytes,
            nullptr, nullptr);
        return out;
    };

    std::vector<GakuPluginFileEntryV1> fileEntries;
    fileEntries.reserve(g_pluginFiles.size() + g_auxiliaryFiles.size());
    for (const auto& filenameW : g_pluginFiles) {
        const std::string filenameUtf8 = narrowPathUtf8(filenameW);
        GakuPluginFileEntryV1 entry{};
        entry.abiVersion = GAKU_PLUGIN_MANAGEMENT_VERSION;
        entry.structSize = sizeof(GakuPluginFileEntryV1);
        CopyFixedString(entry.dllFilename, filenameUtf8);

        size_t matchedIdx = g_plugins.size();
        for (size_t i = 0; i < g_plugins.size(); ++i) {
            if (!g_plugins[i].dllFilename.empty() &&
                _stricmp(g_plugins[i].dllFilename.c_str(), filenameUtf8.c_str()) == 0) {
                matchedIdx = i;
                break;
            }
        }
        if (matchedIdx < g_plugins.size()) {
            const auto& plugin = g_plugins[matchedIdx];
            entry.state = static_cast<GakuPluginLoadState>(plugin.loadState);
            if (plugin.isSystemPlugin) entry.flags |= GAKU_PLUGIN_FILE_FLAG_SYSTEM_PLUGIN;
            if (hasWebPanels[matchedIdx]) entry.flags |= GAKU_PLUGIN_FILE_FLAG_HAS_WEB_PANEL;
            if (plugin.descriptor.onDesktopUi != nullptr) entry.flags |= GAKU_PLUGIN_FILE_FLAG_HAS_IMGUI_PANEL;
            CopyFixedString(entry.pluginId, plugin.id);
            CopyFixedString(entry.name, plugin.name);
            CopyFixedString(entry.version, plugin.version);
            CopyFixedString(entry.subVersion, plugin.subVersion);
            CopyFixedString(entry.statusReason,
                ManagerStrings::ResolveReason(plugin.statusReason, plugin.statusReasonCode));
            entry.hasRevision = plugin.hasRevision ? 1u : 0u;
            entry.revision = plugin.hasRevision ? plugin.revision : 0u;
        } else {
            const bool cfgEnabled = ReadConfigFlag(g_configPath, L"plugins", filenameW.c_str(), true);
            entry.state = cfgEnabled ? GAKU_PLUGIN_STATE_FAILED : GAKU_PLUGIN_STATE_DISABLED;
            CopyFixedString(entry.statusReason,
                ManagerStrings::Text(cfgEnabled
                    ? ManagerStrings::Key::StatusDiscoveryFailed
                    : ManagerStrings::Key::StatusDisabledInConfig));
        }
        fileEntries.push_back(entry);
    }
    for (const auto& auxW : g_auxiliaryFiles) {
        GakuPluginFileEntryV1 entry{};
        entry.abiVersion = GAKU_PLUGIN_MANAGEMENT_VERSION;
        entry.structSize = sizeof(GakuPluginFileEntryV1);
        entry.state = GAKU_PLUGIN_STATE_NOT_FOUND;
        entry.flags = GAKU_PLUGIN_FILE_FLAG_AUXILIARY;
        CopyFixedString(entry.dllFilename, narrowPathUtf8(auxW));
        CopyFixedString(entry.statusReason, ManagerStrings::Text(ManagerStrings::Key::StatusAuxiliaryDll));
        fileEntries.push_back(entry);
    }

    std::lock_guard<std::mutex> lock(g_pluginRegistryMutex);
    g_pluginRegistry = std::move(entries);
    g_pluginFileRegistry = std::move(fileEntries);
}
void PublishDesktopHostSnapshot() {
    auto result = std::make_shared<DesktopHostSnapshot>();
    result->runtimeReady = g_runtimeReady.load(std::memory_order_acquire);
    result->activated = g_activated;
    result->shuttingDown = g_shutdownRequested.load(std::memory_order_acquire);
    result->pluginFiles = g_pluginFiles;
    result->rejectedPluginFiles = g_rejectedPluginFiles;
    result->auxiliaryFiles = g_auxiliaryFiles;
    result->plugins.reserve(g_plugins.size());
    for (const auto& plugin : g_plugins) {
        GakuWebPanelServiceV1 webPanel{};
        const bool hasWebPanel = plugin.handle != nullptr && !plugin.failed &&
            QueryWebPanelService(plugin.id.c_str(), &webPanel) == GAKU_OK;
        DesktopPluginPanel panel;
        panel.id = plugin.id;
        panel.name = plugin.name;
        panel.version = plugin.version;
        panel.activated = plugin.activated;
        panel.runtimeReady = plugin.runtimeReady;
        panel.failed = plugin.failed;
        panel.hasPanel = plugin.handle != nullptr && !plugin.failed &&
            (plugin.descriptor.onDesktopUi != nullptr || hasWebPanel);
        panel.isSystemPlugin = plugin.isSystemPlugin;
        panel.loadState = plugin.loadState;
        panel.dllFilename = plugin.dllFilename;
        panel.statusReason = ManagerStrings::ResolveReason(plugin.statusReason, plugin.statusReasonCode);
        panel.statusReasonCode = plugin.statusReasonCode;
        panel.hasMetadata = plugin.hasMetadata;
        panel.originalAuthor = plugin.originalAuthor;
        panel.maintainers = plugin.maintainers;
        panel.subVersion = plugin.subVersion;
        panel.releaseChannel = plugin.releaseChannel;
        panel.summary = plugin.summary;
        panel.localizedSummaries = plugin.localizedSummaries;
        panel.repositoryUrl = plugin.repositoryUrl;
        panel.releaseUrl = plugin.releaseUrl;
        panel.issuesUrl = plugin.issuesUrl;
        panel.license = plugin.license;
        panel.minLoaderVersion = plugin.minLoaderVersion;
        panel.dependencies = plugin.dependencies;
        result->plugins.push_back(std::move(panel));
    }
    g_desktopSnapshot.store(std::move(result), std::memory_order_release);
}
// Only the irreversible exit path may defer patch removal to the final batch.
std::atomic_bool g_exitTeardown{false};
std::atomic_bool g_exitBatchStarted{false};
size_t g_deferredExitReleases = 0; // under g_servicesMutex
std::atomic<const char*> g_shutdownPhase{"not-started"};
std::atomic<const char*> g_shutdownPlugin{nullptr};
// Acceptance counters: only read by the trace summary, never by dispatch.
std::atomic<uint64_t> g_frameTicks{0}, g_actorTicks{0};
std::atomic<void*> g_lastActor{nullptr};
std::atomic<ULONGLONG> g_shutdownPhaseTick{0};
std::atomic<DWORD> g_mainThreadId{0};
// Log path is initialized in Initialize().
constexpr size_t kMaxTasks = 1024, kMaxServices = 64, kMaxServiceBytes = 65536;
HANDLE g_hotkeyThread = nullptr, g_hotkeyStopEvent = nullptr;
#if defined(GAKULOADER_TEST_SEAMS)
void (*g_hookEnableObserver)(uint32_t) = nullptr;
uint32_t g_hookEnableFailure = 0;
void* g_hookDisableFailure = nullptr;
void (*g_actorEntryRegisterObserver)() = nullptr;
#endif
std::atomic<DWORD> g_hotkeyThreadId{0};
std::atomic_bool g_hotkeyStop{false};

// Local wall clock with milliseconds and UTC offset, e.g.
// "2026-11-11T23:09:12.482+09:00". Windows-native only: GetLocalTime and
// GetTimeZoneInformation need no Unity, IL2CPP, CRT locale or main thread and
// stay valid for the earliest loader diagnostics.
void FormatLocalTimestamp(char* out, size_t outBytes) {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    TIME_ZONE_INFORMATION zone{};
    const DWORD zoneId = GetTimeZoneInformation(&zone);
    LONG bias = zone.Bias;
    if (zoneId == TIME_ZONE_ID_DAYLIGHT) bias += zone.DaylightBias;
    else if (zoneId == TIME_ZONE_ID_STANDARD) bias += zone.StandardBias;
    const LONG offset = -bias; // minutes east of UTC (local = UTC + offset)
    const char sign = offset < 0 ? '-' : '+';
    const unsigned long magnitude = static_cast<unsigned long>(offset < 0 ? -offset : offset);
    snprintf(out, outBytes, "%04u-%02u-%02uT%02u:%02u:%02u.%03u%c%02lu:%02lu",
        static_cast<unsigned>(local.wYear), static_cast<unsigned>(local.wMonth),
        static_cast<unsigned>(local.wDay), static_cast<unsigned>(local.wHour),
        static_cast<unsigned>(local.wMinute), static_cast<unsigned>(local.wSecond),
        static_cast<unsigned>(local.wMilliseconds), sign,
        magnitude / 60, magnitude % 60);
}

// One complete formatted line (no trailing newline) to the real console when
// present and to the private log file. The caller holds g_logMutex so the
// timestamp, source tag and message body can never interleave across threads.
//
// The file handle is kept open for the process lifetime instead of one
// _wfopen/_fclose per line. The previous shape paid a CreateFile per message:
// a single scene load that logged 60 errors also performed 60 opens, which is
// exactly where the stutter came from. Durability is preserved by flushing on
// every Warn/Error and otherwise every 64 lines or 250 ms.
FILE* g_logFile = nullptr;
int g_logLinesSinceFlush = 0;
ULONGLONG g_logLastFlushTick = 0;
bool g_logDisabled = false;

FILE* LogFileLocked() {
    if (g_logFile || g_logDisabled) return g_logFile;
    const auto path = g_logPath.empty() ? std::filesystem::path(L"GakuLoader/Logs/gakuloader.log") : g_logPath;
    g_logFile = _wfopen(path.c_str(), L"a");
    if (!g_logFile) g_logDisabled = true; // one failure is enough; never retry per line
    return g_logFile;
}
void FlushLogLocked(bool force) {
    if (!g_logFile) return;
    const ULONGLONG now = GetTickCount64();
    if (!force && g_logLinesSinceFlush < 64 && now - g_logLastFlushTick < 250) return;
    fflush(g_logFile);
    g_logLinesSinceFlush = 0;
    g_logLastFlushTick = now;
}
// Called once the host has finished stopping plugins. Anything that logs after
// this reopens the file in append mode, so a late QuitGuard line is not lost.
void CloseLog() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile) return;
    fflush(g_logFile);
    fclose(g_logFile);
    g_logFile = nullptr;
    g_logLinesSinceFlush = 0;
}
void WriteLineLocked(const std::string& line, LogLevel::Level level) {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD consoleMode = 0;
    if (out && out != INVALID_HANDLE_VALUE && GetConsoleMode(out, &consoleMode)) {
        DWORD written = 0;
        const std::string consoleLine = line + "\r\n";
        // A plain string crosses the ABI; percent characters never become a format.
        // A launcher may redirect stdout into Player.log or a reporting pipe.
        // Only an actual Console is an allowed sink, never stdout disk/pipe.
        const int count = MultiByteToWideChar(CP_UTF8, 0, consoleLine.data(), static_cast<int>(consoleLine.size()), nullptr, 0);
        if (count > 0) {
            std::wstring wide(static_cast<size_t>(count), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, consoleLine.data(), static_cast<int>(consoleLine.size()), wide.data(), count);
            WriteConsoleW(out, wide.data(), static_cast<DWORD>(wide.size()), &written, nullptr);
        }
    }
    if (FILE* file = LogFileLocked()) {
        fprintf(file, "%s\n", line.c_str());
        ++g_logLinesSinceFlush;
        // No subsequent frame is guaranteed to flush the last quit diagnostics.
        FlushLogLocked(level >= LogLevel::Level::Warn || g_exitTeardown.load(std::memory_order_relaxed));
    }
    // Never route mod diagnostics through Unity Debug, Player.log or a shared
    // OutputDebugString sink. Official reporting suppression is a separate hook.
}

// One record: "<local time> LEVEL [source] message". The level column sits
// between the timestamp and the source tag so every line states its own
// severity, whatever sink it lands in. Before this, only Warn and Error carried
// a marker (hidden in the tag as ":WARN"), so an Info record was indistinguishable
// from a record whose level nobody had set.
std::string FormatRecord(const char* timestamp, LogLevel::Level level, const char* tag, const char* message) {
    std::string line(timestamp);
    line += ' ';
    line += LogLevel::Token(level);
    line += " [";
    line += tag;
    line += "] ";
    line += message;
    return line;
}

// Written once per real host initialization. The log file is opened in append
// mode across runs, so every startup session gets one boundary block before
// any other line; the g_initialized guard in Initialize() keeps repeat
// initialization callbacks from duplicating it.
void WriteSessionStarted(LogLevel::Level level) {
    constexpr const char* kRule =
        "============================================================";
    std::lock_guard<std::mutex> lock(g_logMutex);
    char timestamp[40];
    FormatLocalTimestamp(timestamp, sizeof(timestamp));
    WriteLineLocked(FormatRecord(timestamp, LogLevel::Level::Info, "GakuLoader", kRule), LogLevel::Level::Info);
    WriteLineLocked(FormatRecord(timestamp, LogLevel::Level::Info, "GakuLoader", "Session started"), LogLevel::Level::Info);
    WriteLineLocked(FormatRecord(timestamp, LogLevel::Level::Info, "GakuLoader", kRule), LogLevel::Level::Info);
    // Always printed, whatever the threshold: a log that hides its own filter
    // makes every later "why is this missing" question unanswerable.
    char levelLine[96];
    snprintf(levelLine, sizeof(levelLine), "log level=%ls (gakuloader.ini [log] level)",
        LogLevel::Name(level));
    WriteLineLocked(FormatRecord(timestamp, LogLevel::Level::Info, "GakuLoader", levelLine), LogLevel::Level::Info);
    FlushLogLocked(true); // a session boundary must survive an immediate crash
}

void WriteToConsoleAndLog(LogLevel::Level level, const char* tag, const char* message) {
    if (!message) return;
    if (!LogLevel::Enabled(level)) return;
    std::lock_guard<std::mutex> lock(g_logMutex);
    char timestamp[40];
    FormatLocalTimestamp(timestamp, sizeof(timestamp));
    WriteLineLocked(FormatRecord(timestamp, level, tag, message), level);
}
void HostLogInfo(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Info, "GakuLoader", buffer);
}
void HostLogWarn(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Warn, "GakuLoader", buffer);
}
void HostLogError(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Error, "GakuLoader", buffer);
}
void HostLogDebug(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Debug, "GakuLoader", buffer);
}
void* GetGameAssembly() { return GetModuleHandleW(L"GameAssembly.dll"); }
void ServiceLog(void* context, GakuLogLevel level, const char* message) {
    // The wire enum keeps its three values. Debug is host-only and never
    // reaches this function, so an old plugin cannot send an unknown level.
    // The severity now travels in the record's level column, not in the tag.
    const auto mapped = level == GAKU_LOG_ERROR ? LogLevel::Level::Error :
        level == GAKU_LOG_WARNING ? LogLevel::Level::Warn : LogLevel::Level::Info;
    const auto* owner = static_cast<const PluginOwner*>(context);
    if (owner && !owner->id.empty()) {
        const std::string tag = "Plugin:" + owner->id;
        WriteToConsoleAndLog(mapped, tag.c_str(), message);
        return;
    }
    WriteToConsoleAndLog(mapped, "Plugin", message);
}
uint32_t IsMainThread(void*) {
    const DWORD thread = g_mainThreadId.load(std::memory_order_acquire);
    return thread != 0 && thread == GetCurrentThreadId();
}
GakuStatus Enqueue(void* context, GakuTaskFn callback, void* userData) {
    if (!context || !callback) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    if (g_tasks.size() >= kMaxTasks) return GAKU_E_LIMIT;
    g_tasks.push_back({owner, callback, userData});
    return GAKU_OK;
}
GakuStatus EnsureSwapChainHookLocked(size_t kindIndex) {
    auto& ch = g_swapChannels[kindIndex];
    if (!ch.hookCreated) {
        const auto initialized = MH_Initialize();
        if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) return GAKU_E_INTERNAL;
        void* trampoline = nullptr;
        const auto created = MH_CreateHook(ch.target, SwapChainRootDetourFor(kindIndex), &trampoline);
        if (created == MH_ERROR_ALREADY_CREATED) return GAKU_E_CONFLICT;
        if (created != MH_OK) return GAKU_E_INTERNAL;
        AcquireSRWLockExclusive(&g_swapChainLock);
        ch.realOriginal = trampoline;
        ch.hookCreated = true;
        ReleaseSRWLockExclusive(&g_swapChainLock);
    }
    return GAKU_OK;
}
GakuStatus AcquireSwapChainHookLocked(
    PluginOwner* owner, size_t kindIndex, void* detour, void** original, bool overlayTail, bool processLifetime) {
    auto& ch = g_swapChannels[kindIndex];
    int existingIndex = -1;
    int freeIndex = -1;
    for (int i = 0; i < static_cast<int>(kMaxSwapChainSlots); ++i) {
        if (ch.slots[i].owner == owner) { existingIndex = i; break; }
        if (!ch.slots[i].owner && freeIndex < 0) freeIndex = i;
    }
    const int slotIndex = existingIndex >= 0 ? existingIndex : freeIndex;
    if (slotIndex < 0) return GAKU_E_LIMIT;
    if (existingIndex >= 0 && ch.slots[slotIndex].enabled) return GAKU_E_CONFLICT;
    const auto created = EnsureSwapChainHookLocked(kindIndex);
    if (created != GAKU_OK) return created;
    *original = SwapChainStubFor(kindIndex, static_cast<size_t>(slotIndex));
    {
        AcquireSRWLockExclusive(&g_swapChainLock);
        auto& slot = ch.slots[slotIndex];
        slot.owner = owner;
        slot.detour = detour;
        slot.overlayTail = overlayTail;
        slot.processLifetime = slot.processLifetime || processLifetime;
        slot.enabled = true;
        RebuildSwapChainOrderLocked(ch);
        ReleaseSRWLockExclusive(&g_swapChainLock);
    }
    if (!ch.hookEnabled) {
        if (MH_EnableHook(ch.target) != MH_OK) {
            AcquireSRWLockExclusive(&g_swapChainLock);
            ch.slots[slotIndex].enabled = false;
            if (existingIndex < 0) ch.slots[slotIndex] = {};
            RebuildSwapChainOrderLocked(ch);
            ReleaseSRWLockExclusive(&g_swapChainLock);
            return GAKU_E_INTERNAL;
        }
        ch.hookEnabled = true;
    }
    return GAKU_OK;
}
HostHookSlot* AllocateHookSlotLocked() {
    if (g_freeHookSlots.empty()) {
        constexpr size_t kPageSize = 4096;
        void* page = VirtualAlloc(nullptr, kPageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!page) return nullptr;
        g_hookSlotPages.push_back(page);
        auto* base = static_cast<uint8_t*>(page);
        const size_t count = kPageSize / sizeof(HostHookSlot);
        g_freeHookSlots.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            auto* slot = new (base + i * sizeof(HostHookSlot)) HostHookSlot{
                {0xFF, 0x25}, {0x02, 0x00, 0x00, 0x00}, {0xCC, 0xCC}, {nullptr}
            };
            g_freeHookSlots.push_back(slot);
        }
        FlushInstructionCache(GetCurrentProcess(), page, kPageSize);
    }
    HostHookSlot* slot = g_freeHookSlots.back();
    g_freeHookSlots.pop_back();
    slot->detour.store(nullptr, std::memory_order_release);
    return slot;
}
void FreeUnusedHookSlotLocked(HostHookSlot* slot) {
    if (!slot) return;
    slot->detour.store(nullptr, std::memory_order_release);
    g_freeHookSlots.push_back(slot);
}
bool IsExecutableAddressLocal(const void* address) noexcept {
    if (!address) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(address, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    constexpr DWORD kExecFlags =
        PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return mbi.State == MEM_COMMIT && (mbi.Protect & kExecFlags) != 0;
}
MH_STATUS DisableHookTarget(void* target) {
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_hookDisableFailure && g_hookDisableFailure == target) {
        return MH_ERROR_MEMORY_PROTECT;
    }
#endif
    return MH_DisableHook(target);
}
void BypassHookLeaseLocked(HookLease& lease) {
    // The relay and its original trampoline both live until process exit.
    // Redirect new calls now, even if the final patch operation fails. Already
    // dispatched calls have the same lifetime rules as an ordinary release.
    if (lease.slot) lease.slot->detour.store(lease.original, std::memory_order_release);
    lease.owner = nullptr;
    lease.detour = nullptr;
    // Keep enabled true while the patch is still installed, so the exit batch
    // can find it. The absent owner prevents a second logical release.
}
void DisarmHookLeaseLocked(HookLease& lease) {
    BypassHookLeaseLocked(lease);
    lease.enabled = false;
    lease.processLifetime = false;
}
void QuarantineHookLeaseLocked(HookLease& lease) {
    lease.quarantined = true;
    lease.enabled = true;
    lease.owner = nullptr;
    lease.detour = nullptr;
    lease.processLifetime = true;
    if (lease.slot) lease.slot->detour.store(lease.original, std::memory_order_release);
}
GakuStatus AcquireHookImpl(void* context, void* target, void* detour, void** original, bool processLifetime) {
    if (!context || !target || !detour || !original) return GAKU_E_INVALID_ARGUMENT;
    if (MayBeSwapChainTarget(target)) ProbeSwapChainTargetsOnce();
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting || g_exitTeardown.load(std::memory_order_acquire)) return GAKU_E_SHUTTING_DOWN;
    size_t swapKindIndex = 0;
    if (FindSwapChainChannel(target, swapKindIndex)) {
        return AcquireSwapChainHookLocked(owner, swapKindIndex, detour, original, false, processLifetime);
    }
    const auto previous = g_hooks.find(target);
    if (previous != g_hooks.end()) {
        auto& lease = previous->second;
        if (lease.quarantined) {
            HostLogWarn("[Hooks] quarantined hook conflict acquiring %p for '%s'",
                target, owner->id.c_str());
            return GAKU_E_CONFLICT;
        }
        if (lease.enabled) {
            HostLogWarn("[Hooks] conflict acquiring %p for '%s' (held by '%s', enabled=1)",
                target, owner->id.c_str(), lease.owner ? lease.owner->id.c_str() : "?");
            return GAKU_E_CONFLICT;
        }
        if (!IsExecutableAddressLocal(detour)) return GAKU_E_INTERNAL;
        // Disabled or retired entry: rebind its host relay slot without MH_RemoveHook.
        lease.slot->detour.store(detour, std::memory_order_release);
        *original = lease.original;
        if (MH_EnableHook(target) != MH_OK) {
            DisarmHookLeaseLocked(lease);
            return GAKU_E_INTERNAL;
        }
        lease.owner = owner;
        lease.detour = detour;
        lease.enabled = true;
        lease.processLifetime = processLifetime;
        return GAKU_OK;
    }
    if (!IsExecutableAddressLocal(detour)) return GAKU_E_INTERNAL;
    const auto initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) return GAKU_E_INTERNAL;
    HostHookSlot* slot = AllocateHookSlotLocked();
    if (!slot) return GAKU_E_INTERNAL;
    slot->detour.store(detour, std::memory_order_release);
    void* trampoline = nullptr;
    const auto created = MH_CreateHook(target, slot, &trampoline);
    if (created == MH_ERROR_ALREADY_CREATED) {
        FreeUnusedHookSlotLocked(slot);
        HostLogWarn("[Hooks] foreign hook conflict acquiring %p for '%s' (MH_ERROR_ALREADY_CREATED)",
            target, owner->id.c_str());
        return GAKU_E_CONFLICT;
    }
    if (created != MH_OK) {
        FreeUnusedHookSlotLocked(slot);
        return GAKU_E_INTERNAL;
    }
    // Publish the trampoline before patched code can enter its detour.
    *original = trampoline;
    if (MH_EnableHook(target) != MH_OK) {
        MH_RemoveHook(target);
        FreeUnusedHookSlotLocked(slot);
        return GAKU_E_INTERNAL;
    }
    g_hooks.emplace(target, HookLease{owner, detour, trampoline, slot, true, processLifetime});
    return GAKU_OK;
}
GakuStatus AcquireHook(void* context, void* target, void* detour, void** original) {
    return AcquireHookImpl(context, target, detour, original, false);
}
GakuStatus AcquireBatch(void* context, uint32_t count, const GakuHookRequest* requests) {
    if (!context || !requests || !count || count > 256) return GAKU_E_INVALID_ARGUMENT;
    for (uint32_t i = 0; i < count; ++i) {
        if (requests[i].target && MayBeSwapChainTarget(requests[i].target)) {
            ProbeSwapChainTargetsOnce();
            break;
        }
    }
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting || g_exitTeardown.load(std::memory_order_acquire)) return GAKU_E_SHUTTING_DOWN;
    struct ClassifiedRequest {
        bool isSwapChain{false};
        size_t swapKindIndex{0};
        int slotIndex{-1};
        bool slotWasNew{false};
    };
    std::vector<ClassifiedRequest> classified(count);
    // Validate the whole batch before creating anything or changing outputs.
    for (uint32_t i = 0; i < count; ++i) {
        const auto& r = requests[i];
        if (!r.target || !r.detour || !r.original) return GAKU_E_INVALID_ARGUMENT;
        for (uint32_t j = 0; j < i; ++j)
            if (requests[j].target == r.target || requests[j].original == r.original)
                return GAKU_E_INVALID_ARGUMENT;
        if (FindSwapChainChannel(r.target, classified[i].swapKindIndex)) {
            classified[i].isSwapChain = true;
            const auto& ch = g_swapChannels[classified[i].swapKindIndex];
            int existing = -1, freeIdx = -1;
            for (int s = 0; s < static_cast<int>(kMaxSwapChainSlots); ++s) {
                if (ch.slots[s].owner == owner) { existing = s; break; }
                if (!ch.slots[s].owner && freeIdx < 0) freeIdx = s;
            }
            const int chosen = existing >= 0 ? existing : freeIdx;
            if (chosen < 0) return GAKU_E_LIMIT;
            if (existing >= 0 && ch.slots[chosen].enabled) return GAKU_E_CONFLICT;
            classified[i].slotIndex = chosen;
            classified[i].slotWasNew = (existing < 0);
            continue;
        }
        const auto found = g_hooks.find(r.target);
        if (found != g_hooks.end()) {
            if (found->second.quarantined) {
                HostLogWarn("[Hooks] quarantined hook conflict acquiring %p for '%s'",
                    r.target, owner->id.c_str());
                return GAKU_E_CONFLICT;
            }
            if (found->second.enabled) return GAKU_E_CONFLICT;
        }
    }
    const auto initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) return GAKU_E_INTERNAL;
    struct Prepared {
        void* target;
        void* detour;
        void* original;
        HostHookSlot* slot;
        bool created;
        bool isSwapChain;
        size_t swapKindIndex;
    };
    std::vector<Prepared> prepared;
    prepared.reserve(count);
    auto rollbackPrepared = [&]() {
        for (const auto& p : prepared) {
            if (p.created) {
                MH_RemoveHook(p.target);
                if (p.isSwapChain) {
                    AcquireSRWLockExclusive(&g_swapChainLock);
                    g_swapChannels[p.swapKindIndex].hookCreated = false;
                    g_swapChannels[p.swapKindIndex].realOriginal = nullptr;
                    ReleaseSRWLockExclusive(&g_swapChainLock);
                } else {
                    FreeUnusedHookSlotLocked(p.slot);
                }
            }
        }
    };
    for (uint32_t i = 0; i < count; ++i) {
        const auto& r = requests[i];
        if (classified[i].isSwapChain) {
            auto& ch = g_swapChannels[classified[i].swapKindIndex];
            bool createdNow = false;
            if (!ch.hookCreated) {
                void* trampoline = nullptr;
                const auto status = MH_CreateHook(r.target, SwapChainRootDetourFor(classified[i].swapKindIndex), &trampoline);
                if (status != MH_OK) {
                    rollbackPrepared();
                    return status == MH_ERROR_ALREADY_CREATED ? GAKU_E_CONFLICT : GAKU_E_INTERNAL;
                }
                AcquireSRWLockExclusive(&g_swapChainLock);
                ch.realOriginal = trampoline;
                ch.hookCreated = true;
                ReleaseSRWLockExclusive(&g_swapChainLock);
                createdNow = true;
            }
            void* stub = SwapChainStubFor(classified[i].swapKindIndex, static_cast<size_t>(classified[i].slotIndex));
            prepared.push_back({r.target, r.detour, stub, nullptr, createdNow, true, classified[i].swapKindIndex});
            continue;
        }
        if (!IsExecutableAddressLocal(r.detour)) {
            rollbackPrepared();
            return GAKU_E_INTERNAL;
        }
        const auto found = g_hooks.find(r.target);
        void* original = found == g_hooks.end() ? nullptr : found->second.original;
        HostHookSlot* slot = found == g_hooks.end() ? nullptr : found->second.slot;
        if (found == g_hooks.end()) {
            slot = AllocateHookSlotLocked();
            if (!slot) {
                rollbackPrepared();
                return GAKU_E_INTERNAL;
            }
            slot->detour.store(r.detour, std::memory_order_release);
            const auto status = MH_CreateHook(r.target, slot, &original);
            if (status != MH_OK) {
                FreeUnusedHookSlotLocked(slot);
                rollbackPrepared();
                return status == MH_ERROR_ALREADY_CREATED ? GAKU_E_CONFLICT : GAKU_E_INTERNAL;
            }
        }
        prepared.push_back({r.target, r.detour, original, slot, found == g_hooks.end(), false, 0});
    }
    // From this point reservations and every trampoline are process-lifetime.
    // Publish *all* originals before enabling the first patched instruction.
    std::vector<void*> enableTargets;
    std::vector<void*> enableDetours;
    std::vector<size_t> enabledSwapIndices;
    enableTargets.reserve(count);
    enableDetours.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& p = prepared[i];
        *requests[i].original = p.original;
        if (p.isSwapChain) {
            auto& ch = g_swapChannels[p.swapKindIndex];
            AcquireSRWLockExclusive(&g_swapChainLock);
            auto& slot = ch.slots[classified[i].slotIndex];
            slot.owner = owner;
            slot.detour = requests[i].detour;
            slot.overlayTail = false;
            slot.enabled = true;
            RebuildSwapChainOrderLocked(ch);
            ReleaseSRWLockExclusive(&g_swapChainLock);
            enabledSwapIndices.push_back(i);
            if (!ch.hookEnabled) {
                enableTargets.push_back(p.target);
                enableDetours.push_back(nullptr);
            }
        } else {
            p.slot->detour.store(p.detour, std::memory_order_release);
            if (p.created) {
                g_hooks.emplace(p.target, HookLease{nullptr, nullptr, p.original, p.slot, false, false});
            }
            enableTargets.push_back(p.target);
            enableDetours.push_back(p.detour);
        }
    }
    auto rollbackSwapSlots = [&]() {
        AcquireSRWLockExclusive(&g_swapChainLock);
        for (size_t idx : enabledSwapIndices) {
            auto& ch = g_swapChannels[classified[idx].swapKindIndex];
            auto& slot = ch.slots[classified[idx].slotIndex];
            slot.enabled = false;
            if (classified[idx].slotWasNew) slot = {};
            RebuildSwapChainOrderLocked(ch);
        }
        ReleaseSRWLockExclusive(&g_swapChainLock);
    };
    auto rollbackAttemptedTarget = [&](void* targetPtr, bool wasEnabled) {
        size_t kindIdx = 0;
        if (FindSwapChainChannel(targetPtr, kindIdx)) {
            if (wasEnabled) {
                const auto disabled = DisableHookTarget(targetPtr);
                if (disabled == MH_OK || disabled == MH_ERROR_DISABLED) {
                    g_swapChannels[kindIdx].hookEnabled = false;
                }
            }
            return;
        }
        auto found = g_hooks.find(targetPtr);
        if (found == g_hooks.end()) return;
        auto& lease = found->second;
        if (wasEnabled) {
            const auto disabled = DisableHookTarget(targetPtr);
            if (disabled == MH_OK || disabled == MH_ERROR_DISABLED) {
                DisarmHookLeaseLocked(lease);
            } else {
                QuarantineHookLeaseLocked(lease);
                HostLogError("[Hooks] failed disabling %p during batch rollback for '%s' (status=%d); slot quarantined with pass-through to original",
                    targetPtr, owner->id.c_str(), static_cast<int>(disabled));
            }
        } else {
            DisarmHookLeaseLocked(lease);
        }
    };
#if defined(GAKULOADER_TEST_SEAMS)
    for (uint32_t i = 0; i < static_cast<uint32_t>(enableTargets.size()); ++i) {
        const auto status = g_hookEnableFailure == i + 1 ? MH_ERROR_MEMORY_PROTECT
                                                        : MH_EnableHook(enableTargets[i]);
        if (status != MH_OK) {
            for (uint32_t j = 0; j < i; ++j) {
                rollbackAttemptedTarget(enableTargets[j], true);
            }
            for (uint32_t k = i; k < static_cast<uint32_t>(enableTargets.size()); ++k) {
                rollbackAttemptedTarget(enableTargets[k], false);
            }
            rollbackSwapSlots();
            return GAKU_E_INTERNAL;
        }
        size_t kindIdx = 0;
        if (FindSwapChainChannel(enableTargets[i], kindIdx)) {
            g_swapChannels[kindIdx].hookEnabled = true;
        } else {
            auto& lease = g_hooks.at(enableTargets[i]);
            lease.owner = owner;
            lease.detour = enableDetours[i];
            lease.enabled = true;
            lease.processLifetime = false;
        }
        if (g_hookEnableObserver) g_hookEnableObserver(i + 1);
    }
#else
    if (!enableTargets.empty() &&
        MH_EnableHooks(enableTargets.data(), static_cast<UINT32>(enableTargets.size())) != MH_OK) {
        for (void* targetPtr : enableTargets) {
            rollbackAttemptedTarget(targetPtr, true);
        }
        rollbackSwapSlots();
        return GAKU_E_INTERNAL;
    }
    for (size_t i = 0; i < enableTargets.size(); ++i) {
        void* targetPtr = enableTargets[i];
        size_t kindIdx = 0;
        if (FindSwapChainChannel(targetPtr, kindIdx)) {
            g_swapChannels[kindIdx].hookEnabled = true;
        } else {
            auto& lease = g_hooks.at(targetPtr);
            lease.owner = owner;
            lease.detour = enableDetours[i];
            lease.enabled = true;
            lease.processLifetime = false;
        }
    }
#endif
    return GAKU_OK;
}
GakuStatus ReleaseHook(void* context, void* target) {
    if (!context || !target) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    size_t swapKindIndex = 0;
    if (FindSwapChainChannel(target, swapKindIndex)) {
        auto& ch = g_swapChannels[swapKindIndex];
        int foundIdx = -1;
        for (int i = 0; i < static_cast<int>(kMaxSwapChainSlots); ++i) {
            if (ch.slots[i].owner == context) { foundIdx = i; break; }
        }
        if (foundIdx < 0) return GAKU_E_UNAVAILABLE;
        if (ch.slots[foundIdx].processLifetime && context != &g_hostOwner) return GAKU_E_CONFLICT;
        bool shouldDisableTarget = false;
        {
            AcquireSRWLockExclusive(&g_swapChainLock);
            ch.slots[foundIdx].enabled = false;
            RebuildSwapChainOrderLocked(ch);
            shouldDisableTarget = ch.hookEnabled && !ch.deviceGuard && !ChannelHasEnabledSlotsLocked(ch);
            ReleaseSRWLockExclusive(&g_swapChainLock);
        }
        // Updating the order above already removes this participant from new
        // snapshots. Leave the empty channel routing to its real original.
        if (shouldDisableTarget && !ch.slots[foundIdx].processLifetime &&
            g_exitTeardown.load(std::memory_order_acquire)) {
            ++g_deferredExitReleases;
        } else if (shouldDisableTarget) {
            const auto status = DisableHookTarget(target);
            if (status != MH_OK && status != MH_ERROR_DISABLED) return GAKU_E_INTERNAL;
            ch.hookEnabled = false;
        }
        return GAKU_OK;
    }
    const auto found = g_hooks.find(target);
    if (found == g_hooks.end()) return GAKU_E_UNAVAILABLE;
    if (!found->second.owner && !found->second.quarantined) return GAKU_E_UNAVAILABLE;
    if (found->second.owner != context) return GAKU_E_CONFLICT;
    if (found->second.processLifetime && found->second.owner != &g_hostOwner) return GAKU_E_CONFLICT;
    // Keep trampoline and relay slot alive until process exit: disabling a hook
    // does not prove another thread has returned from its trampoline yet, while
    // clearing ownership allows another plugin to safely reclaim and rebind the slot.
    if (found->second.enabled && !found->second.processLifetime &&
        g_exitTeardown.load(std::memory_order_acquire)) {
        BypassHookLeaseLocked(found->second);
        ++g_deferredExitReleases;
        return GAKU_OK;
    }
    if (found->second.enabled) {
        const auto status = DisableHookTarget(target);
        if (status != MH_OK && status != MH_ERROR_DISABLED) return GAKU_E_INTERNAL;
    }
    DisarmHookLeaseLocked(found->second);
    return GAKU_OK;
}
GakuStatus RetainOwnedHooks(void* context, uint32_t count, void* const* targets) {
    if (!context || !targets || count == 0 || count > 256) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    const bool knownOwner = std::any_of(g_owners.begin(), g_owners.end(), [owner](const auto& candidate) {
        return candidate.get() == owner;
    });
    if (!knownOwner) return GAKU_E_INVALID_ARGUMENT;
    if (!owner->accepting || g_exitTeardown.load(std::memory_order_acquire) ||
        g_shutdownRequested.load(std::memory_order_acquire)) return GAKU_E_SHUTTING_DOWN;
    // Validate every entry under the same owner lock before promoting any.
    // No patching, allocation or detour execution is needed for this operation.
    for (uint32_t i = 0; i < count; ++i) {
        if (!targets[i]) return GAKU_E_INVALID_ARGUMENT;
        for (uint32_t j = 0; j < i; ++j)
            if (targets[j] == targets[i]) return GAKU_E_INVALID_ARGUMENT;
        const auto found = g_hooks.find(targets[i]);
        if (found == g_hooks.end()) return GAKU_E_UNAVAILABLE;
        if (!found->second.enabled || !found->second.owner) return GAKU_E_UNAVAILABLE;
        if (found->second.owner != owner) return GAKU_E_CONFLICT;
    }
    for (uint32_t i = 0; i < count; ++i) g_hooks.at(targets[i]).processLifetime = true;
    return GAKU_OK;
}
void RetireOwner(PluginOwner* owner) {
    if (!owner) return;
    const auto started = GetTickCount64();
    // Mark closed before removing bindings; registration uses the same mutex.
    { std::lock_guard<std::mutex> lock(g_servicesMutex); owner->accepting = false; }
    owner->paths.Retire();
    DesktopDialogs::CancelOwner(owner);
    Hotkeys::RetireOwner(owner);
    ActorEntry::RetireOwner(owner);
    RenderFrame::RetireOwner(owner);
    RenderCoord::RetireOwner(owner, owner->id.c_str());
    ShadowPass::RetireOwner(owner, owner->id.c_str());
    CameraCoord::RetireOwner(owner, owner->id.c_str());
    SwingPhysics::RetireOwner(owner, owner->id.c_str());
    SwingPolicy::RetireOwner(owner, owner->id.c_str());
    size_t hooksLeft = 0;
    {
        std::lock_guard<std::mutex> lock(g_servicesMutex);
        owner->accepting = false;
        for (auto it = g_services.begin(); it != g_services.end();) {
            if (it->second.owner == owner) it = g_services.erase(it); else ++it;
        }
        g_tasks.erase(std::remove_if(g_tasks.begin(), g_tasks.end(), [owner](const QueuedTask& task) {
            return task.owner == owner;
        }), g_tasks.end());
        // During exit every lease is disabled in one pass by
        // DisableOwnedHooksForExit; disabling them here would freeze the
        // process once per target (hundreds for a translation plugin).
        for (auto& [target, lease] : g_hooks) {
            if (lease.owner != owner) continue;
            if (lease.enabled) ++hooksLeft;
            if (lease.enabled && !lease.processLifetime) {
                if (g_exitTeardown.load(std::memory_order_acquire)) {
                    BypassHookLeaseLocked(lease);
                    continue;
                }
                const auto status = DisableHookTarget(target);
                if (status == MH_OK || status == MH_ERROR_DISABLED) {
                    DisarmHookLeaseLocked(lease);
                } else {
                    QuarantineHookLeaseLocked(lease);
                    HostLogError("[Hooks] failed disabling %p while retiring '%s' (status=%d); slot quarantined with pass-through to original",
                        target, owner->id.c_str(), static_cast<int>(status));
                }
            } else if (!lease.enabled) {
                DisarmHookLeaseLocked(lease);
            }
        }
        g_inputCaptureProbes.erase(
            std::remove_if(g_inputCaptureProbes.begin(), g_inputCaptureProbes.end(),
                [owner](const InputCaptureProbeEntry& entry) { return entry.owner == owner; }),
            g_inputCaptureProbes.end());
        for (auto& ch : g_swapChannels) {
            bool changed = false;
            bool shouldDisableTarget = false;
            AcquireSRWLockExclusive(&g_swapChainLock);
            for (auto& slot : ch.slots) {
                if (slot.owner != owner) continue;
                if (slot.enabled) {
                    ++hooksLeft;
                    if (!slot.processLifetime) {
                        slot.enabled = false;
                        changed = true;
                    }
                }
            }
            if (changed) {
                RebuildSwapChainOrderLocked(ch);
                shouldDisableTarget = ch.hookEnabled && !ch.deviceGuard && !ChannelHasEnabledSlotsLocked(ch);
            }
            ReleaseSRWLockExclusive(&g_swapChainLock);
            if (shouldDisableTarget && ch.target && !g_exitTeardown.load(std::memory_order_acquire)) {
                const auto status = DisableHookTarget(ch.target);
                if (status == MH_OK || status == MH_ERROR_DISABLED) ch.hookEnabled = false;
            }
        }
    }
    {
        AcquireSRWLockExclusive(&g_logObserverLock);
        g_logObservers.erase(
            std::remove_if(g_logObservers.begin(), g_logObservers.end(),
                [owner](const DiagnosticLogObserverEntry& entry) { return entry.owner == owner; }),
            g_logObservers.end());
        ReleaseSRWLockExclusive(&g_logObserverLock);
    }
    // Teardown evidence: nothing owned by this plugin may remain registered.
    HostLogInfo("[Owner] retired %s; actor_entries_left=%zu hotkey_rows_left=%zu services_left=%zu "
        "hook_leases_left=%zu retire_ms=%llu",
        owner->id.c_str(), ActorEntry::Count(), Hotkeys::Snapshot().size(), g_services.size(),
        hooksLeft, static_cast<unsigned long long>(GetTickCount64() - started));
}
GakuStatus RegisterService(void* context, const char* name, uint32_t size, const void* table) {
    if (!context || !name || !name[0] || !table || strlen(name) > 127) return GAKU_E_INVALID_ARGUMENT;
    if (size < sizeof(GakuServiceHeader) || size > kMaxServiceBytes) return GAKU_E_SIZE;
    GakuServiceHeader header{}; memcpy(&header, table, sizeof(header));
    if (header.structSize != size) return GAKU_E_SIZE;
    if (!header.abiVersion) return GAKU_E_VERSION;
    if (strncmp(name, "gakuloader.", 11) == 0) return GAKU_E_CONFLICT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    if (g_services.count(name)) return GAKU_E_CONFLICT;
    if (g_services.size() >= kMaxServices) return GAKU_E_LIMIT;
    const auto* first = static_cast<const unsigned char*>(table);
    g_services.emplace(name, RegisteredService{owner, std::vector<unsigned char>(first, first + size)});
    return GAKU_OK;
}
GakuStatus RegisterHotkey(void* context, const GakuHotkeyBinding* binding) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    const auto status = Hotkeys::Register(context, owner->id.c_str(), binding);
    if (status == GAKU_E_CONFLICT && binding && binding->virtualKey == Hotkeys::kManagerKey) {
        HostLogWarn("[Hotkeys] %s: F1 is reserved by the manager; binding %s refused", owner->id.c_str(),
            binding->actionId ? binding->actionId : "?");
    }
    return status;
}
GakuStatus UnregisterHotkey(void* context, const char* actionId) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    return Hotkeys::Unregister(context, actionId);
}
GakuStatus RegisterActorEntry(void* context, const GakuActorEntryBinding* binding) {
    if (!context || !binding) return GAKU_E_INVALID_ARGUMENT;
    // Hold the owner lock across the check *and* the insert. RetireOwner clears
    // `accepting` under this same mutex before ActorEntry::RetireOwner runs, so
    // a registration either lands before retirement (and is then retired with
    // the owner) or sees the closed flag. Checking and then inserting in a
    // separate critical section allowed both to interleave and left a retired
    // owner's callback holding already-invalid userData.
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    if (!static_cast<PluginOwner*>(context)->accepting) return GAKU_E_SHUTTING_DOWN;
#if defined(GAKULOADER_TEST_SEAMS)
    // Runs inside the critical section on purpose: a regression that splits the
    // check and the insert into two sections lets the observer's owner retire
    // first, which the interleave test detects as a surviving participant.
    if (g_actorEntryRegisterObserver) g_actorEntryRegisterObserver();
#endif
    return ActorEntry::Register(context, binding);
}
GakuStatus UnregisterActorEntry(void* context, uint32_t phase) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    return ActorEntry::Unregister(context, phase);
}
GakuStatus RegisterRenderFrameObserver(void* context, const GakuRenderFrameBinding* binding) {
    if (!context || !binding) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    if (!static_cast<PluginOwner*>(context)->accepting) return GAKU_E_SHUTTING_DOWN;
    return RenderFrame::Register(context, binding);
}
GakuStatus UnregisterRenderFrameObserver(void* context) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    return RenderFrame::Unregister(context);
}
uint32_t GetRenderFrameHookStatus() {
    return static_cast<uint32_t>(RenderFrame::GetHookState());
}
GakuStatus RequestPluginPanel(void* context) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    return DesktopUi::RequestShowPanel(owner->id.c_str());
}
GakuStatus SetFileDropTarget(void* context, const GakuFileDropTarget* target) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    try { return DesktopUi::SetFileDropTarget(owner->id.c_str(), target); }
    catch (...) { return GAKU_E_INTERNAL; }
}
GakuStatus PollFileDrop(void* context, uint32_t size, GakuFileDropResult* result,
    uint32_t capacity, char* paths) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    return DesktopUi::PollFileDrop(owner->id.c_str(), size, result, capacity, paths);
}
GakuStatus PeekFileDrag(void* context, uint32_t size, GakuFileDragState* state,
    uint32_t capacity, char* paths) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    return DesktopUi::PeekFileDrag(owner->id.c_str(), size, state, capacity, paths);
}
PluginOwner* FindPathOwner(void* context) {
    // Owner objects live until exit. Only borrow a pointer under the registry
    // lock, then use the owner's own path lock for filesystem operations.
    std::lock_guard lock(g_servicesMutex);
    const auto found = std::find_if(g_owners.begin(), g_owners.end(), [context](const auto& owner) {
        return owner.get() == context;
    });
    return found == g_owners.end() ? nullptr : found->get();
}
GakuStatus GetPathRoot(void* context, GakuPathKind kind, wchar_t* output, uint32_t capacity, uint32_t* required) {
    try {
        auto* owner = FindPathOwner(context);
        if (!owner) return GAKU_E_INVALID_ARGUMENT;
        if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
        return owner->paths.GetRoot(kind, output, capacity, required);
    } catch (...) { return GAKU_E_INTERNAL; }
}
GakuStatus EnsurePathRoot(void* context, GakuPathKind kind) {
    try {
        auto* owner = FindPathOwner(context);
        if (!owner) return GAKU_E_INVALID_ARGUMENT;
        if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
        std::error_code error;
        const auto status = owner->paths.EnsureRoot(kind, error);
        if (error) HostLogWarn("[Paths] owner=%s category=%u create failed OS=%d (%s)",
            owner->id.c_str(), kind, error.value(), error.category().name());
        return status;
    } catch (...) {
        try { HostLogWarn("[Paths] category=%u create failed with an internal exception", kind); } catch (...) {}
        return GAKU_E_INTERNAL;
    }
}
uint32_t OwnerIsStopping(void* context) {
    const auto* owner = static_cast<const PluginOwner*>(context);
    return !owner || g_shutdownRequested.load(std::memory_order_acquire) ||
        !owner->accepting.load(std::memory_order_acquire) ? 1u : 0u;
}
GakuStatus GetHostInfo(uint32_t outputSize, GakuHostInfoV1* output) {
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuHostInfoV1)) return GAKU_E_SIZE;
    GakuHostInfoV1 info{};
    info.abiVersion = GAKU_PLUGINS_SERVICE_VERSION;
    info.structSize = sizeof(GakuHostInfoV1);
    info.pluginAbiVersion = GAKU_ABI_VERSION;
    {
        std::lock_guard<std::mutex> lock(g_pluginRegistryMutex);
        info.pluginCount = static_cast<uint32_t>(g_pluginRegistry.size());
    }
    CopyFixedString(info.loaderVersion, GAKULOADER_VERSION_STRING);
    std::memcpy(output, &info, sizeof(info));
    return GAKU_OK;
}
GakuStatus FindPlugin(const char* pluginId, uint32_t outputSize, GakuPluginSummaryV1* output) {
    if (!pluginId || !pluginId[0] || !output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < GAKU_PLUGINS_SUMMARY_V1_BASE_SIZE) return GAKU_E_SIZE;
    const size_t copySize = (outputSize >= sizeof(GakuPluginSummaryV1))
        ? sizeof(GakuPluginSummaryV1)
        : GAKU_PLUGINS_SUMMARY_V1_BASE_SIZE;
    GakuPluginSummaryV1 summary{};
    summary.abiVersion = GAKU_PLUGINS_SERVICE_VERSION;
    summary.state = GAKU_PLUGIN_STATE_NOT_FOUND;
    {
        std::lock_guard<std::mutex> lock(g_pluginRegistryMutex);
        for (const auto& entry : g_pluginRegistry) {
            if (std::strcmp(entry.id, pluginId) == 0) {
                summary = entry;
                break;
            }
        }
    }
    summary.structSize = static_cast<uint32_t>(copySize);
    std::memcpy(output, &summary, copySize);
    return GAKU_OK;
}
GakuStatus GetPluginAt(uint32_t index, uint32_t outputSize, GakuPluginSummaryV1* output) {
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < GAKU_PLUGINS_SUMMARY_V1_BASE_SIZE) return GAKU_E_SIZE;
    const size_t copySize = (outputSize >= sizeof(GakuPluginSummaryV1))
        ? sizeof(GakuPluginSummaryV1)
        : GAKU_PLUGINS_SUMMARY_V1_BASE_SIZE;
    GakuPluginSummaryV1 summary{};
    {
        std::lock_guard<std::mutex> lock(g_pluginRegistryMutex);
        if (index >= g_pluginRegistry.size()) return GAKU_E_INVALID_ARGUMENT;
        summary = g_pluginRegistry[index];
    }
    summary.structSize = static_cast<uint32_t>(copySize);
    std::memcpy(output, &summary, copySize);
    return GAKU_OK;
}
std::string NarrowPathLocal(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), bytes,
        nullptr, nullptr);
    return out;
}
std::wstring WidenPathLocal(const char* utf8) {
    if (!utf8 || !utf8[0]) return {};
    const int len = static_cast<int>(std::strlen(utf8));
    const int chars = MultiByteToWideChar(CP_UTF8, 0, utf8, len, nullptr, 0);
    if (chars <= 0) return {};
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8, len, out.data(), chars);
    return out;
}
bool IsValidSafeDllFilename(const char* dllFilename) {
    if (!dllFilename || !dllFilename[0]) return false;
    const size_t len = std::strlen(dllFilename);
    if (len < 5 || len > 255) return false;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(dllFilename[i]);
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    if (std::strcmp(dllFilename, ".") == 0 || std::strcmp(dllFilename, "..") == 0) return false;
    return _stricmp(dllFilename + (len - 4), ".dll") == 0;
}
bool ContainsPendingCoreUpdateInStaging(const std::filesystem::path& localRoot) {
    std::error_code ec;
    const auto pendingPath = localRoot / L"Staging" / L"pending-updates.json";
    if (!std::filesystem::is_regular_file(pendingPath, ec)) return false;
    std::ifstream in(pendingPath, std::ios::binary);
    if (!in) return false;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return content.find("\"requiresCoreUpdater\":true") != std::string::npos ||
           content.find("\"requiresCoreUpdater\": true") != std::string::npos ||
           content.find("\"kind\":\"loader\"") != std::string::npos ||
           content.find("\"kind\": \"loader\"") != std::string::npos;
}
GakuStatus MgmtGetHostBuildInfo(uint32_t outputSize, GakuHostBuildInfoV1* output) {
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < sizeof(GakuHostBuildInfoV1)) return GAKU_E_SIZE;
    const auto localRoot = std::filesystem::path(g_localRootW);
    const auto stagingRoot = localRoot / L"Staging";
    const auto updaterPath = localRoot / L"tools" / L"GakuUpdater.exe";
    std::error_code ec;
    const bool updaterExists = !g_localRootW.empty() && std::filesystem::is_regular_file(updaterPath, ec);

    GakuHostBuildInfoV1 info{};
    info.abiVersion = GAKU_PLUGIN_MANAGEMENT_VERSION;
    info.structSize = sizeof(GakuHostBuildInfoV1);
    info.pluginAbiVersion = GAKU_ABI_VERSION;
    info.updaterPresent = updaterExists ? 1u : 0u;
    {
        std::lock_guard<std::mutex> lock(g_mgmtMutex);
        info.pendingUpdateCount = g_pendingUpdateCount;
    }
    info.updaterArmedOnExit = g_updaterArmedOnExit.load(std::memory_order_acquire) ? 1u : 0u;
    CopyFixedString(info.loaderVersion, GAKULOADER_VERSION_STRING);
    CopyFixedString(info.gameRoot, NarrowPathLocal(g_gameRootW));
    CopyFixedString(info.localRoot, NarrowPathLocal(g_localRootW));
    CopyFixedString(info.pluginsRoot, NarrowPathLocal(g_pluginsRootW));
    CopyFixedString(info.stagingRoot, g_localRootW.empty() ? std::string{} : NarrowPathLocal(stagingRoot.wstring()));
    CopyFixedString(info.updaterPath, g_localRootW.empty() ? std::string{} : NarrowPathLocal(updaterPath.wstring()));
    std::memcpy(output, &info, sizeof(info));
    return GAKU_OK;
}
GakuStatus MgmtGetPluginFileCount(uint32_t* outCount) {
    if (!outCount) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_pluginRegistryMutex);
    *outCount = static_cast<uint32_t>(g_pluginFileRegistry.size());
    return GAKU_OK;
}
GakuStatus MgmtGetPluginFileAt(uint32_t index, uint32_t outputSize, GakuPluginFileEntryV1* output) {
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    if (outputSize < GAKU_PLUGIN_FILE_ENTRY_V1_BASE_SIZE) return GAKU_E_SIZE;
    const size_t copySize = (outputSize >= sizeof(GakuPluginFileEntryV1))
        ? sizeof(GakuPluginFileEntryV1)
        : GAKU_PLUGIN_FILE_ENTRY_V1_BASE_SIZE;
    GakuPluginFileEntryV1 entry{};
    {
        std::lock_guard<std::mutex> lock(g_pluginRegistryMutex);
        if (index >= g_pluginFileRegistry.size()) return GAKU_E_INVALID_ARGUMENT;
        entry = g_pluginFileRegistry[index];
    }
    if ((entry.flags & GAKU_PLUGIN_FILE_FLAG_AUXILIARY) == 0 && !g_configPath.empty()) {
        const std::wstring wideName = WidenPathLocal(entry.dllFilename);
        if (!wideName.empty() && ReadConfigFlag(g_configPath, L"plugins", wideName.c_str(), true)) {
            entry.flags |= GAKU_PLUGIN_FILE_FLAG_CONFIGURED_ENABLED;
        } else {
            entry.flags &= ~GAKU_PLUGIN_FILE_FLAG_CONFIGURED_ENABLED;
        }
    }
    entry.structSize = static_cast<uint32_t>(copySize);
    std::memcpy(output, &entry, copySize);
    return GAKU_OK;
}
GakuStatus MgmtSetPluginEnabled(const char* dllFilename, uint32_t enabled) {
    if (!IsValidSafeDllFilename(dllFilename) || g_configPath.empty()) return GAKU_E_INVALID_ARGUMENT;
    const std::wstring wideName = WidenPathLocal(dllFilename);
    if (wideName.empty()) return GAKU_E_INVALID_ARGUMENT;
    {
        std::lock_guard<std::mutex> lock(g_mgmtMutex);
        if (!WriteConfigValue(g_configPath, L"plugins", wideName.c_str(),
                enabled != 0 ? L"true" : L"false")) {
            return GAKU_E_INTERNAL;
        }
    }
    g_pluginConfigGeneration.fetch_add(1, std::memory_order_acq_rel);
    return GAKU_OK;
}
GakuStatus MgmtSetPendingUpdateBanner(uint32_t pendingCount, uint32_t requiresCoreUpdater, const char* summaryUtf8) {
    std::lock_guard<std::mutex> lock(g_mgmtMutex);
    g_pendingUpdateCount = pendingCount;
    g_pendingCoreUpdater = (requiresCoreUpdater != 0);
    if (summaryUtf8 && summaryUtf8[0]) {
        std::string s(summaryUtf8);
        if (s.size() > 256) s.resize(256);
        g_pendingUpdateSummary = std::move(s);
    } else {
        g_pendingUpdateSummary.clear();
    }
    return GAKU_OK;
}
GakuStatus MgmtArmUpdaterOnExit(uint32_t armed) {
    g_updaterArmedOnExit.store(armed != 0, std::memory_order_release);
    return GAKU_OK;
}
GakuStatus MgmtRequestExitAndApplyUpdates(uint32_t launchUpdaterOnExit) {
    if (launchUpdaterOnExit != 0) {
        g_updaterArmedOnExit.store(true, std::memory_order_release);
    }
    const auto requester = g_exitRequester.load(std::memory_order_acquire);
    if (!requester) return GAKU_E_UNAVAILABLE;
    return requester() ? GAKU_OK : GAKU_E_UNAVAILABLE;
}
GakuStatus AcquireSharedSwapChainHook(
    void* context, void* target, void* detour, void** original, uint32_t flags) {
    if (!context || !target || !detour || !original) return GAKU_E_INVALID_ARGUMENT;
    if (MayBeSwapChainTarget(target)) ProbeSwapChainTargetsOnce();
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting || g_exitTeardown.load(std::memory_order_acquire)) return GAKU_E_SHUTTING_DOWN;
    size_t swapKindIndex = 0;
    if (!FindSwapChainChannel(target, swapKindIndex)) return GAKU_E_UNAVAILABLE;
    const bool overlayTail = (flags & GAKU_SHARED_SWAPCHAIN_OVERLAY_TAIL) != 0;
    return AcquireSwapChainHookLocked(owner, swapKindIndex, detour, original, overlayTail, false);
}
GakuStatus ReleaseSharedSwapChainHook(void* context, void* target) {
    if (!context || !target) return GAKU_E_INVALID_ARGUMENT;
    size_t unusedKind = 0;
    if (!FindSwapChainChannel(target, unusedKind)) return GAKU_E_UNAVAILABLE;
    return ReleaseHook(context, target);
}
GakuStatus RegisterDiagnosticLogObserver(
    void* context, void* target, GakuDiagnosticLogObserverFn observer, void* userData, void** noopOriginalOut) {
    if (!context || !target || !observer || !noopOriginalOut) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    const auto found = g_hooks.find(target);
    if (found == g_hooks.end() || found->second.owner != &g_hostOwner ||
        !found->second.processLifetime || !found->second.enabled) {
        return GAKU_E_UNAVAILABLE;
    }
    {
        AcquireSRWLockExclusive(&g_logObserverLock);
        bool updated = false;
        for (auto& entry : g_logObservers) {
            if (entry.owner == owner && entry.target == target) {
                entry.fn = observer;
                entry.userData = userData;
                updated = true;
                break;
            }
        }
        if (!updated) g_logObservers.push_back({owner, target, observer, userData});
        ReleaseSRWLockExclusive(&g_logObserverLock);
    }
    *noopOriginalOut = reinterpret_cast<void*>(&NoopDiagnosticLogSink);
    return GAKU_OK;
}
GakuStatus UnregisterDiagnosticLogObserver(void* context) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    auto* owner = static_cast<PluginOwner*>(context);
    AcquireSRWLockExclusive(&g_logObserverLock);
    g_logObservers.erase(
        std::remove_if(g_logObservers.begin(), g_logObservers.end(),
            [owner](const DiagnosticLogObserverEntry& entry) { return entry.owner == owner; }),
        g_logObservers.end());
    ReleaseSRWLockExclusive(&g_logObserverLock);
    return GAKU_OK;
}
GakuStatus RegisterInputCaptureProbe(void* context, GakuInputCaptureProbeFn probe, void* userData) {
    if (!context || !probe) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
    for (auto& entry : g_inputCaptureProbes) {
        if (entry.owner == owner) {
            entry.probe = probe;
            entry.userData = userData;
            return GAKU_OK;
        }
    }
    g_inputCaptureProbes.push_back({owner, probe, userData});
    return GAKU_OK;
}
GakuStatus UnregisterInputCaptureProbe(void* context) {
    if (!context) return GAKU_E_INVALID_ARGUMENT;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    auto* owner = static_cast<PluginOwner*>(context);
    g_inputCaptureProbes.erase(
        std::remove_if(g_inputCaptureProbes.begin(), g_inputCaptureProbes.end(),
            [owner](const InputCaptureProbeEntry& entry) { return entry.owner == owner; }),
        g_inputCaptureProbes.end());
    return GAKU_OK;
}
GakuStatus QueryService(void* context, const char* name, uint32_t version, uint32_t size, void* output) {
    if (!context || !name || !name[0] || !output) return GAKU_E_INVALID_ARGUMENT;
    // Built-in tables contain no mutable plugin-domain state. Each owner gets
    // its own lease/queue token instead of a global unscoped control surface.
    if (strcmp(name, GAKU_SERVICE_LOG) == 0) {
        const GakuLogService table{GAKU_SERVICE_VERSION, sizeof(GakuLogService), context, ServiceLog};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_RUNTIME) == 0) {
        const GakuRuntimeService table{GAKU_SERVICE_VERSION, sizeof(GakuRuntimeService), g_gameRootW.c_str(),
            g_localRootW.c_str(), g_pluginsRootW.c_str(), GetGameAssembly};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_LANGUAGE) == 0) {
        return CopyServiceTable(&LanguageSettings::kService, sizeof(LanguageSettings::kService), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_LIFECYCLE) == 0) {
        const GakuLifecycleServiceV1 table{GAKU_LIFECYCLE_VERSION, sizeof(GakuLifecycleServiceV1),
            context, OwnerIsStopping};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_PATHS) == 0) {
        try {
            auto* owner = FindPathOwner(context);
            if (!owner) return GAKU_E_INVALID_ARGUMENT;
            if (!owner->accepting) return GAKU_E_SHUTTING_DOWN;
            const auto status = owner->paths.Status();
            if (status != GAKU_OK) return status;
            const GakuPathsV1 table{GAKU_PATHS_VERSION, sizeof(GakuPathsV1), context, GetPathRoot, EnsurePathRoot};
            return CopyServiceTable(&table, sizeof(table), version, size, output);
        } catch (...) { return GAKU_E_INTERNAL; }
    }
    if (strcmp(name, GAKU_SERVICE_MAIN_THREAD) == 0) {
        const GakuMainThreadService table{GAKU_SERVICE_VERSION, sizeof(GakuMainThreadService), context,
            Enqueue, IsMainThread};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_HOOKS) == 0) {
        const GakuHookService table{GAKU_SERVICE_VERSION, sizeof(GakuHookService), context, AcquireHook, ReleaseHook, AcquireBatch};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_PROCESS_LIFETIME_HOOKS) == 0) {
        const GakuProcessLifetimeHooksV1 table{GAKU_PROCESS_LIFETIME_HOOKS_VERSION,
            sizeof(GakuProcessLifetimeHooksV1), context, RetainOwnedHooks};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_DESKTOP_UI) == 0) {
        const auto* table = DesktopUi::GetService();
        return table ? CopyServiceTable(table, sizeof(*table), version, size, output) : GAKU_E_UNAVAILABLE;
    }
    if (strcmp(name, GAKU_SERVICE_APPEARANCE) == 0) {
        const auto* table = DesktopUi::GetAppearanceService();
        return table ? CopyServiceTable(table, sizeof(*table), version, size, output) : GAKU_E_UNAVAILABLE;
    }
    if (strcmp(name, GAKU_SERVICE_DESKTOP_WINDOW) == 0) {
        const auto* table = DesktopUi::GetWindowService();
        if (!table) return GAKU_E_UNAVAILABLE;
        auto bound = *table;
        bound.context = context;
        bound.requestShow = RequestPluginPanel;
        return CopyServiceTable(&bound, sizeof(bound), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_FILE_DIALOG) == 0) {
        const auto table = DesktopDialogs::ServiceForOwner(context);
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_FILE_DROP) == 0) {
        const GakuFileDropService table{GAKU_FILE_DROP_VERSION, sizeof(GakuFileDropService),
            context, SetFileDropTarget, PollFileDrop};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_FILE_DRAG) == 0) {
        // Separate optional table so GakuFileDropService keeps its frozen size
        // and already built plugins keep querying the drop service unchanged.
        const GakuFileDragService table{GAKU_FILE_DRAG_VERSION, sizeof(GakuFileDragService),
            context, PeekFileDrag};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_HOTKEYS) == 0) {
        const GakuHotkeyService table{GAKU_SERVICE_VERSION, sizeof(GakuHotkeyService), context,
            RegisterHotkey, UnregisterHotkey};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_ACTOR_ENTRY) == 0) {
        const GakuActorEntryService table{GAKU_SERVICE_VERSION, sizeof(GakuActorEntryService), context,
            RegisterActorEntry, UnregisterActorEntry};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_RENDER_FRAME) == 0) {
        const GakuRenderFrameService table{GAKU_SERVICE_VERSION, sizeof(GakuRenderFrameService), context,
            RegisterRenderFrameObserver, UnregisterRenderFrameObserver};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_RENDER_FRAME_STATUS) == 0) {
        const GakuRenderFrameStatusService table{GAKU_SERVICE_VERSION, sizeof(GakuRenderFrameStatusService),
            GetRenderFrameHookStatus};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_PLUGINS) == 0) {
        const GakuPluginsServiceV1 table{GAKU_PLUGINS_SERVICE_VERSION, sizeof(GakuPluginsServiceV1),
            GetHostInfo, FindPlugin, GetPluginAt};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_PLUGIN_MANAGEMENT) == 0) {
        const GakuPluginManagementServiceV1 table{
            GAKU_PLUGIN_MANAGEMENT_VERSION, sizeof(GakuPluginManagementServiceV1),
            MgmtGetHostBuildInfo, MgmtGetPluginFileCount, MgmtGetPluginFileAt,
            MgmtSetPluginEnabled, MgmtSetPendingUpdateBanner,
            MgmtArmUpdaterOnExit, MgmtRequestExitAndApplyUpdates};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_SHARED_HOOKS) == 0) {
        const GakuSharedHooksV1 table{GAKU_SHARED_HOOKS_VERSION, sizeof(GakuSharedHooksV1), context,
            AcquireSharedSwapChainHook, ReleaseSharedSwapChainHook,
            RegisterDiagnosticLogObserver, UnregisterDiagnosticLogObserver,
            RegisterInputCaptureProbe, UnregisterInputCaptureProbe};
        return CopyServiceTable(&table, sizeof(table), version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_CAMERA) == 0) {
        if (!IsOwnerAccepting(context)) return GAKU_E_SHUTTING_DOWN;
        return CameraCoord::GetCameraService(context, version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_CAMERA_AUTHORITY) == 0) {
        if (!IsOwnerAccepting(context)) return GAKU_E_SHUTTING_DOWN;
        return CameraCoord::GetAuthorityService(context, version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_RENDER_COORDINATION) == 0) {
        if (!IsOwnerAccepting(context)) return GAKU_E_SHUTTING_DOWN;
        return RenderCoord::GetService(context, version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_SHADOW_PASS) == 0) {
        if (!IsOwnerAccepting(context)) return GAKU_E_SHUTTING_DOWN;
        return ShadowPass::GetService(context, version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_SWING_PHYSICS) == 0) {
        if (!IsOwnerAccepting(context)) return GAKU_E_SHUTTING_DOWN;
        return SwingPhysics::GetService(context, version, size, output);
    }
    if (strcmp(name, GAKU_SERVICE_SWING_POLICY) == 0) {
        if (!IsOwnerAccepting(context)) return GAKU_E_SHUTTING_DOWN;
        return SwingPolicy::GetService(context, version, size, output);
    }
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    if (!static_cast<PluginOwner*>(context)->accepting) return GAKU_E_SHUTTING_DOWN;
    const auto found = g_services.find(name);
    if (found == g_services.end()) return GAKU_E_UNAVAILABLE;
    return CopyServiceTable(found->second.table.data(), static_cast<uint32_t>(found->second.table.size()),
        version, size, output);
}
void DrainTasks() {
    std::deque<QueuedTask> tasks;
    { std::lock_guard<std::mutex> lock(g_servicesMutex); tasks.swap(g_tasks); }
    // The batch is finite: tasks enqueued by a task wait until a later frame.
    for (const auto& task : tasks) {
        bool accepting;
        { std::lock_guard<std::mutex> lock(g_servicesMutex); accepting = task.owner->accepting; }
        if (accepting) {
            try { task.callback(task.userData); }
            catch (...) { HostLogError("Queued plugin callback threw across ABI: %s", task.owner->id.c_str()); }
        }
    }
}

// --- Hotkey poller -----------------------------------------------------------
// One dedicated thread owns key edges. Dispatch is enqueued onto the Unity main
// thread, never run here: plugin hotkey callbacks follow the same threading
// contract as onTick. The manager toggle is UI-only and never waits for a frame.
struct HotkeyTask { GakuHotkeyFn callback; void* userData; };
void RunHotkeyTask(void* data) {
    auto* task = static_cast<HotkeyTask*>(data);
    try { task->callback(task->userData); }
    catch (...) { HostLogError("Hotkey callback threw across ABI"); }
    delete task;
}
bool ReadKey(uint32_t virtualKey) { return (GetAsyncKeyState(static_cast<int>(virtualKey)) & 0x8000) != 0; }
void DispatchHotkey(const Hotkeys::Action& action) {
    if (g_shutdownRequested.load(std::memory_order_acquire)) return;
    auto* task = new HotkeyTask{action.callback, action.userData};
    if (Enqueue(action.owner, RunHotkeyTask, task) != GAKU_OK) delete task;
}
DWORD WINAPI HotkeyPoller(LPVOID) {
    g_hotkeyThreadId.store(GetCurrentThreadId(), std::memory_order_release);
    Hotkeys::PollContext context{};
    context.isKeyDown = ReadKey;
    Hotkeys::PollResult result;
    while (!g_hotkeyStop.load(std::memory_order_acquire)) {
        const HWND foreground = GetForegroundWindow();
        DWORD foregroundPid = 0;
        if (foreground) GetWindowThreadProcessId(foreground, &foregroundPid);
        const bool ours = foregroundPid != 0 && foregroundPid == GetCurrentProcessId();
        const auto* window = DesktopUi::GetWindowService();
        const HWND hostWindow = window && window->getWindow ? static_cast<HWND>(window->getWindow()) : nullptr;
        wchar_t foregroundClass[64]{};
        if (foreground) GetClassNameW(foreground, foregroundClass, 64);
        const bool foregroundIsHostOrChild = hostWindow &&
            (foreground == hostWindow || GetAncestor(foreground, GA_ROOT) == hostWindow);
        // Same-process Shell dialogs are not game input targets. Suppress both
        // plugin actions and F1 there, while still tracking physical edges.
        context.foregroundOwnedByThisProcess = ours &&
            (foregroundIsHostOrChild || lstrcmpW(foregroundClass, L"UnityWndClass") == 0);
        // Text fields inside the control window consume letter keys; F1 and
        // game-side hotkeys stay inert so typing never triggers a plugin action.
        const bool foregroundIsUnity = ours && lstrcmpW(foregroundClass, L"UnityWndClass") == 0;
        context.hostWindowWantsTextInput = ours &&
            ((foregroundIsHostOrChild && DesktopUi::WantsTextInput()) ||
             (foregroundIsUnity && AnyExternalOverlayCapturesInput()));
        Hotkeys::Poll(context, result);
        if (result.managerToggle) DesktopUi::ToggleManager();
        for (const auto& action : result.actions) DispatchHotkey(action);
        if (g_hotkeyStopEvent) WaitForSingleObject(g_hotkeyStopEvent, 12);
        else Sleep(12);
    }
    return 0;
}
#if defined(GAKULOADER_TEST_SEAMS)
std::atomic_bool g_hotkeyPollerDisabled{false};
#endif
void StartHotkeyPoller() {
    if (g_hotkeyThread) return;
#if defined(GAKULOADER_TEST_SEAMS)
    if (g_hotkeyPollerDisabled.load(std::memory_order_acquire)) return;
#endif
    g_hotkeyStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_hotkeyStop.store(false, std::memory_order_release);
    g_hotkeyThread = CreateThread(nullptr, 0, HotkeyPoller, nullptr, 0, nullptr);
    if (!g_hotkeyThread) HostLogWarn("[Hotkeys] poller thread unavailable; only the manager key is lost");
}
void StopHotkeyPoller() {
    g_hotkeyStop.store(true, std::memory_order_release);
    if (g_hotkeyStopEvent) SetEvent(g_hotkeyStopEvent);
    if (g_hotkeyThread && GetCurrentThreadId() != g_hotkeyThreadId.load(std::memory_order_acquire)) {
        const DWORD wait = WaitForSingleObject(g_hotkeyThread, 2000);
        CloseHandle(g_hotkeyThread);
        g_hotkeyThread = nullptr;
        if (wait != WAIT_OBJECT_0) HostLogWarn("[Hotkeys] poller did not stop within 2s; edges stop immediately");
    }
    if (g_hotkeyStopEvent) { CloseHandle(g_hotkeyStopEvent); g_hotkeyStopEvent = nullptr; }
}

void ShutdownOnMainThread() {
    g_shutdownRequested = true;
    PublishDesktopHostSnapshot();
    const auto started = GetTickCount64();
    g_shutdownPhaseTick.store(started, std::memory_order_relaxed);
    g_shutdownPhase.store("cancel-owner-work", std::memory_order_release);
    HostLogInfo("[Shutdown] begin main-thread teardown thread=%lu plugins=%zu", GetCurrentThreadId(), g_plugins.size());
    // Stop accepting work before callbacks. Shutdown may release hooks, but new
    // tasks and provider registrations must not outlive this boundary.
    { std::lock_guard<std::mutex> lock(g_servicesMutex);
      for (const auto& owner : g_owners) owner->accepting = false;
      g_tasks.clear(); }
    for (auto it = g_plugins.rbegin(); it != g_plugins.rend(); ++it) {
        if (!it->activated || it->failed) {
            if (it->owner) RetireOwner(static_cast<PluginOwner*>(it->owner));
            continue;
        }
        const auto pluginStarted = GetTickCount64();
        g_shutdownPlugin.store(it->id.c_str(), std::memory_order_relaxed);
        g_shutdownPhaseTick.store(pluginStarted, std::memory_order_relaxed);
        g_shutdownPhase.store("plugin-callback", std::memory_order_release);
        HostLogInfo("[Shutdown] begin plugin=%s", it->name.c_str());
        try {
            if (it->descriptor.shutdown) it->descriptor.shutdown(it->state);
        } catch (...) { HostLogError("Plugin shutdown threw across ABI: %s", it->name.c_str()); }
        HostLogInfo("[Shutdown] end plugin=%s callback_ms=%llu", it->name.c_str(),
            static_cast<unsigned long long>(GetTickCount64() - pluginStarted));
        it->activated = false;
        PublishDesktopHostSnapshot();
        g_shutdownPhaseTick.store(GetTickCount64(), std::memory_order_relaxed);
        g_shutdownPhase.store("retire-owner", std::memory_order_release);
        RetireOwner(static_cast<PluginOwner*>(it->owner));
        HostLogInfo("[Shutdown] retired plugin=%s total_ms=%llu", it->name.c_str(),
            static_cast<unsigned long long>(GetTickCount64() - pluginStarted));
    }
    RenderCoord::Shutdown();
    ShadowPass::Shutdown();
    CameraCoord::Shutdown();
    SwingPhysics::Shutdown();
    SwingPolicy::Shutdown();
    g_initialized = false;
    g_shutdownPlugin.store(nullptr, std::memory_order_relaxed);
    g_shutdownPhaseTick.store(GetTickCount64(), std::memory_order_relaxed);
    g_shutdownPhase.store("complete", std::memory_order_release);
    HostLogInfo("Plugin shutdown complete on main thread; total_ms=%llu; modules/trampolines retained until process exit",
        static_cast<unsigned long long>(GetTickCount64() - started));
}

}

void LogInfo(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Info, "GakuLoader", buffer);
}
void LogWarn(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Warn, "GakuLoader", buffer);
}
void LogError(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Error, "GakuLoader", buffer);
}
void LogDebug(const char* format, ...) {
    va_list args; va_start(args, format); char buffer[2048];
    vsnprintf(buffer, sizeof(buffer), format, args); va_end(args);
    WriteToConsoleAndLog(LogLevel::Level::Debug, "GakuLoader", buffer);
}
std::filesystem::path LogPath() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_logPath;
}
std::filesystem::path ConfigPath() {
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    return g_configPath;
}
GakuStatus AcquireHostHook(void* target, void* detour, void** original) { return AcquireHook(&g_hostOwner, target, detour, original); }
GakuStatus AcquireHostHookBatch(const GakuHookRequest* requests, uint32_t count) {
    return AcquireBatch(&g_hostOwner, count, requests);
}
GakuStatus AcquireProcessLifetimeHostHook(void* target, void* detour, void** original) {
    return AcquireHookImpl(&g_hostOwner, target, detour, original, true);
}
GakuStatus ReleaseHostHook(void* target) { return ReleaseHook(&g_hostOwner, target); }
bool IsOwnerAccepting(void* owner) noexcept {
    if (!owner || g_shutdownRequested.load(std::memory_order_acquire)) return false;
    if (owner == &g_hostOwner) return g_hostOwner.accepting.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    if (g_owners.empty()) return true; // standalone coordinator unit tests without loaded plugins
    for (const auto& entry : g_owners) {
        if (entry.get() == owner) return entry->accepting.load(std::memory_order_acquire);
    }
    return true; // synthetic owner pointers in unit tests not backed by g_owners
}
void EnqueueHostMainTask(void (*callback)(void*), void* userData) noexcept {
    if (!callback || g_shutdownRequested.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    if (g_shutdownRequested.load(std::memory_order_acquire) || !g_hostOwner.accepting) return;
    g_tasks.push_back(QueuedTask{&g_hostOwner, callback, userData});
}
void BeginExitTeardown() {
    // From here on, owner retirement stops touching hook patches individually:
    // DisableOwnedHooksForExit disables every lease in one suspended window.
    g_exitTeardown.store(true, std::memory_order_release);
}

void NotifyDiagnosticLogObservers(int32_t logType, int32_t logOption,
    void* il2cppMessage, void* il2cppContext, void* methodInfo) {
    std::array<DiagnosticLogObserverEntry, 8> snapshot{};
    size_t count = 0;
    {
        AcquireSRWLockShared(&g_logObserverLock);
        for (const auto& entry : g_logObservers) {
            if (!entry.owner || !entry.owner->accepting || !entry.fn) continue;
            if (count < snapshot.size()) snapshot[count++] = entry;
        }
        ReleaseSRWLockShared(&g_logObserverLock);
    }
    for (size_t i = 0; i < count; ++i) {
        try {
            snapshot[i].fn(snapshot[i].userData, logType, logOption, il2cppMessage, il2cppContext, methodInfo);
        } catch (...) {
            HostLogError("Diagnostic log observer threw across ABI: %s", snapshot[i].owner->id.c_str());
        }
    }
}
void DisableOwnedHooksForExit() {
    // Close promotion before taking the list snapshot, even when this entry is
    // called without the normal BeginExitTeardown prelude.
    BeginExitTeardown();
    if (g_exitBatchStarted.exchange(true, std::memory_order_acq_rel)) return;
    size_t deferredReleases = 0;
    std::vector<void*> targets;
    std::vector<size_t> disabledSwapChannels;
    {
        std::lock_guard<std::mutex> lock(g_servicesMutex);
        g_hostOwner.accepting = false;
        deferredReleases = g_deferredExitReleases;
        targets.reserve(g_hooks.size() + g_swapChannels.size());
        disabledSwapChannels.reserve(g_swapChannels.size());
        for (auto& [target, lease] : g_hooks) {
            if (!lease.enabled || lease.processLifetime || lease.quarantined) continue;
            if (lease.owner) BypassHookLeaseLocked(lease);
            targets.push_back(target);
        }
        AcquireSRWLockExclusive(&g_swapChainLock);
        for (size_t i = 0; i < g_swapChannels.size(); ++i) {
            auto& ch = g_swapChannels[i];
            bool changed = false;
            for (auto& slot : ch.slots) {
                if (slot.owner && slot.enabled && !slot.processLifetime) {
                    slot.enabled = false;
                    changed = true;
                }
            }
            if (changed) RebuildSwapChainOrderLocked(ch);
            if (ch.hookEnabled && !ChannelHasEnabledSlotsLocked(ch) && ch.target) {
                targets.push_back(ch.target);
                disabledSwapChannels.push_back(i);
            }
        }
        ReleaseSRWLockExclusive(&g_swapChainLock);
    }
    const auto started = GetTickCount64();
    MH_STATUS status = MH_OK;
    if (!targets.empty()) {
#if defined(GAKULOADER_TEST_SEAMS)
        if (std::find(targets.begin(), targets.end(), g_hookDisableFailure) != targets.end()) {
            status = MH_ERROR_MEMORY_PROTECT;
        } else
#endif
        {
            status = MH_DisableHooks(targets.data(), static_cast<UINT32>(targets.size()));
        }
    }
    if (status == MH_OK) {
        std::lock_guard<std::mutex> lock(g_servicesMutex);
        for (auto* target : targets) {
            const auto found = g_hooks.find(target);
            if (found != g_hooks.end()) {
                DisarmHookLeaseLocked(found->second);
            }
        }
        for (size_t idx : disabledSwapChannels) {
            g_swapChannels[idx].hookEnabled = false;
        }
    } else if (!targets.empty()) {
        std::lock_guard<std::mutex> lock(g_servicesMutex);
        for (auto* target : targets) {
            const auto found = g_hooks.find(target);
            if (found != g_hooks.end()) {
                QuarantineHookLeaseLocked(found->second);
            }
        }
    }
    HostLogInfo("Disabled %zu loader-owned runtime hook leases in %llu ms (status=%d); "
        "process-lifetime boundaries remain armed; foreign hooks untouched; deferred_releases=%zu swap_channels=%zu",
        targets.size(), static_cast<unsigned long long>(GetTickCount64() - started),
        static_cast<int>(status), deferredReleases, disabledSwapChannels.size());
}
bool CanShutdownOnCurrentThread() {
    const DWORD thread = g_mainThreadId.load(std::memory_order_acquire);
    return thread != 0 && thread == GetCurrentThreadId();
}
void LogShutdownProgress() {
    const auto phase = g_shutdownPhase.load(std::memory_order_acquire);
    const auto plugin = g_shutdownPlugin.load(std::memory_order_relaxed);
    const auto tick = g_shutdownPhaseTick.load(std::memory_order_relaxed);
    LogWarn("[Shutdown] progress phase=%s plugin=%s phase_ms=%llu", phase, plugin ? plugin : "none",
        static_cast<unsigned long long>(tick ? GetTickCount64() - tick : 0));
}

void Initialize(const std::filesystem::path& gameRoot, const std::filesystem::path& localRoot) {
    std::lock_guard<std::recursive_mutex> lock(g_callbacks);
    if (g_initialized) return;
    // A stopped host cannot restart: retained providers and hook trampolines are
    // process lifetime. Restarting means restarting the game.
    if (g_shutdownRequested) return;
    g_gameRootW = gameRoot.wstring(); g_localRootW = localRoot.wstring();
    const auto pluginsPath = localRoot / "plugins"; g_pluginsRootW = pluginsPath.wstring();
    const auto configDir = localRoot / L"Configs";
    const auto logsDir = localRoot / L"Logs";
    for (const auto& directory : {pluginsPath, configDir, logsDir}) {
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        if (error) throw std::filesystem::filesystem_error("Cannot create GakuLoader directory", directory, error);
    }
    g_configPath = configDir / L"gakuloader.ini";
    LanguageSettings::Load(g_configPath);
    // Threshold before anything is written: a support case can ask for
    // [log] level=debug without a rebuild, and the default keeps every line the
    // loader emitted before this switch existed.
    LogLevel::SetThreshold(LogLevel::Parse(
        ReadConfigValue(g_configPath, L"log", L"level").c_str(), LogLevel::Level::Info));
    Trace::Configure(ReadConfigFlag(g_configPath, L"diagnostics", L"trace", false));
    if (Trace::Enabled()) {
        const auto crashPath = logsDir / "crash.log";
        std::error_code ignored;
        std::filesystem::remove(crashPath, ignored); // one run, one file
        CrashTrace::Arm(crashPath);
    }
    { std::lock_guard<std::mutex> logLock(g_logMutex); g_logPath = logsDir / "gakuloader.log"; }
    WriteSessionStarted(LogLevel::Threshold());
    Hotkeys::LoadOverrides(g_configPath);
    g_initialized = true;
    PublishDesktopHostSnapshot();
    HostLogInfo("Roots ready: gameRoot=%ls localRoot=%ls; native plugin activation starts before the game runtime",
        g_gameRootW.c_str(), g_localRootW.c_str());
    StartHotkeyPoller();
}
std::string NarrowUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), bytes,
        nullptr, nullptr);
    return out;
}

std::wstring WidenUtf8(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int chars = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
        nullptr, 0);
    if (chars <= 0) return {};
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), out.data(), chars);
    return out;
}

bool IsDefaultAuxiliaryDll(const std::wstring& filename) {
    static constexpr const wchar_t* kDefaultAuxiliaryDlls[] = {
        L"GakuBurstBridge.dll",
        L"GakuMotion.VmdImporter.Native.dll",
        L"openxr_loader.dll", // VRify cannot declare its helper when disabled
    };
    for (const wchar_t* aux : kDefaultAuxiliaryDlls) {
        if (_wcsicmp(filename.c_str(), aux) == 0) return true;
    }
    return false;
}

bool ContainsFilenameCaseInsensitive(const std::vector<std::wstring>& list, const std::wstring& filename) {
    for (const auto& item : list) {
        if (_wcsicmp(item.c_str(), filename.c_str()) == 0) return true;
    }
    return false;
}

void PrependPluginsLibsToPath(const std::filesystem::path& pluginsPath) {
    std::error_code ec;
    const auto libsPath = pluginsPath / L"libs";
    if (!std::filesystem::exists(libsPath, ec) || !std::filesystem::is_directory(libsPath, ec)) return;
    const std::wstring libsDir = libsPath.wstring();
    const DWORD needed = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    std::wstring currentPath;
    if (needed > 1) {
        currentPath.resize(needed);
        const DWORD copied = GetEnvironmentVariableW(L"PATH", currentPath.data(), needed);
        currentPath.resize(copied);
    }
    if (currentPath.size() >= libsDir.size() &&
        _wcsnicmp(currentPath.c_str(), libsDir.c_str(), libsDir.size()) == 0 &&
        (currentPath.size() == libsDir.size() || currentPath[libsDir.size()] == L';')) {
        return;
    }
    const std::wstring updated = currentPath.empty() ? libsDir : (libsDir + L";" + currentPath);
    if (SetEnvironmentVariableW(L"PATH", updated.c_str())) {
        HostLogInfo("Prepended auxiliary library directory to PATH: %ls", libsDir.c_str());
    } else {
        HostLogWarn("Failed to prepend %ls to PATH (Win32=%lu)", libsDir.c_str(), GetLastError());
    }
}

void ArmGameDeviceProtection() {
    // Before plugin activation, outside DllMain. Even when no plugin subscribes,
    // the shared root still forwards to the original with an empty slot list.
    if (!GetModuleHandleW(L"d3d11.dll")) {
        LogWarn("[GameD3D11] D3D11 not loaded at startup");
        return;
    }
    ProbeSwapChainTargetsOnce();
    for (auto kind : {SwapChainKind::Present, SwapChainKind::Present1}) {
        const auto index = static_cast<size_t>(kind);
        bool ok = false;
        {
            std::lock_guard lock(g_servicesMutex);
            if (g_shutdownRequested || g_exitTeardown) return;
            auto& ch = g_swapChannels[index];
            if (ch.target && EnsureSwapChainHookLocked(index) == GAKU_OK) {
                if (!ch.hookEnabled) ch.hookEnabled = MH_EnableHook(ch.target) == MH_OK;
                ok = ch.deviceGuard = ch.hookEnabled;
            }
        }
        LogInfo("[GameD3D11] %s root armed=%d", kind == SwapChainKind::Present ? "Present" : "Present1", int(ok));
    }
}

void ActivatePlugins() {
    std::lock_guard<std::recursive_mutex> lock(g_callbacks);
    if (!g_initialized || g_activated || g_shutdownRequested) return;
    g_activated = true;
    // Evidence for the lifecycle contract, from inside the process: activation
    // must happen before the runtime is resolvable, and the game module may
    // already be mapped. Neither condition is inferred from a later callback.
    HostLogInfo("[Activate] early native activation thread=%lu uptime_ms=%llu runtimeReady=%u "
        "gameAssembly=%u vuplex=%u",
        static_cast<unsigned long>(GetCurrentThreadId()),
        static_cast<unsigned long long>(Trace::UptimeMs()), g_runtimeReady.load() ? 1u : 0u,
        GetModuleHandleW(L"GameAssembly.dll") ? 1u : 0u,
        GetModuleHandleW(L"VuplexWebViewWindows.dll") ? 1u : 0u);
    const std::filesystem::path pluginsPath(g_pluginsRootW);
    std::error_code ec;
    HostLogInfo("Scanning %ls (GakuLoader ABI v%u)", g_pluginsRootW.c_str(), GAKU_ABI_VERSION);
    std::wstring selfModuleFilename;
    {
        HMODULE selfMod = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&ActivatePlugins), &selfMod) && selfMod) {
            wchar_t selfPath[MAX_PATH]{};
            const DWORD n = GetModuleFileNameW(selfMod, selfPath, MAX_PATH);
            if (n > 0 && n < MAX_PATH) {
                selfModuleFilename = std::filesystem::path(selfPath).filename().wstring();
            }
        }
    }
    g_auxiliaryFiles.clear();
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator(pluginsPath, ec)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".dll" || entry.path().filename().wstring()[0] == L'.') continue;
        const auto filename = entry.path().filename().wstring();
        // Never self-load the loader proxy binary if accidentally placed in plugins/.
        if (_wcsicmp(filename.c_str(), L"version.dll") == 0 ||
            (!selfModuleFilename.empty() && _wcsicmp(filename.c_str(), selfModuleFilename.c_str()) == 0)) {
            HostLogWarn("Ignored loader binary in plugins folder: %ls", filename.c_str());
            continue;
        }
        // Explicitly named or configured auxiliary libraries are not plugin
        // entry points. Do not execute their DllMain during discovery.
        if (IsDefaultAuxiliaryDll(filename) ||
            ReadConfigFlag(g_configPath, L"auxiliary", filename.c_str(), false)) {
            HostLogInfo("Auxiliary library (not a plugin): %ls", filename.c_str());
            g_auxiliaryFiles.push_back(filename);
            continue;
        }
        paths.push_back(entry.path());
    }
    std::sort(paths.begin(), paths.end());
    g_pluginFiles.clear();
    g_rejectedPluginFiles.clear();
    for (const auto& path : paths) g_pluginFiles.push_back(path.filename().wstring());
    PublishDesktopHostSnapshot();
    PrependPluginsLibsToPath(pluginsPath);

    // Phase A: Pre-scan, query descriptors and optional metadata
    std::vector<Metadata::PluginCandidate> candidates;
    std::vector<std::wstring> dynamicAuxDlls;
    size_t disabledCount = 0;
    for (const auto& path : paths) {
        const auto filename = path.filename().wstring();
        if (ContainsFilenameCaseInsensitive(dynamicAuxDlls, filename)) {
            HostLogInfo("Auxiliary library (declared by plugin): %ls", filename.c_str());
            if (!ContainsFilenameCaseInsensitive(g_auxiliaryFiles, filename)) {
                g_auxiliaryFiles.push_back(filename);
            }
            g_pluginFiles.erase(std::remove_if(g_pluginFiles.begin(), g_pluginFiles.end(),
                [&](const std::wstring& item) { return _wcsicmp(item.c_str(), filename.c_str()) == 0; }),
                g_pluginFiles.end());
            continue;
        }
        if (!ReadConfigFlag(g_configPath, L"plugins", filename.c_str(), true)) {
            HostLogInfo("Plugin disabled by config before DLL load: %ls", filename.c_str());
            ++disabledCount;
            continue;
        }
        HMODULE module = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!module) {
            HostLogError("Cannot load %ls (Win32=%lu)", filename.c_str(), GetLastError());
            g_rejectedPluginFiles.push_back(filename);
            continue;
        }
        const auto query = reinterpret_cast<FnGakuPlugin_Query>(GetProcAddress(module, "GakuPlugin_Query"));
        if (!query) {
            // ABI reset: pre-reset builds (GmlPlugin_Query / GakumasPlugin_*) are
            // never probed or called. Recompile is the only supported migration.
            HostLogError("Rejected %ls: no GakuPlugin_Query export. Rebuild it against GakuPlugin.h; "
                "the GML v1 and legacy entry points are retired.", filename.c_str());
            g_rejectedPluginFiles.push_back(filename);
            FreeLibrary(module); continue;
        }
        LoadedPlugin plugin;
        plugin.handle = module; plugin.dllPath = path.wstring();
        plugin.dllFilename = NarrowUtf8(filename);
        const auto status = query(GAKU_ABI_VERSION, sizeof(plugin.descriptor), &plugin.descriptor);
        if (status != GAKU_OK || plugin.descriptor.abiVersion != GAKU_ABI_VERSION ||
            plugin.descriptor.structSize != sizeof(plugin.descriptor) || !plugin.descriptor.id ||
            !plugin.descriptor.id[0] || !plugin.descriptor.name || !plugin.descriptor.activate) {
            HostLogError("Rejected incompatible GakuPlugin descriptor from %ls (status=%d)", filename.c_str(), status);
            g_rejectedPluginFiles.push_back(filename);
            FreeLibrary(module); continue;
        }
        plugin.id = plugin.descriptor.id;
        plugin.name = plugin.descriptor.name;
        plugin.version = plugin.descriptor.version ? plugin.descriptor.version : "";
        const bool duplicateInCandidates = std::any_of(candidates.begin(), candidates.end(),
            [&](const auto& c) { return c.plugin.id == plugin.id; });
        const bool duplicateInOwners = std::any_of(g_owners.begin(), g_owners.end(),
            [&](const auto& owner) { return owner->id == plugin.id; });
        if (duplicateInCandidates || duplicateInOwners) {
            HostLogError("Duplicate plugin id %s; skipping %ls", plugin.id.c_str(), filename.c_str());
            g_rejectedPluginFiles.push_back(filename);
            FreeLibrary(module); continue;
        }
        const auto queryRole = reinterpret_cast<FnGakuPlugin_QueryRole>(
            GetProcAddress(module, "GakuPlugin_QueryRole"));
        if (queryRole) {
            GakuPluginRoleV1 rawRole{};
            const auto roleStatus = queryRole(GAKU_PLUGIN_ROLE_ABI_VERSION, sizeof(rawRole), &rawRole);
            if (roleStatus == GAKU_OK &&
                rawRole.abiVersion == GAKU_PLUGIN_ROLE_ABI_VERSION &&
                rawRole.structSize >= sizeof(GakuPluginRoleV1) &&
                rawRole.role == GAKU_PLUGIN_ROLE_SYSTEM) {
                plugin.isSystemPlugin = true;
            }
        }
        const auto queryMeta = reinterpret_cast<FnGakuPlugin_QueryMetadata>(
            GetProcAddress(module, "GakuPlugin_QueryMetadata"));
        if (queryMeta) {
            GakuPluginMetadataV1 rawMeta{};
            const auto metaStatus = queryMeta(GAKU_METADATA_ABI_VERSION, sizeof(rawMeta), &rawMeta);
            if (metaStatus == GAKU_OK) {
                std::vector<std::string> metaWarnings;
                if (Metadata::ExtractMetadata(rawMeta, plugin, metaWarnings)) {
                    for (const auto& warning : metaWarnings) {
                        HostLogWarn("[Metadata] %s: %s", plugin.id.c_str(), warning.c_str());
                    }
                    for (const auto& aux : plugin.auxiliaryDlls) {
                        const std::wstring auxW = std::filesystem::path(WidenUtf8(aux)).filename().wstring();
                        if (!auxW.empty() && !ContainsFilenameCaseInsensitive(dynamicAuxDlls, auxW)) {
                            dynamicAuxDlls.push_back(auxW);
                        }
                    }
                } else {
                    HostLogWarn("[Metadata] %s: invalid GakuPluginMetadataV1 header (abi=%u size=%u)",
                        plugin.id.c_str(), rawMeta.abiVersion, rawMeta.structSize);
                }
            } else {
                HostLogWarn("[Metadata] %s: GakuPlugin_QueryMetadata failed (status=%d)",
                    plugin.id.c_str(), metaStatus);
            }
        }
        if (!g_localRootW.empty()) {
            std::vector<std::string> manifestWarnings;
            Metadata::LoadAndApplyCachedManifest(std::filesystem::path(g_localRootW), plugin, manifestWarnings);
            for (const auto& warning : manifestWarnings) {
                HostLogWarn("[Metadata] %s: %s", plugin.id.c_str(), warning.c_str());
            }
        }
        candidates.push_back({std::move(plugin), true});
    }

    // Phase B: Dependency validation & topological ordering
    std::vector<std::string> resolveDiagnostics;
    Metadata::ResolveAndSortPlugins(candidates, GAKULOADER_VERSION_STRING, resolveDiagnostics);
    for (const auto& diag : resolveDiagnostics) {
        HostLogWarn("[Dependencies] %s", diag.c_str());
    }
    g_plugins.clear();
    g_plugins.reserve(candidates.size());
    for (auto& cand : candidates) {
        if (cand.plugin.failed && cand.plugin.handle) {
            FreeLibrary(cand.plugin.handle);
            cand.plugin.handle = nullptr;
            HostLogError("Rejected plugin %s (%s): %s", cand.plugin.name.c_str(), cand.plugin.id.c_str(),
                cand.plugin.statusReason.c_str());
        }
        g_plugins.push_back(std::move(cand.plugin));
    }
    SyncPluginRegistry();
    PublishDesktopHostSnapshot();

    // Phase C: Activate surviving plugins in topological order
    std::vector<std::string> activationOrder;
    for (auto& plugin : g_plugins) {
        if (plugin.failed || plugin.loadState != GAKU_PLUGIN_STATE_QUERIED) continue;

        bool requiredDepsActive = true;
        for (auto& dep : plugin.dependencies) {
            if (dep.kind != GAKU_DEPENDENCY_REQUIRED) continue;
            const auto found = std::find_if(g_plugins.begin(), g_plugins.end(),
                [&](const LoadedPlugin& candidate) { return candidate.id == dep.pluginId; });
            if (found == g_plugins.end() || !found->activated || found->failed) {
                requiredDepsActive = false;
                dep.satisfied = false;
                dep.targetState = found == g_plugins.end() ? GAKU_PLUGIN_STATE_NOT_FOUND : found->loadState;
                ManagerStrings::SetLocalizedReason(
                    dep.diagnostic,
                    dep.diagnosticCode,
                    ManagerStrings::Key::StatusRequiredDepActivationFailed,
                    dep.pluginId);
                plugin.statusReason = dep.diagnostic;
                plugin.statusReasonCode = dep.diagnosticCode;
                break;
            }
        }
        if (!requiredDepsActive) {
            plugin.failed = true;
            plugin.activated = false;
            plugin.loadState = GAKU_PLUGIN_STATE_DEPENDENCY_ERROR;
            if (plugin.handle) {
                FreeLibrary(plugin.handle);
                plugin.handle = nullptr;
            }
            HostLogError("Skipped %s (%s): %s", plugin.name.c_str(), plugin.id.c_str(), plugin.statusReason.c_str());
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            continue;
        }

        auto owner = std::make_unique<PluginOwner>();
        owner->id = plugin.id;
        owner->paths.Configure(std::filesystem::path(g_localRootW), plugin.id);
        plugin.owner = owner.get();
        plugin.host = {GAKU_ABI_VERSION, sizeof(GakuHostApi), owner.get(), QueryService, RegisterService};
        { std::lock_guard registryLock(g_servicesMutex); g_owners.push_back(std::move(owner)); }
        GakuStatus activated = GAKU_E_INTERNAL;
        try {
            activated = plugin.descriptor.activate(&plugin.host, &plugin.state);
        } catch (...) {
            activated = GAKU_E_INTERNAL;
        }
        if (activated != GAKU_OK) {
            plugin.failed = true;
            plugin.activated = false;
            plugin.loadState = GAKU_PLUGIN_STATE_FAILED;
            ManagerStrings::SetLocalizedReason(
                plugin.statusReason,
                plugin.statusReasonCode,
                ManagerStrings::Key::StatusActivateFailed,
                std::to_string(activated));
            RetireOwner(static_cast<PluginOwner*>(plugin.owner));
            HostLogError("Plugin %s activation failed (status=%d); other plugins continue", plugin.name.c_str(), activated);
        } else {
            plugin.activated = true;
            plugin.loadState = GAKU_PLUGIN_STATE_ACTIVATED;
            activationOrder.push_back(plugin.id);
            HostLogInfo("Activated %s v%s (native; runtime callbacks deferred)", plugin.name.c_str(),
                plugin.version.empty() ? "?" : plugin.version.c_str());
        }
        SyncPluginRegistry();
        PublishDesktopHostSnapshot();
    }

    RefreshDependencyTargetStates();
    SyncPluginRegistry();
    PublishDesktopHostSnapshot();

    std::string orderText;
    for (size_t i = 0; i < activationOrder.size(); ++i) {
        if (i > 0) orderText += " -> ";
        orderText += activationOrder[i];
    }
    HostLogInfo("[ActivateSummary] discovered=%zu auxiliary_skipped=%zu disabled=%zu resident=%zu activated=%zu order=[%s]",
        paths.size(), g_auxiliaryFiles.size(), disabledCount, g_plugins.size(), activationOrder.size(),
        orderText.empty() ? "none" : orderText.c_str());
    HostLogInfo("Native activation complete; %zu plugin(s) resident", g_plugins.size());
    // Evidence from inside our own process; external module enumeration can be
    // denied by Windows. This is diagnostic only, never integration discovery.
    HostLogInfo("Loader ownership: pid=%lu legacy_vrify_loaded=%u", GetCurrentProcessId(),
        GetModuleHandleW(L"version_vrify.dll") ? 1u : 0u);
}
void NotifyRuntimeReady() {
    std::lock_guard<std::recursive_mutex> lock(g_callbacks);
    if (!g_initialized || g_runtimeReady || g_shutdownRequested) return;
    g_runtimeReady = true;
    PublishDesktopHostSnapshot();
    // uptime_ms is the only way to place "hooks installed" against a screenshot:
    // the game window is created earlier than this signal, so a UI that appears
    // before it keeps whatever text it was built with.
    HostLogInfo("[StartupTiming] NotifyRuntimeReady thread=%lu uptime_ms=%llu; dispatching onRuntimeReady (metadata/hooks only)",
        GetCurrentThreadId(), static_cast<unsigned long long>(Trace::UptimeMs()));
    for (auto& plugin : g_plugins) {
        if (g_shutdownRequested.load(std::memory_order_acquire)) break;
        if (!plugin.activated || plugin.failed) continue;
        if (!plugin.descriptor.onRuntimeReady) {
            plugin.runtimeReady = true;
            plugin.loadState = GAKU_PLUGIN_STATE_RUNTIME_READY;
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            continue;
        }
        try {
            const auto started = Trace::UptimeMs();
            HostLogDebug("[StartupTiming] runtime callback begin plugin=%s uptime_ms=%llu thread=%lu", plugin.id.c_str(), started, GetCurrentThreadId());
            plugin.descriptor.onRuntimeReady(plugin.state);
            plugin.runtimeReady = true;
            plugin.loadState = GAKU_PLUGIN_STATE_RUNTIME_READY;
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            HostLogInfo("[StartupTiming] runtime callback complete plugin=%s uptime_ms=%llu thread=%lu elapsed_ms=%llu",
                plugin.id.c_str(), Trace::UptimeMs(), GetCurrentThreadId(), Trace::UptimeMs() - started);
        } catch (...) {
            plugin.failed = true;
            plugin.loadState = GAKU_PLUGIN_STATE_FAILED;
            ManagerStrings::SetLocalizedReason(
                plugin.statusReason,
                plugin.statusReasonCode,
                ManagerStrings::Key::StatusOnRuntimeReadyThrew);
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            RetireOwner(static_cast<PluginOwner*>(plugin.owner));
            HostLogError("Plugin runtime-ready callback threw across ABI: %s", plugin.name.c_str());
        }
    }
    RefreshDependencyTargetStates();
    PublishDesktopHostSnapshot();
}
bool IsRuntimeReady() { return g_runtimeReady; }
bool IsShuttingDown() { return g_shutdownRequested.load(std::memory_order_acquire); }
bool BindMainThread(DWORD threadId) {
    if (!threadId) return false;
    DWORD expected = 0;
    return g_mainThreadId.compare_exchange_strong(expected, threadId) || expected == threadId;
}
bool IsOnMainThread() noexcept {
    return IsMainThread(nullptr) != 0;
}

void DispatchMainThreadTasks() {
    g_mainWaiters.fetch_add(1, std::memory_order_acq_rel);
    std::unique_lock<std::recursive_mutex> lock(g_callbacks);
    g_mainWaiters.fetch_sub(1, std::memory_order_acq_rel);
    if (!g_initialized || !g_runtimeReady || g_shutdownRequested || !IsMainThread(nullptr)) return;
    DrainTasks(); // exactly one existing finite FIFO batch, with owner checks
}
void TickFrame(float deltaTime) {
    // Every actor must receive its pose rewrite after the native LateUpdate.
    // Native dialogs and GPU calls are outside this gate; desktop callbacks
    // must queue game work and may not synchronously wait for the main thread.
    g_mainWaiters.fetch_add(1, std::memory_order_acq_rel);
    std::unique_lock<std::recursive_mutex> lock(g_callbacks);
    g_mainWaiters.fetch_sub(1, std::memory_order_acq_rel);
    if (!g_initialized) return;
    if (!IsMainThread(nullptr)) { HostLogError("Rejected frame dispatch on non-main thread"); return; }
    if (g_shutdownRequested) { ShutdownOnMainThread(); return; }
    // Readiness is reported by the attached runtime worker, never inferred
    // from an arbitrary caller that happens to attempt a frame dispatch.
    if (!g_runtimeReady) return;
    const uint64_t frameOrdinal = g_frameTicks.fetch_add(1, std::memory_order_relaxed) + 1;
    if (Trace::Enabled()) {
        if (frameOrdinal <= 3 || frameOrdinal % 600 == 0) {
            Trace::Event("TickFrame #%llu delta=%.4f plugins=%zu", static_cast<unsigned long long>(frameOrdinal),
                deltaTime, g_plugins.size());
        }
        static ULONGLONG lastSummary = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - lastSummary >= 5000) {
            lastSummary = now;
            Trace::Event("summary frames=%llu actorTicks=%llu actorEntries=%llu participants=%zu lastActor=%p",
                static_cast<unsigned long long>(frameOrdinal),
                static_cast<unsigned long long>(g_actorTicks.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(ActorEntry::InvocationCount()), ActorEntry::Count(),
                g_lastActor.load(std::memory_order_relaxed));
        }
    }
    DrainTasks();
    for (auto& plugin : g_plugins) {
        if (!plugin.activated || plugin.failed || !plugin.descriptor.onTick) continue;
        try { plugin.descriptor.onTick(plugin.state, deltaTime); }
        catch (...) {
            plugin.failed = true;
            plugin.loadState = GAKU_PLUGIN_STATE_FAILED;
            ManagerStrings::SetLocalizedReason(
                plugin.statusReason,
                plugin.statusReasonCode,
                ManagerStrings::Key::StatusOnTickThrew);
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            RetireOwner(static_cast<PluginOwner*>(plugin.owner));
            HostLogError("Plugin tick threw across ABI: %s", plugin.name.c_str());
        }
    }
}
void TickActor(void* activeActor, float deltaTime) {
    g_mainWaiters.fetch_add(1, std::memory_order_acq_rel);
    std::unique_lock<std::recursive_mutex> lock(g_callbacks);
    g_mainWaiters.fetch_sub(1, std::memory_order_acq_rel);
    if (!g_initialized || g_shutdownRequested || !IsMainThread(nullptr)) return;
    g_lastActor.store(activeActor, std::memory_order_relaxed);
    const uint64_t actorOrdinal = g_actorTicks.fetch_add(1, std::memory_order_relaxed) + 1;
    if (Trace::Enabled() && (actorOrdinal <= 5 || actorOrdinal % 600 == 0)) {
        Trace::Event("TickActor #%llu actor=%p delta=%.4f", static_cast<unsigned long long>(actorOrdinal),
            activeActor, deltaTime);
    }
    for (auto& plugin : g_plugins) {
        if (!plugin.activated || plugin.failed || !plugin.descriptor.onActorTick) continue;
        try { plugin.descriptor.onActorTick(plugin.state, activeActor, deltaTime); }
        catch (...) {
            plugin.failed = true;
            plugin.loadState = GAKU_PLUGIN_STATE_FAILED;
            ManagerStrings::SetLocalizedReason(
                plugin.statusReason,
                plugin.statusReasonCode,
                ManagerStrings::Key::StatusOnActorTickThrew);
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            RetireOwner(static_cast<PluginOwner*>(plugin.owner));
            HostLogError("Plugin actor tick threw across ABI: %s", plugin.name.c_str());
        }
    }
}
bool TryDispatchDesktopFrame(void (*buildFrame)(void*), void* userData) {
    if (!buildFrame || g_shutdownRequested || g_mainWaiters.load(std::memory_order_acquire)) return false;
    std::unique_lock<std::recursive_mutex> lock(g_callbacks, std::try_to_lock);
    // Recheck after acquisition so a waiter announced concurrently wins the
    // next turn instead of racing a rapid sequence of desktop frames.
    if (!lock.owns_lock() || g_shutdownRequested || g_mainWaiters.load(std::memory_order_acquire)) return false;
    buildFrame(userData);
    return true;
}
void RunInCallbackGate(void (*body)(void*), void* userData) {
    if (!body) return;
    // Same announcement TickFrame makes: while a main-thread callback waits for
    // the gate, desktop frames back off instead of taking it again every render
    // pass. The gate is recursive, so a participant reached from inside
    // TickFrame (or from a desktop callback on this thread) simply continues.
    g_mainWaiters.fetch_add(1, std::memory_order_acq_rel);
    std::unique_lock<std::recursive_mutex> lock(g_callbacks);
    g_mainWaiters.fetch_sub(1, std::memory_order_acq_rel);
    body(userData);
}
bool SnapshotDesktopHost(DesktopHostSnapshot& output) {
    const auto snapshot = g_desktopSnapshot.load(std::memory_order_acquire);
    if (!snapshot) return false;
    output = *snapshot;
    output.shuttingDown = g_shutdownRequested.load(std::memory_order_acquire);
    output.pluginConfigGeneration = g_pluginConfigGeneration.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(g_mgmtMutex);
        output.pendingUpdateCount = g_pendingUpdateCount;
        output.pendingCoreUpdater = g_pendingCoreUpdater;
        output.pendingUpdateSummary = g_pendingUpdateSummary;
    }
    return true;
}
void DispatchDesktopPanel(const char* pluginId) {
    if (!pluginId || !pluginId[0]) return;
    std::unique_lock<std::recursive_mutex> lock(g_callbacks, std::try_to_lock);
    if (!lock.owns_lock() || !g_initialized || g_shutdownRequested) return;
    for (auto& plugin : g_plugins) {
        if (!plugin.activated || plugin.failed || !plugin.descriptor.onDesktopUi ||
            plugin.id != pluginId) continue;
        try { plugin.descriptor.onDesktopUi(plugin.state); }
        catch (...) {
            plugin.failed = true;
            plugin.loadState = GAKU_PLUGIN_STATE_FAILED;
            ManagerStrings::SetLocalizedReason(
                plugin.statusReason,
                plugin.statusReasonCode,
                ManagerStrings::Key::StatusOnDesktopUiThrew);
            SyncPluginRegistry();
            PublishDesktopHostSnapshot();
            RetireOwner(static_cast<PluginOwner*>(plugin.owner));
            HostLogError("Plugin desktop callback threw across ABI: %s", plugin.name.c_str());
        }
        return;
    }
}
GakuStatus QueryWebPanelService(const char* pluginId, GakuWebPanelServiceV1* output) {
    if (!pluginId || !pluginId[0] || !output) return GAKU_E_INVALID_ARGUMENT;
    if (g_shutdownRequested.load(std::memory_order_acquire)) return GAKU_E_SHUTTING_DOWN;
    const std::string serviceName = std::string(pluginId) + GAKU_WEB_PANEL_SERVICE_SUFFIX;
    std::lock_guard<std::mutex> lock(g_servicesMutex);
    const auto found = g_services.find(serviceName);
    if (found == g_services.end()) return GAKU_E_UNAVAILABLE;
    const auto& registered = found->second;
    if (!registered.owner || registered.owner->id != pluginId) return GAKU_E_CONFLICT;
    if (!registered.owner->accepting.load(std::memory_order_acquire)) return GAKU_E_SHUTTING_DOWN;
    if (registered.table.size() < sizeof(GakuWebPanelServiceV1)) return GAKU_E_SIZE;
    GakuWebPanelServiceV1 table{};
    std::memcpy(&table, registered.table.data(), sizeof(table));
    if (table.abiVersion != GAKU_WEB_PANEL_VERSION) return GAKU_E_VERSION;
    if (table.structSize != registered.table.size()) return GAKU_E_SIZE;
    if (!table.getAssets || !table.handleMessage) return GAKU_E_UNAVAILABLE;
    *output = table;
    return GAKU_OK;
}
void Shutdown() {
    if (std::strcmp(g_shutdownPhase.load(std::memory_order_acquire), "complete") == 0) return;
    // QuitGuard's force-exit watchdog must never wait behind a stuck render or
    // managed callback. It only requests shutdown; normal main dispatch performs
    // callbacks. If Unity has stopped, the watchdog still terminates.
    if (!IsMainThread(nullptr)) {
        RequestShutdown();
        HostLogWarn("Shutdown requested off main thread; callbacks deferred to main dispatch"); return;
    }
    RequestShutdown();
    StopHotkeyPoller();
    g_shutdownPhaseTick.store(GetTickCount64(), std::memory_order_relaxed);
    g_shutdownPhase.store("waiting-callback-gate", std::memory_order_release);
    std::lock_guard<std::recursive_mutex> lock(g_callbacks);
    if (!g_initialized) return;
    ShutdownOnMainThread();
    CloseLog();
}
void RequestShutdown() { g_shutdownRequested.store(true, std::memory_order_release); }
void SetExitRequester(ExitRequesterFn requester) { g_exitRequester.store(requester, std::memory_order_release); }
void LaunchUpdaterIfArmed() {
    if (g_localRootW.empty() || g_gameRootW.empty()) return;
    const std::filesystem::path localRoot(g_localRootW);
    const bool armed = g_updaterArmedOnExit.load(std::memory_order_acquire) ||
                       ContainsPendingCoreUpdateInStaging(localRoot);
    if (!armed) return;
    if (g_updaterLaunched.exchange(true, std::memory_order_acq_rel)) return;

    const auto updaterPath = localRoot / L"tools" / L"GakuUpdater.exe";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(updaterPath, ec)) {
        HostLogWarn("[Updater] Armed on exit but GakuUpdater.exe missing: %ls", updaterPath.c_str());
        return;
    }

    const std::wstring cmdLine = L"\"" + updaterPath.wstring() + L"\" --wait-pid " +
        std::to_wstring(GetCurrentProcessId()) + L" --game-root \"" + g_gameRootW +
        L"\" --local-root \"" + g_localRootW + L"\"";
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    DWORD flags = CREATE_BREAKAWAY_FROM_JOB | DETACHED_PROCESS | CREATE_NO_WINDOW;
    BOOL spawned = CreateProcessW(updaterPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
        flags, nullptr, g_localRootW.c_str(), &si, &pi);
    if (!spawned && GetLastError() == ERROR_ACCESS_DENIED) {
        flags = DETACHED_PROCESS | CREATE_NO_WINDOW;
        spawned = CreateProcessW(updaterPath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
            flags, nullptr, g_localRootW.c_str(), &si, &pi);
    }
    if (spawned) {
        HostLogInfo("[Updater] Spawned GakuUpdater.exe (pid=%lu) for exit-time apply",
            static_cast<unsigned long>(pi.dwProcessId));
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        HostLogError("[Updater] Failed to spawn GakuUpdater.exe (Win32=%lu)", GetLastError());
    }
}
const std::vector<LoadedPlugin>& GetLoadedPlugins() { return g_plugins; }

#if defined(GAKULOADER_TEST_SEAMS)
void SetHookEnableObserverForTest(void (*observer)(uint32_t)) { g_hookEnableObserver = observer; }
void FailHookEnableForTest(uint32_t index) { g_hookEnableFailure = index; }
void FailHookDisableForTest(void* target) { g_hookDisableFailure = target; }
void SetPresentHookTargetForTest(void* target) {
    std::call_once(g_swapChainProbeOnce, [target] {
        AcquireSRWLockExclusive(&g_swapChainLock);
        g_swapChannels[static_cast<size_t>(SwapChainKind::Present)].target = target;
        ReleaseSRWLockExclusive(&g_swapChainLock);
    });
}
void SetActorEntryRegisterObserverForTest(void (*observer)()) { g_actorEntryRegisterObserver = observer; }
void RetireOwnerForTest(void* owner) { RetireOwner(static_cast<PluginOwner*>(owner)); }
void DisableHotkeyPollerForTest() { g_hotkeyPollerDisabled.store(true, std::memory_order_release); }
bool PumpHotkeysForTest(const Hotkeys::PollContext& context) {
    Hotkeys::PollResult result;
    Hotkeys::Poll(context, result);
    if (result.managerToggle) DesktopUi::ToggleManager();
    for (const auto& action : result.actions) DispatchHotkey(action);
    return result.managerToggle;
}
#endif
}
