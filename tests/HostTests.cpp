#define NOMINMAX
#include "GakuTestCompat.hpp"
#include "Host.hpp"
#include "GakuLifecycle.h"
#include "HostContracts.hpp"
#include "HostConfig.hpp"
#include "Hotkeys.hpp"
#include "ActorEntry.hpp"
#include "CameraCoordinator.hpp"
#include "SwingCoordinator.hpp"
#include "DesktopUi.hpp"
#include "GakuFixtureContract.hpp"
#include "GakuProcessLifetimeHooks.h"
#include <MinHook.h>
#include <cassert>
#include <atomic>
#include <thread>
#include <mutex>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include <algorithm>

// Desktop binding is covered separately by the real runtime; these lifecycle
// tests intentionally need no game, HWND, D3D device or private VRify modules.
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
using TestTargetFn = int (*)(int);
TestTargetFn persistentOriginal = nullptr;
GAKU_NOINLINE int PersistentTarget(int value) { volatile int result = value + 1; return result; }
int PersistentDetour(int value) { return persistentOriginal(value) + 20; }
TestTargetFn batchOriginalA = nullptr, batchOriginalB = nullptr;
TestTargetFn otherBatchOriginalA = nullptr, otherBatchOriginalB = nullptr;
TestTargetFn reclaimOriginal = nullptr;
GAKU_NOINLINE int BatchTargetA(int value) { volatile int result = value + 2; return result; }
GAKU_NOINLINE int BatchTargetB(int value) { volatile int result = value + 3; return result; }
GAKU_NOINLINE int ReclaimAfterRetireTarget(int value) { volatile int result = value + 17; return result; }
int BatchDetourA(int value) {
    assert(batchOriginalA && batchOriginalB);
    return batchOriginalA(value) + batchOriginalB(value) + 100;
}
int BatchDetourB(int value) { return batchOriginalB(value) + 200; }
int OtherBatchDetourA(int value) { return otherBatchOriginalA(value) + 30; }
int OtherBatchDetourB(int value) { return otherBatchOriginalB(value) + 40; }
int ReclaimDetour1(int value) { return reclaimOriginal(value) + 1000; }
int ReclaimDetour2(int value) { return reclaimOriginal(value) + 2000; }
TestTargetFn retainedOriginalA = nullptr, retainedOriginalB = nullptr, unpromotedOriginal = nullptr;
TestTargetFn retireFailOriginal = nullptr;
TestTargetFn batchRbQuarantineOrig = nullptr, batchRbCleanOrig = nullptr, batchRbFailOrig = nullptr;
GAKU_NOINLINE int RetainedTargetA(int value) { volatile int result = value + 11; return result; }
GAKU_NOINLINE int RetainedTargetB(int value) { volatile int result = value + 12; return result; }
GAKU_NOINLINE int UnpromotedTarget(int value) { volatile int result = value + 13; return result; }
GAKU_NOINLINE int RetireFailTarget(int value) { volatile int result = value + 19; return result; }
GAKU_NOINLINE int BatchRollbackQuarantineTarget(int value) { volatile int result = value + 23; return result; }
GAKU_NOINLINE int BatchRollbackCleanTarget(int value) { volatile int result = value + 29; return result; }
GAKU_NOINLINE int BatchRollbackFailTarget(int value) { volatile int result = value + 31; return result; }
int RetainedDetourA(int value) { return retainedOriginalA(value) + 300; }
int RetainedDetourB(int value) { return retainedOriginalB(value) + 400; }
int UnpromotedDetour(int value) { return unpromotedOriginal(value) + 500; }
int RetireFailDetour1(int value) { return retireFailOriginal(value) + 3000; }
int RetireFailDetour2(int value) { return retireFailOriginal(value) + 4000; }
int BatchRollbackQuarantineDetour(int value) { return batchRbQuarantineOrig(value) + 5000; }
int BatchRollbackCleanDetour(int value) { return batchRbCleanOrig(value) + 6000; }
int BatchRollbackFailDetour(int value) { return batchRbFailOrig(value) + 7000; }
using TestPresentFn = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, UINT);
TestPresentFn presentNextA = nullptr, presentNextB = nullptr;
GAKU_NOINLINE HRESULT STDMETHODCALLTYPE TestPresent(void*, UINT sync, UINT flags) {
    volatile HRESULT result = sync + flags + 1; return result;
}
HRESULT STDMETHODCALLTYPE PresentA(void* p, UINT sync, UINT flags) { return presentNextA(p, sync, flags) + 10; }
HRESULT STDMETHODCALLTYPE PresentB(void* p, UINT sync, UINT flags) { return presentNextB(p, sync, flags) + 20; }
void FirstEnabled(uint32_t count) {
    if (count == 1) {
        assert(batchOriginalA && batchOriginalB);
        assert(BatchTargetA(4) == 113); // first real detour can call second original
        assert(BatchTargetB(4) == 7);   // second target is not enabled yet
    }
}
GakuStatus TestWebPanelGetAssets(void*, GakuWebPanelAssetsV1* output) {
    if (!output) return GAKU_E_INVALID_ARGUMENT;
    *output = {};
    output->abiVersion = GAKU_WEB_PANEL_VERSION;
    output->structSize = sizeof(GakuWebPanelAssetsV1);
    return GAKU_E_UNAVAILABLE;
}
GakuStatus TestWebPanelHandleMessage(void*, const char*, uint32_t capacity, char* output, uint32_t* required) {
    static const char response[] = "{\"v\":1,\"id\":1,\"type\":\"response\",\"ok\":true}";
    const uint32_t need = static_cast<uint32_t>(sizeof(response));
    if (required) *required = need;
    if (capacity < need || !output) return GAKU_E_SIZE;
    std::memcpy(output, response, need);
    return GAKU_OK;
}

std::mutex g_keyMutex;
std::vector<uint32_t> g_keysHeld;
bool g_foreground = true, g_textInput = false;
bool KeyDownImpl(uint32_t key) {
    std::lock_guard<std::mutex> lock(g_keyMutex);
    return std::find(g_keysHeld.begin(), g_keysHeld.end(), key) != g_keysHeld.end();
}
bool KeyDown(uint32_t key) { return KeyDownImpl(key); }
void Hold(uint32_t key) {
    std::lock_guard<std::mutex> lock(g_keyMutex);
    if (std::find(g_keysHeld.begin(), g_keysHeld.end(), key) == g_keysHeld.end()) g_keysHeld.push_back(key);
}
void Release(uint32_t key) {
    std::lock_guard<std::mutex> lock(g_keyMutex);
    g_keysHeld.erase(std::remove(g_keysHeld.begin(), g_keysHeld.end(), key), g_keysHeld.end());
}
GakuLoader::Hotkeys::PollContext Context() {
    GakuLoader::Hotkeys::PollContext context;
    context.foregroundOwnedByThisProcess = g_foreground;
    context.hostWindowWantsTextInput = g_textInput;
    context.isKeyDown = KeyDown;
    return context;
}
bool Pump() { return GakuLoader::PumpHotkeysForTest(Context()); }

GakuFixtureSnapshot ReadFixture(HMODULE module) {
    const auto snapshot = reinterpret_cast<FixtureSnapshotFn>(GetProcAddress(module, "GakuFixture_Snapshot"));
    assert(snapshot);
    return snapshot();
}
void DeleteMarker(const std::filesystem::path& pluginDir, const wchar_t* name) {
    DeleteFileW((pluginDir / name).c_str());
}
size_t ConflictCount() {
    const auto rows = GakuLoader::Hotkeys::Snapshot();
    return static_cast<size_t>(std::count_if(rows.begin(), rows.end(), [](const auto& row) { return row.conflicted; }));
}

GakuLoader::Hotkeys::Row HotkeyRow(const char* pluginId, const char* actionId) {
    const auto rows = GakuLoader::Hotkeys::Snapshot();
    const auto row = std::find_if(rows.begin(), rows.end(), [&](const auto& item) {
        return item.pluginId == pluginId && item.actionId == actionId;
    });
    assert(row != rows.end());
    return *row;
}

void TestHotkeyIdentities(const std::filesystem::path& root) {
    using namespace GakuLoader::Hotkeys;
    const auto legacyFile = root / L"hotkey-legacy-identities.ini";
    assert(WritePrivateProfileStringW(L"hotkeys", nullptr, nullptr, legacyFile.c_str()));
    assert(WritePrivateProfileStringW(L"hotkeys", L"a.b.c", L"Ctrl+F20", legacyFile.c_str()));
    int ownerA = 0, ownerB = 0;
    GakuHotkeyBinding a{1, sizeof(a), "c", "A", VK_F13, 0, [](void*) {}, nullptr};
    GakuHotkeyBinding b{1, sizeof(b), "b.c", "B", VK_F14, 0, [](void*) {}, nullptr};
    LoadOverrides(legacyFile);
    assert(Register(&ownerA, "a.b", &a) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F20); // unique old alias remains compatible
    assert(Register(&ownerB, "a", &b) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F13 && !HotkeyRow("a.b", "c").overridden);
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F14 && !HotkeyRow("a", "b.c").overridden);
    RetireOwner(&ownerB);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F20); // uniqueness is restored
    RetireOwner(&ownerA);
    LoadOverrides(legacyFile);
    assert(Register(&ownerB, "a", &b) == GAKU_OK); // reverse order has the same final result
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F20);
    assert(Register(&ownerA, "a.b", &a) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F13);
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F14);
    assert(GakuLoader::ReadConfigValue(legacyFile, L"hotkeys", L"a.b.c") == L"Ctrl+F20");

    const auto identityFile = root / L"hotkey-exact-identities.ini";
    assert(WritePrivateProfileStringW(L"hotkeys", nullptr, nullptr, identityFile.c_str()));
    assert(WritePrivateProfileStringW(L"hotkeys", L"a.b.c", L"Ctrl+F20", identityFile.c_str()));
    LoadOverrides(identityFile);
    assert(SetOverride(identityFile, "a.b", "c", VK_F15, 0) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F15);
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F14);
    assert(SetOverride(identityFile, "a", "b.c", VK_F16, GAKU_HOTKEY_MOD_ALT) == GAKU_OK);
    // Assert the public persistence format with literals, not a copy of its encoder.
    assert(GakuLoader::ReadConfigValue(identityFile, L"hotkeys", L"v2:612e62:63") == L"F15");
    assert(GakuLoader::ReadConfigValue(identityFile, L"hotkeys", L"v2:61:622e63") == L"Alt+F16");
    assert(GakuLoader::ReadConfigValue(identityFile, L"hotkeys", L"a.b.c") == L"Ctrl+F20");
    PollResult polled;
    Poll(Context(), polled); // released sample after manager apply
    Hold(VK_F15); Poll(Context(), polled);
    assert(polled.actions.size() == 1 && polled.actions[0].owner == &ownerA);
    Release(VK_F15); Poll(Context(), polled);
    const auto blocked = root / L"hotkey-identities-directory";
    std::filesystem::create_directories(blocked);
    assert(SetOverride(blocked, "a.b", "c", VK_F17, 0) == GAKU_E_INTERNAL);
    assert(ResetOverride(blocked, "a.b", "c") == GAKU_E_INTERNAL);
    a.virtualKey = VK_F18;
    assert(Register(&ownerA, "a.b", &a) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F15); // failed writes did not change cache
    RetireOwner(&ownerA); RetireOwner(&ownerB);
    LoadOverrides(identityFile);
    assert(Register(&ownerB, "a", &b) == GAKU_OK);
    assert(Register(&ownerA, "a.b", &a) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F15);
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F16 &&
        HotkeyRow("a", "b.c").modifiers == GAKU_HOTKEY_MOD_ALT);
    assert(ResetOverride(identityFile, "a.b", "c") == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F18 && !HotkeyRow("a.b", "c").overridden);
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F16);
    assert(GakuLoader::ReadConfigValue(identityFile, L"hotkeys", L"v2:612e62:63") == L"<default>");
    assert(GakuLoader::ReadConfigValue(identityFile, L"hotkeys", L"a.b.c") == L"Ctrl+F20");
    RetireOwner(&ownerA); RetireOwner(&ownerB);
    LoadOverrides(identityFile);
    a.virtualKey = VK_F19;
    assert(Register(&ownerA, "a.b", &a) == GAKU_OK);
    assert(HotkeyRow("a.b", "c").virtualKey == VK_F19 && !HotkeyRow("a.b", "c").overridden);
    // The legacy alias is now unique, but the exact default marker still wins.
    assert(Register(&ownerB, "a", &b) == GAKU_OK);
    assert(HotkeyRow("a", "b.c").virtualKey == VK_F16);
    RetireOwner(&ownerA); RetireOwner(&ownerB);

    const auto caseFile = root / L"hotkey-case-identities.ini";
    assert(WritePrivateProfileStringW(L"hotkeys", nullptr, nullptr, caseFile.c_str()));
    assert(WritePrivateProfileStringW(L"hotkeys", L"case.plugin.go", L"F20", caseFile.c_str()));
    assert(WritePrivateProfileStringW(L"hotkeys", L"case.action.go", L"F21", caseFile.c_str()));
    int upperOwner = 0, lowerOwner = 0, actionOwner = 0;
    GakuHotkeyBinding upper{1, sizeof(upper), "go", "Upper plugin", VK_F13, 0, [](void*) {}, nullptr};
    GakuHotkeyBinding lower{1, sizeof(lower), "go", "Lower plugin", VK_F14, 0, [](void*) {}, nullptr};
    GakuHotkeyBinding actionUpper{1, sizeof(actionUpper), "Go", "Upper action", VK_F15, 0, [](void*) {}, nullptr};
    GakuHotkeyBinding actionLower{1, sizeof(actionLower), "go", "Lower action", VK_F16, 0, [](void*) {}, nullptr};
    LoadOverrides(caseFile);
    assert(Register(&upperOwner, "Case.Plugin", &upper) == GAKU_OK);
    assert(HotkeyRow("Case.Plugin", "go").virtualKey == VK_F20);
    assert(Register(&lowerOwner, "case.plugin", &lower) == GAKU_OK);
    assert(HotkeyRow("Case.Plugin", "go").virtualKey == VK_F13);
    assert(HotkeyRow("case.plugin", "go").virtualKey == VK_F14);
    assert(Register(&actionOwner, "case.action", &actionUpper) == GAKU_OK);
    assert(HotkeyRow("case.action", "Go").virtualKey == VK_F21);
    assert(Register(&actionOwner, "case.action", &actionLower) == GAKU_OK);
    assert(HotkeyRow("case.action", "Go").virtualKey == VK_F15);
    assert(HotkeyRow("case.action", "go").virtualKey == VK_F16);
    assert(SetOverride(caseFile, "Case.Plugin", "go", VK_F17, 0) == GAKU_OK);
    assert(SetOverride(caseFile, "case.plugin", "go", VK_F18, 0) == GAKU_OK);
    assert(SetOverride(caseFile, "case.action", "Go", VK_F19, 0) == GAKU_OK);
    assert(SetOverride(caseFile, "case.action", "go", VK_F22, 0) == GAKU_OK);
    assert(GakuLoader::ReadConfigValue(caseFile, L"hotkeys", L"v2:436173652e506c7567696e:676f") == L"F17");
    assert(GakuLoader::ReadConfigValue(caseFile, L"hotkeys", L"v2:636173652e706c7567696e:676f") == L"F18");
    assert(GakuLoader::ReadConfigValue(caseFile, L"hotkeys", L"v2:636173652e616374696f6e:476f") == L"F19");
    assert(GakuLoader::ReadConfigValue(caseFile, L"hotkeys", L"v2:636173652e616374696f6e:676f") == L"F22");
    assert(SetOverride(caseFile, "CASE.PLUGIN", "go", VK_F23, 0) == GAKU_E_UNAVAILABLE);
    assert(ResetOverride(caseFile, "case.action", "GO") == GAKU_E_UNAVAILABLE);
    assert(ResetOverride(caseFile, "case.action", "Go") == GAKU_OK);
    assert(HotkeyRow("case.action", "Go").virtualKey == VK_F15);
    assert(HotkeyRow("case.action", "go").virtualKey == VK_F22);
    RetireOwner(&upperOwner); RetireOwner(&lowerOwner); RetireOwner(&actionOwner);
    LoadOverrides(caseFile);
    assert(Register(&lowerOwner, "case.plugin", &lower) == GAKU_OK);
    assert(Register(&upperOwner, "Case.Plugin", &upper) == GAKU_OK);
    assert(Register(&actionOwner, "case.action", &actionLower) == GAKU_OK);
    actionUpper.virtualKey = VK_F23;
    assert(Register(&actionOwner, "case.action", &actionUpper) == GAKU_OK);
    assert(HotkeyRow("Case.Plugin", "go").virtualKey == VK_F17);
    assert(HotkeyRow("case.plugin", "go").virtualKey == VK_F18);
    assert(HotkeyRow("case.action", "go").virtualKey == VK_F22);
    assert(HotkeyRow("case.action", "Go").virtualKey == VK_F23 && !HotkeyRow("case.action", "Go").overridden);
    assert(GakuLoader::ReadConfigValue(caseFile, L"hotkeys", L"case.plugin.go") == L"F20");
    assert(GakuLoader::ReadConfigValue(caseFile, L"hotkeys", L"case.action.go") == L"F21");
    RetireOwner(&upperOwner); RetireOwner(&lowerOwner); RetireOwner(&actionOwner);

    // Hex keys can exceed the old 8192-character section buffer in normal use.
    const auto longFile = root / L"hotkey-long-identities.ini";
    assert(WritePrivateProfileStringW(L"hotkeys", nullptr, nullptr, longFile.c_str()));
    int longOwner = 0, watchOwner = 0;
    std::vector<std::string> actions;
    for (int i = 0; i < 45; ++i) actions.push_back(std::string(96, 'x') + std::to_string(i));
    LoadOverrides(longFile);
    for (size_t i = 0; i < actions.size(); ++i) {
        GakuHotkeyBinding item{1, sizeof(item), actions[i].c_str(), "Long identity", VK_F13, 0, [](void*) {}, nullptr};
        assert(Register(&longOwner, "long.owner", &item) == GAKU_OK);
        assert(SetOverride(longFile, "long.owner", item.actionId, VK_F14 + static_cast<uint32_t>(i % 11), GAKU_HOTKEY_MOD_ALT) == GAKU_OK);
    }
    std::vector<wchar_t> oldBuffer(8192);
    assert(GetPrivateProfileSectionW(L"hotkeys", oldBuffer.data(), static_cast<DWORD>(oldBuffer.size()), longFile.c_str()) == oldBuffer.size() - 2);
    RetireOwner(&longOwner);
    LoadOverrides(longFile);
    for (size_t i = 0; i < actions.size(); ++i) {
        GakuHotkeyBinding item{1, sizeof(item), actions[i].c_str(), "Long identity", VK_F13, 0, [](void*) {}, nullptr};
        assert(Register(&longOwner, "long.owner", &item) == GAKU_OK);
        const auto row = HotkeyRow("long.owner", item.actionId);
        assert(row.virtualKey == VK_F14 + i % 11 && row.modifiers == GAKU_HOTKEY_MOD_ALT && row.overridden);
    }
    GakuHotkeyBinding watch{1, sizeof(watch), "watch", "Truncation watch", VK_F13, 0, [](void*) {}, nullptr};
    assert(Register(&watchOwner, "truncation", &watch) == GAKU_OK);
    assert(SetOverride(longFile, "truncation", "watch", VK_F15, 0) == GAKU_OK);
    // Overflow must reject the entire section, including its valid first entries.
    // Use a new path so this native file write never relies on INI cache flushing.
    const auto overflowFile = root / (L"hotkey-overflow-" + std::to_wstring(GetCurrentProcessId()) + L".ini");
    FILE* overflow = _wfopen(overflowFile.c_str(), L"w");
    assert(overflow);
    std::fprintf(overflow, "[hotkeys]\nv2:7472756e636174696f6e:7761746368=F16\n");
    const std::string padding(160, 'q');
    for (int i = 0; i < 200; ++i) std::fprintf(overflow, "padding%d.%s=F20\n", i, padding.c_str());
    std::fclose(overflow);
    LoadOverrides(overflowFile);
    assert(HotkeyRow("truncation", "watch").virtualKey == VK_F15);
    watch.virtualKey = VK_F14;
    assert(Register(&watchOwner, "truncation", &watch) == GAKU_OK);
    assert(HotkeyRow("truncation", "watch").virtualKey == VK_F15); // rejected load kept the old cache too
    RetireOwner(&longOwner); RetireOwner(&watchOwner);
}

