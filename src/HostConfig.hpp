// SPDX-License-Identifier: GPL-3.0-only
//
// GakuLoader is licensed under GNU GPL version 3.
// Additional permission for independent plugins is provided under
// the GakuLoader Plugin Exception.
//
// See LICENSE and LICENSES/GakuLoader-Plugin-Exception.txt.

#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace GakuLoader {
// Unknown/missing values retain the caller's default. In particular, a typo
// cannot silently disable a plugin whose default is enabled.
inline bool ParseConfigFlag(const wchar_t* input, bool fallback) {
    if (!input) return fallback;
    std::wstring value(input);
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return fallback;
    const auto last = value.find_last_not_of(L" \t\r\n");
    value = value.substr(first, last - first + 1);
    if (lstrcmpiW(value.c_str(), L"true") == 0 || value == L"1" || lstrcmpiW(value.c_str(), L"yes") == 0) return true;
    if (lstrcmpiW(value.c_str(), L"false") == 0 || value == L"0" || lstrcmpiW(value.c_str(), L"no") == 0) return false;
    return fallback;
}
namespace HostConfigDetail {
struct Handle {
    HANDLE value;
    ~Handle() { if (Valid()) CloseHandle(value); }
    bool Valid() const { return value && value != INVALID_HANDLE_VALUE; }
};

inline bool Equal(std::wstring_view left, std::wstring_view right) {
    return left.size() == right.size() && (left.empty() ||
        CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
            right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL);
}

inline std::wstring_view Trim(std::wstring_view value) {
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == value.npos) return {};
    return value.substr(first, value.find_last_not_of(L" \t\r\n") - first + 1);
}

struct IniLine {
    std::wstring_view raw;
    std::wstring_view section;
    std::wstring_view key;
    std::wstring_view value;
    bool header{};
};

inline IniLine NextLine(std::wstring_view& text) {
    const auto end = text.find_first_of(L"\r\n");
    const size_t breakSize = end != text.npos && text[end] == L'\r' &&
        end + 1 < text.size() && text[end + 1] == L'\n' ? 2 : 1;
    IniLine line{};
    line.raw = end == text.npos ? text : text.substr(0, end + breakSize);
    text.remove_prefix(line.raw.size());
    const auto content = Trim(line.raw);
    if (content.empty() || content.front() == L';') return line;
    if (content.front() == L'[') {
        const auto close = content.find(L']', 1);
        if (close != content.npos) {
            line.header = true;
            line.section = Trim(content.substr(1, close - 1));
        }
        return line;
    }
    const auto equal = content.find(L'=');
    if (equal != content.npos) {
        line.key = Trim(content.substr(0, equal));
        line.value = Trim(content.substr(equal + 1));
        if (line.value.size() >= 2 && line.value.front() == line.value.back() &&
            (line.value.front() == L'\'' || line.value.front() == L'"')) {
            line.value = line.value.substr(1, line.value.size() - 2);
        }
    }
    return line;
}

struct IniDocument {
    std::string bytes;
    std::wstring text;
    bool exists{};
    bool utf8Bom{};
};

inline bool ReadDocument(const std::filesystem::path& config, IniDocument& doc) {
    const Handle file{CreateFileW(config.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)};
    if (!file.Valid()) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    doc.exists = true;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart < 0 || size.QuadPart > INT_MAX) return false;
    if (size.QuadPart == 0) return true;
    doc.bytes.resize(static_cast<size_t>(size.QuadPart));
    DWORD read{};
    if (!ReadFile(file.value, doc.bytes.data(), static_cast<DWORD>(doc.bytes.size()), &read, nullptr) ||
        read != doc.bytes.size()) return false;

    std::string_view data = doc.bytes;
    if (data.starts_with("\xFF\xFE")) {
        data.remove_prefix(2);
        if (data.size() % sizeof(wchar_t) != 0) return false;
        doc.text.resize(data.size() / sizeof(wchar_t));
        std::memcpy(doc.text.data(), data.data(), data.size());
        return true;
    }
    doc.utf8Bom = data.starts_with("\xEF\xBB\xBF");
    if (doc.utf8Bom) data.remove_prefix(3);
    if (data.empty()) return true;
    const auto chars = static_cast<int>(data.size());
    const UINT codePage = doc.utf8Bom ? CP_UTF8 : CP_ACP;
    const DWORD flags = doc.utf8Bom ? MB_ERR_INVALID_CHARS : 0;
    const int length = MultiByteToWideChar(codePage, flags, data.data(), chars, nullptr, 0);
    if (length <= 0) return false;
    doc.text.resize(length);
    return MultiByteToWideChar(codePage, flags, data.data(), chars, doc.text.data(), length) == length;
}

