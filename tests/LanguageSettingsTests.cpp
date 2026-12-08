#include "LanguageSettings.hpp"
#include "ManagerStrings.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>

namespace {
void CheckValue(uint32_t expected) {
    struct Output { GakuUiLanguageV1 language; uint64_t canary; } output;
    std::memset(&output, 0x7b, sizeof(output));
    const auto sentinel = output;
    const auto& service = GakuLoader::LanguageSettings::kService;
    assert(service.abiVersion == GAKU_LANGUAGE_VERSION && service.structSize == sizeof(service) && service.getLanguage);
    assert(service.getLanguage(sizeof(output.language) - 1, &output.language) == GAKU_E_SIZE);
    assert(std::memcmp(&output, &sentinel, sizeof(output)) == 0);
    assert(service.getLanguage(0, &output.language) == GAKU_E_SIZE);
    assert(std::memcmp(&output, &sentinel, sizeof(output)) == 0);
    assert(service.getLanguage(sizeof(output), &output.language) == GAKU_OK);
    assert(output.canary == sentinel.canary);
    assert(output.language.abiVersion == GAKU_LANGUAGE_VERSION && output.language.structSize == sizeof(output.language));
    assert(output.language.language == expected && output.language.reserved == 0);
    assert(service.getLanguage(sizeof(output.language), nullptr) == GAKU_E_INVALID_ARGUMENT);
}

std::string FileBytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void TestBomPersistence(const std::filesystem::path& root) {
    using namespace GakuLoader;
    const auto config = root / L"bom-legacy-settings.ini";
    const std::string legacy = "\xEF\xBB\xBF"
        "[appearance]\r\n; Original appearance\r\ntheme=AppleLight\r\nscale=125\r\n"
        "language=ja\r\ncustom=日本語\r\n"
        "[plugins]\r\noptional.dll=false\r\n"
        "[Appearance]\r\n; Later save\r\nTHEME='PaperAndInk'\r\ntheme=Sapphire\r\nLANGUAGE=zh-Hant\r\nempty=\r\n"
        "[host]\r\nconsole=true\r\n";
    std::ofstream(config, std::ios::binary) << legacy;

    LanguageSettings::Load(config);
    CheckValue(GAKU_LANGUAGE_TRADITIONAL_CHINESE);
    const auto [theme, scale] = ReadConfigValues(config, L"appearance", std::array{L"theme", L"scale"});
    assert(theme == L"PaperAndInk" && scale == L"125");
    assert(ReadConfigValue(config, L"appearance", L"custom") == L"日本語");
    assert(ReadConfigValue(config, L"appearance", L"empty", L"missing").empty());
    assert(ReadConfigValue(config, L"appearance", L"unknown", L"missing") == L"missing");
    assert(FileBytes(config) == legacy);

    // A failure on the second edit leaves the whole original file intact.
    assert(!WriteConfigValues(config, L"appearance", {{L"theme", L"Dark"}, {nullptr, L"150"}}));
    assert(FileBytes(config) == legacy);
    const HANDLE held = CreateFileW(config.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, 0, nullptr);
    assert(held != INVALID_HANDLE_VALUE);
    const bool replacedWhileHeld = LanguageSettings::Save(config, GAKU_LANGUAGE_ENGLISH);
    CloseHandle(held);
    assert(!replacedWhileHeld);
    CheckValue(GAKU_LANGUAGE_TRADITIONAL_CHINESE);
    assert(FileBytes(config) == legacy);

    assert(LanguageSettings::Save(config, GAKU_LANGUAGE_SIMPLIFIED_CHINESE));
    CheckValue(GAKU_LANGUAGE_SIMPLIFIED_CHINESE);
    const auto repaired = FileBytes(config);
    assert(repaired.starts_with("\xFF\xFE"));
    assert((repaired.size() - 2) % sizeof(wchar_t) == 0);
    std::wstring repairedText((repaired.size() - 2) / sizeof(wchar_t), L'\0');
    std::memcpy(repairedText.data(), repaired.data() + 2, repaired.size() - 2);
    assert(repairedText.find(L"[appearance]") != repairedText.npos);
    assert(repairedText.find(L"[Appearance]") == repairedText.npos);
    assert(repairedText.find(L"; Original appearance") != repairedText.npos);
    assert(repairedText.find(L"; Later save") != repairedText.npos);
    assert(repairedText.find(L"AppleLight") == repairedText.npos);
    assert(ReadConfigValue(config, L"appearance", L"custom") == L"日本語");
    assert(ReadConfigValue(config, L"appearance", L"theme") == L"PaperAndInk");
    assert(ReadConfigValue(config, L"appearance", L"scale") == L"125");
    assert(ReadConfigValue(config, L"appearance", L"language") == L"zh-Hans");
    assert(ReadConfigFlag(config, L"host", L"console", false));
    assert(!ReadConfigFlag(config, L"plugins", L"optional.dll", true));

    const auto ordinary = root / L"ordinary-settings.ini";
    std::ofstream(ordinary, std::ios::binary) << "[appearance]\r\nscale=100\r\nscale=125\r\n[plugins]\r\nempty=\r\n";
    assert(ReadConfigValue(ordinary, L"appearance", L"scale") == L"100");
    assert(WriteConfigValue(ordinary, L"appearance", L"scale", L"150"));
    assert(ReadConfigValue(ordinary, L"appearance", L"scale") == L"150");
    assert(ReadConfigValue(ordinary, L"plugins", L"empty", L"missing").empty());
    assert(ReadConfigValue(ordinary, L"plugins", L"absent", L"missing") == L"missing");
    assert(!FileBytes(ordinary).starts_with("\xFF\xFE"));
}

void TestConcurrentSaves(const std::filesystem::path& root) {
    using namespace GakuLoader;
    const auto config = root / L"concurrent-settings.ini";
    const auto setAppearance = [&](bool alternate) {
        return WriteConfigValues(config, L"appearance", {
            {L"theme", alternate ? L"Sapphire" : L"AppleDark"},
            {L"scale", alternate ? L"125" : L"175"}});
    };
    assert(setAppearance(false));
    assert(WriteConfigValue(config, L"plugins", L"keep.dll", L"false"));
    std::atomic_bool complete{false};
    std::thread appearance([&] {
        for (int i = 0; i < 16; ++i) assert(setAppearance(i % 2 != 0));
        complete = true;
    });
    std::thread language([&] {
        for (int i = 0; i < 16; ++i)
            assert(LanguageSettings::Save(config, i % 2 != 0 ? GAKU_LANGUAGE_JAPANESE : GAKU_LANGUAGE_ENGLISH));
    });
    do {
        const auto [theme, scale] = ReadConfigValues(config, L"appearance", std::array{L"theme", L"scale"});
        assert((theme == L"Sapphire" && scale == L"125") || (theme == L"AppleDark" && scale == L"175"));
        std::this_thread::yield();
    } while (!complete.load());
    appearance.join();
    language.join();
    assert(ReadConfigValue(config, L"appearance", L"theme") == L"Sapphire");
    assert(ReadConfigValue(config, L"appearance", L"scale") == L"125");
    assert(ReadConfigValue(config, L"appearance", L"language") == L"ja");
    assert(!ReadConfigFlag(config, L"plugins", L"keep.dll", true));
    CheckValue(GAKU_LANGUAGE_JAPANESE);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) { std::fputs("usage: language-settings-tests <synthetic absolute root>\n", stderr); return 2; }
    const std::filesystem::path root(argv[1]);
    assert(root.is_absolute());
    std::filesystem::create_directories(root);
    const auto config = root / L"gakuloader.ini";
    const auto missing = root / L"missing.ini";
    using namespace GakuLoader;
    LanguageSettings::Load(missing);
    const uint32_t fallback = LanguageSettings::SystemDefault();
    assert(fallback < 4);
    CheckValue(fallback);
    assert(!std::filesystem::exists(missing)); // reads and service queries do not write

