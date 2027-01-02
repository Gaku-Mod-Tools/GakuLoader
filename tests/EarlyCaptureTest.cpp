// SPDX-License-Identifier: GPL-3.0-only
#include "../src/EarlyCapture.hpp"
#include <fstream>
#include <cassert>

int main() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("early-" + std::to_string(GetCurrentProcessId()));
    assert(!fs::exists(root));
    GakuLoader::EarlyCapture::Start(root);
    assert(!fs::exists(root));
    auto dir = root / "PluginData/GakuDebugger";
    fs::create_directories(dir);
    auto flag = dir / "capture.once";
    auto dll = dir / "renderdoc.dll";
    for (int i = 0; i < 2; ++i) {
        if (i) std::ofstream(dll) << "invalid";
        std::ofstream(flag) << "test";
        GakuLoader::EarlyCapture::Start(root);
        assert(!fs::exists(flag));
        assert(!GetModuleHandleW(L"renderdoc.dll"));
    }
    assert(fs::remove(dll));
    for (const auto& path : {dir, dir.parent_path(), root / "Captures/GakuRenderProbe",
                             root / "Captures", root}) assert(fs::remove(path));
    puts("PASS no marker, missing runtime, invalid runtime, one-shot consumption");
}