// The old Win32 calls appended an [appearance] section when the first header
// had a UTF-8 BOM. A later section overrides keys from earlier sections.
// The first key in each section still wins, as in the Win32 profile reader.
inline bool MergeAppearance(std::wstring_view text, std::wstring& merged) {
    size_t insertAt = text.npos;
    size_t sections = 0;
    bool appearance = false;
    struct AppearanceLine { IniLine line; size_t section; };
    std::vector<AppearanceLine> appearanceLines;
    while (!text.empty()) {
        const auto line = NextLine(text);
        if (line.header) {
            appearance = Equal(line.section, L"appearance");
            if (appearance) {
                if (++sections == 1) {
                    merged.append(line.raw);
                    insertAt = merged.size();
                }
                continue;
            }
        }
        if (appearance) appearanceLines.push_back({line, sections});
        else merged.append(line.raw);
    }

    if (sections < 2) return false;
    std::wstring body;
    for (size_t i = 0; i < appearanceLines.size(); ++i) {
        const auto& [line, section] = appearanceLines[i];
        bool overwritten = false;
        for (size_t j = 0; !line.key.empty() && j < appearanceLines.size(); ++j) {
            const auto& [other, otherSection] = appearanceLines[j];
            if ((otherSection > section || (otherSection == section && j < i)) && Equal(line.key, other.key)) {
                overwritten = true;
                break;
            }
        }
        if (overwritten) continue;
        body.append(line.raw);
        if (!line.raw.ends_with(L'\n') && !line.raw.ends_with(L'\r') &&
            (i + 1 < appearanceLines.size() || insertAt < merged.size()))
            body.append(L"\r\n");
    }
    merged.insert(insertAt, body);
    return true;
}

struct TempConfig {
    std::filesystem::path path;
    bool created{};
    ~TempConfig() { if (created) DeleteFileW(path.c_str()); }
};

inline bool WriteTempConfig(TempConfig& temp, std::string_view bytes) {
    if (bytes.size() > MAXDWORD) return false;
    const Handle file{CreateFileW(temp.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (!file.Valid()) return false;
    temp.created = true;
    DWORD written{};
    return bytes.empty() || (WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)
        && written == bytes.size());
}

struct ConfigLock {
    // Also serializes the updater and loader on the same Windows session.
    Handle mutex{CreateMutexW(nullptr, FALSE, L"Local\\GakuLoader.HostConfig")};
    bool locked{};
    ConfigLock() {
        if (!mutex.Valid()) return;
        const DWORD result = WaitForSingleObject(mutex.value, INFINITE);
        locked = result == WAIT_OBJECT_0 || result == WAIT_ABANDONED;
    }
    ~ConfigLock() { if (locked) ReleaseMutex(mutex.value); }
};
}

