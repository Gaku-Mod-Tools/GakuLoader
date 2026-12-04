// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#include "UpdateStaging.hpp"
#include "UpdateCrypto.hpp"

#include <nlohmann/json.hpp>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

namespace GakuLoader::UpdateStaging {
namespace {

using json = nlohmann::json;

std::wstring WidenUtf8Local(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int chars = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (chars <= 0) return {};
    std::wstring out(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), chars);
    return out;
}

std::string NarrowUtf8Local(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), bytes,
        nullptr, nullptr);
    return out;
}

std::string ToLowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool IEqualsAscii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool StartsWithAsciiIgnoreCase(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) return false;
    return IEqualsAscii(text.substr(0, prefix.size()), prefix);
}

bool IsValidHex64(std::string_view s, std::string& outLower) {
    if (s.size() != 64) return false;
    outLower.resize(64);
    for (size_t i = 0; i < 64; ++i) {
        const unsigned char ch = static_cast<unsigned char>(s[i]);
        if (!std::isxdigit(ch)) return false;
        outLower[i] = static_cast<char>(std::tolower(ch));
    }
    return true;
}

bool IsReservedWindowsName(std::string_view segment) {
    const size_t dot = segment.find('.');
    const std::string stem = ToLowerAscii(dot == std::string_view::npos ? segment : segment.substr(0, dot));
    static constexpr const char* kReserved[] = {
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
    };
    for (const char* name : kReserved) {
        if (stem == name) return true;
    }
    return false;
}

bool IsValidSafeId(std::string_view id) {
    if (id.empty() || id.size() > 96) return false;
    for (char ch : id) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
            (u >= '0' && u <= '9') || ch == '.' || ch == '_' || ch == '-') {
            continue;
        }
        return false;
    }
    return id != "." && id != "..";
}

bool IsValidDllFilenameOnly(std::string_view name) {
    if (name.empty() || name.size() > 255) return false;
    if (name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos ||
        name.find(':') != std::string_view::npos) {
        return false;
    }
    if (name == "." || name == ".." || IsReservedWindowsName(name)) return false;
    return name.size() > 4 && IEqualsAscii(name.substr(name.size() - 4), ".dll");
}

