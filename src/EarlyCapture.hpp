// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <windows.h>
#include <filesystem>
#include <bcrypt.h>
#include <cstring>
#include "renderdoc_app.h"
#pragma comment(lib,"bcrypt.lib")

namespace GakuLoader::EarlyCapture {
static void logline(const char* message) { OutputDebugStringA(message); }

static RENDERDOC_API_1_1_2* Current(HMODULE module) {
    auto get = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
    void* table = nullptr;
    return get && get(eRENDERDOC_API_Version_1_1_2, &table) == 1
        ? static_cast<RENDERDOC_API_1_1_2*>(table) : nullptr;
}
namespace fs=std::filesystem;
static bool verified(HANDLE file){
 // Official signed RenderDoc 1.47 x64 portable build. No arbitrary library paths.
 constexpr unsigned char expected[]={
  0xa8,0x1e,0x3f,0x5f,0xda,0x89,0x03,0x98,0x86,0xf3,0x4e,0xd6,0xd3,0x4b,0x67,0x18,
  0xa3,0x99,0xcb,0x23,0x02,0x04,0xd4,0x30,0x11,0xd9,0x06,0x87,0xc4,0xda,0x47,0x26};
 BCRYPT_ALG_HANDLE alg=nullptr;
 if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)return false;
 BCRYPT_HASH_HANDLE hash=nullptr;
 bool ok=BCryptCreateHash(alg,&hash,nullptr,0,nullptr,0,0)>=0;
 unsigned char data[16384],digest[32]{};
 while(ok){
  DWORD n=0;
  if(!ReadFile(file,data,sizeof data,&n,nullptr)){ok=false;break;}
  if(!n)break;
  ok=BCryptHashData(hash,data,n,0)>=0;
 }
 ok=ok&&BCryptFinishHash(hash,digest,sizeof digest,0)>=0&&!memcmp(digest,expected,32);
 if(hash)BCryptDestroyHash(hash);
 BCryptCloseAlgorithmProvider(alg,0);
 return ok;
}
static void once(const fs::path& loader){
 auto folder=loader/L"PluginData/GakuDebugger";
 auto flag=folder/L"capture.once";
 if(!fs::is_regular_file(flag)||fs::is_symlink(flag)||!fs::remove(flag))return;
 if(GetModuleHandleW(L"renderdoc.dll")){logline("RenderDoc already present, preserving settings");return;}
 auto dll=folder/L"renderdoc.dll";
 auto dest=loader/L"Captures/GakuRenderProbe";
 fs::create_directories(dest);
 auto prefix=(dest/("gaku_"+std::to_string(GetCurrentProcessId())+"_"+std::to_string(GetTickCount64()))).u8string();
 HANDLE file=CreateFileW(dll.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
 if(file==INVALID_HANDLE_VALUE){logline("RenderDoc runtime missing");return;}
 auto module=verified(file)?LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32|LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR):nullptr;
 CloseHandle(file);
 auto api=module?Current(module):nullptr;
 if(!api||!api->SetCaptureFilePathTemplate){logline("RenderDoc verification, load or API failed");return;}

 api->SetCaptureFilePathTemplate(reinterpret_cast<const char*>(prefix.c_str()));
 if(api->MaskOverlayBits)api->MaskOverlayBits(0,0);
 if(api->SetCaptureKeys)api->SetCaptureKeys(nullptr,0);
 logline("RenderDoc 1.47 ready for one session");
}
inline void Start(const fs::path& root) noexcept {
    try { once(root); }
    catch (...) { logline("RenderDoc opt-in unavailable"); }
}
} // namespace GakuLoader::EarlyCapture