template<size_t Count>
inline std::array<std::wstring, Count> ReadConfigValues(const std::filesystem::path& config, const wchar_t* section,
    const std::array<const wchar_t*, Count>& keys, std::array<std::wstring, Count> result = {}) {
    if (config.empty() || !section) return result;
    const HostConfigDetail::ConfigLock lock;
    HostConfigDetail::IniDocument doc;
    if (!lock.locked || !HostConfigDetail::ReadDocument(config, doc)) return result;
    const bool appearance = HostConfigDetail::Equal(section, L"appearance");
    if (!doc.utf8Bom && !appearance) {
        for (size_t i = 0; i < Count; ++i) {
            if (!keys[i]) continue;
            wchar_t value[1024]{};
            GetPrivateProfileStringW(section, keys[i], result[i].c_str(), value, 1024, config.c_str());
            result[i] = value;
        }
        return result;
    }
    bool inSection = false;
    std::array<bool, Count> found{};
    std::wstring_view text = doc.text;
    while (!text.empty()) {
        const auto line = HostConfigDetail::NextLine(text);
        if (line.header) {
            if (inSection && !appearance) break;
            inSection = HostConfigDetail::Equal(section, line.section);
            found.fill(false);
        }
        if (!inSection || line.key.empty()) continue;
        for (size_t i = 0; i < Count; ++i) {
            if (!found[i] && keys[i] && HostConfigDetail::Equal(line.key, keys[i])) {
                result[i] = line.value;
                found[i] = true;
            }
        }
    }
    return result;
}

inline std::wstring ReadConfigValue(const std::filesystem::path& config, const wchar_t* section, const wchar_t* key,
    const wchar_t* fallback = L"") {
    return ReadConfigValues(config, section, std::array{key}, std::array{std::wstring(fallback)})[0];
}

inline bool ReadConfigFlag(const std::filesystem::path& config, const wchar_t* section,
    const wchar_t* key, bool fallback) {
    return ParseConfigFlag(ReadConfigValue(config, section, key).c_str(), fallback);
}

struct ConfigValue {
    const wchar_t* key;
    const wchar_t* value;
};

inline bool WriteConfigValues(const std::filesystem::path& config, const wchar_t* section,
    std::initializer_list<ConfigValue> values) {
    if (config.empty() || !section || values.size() == 0) return false;
    using namespace HostConfigDetail;
    const ConfigLock lock;
    if (!lock.locked) return false;
    IniDocument doc;
    if (!ReadDocument(config, doc)) return false;
    std::wstring merged;
    const bool repaired = MergeAppearance(doc.text, merged);
    std::string updatedBytes;
    std::string_view bytes = doc.bytes;
    if (repaired || doc.utf8Bom) {
        // Windows profile APIs handle Unicode INIs as UTF-16 LE. Preserve all
        // existing Unicode text when migrating a UTF-8 BOM file.
        const auto& text = repaired ? merged : doc.text;
        updatedBytes = "\xFF\xFE";
        updatedBytes.append(reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
        bytes = updatedBytes;
    }

    std::error_code ec;
    auto tempPath = std::filesystem::absolute(config, ec);
    if (ec) return false;
    static std::atomic_uint32_t nextTemp{};
    tempPath += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64()) +
        L"." + std::to_wstring(nextTemp++) + L".tmp";
    TempConfig temp{tempPath};
    if (!WriteTempConfig(temp, bytes)) return false;

    for (const auto& entry : values) {
        if (!entry.key || !WritePrivateProfileStringW(section, entry.key, entry.value, temp.path.c_str())) return false;
    }
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, temp.path.c_str());
    {
        const Handle updated{CreateFileW(temp.path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
        if (!updated.Valid() || !FlushFileBuffers(updated.value)) return false;
    }
    // Editors outside the loader do not take ConfigLock. If their edit is
    // visible before replacement, fail so the caller can retry from that edit.
    IniDocument beforeReplace;
    if (!ReadDocument(config, beforeReplace) || beforeReplace.exists != doc.exists || beforeReplace.bytes != doc.bytes)
        return false;
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (doc.exists ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!MoveFileExW(temp.path.c_str(), config.c_str(), flags)) return false;
    temp.created = false;
    return true;
}

inline bool WriteConfigValue(const std::filesystem::path& config, const wchar_t* section,
    const wchar_t* key, const wchar_t* value) {
    return WriteConfigValues(config, section, {{key, value}});
}
}
