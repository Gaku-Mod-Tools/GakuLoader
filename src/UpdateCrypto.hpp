// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace GakuLoader::UpdateCrypto {

// Embedded Ed25519 public key (raw 32 bytes, Base64) used to verify official
// GakuLoader and system-plugin release SHA256SUMS.sig signatures.
// Replace this constant when rotating the official release signing key in CI.
inline constexpr const char* kOfficialReleasePublicKeyBase64 =
    "NbiL01bQ9zjJsiCPZ2e1yToLGgnx/IhetcalK8yeOPQ=";

inline constexpr const char* kLoaderReleaseDomainPrefix = "gakuloader release";

bool ComputeSha256(const uint8_t* data, size_t size, std::array<uint8_t, 32>& outHash);
bool ComputeSha512(const uint8_t* data, size_t size, std::array<uint8_t, 64>& outHash);

std::string HexEncodeLower(const uint8_t* data, size_t size);
std::string ComputeSha256Hex(const uint8_t* data, size_t size);
bool ComputeFileSha256Hex(
    const std::filesystem::path& filePath,
    std::string& outHexLower,
    std::string& outError);

bool DecodeBase64(std::string_view encoded, std::vector<uint8_t>& outBytes);

// Strict RFC 8032 Ed25519 verification (canonical R, A, S < L, cofactor-8 equation).
bool VerifyEd25519(
    const uint8_t publicKey[32],
    const uint8_t* message,
    size_t messageLen,
    const uint8_t signature[64]);

struct SignedSumsResult {
    std::unordered_map<std::string, std::string> fileSha256Lower;
};

// Verifies "<domainPrefix> <version>\n<sumsText>" against sigBase64 using
// publicKeyBase64 and parses "<64-hex> [*]<relative-or-name>" lines.
bool VerifySignedSums(
    std::string_view publicKeyBase64,
    std::string_view domainPrefix,
    std::string_view version,
    std::string_view sumsText,
    std::string_view sigBase64,
    SignedSumsResult& outResult,
    std::string& outError);

} // namespace GakuLoader::UpdateCrypto
