// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace GakuLoader::UpdateStaging {

inline constexpr const char* kStagingSchema = "gakuloader-staging/1";
inline constexpr const char* kResultSchema = "gakuloader-staging-result/1";

enum class ApplyMode {
    PreLoadPluginsOnly = 0,
    FullOutOfProcess = 1,
};

struct StagedFileOp {
    std::string targetRoot;          // "plugins" | "game-root" | "local-root"
    std::string relativeTargetPath;  // relative to targetRoot
    std::string payloadRelativePath; // optional override relative to payload dir
    std::string sha256;              // 64-hex lowercase/uppercase
};

struct StagedRemoveOp {
    std::string targetRoot;
    std::string relativeTargetPath;
};

struct StagedSignature {
    std::string domainPrefix;
    std::string version;
    std::string sumsText;
    std::string sigBase64;
};

struct IniPluginEnableOp {
    std::string dllFilename;
    bool enabled{true};
};

struct StagingOperation {
    std::string txId;
    std::string packageId;
    std::string kind;                // "plugin" | "system-plugin" | "component" | "loader"
    std::string action;              // "install" | "update" | "uninstall"
    std::string targetVersion;
    std::string payloadDir;          // relative under Staging/payloads/
    bool requiresCoreUpdater{false};
    bool verifyOfficialSignature{false};
    std::vector<StagedFileOp> files;
    std::vector<StagedRemoveOp> removeFiles;
    std::string receiptTargetRelPath;   // e.g. "PluginData/gaku.market/receipts/<id>.json"
    std::string receiptPayloadRelPath;  // empty on uninstall -> removes receiptTargetRelPath
    std::string manifestTargetRelPath;  // e.g. "PluginData/gaku.market/manifests/<id>.json"
    std::string manifestPayloadRelPath; // empty on uninstall -> removes manifestTargetRelPath
    std::optional<IniPluginEnableOp> iniPluginEnable;
    std::vector<std::string> iniPluginCleanup; // plain .dll filenames to remove from [plugins]
    std::optional<StagedSignature> signature;
};

struct TransactionResult {
    std::string txId;
    std::string packageId;
    std::string action;
    std::string targetVersion;
    bool succeeded{false};
    bool deferred{false};
    bool rolledBack{false};
    std::string error;
};

struct ApplySummary {
    size_t appliedCount{0};
    size_t failedCount{0};
    size_t deferredCount{0};
    std::vector<TransactionResult> results;
};

// Optional fault-injection callback for deterministic rollback tests.
// Invoked before writing file index `fileIndex` (0-based); returning false aborts the tx.
using FaultInjector = std::function<bool(size_t fileIndex, const std::filesystem::path& targetPath)>;

bool ValidateSafeRelativePath(std::string_view relPath, std::string& outError);

bool HasPendingUpdatesFile(const std::filesystem::path& localRoot);
bool HasPendingCoreUpdate(const std::filesystem::path& localRoot);

void CleanupOldUpdaterBinary(const std::filesystem::path& localRoot);

bool ApplyPendingUpdates(
    const std::filesystem::path& gameRoot,
    const std::filesystem::path& localRoot,
    ApplyMode mode,
    std::string_view trustedPublicKeyBase64,
    ApplySummary& outSummary,
    std::string& outFatalError,
    const FaultInjector& faultInjector = {});

} // namespace GakuLoader::UpdateStaging
