#include "gpu_probe.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#include <cstdio>
#include <string>

namespace acfa_launcher {
namespace {

std::string WideToUtf8(const wchar_t* wide) {
  if (!wide || wide[0] == L'\0') {
    return {};
  }
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) {
    return {};
  }
  std::string out(static_cast<std::size_t>(needed - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed - 1, nullptr, nullptr);
  return out;
}

bool ProbeDxrInlineSupport(IDXGIAdapter1* adapter) {
  if (!adapter) {
    return false;
  }
  HMODULE d3d12_mod = LoadLibraryW(L"d3d12.dll");
  if (!d3d12_mod) {
    return false;
  }
  bool supported = false;
  auto pfn_create = reinterpret_cast<PFN_D3D12_CREATE_DEVICE>(
      GetProcAddress(d3d12_mod, "D3D12CreateDevice"));
  if (pfn_create) {
    ID3D12Device* dev = nullptr;
    if (SUCCEEDED(pfn_create(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))) && dev) {
      ID3D12Device5* dev5 = nullptr;
      if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dev5))) && dev5) {
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 opts5{};
        D3D12_FEATURE_DATA_SHADER_MODEL sm{};
        sm.HighestShaderModel = D3D_SHADER_MODEL_6_5;
        const bool rt_ok =
            SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opts5,
                                               sizeof(opts5))) &&
            opts5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1;
        const bool sm_ok =
            SUCCEEDED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))) &&
            sm.HighestShaderModel >= D3D_SHADER_MODEL_6_5;
        supported = rt_ok && sm_ok;
        dev5->Release();
      }
      dev->Release();
    }
  }
  FreeLibrary(d3d12_mod);
  return supported;
}

void FillAdapterInfo(IDXGIAdapter1* adapter, const DXGI_ADAPTER_DESC1& desc, GpuAdapterInfo& out) {
  out.name = WideToUtf8(desc.Description);
  out.dedicated_vram_mb =
      static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);
  out.vendor_id = static_cast<uint32_t>(desc.VendorId);
  out.device_id = static_cast<uint32_t>(desc.DeviceId);
  out.subsys_id = static_cast<uint32_t>(desc.SubSysId);
  out.revision = static_cast<uint32_t>(desc.Revision);

  LARGE_INTEGER umd_ver{};
  if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd_ver))) {
    out.umd_driver_version = static_cast<uint64_t>(umd_ver.QuadPart);
    out.driver_version_str = FormatDriverVersion(out.umd_driver_version);
  } else {
    out.umd_driver_version = 0;
    out.driver_version_str.clear();
  }
  out.dxr_inline_supported = ProbeDxrInlineSupport(adapter);
  out.valid = true;
}

}  // namespace

std::string FormatDriverVersion(uint64_t umd_driver_version) {
  const unsigned a = static_cast<unsigned>((umd_driver_version >> 48) & 0xFFFFu);
  const unsigned b = static_cast<unsigned>((umd_driver_version >> 32) & 0xFFFFu);
  const unsigned c = static_cast<unsigned>((umd_driver_version >> 16) & 0xFFFFu);
  const unsigned d = static_cast<unsigned>(umd_driver_version & 0xFFFFu);
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", a, b, c, d);
  return std::string(buf);
}

GpuAdapterInfo ProbePrimaryGpu() {
  GpuAdapterInfo best;
  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
    return best;
  }

  // Match D3D12Provider::Initialize(): prefer IDXGIFactory6 HIGH_PERFORMANCE adapter on hybrid
  // laptops (Intel/AMD iGPU + NVIDIA/AMD dGPU) so launcher, acfa.exe, and acfa_shader_compiler.exe
  // agree on the exact same GPU.
  IDXGIAdapter1* selected = nullptr;
  DXGI_ADAPTER_DESC1 selected_desc{};
  IDXGIFactory6* factory6 = nullptr;
  if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory6))) && factory6) {
    for (UINT i = 0;; ++i) {
      IDXGIAdapter1* adapter = nullptr;
      if (factory6->EnumAdapterByGpuPreference(
              i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) ==
              DXGI_ERROR_NOT_FOUND ||
          !adapter) {
        break;
      }
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
          (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
        selected = adapter;
        selected_desc = desc;
        break;
      }
      adapter->Release();
    }
    factory6->Release();
  }

  if (!selected) {
    SIZE_T best_vram = 0;
    for (UINT i = 0;; ++i) {
      IDXGIAdapter1* adapter = nullptr;
      if (factory->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND || !adapter) {
        break;
      }
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
          (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
        if (!selected || desc.DedicatedVideoMemory > best_vram) {
          if (selected) {
            selected->Release();
          }
          selected = adapter;
          selected_desc = desc;
          best_vram = desc.DedicatedVideoMemory;
          adapter = nullptr;
        }
      }
      if (adapter) {
        adapter->Release();
      }
    }
  }

  if (selected) {
    FillAdapterInfo(selected, selected_desc, best);
    selected->Release();
  }

  factory->Release();
  return best;
}

AaMode RecommendAutoSsaaStep(ResolutionScale base_res,
                             uint64_t dedicated_vram_mb,
                             int calibrated_step) {
  if (calibrated_step == 1) {
    return AaMode::kSsaa125x;
  }
  if (calibrated_step == 2) {
    return AaMode::kSsaa150x;
  }
  if (calibrated_step == 3) {
    return AaMode::kSsaa200x;
  }

  if (dedicated_vram_mb >= 12000ULL) {
    switch (base_res) {
      case ResolutionScale::k720p_1x:
      case ResolutionScale::k800p_SteamDeck:
      case ResolutionScale::k900p_1_25x:
      case ResolutionScale::k1080p_1_5x:
        return AaMode::kSsaa200x;
      case ResolutionScale::k1440p_2x:
        return AaMode::kSsaa150x;
      case ResolutionScale::k2160p_3x:
        return AaMode::kSsaa125x;
    }
  }
  if (dedicated_vram_mb >= 7500ULL) {
    switch (base_res) {
      case ResolutionScale::k720p_1x:
      case ResolutionScale::k800p_SteamDeck:
      case ResolutionScale::k900p_1_25x:
      case ResolutionScale::k1080p_1_5x:
        return AaMode::kSsaa150x;
      case ResolutionScale::k1440p_2x:
      case ResolutionScale::k2160p_3x:
        return AaMode::kSsaa125x;
    }
  }
  return AaMode::kSsaa125x;
}

}  // namespace acfa_launcher
