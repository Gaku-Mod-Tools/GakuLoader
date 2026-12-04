#include "UpdateCrypto.hpp"
#include "UpdateStaging.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using json = nlohmann::json;
using namespace GakuLoader::UpdateCrypto;
using namespace GakuLoader::UpdateStaging;

std::vector<uint8_t> HexDecode(std::string_view hex) {
    assert(hex.size() % 2 == 0);
    std::vector<uint8_t> out(hex.size() / 2);
    auto nibble = [](char c) -> uint8_t {
        if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
        assert(false);
        return 0;
    };
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<uint8_t>((nibble(hex[2 * i]) << 4) | nibble(hex[2 * i + 1]));
    }
    return out;
}

std::string ReadFileText(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void WriteFileText(const std::filesystem::path& p, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    assert(out.good());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    assert(out.good());
}

void CheckSha256AndSumsParsing() {
    assert(ComputeSha256Hex(nullptr, 0) ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const char abc[] = "abc";
    assert(ComputeSha256Hex(reinterpret_cast<const uint8_t*>(abc), 3) ==
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    std::unordered_map<std::string, std::string> sums;
    std::string err;
    const std::string sumsText =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *version.dll\n"
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  GakuLoader/tools/GakuUpdater.exe\r\n";
    assert(ParseSha256Sums(sumsText, sums, err));
    assert(sums.size() == 2);
    assert(sums["version.dll"] == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(sums["GakuLoader/tools/GakuUpdater.exe"] ==
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert(!ParseSha256Sums("not-a-valid-hash version.dll\n", sums, err));
    std::puts("ok: SHA-256 vectors and SHA256SUMS.txt parsing");
}

void CheckPathValidation() {
    std::string err;
    assert(ValidateSafeRelativePath("TestPlugin.dll", err));
    assert(ValidateSafeRelativePath("TestPlugin.UI/index.html", err));
    assert(!ValidateSafeRelativePath("", err));
    assert(!ValidateSafeRelativePath("/abs/path", err));
    assert(!ValidateSafeRelativePath("..\\escape.dll", err));
    assert(!ValidateSafeRelativePath("a/../b.dll", err));
    assert(!ValidateSafeRelativePath("C:drive.dll", err));
    assert(!ValidateSafeRelativePath("CON.dll", err));
    assert(!ValidateSafeRelativePath("sub/nul.txt", err));
    assert(!ValidateSafeRelativePath("bad ", err));
    std::puts("ok: path traversal & reserved name validation");
}

void CheckPreLoadPluginLifecycleAndRollback(const std::filesystem::path& workRoot) {
    const auto gameRoot = workRoot / L"lifecycle-game";
    const auto localRoot = gameRoot / L"GakuLoader";
    std::filesystem::create_directories(localRoot / L"plugins");
    std::filesystem::create_directories(localRoot / L"Configs" / L"test.plugin");
    std::filesystem::create_directories(localRoot / L"UserData" / L"test.plugin");
    WriteFileText(localRoot / L"Configs" / L"test.plugin" / L"cfg.ini", "[test]\nkey=1\n");
    WriteFileText(localRoot / L"UserData" / L"test.plugin" / L"save.dat", "keep-me");
    WriteFileText(gameRoot / L"version.dll", "original-loader");

    // 1. Install plugin + verify core loader tx is deferred in PreLoadPluginsOnly mode.
    const auto tx1Payload = localRoot / L"Staging" / L"payloads" / L"tx-install";
    const std::string dllV1 = "plugin-dll-v1";
    const std::string uiV1 = "<html>v1</html>";
    const std::string receiptV1 = "{\"id\":\"test.plugin\",\"version\":\"1.0.0\"}\n";
    WriteFileText(tx1Payload / L"TestPlugin.dll", dllV1);
    WriteFileText(tx1Payload / L"TestPlugin.UI" / L"index.html", uiV1);
    WriteFileText(tx1Payload / L"receipt.json", receiptV1);

    const std::string dllV1Sha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>(dllV1.data()), dllV1.size());
    const std::string uiV1Sha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>(uiV1.data()), uiV1.size());

    json stagingDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-install"},
                {"packageId", "test.plugin"},
                {"kind", "plugin"},
                {"action", "install"},
                {"targetVersion", "1.0.0"},
                {"payloadDir", "tx-install"},
                {"requiresCoreUpdater", false},
                {"files", json::array({
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "TestPlugin.dll"}, {"sha256", dllV1Sha}},
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "TestPlugin.UI/index.html"}, {"sha256", uiV1Sha}}
                })},
                {"receiptTargetRelPath", "PluginData/gaku.market/receipts/test.plugin.json"},
                {"receiptPayloadRelPath", "receipt.json"},
                {"iniPluginEnable", {{"dllFilename", "TestPlugin.dll"}, {"enabled", true}}}
            },
            {
                {"txId", "tx-core-defer"},
                {"packageId", "gakuloader.core"},
                {"kind", "loader"},
                {"action", "update"},
                {"targetVersion", "1.2.0"},
                {"payloadDir", "tx-core-defer"},
                {"requiresCoreUpdater", true},
                {"files", json::array()}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", stagingDoc.dump(2));

    ApplySummary summary;
    std::string fatalErr;
    const bool ok1 = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr);
    assert(ok1 && fatalErr.empty());
    assert(summary.appliedCount == 1 && summary.deferredCount == 1 && summary.failedCount == 0);
    assert(ReadFileText(localRoot / L"plugins" / L"TestPlugin.dll") == dllV1);
    assert(ReadFileText(localRoot / L"plugins" / L"TestPlugin.UI" / L"index.html") == uiV1);
    assert(ReadFileText(localRoot / L"PluginData" / L"gaku.market" / L"receipts" / L"test.plugin.json") == receiptV1);
    assert(HasPendingCoreUpdate(localRoot));
    assert(ReadFileText(gameRoot / L"version.dll") == "original-loader");

    // 2. Mid-transaction rollback test: fail on 2nd file write and confirm v1 + INI remain untouched.
    const auto tx2Payload = localRoot / L"Staging" / L"payloads" / L"tx-rollback";
    const std::string dllV2 = "plugin-dll-v2";
    const std::string uiV2 = "<html>v2</html>";
    WriteFileText(tx2Payload / L"TestPlugin.dll", dllV2);
    WriteFileText(tx2Payload / L"TestPlugin.UI" / L"index.html", uiV2);
    const std::string dllV2Sha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>(dllV2.data()), dllV2.size());
    const std::string uiV2Sha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>(uiV2.data()), uiV2.size());

    json rollbackDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-rollback"},
                {"packageId", "test.plugin"},
                {"kind", "plugin"},
                {"action", "update"},
                {"targetVersion", "2.0.0"},
                {"payloadDir", "tx-rollback"},
                {"files", json::array({
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "TestPlugin.dll"}, {"sha256", dllV2Sha}},
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "TestPlugin.UI/index.html"}, {"sha256", uiV2Sha}}
                })},
                {"iniPluginEnable", {{"dllFilename", "TestPlugin.dll"}, {"enabled", false}}}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", rollbackDoc.dump(2));

    const bool ok2 = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr,
        [](size_t fileIndex, const std::filesystem::path&) { return fileIndex != 1; });
    assert(!ok2 && summary.failedCount == 1 && summary.results[0].rolledBack);
    assert(ReadFileText(localRoot / L"plugins" / L"TestPlugin.dll") == dllV1);
    assert(ReadFileText(localRoot / L"plugins" / L"TestPlugin.UI" / L"index.html") == uiV1);
    wchar_t iniVal[32]{};
    GetPrivateProfileStringW(L"plugins", L"TestPlugin.dll", L"", iniVal, 32,
        (localRoot / L"Configs" / L"gakuloader.ini").c_str());
    assert(std::wstring(iniVal) == L"true");

    // 3. Uninstall removes plugin files and receipt, preserving Configs and UserData.
    json uninstallDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-uninstall"},
                {"packageId", "test.plugin"},
                {"kind", "plugin"},
                {"action", "uninstall"},
                {"targetVersion", "1.0.0"},
                {"removeFiles", json::array({
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "TestPlugin.dll"}},
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "TestPlugin.UI/index.html"}}
                })},
                {"receiptTargetRelPath", "PluginData/gaku.market/receipts/test.plugin.json"}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", uninstallDoc.dump(2));
    const bool ok3 = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr);
    assert(ok3 && summary.appliedCount == 1);
    assert(!std::filesystem::exists(localRoot / L"plugins" / L"TestPlugin.dll"));
    assert(!std::filesystem::exists(localRoot / L"plugins" / L"TestPlugin.UI" / L"index.html"));
    assert(!std::filesystem::exists(localRoot / L"PluginData" / L"gaku.market" / L"receipts" / L"test.plugin.json"));
    assert(ReadFileText(localRoot / L"Configs" / L"test.plugin" / L"cfg.ini") == "[test]\nkey=1\n");
    assert(ReadFileText(localRoot / L"UserData" / L"test.plugin" / L"save.dat") == "keep-me");

    // 4. Refuse overwriting version.dll via plugins root or game-root from non-loader op.
    const auto txEvilPayload = localRoot / L"Staging" / L"payloads" / L"tx-evil";
    WriteFileText(txEvilPayload / L"version.dll", "evil");
    const std::string evilSha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>("evil"), 4);
    json evilDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-evil"},
                {"packageId", "bad.plugin"},
                {"kind", "plugin"},
                {"action", "install"},
                {"targetVersion", "1.0.0"},
                {"payloadDir", "tx-evil"},
                {"files", json::array({
                    {{"targetRoot", "game-root"}, {"relativeTargetPath", "version.dll"}, {"sha256", evilSha}}
                })}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", evilDoc.dump(2));
    const bool ok4 = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::FullOutOfProcess, summary, fatalErr);
    assert(!ok4 && summary.failedCount == 1);
    assert(ReadFileText(gameRoot / L"version.dll") == "original-loader");

    // 5. Component kind install, manifest deployment, INI cleanup, and rollback.
    const auto compPayload = localRoot / L"Staging" / L"payloads" / L"tx-comp-install";
    const std::string compDll = "component-dll-v1";
    const std::string compManifestV1 = "{\"schema\":\"gakuloader-plugin/1\",\"id\":\"comp.asset\",\"revision\":1}\n";
    WriteFileText(compPayload / L"CompPlugin.dll", compDll);
    WriteFileText(compPayload / L"manifest.json", compManifestV1);
    const std::string compDllSha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>(compDll.data()), compDll.size());

    json compInstallDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-comp-install"},
                {"packageId", "comp.asset"},
                {"kind", "component"},
                {"action", "install"},
                {"targetVersion", "1.0.0"},
                {"payloadDir", "tx-comp-install"},
                {"files", json::array({
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "CompPlugin.dll"}, {"sha256", compDllSha}}
                })},
                {"manifestTargetRelPath", "PluginData/gaku.market/manifests/comp.asset.json"},
                {"manifestPayloadRelPath", "manifest.json"}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", compInstallDoc.dump(2));
    const bool okCompInstall = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr);
    assert(okCompInstall && summary.appliedCount == 1 && summary.deferredCount == 0 && summary.failedCount == 0);
    assert(!HasPendingCoreUpdate(localRoot));
    assert(ReadFileText(localRoot / L"plugins" / L"CompPlugin.dll") == compDll);
    assert(ReadFileText(localRoot / L"PluginData" / L"gaku.market" / L"manifests" / L"comp.asset.json") == compManifestV1);

    // Reject component writing to game-root or local-root Configs, and manifest outside manifests/.
    for (const auto& badOp : json::array({
        json{
            {"txId", "tx-comp-bad-game"},
            {"packageId", "comp.bad"},
            {"kind", "component"},
            {"action", "install"},
            {"targetVersion", "1.0.0"},
            {"payloadDir", "tx-evil"},
            {"files", json::array({{{"targetRoot", "game-root"}, {"relativeTargetPath", "deps/bad.dll"}, {"sha256", evilSha}}})}
        },
        json{
            {"txId", "tx-comp-bad-local"},
            {"packageId", "comp.bad"},
            {"kind", "component"},
            {"action", "install"},
            {"targetVersion", "1.0.0"},
            {"payloadDir", "tx-evil"},
            {"files", json::array({{{"targetRoot", "local-root"}, {"relativeTargetPath", "Configs/bad.ini"}, {"sha256", evilSha}}})}
        },
        json{
            {"txId", "tx-comp-bad-manifest"},
            {"packageId", "comp.bad"},
            {"kind", "component"},
            {"action", "uninstall"},
            {"targetVersion", "1.0.0"},
            {"manifestTargetRelPath", "PluginData/gaku.market/receipts/comp.asset.json"}
        }
    })) {
        WriteFileText(localRoot / L"Staging" / L"pending-updates.json",
            json{{"schema", kStagingSchema}, {"operations", json::array({badOp})}}.dump(2));
        const bool okBad = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr);
        assert(!okBad && summary.failedCount == 1);
    }

    // Rollback test for manifestTargetRelPath + iniPluginCleanup (read-only manifest causes write failure).
    const auto iniPath = localRoot / L"Configs" / L"gakuloader.ini";
    assert(WritePrivateProfileStringW(L"plugins", L"CompPlugin.dll", L"true", iniPath.c_str()));
    assert(WritePrivateProfileStringW(L"plugins", L"LegacyAux.dll", L"false", iniPath.c_str()));
    assert(WritePrivateProfileStringW(L"plugins", L"KeepMe.dll", L"true", iniPath.c_str()));

    const auto compRollbackPayload = localRoot / L"Staging" / L"payloads" / L"tx-comp-rollback";
    const std::string compDllV2 = "component-dll-v2";
    const std::string compManifestV2 = "{\"schema\":\"gakuloader-plugin/1\",\"id\":\"comp.asset\",\"revision\":2}\n";
    WriteFileText(compRollbackPayload / L"CompPlugin.dll", compDllV2);
    WriteFileText(compRollbackPayload / L"manifest.json", compManifestV2);
    const std::string compDllV2Sha = ComputeSha256Hex(reinterpret_cast<const uint8_t*>(compDllV2.data()), compDllV2.size());

    const auto manifestTargetPath = localRoot / L"PluginData" / L"gaku.market" / L"manifests" / L"comp.asset.json";
    assert(SetFileAttributesW(manifestTargetPath.c_str(), FILE_ATTRIBUTE_READONLY));
    json compRollbackDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-comp-rollback"},
                {"packageId", "comp.asset"},
                {"kind", "component"},
                {"action", "update"},
                {"targetVersion", "2.0.0"},
                {"payloadDir", "tx-comp-rollback"},
                {"files", json::array({
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "CompPlugin.dll"}, {"sha256", compDllV2Sha}}
                })},
                {"manifestTargetRelPath", "PluginData/gaku.market/manifests/comp.asset.json"},
                {"manifestPayloadRelPath", "manifest.json"},
                {"iniPluginCleanup", json::array({"CompPlugin.dll", "LegacyAux.dll"})}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", compRollbackDoc.dump(2));
    const bool okCompRollback = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr);
    assert(SetFileAttributesW(manifestTargetPath.c_str(), FILE_ATTRIBUTE_NORMAL));
    assert(!okCompRollback && summary.failedCount == 1 && summary.results[0].rolledBack);
    assert(ReadFileText(localRoot / L"plugins" / L"CompPlugin.dll") == compDll);
    assert(ReadFileText(manifestTargetPath) == compManifestV1);
    GetPrivateProfileStringW(L"plugins", L"CompPlugin.dll", L"", iniVal, 32, iniPath.c_str());
    assert(std::wstring(iniVal) == L"true");
    GetPrivateProfileStringW(L"plugins", L"LegacyAux.dll", L"", iniVal, 32, iniPath.c_str());
    assert(std::wstring(iniVal) == L"false");

    // Successful component uninstall cleans up plugin files, manifest, and INI keys while leaving KeepMe.dll.
    json compUninstallDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-comp-uninstall"},
                {"packageId", "comp.asset"},
                {"kind", "component"},
                {"action", "uninstall"},
                {"targetVersion", "1.0.0"},
                {"removeFiles", json::array({
                    {{"targetRoot", "plugins"}, {"relativeTargetPath", "CompPlugin.dll"}}
                })},
                {"manifestTargetRelPath", "PluginData/gaku.market/manifests/comp.asset.json"},
                {"iniPluginCleanup", json::array({"CompPlugin.dll", "LegacyAux.dll", "Missing.dll"})}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", compUninstallDoc.dump(2));
    const bool okCompUninstall = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::PreLoadPluginsOnly, summary, fatalErr);
    assert(okCompUninstall && summary.appliedCount == 1 && summary.failedCount == 0);
    assert(!std::filesystem::exists(localRoot / L"plugins" / L"CompPlugin.dll"));
    assert(!std::filesystem::exists(manifestTargetPath));
    GetPrivateProfileStringW(L"plugins", L"CompPlugin.dll", L"ABSENT", iniVal, 32, iniPath.c_str());
    assert(std::wstring(iniVal) == L"ABSENT");
    GetPrivateProfileStringW(L"plugins", L"LegacyAux.dll", L"ABSENT", iniVal, 32, iniPath.c_str());
    assert(std::wstring(iniVal) == L"ABSENT");
    GetPrivateProfileStringW(L"plugins", L"KeepMe.dll", L"", iniVal, 32, iniPath.c_str());
    assert(std::wstring(iniVal) == L"true");

    std::puts("ok: pre-load lifecycle, rollback, uninstall data preservation, and path allowlist enforcement");
}