// --- Shared actor entry ------------------------------------------------------
// The loader owns the only detour on the game's actor LateUpdate. Participants
// registered through the ABI must bracket the original exactly once per call.
std::vector<std::string> g_actorEntryEvents;
int g_originalCalls = 0;
void RecordBeforeA(void*, void*) { g_actorEntryEvents.emplace_back("before.a"); }
void RecordBeforeB(void*, void*) { g_actorEntryEvents.emplace_back("before.b"); }
void RecordAfterA(void*, void*) { g_actorEntryEvents.emplace_back("after.a"); }
void RecordAfterThrows(void*, void*) { g_actorEntryEvents.emplace_back("before.throws"); throw 7; }
void CountOriginal(void*, void*) { ++g_originalCalls; g_actorEntryEvents.emplace_back("original"); }
GakuActorEntryBinding Binding(uint32_t phase, const char* name, void (*callback)(void*, void*), void* user = nullptr) {
    GakuActorEntryBinding binding{GAKU_SERVICE_VERSION, sizeof(GakuActorEntryBinding), phase, name, callback, user};
    return binding;
}

// --- Snapshot immutability ---------------------------------------------------
// A participant that re-registers its own owner's phase from inside a callback
// must not change the version the running invocation already captured.
GakuActorEntryService* g_registeringEntryService = nullptr;
void RecordAfterOld(void*, void*) { g_actorEntryEvents.emplace_back("after.old"); }
void RecordAfterNew(void*, void*) { g_actorEntryEvents.emplace_back("after.new"); }
void ReplacingBefore(void*, void*) {
    g_actorEntryEvents.emplace_back("before.replacing");
    auto replacement = Binding(GAKU_ACTOR_ENTRY_AFTER, "a.after", RecordAfterNew);
    assert(g_registeringEntryService->registerEntry(g_registeringEntryService->context, &replacement) == GAKU_OK);
}

// --- Registration/retirement interleave --------------------------------------
HANDLE g_registerPaused = nullptr, g_registerResume = nullptr;
void PauseRegistration() {
    SetEvent(g_registerPaused);
    WaitForSingleObject(g_registerResume, 5000);
}

// --- Actor participants vs the desktop callback gate -------------------------
// Participants read plugin state that the desktop UI writes (free camera,
// subtitle offsets). They must therefore run inside the same gate that
// serializes desktop frames, while the game original stays outside it.
HANDLE g_desktopGateHeld = nullptr, g_desktopGateRelease = nullptr;
std::atomic_bool g_desktopFrameActive{false};
std::atomic_bool g_participantSawDesktopFrame{false};
std::atomic_int g_gateParticipantCalls{0};
int g_gateOriginalCalls = 0;
void* g_gateLastActor = nullptr;
void HoldDesktopGate(void*) {
    g_desktopFrameActive.store(true, std::memory_order_release);
    SetEvent(g_desktopGateHeld);
    WaitForSingleObject(g_desktopGateRelease, 5000);
    g_desktopFrameActive.store(false, std::memory_order_release);
}
void GateParticipant(void*, void* actor) {
    g_participantSawDesktopFrame.store(g_desktopFrameActive.load(std::memory_order_acquire),
        std::memory_order_release);
    g_gateLastActor = actor;
    g_gateParticipantCalls.fetch_add(1, std::memory_order_relaxed);
}
void GateOriginal(void*, void*) { ++g_gateOriginalCalls; }
}

