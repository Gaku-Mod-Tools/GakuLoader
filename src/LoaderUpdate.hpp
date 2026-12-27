// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#pragma once
#include "LoaderVersion.h"
#include "PluginMetadata.hpp"
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#include <memory>
#pragma comment(lib, "winhttp.lib")

namespace GakuLoader::LoaderUpdate {
enum class State { Idle, Checking, Failed, Current, Ahead, Available };
struct Result {
    State state = State::Failed;
    std::string tag;
};

inline Result Compare(std::string_view body, std::string_view current = GAKULOADER_VERSION_STRING) {
    const auto release = nlohmann::json::parse(body, nullptr, false);
    if (!release.is_object() || !release.contains("tag_name") || !release["tag_name"].is_string() ||
        !release.contains("draft") || release["draft"] != false ||
        !release.contains("prerelease") || release["prerelease"] != false) return {};
    auto tag = release["tag_name"].get<std::string>();
    if (tag.empty() || tag.size() > 64) return {};
    std::string_view version(tag);
    if (version.front() == 'v') version.remove_prefix(1);
    Metadata::SemVer local, remote;
    if (!Metadata::ParseSemVer(current, local) || !Metadata::ParseSemVer(version, remote) ||
        !remote.prerelease.empty()) return {};
    const int order = Metadata::CompareSemVer(remote, local);
    return {order > 0 ? State::Available : order < 0 ? State::Ahead : State::Current, tag};
}

inline Result Fetch() {
    using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
    Handle session(WinHttpOpen(L"GakuLoader-VersionCheck", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        nullptr, nullptr, 0), WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 3000, 4000, 4000, 5000)) return {};
    Handle server(WinHttpConnect(session.get(), L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0), WinHttpCloseHandle);
    if (!server) return {};
    Handle request(WinHttpOpenRequest(server.get(), L"GET", L"/repos/Gaku-Mod-Tools/GakuLoader/releases/latest",
        nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE), WinHttpCloseHandle);
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled) ||
        !WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr)) return {};
    DWORD status = 0, size = sizeof status;
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        nullptr, &status, &size, nullptr) || status != 200) return {};
    std::string body;
    char data[8192];
    for (;;) {
        DWORD bytes = 0;
        if (!WinHttpReadData(request.get(), data, sizeof data, &bytes)) return {};
        if (!bytes) return Compare(body);
        if (body.size() + bytes > 1024 * 1024) return {};
        body.append(data, bytes);
    }
}

// Only the UI thread starts requests and reads completed results. The worker
// holds a module reference and never calls back into the host or waits on UI.
class Check {
    std::atomic<State> state{State::Idle};
    char tag[65]{};
    static void CALLBACK Run(PTP_CALLBACK_INSTANCE instance, void* context) noexcept {
        auto& self = *static_cast<Check*>(context);
        FreeLibraryWhenCallbackReturns(instance, self.module);
        try {
            const auto result = Fetch();
            strcpy_s(self.tag, result.tag.c_str());
            self.state.store(result.state);
        } catch (...) { self.state.store(State::Failed); }
    }
    HMODULE module{};
public:
    void Start() {
        if (state.exchange(State::Checking) == State::Checking) return;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Run), &module)) {
            if (TrySubmitThreadpoolCallback(Run, this, nullptr)) return;
            FreeLibrary(module);
        }
        state.store(State::Failed);
    }
    Result Read() const {
        const auto value = state.load();
        return {value, value == State::Checking || value == State::Failed ? "" : tag};
    }
};
}
