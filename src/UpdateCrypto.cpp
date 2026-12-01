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
#include <cstring>
#include <fstream>
#include <sstream>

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

// --- RFC 8032 Ed25519 Verification (TweetNaCl 16-bit limb GF(2^255 - 19)) ----

using gf = int64_t[16];

constexpr gf kGfZero = {0};
constexpr gf kGfOne = {1};
constexpr gf kD = {
    0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070,
    0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203
};
constexpr gf kD2 = {
    0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0,
    0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406
};
constexpr gf kSqrtMinus1 = {
    0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43,
    0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83
};
constexpr gf kBaseX = {
    0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c,
    0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169
};
constexpr gf kBaseY = {
    0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
    0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666
};

// Ed25519 subgroup order L in little-endian bytes:
// 2^252 + 27742317777372353535851937790883648493
constexpr uint8_t kOrderL[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10
};

void GfCopy(gf o, const gf a) {
    for (int i = 0; i < 16; ++i) o[i] = a[i];
}

void GfAdd(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

void GfSub(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

void GfCarry(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        const int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

void GfMul(gf o, const gf a, const gf b) {
    int64_t t[31]{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    GfCarry(o);
    GfCarry(o);
}

void GfSq(gf o, const gf a) {
    GfMul(o, a, a);
}

void GfSel(gf p, gf q, int b) {
    const int64_t c = ~(b - 1);
    for (int i = 0; i < 16; ++i) {
        const int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

void GfPack(uint8_t o[32], const gf n) {
    gf m{}, t{};
    GfCopy(t, n);
    GfCarry(t);
    GfCarry(t);
    GfCarry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        const int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        GfSel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        o[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xff);
    }
}

bool GfUnpackCanonicalY(gf o, const uint8_t n[32]) {
    // Reject y >= 2^255 - 19 (ignoring sign bit 255).
    const uint8_t top = n[31] & 0x7fu;
    if (top == 0x7fu) {
        bool allFF = true;
        for (int i = 1; i < 31; ++i) {
            if (n[i] != 0xffu) {
                allFF = false;
                break;
            }
        }
        if (allFF && n[0] >= 0xedu) return false;
    }
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<int64_t>(n[2 * i]) + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
    return true;
}

bool GfNeq(const gf a, const gf b) {
    uint8_t c[32]{}, d[32]{};
    GfPack(c, a);
    GfPack(d, b);
    uint8_t diff = 0;
    for (int i = 0; i < 32; ++i) diff |= static_cast<uint8_t>(c[i] ^ d[i]);
    return diff != 0;
}

void GfPow2523(gf o, const gf i) {
    gf c{};
    GfCopy(c, i);
    for (int a = 250; a >= 0; --a) {
        GfSq(c, c);
        if (a != 1) GfMul(c, c, i);
    }
    GfCopy(o, c);
}

struct ExtPoint {
    gf x;
    gf y;
    gf z;
    gf t;
};

ExtPoint PointIdentity() {
    ExtPoint p{};
    GfCopy(p.x, kGfZero);
    GfCopy(p.y, kGfOne);
    GfCopy(p.z, kGfOne);
    GfCopy(p.t, kGfZero);
    return p;
}

void PointAdd(ExtPoint& out, const ExtPoint& p, const ExtPoint& q) {
    gf a{}, b{}, c{}, d{}, e{}, f{}, g{}, h{}, tmp{};
    GfSub(a, p.y, p.x);
    GfSub(tmp, q.y, q.x);
    GfMul(a, a, tmp);

    GfAdd(b, p.y, p.x);
    GfAdd(tmp, q.y, q.x);
    GfMul(b, b, tmp);

    GfMul(c, p.t, q.t);
    GfMul(c, c, kD2);

    GfMul(d, p.z, q.z);
    GfAdd(d, d, d);

    GfSub(e, b, a);
    GfSub(f, d, c);
    GfAdd(g, d, c);
    GfAdd(h, b, a);

    GfMul(out.x, e, f);
    GfMul(out.y, g, h);
    GfMul(out.t, e, h);
    GfMul(out.z, f, g);
}

bool PointDecode(ExtPoint& out, const uint8_t encoded[32]) {
    gf y{}, y2{}, u{}, v{}, v3{}, v7{}, x{}, vx2{};
    if (!GfUnpackCanonicalY(y, encoded)) return false;

    GfSq(y2, y);
    GfSub(u, y2, kGfOne);        // u = y^2 - 1
    GfMul(v, y2, kD);
    GfAdd(v, v, kGfOne);         // v = d*y^2 + 1

    GfSq(v3, v);
    GfMul(v3, v3, v);            // v^3
    GfSq(v7, v3);
    GfMul(v7, v7, v);            // v^7

    GfMul(x, u, v7);
    GfPow2523(x, x);             // (u * v^7)^((p-5)/8)
    GfMul(x, x, u);
    GfMul(x, x, v3);             // x = u * v^3 * (u * v^7)^((p-5)/8)

    GfSq(vx2, x);
    GfMul(vx2, vx2, v);
    if (GfNeq(vx2, u)) {
        GfMul(x, x, kSqrtMinus1);
        GfSq(vx2, x);
        GfMul(vx2, vx2, v);
        if (GfNeq(vx2, u)) return false;
    }

    uint8_t xBytes[32]{};
    GfPack(xBytes, x);
    bool xIsZero = true;
    for (uint8_t byte : xBytes) {
        if (byte != 0) {
            xIsZero = false;
            break;
        }
    }
    const int sign = (encoded[31] >> 7) & 1;
    if (xIsZero && sign == 1) return false;
    if ((xBytes[0] & 1) != sign) {
        GfSub(x, kGfZero, x);
    }

    GfCopy(out.x, x);
    GfCopy(out.y, y);
    GfCopy(out.z, kGfOne);
    GfMul(out.t, x, y);
    return true;
}

bool PointEqual(const ExtPoint& a, const ExtPoint& b) {
    gf x1z2{}, x2z1{}, y1z2{}, y2z1{};
    GfMul(x1z2, a.x, b.z);
    GfMul(x2z1, b.x, a.z);
    if (GfNeq(x1z2, x2z1)) return false;
    GfMul(y1z2, a.y, b.z);
    GfMul(y2z1, b.y, a.z);
    return !GfNeq(y1z2, y2z1);
}

void ScalarMul(ExtPoint& out, const ExtPoint& base, const uint8_t scalar[32]) {
    ExtPoint acc = PointIdentity();
    for (int bit = 255; bit >= 0; --bit) {
        PointAdd(acc, acc, acc);
        if ((scalar[bit >> 3] >> (bit & 7)) & 1) {
            PointAdd(acc, acc, base);
        }
    }
    out = acc;
}

bool LessThanOrderL(const uint8_t s[32]) {
    for (int i = 31; i >= 0; --i) {
        if (s[i] < kOrderL[i]) return true;
        if (s[i] > kOrderL[i]) return false;
    }
    return false; // Equal to L -> invalid
}

void ReduceModOrderL(const uint8_t hash64[64], uint8_t out32[32]) {
    // 33-byte accumulator for shift-and-subtract mod L across 512 bits.
    uint8_t rem[33]{};
    auto geL = [&]() -> bool {
        if (rem[32] != 0) return true;
        for (int i = 31; i >= 0; --i) {
            if (rem[i] > kOrderL[i]) return true;
            if (rem[i] < kOrderL[i]) return false;
        }
        return true;
    };
    auto subL = [&]() {
        uint16_t borrow = 0;
        for (int i = 0; i < 32; ++i) {
            const int diff = static_cast<int>(rem[i]) - static_cast<int>(kOrderL[i]) - static_cast<int>(borrow);
            if (diff < 0) {
                rem[i] = static_cast<uint8_t>(diff + 256);
                borrow = 1;
            } else {
                rem[i] = static_cast<uint8_t>(diff);
                borrow = 0;
            }
        }
        rem[32] = static_cast<uint8_t>(static_cast<int>(rem[32]) - static_cast<int>(borrow));
    };

    for (int bit = 511; bit >= 0; --bit) {
        uint8_t carry = static_cast<uint8_t>((hash64[bit >> 3] >> (bit & 7)) & 1u);
        for (int i = 0; i < 33; ++i) {
            const uint8_t nextCarry = static_cast<uint8_t>((rem[i] >> 7) & 1u);
            rem[i] = static_cast<uint8_t>((rem[i] << 1) | carry);
            carry = nextCarry;
        }
        if (geL()) subL();
    }
    std::memcpy(out32, rem, 32);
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

bool ComputeSha512(const uint8_t* data, size_t size, std::array<uint8_t, 64>& outHash) {
    if (!data && size > 0) return false;
    static constexpr uint8_t kEmpty = 0;
    return ComputeHashCng(BCRYPT_SHA512_ALGORITHM, data ? data : &kEmpty, size, outHash.data(), outHash.size());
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

bool DecodeBase64(std::string_view encoded, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    std::string clean;
    clean.reserve(encoded.size());
    for (char ch : encoded) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
        clean.push_back(ch);
    }
    if (clean.empty()) return true;
    if (clean.size() % 4 != 0) return false;

    auto decodeChar = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };

    outBytes.reserve((clean.size() / 4) * 3);
    for (size_t i = 0; i < clean.size(); i += 4) {
        const char c0 = clean[i];
        const char c1 = clean[i + 1];
        const char c2 = clean[i + 2];
        const char c3 = clean[i + 3];
        const int v0 = decodeChar(c0);
        const int v1 = decodeChar(c1);
        if (v0 < 0 || v1 < 0) return false;
        const bool pad2 = (c2 == '=');
        const bool pad3 = (c3 == '=');
        if (pad2 && !pad3) return false;
        if ((pad2 || pad3) && (i + 4 != clean.size())) return false;

        const int v2 = pad2 ? 0 : decodeChar(c2);
        const int v3 = pad3 ? 0 : decodeChar(c3);
        if (v2 < 0 || v3 < 0) return false;

        const uint32_t triple = (static_cast<uint32_t>(v0) << 18) |
                                (static_cast<uint32_t>(v1) << 12) |
                                (static_cast<uint32_t>(v2) << 6) |
                                static_cast<uint32_t>(v3);
        outBytes.push_back(static_cast<uint8_t>((triple >> 16) & 0xff));
        if (!pad2) outBytes.push_back(static_cast<uint8_t>((triple >> 8) & 0xff));
        if (!pad3) outBytes.push_back(static_cast<uint8_t>(triple & 0xff));
    }
    return true;
}

bool VerifyEd25519(
    const uint8_t publicKey[32],
    const uint8_t* message,
    size_t messageLen,
    const uint8_t signature[64]) {
    if (!publicKey || !signature || (!message && messageLen > 0)) return false;

    const uint8_t* rBytes = signature;
    const uint8_t* sBytes = signature + 32;
    if (!LessThanOrderL(sBytes)) return false;

    ExtPoint A{};
    if (!PointDecode(A, publicKey)) return false;

    ExtPoint R{};
    if (!PointDecode(R, rBytes)) return false;

    std::vector<uint8_t> digestInput;
    digestInput.reserve(64 + messageLen);
    digestInput.insert(digestInput.end(), rBytes, rBytes + 32);
    digestInput.insert(digestInput.end(), publicKey, publicKey + 32);
    if (messageLen > 0) {
        digestInput.insert(digestInput.end(), message, message + messageLen);
    }

    std::array<uint8_t, 64> hram{};
    if (!ComputeSha512(digestInput.data(), digestInput.size(), hram)) return false;

    uint8_t kScalar[32]{};
    ReduceModOrderL(hram.data(), kScalar);

    ExtPoint B{};
    GfCopy(B.x, kBaseX);
    GfCopy(B.y, kBaseY);
    GfCopy(B.z, kGfOne);
    GfMul(B.t, kBaseX, kBaseY);

    ExtPoint lhs{};
    ScalarMul(lhs, B, sBytes);

    ExtPoint kA{};
    ScalarMul(kA, A, kScalar);
    ExtPoint rhs{};
    PointAdd(rhs, R, kA);

    // Cofactor-8 group equation: [8][S]B == [8](R + [k]A)
    for (int i = 0; i < 3; ++i) {
        PointAdd(lhs, lhs, lhs);
        PointAdd(rhs, rhs, rhs);
    }
    return PointEqual(lhs, rhs);
}

bool VerifySignedSums(
    std::string_view publicKeyBase64,
    std::string_view domainPrefix,
    std::string_view version,
    std::string_view sumsText,
    std::string_view sigBase64,
    SignedSumsResult& outResult,
    std::string& outError) {
    outResult.fileSha256Lower.clear();
    outError.clear();

    if (domainPrefix.empty() || version.empty() || sumsText.empty()) {
        outError = "Signed release metadata is incomplete";
        return false;
    }

    std::vector<uint8_t> pubKeyBytes;
    if (!DecodeBase64(publicKeyBase64, pubKeyBytes) || pubKeyBytes.size() != 32) {
        outError = "Invalid Ed25519 public key";
        return false;
    }
    std::vector<uint8_t> sigBytes;
    if (!DecodeBase64(sigBase64, sigBytes) || sigBytes.size() != 64) {
        outError = "Invalid Ed25519 signature";
        return false;
    }

    std::string signedMessage;
    signedMessage.reserve(domainPrefix.size() + 1 + version.size() + 1 + sumsText.size());
    signedMessage.append(domainPrefix);
    signedMessage.push_back(' ');
    signedMessage.append(version);
    signedMessage.push_back('\n');
    signedMessage.append(sumsText);

    if (!VerifyEd25519(
            pubKeyBytes.data(),
            reinterpret_cast<const uint8_t*>(signedMessage.data()),
            signedMessage.size(),
            sigBytes.data())) {
        outError = "Ed25519 signature verification failed";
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
        outResult.fileSha256Lower[std::move(name)] = std::move(hexLower);
    }

    if (outResult.fileSha256Lower.empty()) {
        outError = "Signed SHA256SUMS contains no valid entries";
        return false;
    }
    return true;
}

} // namespace GakuLoader::UpdateCrypto
