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

namespace GakuLoader::UpdateCrypto {

bool ComputeSha256(const uint8_t* data, size_t size, std::array<uint8_t, 32>& outHash);

std::string HexEncodeLower(const uint8_t* data, size_t size);
std::string ComputeSha256Hex(const uint8_t* data, size_t size);
bool ComputeFileSha256Hex(
    const std::filesystem::path& filePath,
    std::string& outHexLower,
    std::string& outError);

// Parses "<64-hex> [*]<relative-or-name>" lines from SHA256SUMS.txt.
// SHA-256 provides payload integrity checking against the download source;
// distribution authenticity relies on HTTPS and the release platform/maintainer account.
bool ParseSha256Sums(
    std::string_view sumsText,
    std::unordered_map<std::string, std::string>& outFileSha256Lower,
    std::string& outError);

} // namespace GakuLoader::UpdateCrypto
