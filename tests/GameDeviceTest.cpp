// SPDX-License-Identifier: GPL-3.0-only
// cl /std:c++20 /EHsc /I src tests\GameDeviceTest.cpp d3d11.lib user32.lib
#include "GameDevice.hpp"
#include <cassert>
#include <cstdio>
#include <thread>
using namespace GakuLoader::GameDevice;
using Microsoft::WRL::ComPtr;

void Test(HWND hwnd, bool unity, bool existing, UINT flags) {
    DXGI_SWAP_CHAIN_DESC d{};
    d.OutputWindow = hwnd;
    d.BufferDesc.Width = d.BufferDesc.Height = 128;
    d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BufferCount = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.SampleDesc.Count = 1;
    d.Windowed = TRUE;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    assert(SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP,
        nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &d, &swap, &device, nullptr, &ctx)));
    HWND seen = nullptr;
    if (flags) {
        assert(Protect(swap.Get(), seen) == State::Unsupported);
        return;
    }
    ComPtr<ID3D11Multithread> mt;
    assert(SUCCEEDED(ctx.As(&mt)));
    mt->SetMultithreadProtected(existing);
    const auto result = Protect(swap.Get(), seen);
    assert(seen == hwnd);
    if (!unity) {
        assert(result == State::Ignore && !mt->GetMultithreadProtected());
        return;
    }
    assert(result == (existing ? State::AlreadyProtected : State::Protected));
    assert(mt->GetMultithreadProtected());
    ComPtr<IDXGISwapChain1> one;
    assert(SUCCEEDED(swap.As(&one)));
    assert(Protect(one.Get(), seen) == State::Known);
    assert(SUCCEEDED(swap->ResizeBuffers(1, 72, 128, d.BufferDesc.Format, 0)));
    assert(Protect(swap.Get(), seen) == State::Known && mt->GetMultithreadProtected());
    auto submit = [&] {
        for (int i = 0; i < 2000; ++i) {
            UINT n = 0;
            ctx->RSGetViewports(&n, nullptr);
            if (i % 100 == 0) ctx->Flush();
        }
    };
    std::thread other(submit);
    submit();
    other.join();
    assert(device->GetDeviceRemovedReason() == S_OK);
}
int main() {
    HWND seen = nullptr;
    assert(Protect(nullptr, seen) == State::Ignore);
    WNDCLASSW wc{};
    wc.lpszClassName = L"UnityWndClass";
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    assert(RegisterClassW(&wc));
    for (const auto name : {L"STATIC", L"UnityWndClass"}) {
        HWND w = CreateWindowW(name, L"", WS_POPUP, 0, 0, 128, 128,
            nullptr, nullptr, wc.hInstance, nullptr);
        assert(w);
        bool unity = wcscmp(name, wc.lpszClassName) == 0;
        Test(w, unity, false, 0);
        if (unity) {
            Test(w, true, true, 0);
            Test(w, true, false, D3D11_CREATE_DEVICE_SINGLETHREADED);
        }
        DestroyWindow(w);
    }
    puts("PASS WARP: null, foreign, Unity off/on, new device, single-threaded, Present1, resize and concurrent calls");
}
