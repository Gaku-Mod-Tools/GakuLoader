// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#include "LanguageSettings.hpp"
#include "UpdateCrypto.hpp"
#include "UpdateStaging.hpp"

#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace {

FILE* g_logFile = nullptr;

void OpenLog(const std::filesystem::path& localRoot) {
    if (localRoot.empty()) return;
    std::error_code ec;
    const auto logsDir = localRoot / L"Logs";
    std::filesystem::create_directories(logsDir, ec);
    const auto logPath = logsDir / L"updater.log";
    g_logFile = _wfopen(logPath.c_str(), L"ab");
}

void CloseLog() {
    if (g_logFile) {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void LogLine(const char* level, const char* fmt, ...) {
    if (!g_logFile) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char msg[2048]{};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    std::fprintf(g_logFile, "%04u-%02u-%02u %02u:%02u:%02u.%03u %s [GakuUpdater] %s\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
        level, msg);
    std::fflush(g_logFile);
}

bool PathStartsWithIgnoreCase(const std::wstring& path, const std::wstring& prefix) {
    if (path.size() < prefix.size()) return false;
    return _wcsnicmp(path.c_str(), prefix.c_str(), prefix.size()) == 0;
}

void WaitForTargetProcessExit(DWORD pid, DWORD timeoutMs) {
    if (pid == 0) return;
    const HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!proc) {
        LogLine("INFO", "Target process pid=%lu already exited or inaccessible (Win32=%lu)",
            static_cast<unsigned long>(pid), GetLastError());
        return;
    }
    LogLine("INFO", "Waiting for target process pid=%lu (timeout=%lu ms)",
        static_cast<unsigned long>(pid), static_cast<unsigned long>(timeoutMs));
    const DWORD waitRes = WaitForSingleObject(proc, timeoutMs);
    CloseHandle(proc);
    if (waitRes == WAIT_OBJECT_0) {
        LogLine("INFO", "Target process pid=%lu exited cleanly", static_cast<unsigned long>(pid));
    } else {
        LogLine("WARN", "Wait for pid=%lu returned status=%lu",
            static_cast<unsigned long>(pid), static_cast<unsigned long>(waitRes));
    }
}

void CleanupCrashHandlers(DWORD parentPid, const std::filesystem::path& gameRoot) {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    const std::wstring gamePrefix = gameRoot.wstring();
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (wcsstr(pe.szExeFile, L"UnityCrashHandler") != nullptr) {
                bool match = (parentPid != 0 && pe.th32ParentProcessID == parentPid);
                if (!match && !gamePrefix.empty()) {
                    const HANDLE queryProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                    if (queryProc) {
                        wchar_t exeBuf[MAX_PATH * 2]{};
                        DWORD size = static_cast<DWORD>(std::size(exeBuf));
                        if (QueryFullProcessImageNameW(queryProc, 0, exeBuf, &size) &&
                            PathStartsWithIgnoreCase(exeBuf, gamePrefix)) {
                            match = true;
                        }
                        CloseHandle(queryProc);
                    }
                }
                if (match) {
                    const HANDLE termProc = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                    if (termProc) {
                        if (TerminateProcess(termProc, 0)) {
                            LogLine("INFO", "Terminated UnityCrashHandler pid=%lu",
                                static_cast<unsigned long>(pe.th32ProcessID));
                        }
                        CloseHandle(termProc);
                    }
                }
            }
            pe.dwSize = sizeof(pe);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

void WaitForCoreFileUnlocked(const std::filesystem::path& gameRoot) {
    const auto versionDll = gameRoot / L"version.dll";
    std::error_code ec;
    if (!std::filesystem::exists(versionDll, ec)) return;

    for (int attempt = 0; attempt < 50; ++attempt) {
        const HANDLE h = CreateFileW(versionDll.c_str(), GENERIC_WRITE, 0, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            CloseHandle(h);
            return;
        }
        Sleep(100);
    }
    LogLine("WARN", "version.dll still locked after 5000ms wait; attempting staged replace anyway");
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;

    DWORD waitPid = 0;
    DWORD timeoutMs = 30000;
    bool silent = false;
    std::filesystem::path gameRoot;
    std::filesystem::path localRoot;

    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--wait-pid" && i + 1 < argc) {
            waitPid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--timeout-ms" && i + 1 < argc) {
            timeoutMs = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
        } else if (arg == L"--game-root" && i + 1 < argc) {
            gameRoot = argv[++i];
        } else if (arg == L"--local-root" && i + 1 < argc) {
            localRoot = argv[++i];
        } else if (arg == L"--silent") {
            silent = true;
        }
    }
    LocalFree(argv);

    if (localRoot.empty() && !gameRoot.empty()) {
        localRoot = gameRoot / L"GakuLoader";
    }
    if (gameRoot.empty() && !localRoot.empty()) {
        gameRoot = localRoot.parent_path();
    }
    if (gameRoot.empty() || localRoot.empty()) {
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            const auto toolsDir = std::filesystem::path(exePath).parent_path();
            const auto maybeLocal = toolsDir.parent_path();
            if (_wcsicmp(toolsDir.filename().c_str(), L"tools") == 0) {
                localRoot = maybeLocal;
                gameRoot = maybeLocal.parent_path();
            }
        }
    }

    if (gameRoot.empty() || localRoot.empty()) {
        return 2;
    }

    OpenLog(localRoot);
    LogLine("INFO", "GakuUpdater started (waitPid=%lu, silent=%d)",
        static_cast<unsigned long>(waitPid), silent ? 1 : 0);

    WaitForTargetProcessExit(waitPid, timeoutMs);
    CleanupCrashHandlers(waitPid, gameRoot);
    if (GakuLoader::UpdateStaging::HasPendingCoreUpdate(localRoot)) {
        WaitForCoreFileUnlocked(gameRoot);
    }

    GakuLoader::UpdateStaging::ApplySummary summary;
    std::string fatalErr;
    const bool ok = GakuLoader::UpdateStaging::ApplyPendingUpdates(
        gameRoot,
        localRoot,
        GakuLoader::UpdateStaging::ApplyMode::FullOutOfProcess,
        GakuLoader::UpdateCrypto::kOfficialReleasePublicKeyBase64,
        summary,
        fatalErr);

    LogLine(ok ? "INFO" : "ERROR",
        "ApplyPendingUpdates finished: ok=%d applied=%zu deferred=%zu failed=%zu fatal=%s",
        ok ? 1 : 0, summary.appliedCount, summary.deferredCount, summary.failedCount,
        fatalErr.empty() ? "none" : fatalErr.c_str());

    for (const auto& res : summary.results) {
        if (!res.succeeded) {
            LogLine("ERROR", "Transaction tx=%s pkg=%s failed (rolledBack=%d): %s",
                res.txId.c_str(), res.packageId.c_str(), res.rolledBack ? 1 : 0, res.error.c_str());
        } else {
            LogLine("INFO", "Transaction tx=%s pkg=%s action=%s version=%s succeeded",
                res.txId.c_str(), res.packageId.c_str(), res.action.c_str(), res.targetVersion.c_str());
        }
    }

    CloseLog();

    if (!ok && !silent) {
        GakuLoader::LanguageSettings::Load(localRoot / L"Configs" / L"gakuloader.ini");
        static const wchar_t* const kRollbackMessages[4] = {
            L"GakuLoader update failed and was rolled back. See GakuLoader\\Logs\\updater.log for details.",
            L"GakuLoader 更新失败，已回滚。详情请查看 GakuLoader\\Logs\\updater.log。",
            L"GakuLoader 更新失敗，已復原。詳情請查看 GakuLoader\\Logs\\updater.log。",
            L"GakuLoader の更新に失敗したためロールバックしました。詳細は GakuLoader\\Logs\\updater.log を確認してください。"
        };
        const uint32_t lang = GakuLoader::LanguageSettings::Current();
        MessageBoxW(nullptr, kRollbackMessages[lang < 4 ? lang : 0], L"GakuUpdater", MB_OK | MB_ICONERROR);
    }

    return ok ? 0 : 1;
}