int VerifyCoreReleaseDir(
    const std::filesystem::path& releaseDir,
    std::string_view version) {
    const std::string sumsText = ReadFileText(releaseDir / L"SHA256SUMS.txt");
    std::unordered_map<std::string, std::string> fileSha256Lower;
    std::string err;
    if (!ParseSha256Sums(sumsText, fileSha256Lower, err)) {
        std::fprintf(stderr, "ParseSha256Sums failed: %s\n", err.c_str());
        return 1;
    }

    const auto tempRoot = releaseDir.parent_path() / L"core-apply-test";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    const auto gameRoot = tempRoot / L"game";
    const auto localRoot = gameRoot / L"GakuLoader";
    WriteFileText(gameRoot / L"version.dll", "old-version");
    WriteFileText(gameRoot / L"WebView2Loader.dll", "old-wv2");
    WriteFileText(localRoot / L"tools" / L"GakuUpdater.exe", "old-updater");

    const auto payloadDir = localRoot / L"Staging" / L"payloads" / L"tx-core";
    json filesArr = json::array();
    for (const auto& [rel, sha] : fileSha256Lower) {
        const auto src = releaseDir / std::filesystem::path(rel);
        std::string targetRoot;
        std::string targetRel = rel;
        if (rel.rfind("GakuLoader/", 0) == 0) {
            targetRoot = "local-root";
            targetRel = rel.substr(std::string("GakuLoader/").size());
        } else {
            targetRoot = "game-root";
        }
        std::filesystem::create_directories((payloadDir / std::filesystem::path(rel)).parent_path(), ec);
        std::filesystem::copy_file(src, payloadDir / std::filesystem::path(rel),
            std::filesystem::copy_options::overwrite_existing);
        filesArr.push_back({
            {"targetRoot", targetRoot},
            {"relativeTargetPath", targetRel},
            {"payloadRelativePath", rel},
            {"sha256", sha}
        });
    }

    json stagingDoc = {
        {"schema", kStagingSchema},
        {"operations", json::array({
            {
                {"txId", "tx-core"},
                {"packageId", "gakuloader.core"},
                {"kind", "loader"},
                {"action", "update"},
                {"targetVersion", std::string(version)},
                {"payloadDir", "tx-core"},
                {"requiresCoreUpdater", true},
                {"files", filesArr}
            }
        })}
    };
    WriteFileText(localRoot / L"Staging" / L"pending-updates.json", stagingDoc.dump(2));

    ApplySummary summary;
    std::string fatalErr;
    const bool ok = ApplyPendingUpdates(gameRoot, localRoot, ApplyMode::FullOutOfProcess, summary, fatalErr);
    assert(ok && summary.appliedCount == 1 && summary.failedCount == 0);
    assert(ReadFileText(gameRoot / L"version.dll") == ReadFileText(releaseDir / L"version.dll"));
    assert(ReadFileText(localRoot / L"tools" / L"GakuUpdater.exe") ==
           ReadFileText(releaseDir / L"GakuLoader" / L"tools" / L"GakuUpdater.exe"));

    std::puts("ok: SHA-256 checksums verified and FullOutOfProcess core transaction applied");
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && std::wstring(argv[1]) == L"--verify-core-dir") {
        const std::filesystem::path dir(argv[2]);
        const auto narrow = [](const wchar_t* w) {
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<size_t>(bytes > 0 ? bytes - 1 : 0), '\0');
            if (bytes > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), bytes, nullptr, nullptr);
            return s;
        };
        return VerifyCoreReleaseDir(dir, narrow(argv[3]));
    }

    if (argc != 2) {
        std::fputs("usage: update-engine-tests <synthetic absolute root>\n", stderr);
        return 2;
    }

    const std::filesystem::path root(argv[1]);
    assert(root.is_absolute());

    CheckSha256AndSumsParsing();
    CheckPathValidation();
    CheckPreLoadPluginLifecycleAndRollback(root);

    std::puts("PASS: SHA-256, staging lifecycle, rollback, and path security");
    return 0;
}
