// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#include "UpdateCrypto.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <vector>

namespace GakuLoader::UpdateCrypto {
namespace {

bool ComputeHashCng(LPCWSTR algorithmId, const uint8_t* data, size_t size, uint8_t* out, size_t outSize) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, algorithmId, nullptr, 0) != 0) return false;

    bool ok = false;
    DWORD objLen = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
            sizeof(objLen), &cbData, 0) == 0 && objLen > 0) {
        std::vector<uint8_t> hashObj(objLen);
        if (BCryptCreateHash(alg, &hash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
            bool fed = true;
            size_t offset = 0;
            while (offset < size) {
                const ULONG chunk = static_cast<ULONG>((std::min<size_t>)(size - offset, 1u << 24));
                if (BCryptHashData(hash, const_cast<PUCHAR>(data + offset), chunk, 0) != 0) {
                    fed = false;
                    break;
                }
                offset += chunk;
            }
            if (fed && BCryptFinishHash(hash, out, static_cast<ULONG>(outSize), 0) == 0) {
                ok = true;
            }
            BCryptDestroyHash(hash);
        }
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool IsHex64LowerOrUpper(std::string_view s, std::string& outLower) {
    if (s.size() != 64) return false;
    outLower.resize(64);
    for (size_t i = 0; i < 64; ++i) {
        const unsigned char ch = static_cast<unsigned char>(s[i]);
        if (!std::isxdigit(ch)) return false;
        outLower[i] = static_cast<char>(std::tolower(ch));
    }
    return true;
}

} // namespace

bool ComputeSha256(const uint8_t* data, size_t size, std::array<uint8_t, 32>& outHash) {
    if (!data && size > 0) return false;
    static constexpr uint8_t kEmpty = 0;
    return ComputeHashCng(BCRYPT_SHA256_ALGORITHM, data ? data : &kEmpty, size, outHash.data(), outHash.size());
}

std::string HexEncodeLower(const uint8_t* data, size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out[2 * i] = kHex[(data[i] >> 4) & 0x0f];
        out[2 * i + 1] = kHex[data[i] & 0x0f];
    }
    return out;
}

std::string ComputeSha256Hex(const uint8_t* data, size_t size) {
    std::array<uint8_t, 32> digest{};
    if (!ComputeSha256(data, size, digest)) return {};
    return HexEncodeLower(digest.data(), digest.size());
}

bool ComputeFileSha256Hex(
    const std::filesystem::path& filePath,
    std::string& outHexLower,
    std::string& outError) {
    outHexLower.clear();
    outError.clear();
    const HANDLE file = CreateFileW(filePath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        outError = "Cannot open file for SHA-256 (Win32=" + std::to_string(GetLastError()) + ")";
        return false;
    }

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        DWORD objLen = 0;
        DWORD cbData = 0;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                sizeof(objLen), &cbData, 0) == 0 && objLen > 0) {
            std::vector<uint8_t> hashObj(objLen);
            if (BCryptCreateHash(alg, &hash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
                std::vector<uint8_t> buf(64 * 1024);
                bool readOk = true;
                for (;;) {
                    DWORD readBytes = 0;
                    if (!ReadFile(file, buf.data(), static_cast<DWORD>(buf.size()), &readBytes, nullptr)) {
                        outError = "ReadFile failed (Win32=" + std::to_string(GetLastError()) + ")";
                        readOk = false;
                        break;
                    }
                    if (readBytes == 0) break;
                    if (BCryptHashData(hash, buf.data(), readBytes, 0) != 0) {
                        outError = "BCryptHashData failed";
                        readOk = false;
                        break;
                    }
                }
                std::array<uint8_t, 32> digest{};
                if (readOk && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0) {
                    outHexLower = HexEncodeLower(digest.data(), digest.size());
                    ok = true;
                }
                BCryptDestroyHash(hash);
            } else {
                outError = "BCryptCreateHash failed";
            }
        } else {
            outError = "BCryptGetProperty failed";
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    } else {
        outError = "BCryptOpenAlgorithmProvider failed";
    }
    CloseHandle(file);
    return ok;
}

bool ParseSha256Sums(
    std::string_view sumsText,
    std::unordered_map<std::string, std::string>& outFileSha256Lower,
    std::string& outError) {
    outFileSha256Lower.clear();
    outError.clear();
    if (sumsText.empty()) {
        outError = "SHA256SUMS text is empty";
        return false;
    }

    std::istringstream iss{std::string(sumsText)};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto firstNonWs = line.find_first_not_of(" \t");
        if (firstNonWs == std::string::npos) continue;
        const auto firstWs = line.find_first_of(" \t", firstNonWs);
        if (firstWs == std::string::npos) continue;
        const std::string_view hexView(line.data() + firstNonWs, firstWs - firstNonWs);
        std::string hexLower;
        if (!IsHex64LowerOrUpper(hexView, hexLower)) continue;

        const auto fileStart = line.find_first_not_of(" \t", firstWs);
        if (fileStart == std::string::npos) continue;
        std::string name = line.substr(fileStart);
        if (!name.empty() && name.front() == '*') name.erase(name.begin());
        if (name.empty()) continue;
        std::replace(name.begin(), name.end(), '\\', '/');
        outFileSha256Lower[std::move(name)] = std::move(hexLower);
    }

    if (outFileSha256Lower.empty()) {
        outError = "SHA256SUMS contains no valid entries";
        return false;
    }
    return true;
}

} // namespace GakuLoader::UpdateCrypto