    // Appearance saves preserve other configurable host settings and unrelated
    // plugin keys in the same ini, including a user's explicit false values.
    assert(WritePrivateProfileStringW(L"host", L"console", L"true", config.c_str()));
    assert(WritePrivateProfileStringW(L"diagnostics", L"trace", L"false", config.c_str()));
    assert(WritePrivateProfileStringW(L"plugins", L"optional.dll", L"false", config.c_str()));
    using namespace GakuLoader::ManagerStrings;
    assert(FormatVersion("0.1.0") == "v0.1.0");
    assert(FormatVersion("v3.6.2") == "v3.6.2");
    // Build metadata is shown verbatim: the user must be able to tell
    // "3.6.2+gaku.1" from plain upstream "3.6.2".
    assert(FormatVersion("3.6.2+gaku.1") == "3.6.2+gaku.1");
    assert(FormatVersion("") == "" && FormatVersion("unknown") == "unknown");
    const std::array<std::pair<uint32_t, const wchar_t*>, 4> choices{{
        {GAKU_LANGUAGE_ENGLISH, L"en"}, {GAKU_LANGUAGE_SIMPLIFIED_CHINESE, L"zh-Hans"},
        {GAKU_LANGUAGE_TRADITIONAL_CHINESE, L"zh-Hant"}, {GAKU_LANGUAGE_JAPANESE, L"ja"}}};
    for (const auto& [language, tag] : choices) {
        assert(LanguageSettings::Save(config, language));
        CheckValue(language); // a previously obtained service sees changes immediately
        if (language == GAKU_LANGUAGE_ENGLISH) {
            assert(std::strcmp(Text(Key::PluginList), "Plugin list") == 0);
            assert(std::strcmp(Text(Key::Scale), "UI scale") == 0);
            assert(std::strcmp(Text(Key::Details), "Plugin details") == 0);
            assert(std::strcmp(Text(Key::SelectPluginHint), "Select a plugin") == 0);
            assert(std::strcmp(Text(Key::OriginalAuthor), "Original author") == 0);
            assert(std::strcmp(Text(Key::MinLoaderVersion), "Min loader") == 0);
            assert(std::strcmp(Text(Key::SystemPlugins), "System plugins") == 0);
            assert(std::string(Text(Key::SaveFailed)).find("gakuloader.ini") != std::string::npos);
        } else if (language == GAKU_LANGUAGE_SIMPLIFIED_CHINESE) {
            assert(std::strcmp(Text(Key::Activated), "已激活") == 0);
            assert(std::strcmp(Text(Key::Ready), "已就绪") == 0);
            assert(std::strcmp(Text(Key::SelectPluginHint), "选择插件") == 0);
        } else if (language == GAKU_LANGUAGE_TRADITIONAL_CHINESE) {
            assert(std::strcmp(Text(Key::SelectPluginHint), "選擇外掛") == 0);
        } else if (language == GAKU_LANGUAGE_JAPANESE) {
            assert(std::strcmp(Text(Key::SelectPluginHint), "プラグインを選択") == 0);
        }
        LocalizedReason reason{};
        std::string reasonText;
        SetLocalizedReason(reasonText, reason, Key::StatusRequiresGakuLoader, "2.0.0", "1.1.0");
        assert(reasonText.find("2.0.0") != std::string::npos && reasonText.find("1.1.0") != std::string::npos);
        assert(ResolveReason("fallback", reason) == reasonText);
        assert(ResolveReason("fallback", LocalizedReason{}) == "fallback");
        assert(ReadConfigValue(config, L"appearance", L"language") == tag);
        assert(ReadConfigFlag(config, L"host", L"console", false));
        assert(!ReadConfigFlag(config, L"diagnostics", L"trace", true));
        assert(!ReadConfigFlag(config, L"plugins", L"optional.dll", true));
        LanguageSettings::Load(missing); // replace current choice before loading disk
        LanguageSettings::Load(config);
        CheckValue(language);
    }
    assert(WritePrivateProfileStringW(L"appearance", L"language", L"ZH-HANT", config.c_str()));
    LanguageSettings::Load(config);
    CheckValue(GAKU_LANGUAGE_TRADITIONAL_CHINESE);
    assert(WritePrivateProfileStringW(L"appearance", L"language", L"unknown-locale", config.c_str()));
    LanguageSettings::Load(config);
    CheckValue(fallback);
    assert(WritePrivateProfileStringW(L"appearance", L"language", L"", config.c_str()));
    LanguageSettings::Load(config);
    CheckValue(fallback);

