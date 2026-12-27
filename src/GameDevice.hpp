// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <cwchar>

namespace GakuLoader::GameDevice {
enum class State { Ignore, Known, Protected, AlreadyProtected, Unsupported, Failed };

// A swap chain cannot change its device. Tag the COM object, not its address:
// DXGI can reuse addresses after teardown, and a strong reference here would
// keep the Unity window or its graphics device alive during shutdown.
inline State Protect(IDXGISwapChain* chain, HWND& window) noexcept {
    if (!chain) return State::Ignore;
    constexpr GUID key{0x2da2b298, 0x5466, 0x411f, {0xbb,0x94,0xd2,0xed,0x7a,0xbc,0xc8,0xbb}};
    UINT value = 0, bytes = sizeof(value);
    if (SUCCEEDED(chain->GetPrivateData(key, &bytes, &value)) && value == 1)
        return State::Known;

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(chain->GetDesc(&desc))) return State::Ignore;
    window = desc.OutputWindow;
    wchar_t name[64]{};
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || pid != GetCurrentProcessId() ||
        !GetClassNameW(window, name, 64) || std::wcscmp(name, L"UnityWndClass") != 0)
        return State::Ignore;

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    if (FAILED(chain->GetDevice(IID_PPV_ARGS(&device)))) return State::Ignore;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Multithread> guard;
    State result = State::Unsupported;
    if (!(device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)) {
        device->GetImmediateContext(&context);
        if (context && SUCCEEDED(context.As(&guard))) {
            if (guard->GetMultithreadProtected()) result = State::AlreadyProtected;
            else {
                guard->SetMultithreadProtected(TRUE);
                result = guard->GetMultithreadProtected() ? State::Protected : State::Failed;
            }
        }
    }
    // The flag belongs to this device for its lifetime. Never restore it on
    // plugin retirement: another producer can still be submitting commands.
    value = 1;
    chain->SetPrivateData(key, sizeof(value), &value);
    return result;
}
} // namespace GakuLoader::GameDevice