bool IsReparsePoint(const std::filesystem::path& p) {
    const DWORD attrs = GetFileAttributesW(p.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool AssertSafeDestinationChain(
    const std::filesystem::path& root,
    const std::filesystem::path& target,
    std::string& outError) {
    std::error_code ec;
    const auto canonRoot = std::filesystem::weakly_canonical(root, ec);
    if (ec) {
        outError = "Cannot resolve root directory";
        return false;
    }
    std::filesystem::path cur = root;
    if (IsReparsePoint(cur)) {
        outError = "Root directory is a reparse point";
        return false;
    }
    const auto rel = target.lexically_relative(root);
    if (rel.empty() || rel.native().rfind(L"..", 0) == 0) {
        outError = "Target escapes allowed root";
        return false;
    }
    for (const auto& part : rel) {
        if (part.empty() || part == L".") continue;
        if (part == L"..") {
            outError = "Target contains parent traversal";
            return false;
        }
        cur /= part;
        if (std::filesystem::exists(cur, ec) && IsReparsePoint(cur)) {
            outError = "Refusing to traverse reparse point: " + NarrowUtf8Local(cur.wstring());
            return false;
        }
    }
    return true;
}

bool IsAllowedGameRootPath(std::string_view rel) {
    if (IEqualsAscii(rel, "version.dll") ||
        IEqualsAscii(rel, "WebView2Loader.dll") ||
        IEqualsAscii(rel, "LICENSE") ||
        IEqualsAscii(rel, "THIRD_PARTY_NOTICES.md")) {
        return true;
    }
    return StartsWithAsciiIgnoreCase(rel, "LICENSES/") || StartsWithAsciiIgnoreCase(rel, "deps/");
}

enum class LocalRootScope {
    GeneralFileOp,
    Receipt,
    Manifest,
};

bool IsJsonUnderPrefix(std::string_view rel, std::string_view prefix) {
    if (!StartsWithAsciiIgnoreCase(rel, prefix)) return false;
    if (rel.size() <= prefix.size() + 5) return false;
    if (!IEqualsAscii(rel.substr(rel.size() - 5), ".json")) return false;
    return rel.substr(prefix.size()).find('/') == std::string_view::npos;
}

bool IsAllowedLocalRootTarget(std::string_view kind, std::string_view rel, LocalRootScope scope) {
    if (scope == LocalRootScope::Receipt) {
        return IsJsonUnderPrefix(rel, "PluginData/gaku.market/receipts/");
    }
    if (scope == LocalRootScope::Manifest) {
        return IsJsonUnderPrefix(rel, "PluginData/gaku.market/manifests/");
    }
    return kind == "loader" && IEqualsAscii(rel, "tools/GakuUpdater.exe");
}

bool ResolveTargetPath(
    const std::filesystem::path& gameRoot,
    const std::filesystem::path& localRoot,
    std::string_view opKind,
    std::string_view targetRoot,
    std::string_view relPath,
    std::filesystem::path& outRoot,
    std::filesystem::path& outTarget,
    std::string& outNormalizedRel,
    std::string& outError) {
    if (!ValidateSafeRelativePath(relPath, outError)) return false;
    std::string norm(relPath);
    std::replace(norm.begin(), norm.end(), '\\', '/');

    if (targetRoot == "plugins") {
        if (IEqualsAscii(norm, "version.dll") || IEqualsAscii(norm, "WebView2Loader.dll")) {
            outError = "Refusing to target core loader DLL inside plugins/";
            return false;
        }
        outRoot = localRoot / L"plugins";
        outTarget = outRoot / WidenUtf8Local(norm);
        outNormalizedRel = std::move(norm);
        return AssertSafeDestinationChain(outRoot, outTarget, outError);
    }
    if (targetRoot == "game-root") {
        if (opKind != "loader") {
            outError = "Only loader transactions may target game-root";
            return false;
        }
        if (!IsAllowedGameRootPath(norm)) {
            outError = "Target path is not on game-root allowlist: " + norm;
            return false;
        }
        outRoot = gameRoot;
        outTarget = outRoot / WidenUtf8Local(norm);
        outNormalizedRel = std::move(norm);
        return AssertSafeDestinationChain(outRoot, outTarget, outError);
    }
    if (targetRoot == "local-root") {
        if (!IsAllowedLocalRootTarget(opKind, norm, LocalRootScope::GeneralFileOp)) {
            outError = "Target path is not on local-root allowlist: " + norm;
            return false;
        }
        outRoot = localRoot;
        outTarget = outRoot / WidenUtf8Local(norm);
        outNormalizedRel = std::move(norm);
        return AssertSafeDestinationChain(outRoot, outTarget, outError);
    }

    outError = "Unknown targetRoot: " + std::string(targetRoot);
    return false;
}

bool AtomicMoveReplace(const std::filesystem::path& src, const std::filesystem::path& dst, std::string& outError) {
    if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    outError = "MoveFileExW failed for " + NarrowUtf8Local(dst.wstring()) +
               " (Win32=" + std::to_string(GetLastError()) + ")";
    return false;
}

bool CopyFileAtomicReplace(
    const std::filesystem::path& src,
    const std::filesystem::path& dst,
    bool allowRenameAsideSelf,
    std::string& outError) {
    std::error_code ec;
    std::filesystem::create_directories(dst.parent_path(), ec);
    if (ec) {
        outError = "Failed to create destination directory: " + NarrowUtf8Local(dst.parent_path().wstring());
        return false;
    }
    const std::filesystem::path tmp(dst.wstring() + L".gaku.tmp");
    std::filesystem::remove(tmp, ec);
    if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) {
        outError = "CopyFileW to temp failed for " + NarrowUtf8Local(dst.wstring()) +
                   " (Win32=" + std::to_string(GetLastError()) + ")";
        return false;
    }
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    const DWORD err = GetLastError();
    if (allowRenameAsideSelf && (err == ERROR_ACCESS_DENIED || err == ERROR_SHARING_VIOLATION) &&
        std::filesystem::exists(dst, ec)) {
        const std::filesystem::path oldPath(dst.wstring() + L".old");
        std::filesystem::remove(oldPath, ec);
        if (MoveFileExW(dst.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                return true;
            }
            // Restore renamed binary if second move failed.
            MoveFileExW(oldPath.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }
    std::filesystem::remove(tmp, ec);
    outError = "Failed to replace destination file " + NarrowUtf8Local(dst.wstring()) +
               " (Win32=" + std::to_string(err) + ")";
    return false;
}

bool WriteTextAtomic(const std::filesystem::path& dst, const std::string& text, std::string& outError) {
    std::error_code ec;
    std::filesystem::create_directories(dst.parent_path(), ec);
    if (ec) {
        outError = "Cannot create directory for " + NarrowUtf8Local(dst.wstring());
        return false;
    }
    const std::filesystem::path tmp(dst.wstring() + L".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            outError = "Cannot open temp file " + NarrowUtf8Local(tmp.wstring());
            return false;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
        out.flush();
        if (!out.good()) {
            outError = "Failed writing temp file " + NarrowUtf8Local(tmp.wstring());
            return false;
        }
    }
    if (!AtomicMoveReplace(tmp, dst, outError)) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

std::string CurrentUtcIso8601() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char buf[40]{};
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02uZ",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

bool ParseOperation(const json& item, StagingOperation& op, std::string& outError) {
    if (!item.is_object()) {
        outError = "Operation entry is not a JSON object";
        return false;
    }
    op.txId = item.value("txId", "");
    op.packageId = item.value("packageId", "");
    op.kind = item.value("kind", "plugin");
    op.action = item.value("action", "update");
    op.targetVersion = item.value("targetVersion", "");
    op.payloadDir = item.value("payloadDir", op.txId);
    op.requiresCoreUpdater = item.value("requiresCoreUpdater", false);
    op.verifyOfficialSignature = item.value("verifyOfficialSignature", false);

    if (!IsValidSafeId(op.txId)) {
        outError = "Invalid txId";
        return false;
    }
    if (op.packageId.empty() || op.packageId.size() > 128) {
        outError = "Invalid packageId";
        return false;
    }
    if (op.kind != "plugin" && op.kind != "system-plugin" && op.kind != "component" && op.kind != "loader") {
        outError = "Unsupported operation kind: " + op.kind;
        return false;
    }
    if (op.action != "install" && op.action != "update" && op.action != "uninstall") {
        outError = "Unsupported operation action: " + op.action;
        return false;
    }
    if (op.action != "uninstall" && !ValidateSafeRelativePath(op.payloadDir, outError)) {
        outError = "Invalid payloadDir: " + outError;
        return false;
    }

    if (item.contains("files")) {
        if (!item["files"].is_array()) {
            outError = "files must be an array";
            return false;
        }
        for (const auto& f : item["files"]) {
            if (!f.is_object()) {
                outError = "file entry must be an object";
                return false;
            }
            StagedFileOp fileOp;
            fileOp.targetRoot = f.value("targetRoot", "plugins");
            fileOp.relativeTargetPath = f.value("relativeTargetPath", "");
            fileOp.payloadRelativePath = f.value("payloadRelativePath", "");
            fileOp.sha256 = f.value("sha256", "");
            op.files.push_back(std::move(fileOp));
        }
    }

    if (item.contains("removeFiles")) {
        if (!item["removeFiles"].is_array()) {
            outError = "removeFiles must be an array";
            return false;
        }
        for (const auto& r : item["removeFiles"]) {
            if (!r.is_object()) {
                outError = "removeFiles entry must be an object";
                return false;
            }
            StagedRemoveOp remOp;
            remOp.targetRoot = r.value("targetRoot", "plugins");
            remOp.relativeTargetPath = r.value("relativeTargetPath", "");
            op.removeFiles.push_back(std::move(remOp));
        }
    }

    op.receiptTargetRelPath = item.value("receiptTargetRelPath", "");
    op.receiptPayloadRelPath = item.value("receiptPayloadRelPath", "");
    if (item.contains("manifestTargetRelPath")) {
        if (!item["manifestTargetRelPath"].is_string()) {
            outError = "manifestTargetRelPath must be a string";
            return false;
        }
        op.manifestTargetRelPath = item["manifestTargetRelPath"].get<std::string>();
    }
    if (item.contains("manifestPayloadRelPath")) {
        if (!item["manifestPayloadRelPath"].is_string()) {
            outError = "manifestPayloadRelPath must be a string";
            return false;
        }
        op.manifestPayloadRelPath = item["manifestPayloadRelPath"].get<std::string>();
    }

    if (item.contains("iniPluginEnable") && item["iniPluginEnable"].is_object()) {
        const auto& ini = item["iniPluginEnable"];
        IniPluginEnableOp iniOp;
        iniOp.dllFilename = ini.value("dllFilename", "");
        iniOp.enabled = ini.value("enabled", true);
        if (!IsValidDllFilenameOnly(iniOp.dllFilename)) {
            outError = "Invalid iniPluginEnable.dllFilename";
            return false;
        }
        op.iniPluginEnable = std::move(iniOp);
    }

    if (item.contains("iniPluginCleanup")) {
        if (!item["iniPluginCleanup"].is_array()) {
            outError = "iniPluginCleanup must be an array";
            return false;
        }
        for (const auto& entry : item["iniPluginCleanup"]) {
            if (!entry.is_string()) {
                outError = "iniPluginCleanup entry must be a string";
                return false;
            }
            std::string dllName = entry.get<std::string>();
            if (!IsValidDllFilenameOnly(dllName)) {
                outError = "Invalid iniPluginCleanup dllFilename";
                return false;
            }
            op.iniPluginCleanup.push_back(std::move(dllName));
        }
    }

    if (item.contains("signature") && item["signature"].is_object()) {
        const auto& s = item["signature"];
        StagedSignature sig;
        sig.domainPrefix = s.value("domainPrefix", "");
        sig.version = s.value("version", "");
        sig.sumsText = s.value("sumsText", "");
        sig.sigBase64 = s.value("sigBase64", "");
        op.signature = std::move(sig);
    }

    return true;
}

struct BackupRecord {
    std::filesystem::path destPath;
    std::filesystem::path backupPath;
    bool existedBefore{false};
    bool isUpdaterBinary{false};
};

struct IniPrevState {
    bool modified{false};
    std::filesystem::path iniPath;
    std::wstring dllFilename;
    bool hadValue{false};
    std::wstring previousValue;
};

void RollbackTransaction(
    const std::vector<BackupRecord>& backups,
    const std::vector<IniPrevState>& iniChanges) {
    std::error_code ec;
    for (auto it = backups.rbegin(); it != backups.rend(); ++it) {
        if (it->existedBefore) {
            std::string ignored;
            CopyFileAtomicReplace(it->backupPath, it->destPath, it->isUpdaterBinary, ignored);
        } else {
            std::filesystem::remove(it->destPath, ec);
        }
    }
    for (auto it = iniChanges.rbegin(); it != iniChanges.rend(); ++it) {
        if (!it->modified) continue;
        WritePrivateProfileStringW(L"plugins", it->dllFilename.c_str(),
            it->hadValue ? it->previousValue.c_str() : nullptr,
            it->iniPath.c_str());
    }
}

std::string LookupSignedHash(
    const UpdateCrypto::SignedSumsResult& signedSums,
    const StagedFileOp& fileOp,
    const std::string& normalizedRel) {
    auto it = signedSums.fileSha256Lower.find(normalizedRel);
    if (it != signedSums.fileSha256Lower.end()) return it->second;
    if (fileOp.targetRoot == "local-root") {
        it = signedSums.fileSha256Lower.find("GakuLoader/" + normalizedRel);
        if (it != signedSums.fileSha256Lower.end()) return it->second;
    }
    return {};
}

TransactionResult ExecuteTransaction(
    const json& rawOp,
    const StagingOperation& op,
    const std::filesystem::path& gameRoot,
    const std::filesystem::path& localRoot,
    ApplyMode mode,
    std::string_view trustedPublicKeyBase64,
    const FaultInjector& faultInjector,
    bool& outKeepInQueue) {
    outKeepInQueue = false;
    TransactionResult res;
    res.txId = op.txId;
    res.packageId = op.packageId;
    res.action = op.action;
    res.targetVersion = op.targetVersion;

    const bool needsCoreUpdater = op.requiresCoreUpdater || op.kind == "loader";
    if (mode == ApplyMode::PreLoadPluginsOnly && needsCoreUpdater) {
        res.deferred = true;
        outKeepInQueue = true;
        return res;
    }

    const bool requireSignature =
        op.kind == "loader" || op.verifyOfficialSignature || op.requiresCoreUpdater;

    UpdateCrypto::SignedSumsResult signedSums;
    if (requireSignature) {
        if (!op.signature.has_value()) {
            res.error = "Missing required Ed25519 signature for " + op.packageId;
            return res;
        }
        const auto& sig = *op.signature;
        if (op.kind == "loader") {
            if (sig.domainPrefix != UpdateCrypto::kLoaderReleaseDomainPrefix) {
                res.error = "Unexpected signature domainPrefix for loader update";
                return res;
            }
            if (!op.targetVersion.empty() && sig.version != op.targetVersion) {
                res.error = "Signed version does not match targetVersion";
                return res;
            }
        }
        std::string sigErr;
        if (!UpdateCrypto::VerifySignedSums(
                trustedPublicKeyBase64, sig.domainPrefix, sig.version,
                sig.sumsText, sig.sigBase64, signedSums, sigErr)) {
            res.error = sigErr;
            return res;
        }
    }

    const auto payloadsRoot = localRoot / L"Staging" / L"payloads";
    const auto txPayloadDir = payloadsRoot / WidenUtf8Local(op.payloadDir);
    if (!op.payloadDir.empty()) {
        std::string chainErr;
        if (!AssertSafeDestinationChain(payloadsRoot, txPayloadDir, chainErr)) {
            res.error = chainErr;
            return res;
        }
    }

    struct ResolvedWrite {
        std::filesystem::path srcPath;
        std::filesystem::path dstPath;
        bool isUpdaterBinary{false};
    };
    struct ResolvedRemove {
        std::filesystem::path dstPath;
    };

    std::vector<ResolvedWrite> writes;
    std::vector<ResolvedRemove> removes;

    for (const auto& rem : op.removeFiles) {
        std::filesystem::path rootPath, dstPath;
        std::string normRel, err;
        if (!ResolveTargetPath(gameRoot, localRoot, op.kind, rem.targetRoot, rem.relativeTargetPath,
                rootPath, dstPath, normRel, err)) {
            res.error = err;
            return res;
        }
        removes.push_back({std::move(dstPath)});
    }

    for (const auto& fileOp : op.files) {
        std::filesystem::path rootPath, dstPath;
        std::string normRel, err;
        if (!ResolveTargetPath(gameRoot, localRoot, op.kind, fileOp.targetRoot, fileOp.relativeTargetPath,
                rootPath, dstPath, normRel, err)) {
            res.error = err;
            return res;
        }
        const std::string& srcRelRaw = fileOp.payloadRelativePath.empty()
                                           ? normRel
                                           : fileOp.payloadRelativePath;
        if (!ValidateSafeRelativePath(srcRelRaw, err)) {
            res.error = "Invalid payloadRelativePath: " + err;
            return res;
        }
        std::string srcRel = srcRelRaw;
        std::replace(srcRel.begin(), srcRel.end(), '\\', '/');
        const auto srcPath = txPayloadDir / WidenUtf8Local(srcRel);
        if (!AssertSafeDestinationChain(txPayloadDir, srcPath, err)) {
            res.error = err;
            return res;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(srcPath, ec) || IsReparsePoint(srcPath)) {
            res.error = "Missing or unsafe staged payload file: " + srcRel;
            return res;
        }

        std::string expectedSha;
        if (!fileOp.sha256.empty()) {
            if (!IsValidHex64(fileOp.sha256, expectedSha)) {
                res.error = "Invalid SHA-256 hex in staging op for " + normRel;
                return res;
            }
        }
        if (requireSignature) {
            const std::string signedSha = LookupSignedHash(signedSums, fileOp, normRel);
            if (signedSha.empty()) {
                res.error = "Staged file missing from signed SHA256SUMS: " + normRel;
                return res;
            }
            if (!expectedSha.empty() && expectedSha != signedSha) {
                res.error = "Staged SHA-256 mismatch against signed SHA256SUMS for " + normRel;
                return res;
            }
            expectedSha = signedSha;
        }
        if (expectedSha.empty()) {
            res.error = "Missing expected SHA-256 for staged file: " + normRel;
            return res;
        }

        std::string actualSha, hashErr;
        if (!UpdateCrypto::ComputeFileSha256Hex(srcPath, actualSha, hashErr)) {
            res.error = hashErr;
            return res;
        }
        if (actualSha != expectedSha) {
            res.error = "Payload SHA-256 verification failed for " + normRel;
            return res;
        }

        const bool isUpdater = (fileOp.targetRoot == "local-root" && IEqualsAscii(normRel, "tools/GakuUpdater.exe"));
        writes.push_back({srcPath, std::move(dstPath), isUpdater});
    }

    // Optional receipt target (update/install copies staged receipt; uninstall deletes it).
    std::optional<std::filesystem::path> receiptDst;
    std::optional<std::filesystem::path> receiptSrc;
    if (!op.receiptTargetRelPath.empty()) {
        std::string normReceipt, err;
        if (!ValidateSafeRelativePath(op.receiptTargetRelPath, err)) {
            res.error = "Invalid receiptTargetRelPath: " + err;
            return res;
        }
        normReceipt = op.receiptTargetRelPath;
        std::replace(normReceipt.begin(), normReceipt.end(), '\\', '/');
        if (!IsAllowedLocalRootTarget(op.kind, normReceipt, LocalRootScope::Receipt)) {
            res.error = "Receipt target path outside receipts directory: " + normReceipt;
            return res;
        }
        const auto dst = localRoot / WidenUtf8Local(normReceipt);
        if (!AssertSafeDestinationChain(localRoot, dst, err)) {
            res.error = err;
            return res;
        }
        receiptDst = dst;
        if (!op.receiptPayloadRelPath.empty()) {
            if (!ValidateSafeRelativePath(op.receiptPayloadRelPath, err)) {
                res.error = "Invalid receiptPayloadRelPath: " + err;
                return res;
            }
            std::string srcRel = op.receiptPayloadRelPath;
            std::replace(srcRel.begin(), srcRel.end(), '\\', '/');
            const auto src = txPayloadDir / WidenUtf8Local(srcRel);
            if (!AssertSafeDestinationChain(txPayloadDir, src, err)) {
                res.error = err;
                return res;
            }
            std::error_code ec;
            if (!std::filesystem::is_regular_file(src, ec) || IsReparsePoint(src)) {
                res.error = "Missing staged receipt file";
                return res;
            }
            receiptSrc = src;
        }
    }

    // Optional cached manifest target (install/update copies staged manifest; uninstall deletes it).
    std::optional<std::filesystem::path> manifestDst;
    std::optional<std::filesystem::path> manifestSrc;
    if (!op.manifestTargetRelPath.empty()) {
        std::string normManifest, err;
        if (!ValidateSafeRelativePath(op.manifestTargetRelPath, err)) {
            res.error = "Invalid manifestTargetRelPath: " + err;
            return res;
        }
        normManifest = op.manifestTargetRelPath;
        std::replace(normManifest.begin(), normManifest.end(), '\\', '/');
        if (!IsAllowedLocalRootTarget(op.kind, normManifest, LocalRootScope::Manifest)) {
            res.error = "Manifest target path outside manifests directory: " + normManifest;
            return res;
        }
        const auto dst = localRoot / WidenUtf8Local(normManifest);
        if (!AssertSafeDestinationChain(localRoot, dst, err)) {
            res.error = err;
            return res;
        }
        manifestDst = dst;
        if (!op.manifestPayloadRelPath.empty()) {
            if (!ValidateSafeRelativePath(op.manifestPayloadRelPath, err)) {
                res.error = "Invalid manifestPayloadRelPath: " + err;
                return res;
            }
            std::string srcRel = op.manifestPayloadRelPath;
            std::replace(srcRel.begin(), srcRel.end(), '\\', '/');
            const auto src = txPayloadDir / WidenUtf8Local(srcRel);
            if (!AssertSafeDestinationChain(txPayloadDir, src, err)) {
                res.error = err;
                return res;
            }
            std::error_code mec;
            if (!std::filesystem::is_regular_file(src, mec) || IsReparsePoint(src)) {
                res.error = "Missing staged manifest file";
                return res;
            }
            manifestSrc = src;
        }
    }

    // Phase 1: Backup all destinations that will be deleted or overwritten.
    const auto backupDir = localRoot / L"Staging" / L"backups" / WidenUtf8Local(op.txId);
    std::error_code ec;
    std::filesystem::remove_all(backupDir, ec);
    std::filesystem::create_directories(backupDir, ec);
    if (ec) {
        res.error = "Cannot create backup directory";
        return res;
    }

    std::vector<BackupRecord> backups;
    size_t backupIndex = 0;
    auto recordAndBackup = [&](const std::filesystem::path& dst, bool isUpdater) -> bool {
        for (const auto& existing : backups) {
            if (existing.destPath == dst) return true;
        }
        BackupRecord rec;
        rec.destPath = dst;
        rec.isUpdaterBinary = isUpdater;
        std::error_code bec;
        if (std::filesystem::exists(dst, bec)) {
            if (IsReparsePoint(dst) || std::filesystem::is_directory(dst, bec)) {
                res.error = "Refusing to overwrite directory or reparse point: " + NarrowUtf8Local(dst.wstring());
                return false;
            }
            rec.existedBefore = true;
            rec.backupPath = backupDir / (std::to_wstring(backupIndex++) + L".bak");
            if (!CopyFileW(dst.c_str(), rec.backupPath.c_str(), FALSE)) {
                res.error = "Failed to back up " + NarrowUtf8Local(dst.wstring());
                return false;
            }
        }
        backups.push_back(std::move(rec));
        return true;
    };

    for (const auto& rem : removes) {
        if (!recordAndBackup(rem.dstPath, false)) {
            std::filesystem::remove_all(backupDir, ec);
            return res;
        }
    }
    for (const auto& w : writes) {
        if (!recordAndBackup(w.dstPath, w.isUpdaterBinary)) {
            std::filesystem::remove_all(backupDir, ec);
            return res;
        }
    }
    if (receiptDst.has_value()) {
        if (!recordAndBackup(*receiptDst, false)) {
            std::filesystem::remove_all(backupDir, ec);
            return res;
        }
    }
    if (manifestDst.has_value()) {
        if (!recordAndBackup(*manifestDst, false)) {
            std::filesystem::remove_all(backupDir, ec);
            return res;
        }
    }

    std::vector<IniPrevState> iniChanges;
    auto rollback = [&]() {
        RollbackTransaction(backups, iniChanges);
        res.rolledBack = true;
        std::error_code rbec;
        std::filesystem::remove_all(backupDir, rbec);
    };

    // Phase 2: Execute removals, file writes, receipt, and INI toggle.
    for (const auto& rem : removes) {
        if (std::filesystem::exists(rem.dstPath, ec)) {
            if (!std::filesystem::remove(rem.dstPath, ec) || ec) {
                res.error = "Failed removing old file: " + NarrowUtf8Local(rem.dstPath.wstring());
                rollback();
                return res;
            }
        }
    }

    for (size_t i = 0; i < writes.size(); ++i) {
        const auto& w = writes[i];
        if (faultInjector && !faultInjector(i, w.dstPath)) {
            res.error = "Injected failure during staged file write";
            rollback();
            return res;
        }
        std::string copyErr;
        if (!CopyFileAtomicReplace(w.srcPath, w.dstPath, w.isUpdaterBinary && mode == ApplyMode::FullOutOfProcess, copyErr)) {
            res.error = copyErr;
            rollback();
            return res;
        }
    }

    if (op.iniPluginEnable.has_value()) {
        const auto configsDir = localRoot / L"Configs";
        std::filesystem::create_directories(configsDir, ec);
        IniPrevState iniPrev;
        iniPrev.iniPath = configsDir / L"gakuloader.ini";
        iniPrev.dllFilename = WidenUtf8Local(op.iniPluginEnable->dllFilename);
        wchar_t prevBuf[256]{};
        static constexpr const wchar_t* kMissingSentinel = L"__GAKU_INI_MISSING__";
        GetPrivateProfileStringW(L"plugins", iniPrev.dllFilename.c_str(),
            kMissingSentinel, prevBuf, static_cast<DWORD>(std::size(prevBuf)), iniPrev.iniPath.c_str());
        if (std::wcscmp(prevBuf, kMissingSentinel) != 0) {
            iniPrev.hadValue = true;
            iniPrev.previousValue = prevBuf;
        }
        if (!WritePrivateProfileStringW(L"plugins", iniPrev.dllFilename.c_str(),
                op.iniPluginEnable->enabled ? L"true" : L"false", iniPrev.iniPath.c_str())) {
            res.error = "Failed updating gakuloader.ini [plugins]";
            rollback();
            return res;
        }
        iniPrev.modified = true;
        iniChanges.push_back(std::move(iniPrev));
    }

    if (!op.iniPluginCleanup.empty()) {
        const auto configsDir = localRoot / L"Configs";
        const auto iniPath = configsDir / L"gakuloader.ini";
        if (std::filesystem::exists(iniPath, ec)) {
            static constexpr const wchar_t* kMissingSentinel = L"__GAKU_INI_MISSING__";
            for (const auto& dll : op.iniPluginCleanup) {
                const std::wstring wideDll = WidenUtf8Local(dll);
                wchar_t prevBuf[256]{};
                GetPrivateProfileStringW(L"plugins", wideDll.c_str(),
                    kMissingSentinel, prevBuf, static_cast<DWORD>(std::size(prevBuf)), iniPath.c_str());
                if (std::wcscmp(prevBuf, kMissingSentinel) == 0) {
                    continue;
                }
                if (!WritePrivateProfileStringW(L"plugins", wideDll.c_str(), nullptr, iniPath.c_str())) {
                    res.error = "Failed cleaning up gakuloader.ini [plugins] entry: " + dll;
                    rollback();
                    return res;
                }
                iniChanges.push_back(IniPrevState{true, iniPath, wideDll, true, prevBuf});
            }
        }
    }

    if (receiptDst.has_value()) {
        if (receiptSrc.has_value()) {
            std::string copyErr;
            if (!CopyFileAtomicReplace(*receiptSrc, *receiptDst, false, copyErr)) {
                res.error = copyErr;
                rollback();
                return res;
            }
        } else if (op.action == "uninstall" && std::filesystem::exists(*receiptDst, ec)) {
            if (!std::filesystem::remove(*receiptDst, ec) || ec) {
                res.error = "Failed removing old receipt: " + NarrowUtf8Local(receiptDst->wstring());
                rollback();
                return res;
            }
        }
    }

    if (manifestDst.has_value()) {
        if (manifestSrc.has_value()) {
            std::string copyErr;
            if (!CopyFileAtomicReplace(*manifestSrc, *manifestDst, false, copyErr)) {
                res.error = copyErr;
                rollback();
                return res;
            }
        } else if (op.action == "uninstall" && std::filesystem::exists(*manifestDst, ec)) {
            if (!std::filesystem::remove(*manifestDst, ec) || ec) {
                res.error = "Failed removing old manifest: " + NarrowUtf8Local(manifestDst->wstring());
                rollback();
                return res;
            }
        }
    }

    // Success: remove backup and payload dir.
    std::filesystem::remove_all(backupDir, ec);
    if (!op.payloadDir.empty()) {
        std::filesystem::remove_all(txPayloadDir, ec);
    }
    (void)rawOp;
    res.succeeded = true;
    return res;
}

} // namespace

bool ValidateSafeRelativePath(std::string_view relPath, std::string& outError) {
    outError.clear();
    if (relPath.empty() || relPath.size() > 512) {
        outError = "Path is empty or too long";
        return false;
    }
    if (relPath.front() == '/' || relPath.front() == '\\') {
        outError = "Path must be relative";
        return false;
    }
    for (char ch : relPath) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 0x20 || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
            ch == '<' || ch == '>' || ch == '|') {
            outError = "Path contains illegal character";
            return false;
        }
    }

    size_t pos = 0;
    while (pos <= relPath.size()) {
        const size_t next = relPath.find_first_of("/\\", pos);
        const std::string_view seg = next == std::string_view::npos
                                         ? relPath.substr(pos)
                                         : relPath.substr(pos, next - pos);
        if (seg.empty() || seg == "." || seg == "..") {
            outError = "Path contains empty or traversal segment";
            return false;
        }
        if (seg.back() == ' ' || seg.back() == '.') {
            outError = "Path segment ends with space or dot";
            return false;
        }
        if (IsReservedWindowsName(seg)) {
            outError = "Path uses reserved Windows device name";
            return false;
        }
        if (next == std::string_view::npos) break;
        pos = next + 1;
    }
    return true;
}

bool HasPendingUpdatesFile(const std::filesystem::path& localRoot) {
    std::error_code ec;
    const auto p = localRoot / L"Staging" / L"pending-updates.json";
    return std::filesystem::is_regular_file(p, ec);
}

bool HasPendingCoreUpdate(const std::filesystem::path& localRoot) {
    const auto p = localRoot / L"Staging" / L"pending-updates.json";
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    try {
        const json doc = json::parse(in);
        if (!doc.is_object() || doc.value("schema", "") != kStagingSchema) return false;
        if (!doc.contains("operations") || !doc["operations"].is_array()) return false;
        for (const auto& item : doc["operations"]) {
            if (!item.is_object()) continue;
            if (item.value("kind", "") == "loader" || item.value("requiresCoreUpdater", false)) {
                return true;
            }
        }
    } catch (...) {
        return false;
    }
    return false;
}

void CleanupOldUpdaterBinary(const std::filesystem::path& localRoot) {
    std::error_code ec;
    const auto oldUpdater = localRoot / L"tools" / L"GakuUpdater.exe.old";
    if (std::filesystem::exists(oldUpdater, ec)) {
        std::filesystem::remove(oldUpdater, ec);
    }
}

bool ApplyPendingUpdates(
    const std::filesystem::path& gameRoot,
    const std::filesystem::path& localRoot,
    ApplyMode mode,
    std::string_view trustedPublicKeyBase64,
    ApplySummary& outSummary,
    std::string& outFatalError,
    const FaultInjector& faultInjector) {
    outSummary = {};
    outFatalError.clear();

    CleanupOldUpdaterBinary(localRoot);

    const auto stagingDir = localRoot / L"Staging";
    const auto pendingPath = stagingDir / L"pending-updates.json";
    std::error_code ec;
    if (!std::filesystem::exists(pendingPath, ec)) {
        return true;
    }

    json doc;
    {
        std::ifstream in(pendingPath, std::ios::binary);
        if (!in) {
            outFatalError = "Cannot open pending-updates.json";
            return false;
        }
        try {
            doc = json::parse(in);
        } catch (const std::exception& e) {
            outFatalError = std::string("Invalid pending-updates.json: ") + e.what();
            return false;
        }
    }

    if (!doc.is_object() || doc.value("schema", "") != kStagingSchema ||
        !doc.contains("operations") || !doc["operations"].is_array()) {
        outFatalError = "Unsupported pending-updates.json schema";
        return false;
    }

    json remainingOps = json::array();
    for (const auto& item : doc["operations"]) {
        StagingOperation op;
        std::string parseErr;
        if (!ParseOperation(item, op, parseErr)) {
            TransactionResult bad;
            bad.txId = item.is_object() ? item.value("txId", "") : "";
            bad.packageId = item.is_object() ? item.value("packageId", "") : "";
            bad.error = parseErr;
            outSummary.failedCount++;
            outSummary.results.push_back(std::move(bad));
            continue;
        }

        bool keepInQueue = false;
        TransactionResult txRes = ExecuteTransaction(
            item, op, gameRoot, localRoot, mode, trustedPublicKeyBase64, faultInjector, keepInQueue);
        if (txRes.deferred) {
            outSummary.deferredCount++;
        } else if (txRes.succeeded) {
            outSummary.appliedCount++;
        } else {
            outSummary.failedCount++;
        }
        if (keepInQueue) {
            remainingOps.push_back(item);
        }
        outSummary.results.push_back(std::move(txRes));
    }

    if (remainingOps.empty()) {
        std::filesystem::remove(pendingPath, ec);
    } else {
        json updatedDoc = doc;
        updatedDoc["operations"] = std::move(remainingOps);
        std::string writeErr;
        if (!WriteTextAtomic(pendingPath, updatedDoc.dump(2) + "\n", writeErr)) {
            outFatalError = writeErr;
            return false;
        }
    }

    json resultDoc;
    resultDoc["schema"] = kResultSchema;
    resultDoc["timestampUtc"] = CurrentUtcIso8601();
    resultDoc["mode"] = (mode == ApplyMode::PreLoadPluginsOnly) ? "pre-load" : "out-of-process";
    resultDoc["appliedCount"] = outSummary.appliedCount;
    resultDoc["failedCount"] = outSummary.failedCount;
    resultDoc["deferredCount"] = outSummary.deferredCount;
    json arr = json::array();
    for (const auto& r : outSummary.results) {
        arr.push_back({
            {"txId", r.txId},
            {"packageId", r.packageId},
            {"action", r.action},
            {"targetVersion", r.targetVersion},
            {"succeeded", r.succeeded},
            {"deferred", r.deferred},
            {"rolledBack", r.rolledBack},
            {"error", r.error}
        });
    }
    resultDoc["results"] = std::move(arr);
    std::string resultWriteErr;
    if (!WriteTextAtomic(stagingDir / L"last-apply-result.json", resultDoc.dump(2) + "\n", resultWriteErr)) {
        outFatalError = resultWriteErr;
        return false;
    }

    return outSummary.failedCount == 0;
}

} // namespace GakuLoader::UpdateStaging