    assert(LanguageSettings::Save(config, GAKU_LANGUAGE_JAPANESE));
    assert(!LanguageSettings::Save(config, 4));
    assert(!LanguageSettings::Save(config, UINT32_MAX));
    assert(!LanguageSettings::Save({}, GAKU_LANGUAGE_ENGLISH));
    CheckValue(GAKU_LANGUAGE_JAPANESE);
    assert(ReadConfigValue(config, L"appearance", L"language") == L"ja");
    const auto blocked = root / L"directory-instead-of-ini";
    std::filesystem::create_directories(blocked);
    assert(!LanguageSettings::Save(blocked, GAKU_LANGUAGE_ENGLISH));
    CheckValue(GAKU_LANGUAGE_JAPANESE); // failed persistence cannot change shared preference
    assert(std::filesystem::is_directory(blocked));

    // A plugin may poll this service off-thread while the desktop changes the
    // preference. It always receives a complete value in the documented range.
    std::atomic_bool stop{false};
    std::atomic_uint32_t samples{0};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire)) {
            GakuUiLanguageV1 value{};
            assert(LanguageSettings::kService.getLanguage(sizeof(value), &value) == GAKU_OK);
            assert(value.language < 4 && value.reserved == 0 && value.structSize == sizeof(value));
            samples.fetch_add(1, std::memory_order_release);
        }
    });
    while (!samples.load(std::memory_order_acquire)) std::this_thread::yield();
    for (const auto& [language, tag] : choices) {
        (void)tag;
        assert(LanguageSettings::Save(config, language));
    }
    stop.store(true, std::memory_order_release);
    reader.join();
    assert(samples.load() > 0);
    CheckValue(GAKU_LANGUAGE_JAPANESE);
    TestBomPersistence(root);
    TestConcurrentSaves(root);
    std::puts("PASS: four built-in UI languages; persistent/live service preference; system fallback; "
        "case-insensitive tags; short output canaries; invalid/save-failure isolation; other host settings preserved; concurrent polling; "
        "BOM first read and duplicate appearance migration; atomic saves and concurrent readers/writers");
    return 0;
}