int wmain(int argc, wchar_t** argv) {
    assert(argc == 2 || argc == 3);
    assert(GakuLoader::ParseConfigFlag(L" \t FaLsE ", true) == false);
    assert(GakuLoader::ParseConfigFlag(L"0", true) == false);
    assert(GakuLoader::ParseConfigFlag(L"NO", true) == false);
    assert(GakuLoader::ParseConfigFlag(L" true ", false) == true);
    assert(GakuLoader::ParseConfigFlag(L"1", false) == true);
    assert(GakuLoader::ParseConfigFlag(L"YES", false) == true);
    assert(GakuLoader::ParseConfigFlag(L"typo", true) == true);
    assert(GakuLoader::ParseConfigFlag(L"typo", false) == false);

    const std::filesystem::path root(argv[1]);
    const auto pluginDir = root / L"GakuLoader" / L"plugins";
    DeleteMarker(pluginDir, L"legacy-dllmain.txt");
    DeleteMarker(pluginDir, L"legacy-query.txt");
    DeleteMarker(pluginDir, L"legacy-init.txt");
    g_keysHeld.clear();
    g_foreground = true; g_textInput = false;

    GakuLoader::DisableHotkeyPollerForTest();
    GakuLoader::Initialize(root, root / "GakuLoader");
    // Native activation is a separate phase: nothing is loaded by Initialize.
    assert(GakuLoader::GetLoadedPlugins().empty());
    assert(!GakuLoader::IsRuntimeReady());
    GakuLoader::ActivatePlugins();

    const auto& plugins = GakuLoader::GetLoadedPlugins();
    if (argc == 3 && std::wcscmp(argv[2], L"filtered") == 0) {
        // A config flag must skip LoadLibrary entirely, so the legacy DllMain
        // never runs and no pre-reset module is even resident.
        assert(plugins.size() == 2);
        assert(GetModuleHandleW(L"legacy-fixture.dll") == nullptr);
        assert(!std::filesystem::exists(pluginDir / L"legacy-dllmain.txt"));
        assert(GakuLoader::BindMainThread(GetCurrentThreadId()));
        GakuLoader::Shutdown();
        puts("PASS: per-filename config skips a pre-reset DLL before LoadLibrary");
        return 0;
    }
    assert(plugins.size() == 2); // the legacy DLL is probed, refused and released
    assert(!plugins[0].failed && !plugins[1].failed);
    assert(plugins[0].id == "fixture.a" && plugins[1].id == "fixture.b");
    assert(plugins[0].activated && !plugins[0].runtimeReady);
    assert(std::filesystem::exists(pluginDir / L"legacy-dllmain.txt"));
    assert(!std::filesystem::exists(pluginDir / L"legacy-query.txt")); // old entry never called
    assert(!std::filesystem::exists(pluginDir / L"legacy-init.txt"));

    const HMODULE moduleA = plugins[0].handle;
    const HMODULE moduleB = plugins[1].handle;
    const auto enqueue = reinterpret_cast<FixtureEnqueueFn>(GetProcAddress(moduleA, "GakuFixture_Enqueue"));
    const auto hook = reinterpret_cast<FixtureHookFn>(GetProcAddress(moduleA, "GakuFixture_Hook"));
    const auto blockDesktop = reinterpret_cast<FixtureBlockFn>(GetProcAddress(moduleA, "GakuFixture_BlockDesktop"));
    const auto blockTick = reinterpret_cast<FixtureBlockFn>(GetProcAddress(moduleA, "GakuFixture_BlockTick"));
    const auto unregisterB = reinterpret_cast<FixtureVoidFn>(GetProcAddress(moduleB, "GakuFixture_UnregisterHotkeys"));
    assert(enqueue && hook && blockDesktop && blockTick && unregisterB);

    auto a = ReadFixture(moduleA);
    auto b = ReadFixture(moduleB);
    assert(a.activateCount == 1 && a.contractFailures == 0);
    assert(b.activateCount == 1 && b.contractFailures == 0);
    assert(a.activateThread == GetCurrentThreadId());
    assert(a.readyCount == 0 && a.tickCount == 0 && a.actorTickCount == 0);
    assert(a.hotkeyRegistrations == 2 && b.hotkeyRegistrations == 2);
    assert(a.hotkeyStatus == GAKU_OK);

    GakuLoader::DesktopHostSnapshot desktopSnapshot;
    assert(GakuLoader::SnapshotDesktopHost(desktopSnapshot));
    assert(desktopSnapshot.plugins.size() == 2 && desktopSnapshot.activated && !desktopSnapshot.runtimeReady);
    assert(desktopSnapshot.plugins[0].hasPanel && desktopSnapshot.plugins[0].activated);
    assert(desktopSnapshot.plugins[1].hasPanel && desktopSnapshot.plugins[1].id == "fixture.b");
    GakuLifecycleServiceV1 lifecycleA{}, lifecycleB{}, lifecycleSentinel;
    std::memset(&lifecycleSentinel, 0x5a, sizeof(lifecycleSentinel));
    const auto unchangedLifecycle = lifecycleSentinel;
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_LIFECYCLE,
        2, sizeof(lifecycleSentinel), &lifecycleSentinel) == GAKU_E_VERSION);
    assert(std::memcmp(&lifecycleSentinel, &unchangedLifecycle, sizeof(lifecycleSentinel)) == 0);
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_LIFECYCLE,
        1, sizeof(lifecycleSentinel) - 1, &lifecycleSentinel) == GAKU_E_SIZE);
    assert(std::memcmp(&lifecycleSentinel, &unchangedLifecycle, sizeof(lifecycleSentinel)) == 0);
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_LIFECYCLE,
        1, sizeof(lifecycleA), &lifecycleA) == GAKU_OK);
    assert(plugins[1].host.queryService(plugins[1].host.hostContext, GAKU_SERVICE_LIFECYCLE,
        1, sizeof(lifecycleB), &lifecycleB) == GAKU_OK);
    assert(!lifecycleA.isStopping(lifecycleA.context) && !lifecycleB.isStopping(lifecycleB.context));

    if (argc == 3 && (std::wcscmp(argv[2], L"exit-batch") == 0 ||
                      std::wcscmp(argv[2], L"exit-batch-fail") == 0)) {
        const bool failBatch = std::wcscmp(argv[2], L"exit-batch-fail") == 0;
        assert(GakuLoader::BindMainThread(GetCurrentThreadId()));
        GakuHookService hooks[2]{};
        for (size_t i = 0; i < 2; ++i) {
            const auto& host = plugins[i].host;
            assert(host.queryService(host.hostContext, GAKU_SERVICE_HOOKS,
                1, sizeof(hooks[i]), &hooks[i]) == GAKU_OK);
        }
        GakuHookRequest pair[]{
            {reinterpret_cast<void*>(&BatchTargetA), reinterpret_cast<void*>(&BatchDetourA), reinterpret_cast<void**>(&batchOriginalA)},
            {reinterpret_cast<void*>(&BatchTargetB), reinterpret_cast<void*>(&BatchDetourB), reinterpret_cast<void**>(&batchOriginalB)}
        };
        auto* hostTarget = reinterpret_cast<void*>(&ReclaimAfterRetireTarget);
        auto* present = reinterpret_cast<void*>(&TestPresent);
        GakuLoader::SetPresentHookTargetForTest(present);
        auto& first = hooks[0];
        auto& second = hooks[1];
        assert(first.acquireBatch(first.context, 2, pair) == GAKU_OK);
        assert(first.acquire(first.context, present, reinterpret_cast<void*>(&PresentA), reinterpret_cast<void**>(&presentNextA)) == GAKU_OK);
        assert(second.acquire(second.context, present, reinterpret_cast<void*>(&PresentB), reinterpret_cast<void**>(&presentNextB)) == GAKU_OK);
        assert(TestPresent(nullptr, 1, 2) == 34);
        assert(GakuLoader::AcquireHostHook(hostTarget, reinterpret_cast<void*>(&ReclaimDetour1),
            reinterpret_cast<void**>(&reclaimOriginal)) == GAKU_OK);
        assert(GakuLoader::AcquireProcessLifetimeHostHook(reinterpret_cast<void*>(&PersistentTarget),
            reinterpret_cast<void*>(&PersistentDetour), reinterpret_cast<void**>(&persistentOriginal)) == GAKU_OK);
        assert(BatchTargetA(4) == 113 && BatchTargetB(4) == 207 && ReclaimAfterRetireTarget(4) == 1021);

        GakuLoader::RequestShutdown(); // a request alone must still release synchronously
        GakuLoader::FailHookDisableForTest(pair[0].target);
        assert(first.release(first.context, pair[0].target) == GAKU_E_INTERNAL && BatchTargetA(4) == 113);
        GakuLoader::BeginExitTeardown();
        assert(second.release(second.context, pair[0].target) == GAKU_E_CONFLICT);
        assert(first.release(first.context, pair[0].target) == GAKU_OK && BatchTargetA(4) == 6);
        assert(first.release(first.context, pair[0].target) == GAKU_E_UNAVAILABLE);
        assert(first.acquireBatch(first.context, 2, pair) == GAKU_E_SHUTTING_DOWN);
        assert(GakuLoader::ReleaseHostHook(hostTarget) == GAKU_OK && ReclaimAfterRetireTarget(4) == 21);
        assert(first.release(first.context, present) == GAKU_OK && TestPresent(nullptr, 1, 2) == 24);
        assert(second.release(second.context, present) == GAKU_OK && TestPresent(nullptr, 1, 2) == 4);
        assert(BatchTargetB(4) == 207);
        GakuLoader::Shutdown(); // retire B without an explicit release
        assert(BatchTargetB(4) == 7 && PersistentTarget(4) == 25);

        // The patches, but none of the ordinary detours, are still live.
        void* targets[]{pair[0].target, pair[1].target, hostTarget, present};
        for (auto* target : targets) assert(MH_EnableHook(target) == MH_ERROR_ENABLED);
        if (!failBatch) GakuLoader::FailHookDisableForTest(nullptr);
        GakuLoader::DisableOwnedHooksForExit();
        GakuLoader::DisableOwnedHooksForExit();
        assert(BatchTargetA(4) == 6 && BatchTargetB(4) == 7 && batchOriginalA(4) == 6);
        assert(PersistentTarget(4) == 25 && TestPresent(nullptr, 1, 2) == 4);
        for (auto* target : targets) {
            if (failBatch) assert(MH_EnableHook(target) == MH_ERROR_ENABLED);
            else assert(MH_DisableHook(target) == MH_ERROR_DISABLED);
        }
        puts(failBatch ? "PASS: failed exit batch remains pass-through" :
            "PASS: explicit release, retirement, shared Present and host hooks bypass before one exit batch");
        return 0;
    }

    if (argc == 3 && std::wcscmp(argv[2], L"cancel-runtime") == 0) {
        const auto waitForStop = reinterpret_cast<FixtureBlockFn>(GetProcAddress(moduleA, "GakuFixture_WaitRuntimeForStop"));
        assert(waitForStop);
        waitForStop(0);
        std::thread initializing([] { GakuLoader::NotifyRuntimeReady(); });
        const auto deadline = GetTickCount64() + 2000;
        while (!waitForStop(1) && GetTickCount64() < deadline) Sleep(1);
        assert(waitForStop(1));
        assert(GakuLoader::SnapshotDesktopHost(desktopSnapshot) && desktopSnapshot.runtimeReady);
        assert(!desktopSnapshot.plugins[0].runtimeReady && !desktopSnapshot.plugins[1].runtimeReady);
        const auto cancelStarted = GetTickCount64();
        GakuLoader::RequestShutdown();
        initializing.join();
        assert(GetTickCount64() - cancelStarted < 2000);
        a = ReadFixture(moduleA); b = ReadFixture(moduleB);
        assert(a.readyCount == 1 && a.contractFailures == 0 && b.readyCount == 0);
        assert(lifecycleA.isStopping(lifecycleA.context));
        assert(GakuLoader::BindMainThread(GetCurrentThreadId()));
        GakuLoader::Shutdown();
        puts("PASS: runtime callback reads status/cancellation while holding gate; shutdown cancels wait and skips later runtime callbacks");
        return 0;
    }

    // Runtime ready is delivered from a loader worker thread, not the main thread.
    const DWORD mainThread = GetCurrentThreadId();
    // Arbitrary workers must not claim main-thread identity by ticking first.
    std::thread earlyForeign([] { GakuLoader::TickFrame(0.016f); });
    earlyForeign.join();
    assert(ReadFixture(moduleA).tickCount == 0);
    assert(GakuLoader::BindMainThread(mainThread));
    std::thread runtime([] { GakuLoader::NotifyRuntimeReady(); });
    runtime.join();
    a = ReadFixture(moduleA);
    assert(a.readyCount == 1 && a.readyThread != mainThread);
    assert(GakuLoader::IsRuntimeReady());

    // The frame pump runs with no actor at all and drains the queue first.
    GakuLoader::TickFrame(0.016f);
    a = ReadFixture(moduleA);
    assert(a.tickCount == 1 && a.tickThread == mainThread);
    assert(a.taskCount == 1 && a.nestedTaskCount == 0);
    assert(GakuLoader::SnapshotDesktopHost(desktopSnapshot) && desktopSnapshot.runtimeReady);
    GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleA).nestedTaskCount == 1); // enqueued by a task, runs next frame
    GakuLoader::TickActor(reinterpret_cast<void*>(uintptr_t{1}), 0.016f);
    GakuLoader::TickActor(reinterpret_cast<void*>(uintptr_t{2}), 0.016f);
    GakuLoader::TickActor(nullptr, 0.016f);
    a = ReadFixture(moduleA);
    assert(a.actorTickCount == 3 && a.actorACount == 1 && a.actorBCount == 1 && a.otherActorCount == 1);
    assert(ReadFixture(moduleB).tickCount == 2 && ReadFixture(moduleB).actorTickCount == 3);

    // Wrong-thread dispatch is rejected without running plugin callbacks.
    std::thread foreign([] { GakuLoader::TickFrame(0.016f); });
    foreign.join();
    assert(ReadFixture(moduleA).tickCount == 2);

    // --- Hotkey registry ---------------------------------------------------
    // A single physical press dispatches exactly once, and only after the main
    // thread drains the queue.
    Hold(0x78); // F9 -> fixture.a beta
    assert(!Pump());
    assert(ReadFixture(moduleA).hotkeyCount == 0);
    GakuLoader::TickFrame(0.016f);
    a = ReadFixture(moduleA);
    assert(a.hotkeyCount == 1 && a.hotkeyThread == mainThread);
    Pump(); GakuLoader::TickFrame(0.016f); // still held: no auto-repeat
    assert(ReadFixture(moduleA).hotkeyCount == 1);
    // A dropped KeyUp must not leave the binding latched. Clearing the simulated
    // key state (as if WM_KEYUP never arrived) and letting one poll observe the
    // release must re-arm the edge, so the next physical press fires exactly once
    // (net hotkeyCount stays 2 for the assertions below).
    { std::lock_guard<std::mutex> lock(g_keyMutex); g_keysHeld.clear(); } // lose the KeyUp
    Pump(); GakuLoader::TickFrame(0.016f);        // poll observes the release, no dispatch
    assert(ReadFixture(moduleA).hotkeyCount == 1); // no replay from the lost KeyUp
    Hold(0x78); Pump(); GakuLoader::TickFrame(0.016f); // next press re-arms the edge
    assert(ReadFixture(moduleA).hotkeyCount == 2);     // exactly +1, not stuck
    Release(0x78); Pump();

    // Ctrl+M is claimed by both fixtures: both bindings are already conflicted
    // from registration, neither fires, and neither plugin is rejected.
    assert(ConflictCount() == 2);
    Hold(0x11); Hold('M');
    Pump(); GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleA).hotkeyCount == 2 && ReadFixture(moduleB).hotkeyCount == 0);
    assert(ConflictCount() == 2);
    // The unaffected binding of the conflicting owner still works.
    Hold(0x10); Hold(0x79); // Ctrl+Shift+F10 -> fixture.b gamma
    Pump(); GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleB).hotkeyCount == 1);
    Release(0x79); Release(0x10); Release('M'); Release(0x11); Pump();
    // Resolving the conflict re-enables the remaining binding.
    unregisterB();
    assert(ConflictCount() == 0);
    Hold(0x11); Hold('M'); Pump(); GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleA).hotkeyCount == 3);
    Release('M'); Release(0x11); Pump();

    // F1 is the manager toggle, fires once per press, and needs no game frame.
    Hold(0x70);
    assert(Pump());
    assert(!Pump()); // held
    Release(0x70); Pump();
    Hold(0x70);
    assert(Pump());
    Release(0x70); Pump();
    assert(ReadFixture(moduleA).hotkeyCount == 3); // F1 is not a plugin action

    // Focus loss and text input never dispatch and never replay later.
    const uint32_t before = ReadFixture(moduleA).hotkeyCount;
    g_foreground = false;
    Release(0x78); Pump(); Hold(0x78); Pump(); GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleA).hotkeyCount == before);
    g_foreground = true;
    Pump(); GakuLoader::TickFrame(0.016f); // still held on return: primed, no replay
    assert(ReadFixture(moduleA).hotkeyCount == before);
    Release(0x78); Pump();
    g_textInput = true;
    Hold(0x78); Pump(); GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleA).hotkeyCount == before);
    g_textInput = false; Release(0x78); Pump();
    Hold(0x78); Pump(); GakuLoader::TickFrame(0.016f);
    assert(ReadFixture(moduleA).hotkeyCount == before + 1);
    Release(0x78); Pump();

    // The documented ini key must bind the real Motion owner-local action,
    // without accidentally requiring "gakumotion.gakumotion.show-gui".
    const auto overrideFile = root / L"hotkey-override-test.ini";
    assert(WritePrivateProfileStringW(L"hotkeys", nullptr, nullptr, overrideFile.c_str()));
    assert(WritePrivateProfileStringW(L"hotkeys", L"gakumotion.show-gui", L"Ctrl+Shift+M", overrideFile.c_str()));
    GakuLoader::Hotkeys::LoadOverrides(overrideFile);
    int temporaryOwner = 0;
    GakuHotkeyBinding overrideBinding{1, sizeof(GakuHotkeyBinding), "show-gui", "Motion GUI", 'M',
        GAKU_HOTKEY_MOD_CTRL, [](void*) {}, nullptr};
    assert(GakuLoader::Hotkeys::Register(&temporaryOwner, "gakumotion", &overrideBinding) == GAKU_OK);
    const auto overridden = GakuLoader::Hotkeys::Snapshot();
    const auto motionBinding = std::find_if(overridden.begin(), overridden.end(), [](const auto& row) {
        return row.pluginId == "gakumotion" && row.actionId == "show-gui";
    });
    assert(motionBinding != overridden.end() && motionBinding->modifiers ==
        (GAKU_HOTKEY_MOD_CTRL | GAKU_HOTKEY_MOD_SHIFT) && !motionBinding->conflicted);

    // Manager edits write through to the ini and the running registry. A held
    // capture key cannot become an action press when the binding is changed.
    const auto editedRow = [&] {
        const auto rows = GakuLoader::Hotkeys::Snapshot();
        const auto row = std::find_if(rows.begin(), rows.end(), [](const auto& item) {
            return item.pluginId == "gakumotion" && item.actionId == "show-gui";
        });
        assert(row != rows.end());
        return *row;
    };
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "GakuMotion", "Show-Gui", 'K', GAKU_HOTKEY_MOD_CTRL) == GAKU_E_UNAVAILABLE);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", 'K', GAKU_HOTKEY_MOD_CTRL) == GAKU_OK);
    assert(editedRow().virtualKey == 'K' && editedRow().overridden);
    assert(GakuLoader::ReadConfigValue(overrideFile, L"hotkeys", L"v2:67616b756d6f74696f6e:73686f772d677569") == L"Ctrl+K");
    assert(GakuLoader::ReadConfigValue(overrideFile, L"hotkeys", L"gakumotion.show-gui") == L"Ctrl+Shift+M");
    GakuLoader::Hotkeys::PollResult editedPoll;
    Hold(VK_CONTROL); Hold('K');
    GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    assert(editedPoll.actions.empty());
    Release('K'); GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    Hold('K'); GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    assert(editedPoll.actions.size() == 1 && editedPoll.actions[0].owner == &temporaryOwner);
    GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    assert(editedPoll.actions.empty());
    GakuLoader::Hotkeys::SetCaptureActive(true);
    Release('K'); GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    Hold('K'); Hold(VK_F1); GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    assert(editedPoll.actions.empty() && !editedPoll.managerToggle);
    GakuLoader::Hotkeys::SetCaptureActive(false);
    GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    assert(editedPoll.actions.empty() && !editedPoll.managerToggle);
    Release('K'); Release(VK_CONTROL); Release(VK_F1); GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    Hold(VK_F1); GakuLoader::Hotkeys::Poll(Context(), editedPoll);
    assert(editedPoll.managerToggle);
    Release(VK_F1); GakuLoader::Hotkeys::Poll(Context(), editedPoll);

    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", VK_F1, 0) == GAKU_E_CONFLICT);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", 300, 0) == GAKU_E_INVALID_ARGUMENT);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", 'K', 0x80000000) == GAKU_E_INVALID_ARGUMENT);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", 0, GAKU_HOTKEY_MOD_CTRL) == GAKU_E_INVALID_ARGUMENT);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", VK_CONTROL, 0) == GAKU_E_INVALID_ARGUMENT);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "", 'K', 0) == GAKU_E_INVALID_ARGUMENT);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "bad\nkey", 'K', 0) == GAKU_E_UNAVAILABLE);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "missing", 'K', 0) == GAKU_E_UNAVAILABLE);
    assert(editedRow().virtualKey == 'K' && editedRow().modifiers == GAKU_HOTKEY_MOD_CTRL);

    const auto blockedOverride = root / L"hotkey-ini-directory";
    std::filesystem::create_directories(blockedOverride);
    assert(GakuLoader::Hotkeys::SetOverride(blockedOverride, "gakumotion", "show-gui", 'P', 0) == GAKU_E_INTERNAL);
    assert(GakuLoader::Hotkeys::ResetOverride(blockedOverride, "gakumotion", "show-gui") == GAKU_E_INTERNAL);
    assert(editedRow().virtualKey == 'K' && editedRow().modifiers == GAKU_HOTKEY_MOD_CTRL);
    // A plugin can update its declared default while the user's override stays
    // active; reset follows the latest declaration without deleting old aliases.
    overrideBinding.virtualKey = 'J'; overrideBinding.modifiers = 0;
    assert(GakuLoader::Hotkeys::Register(&temporaryOwner, "gakumotion", &overrideBinding) == GAKU_OK);
    assert(editedRow().virtualKey == 'K'); // failed write never changed the cache
    assert(GakuLoader::Hotkeys::ResetOverride(overrideFile, "gakumotion", "show-gui") == GAKU_OK);
    assert(editedRow().virtualKey == 'J' && !editedRow().overridden);
    assert(GakuLoader::ReadConfigValue(overrideFile, L"hotkeys", L"v2:67616b756d6f74696f6e:73686f772d677569") == L"<default>");
    assert(GakuLoader::ReadConfigValue(overrideFile, L"hotkeys", L"gakumotion.show-gui") == L"Ctrl+Shift+M");
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", 0, 0) == GAKU_OK);
    assert(editedRow().unbound && editedRow().overridden);
    GakuLoader::Hotkeys::LoadOverrides(overrideFile);
    assert(GakuLoader::Hotkeys::Register(&temporaryOwner, "gakumotion", &overrideBinding) == GAKU_OK);
    assert(editedRow().unbound);
    assert(GakuLoader::Hotkeys::ResetOverride(overrideFile, "gakumotion", "show-gui") == GAKU_OK);

    int conflictingOwner = 0;
    GakuHotkeyBinding conflictingBinding{1, sizeof(GakuHotkeyBinding), "same-key", "Same key", 'J', 0, [](void*) {}, nullptr};
    assert(GakuLoader::Hotkeys::Register(&conflictingOwner, "edit-test", &conflictingBinding) == GAKU_OK);
    assert(editedRow().conflicted && ConflictCount() == 2);
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", 'K', 0) == GAKU_OK);
    assert(!editedRow().conflicted && ConflictCount() == 0);
    assert(GakuLoader::Hotkeys::ResetOverride(overrideFile, "gakumotion", "show-gui") == GAKU_OK);
    assert(editedRow().conflicted && ConflictCount() == 2);
    GakuLoader::Hotkeys::RetireOwner(&conflictingOwner);
    assert(!editedRow().conflicted);

    // A captured key without a common short name round-trips through restart.
    assert(GakuLoader::Hotkeys::SetOverride(overrideFile, "gakumotion", "show-gui", VK_NUMPAD4, GAKU_HOTKEY_MOD_ALT) == GAKU_OK);
    GakuLoader::Hotkeys::RetireOwner(&temporaryOwner);

    TestHotkeyIdentities(root);
    GakuLoader::Hotkeys::LoadOverrides(overrideFile);
    assert(GakuLoader::Hotkeys::Register(&temporaryOwner, "gakumotion", &overrideBinding) == GAKU_OK);
    assert(editedRow().virtualKey == VK_NUMPAD4 && editedRow().modifiers == GAKU_HOTKEY_MOD_ALT);
    assert(GakuLoader::Hotkeys::ResetOverride(overrideFile, "gakumotion", "show-gui") == GAKU_OK);
    GakuLoader::Hotkeys::RetireOwner(&temporaryOwner);

    // --- Desktop panel dispatch --------------------------------------------
    GakuLoader::DispatchDesktopPanel("unknown.plugin");
    assert(ReadFixture(moduleA).desktopCount == 0 && ReadFixture(moduleB).desktopCount == 0);
    GakuLoader::DispatchDesktopPanel("fixture.b");
    assert(ReadFixture(moduleB).desktopCount == 1);
    GakuLoader::DispatchDesktopPanel("fixture.a");
    assert(ReadFixture(moduleA).desktopCount == 1);
    assert(GakuLoader::SnapshotDesktopHost(desktopSnapshot) && desktopSnapshot.plugins[0].activated);

    // --- Optional loader-internal web-panel discovery ----------------------
    GakuWebPanelServiceV1 webPanel{};
    webPanel.abiVersion = GAKU_WEB_PANEL_VERSION;
    webPanel.structSize = sizeof(webPanel);
    webPanel.context = plugins[0].host.hostContext;
    webPanel.getAssets = TestWebPanelGetAssets;
    webPanel.handleMessage = TestWebPanelHandleMessage;
    assert(plugins[0].host.registerService(plugins[0].host.hostContext,
        "fixture.a.web-panel/v1", sizeof(webPanel), &webPanel) == GAKU_OK);
    GakuWebPanelServiceV1 queriedWebPanel{};
    assert(GakuLoader::QueryWebPanelService("fixture.a", &queriedWebPanel) == GAKU_OK);
    assert(queriedWebPanel.context == plugins[0].host.hostContext &&
        queriedWebPanel.getAssets == TestWebPanelGetAssets &&
        queriedWebPanel.handleMessage == TestWebPanelHandleMessage);
    assert(GakuLoader::QueryWebPanelService("fixture.b", &queriedWebPanel) == GAKU_E_UNAVAILABLE);
    assert(GakuLoader::QueryWebPanelService("fixture.a", nullptr) == GAKU_E_INVALID_ARGUMENT);
    GakuWebPanelServiceV1 crossOwnerPanel = webPanel;
    assert(plugins[0].host.registerService(plugins[0].host.hostContext,
        "fixture.b.web-panel/v1", sizeof(crossOwnerPanel), &crossOwnerPanel) == GAKU_OK);
    assert(GakuLoader::QueryWebPanelService("fixture.b", &queriedWebPanel) == GAKU_E_CONFLICT);

    // --- Gate contention ---------------------------------------------------
    // A plugin callback on the main thread must reject the whole desktop frame.
    blockTick(0);
    std::atomic_uint rejectedBuildCalls{0};
    std::thread rejectedDesktop([&] {
        const auto deadline = GetTickCount64() + 2000;
        while (!blockTick(1) && GetTickCount64() < deadline) Sleep(1);
        assert(blockTick(1));
        assert(!GakuLoader::TryDispatchDesktopFrame([](void* value) { ++*static_cast<std::atomic_uint*>(value); }, &rejectedBuildCalls));
        GakuLoader::DesktopHostSnapshot whileBusy;
        assert(GakuLoader::SnapshotDesktopHost(whileBusy) && whileBusy.plugins.size() == 2);
        assert(whileBusy.plugins[0].runtimeReady && !whileBusy.shuttingDown);
        assert(!lifecycleA.isStopping(lifecycleA.context));
        blockTick(2);
    });
    GakuLoader::TickFrame(0.016f);
    rejectedDesktop.join();
    assert(rejectedBuildCalls == 0);

    // A held desktop frame must not starve actor updates.
    blockDesktop(0);
    std::thread holder([&] {
        assert(GakuLoader::TryDispatchDesktopFrame([](void*) {
            GakuLoader::DispatchDesktopPanel("fixture.a");
        }, nullptr));
    });
    const auto deadline = GetTickCount64() + 2000;
    while (!blockDesktop(1) && GetTickCount64() < deadline) Sleep(1);
    assert(blockDesktop(1));
    const auto waitingBegin = GetTickCount64();
    GakuLoader::TickActor(reinterpret_cast<void*>(uintptr_t{1}), 0.016f);
    const auto waitingElapsed = GetTickCount64() - waitingBegin;
    blockDesktop(2);
    holder.join();
    assert(waitingElapsed >= 10 && waitingElapsed < 2000);
    a = ReadFixture(moduleA);
    assert(a.actorACount == 2);
    assert(a.overlapCount == 0);

    // --- Owned hooks -------------------------------------------------------
    assert(hook(2) == 5);
    assert(hook(0) == GAKU_OK && hook(2) == 15);
    assert(hook(0) == GAKU_E_CONFLICT); // duplicate acquisition cannot steal an owner
    assert(hook(1) == GAKU_OK && hook(2) == 5);
    assert(hook(0) == GAKU_OK && hook(2) == 15); // retained trampoline supports same-owner reenable
    assert(GakuLoader::AcquireProcessLifetimeHostHook(reinterpret_cast<void*>(&PersistentTarget),
        reinterpret_cast<void*>(&PersistentDetour), reinterpret_cast<void**>(&persistentOriginal)) == GAKU_OK);
    assert(PersistentTarget(4) == 25);

    GakuHookService batchHooks{}, otherHooks{};
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_HOOKS,
        1, sizeof(batchHooks), &batchHooks) == GAKU_OK);
    assert(plugins[1].host.queryService(plugins[1].host.hostContext, GAKU_SERVICE_HOOKS,
        1, sizeof(otherHooks), &otherHooks) == GAKU_OK);
    GakuHookRequest batch[] = {
        {reinterpret_cast<void*>(&BatchTargetA), reinterpret_cast<void*>(&BatchDetourA), reinterpret_cast<void**>(&batchOriginalA)},
        {reinterpret_cast<void*>(&BatchTargetB), reinterpret_cast<void*>(&BatchDetourB), reinterpret_cast<void**>(&batchOriginalB)}
    };
    const auto goodSecond = batch[1];
    batch[1].target = reinterpret_cast<void*>(uintptr_t{1}); // create fails after A was prepared
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_E_INTERNAL);
    assert(!batchOriginalA && !batchOriginalB && BatchTargetA(4) == 6);
    batch[1] = batch[0];
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_E_INVALID_ARGUMENT);
    assert(!batchOriginalA && !batchOriginalB);
    batch[1] = goodSecond;
    batch[1].original = batch[0].original;
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_E_INVALID_ARGUMENT);
    batch[1] = goodSecond;
    GakuLoader::SetHookEnableObserverForTest(FirstEnabled);
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_OK);
    GakuLoader::SetHookEnableObserverForTest(nullptr);
    assert(BatchTargetA(4) == 113 && BatchTargetB(4) == 207);
    assert(batchHooks.release(batchHooks.context, batch[0].target) == GAKU_OK);
    assert(batchHooks.release(batchHooks.context, batch[1].target) == GAKU_OK);
    const auto retainedA = batchOriginalA;
    // Disabled hook leases (enabled=0) must be reclaimable by another plugin with
    // different detours via the host relay slot without calling MH_RemoveHook.
    GakuHookRequest otherBatch[] = {
        {reinterpret_cast<void*>(&BatchTargetA), reinterpret_cast<void*>(&OtherBatchDetourA), reinterpret_cast<void**>(&otherBatchOriginalA)},
        {reinterpret_cast<void*>(&BatchTargetB), reinterpret_cast<void*>(&OtherBatchDetourB), reinterpret_cast<void**>(&otherBatchOriginalB)}
    };
    assert(otherHooks.acquireBatch(otherHooks.context, 2, otherBatch) == GAKU_OK);
    assert(otherBatchOriginalA == retainedA);
    assert(BatchTargetA(4) == 36 && BatchTargetB(4) == 47);
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_E_CONFLICT);
    assert(otherHooks.release(otherHooks.context, otherBatch[0].target) == GAKU_OK);
    assert(otherHooks.release(otherHooks.context, otherBatch[1].target) == GAKU_OK);
    assert(batchOriginalA == retainedA && batchOriginalB(4) == 7);
    GakuLoader::FailHookEnableForTest(2);
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_E_INTERNAL);
    GakuLoader::FailHookEnableForTest(0);
    assert(BatchTargetA(4) == 6 && BatchTargetB(4) == 7);
    assert(batchOriginalA == retainedA && batchOriginalA(4) == 6 && batchOriginalB(4) == 7);
    assert(batchHooks.acquireBatch(batchHooks.context, 2, batch) == GAKU_OK);
    assert(BatchTargetA(4) == 113 && BatchTargetB(4) == 207);

    // AcquireBatch enable failure + rollback disable failure:
    // target 1 fails MH_DisableHook during rollback -> quarantined with pass-through to original;
    // target 2 disables cleanly -> remains reclaimable; target 3 never enabled -> disarmed & reclaimable.
    GakuHookRequest rbBatch[] = {
        {reinterpret_cast<void*>(&BatchRollbackQuarantineTarget), reinterpret_cast<void*>(&BatchRollbackQuarantineDetour), reinterpret_cast<void**>(&batchRbQuarantineOrig)},
        {reinterpret_cast<void*>(&BatchRollbackCleanTarget), reinterpret_cast<void*>(&BatchRollbackCleanDetour), reinterpret_cast<void**>(&batchRbCleanOrig)},
        {reinterpret_cast<void*>(&BatchRollbackFailTarget), reinterpret_cast<void*>(&BatchRollbackFailDetour), reinterpret_cast<void**>(&batchRbFailOrig)}
    };
    GakuLoader::FailHookEnableForTest(3);
    GakuLoader::FailHookDisableForTest(rbBatch[0].target);
    assert(batchHooks.acquireBatch(batchHooks.context, 3, rbBatch) == GAKU_E_INTERNAL);
    GakuLoader::FailHookEnableForTest(0);
    GakuLoader::FailHookDisableForTest(nullptr);
    assert(BatchRollbackQuarantineTarget(4) == 27); // pass-through to original despite failed disable
    assert(BatchRollbackCleanTarget(4) == 33);
    assert(BatchRollbackFailTarget(4) == 35);
    TestTargetFn rbUnusedOrig = nullptr;
    assert(batchHooks.acquire(batchHooks.context, rbBatch[0].target, rbBatch[0].detour,
        reinterpret_cast<void**>(&rbUnusedOrig)) == GAKU_E_CONFLICT); // quarantined slot rejects re-acquire
    assert(batchHooks.acquireBatch(batchHooks.context, 1, rbBatch) == GAKU_E_CONFLICT);
    assert(batchHooks.acquire(batchHooks.context, rbBatch[1].target, rbBatch[1].detour,
        reinterpret_cast<void**>(&batchRbCleanOrig)) == GAKU_OK); // cleanly rolled-back target is reclaimable
    assert(BatchRollbackCleanTarget(4) == 6033);
    assert(batchHooks.acquire(batchHooks.context, rbBatch[2].target, rbBatch[2].detour,
        reinterpret_cast<void**>(&batchRbFailOrig)) == GAKU_OK); // unreached target is reclaimable
    assert(BatchRollbackFailTarget(4) == 7035);

    // --- Optional process-lifetime protection leases -----------------------
    GakuProcessLifetimeHooksV1 retainA{}, retainB{};
    memset(&retainA, 0x7b, sizeof(retainA)); const auto untouchedRetain = retainA;
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_PROCESS_LIFETIME_HOOKS,
        2, sizeof(retainA), &retainA) == GAKU_E_VERSION);
    assert(memcmp(&retainA, &untouchedRetain, sizeof(retainA)) == 0);
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_PROCESS_LIFETIME_HOOKS,
        1, sizeof(retainA) - 1, &retainA) == GAKU_E_SIZE);
    assert(memcmp(&retainA, &untouchedRetain, sizeof(retainA)) == 0);
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_PROCESS_LIFETIME_HOOKS,
        1, sizeof(retainA), &retainA) == GAKU_OK);
    assert(plugins[1].host.queryService(plugins[1].host.hostContext, GAKU_SERVICE_PROCESS_LIFETIME_HOOKS,
        1, sizeof(retainB), &retainB) == GAKU_OK);
    assert(retainB.context == otherHooks.context && retainB.retainOwnedHooks);
    GakuHookRequest retainBatch[] = {
        {reinterpret_cast<void*>(&RetainedTargetA), reinterpret_cast<void*>(&RetainedDetourA), reinterpret_cast<void**>(&retainedOriginalA)},
        {reinterpret_cast<void*>(&RetainedTargetB), reinterpret_cast<void*>(&RetainedDetourB), reinterpret_cast<void**>(&retainedOriginalB)}
    };
    assert(otherHooks.acquireBatch(otherHooks.context, 2, retainBatch) == GAKU_OK);
    void* retainedTargets[]{retainBatch[0].target, retainBatch[1].target};
    void* badRetain[]{retainedTargets[0], nullptr};
    assert(retainB.retainOwnedHooks(retainB.context, 2, badRetain) == GAKU_E_INVALID_ARGUMENT);
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_OK); // no partial promotion
    assert(otherHooks.acquire(otherHooks.context, retainBatch[0].target, retainBatch[0].detour, retainBatch[0].original) == GAKU_OK);
    badRetain[1] = retainedTargets[0];
    assert(retainB.retainOwnedHooks(retainB.context, 2, badRetain) == GAKU_E_INVALID_ARGUMENT);
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_OK);
    assert(otherHooks.acquire(otherHooks.context, retainBatch[0].target, retainBatch[0].detour, retainBatch[0].original) == GAKU_OK);
    badRetain[1] = reinterpret_cast<void*>(uintptr_t{1});
    assert(retainB.retainOwnedHooks(retainB.context, 2, badRetain) == GAKU_E_UNAVAILABLE);
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_OK);
    assert(otherHooks.acquire(otherHooks.context, retainBatch[0].target, retainBatch[0].detour, retainBatch[0].original) == GAKU_OK);
    badRetain[1] = batch[0].target;
    assert(retainB.retainOwnedHooks(retainB.context, 2, badRetain) == GAKU_E_CONFLICT);
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_OK);
    assert(otherHooks.acquire(otherHooks.context, retainBatch[0].target, retainBatch[0].detour, retainBatch[0].original) == GAKU_OK);
    assert(otherHooks.release(otherHooks.context, retainedTargets[1]) == GAKU_OK);
    assert(retainB.retainOwnedHooks(retainB.context, 2, retainedTargets) == GAKU_E_UNAVAILABLE);
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_OK);
    assert(otherHooks.acquireBatch(otherHooks.context, 2, retainBatch) == GAKU_OK);
    assert(retainA.retainOwnedHooks(retainA.context, 2, retainedTargets) == GAKU_E_CONFLICT);
    assert(retainB.retainOwnedHooks(reinterpret_cast<void*>(uintptr_t{1}), 2, retainedTargets) == GAKU_E_INVALID_ARGUMENT);
    assert(retainB.retainOwnedHooks(retainB.context, 0, retainedTargets) == GAKU_E_INVALID_ARGUMENT);
    assert(retainB.retainOwnedHooks(retainB.context, 257, retainedTargets) == GAKU_E_INVALID_ARGUMENT);
    assert(retainB.retainOwnedHooks(retainB.context, 2, retainedTargets) == GAKU_OK);
    assert(retainB.retainOwnedHooks(retainB.context, 2, retainedTargets) == GAKU_OK); // idempotent
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_E_CONFLICT);
    assert(otherHooks.release(otherHooks.context, retainedTargets[1]) == GAKU_E_CONFLICT);
    assert(RetainedTargetA(4) == 315 && RetainedTargetB(4) == 416);
    void* unpromotedTarget = reinterpret_cast<void*>(&UnpromotedTarget);
    assert(otherHooks.acquire(otherHooks.context, unpromotedTarget, reinterpret_cast<void*>(&UnpromotedDetour),
        reinterpret_cast<void**>(&unpromotedOriginal)) == GAKU_OK);
    void* rollbackTargets[]{unpromotedTarget, batch[0].target};
    assert(retainB.retainOwnedHooks(retainB.context, 2, rollbackTargets) == GAKU_E_CONFLICT);
    assert(UnpromotedTarget(4) == 517);

    // --- Shared actor entry -------------------------------------------------
    // The loader keeps the only detour on the game's actor update; a plugin that
    // needs that entry registers a participant rather than a second lease.
    GakuActorEntryService entryA{};
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_ACTOR_ENTRY,
        GAKU_SERVICE_VERSION, sizeof(entryA), &entryA) == GAKU_OK);
    assert(entryA.context == plugins[0].host.hostContext && entryA.registerEntry && entryA.unregisterEntry);
    auto participant = Binding(GAKU_ACTOR_ENTRY_BEFORE, "invalid", RecordBeforeA);
    participant.structSize = sizeof(participant) - 1;
    assert(entryA.registerEntry(entryA.context, &participant) == GAKU_E_SIZE);
    participant = Binding(0, "invalid", RecordBeforeA);
    assert(entryA.registerEntry(entryA.context, &participant) == GAKU_E_INVALID_ARGUMENT);
    participant = Binding(GAKU_ACTOR_ENTRY_BEFORE, "invalid", nullptr);
    assert(entryA.registerEntry(entryA.context, &participant) == GAKU_E_INVALID_ARGUMENT);
    participant = Binding(GAKU_ACTOR_ENTRY_BEFORE, "invalid", RecordBeforeA);
    participant.abiVersion = GAKU_SERVICE_VERSION + 1;
    assert(entryA.registerEntry(entryA.context, &participant) == GAKU_E_VERSION);
    assert(GakuLoader::ActorEntry::Count() == 0);

    auto beforeA = Binding(GAKU_ACTOR_ENTRY_BEFORE, "a.before", RecordBeforeA);
    auto afterA = Binding(GAKU_ACTOR_ENTRY_AFTER, "a.after", RecordAfterA);
    auto beforeB = Binding(GAKU_ACTOR_ENTRY_BEFORE, "b.before", RecordBeforeB);
    assert(entryA.registerEntry(entryA.context, &beforeA) == GAKU_OK);
    assert(entryA.registerEntry(entryA.context, &afterA) == GAKU_OK);
    GakuActorEntryService entryB{};
    assert(plugins[1].host.queryService(plugins[1].host.hostContext, GAKU_SERVICE_ACTOR_ENTRY,
        GAKU_SERVICE_VERSION, sizeof(entryB), &entryB) == GAKU_OK);
    assert(entryB.registerEntry(entryB.context, &beforeB) == GAKU_OK);
    assert(GakuLoader::ActorEntry::Count() == 3);

    void* actor = reinterpret_cast<void*>(uintptr_t{9});
    g_actorEntryEvents.clear(); g_originalCalls = 0;
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.a", "before.b", "original", "after.a"}));
    assert(g_originalCalls == 1);

    // Same owner and phase replaces in place: no duplicate and no reordering.
    assert(entryA.registerEntry(entryA.context, &beforeA) == GAKU_OK);
    assert(GakuLoader::ActorEntry::Count() == 3);
    g_actorEntryEvents.clear(); g_originalCalls = 0;
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.a", "before.b", "original", "after.a"}));
    assert(g_originalCalls == 1);

    // A throwing participant is contained: the original and the other phase
    // still run. Nothing crosses the ABI.
    auto throwing = Binding(GAKU_ACTOR_ENTRY_AFTER, "a.throws", RecordAfterThrows);
    assert(entryA.registerEntry(entryA.context, &throwing) == GAKU_OK);
    g_actorEntryEvents.clear(); g_originalCalls = 0;
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.a", "before.b", "original", "before.throws"}));
    assert(g_originalCalls == 1);

    // Re-registration is a new immutable entry. The invocation that is already
    // running keeps the after callback it snapshotted, even though the before
    // participant replaced it mid-call; the next invocation sees the new one.
    auto afterOld = Binding(GAKU_ACTOR_ENTRY_AFTER, "a.after", RecordAfterOld);
    assert(entryA.registerEntry(entryA.context, &afterOld) == GAKU_OK);
    g_registeringEntryService = &entryA;
    auto replacingBefore = Binding(GAKU_ACTOR_ENTRY_BEFORE, "a.before", ReplacingBefore);
    assert(entryA.registerEntry(entryA.context, &replacingBefore) == GAKU_OK);
    g_actorEntryEvents.clear(); g_originalCalls = 0;
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.replacing", "before.b", "original", "after.old"}));
    g_actorEntryEvents.clear(); g_originalCalls = 0;
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.replacing", "before.b", "original", "after.new"}));
    g_registeringEntryService = nullptr;
    assert(entryA.registerEntry(entryA.context, &beforeA) == GAKU_OK); // restore the base sequence
    assert(entryA.registerEntry(entryA.context, &afterA) == GAKU_OK);

    // The loader's own per-actor dispatch still follows the shared phases.
    assert(entryA.unregisterEntry(entryA.context, GAKU_ACTOR_ENTRY_AFTER) == GAKU_OK);
    assert(entryA.unregisterEntry(entryA.context, GAKU_ACTOR_ENTRY_AFTER) == GAKU_E_UNAVAILABLE);
    const auto ticksBeforeSharedEntry = ReadFixture(moduleA).actorTickCount;
    g_actorEntryEvents.clear();
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    GakuLoader::TickActor(actor, 0.016f);
    assert(ReadFixture(moduleA).actorTickCount == ticksBeforeSharedEntry + 1);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.a", "before.b", "original"}));
    assert(entryB.unregisterEntry(entryB.context, GAKU_ACTOR_ENTRY_BEFORE) == GAKU_OK);
    assert(GakuLoader::ActorEntry::Count() == 1);

    void* reclaimTarget = reinterpret_cast<void*>(&ReclaimAfterRetireTarget);
    assert(otherHooks.acquire(otherHooks.context, reclaimTarget, reinterpret_cast<void*>(&ReclaimDetour1),
        reinterpret_cast<void**>(&reclaimOriginal)) == GAKU_OK);
    assert(ReclaimAfterRetireTarget(4) == 1021);
    void* retireFailTarget = reinterpret_cast<void*>(&RetireFailTarget);
    assert(otherHooks.acquire(otherHooks.context, retireFailTarget, reinterpret_cast<void*>(&RetireFailDetour1),
        reinterpret_cast<void**>(&retireFailOriginal)) == GAKU_OK);
    assert(RetireFailTarget(4) == 3023);

    // --- Registration vs owner retirement ----------------------------------
    // Retirement clears `accepting` and removes participants under the owner
    // lock. A registration that already passed the acceptance check must finish
    // before that removal, never after it; otherwise the retired owner keeps a
    // callback that still holds its now-invalid userData.
    g_registerPaused = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_registerResume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(g_registerPaused && g_registerResume);
    GakuLoader::SetActorEntryRegisterObserverForTest(PauseRegistration);
    std::atomic_int registrationStatus{999};
    std::thread lateRegistration([&] {
        auto late = Binding(GAKU_ACTOR_ENTRY_BEFORE, "b.before", RecordBeforeB);
        registrationStatus = entryB.registerEntry(entryB.context, &late);
    });
    assert(WaitForSingleObject(g_registerPaused, 5000) == WAIT_OBJECT_0);
    GakuLoader::FailHookDisableForTest(retireFailTarget);
    std::thread retireB([&] { GakuLoader::RetireOwnerForTest(plugins[1].host.hostContext); });
    Sleep(100); // a split check/insert lets the retire finish inside this pause
    SetEvent(g_registerResume);
    lateRegistration.join();
    retireB.join();
    GakuLoader::FailHookDisableForTest(nullptr);
    assert(lifecycleB.isStopping(lifecycleB.context) && !lifecycleA.isStopping(lifecycleA.context));
    GakuLoader::SetActorEntryRegisterObserverForTest(nullptr);
    CloseHandle(g_registerPaused);
    CloseHandle(g_registerResume);
    g_registerPaused = g_registerResume = nullptr;
    assert(registrationStatus == GAKU_OK); // the paused call finished before retirement
    assert(entryB.registerEntry(entryB.context, &beforeB) == GAKU_E_SHUTTING_DOWN);
    g_actorEntryEvents.clear(); g_originalCalls = 0;
    GakuLoader::ActorEntry::Invoke(actor, CountOriginal, nullptr);
    assert((g_actorEntryEvents == std::vector<std::string>{"before.a", "original"}));
    assert(GakuLoader::ActorEntry::Count() == 1); // no participant survived the retired owner
    assert(RetainedTargetA(4) == 315 && RetainedTargetB(4) == 416); // promoted hooks survive real owner retirement
    assert(UnpromotedTarget(4) == 17); // failed promotion was all-or-none
    assert(ReclaimAfterRetireTarget(4) == 21); // non-promoted hook disabled on retire
    assert(RetireFailTarget(4) == 23); // failed disable during retire quarantines slot with pass-through to original
    TestTargetFn reclaimedOrig2 = nullptr;
    assert(batchHooks.acquire(batchHooks.context, reclaimTarget, reinterpret_cast<void*>(&ReclaimDetour2),
        reinterpret_cast<void**>(&reclaimedOrig2)) == GAKU_OK);
    assert(reclaimedOrig2 == reclaimOriginal);
    reclaimOriginal = reclaimedOrig2;
    assert(ReclaimAfterRetireTarget(4) == 2021); // reclaimed by another owner with a different detour
    TestTargetFn retireFailOrig2 = nullptr;
    assert(batchHooks.acquire(batchHooks.context, retireFailTarget, reinterpret_cast<void*>(&RetireFailDetour2),
        reinterpret_cast<void**>(&retireFailOrig2)) == GAKU_E_CONFLICT); // quarantined hook rejects re-acquire
    assert(batchHooks.acquire(batchHooks.context, retainedTargets[0], reinterpret_cast<void*>(&ReclaimDetour2),
        reinterpret_cast<void**>(&reclaimedOrig2)) == GAKU_E_CONFLICT); // processLifetime remains protected
    assert(retainB.retainOwnedHooks(retainB.context, 2, retainedTargets) == GAKU_E_SHUTTING_DOWN);
    assert(otherHooks.release(otherHooks.context, retainedTargets[0]) == GAKU_E_CONFLICT);

    // --- Participants vs the desktop callback gate -------------------------
    // A desktop frame holds the callback gate on another thread. The actor
    // thread's participant must stay out until that frame completes, the game
    // original must still run exactly once, and every actor must reach the
    // participant afterwards.
    g_desktopGateHeld = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_desktopGateRelease = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    assert(g_desktopGateHeld && g_desktopGateRelease);
    auto gateParticipant = Binding(GAKU_ACTOR_ENTRY_BEFORE, "gate.before", GateParticipant);
    assert(entryA.registerEntry(entryA.context, &gateParticipant) == GAKU_OK);
    std::atomic_bool frameAdmitted{false};
    std::thread desktop([&] {
        frameAdmitted.store(GakuLoader::TryDispatchDesktopFrame(HoldDesktopGate, nullptr));
    });
    assert(WaitForSingleObject(g_desktopGateHeld, 5000) == WAIT_OBJECT_0);
    std::atomic_bool actorInvokeStarted{false};
    std::thread actorInvoke([&] {
        actorInvokeStarted.store(true, std::memory_order_release);
        GakuLoader::ActorEntry::Invoke(reinterpret_cast<void*>(uintptr_t{21}), GateOriginal, nullptr);
    });
    while (!actorInvokeStarted.load(std::memory_order_acquire)) std::this_thread::yield();
    Sleep(150); // the participant is parked on the gate, not merely slow
    assert(g_gateParticipantCalls.load() == 0);
    assert(g_gateOriginalCalls == 0);
    SetEvent(g_desktopGateRelease);
    desktop.join();
    actorInvoke.join();
    assert(frameAdmitted.load());
    assert(!g_participantSawDesktopFrame.load()); // never overlapped the frame build
    assert(g_gateParticipantCalls.load() == 1);
    assert(g_gateOriginalCalls == 1);
    assert(g_gateLastActor == reinterpret_cast<void*>(uintptr_t{21}));
    // Gate free again: two distinct actors both arrive, each with one original.
    g_gateParticipantCalls.store(0);
    g_gateOriginalCalls = 0;
    auto* firstActor = reinterpret_cast<void*>(uintptr_t{31});
    auto* secondActor = reinterpret_cast<void*>(uintptr_t{32});
    GakuLoader::ActorEntry::Invoke(firstActor, GateOriginal, nullptr);
    GakuLoader::ActorEntry::Invoke(secondActor, GateOriginal, nullptr);
    assert(g_gateParticipantCalls.load() == 2 && g_gateOriginalCalls == 2);
    assert(g_gateLastActor == secondActor);
    CloseHandle(g_desktopGateHeld);
    CloseHandle(g_desktopGateRelease);
    g_desktopGateHeld = g_desktopGateRelease = nullptr;

    // --- Shared render-frame observer contract -------------------------------
    GakuRenderFrameService rfA{};
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_RENDER_FRAME,
        GAKU_SERVICE_VERSION, sizeof(rfA), &rfA) == GAKU_OK);
    assert(rfA.context == plugins[0].host.hostContext && rfA.registerObserver && rfA.unregisterObserver);
    GakuRenderFrameBinding badRf{GAKU_SERVICE_VERSION, sizeof(GakuRenderFrameBinding) - 1, "bad", RecordBeforeA ? nullptr : nullptr, nullptr, nullptr};
    assert(rfA.registerObserver(rfA.context, &badRf) == GAKU_E_INVALID_ARGUMENT);
    static int rfBeforeCount = 0, rfAfterCount = 0, rfNormalFlag = 0;
    rfBeforeCount = rfAfterCount = rfNormalFlag = 0;
    GakuRenderFrameBinding validRf{
        GAKU_SERVICE_VERSION, sizeof(GakuRenderFrameBinding), "test.rf",
        [](void*, int normal) { ++rfBeforeCount; rfNormalFlag = normal; },
        [](void*, int normal) { ++rfAfterCount; rfNormalFlag = normal; },
        nullptr
    };
    badRf = validRf;
    badRf.structSize -= 1;
    assert(rfA.registerObserver(rfA.context, &badRf) == GAKU_E_SIZE);
    badRf = validRf;
    badRf.abiVersion += 1;
    assert(rfA.registerObserver(rfA.context, &badRf) == GAKU_E_VERSION);
    assert(rfA.registerObserver(rfA.context, &validRf) == GAKU_OK);
    assert(GakuLoader::RenderFrame::Count() == 1);
    GakuRenderFrameStatusService rfStatus{};
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_RENDER_FRAME_STATUS,
        GAKU_SERVICE_VERSION, sizeof(rfStatus), &rfStatus) == GAKU_OK);
    assert(rfStatus.getStatus && rfStatus.getStatus() == GAKU_RENDER_FRAME_HOOK_PENDING);
    GakuLoader::RenderFrame::SetHookState(GakuLoader::RenderFrame::HookState::Active);
    assert(rfStatus.getStatus() == GAKU_RENDER_FRAME_HOOK_ACTIVE);
    GakuLoader::RenderFrame::SetHookState(GakuLoader::RenderFrame::HookState::Unavailable);
    assert(rfStatus.getStatus() == GAKU_RENDER_FRAME_HOOK_UNAVAILABLE);
    GakuLoader::RenderFrame::SetHookState(GakuLoader::RenderFrame::HookState::Pending);
    GakuLoader::RenderFrame::InvokePhase(false, 1);
    GakuLoader::RenderFrame::InvokePhase(true, 1);
    assert(rfBeforeCount == 1 && rfAfterCount == 1 && rfNormalFlag == 1);
    assert(rfA.unregisterObserver(rfA.context) == GAKU_OK);
    assert(rfA.unregisterObserver(rfA.context) == GAKU_E_UNAVAILABLE);
    assert(GakuLoader::RenderFrame::Count() == 0);
    // Keep one registered across Shutdown() to verify automatic owner retirement.
    assert(rfA.registerObserver(rfA.context, &validRf) == GAKU_OK);
    assert(GakuLoader::RenderFrame::Count() == 1);

    // --- Camera & Camera Authority Coordinator -----------------------------
    {
        static void* mockCam = reinterpret_cast<void*>(0xC001);
        static void* mockTr = reinterpret_cast<void*>(0xC002);
        static void* mockCamSelf = reinterpret_cast<void*>(0xC003);
        static void* mockTrSelf = reinterpret_cast<void*>(0xC004);
        static GakuCameraStateV1 mockHwState{
            GAKU_CAMERA_VERSION, sizeof(GakuCameraStateV1),
            {1.0f, 2.0f, 3.0f}, {0.f, 0.f, 0.f, 1.f}, 45.0f, 5.0f, 0.1f, 1000.0f, GAKU_CAMERA_STATE_HAS_CLIP, 0
        };
        mockHwState.position[0] = 1.0f;
        mockHwState.position[1] = 2.0f;
        mockHwState.position[2] = 3.0f;
        mockHwState.fov = 45.0f;

        GakuLoader::CameraCoord::RuntimeOps ops{};
        ops.isReady = []() -> bool { return true; };
        ops.onMainThread = []() -> bool { return true; };
        ops.getMainCamera = []() -> void* { return mockCam; };
        ops.isAlive = [](void* p) -> bool { return p == mockCam || p == mockTr; };
        ops.getTransform = [](void* c) -> void* { return c == mockCam ? mockTr : nullptr; };
        ops.selfPtr = [](void* m) -> void* { return m == mockCam ? mockCamSelf : (m == mockTr ? mockTrSelf : nullptr); };
        ops.readState = [](void* c, GakuCameraStateV1& out) -> bool {
            if (c != mockCam) return false;
            out = mockHwState;
            return true;
        };
        ops.writeState = [](void* c, const GakuCameraStateV1& st, uint32_t mask) -> bool {
            if (c != mockCam) return false;
            if (mask & GAKU_CAMERA_RES_POSE) {
                std::memcpy(mockHwState.position, st.position, sizeof(st.position));
                std::memcpy(mockHwState.rotation, st.rotation, sizeof(st.rotation));
            }
            if (mask & GAKU_CAMERA_RES_LENS) {
                mockHwState.fov = st.fov;
                mockHwState.orthographicSize = st.orthographicSize;
                if (st.stateFlags & GAKU_CAMERA_STATE_HAS_CLIP) {
                    mockHwState.nearClipPlane = st.nearClipPlane;
                    mockHwState.farClipPlane = st.farClipPlane;
                }
                mockHwState.stateFlags = st.stateFlags;
            }
            return true;
        };
        GakuLoader::CameraCoord::BindRuntimeOps(ops);

        static int syntheticOwnerB = 0;
        void* const ownerB = &syntheticOwnerB;
        GakuCameraServiceV1 camA{}, camB{};
        GakuCameraAuthorityServiceV1 authA{}, authB{};
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_CAMERA,
            GAKU_CAMERA_VERSION, sizeof(camA), &camA) == GAKU_OK);
        assert(plugins[0].host.queryService(ownerB, GAKU_SERVICE_CAMERA,
            GAKU_CAMERA_VERSION, sizeof(camB), &camB) == GAKU_OK);
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_CAMERA_AUTHORITY,
            GAKU_CAMERA_AUTHORITY_VERSION, sizeof(authA), &authA) == GAKU_OK);
        assert(plugins[0].host.queryService(ownerB, GAKU_SERVICE_CAMERA_AUTHORITY,
            GAKU_CAMERA_AUTHORITY_VERSION, sizeof(authB), &authB) == GAKU_OK);

        // Low-level unleased write works when no Authority Lease is active.
        GakuCameraStateV1 lowWrite = mockHwState;
        lowWrite.position[0] = 9.0f;
        assert(camB.writeState(camB.context, mockCam, &lowWrite, GAKU_CAMERA_RES_POSE, 0) == GAKU_OK);
        assert(mockHwState.position[0] == 9.0f);
        lowWrite.position[0] = 1.0f;
        assert(camB.writeState(camB.context, mockCam, &lowWrite, GAKU_CAMERA_RES_POSE, 0) == GAKU_OK);

        static GakuCameraAuthorityServiceV1* s_authA = &authA;
        static int s_releaseReqCount = 0;
        static int s_availCount = 0;
        static bool s_autoConfirm = false;
        static uint64_t s_lastReleaseLease = 0;
        s_releaseReqCount = s_availCount = 0;
        s_autoConfirm = false;
        s_lastReleaseLease = 0;

        GakuCameraProviderCallbacksV1 provA{
            GAKU_CAMERA_AUTHORITY_VERSION, sizeof(GakuCameraProviderCallbacksV1), "gakumotion", nullptr,
            [](void*, uint64_t leaseId, uint32_t mode) {
                ++s_releaseReqCount;
                s_lastReleaseLease = leaseId;
                assert(mode == GAKU_CAMERA_RELEASE_HANDOFF);
                if (s_autoConfirm) assert(s_authA->confirmRelease(s_authA->context, leaseId, GAKU_OK) == GAKU_OK);
            },
            [](void*, uint64_t) { ++s_availCount; },
            nullptr
        };
        assert(authA.registerProvider(authA.context, &provA) == GAKU_OK);

        uint64_t leaseA = 0, epoch = 0;
        uint32_t lstate = 0;
        assert(authA.acquireLease(authA.context, mockCam, GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseA, &lstate, &epoch) == GAKU_OK);
        assert(leaseA != 0 && lstate == GAKU_CAMERA_LEASE_ACTIVE);

        // Submit desired state from A; low-level unleased write from B must be rejected!
        GakuCameraDesiredStateV1 desiredA{
            GAKU_CAMERA_AUTHORITY_VERSION, sizeof(GakuCameraDesiredStateV1),
            GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS, 0,
            {10.f, 20.f, 30.f}, {0.f, 0.f, 0.f, 1.f}, 60.f, 5.f, 0.f, 0.f, 0u, 0u, 0u
        };
        assert(authA.submitState(authA.context, leaseA, &desiredA) == GAKU_OK);
        assert(mockHwState.position[0] == 10.f && mockHwState.fov == 60.f);
        assert(camB.writeState(camB.context, mockCam, &lowWrite, GAKU_CAMERA_RES_POSE, 0) == GAKU_E_CONFLICT);
        assert(camB.writeState(camB.context, mockCam, &lowWrite, GAKU_CAMERA_RES_POSE, leaseA) == GAKU_E_CAMERA_STALE_LEASE);

        // Async handoff B <- A: B gets PENDING until A confirms release.
        uint64_t leaseB = 0, epochB = 0;
        uint32_t stateB = 0;
        assert(authB.acquireLease(authB.context, mockCam, GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseB, &stateB, &epochB) == GAKU_E_CONFLICT);
        assert(authB.acquireLease(authB.context, mockCam,
            GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS | GAKU_CAMERA_RES_FOCUS | GAKU_CAMERA_RES_CINEMACHINE,
            GAKU_CAMERA_ACQUIRE_REQUEST_HANDOFF, &leaseB, &stateB, &epochB) == GAKU_OK);
        assert(s_releaseReqCount == 1 && s_lastReleaseLease == leaseA && stateB == GAKU_CAMERA_LEASE_PENDING);
        assert(authA.confirmRelease(authA.context, leaseA, GAKU_OK) == GAKU_OK);
        assert(authB.getLeaseState(authB.context, leaseB, &stateB, &epochB) == GAKU_OK);
        assert(stateB == GAKU_CAMERA_LEASE_ACTIVE && epochB > epoch);

        // A's stale lease cannot submit or re-acquire without handoff!
        assert(authA.submitState(authA.context, leaseA, &desiredA) == GAKU_E_CAMERA_STALE_LEASE);
        uint64_t staleTry = 0; uint32_t staleState = 0;
        assert(authA.acquireLease(authA.context, mockCam, GAKU_CAMERA_RES_POSE,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &staleTry, &staleState, nullptr) == GAKU_E_CONFLICT);

        // B writes its pose/FOV/nearClip, then releases with RESTORE_NATIVE -> restores baseline (1,2,3, fov=45) and notifies A!
        GakuCameraDesiredStateV1 desiredB{
            GAKU_CAMERA_AUTHORITY_VERSION, sizeof(GakuCameraDesiredStateV1),
            GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS,
            GAKU_CAMERA_RES_FOCUS | GAKU_CAMERA_RES_CINEMACHINE,
            {50.f, 60.f, 70.f}, {0.f, 0.f, 0.f, 1.f}, 75.f, 5.f, 0.001f, 1000.f, GAKU_CAMERA_STATE_HAS_CLIP, 0u, 0u
        };
        assert(authB.submitState(authB.context, leaseB, &desiredB) == GAKU_OK);
        assert(mockHwState.position[0] == 50.f && mockHwState.fov == 75.f && mockHwState.nearClipPlane == 0.001f);
        assert(GakuLoader::CameraCoord::ShouldSuppressVldof());
        assert(authB.releaseLease(authB.context, leaseB, GAKU_CAMERA_RELEASE_RESTORE_NATIVE) == GAKU_OK);
        assert(mockHwState.position[0] == 1.0f && mockHwState.fov == 45.0f && mockHwState.nearClipPlane == 0.1f);
        assert(s_availCount == 1);

        // Synchronous handoff test: A re-acquires with autoConfirm=true, B immediately receives ACTIVE.
        s_autoConfirm = true;
        assert(authA.acquireLease(authA.context, mockCam, GAKU_CAMERA_RES_POSE,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseA, &lstate, &epoch) == GAKU_OK);
        assert(authB.acquireLease(authB.context, mockCam, GAKU_CAMERA_RES_POSE,
            GAKU_CAMERA_ACQUIRE_REQUEST_HANDOFF, &leaseB, &stateB, &epochB) == GAKU_OK);
        assert(stateB == GAKU_CAMERA_LEASE_ACTIVE);
        assert(authB.releaseLease(authB.context, leaseB, GAKU_CAMERA_RELEASE_RESTORE_NATIVE) == GAKU_OK);

        // Batch A: resourceMask permission enforcement (POSE-only lease cannot suppress VLDOF or hijack LENS/CINEMACHINE).
        assert(authA.acquireLease(authA.context, mockCam, GAKU_CAMERA_RES_POSE,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseA, &lstate, &epoch) == GAKU_OK);
        GakuCameraDesiredStateV1 overreach = desiredB;
        overreach.resourceMask = GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS | GAKU_CAMERA_RES_FOCUS | GAKU_CAMERA_RES_CINEMACHINE;
        overreach.suppressMask = GAKU_CAMERA_RES_FOCUS | GAKU_CAMERA_RES_CINEMACHINE;
        overreach.fov = 99.f;
        assert(authA.submitState(authA.context, leaseA, &overreach) == GAKU_OK);
        assert(!GakuLoader::CameraCoord::ShouldSuppressVldof());
        const auto enforced = GakuLoader::CameraCoord::SnapshotEnforcement();
        assert(enforced.desired.resourceMask == GAKU_CAMERA_RES_POSE && enforced.desired.suppressMask == 0u);
        assert(mockHwState.fov == 45.f);
        assert(authA.releaseLease(authA.context, leaseA, GAKU_CAMERA_RELEASE_RESTORE_NATIVE) == GAKU_OK);

        // Batch A: revoked non-zero leaseId must fail writeState even when camera is Native.
        assert(camA.writeState(camA.context, mockCam, &lowWrite, GAKU_CAMERA_RES_POSE, leaseA) == GAKU_E_CAMERA_STALE_LEASE);

        // RenderCoordination: camera roles, Effective Base View, and observer multicast
        GakuRenderCoordinationServiceV1 rcA{}, rcB{};
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_RENDER_COORDINATION,
            GAKU_RENDER_COORDINATION_VERSION, sizeof(rcA), &rcA) == GAKU_OK);
        assert(plugins[0].host.queryService(ownerB, GAKU_SERVICE_RENDER_COORDINATION,
            GAKU_RENDER_COORDINATION_VERSION, sizeof(rcB), &rcB) == GAKU_OK);
        assert((rcA.getCapabilities(rcA.context) & GAKU_RENDER_COORD_CAP_CAMERA_ROLES) != 0);
        void* const mockLeftEye = reinterpret_cast<void*>(0xC003);
        void* const mockRightEye = reinterpret_cast<void*>(0xC004);
        assert(rcA.registerCameraRole(rcA.context, mockLeftEye, GAKU_CAMERA_ROLE_XR_EYE_LEFT) == GAKU_OK);
        assert(rcA.registerCameraRole(rcA.context, mockRightEye, GAKU_CAMERA_ROLE_XR_EYE_RIGHT) == GAKU_OK);
        assert(rcB.registerCameraRole(rcB.context, mockLeftEye, GAKU_CAMERA_ROLE_OFFSCREEN_CAPTURE) == GAKU_E_CONFLICT);
        assert(rcB.getCameraRole(rcB.context, mockCam) == GAKU_CAMERA_ROLE_NORMAL_MAIN);
        assert(rcB.getCameraRole(rcB.context, mockLeftEye) == GAKU_CAMERA_ROLE_XR_EYE_LEFT);
        assert(rcB.getCameraRole(rcB.context, mockRightEye) == GAKU_CAMERA_ROLE_XR_EYE_RIGHT);

        static std::vector<std::string> s_rcEvents;
        s_rcEvents.clear();
        GakuRenderCoordinationCallbacksV1 rcCbA{
            GAKU_RENDER_COORDINATION_VERSION, sizeof(GakuRenderCoordinationCallbacksV1), "vrify.obs", nullptr,
            [](void*, void*, uint32_t role) { s_rcEvents.push_back("pre:" + std::to_string(role)); },
            [](void*, void*, uint32_t role) { s_rcEvents.push_back("post:" + std::to_string(role)); },
            [](void*, void*, uint32_t role) { s_rcEvents.push_back("end:" + std::to_string(role)); },
            [](void*, void*, void*, const GakuCameraStateV1* base) {
                s_rcEvents.push_back(std::string("push_pre:") + (base ? std::to_string(static_cast<int>(base->position[0])) : "null"));
            },
            [](void*, void*, void* outCam) {
                s_rcEvents.push_back(outCam == mockCam ? "push_post:main" : "push_post:other");
            }
        };
        assert(rcA.registerObserver(rcA.context, &rcCbA) == GAKU_OK);

        // EffectiveBaseView reflects active CameraAuthority desired pose before readState fallback
        assert(authA.acquireLease(authA.context, mockCam, GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseA, &lstate, &epoch) == GAKU_OK);
        GakuCameraDesiredStateV1 baseReq{
            GAKU_CAMERA_AUTHORITY_VERSION, sizeof(GakuCameraDesiredStateV1),
            GAKU_CAMERA_RES_POSE | GAKU_CAMERA_RES_LENS, 0,
            {42.f, 2.f, 3.f}, {0.f, 0.f, 0.f, 1.f}, 55.f, 5.f, 0.f, 0.f, 0u, 0u, 0u
        };
        assert(authA.submitState(authA.context, leaseA, &baseReq) == GAKU_OK);
        GakuCameraStateV1 eff{};
        eff.abiVersion = GAKU_CAMERA_VERSION;
        eff.structSize = sizeof(eff);
        assert(rcB.getEffectiveBaseView(rcB.context, nullptr, sizeof(eff), &eff) == GAKU_OK);
        assert(eff.position[0] == 42.f && eff.fov == 55.f);

        GakuLoader::RenderCoord::InvokeBeginCameraPre(mockLeftEye);
        GakuLoader::RenderCoord::InvokeBeginCameraPost(mockLeftEye);
        GakuLoader::RenderCoord::InvokeEndCameraPost(mockLeftEye);
        GakuLoader::RenderCoord::InvokeBeforePushCameraState(reinterpret_cast<void*>(0xB001), nullptr, &eff);
        GakuLoader::RenderCoord::InvokeAfterPushCameraState(reinterpret_cast<void*>(0xB001), mockCam);
        assert(s_rcEvents.size() == 5);
        assert(s_rcEvents[0] == "pre:2" && s_rcEvents[1] == "post:2" && s_rcEvents[2] == "end:2");
        assert(s_rcEvents[3] == "push_pre:42" && s_rcEvents[4] == "push_post:main");
        assert(authA.releaseLease(authA.context, leaseA, GAKU_CAMERA_RELEASE_RESTORE_NATIVE) == GAKU_OK);
        assert(rcA.unregisterCameraRole(rcA.context, mockLeftEye) == GAKU_OK);
        assert(rcA.getCameraRole(rcA.context, mockLeftEye) == GAKU_CAMERA_ROLE_UNKNOWN);
        assert(rcA.unregisterObserver(rcA.context) == GAKU_OK);

        // ShadowPass: lazy hook install, registration-order before with per-observer bypass,
        // LIFO after when not bypassed, exception containment, unregister & RetireOwner cleanup.
        {
            GakuLoader::ShadowPass::ResetForTest();
            static int s_spInstallCalls = 0;
            static std::vector<std::string> s_spEvents;
            static int s_spOrigCalls = 0;
            static bool s_bypassA = false;
            static bool s_bypassB = false;
            static bool s_throwA = false;
            static uint8_t s_seenBeforeBypassB = 0;
            static uint8_t s_seenAfterBypassA = 0;
            static uint8_t s_seenAfterBypassB = 0;
            s_spInstallCalls = 0;
            s_spOrigCalls = 0;
            s_bypassA = s_bypassB = s_throwA = false;
            s_seenBeforeBypassB = s_seenAfterBypassA = s_seenAfterBypassB = 0;
            s_spEvents.clear();

            GakuLoader::ShadowPass::BindHookInstaller([]() -> GakuStatus {
                ++s_spInstallCalls;
                return GAKU_OK;
            });

            GakuShadowPassServiceV2 spA{}, spB{};
            assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SHADOW_PASS,
                1u, sizeof(spA), &spA) == GAKU_E_VERSION);
            assert(spA.abiVersion == 0 && spA.registerObserver == nullptr);
            assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SHADOW_PASS,
                GAKU_SHADOW_PASS_VERSION, sizeof(spA) - 1, &spA) == GAKU_E_SIZE);
            assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SHADOW_PASS,
                GAKU_SHADOW_PASS_VERSION, sizeof(spA), &spA) == GAKU_OK);
            assert(spA.abiVersion == GAKU_SHADOW_PASS_VERSION && spA.structSize == sizeof(GakuShadowPassServiceV2));
            assert(plugins[0].host.queryService(ownerB, GAKU_SERVICE_SHADOW_PASS,
                GAKU_SHADOW_PASS_VERSION, sizeof(spB), &spB) == GAKU_OK);
            assert(s_spInstallCalls == 0); // querying the service does not hook eagerly

            GakuShadowPassCallbacksV2 badSp{GAKU_SHADOW_PASS_VERSION, sizeof(GakuShadowPassCallbacksV2), nullptr, nullptr, nullptr};
            assert(spA.registerObserver(spA.context, &badSp) == GAKU_E_INVALID_ARGUMENT);
            assert(s_spInstallCalls == 0);

            GakuShadowPassCallbacksV2 cbA{
                GAKU_SHADOW_PASS_VERSION, sizeof(GakuShadowPassCallbacksV2), reinterpret_cast<void*>(0x11),
                [](void* ud, void*, void*, void*, uint8_t* outBypass) {
                    assert(ud == reinterpret_cast<void*>(0x11));
                    assert(outBypass && *outBypass == 0);
                    s_spEvents.push_back("before.A");
                    if (s_throwA) throw 42;
                    if (s_bypassA) *outBypass = 1;
                },
                [](void* ud, void*, void*, void*, uint8_t bypassed) {
                    assert(ud == reinterpret_cast<void*>(0x11));
                    s_seenAfterBypassA = bypassed;
                    s_spEvents.push_back("after.A");
                }
            };
            GakuShadowPassCallbacksV2 cbB{
                GAKU_SHADOW_PASS_VERSION, sizeof(GakuShadowPassCallbacksV2), reinterpret_cast<void*>(0x22),
                [](void* ud, void*, void*, void*, uint8_t* outBypass) {
                    assert(ud == reinterpret_cast<void*>(0x22));
                    assert(outBypass);
                    s_seenBeforeBypassB = *outBypass;
                    s_spEvents.push_back("before.B");
                    if (s_bypassB) *outBypass = 1;
                },
                [](void* ud, void*, void*, void*, uint8_t bypassed) {
                    assert(ud == reinterpret_cast<void*>(0x22));
                    s_seenAfterBypassB = bypassed;
                    s_spEvents.push_back("after.B");
                }
            };
            badSp = cbA;
            badSp.abiVersion = GAKU_SHADOW_PASS_VERSION + 1;
            assert(spA.registerObserver(spA.context, &badSp) == GAKU_E_VERSION);
            badSp = cbA;
            badSp.abiVersion = 1u;
            assert(spA.registerObserver(spA.context, &badSp) == GAKU_E_VERSION);
            badSp = cbA;
            badSp.structSize -= 1;
            assert(spA.registerObserver(spA.context, &badSp) == GAKU_E_SIZE);

            assert(spA.registerObserver(spA.context, &cbA) == GAKU_OK);
            assert(s_spInstallCalls == 1); // lazy-installed on first observer
            assert(spB.registerObserver(spB.context, &cbB) == GAKU_OK);
            assert(s_spInstallCalls == 1); // installed once

            auto mockOrig = [](void*, void*, void*, void*) {
                ++s_spOrigCalls;
                s_spEvents.push_back("orig");
            };

            // Normal pass: before in registration order, orig, after in LIFO order with bypassed=0
            s_spEvents.clear(); s_spOrigCalls = 0;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, nullptr, mockOrig, nullptr);
            assert(s_spOrigCalls == 1);
            assert(s_seenBeforeBypassB == 0 && s_seenAfterBypassA == 0 && s_seenAfterBypassB == 0);
            assert((s_spEvents == std::vector<std::string>{"before.A", "before.B", "orig", "after.B", "after.A"}));

            // Bypass by A: B sees *outBypass==1; orig skipped; after runs unconditionally in LIFO order with bypassed=1
            s_bypassA = true; s_spEvents.clear(); s_spOrigCalls = 0;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, nullptr, mockOrig, nullptr);
            assert(s_spOrigCalls == 0);
            assert(s_seenBeforeBypassB == 1 && s_seenAfterBypassA == 1 && s_seenAfterBypassB == 1);
            assert((s_spEvents == std::vector<std::string>{"before.A", "before.B", "after.B", "after.A"}));
            s_bypassA = false;

            // Bypass by B: A and B run before; orig skipped; after runs unconditionally in LIFO order with bypassed=1
            s_bypassB = true; s_spEvents.clear(); s_spOrigCalls = 0;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, nullptr, mockOrig, nullptr);
            assert(s_spOrigCalls == 0);
            assert(s_seenBeforeBypassB == 0 && s_seenAfterBypassA == 1 && s_seenAfterBypassB == 1);
            assert((s_spEvents == std::vector<std::string>{"before.A", "before.B", "after.B", "after.A"}));
            s_bypassB = false;

            // Exception containment in A before
            s_throwA = true; s_spEvents.clear(); s_spOrigCalls = 0;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, nullptr, mockOrig, nullptr);
            assert(s_spOrigCalls == 1);
            assert((s_spEvents == std::vector<std::string>{"before.A", "before.B", "orig", "after.B", "after.A"}));
            s_throwA = false;

            // Mutator + Bypasser state restoration in BOTH registration orders
            struct MockShadowRenderData { int anchor{10}; int savedAnchor{0}; bool mutated{false}; };
            static int s_mutatorBeforeSawBypass = -1;
            static int s_mutatorAfterSawBypass = -1;
            GakuShadowPassCallbacksV2 mutatorCb{
                GAKU_SHADOW_PASS_VERSION, sizeof(GakuShadowPassCallbacksV2), nullptr,
                [](void*, void*, void*, void* rdata, uint8_t* outBypass) {
                    auto* d = static_cast<MockShadowRenderData*>(rdata);
                    s_mutatorBeforeSawBypass = *outBypass;
                    if (*outBypass == 0) {
                        d->savedAnchor = d->anchor;
                        d->anchor = 999;
                        d->mutated = true;
                    }
                    s_spEvents.push_back("mutator.before");
                },
                [](void*, void*, void*, void* rdata, uint8_t bypassed) {
                    auto* d = static_cast<MockShadowRenderData*>(rdata);
                    s_mutatorAfterSawBypass = bypassed;
                    if (d->mutated) {
                        d->anchor = d->savedAnchor;
                        d->mutated = false;
                    }
                    s_spEvents.push_back("mutator.after");
                }
            };
            GakuShadowPassCallbacksV2 bypasserCb{
                GAKU_SHADOW_PASS_VERSION, sizeof(GakuShadowPassCallbacksV2), nullptr,
                [](void*, void*, void*, void*, uint8_t* outBypass) {
                    *outBypass = 1;
                    s_spEvents.push_back("bypasser.before");
                },
                [](void*, void*, void*, void*, uint8_t bypassed) {
                    assert(bypassed == 1);
                    s_spEvents.push_back("bypasser.after");
                }
            };

            // Order 1: Mutator -> Bypasser (Mutator mutates, Bypasser bypasses, Mutator.after MUST restore!)
            assert(spA.unregisterObserver(spA.context) == GAKU_OK);
            assert(spB.unregisterObserver(spB.context) == GAKU_OK);
            assert(spA.registerObserver(spA.context, &mutatorCb) == GAKU_OK);
            assert(spB.registerObserver(spB.context, &bypasserCb) == GAKU_OK);
            MockShadowRenderData rdata1{};
            s_spEvents.clear(); s_spOrigCalls = 0;
            s_mutatorBeforeSawBypass = s_mutatorAfterSawBypass = -1;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, &rdata1, mockOrig, nullptr);
            assert(s_spOrigCalls == 0);
            assert(s_mutatorBeforeSawBypass == 0 && s_mutatorAfterSawBypass == 1);
            assert(rdata1.anchor == 10 && !rdata1.mutated);
            assert((s_spEvents == std::vector<std::string>{"mutator.before", "bypasser.before", "bypasser.after", "mutator.after"}));

            // Order 2: Bypasser -> Mutator (Mutator sees *outBypass==1 and skips mutation; after still runs with bypassed=1)
            assert(spA.unregisterObserver(spA.context) == GAKU_OK);
            assert(spB.unregisterObserver(spB.context) == GAKU_OK);
            assert(spB.registerObserver(spB.context, &bypasserCb) == GAKU_OK);
            assert(spA.registerObserver(spA.context, &mutatorCb) == GAKU_OK);
            MockShadowRenderData rdata2{};
            s_spEvents.clear(); s_spOrigCalls = 0;
            s_mutatorBeforeSawBypass = s_mutatorAfterSawBypass = -1;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, &rdata2, mockOrig, nullptr);
            assert(s_spOrigCalls == 0);
            assert(s_mutatorBeforeSawBypass == 1 && s_mutatorAfterSawBypass == 1);
            assert(rdata2.anchor == 10 && !rdata2.mutated);
            assert((s_spEvents == std::vector<std::string>{"bypasser.before", "mutator.before", "mutator.after", "bypasser.after"}));

            // Re-register cbA / cbB for unregister & RetireOwner cleanup test
            assert(spA.registerObserver(spA.context, &cbA) == GAKU_OK);
            assert(spB.registerObserver(spB.context, &cbB) == GAKU_OK);

            // Unregister & RetireOwner cleanup
            assert(spB.unregisterObserver(spB.context) == GAKU_OK);
            assert(spB.unregisterObserver(spB.context) == GAKU_E_UNAVAILABLE);
            assert(spB.registerObserver(spB.context, &cbB) == GAKU_OK);
            GakuLoader::ShadowPass::RetireOwner(ownerB, "synthetic.b");
            s_spEvents.clear(); s_spOrigCalls = 0;
            GakuLoader::ShadowPass::InvokeAddRenderPasses(nullptr, nullptr, nullptr, mockOrig, nullptr);
            assert(s_spOrigCalls == 1);
            assert((s_spEvents == std::vector<std::string>{"before.A", "orig", "after.A"}));
            GakuLoader::ShadowPass::ResetForTest();
            // Keep one shadow-pass observer registered across Shutdown() to verify cleanup.
            assert(spA.registerObserver(spA.context, &cbA) == GAKU_OK);
            assert(GakuLoader::ShadowPass::HasObservers());
        }

        // Batch A: retired owner cannot call cached camera or authority service tables.
        GakuLoader::RenderCoord::RetireOwner(ownerB, "synthetic.b");
        GakuLoader::CameraCoord::RetireOwner(ownerB, "synthetic.b");
        assert(camB.isReady(camB.context) == 0u);
        GakuCameraStateV1 st{};
        st.abiVersion = GAKU_CAMERA_VERSION;
        st.structSize = sizeof(st);
        assert(camB.readState(camB.context, mockCam, sizeof(st), &st) == GAKU_E_SHUTTING_DOWN);
        assert(camB.writeState(camB.context, mockCam, &lowWrite, GAKU_CAMERA_RES_POSE, 0) == GAKU_E_SHUTTING_DOWN);
        assert(authB.acquireLease(authB.context, mockCam, GAKU_CAMERA_RES_POSE,
            GAKU_CAMERA_ACQUIRE_DEFAULT, &leaseB, &stateB, &epochB) == GAKU_E_SHUTTING_DOWN);
        GakuCameraAuthoritySnapshotV1 snap{};
        snap.abiVersion = GAKU_CAMERA_AUTHORITY_VERSION;
        snap.structSize = sizeof(snap);
        assert(authB.getSnapshot(authB.context, sizeof(snap), &snap) == GAKU_E_SHUTTING_DOWN);

        GakuLoader::CameraCoord::ClearRuntimeOps();
    }

    // --- SwingPhysics & SwingPolicy contract tests -----------------------
    {
        GakuLoader::SwingPhysics::ResetForTest();
        GakuLoader::SwingPolicy::ResetForTest();

        static int swingSyntheticOwnerB = 0;
        void* const ownerB = &swingSyntheticOwnerB;

        static bool s_swingOnMain = true;
        GakuLoader::SwingPolicy::BindMainThreadCheckForTest([]() -> bool { return s_swingOnMain; });

        static int s_swingInstallCalls = 0;
        GakuLoader::SwingPhysics::BindHookInstallerForTest([](void*, void*, void** orig) -> GakuStatus {
            ++s_swingInstallCalls;
            *orig = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1000 + s_swingInstallCalls));
            return GAKU_OK;
        });

        GakuSwingPhysicsServiceV1 swA{}, swB{};
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            2u, sizeof(swA), &swA) == GAKU_E_VERSION);
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            GAKU_SWING_PHYSICS_VERSION, sizeof(swA) - 1, &swA) == GAKU_E_SIZE);
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SWING_PHYSICS,
            GAKU_SWING_PHYSICS_VERSION, sizeof(swA), &swA) == GAKU_OK);
        assert(plugins[0].host.queryService(ownerB, GAKU_SERVICE_SWING_PHYSICS,
            GAKU_SWING_PHYSICS_VERSION, sizeof(swB), &swB) == GAKU_OK);
        assert((swA.getCapabilities(swA.context) &
            (GAKU_SWING_CAP_POSE_INJECTOR | GAKU_SWING_CAP_SOLVER |
             GAKU_SWING_CAP_MULTI_TARGET | GAKU_SWING_CAP_LIFO_CLEANUP)) != 0);

        void* const burstTarget = reinterpret_cast<void*>(0xD001);
        void* const managedTarget = reinterpret_cast<void*>(0xD002);
        GakuSwingTargetDescV1 tDesc{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingTargetDescV1),
            burstTarget, GAKU_SWING_TARGET_UNKNOWN, 0u
        };
        assert(swA.acquireTarget(swA.context, &tDesc) == GAKU_OK);
        assert(s_swingInstallCalls == 1);
        tDesc.targetKind = GAKU_SWING_TARGET_BURST;
        assert(swB.acquireTarget(swB.context, &tDesc) == GAKU_OK);
        assert(s_swingInstallCalls == 1);
        tDesc.targetKind = GAKU_SWING_TARGET_MANAGED;
        assert(swB.acquireTarget(swB.context, &tDesc) == GAKU_E_CONFLICT);

        tDesc.target = managedTarget;
        tDesc.targetKind = GAKU_SWING_TARGET_MANAGED;
        assert(swB.acquireTarget(swB.context, &tDesc) == GAKU_OK);
        assert(s_swingInstallCalls == 2);

        static std::vector<std::string> s_swEvents;
        static uintptr_t s_seenCaller = 0;
        static uint32_t s_seenAfterFlags = 0;
        static bool s_bypassOriginal = false;
        static int s_origExecs = 0;
        s_swEvents.clear();
        s_seenCaller = 0;
        s_seenAfterFlags = 0;
        s_bypassOriginal = false;
        s_origExecs = 0;

        GakuSwingPoseInjectorV1 injA{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingPoseInjectorV1),
            "gbb.pose", nullptr, nullptr, GAKU_SWING_TARGET_MASK_ALL, 0u,
            [](void*, void* tgt, void*, void*, uintptr_t caller, uint32_t flags) {
                assert(tgt == reinterpret_cast<void*>(0xD001));
                s_seenCaller = caller;
                s_swEvents.push_back("before.A:" + std::to_string(flags));
            },
            [](void*, void*, void*, void*, uint32_t flags) {
                s_seenAfterFlags = flags;
                s_swEvents.push_back("after.A:" + std::to_string(flags));
            }
        };
        GakuSwingPoseInjectorV1 injB{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingPoseInjectorV1),
            "aux.pose", nullptr, burstTarget, 0u, 0u,
            [](void*, void*, void*, void*, uintptr_t, uint32_t) { s_swEvents.push_back("before.B"); },
            [](void*, void*, void*, void*, uint32_t) { s_swEvents.push_back("after.B"); }
        };
        uint64_t injRegA = 0, injRegB = 0;
        assert(swA.registerPoseInjector(swA.context, &injA, &injRegA) == GAKU_OK && injRegA != 0);
        assert(swB.registerPoseInjector(swB.context, &injB, &injRegB) == GAKU_OK && injRegB != 0);

        GakuSwingSolverV1 wildSolver{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingSolverV1),
            "localify.wild", nullptr, nullptr, GAKU_SWING_TARGET_MASK_BURST, 0u,
            [](void*, void*, void*, void*, uintptr_t caller, GakuSwingInvokeOriginalFn invokeOrig, void* origCtx) {
                assert(caller == 0xCAFEBABEULL);
                s_swEvents.push_back("solver.wild");
                if (!s_bypassOriginal) invokeOrig(origCtx);
            }
        };
        GakuSwingSolverV1 conflictWild = wildSolver;
        conflictWild.targetKindMask = GAKU_SWING_TARGET_MASK_ALL;
        uint64_t wildReg = 0, badReg = 0;
        assert(swB.registerSolver(swB.context, &wildSolver, &wildReg) == GAKU_OK && wildReg != 0);
        assert(swA.registerSolver(swA.context, &conflictWild, &badReg) == GAKU_E_CONFLICT && badReg == 0);

        auto mockSwingOrig = [](void*, void*, void*) {
            ++s_origExecs;
            s_swEvents.push_back("orig");
        };

        GakuLoader::SwingPhysics::InvokeTargetForTest(
            burstTarget, reinterpret_cast<void*>(0x1), reinterpret_cast<void*>(0x2), 0xCAFEBABEULL, mockSwingOrig);
        assert(s_seenCaller == 0xCAFEBABEULL && s_origExecs == 1);
        assert((s_seenAfterFlags & GAKU_SWING_DISPATCH_ORIGINAL_INVOKED) != 0);
        assert((s_seenAfterFlags & GAKU_SWING_DISPATCH_TARGET_BURST) != 0);
        assert((s_seenAfterFlags & GAKU_SWING_DISPATCH_HAS_SOLVER) != 0);
        assert(s_swEvents.size() == 6 && s_swEvents[4] == "after.B" && s_swEvents[5] == "after.A:" + std::to_string(s_seenAfterFlags));

        s_bypassOriginal = true;
        s_swEvents.clear();
        GakuLoader::SwingPhysics::InvokeTargetForTest(
            burstTarget, reinterpret_cast<void*>(0x1), reinterpret_cast<void*>(0x2), 0xCAFEBABEULL, mockSwingOrig);
        assert(s_origExecs == 1);
        assert((s_seenAfterFlags & GAKU_SWING_DISPATCH_ORIGINAL_BYPASSED) != 0);
        assert(s_swEvents.size() == 5 && s_swEvents[2] == "solver.wild" && s_swEvents[3] == "after.B");

        GakuSwingSolverV1 specSolver{
            GAKU_SWING_PHYSICS_VERSION, sizeof(GakuSwingSolverV1),
            "specific.solver", nullptr, burstTarget, 0u, 0u,
            [](void*, void*, void*, void*, uintptr_t, GakuSwingInvokeOriginalFn invokeOrig, void* origCtx) {
                s_swEvents.push_back("solver.spec");
                invokeOrig(origCtx);
            }
        };
        uint64_t specReg = 0;
        assert(swA.registerSolver(swA.context, &specSolver, &specReg) == GAKU_OK);
        s_swEvents.clear();
        GakuLoader::SwingPhysics::InvokeTargetForTest(
            burstTarget, reinterpret_cast<void*>(0x1), reinterpret_cast<void*>(0x2), 0xCAFEBABEULL, mockSwingOrig);
        assert(s_origExecs == 2 && s_swEvents[2] == "solver.spec");

        GakuSwingPhysicsSnapshotV1 swSnap{};
        assert(swA.getSnapshot(swA.context, sizeof(swSnap), &swSnap) == GAKU_OK);
        assert(swSnap.acquiredTargetCount == 2 && swSnap.burstTargetCount == 1 && swSnap.managedTargetCount == 1);
        assert(swSnap.poseInjectorCount == 2 && swSnap.solverCount == 2);
        assert(swSnap.dispatchCount == 3 && swSnap.solverBypassCount == 1);

        assert(swA.unregisterSolver(swA.context, specReg) == GAKU_OK);
        assert(swB.unregisterSolver(swB.context, wildReg) == GAKU_OK);
        assert(swA.unregisterPoseInjector(swA.context, injRegA) == GAKU_OK);
        assert(swB.unregisterPoseInjector(swB.context, injRegB) == GAKU_OK);

        // SwingPolicy tests
        GakuSwingPolicyServiceV1 polA{}, polB{}, polProv{};
        assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_SWING_POLICY,
            GAKU_SWING_POLICY_VERSION, sizeof(polA), &polA) == GAKU_OK);
        assert(plugins[0].host.queryService(ownerB, GAKU_SERVICE_SWING_POLICY,
            GAKU_SWING_POLICY_VERSION, sizeof(polB), &polB) == GAKU_OK);
        polProv = polB;

        static uint64_t s_polPushCount = 0;
        static uint32_t s_polMode = 0;
        static uint32_t s_polHz = 0;
        static uint32_t s_polSlots = 0;
        static uint64_t s_polSeek = 0;
        static std::vector<uint8_t> s_polBindingCopy;
        s_polPushCount = 0;
        s_polMode = 0;
        s_polHz = 0;
        s_polSlots = 0;
        s_polSeek = 0;
        s_polBindingCopy.clear();

        GakuSwingPolicyProviderCallbacksV1 provCb{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingPolicyProviderCallbacksV1),
            "localify.swing", nullptr,
            GAKU_SWING_POLICY_CAP_FIXED_HZ | GAKU_SWING_POLICY_CAP_INTERPOLATE |
            GAKU_SWING_POLICY_CAP_SLOT_SCOPING | GAKU_SWING_POLICY_CAP_BINDING_REPAIR,
            0u,
            [](void*, const GakuSwingEffectivePolicyV1* eff) {
                ++s_polPushCount;
                s_polMode = eff->mode;
                s_polHz = eff->targetHz;
                s_polSlots = eff->slotCount;
                s_polSeek = eff->seekGeneration;
                s_polBindingCopy.clear();
                if (eff->slotCount > 0 && eff->slots && eff->slots[0].bindingData && eff->slots[0].bindingSize > 0) {
                    const auto* p = static_cast<const uint8_t*>(eff->slots[0].bindingData);
                    s_polBindingCopy.assign(p, p + eff->slots[0].bindingSize);
                }
            },
            [](void*, GakuSwingRuntimeStatsV1* outStats) -> GakuStatus {
                outStats->available = 1u;
                outStats->smooth = 1u;
                outStats->boundCount = s_polSlots;
                outStats->effectiveMode = s_polMode;
                outStats->effectiveHz = s_polHz ? s_polHz : 60u;
                outStats->steps = 42u;
                return GAKU_OK;
            }
        };
        uint64_t provReg = 0, dupProvReg = 0;
        assert(polProv.registerProvider(polProv.context, &provCb, &provReg) == GAKU_OK && provReg != 0);
        assert(polA.registerProvider(polA.context, &provCb, &dupProvReg) == GAKU_E_CONFLICT);
        assert(s_polPushCount == 1 && s_polMode == GAKU_SWING_POLICY_MODE_DEFAULT);

        s_swingOnMain = false;
        uint64_t badLease = 0; uint32_t badLeaseState = 0;
        assert(polA.acquireLease(polA.context, "stage", GAKU_SWING_POLICY_SCOPE_SLOTS,
            GAKU_SWING_POLICY_ACQUIRE_DEFAULT, &badLease, &badLeaseState) == GAKU_E_UNAVAILABLE);
        s_swingOnMain = true;

        uint64_t stageLease = 0; uint32_t stageState = 0;
        assert(polA.acquireLease(polA.context, "gakustage", GAKU_SWING_POLICY_SCOPE_SLOTS,
            GAKU_SWING_POLICY_ACQUIRE_DEFAULT, &stageLease, &stageState) == GAKU_OK);
        assert(stageState == GAKU_SWING_LEASE_ACTIVE);

        const uint8_t sampleBinding[4] = {0xAA, 0xBB, 0xCC, 0xDD};
        const void* slotList1 = reinterpret_cast<const void*>(0xE001);
        GakuSwingSlotTargetV1 slotReq1{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingSlotTargetV1),
            slotList1, sampleBinding, sizeof(sampleBinding), GAKU_SWING_BINDING_ACTOR_MANAGE_PROPERTY
        };
        GakuSwingPolicyRequestV1 stageReq{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingPolicyRequestV1),
            GAKU_SWING_POLICY_MODE_FIXED_HZ, 60u,
            GAKU_SWING_POLICY_FLAG_INTERPOLATE | GAKU_SWING_POLICY_FLAG_WARM_ON_SEEK, 2u, 1u,
            &slotReq1, 1u, 0u
        };
        assert(polA.submitPolicy(polA.context, stageLease, &stageReq) == GAKU_OK);
        assert(s_polMode == GAKU_SWING_POLICY_MODE_FIXED_HZ && s_polHz == 60u && s_polSlots == 1u);
        assert((s_polBindingCopy == std::vector<uint8_t>{0xAA, 0xBB, 0xCC, 0xDD}));
        const uint64_t seekAfterStage = s_polSeek;

        uint64_t vidLease = 0; uint32_t vidState = 0;
        assert(polA.acquireLease(polA.context, "videoexporter", GAKU_SWING_POLICY_SCOPE_GLOBAL,
            GAKU_SWING_POLICY_ACQUIRE_EXCLUSIVE, &vidLease, &vidState) == GAKU_OK);
        assert(vidState == GAKU_SWING_LEASE_ACTIVE);
        GakuSwingPolicyRequestV1 vidReq{
            GAKU_SWING_POLICY_VERSION, sizeof(GakuSwingPolicyRequestV1),
            GAKU_SWING_POLICY_MODE_AUTO_SMOOTH, 60u,
            GAKU_SWING_POLICY_FLAG_INTERPOLATE | GAKU_SWING_POLICY_FLAG_WARM_ON_SEEK, 4u, 1u,
            nullptr, 0u, 0u
        };
        assert(polA.submitPolicy(polA.context, vidLease, &vidReq) == GAKU_OK);
        assert(s_polMode == GAKU_SWING_POLICY_MODE_AUTO_SMOOTH && s_polSlots == 0u && s_polSeek > seekAfterStage);
        assert(polA.getLeaseState(polA.context, stageLease, &stageState) == GAKU_OK &&
               stageState == GAKU_SWING_LEASE_OVERRIDDEN);

        assert(polA.releaseLease(polA.context, vidLease) == GAKU_OK);
        assert(polA.getLeaseState(polA.context, stageLease, &stageState) == GAKU_OK &&
               stageState == GAKU_SWING_LEASE_ACTIVE);
        assert(s_polMode == GAKU_SWING_POLICY_MODE_FIXED_HZ && s_polSlots == 1u);

        GakuSwingEffectivePolicyV1 eff{};
        uint32_t reqSlots = 0, reqBytes = 0;
        assert(polProv.queryEffectivePolicy(polProv.context, &eff, nullptr, 0, &reqSlots,
            nullptr, 0, &reqBytes) == GAKU_E_SIZE);
        assert(reqSlots == 1u && reqBytes == 4u);
        std::array<GakuSwingSlotTargetV1, 2> outSlots{};
        std::array<uint8_t, 16> outBinding{};
        assert(polProv.queryEffectivePolicy(polProv.context, &eff, outSlots.data(), 2, &reqSlots,
            outBinding.data(), 16, &reqBytes) == GAKU_OK);
        assert(eff.slotCount == 1 && outSlots[0].listKey == slotList1 && outSlots[0].bindingSize == 4);
        assert(memcmp(outSlots[0].bindingData, sampleBinding, 4) == 0);

        GakuSwingRuntimeStatsV1 rstats{};
        assert(polA.getRuntimeStats(polA.context, sizeof(rstats), &rstats) == GAKU_OK);
        assert(rstats.available == 1u && rstats.steps == 42u && rstats.boundCount == 1u);
        GakuSwingPolicySnapshotV1 psnap{};
        assert(polA.getSnapshot(polA.context, sizeof(psnap), &psnap) == GAKU_OK);
        assert(psnap.providerAvailable == 1u && psnap.activeLeaseCount == 1u && psnap.effectiveMode == GAKU_SWING_POLICY_MODE_FIXED_HZ);

        assert(polA.releaseLease(polA.context, stageLease) == GAKU_OK);
        assert(polProv.unregisterProvider(polProv.context, provReg) == GAKU_OK);
        GakuLoader::SwingPhysics::ResetForTest();
        GakuLoader::SwingPolicy::ResetForTest();
    }

    // --- Shutdown ----------------------------------------------------------
    assert(enqueue() == GAKU_OK);
    std::thread shutdown([] { GakuLoader::Shutdown(); });
    shutdown.join();
    assert(lifecycleA.isStopping(lifecycleA.context));
    assert(ReadFixture(moduleA).shutdownCount == 0); // never teardown on a watchdog thread
    GakuHotkeyService retiringHotkeys{};
    assert(plugins[0].host.queryService(plugins[0].host.hostContext, GAKU_SERVICE_HOTKEYS,
        1, sizeof(retiringHotkeys), &retiringHotkeys) == GAKU_OK);
    std::atomic_bool stopRegistering{false};
    std::thread registering([&] {
        while (!stopRegistering) {
            const auto result = retiringHotkeys.registerHotkey(retiringHotkeys.context, &overrideBinding);
            assert(result == GAKU_OK || result == GAKU_E_SHUTTING_DOWN);
            if (result == GAKU_E_SHUTTING_DOWN) break;
            std::this_thread::yield();
        }
    });
    GakuLoader::TickFrame(0.016f);
    stopRegistering = true;
    registering.join();
    assert(retiringHotkeys.registerHotkey(retiringHotkeys.context, &overrideBinding) == GAKU_E_SHUTTING_DOWN);
    a = ReadFixture(moduleA);
    b = ReadFixture(moduleB);
    assert(a.shutdownCount == 1 && a.shutdownThread == mainThread);
    assert(b.shutdownCount == 1 && b.shutdownThread == mainThread);
    assert(GakuLoader::Hotkeys::Snapshot().empty()); // bindings retired with their owners
    assert(GakuLoader::ActorEntry::Count() == 0);    // participants retired with their owners
    assert(GakuLoader::RenderFrame::Count() == 0);   // render observers retired with their owners
    assert(!GakuLoader::ShadowPass::HasObservers()); // shadow-pass observers retired on shutdown
    assert(a.taskCount == 1); // queued work canceled at shutdown
    assert(enqueue() == GAKU_E_SHUTTING_DOWN);
    assert(hook(2) == 5); // owner retirement disabled its hook without a global operation
    GakuLoader::DisableOwnedHooksForExit();
    assert(RetainedTargetA(4) == 315 && RetainedTargetB(4) == 416); // survives exit's batched disable too
    assert(PersistentTarget(4) == 25); // diagnostic seam stays protected during unwind
    assert(GakuLoader::ReleaseHostHook(reinterpret_cast<void*>(&PersistentTarget)) == GAKU_OK);
    assert(PersistentTarget(4) == 5);
    GakuLoader::Shutdown(); // idempotent
    assert(ReadFixture(moduleA).shutdownCount == 1 && ReadFixture(moduleA).contractFailures == 0);
    assert(GakuLoader::QueryWebPanelService("fixture.a", &queriedWebPanel) == GAKU_E_SHUTTING_DOWN);

    // ABI size failures must never touch caller storage or its canary.
    struct { unsigned char data[sizeof(GakuLogService)]; uint64_t canary; } output{};
    memset(&output, 0x7b, sizeof(output)); const auto beforeOutput = output;
    GakuServiceHeader header{1, sizeof(header)};
    assert(GakuLoader::CopyServiceTable(&header, sizeof(header), 2, sizeof(output), &output) == GAKU_E_VERSION);
    assert(memcmp(&beforeOutput, &output, sizeof(output)) == 0);

    puts("PASS: native activation before runtime; worker-thread runtime-ready; actor-free frame pump; FIFO batch; "
         "service ownership; shared actor entry phases/original-once/replacement/immutable-snapshot/containment/"
         "retirement/registration-interleave/desktop-gate-serialization; "
         "hotkey conflict/edge/focus/text/manager/rebind/persistence/reset/unbind/capture/write-failure/"
         "exact-identity/legacy-ambiguity/case/restart/long-section/truncation semantics; owned hook batch publication/rollback; "
         "process-lifetime promotion/validation/atomic-rollback/retirement/exit; whole-frame admission; "
         "pre-reset DLL refusal; main-thread shutdown");
    return 0;
}
