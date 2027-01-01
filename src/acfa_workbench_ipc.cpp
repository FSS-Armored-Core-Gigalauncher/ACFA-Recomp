// acfa - FSS GPU Workbench Live IPC Bridge, WIC PNG Capture & Pin-Artifact Handoff

#include "acfa_workbench_ipc.h"
#include "acfa_mission_presets.h"
#include "acfa_space_sky.h"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <rex/gpu/acfa_foundation_bridge.h>
#include <rex/logging/log_category.h>
#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>

#include "fss_ipc.hpp"

namespace acfa {
namespace {

using Microsoft::WRL::ComPtr;
using rex::gpu::AcfaFoundationBridge;
using rex::gpu::AcfaPixelProbeResult;
using rex::gpu::AcfaShaderReloadStatus;

HMODULE GetD3d12Module() {
  static std::atomic<HMODULE> cached{nullptr};
  if (HMODULE m = cached.load(std::memory_order_acquire)) return m;
  HMODULE mod = GetModuleHandleW(L"rexgpu-xenos-d3d12.dll");
  if (!mod) mod = GetModuleHandleW(L"rexgpu-xenos-d3d12rd.dll");
  if (!mod) mod = GetModuleHandleW(L"rexgpu-xenos-d3d12d.dll");
  if (mod) cached.store(mod, std::memory_order_release);
  return mod;
}

AcfaFoundationBridge* GetBridge() {
  static std::atomic<AcfaFoundationBridge*> cached{nullptr};
  if (AcfaFoundationBridge* b = cached.load(std::memory_order_acquire)) return b;
  HMODULE mod = GetD3d12Module();
  if (!mod) return nullptr;
  auto* fn = reinterpret_cast<rex::gpu::AcfaGetFoundationBridgeFn>(
      GetProcAddress(mod, "AcfaGetFoundationBridge"));
  if (!fn) return nullptr;
  AcfaFoundationBridge* b = fn();
  if (b) cached.store(b, std::memory_order_release);
  return b;
}

uint64_t InvokeRequestPixelProbe(float u, float v) noexcept {
  static std::atomic<rex::gpu::AcfaWorkbenchRequestPixelProbeFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaWorkbenchRequestPixelProbeFn>(
          GetProcAddress(mod, "AcfaWorkbenchRequestPixelProbe"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(u, v) : 0;
}

bool InvokeTryReadPixelProbe(AcfaPixelProbeResult& out) noexcept {
  static std::atomic<rex::gpu::AcfaWorkbenchTryReadPixelProbeFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaWorkbenchTryReadPixelProbeFn>(
          GetProcAddress(mod, "AcfaWorkbenchTryReadPixelProbe"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(&out) : false;
}

uint64_t InvokeSubmitShaderReload(const char* slot, const uint8_t* bytes, size_t size) noexcept {
  static std::atomic<rex::gpu::AcfaWorkbenchSubmitShaderReloadFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaWorkbenchSubmitShaderReloadFn>(
          GetProcAddress(mod, "AcfaWorkbenchSubmitShaderReload"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(slot, bytes, size) : 0;
}

bool InvokeTryReadShaderReloadStatus(uint64_t seq, AcfaShaderReloadStatus& out) noexcept {
  static std::atomic<rex::gpu::AcfaWorkbenchTryReadShaderReloadStatusFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaWorkbenchTryReadShaderReloadStatusFn>(
          GetProcAddress(mod, "AcfaWorkbenchTryReadShaderReloadStatus"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(seq, &out) : false;
}

std::filesystem::path GetPinsDirectory() {
  std::error_code ec;
  const auto exe_dir = rex::platform::GetExecutableFolder();
  for (auto cur = exe_dir; !cur.empty();) {
    const bool has_manifest =
        std::filesystem::is_regular_file(cur / "acfa_manifest.toml", ec) && !ec;
    ec.clear();
    if (has_manifest) {
      auto dir = cur / "config" / "pins";
      std::filesystem::create_directories(dir, ec);
      return dir;
    }
    const auto parent = cur.parent_path();
    if (parent == cur) break;
    cur = parent;
  }
  auto fallback = exe_dir / "pins";
  std::filesystem::create_directories(fallback, ec);
  return fallback;
}

std::filesystem::path GetCrashesDirectory() {
  std::error_code ec;
  const auto exe_dir = rex::platform::GetExecutableFolder();
  for (auto cur = exe_dir; !cur.empty();) {
    const bool has_manifest =
        std::filesystem::is_regular_file(cur / "acfa_manifest.toml", ec) && !ec;
    ec.clear();
    if (has_manifest) {
      auto dir = cur / "config" / "crashes";
      std::filesystem::create_directories(dir, ec);
      return dir;
    }
    const auto parent = cur.parent_path();
    if (parent == cur) break;
    cur = parent;
  }
  auto fallback = exe_dir / "crashes";
  std::filesystem::create_directories(fallback, ec);
  return fallback;
}

uint64_t RequestPixelHistoryUv(float u, float v) noexcept {
  AcfaFoundationBridge* b = GetBridge();
  if (!b) return 0;
  b->pixel_history_req_u.store(std::clamp(u, 0.0f, 1.0f), std::memory_order_relaxed);
  b->pixel_history_req_v.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed);
  return b->pixel_history_req_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

bool TryReadPixelHistory(uint64_t min_seq, rex::gpu::AcfaPixelHistoryResult& out) noexcept {
  AcfaFoundationBridge* b = GetBridge();
  if (!b) return false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    const uint64_t s1 = b->pixel_history_seqlock.load(std::memory_order_acquire);
    if (s1 == 0 || (s1 & 1u) != 0) continue;
    out = b->pixel_history_data;
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t s2 = b->pixel_history_seqlock.load(std::memory_order_acquire);
    if (s1 == s2) return out.valid && out.seq >= min_seq;
  }
  return false;
}

bool WaitForPixelHistory(uint64_t seq, rex::gpu::AcfaPixelHistoryResult& out,
                         uint32_t timeout_ms = 450) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (TryReadPixelHistory(seq, out)) return true;
    Sleep(5);
  }
  return false;
}

bool SaveBgraToPngWic(const std::filesystem::path& path, const uint8_t* bgra, uint32_t w,
                      uint32_t h, std::string& err_out);

bool CaptureTemporalStrip(HWND hwnd, const std::filesystem::path& strip_path, int cx, int cy,
                          int ui_w, int ui_h, double& out_mean_flicker, double& out_max_flicker) {
  out_mean_flicker = 0.0;
  out_max_flicker = 0.0;
  if (!hwnd || !IsWindow(hwnd)) return false;
  RECT rc = {};
  if (!GetClientRect(hwnd, &rc)) return false;
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  if (w < 64 || h < 64) return false;

  const float sx = (ui_w > 0) ? (static_cast<float>(w) / static_cast<float>(ui_w)) : 1.0f;
  const float sy = (ui_h > 0) ? (static_cast<float>(h) / static_cast<float>(ui_h)) : 1.0f;
  const int scx = static_cast<int>(std::lround(cx * sx));
  const int scy = static_cast<int>(std::lround(cy * sy));
  constexpr int kFrames = 5;
  const int tile = std::min({256, w, h});
  const int x0 = std::clamp(scx - tile / 2, 0, w - tile);
  const int y0 = std::clamp(scy - tile / 2, 0, h - tile);

  HDC wnd_dc = GetDC(hwnd);
  if (!wnd_dc) return false;
  HDC mem_dc = CreateCompatibleDC(wnd_dc);
  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(wnd_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!bmp || !bits) {
    if (bmp) DeleteObject(bmp);
    DeleteDC(mem_dc);
    ReleaseDC(hwnd, wnd_dc);
    return false;
  }
  HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);

  const int strip_w = tile * kFrames;
  std::vector<uint8_t> strip(static_cast<size_t>(strip_w) * static_cast<size_t>(tile) * 4u, 255u);
  std::vector<uint8_t> prev_tile;
  double sum_pair_mean = 0.0;
  double max_pair_mean = 0.0;
  int valid_pairs = 0;

  constexpr UINT kPwFlags = 0x00000001u | 0x00000002u;
  AcfaFoundationBridge* bridge = GetBridge();
  uint64_t last_gpu_frame = bridge ? bridge->frame_index.load(std::memory_order_relaxed) : 0;
  for (int fi = 0; fi < kFrames; ++fi) {
    if (fi > 0) {
      if (bridge) {
        // Sync to an actual GPU frame_index advance instead of blind Sleep(20), capped at 60ms.
        const auto wait_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
        while (std::chrono::steady_clock::now() < wait_end) {
          const uint64_t cur_f = bridge->frame_index.load(std::memory_order_relaxed);
          if (cur_f != last_gpu_frame) {
            last_gpu_frame = cur_f;
            break;
          }
          Sleep(2);
        }
      } else {
        Sleep(20);
      }
    }
    BOOL ok = PrintWindow(hwnd, mem_dc, kPwFlags);
    if (!ok) ok = BitBlt(mem_dc, 0, 0, w, h, wnd_dc, 0, 0, SRCCOPY);
    if (!ok) continue;

    std::vector<uint8_t> cur_tile(static_cast<size_t>(tile) * static_cast<size_t>(tile) * 4u);
    const uint8_t* src_base = static_cast<const uint8_t*>(bits);
    for (int ty = 0; ty < tile; ++ty) {
      const uint8_t* srow = src_base + (static_cast<size_t>(y0 + ty) * static_cast<size_t>(w) +
                                        static_cast<size_t>(x0)) * 4u;
      uint8_t* trow = cur_tile.data() + static_cast<size_t>(ty) * static_cast<size_t>(tile) * 4u;
      std::memcpy(trow, srow, static_cast<size_t>(tile) * 4u);
      for (int tx = 0; tx < tile; ++tx) trow[tx * 4 + 3] = 255u;

      uint8_t* drow = strip.data() + (static_cast<size_t>(ty) * static_cast<size_t>(strip_w) +
                                      static_cast<size_t>(fi * tile)) * 4u;
      std::memcpy(drow, trow, static_cast<size_t>(tile) * 4u);
    }

    if (!prev_tile.empty()) {
      double acc = 0.0;
      const size_t n_px = static_cast<size_t>(tile) * static_cast<size_t>(tile);
      for (size_t i = 0; i < n_px * 4u; i += 4u) {
        const double la = 0.0722 * prev_tile[i] + 0.7152 * prev_tile[i + 1] + 0.2126 * prev_tile[i + 2];
        const double lb = 0.0722 * cur_tile[i] + 0.7152 * cur_tile[i + 1] + 0.2126 * cur_tile[i + 2];
        acc += std::fabs(lb - la);
      }
      const double pm = acc / static_cast<double>(n_px);
      sum_pair_mean += pm;
      if (pm > max_pair_mean) max_pair_mean = pm;
      ++valid_pairs;
    }
    prev_tile = std::move(cur_tile);
  }

  SelectObject(mem_dc, old_bmp);
  DeleteObject(bmp);
  DeleteDC(mem_dc);
  ReleaseDC(hwnd, wnd_dc);

  if (valid_pairs > 0) {
    out_mean_flicker = sum_pair_mean / static_cast<double>(valid_pairs);
    out_max_flicker = max_pair_mean;
  }
  std::string err;
  return SaveBgraToPngWic(strip_path, strip.data(), static_cast<uint32_t>(strip_w),
                          static_cast<uint32_t>(tile), err);
}

const char* NormalClassName(uint32_t cls) {
  switch (cls) {
    case 1: return "Native";
    case 2: return "HeuristicSynth";
    case 3: return "NeuralOrOverride";
    default: return "Empty";
  }
}

const char* UpscalerBackendName(uint32_t be) {
  switch (be) {
    case 1: return "RUBICON-SR";
    case 2: return "DLSS";
    case 3: return "FSR";
    case 4: return "XeSS";
    default: return "Off";
  }
}

const char* ShadowFilterName(uint32_t m) {
  switch (m) {
    case 0: return "Native3x3";
    case 1: return "TentPCF5x5";
    case 2: return "PCSS";
    default: return "Unknown";
  }
}

const char* ShadowBackendName(uint32_t backend, uint32_t filter) {
  switch (backend) {
    case 2: return "DXR";
    case 1: return "VSM";
    case 0: return ShadowFilterName(filter);
    default: return "Unknown";
  }
}

bool Invert4x4(const float m[16], float out[16]) noexcept {
  double inv[16];
  double d[16];
  for (int i = 0; i < 16; ++i) d[i] = static_cast<double>(m[i]);

  inv[0] = d[5]*d[10]*d[15] - d[5]*d[11]*d[14] - d[9]*d[6]*d[15] + d[9]*d[7]*d[14] + d[13]*d[6]*d[11] - d[13]*d[7]*d[10];
  inv[4] = -d[4]*d[10]*d[15] + d[4]*d[11]*d[14] + d[8]*d[6]*d[15] - d[8]*d[7]*d[14] - d[12]*d[6]*d[11] + d[12]*d[7]*d[10];
  inv[8] = d[4]*d[9]*d[15] - d[4]*d[11]*d[13] - d[8]*d[5]*d[15] + d[8]*d[7]*d[13] + d[12]*d[5]*d[11] - d[12]*d[7]*d[9];
  inv[12] = -d[4]*d[9]*d[14] + d[4]*d[10]*d[13] + d[8]*d[5]*d[14] - d[8]*d[6]*d[13] - d[12]*d[5]*d[10] + d[12]*d[6]*d[9];

  inv[1] = -d[1]*d[10]*d[15] + d[1]*d[11]*d[14] + d[9]*d[2]*d[15] - d[9]*d[3]*d[14] - d[13]*d[2]*d[11] + d[13]*d[3]*d[10];
  inv[5] = d[0]*d[10]*d[15] - d[0]*d[11]*d[14] - d[8]*d[2]*d[15] + d[8]*d[3]*d[14] + d[12]*d[2]*d[11] - d[12]*d[3]*d[10];
  inv[9] = -d[0]*d[9]*d[15] + d[0]*d[11]*d[13] + d[8]*d[1]*d[15] - d[8]*d[3]*d[13] - d[12]*d[1]*d[11] + d[12]*d[3]*d[9];
  inv[13] = d[0]*d[9]*d[14] - d[0]*d[10]*d[13] - d[8]*d[1]*d[14] + d[8]*d[2]*d[13] + d[12]*d[1]*d[10] - d[12]*d[2]*d[9];

  inv[2] = d[1]*d[6]*d[15] - d[1]*d[7]*d[14] - d[5]*d[2]*d[15] + d[5]*d[3]*d[14] + d[13]*d[2]*d[7] - d[13]*d[3]*d[6];
  inv[6] = -d[0]*d[6]*d[15] + d[0]*d[7]*d[14] + d[4]*d[2]*d[15] - d[4]*d[3]*d[14] - d[12]*d[2]*d[7] + d[12]*d[3]*d[6];
  inv[10] = d[0]*d[5]*d[15] - d[0]*d[7]*d[13] - d[4]*d[1]*d[15] + d[4]*d[3]*d[13] + d[12]*d[1]*d[7] - d[12]*d[3]*d[5];
  inv[14] = -d[0]*d[5]*d[14] + d[0]*d[6]*d[13] + d[4]*d[1]*d[14] - d[4]*d[2]*d[13] - d[12]*d[1]*d[6] + d[12]*d[2]*d[5];

  inv[3] = -d[1]*d[6]*d[11] + d[1]*d[7]*d[10] + d[5]*d[2]*d[11] - d[5]*d[3]*d[10] - d[9]*d[2]*d[7] + d[9]*d[3]*d[6];
  inv[7] = d[0]*d[6]*d[11] - d[0]*d[7]*d[10] - d[4]*d[2]*d[11] + d[4]*d[3]*d[10] + d[8]*d[2]*d[7] - d[8]*d[3]*d[6];
  inv[11] = -d[0]*d[5]*d[11] + d[0]*d[7]*d[9] + d[4]*d[1]*d[11] - d[4]*d[3]*d[9] - d[8]*d[1]*d[7] + d[8]*d[3]*d[5];
  inv[15] = d[0]*d[5]*d[10] - d[0]*d[6]*d[9] - d[4]*d[1]*d[10] + d[4]*d[2]*d[9] + d[8]*d[1]*d[6] - d[8]*d[2]*d[5];

  double det = d[0]*inv[0] + d[1]*inv[4] + d[2]*inv[8] + d[3]*inv[12];
  if (!std::isfinite(det) || std::fabs(det) < 1e-12) return false;
  det = 1.0 / det;
  for (int i = 0; i < 16; ++i) out[i] = static_cast<float>(inv[i] * det);
  return true;
}

bool TryReadCpuCameraVp(const AcfaFoundationBridge& b, float out_vp[16]) noexcept {
  for (int attempt = 0; attempt < 4; ++attempt) {
    const uint32_t s1 = b.cpu_cam_seq.load(std::memory_order_acquire);
    if (s1 == 0 || (s1 & 1u) != 0) continue;
    if (b.cpu_cam_valid.load(std::memory_order_relaxed) == 0u) return false;
    std::memcpy(out_vp, b.cpu_cam_vp, sizeof(float) * 16);
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint32_t s2 = b.cpu_cam_seq.load(std::memory_order_acquire);
    if (s1 == s2) return true;
  }
  return false;
}

void DrawCircleOnBgra(uint8_t* bgra, int w, int h, int cx, int cy, int radius) {
  if (!bgra || w <= 0 || h <= 0 || radius <= 0) return;
  auto set_px = [&](int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    uint8_t* p = bgra + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = 255;
  };
  const int r_outer = radius + 2;
  const int y0 = std::max(0, cy - r_outer - 2);
  const int y1 = std::min(h - 1, cy + r_outer + 2);
  const int x0 = std::max(0, cx - r_outer - 2);
  const int x1 = std::min(w - 1, cx + r_outer + 2);
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      const float dist = std::hypot(static_cast<float>(x - cx), static_cast<float>(y - cy));
      const float dr = std::fabs(dist - static_cast<float>(radius));
      if (dr <= 1.8f) {
        set_px(x, y, 255, 64, 48);
      } else if (dr <= 3.0f) {
        set_px(x, y, 100, 220, 255);  // Rubicon cyan-gold accent rim
      }
    }
  }
  for (int d = -10; d <= 10; ++d) {
    if (std::abs(d) >= 3) {
      set_px(cx + d, cy, 120, 235, 255);
      set_px(cx, cy + d, 120, 235, 255);
    }
  }
}

bool SaveBgraToPngWic(const std::filesystem::path& path, const uint8_t* bgra, uint32_t w,
                      uint32_t h, std::string& err_out) {
  const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool need_uninit = SUCCEEDED(co_hr);

  ComPtr<IWICImagingFactory> factory;
  HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory));
  if (FAILED(hr) || !factory) {
    err_out = "WIC CoCreateInstance failed";
    if (need_uninit) CoUninitialize();
    return false;
  }

  ComPtr<IWICStream> stream;
  hr = factory->CreateStream(&stream);
  if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.wstring().c_str(), GENERIC_WRITE);
  ComPtr<IWICBitmapEncoder> encoder;
  if (SUCCEEDED(hr)) hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  ComPtr<IWICBitmapFrameEncode> frame;
  if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
  if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
  if (SUCCEEDED(hr)) hr = frame->SetSize(w, h);
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&fmt);
  if (SUCCEEDED(hr)) {
    const UINT stride = w * 4;
    hr = frame->WritePixels(h, stride, stride * h, const_cast<BYTE*>(bgra));
  }
  if (SUCCEEDED(hr)) hr = frame->Commit();
  if (SUCCEEDED(hr)) hr = encoder->Commit();

  if (need_uninit) CoUninitialize();
  if (FAILED(hr)) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "WIC PNG encode failed (hr=0x%08X)", static_cast<uint32_t>(hr));
    err_out = buf;
    return false;
  }
  return true;
}

bool CaptureWindowToPng(HWND hwnd, const std::filesystem::path& out_path, uint32_t& out_w,
                        uint32_t& out_h, std::string& err_out, bool draw_circle = false,
                        int cx = 0, int cy = 0, int radius = 0, int ui_w = 0, int ui_h = 0) {
  if (!hwnd || !IsWindow(hwnd)) {
    err_out = "No active AC:FA Win32 window";
    return false;
  }
  RECT rc = {};
  if (!GetClientRect(hwnd, &rc)) {
    err_out = "GetClientRect failed";
    return false;
  }
  const int w = rc.right - rc.left;
  const int h = rc.bottom - rc.top;
  if (w <= 0 || h <= 0) {
    err_out = "Window client rect is empty (minimized?)";
    return false;
  }

  HDC wnd_dc = GetDC(hwnd);
  if (!wnd_dc) {
    err_out = "GetDC failed";
    return false;
  }
  HDC mem_dc = CreateCompatibleDC(wnd_dc);
  BITMAPINFO bmi = {};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = w;
  bmi.bmiHeader.biHeight = -h;
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;

  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(wnd_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!bmp || !bits) {
    if (bmp) DeleteObject(bmp);
    DeleteDC(mem_dc);
    ReleaseDC(hwnd, wnd_dc);
    err_out = "CreateDIBSection failed";
    return false;
  }

  HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);
  constexpr UINT kPwClientOnly = 0x00000001u;
  constexpr UINT kPwRenderFullContent = 0x00000002u;
  BOOL captured = PrintWindow(hwnd, mem_dc, kPwClientOnly | kPwRenderFullContent);
  if (!captured) {
    captured = BitBlt(mem_dc, 0, 0, w, h, wnd_dc, 0, 0, SRCCOPY);
  }

  std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
  if (captured) {
    std::memcpy(pixels.data(), bits, pixels.size());
    for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
  }

  SelectObject(mem_dc, old_bmp);
  DeleteObject(bmp);
  DeleteDC(mem_dc);
  ReleaseDC(hwnd, wnd_dc);

  if (!captured) {
    err_out = "PrintWindow and BitBlt both failed";
    return false;
  }

  if (draw_circle && radius > 0) {
    const float sx = (ui_w > 0) ? (static_cast<float>(w) / static_cast<float>(ui_w)) : 1.0f;
    const float sy = (ui_h > 0) ? (static_cast<float>(h) / static_cast<float>(ui_h)) : 1.0f;
    const int scx = static_cast<int>(std::lround(cx * sx));
    const int scy = static_cast<int>(std::lround(cy * sy));
    const int sr = std::max(6, static_cast<int>(std::lround(radius * 0.5f * (sx + sy))));
    DrawCircleOnBgra(pixels.data(), w, h, scx, scy, sr);
  }

  std::error_code ec;
  if (!out_path.parent_path().empty()) {
    std::filesystem::create_directories(out_path.parent_path(), ec);
  }
  if (!SaveBgraToPngWic(out_path, pixels.data(), static_cast<uint32_t>(w),
                        static_cast<uint32_t>(h), err_out)) {
    return false;
  }
  out_w = static_cast<uint32_t>(w);
  out_h = static_cast<uint32_t>(h);
  return true;
}

// Generic bidirectional atomic<->IPC mirror descriptors so we stay clean & DRY.
struct BoolBind {
  const char* name;
  std::atomic<uint32_t> AcfaFoundationBridge::*member;
  const char* desc;
  bool cur = false;
  bool prev = false;
};

struct IntBind {
  const char* name;
  std::atomic<uint32_t> AcfaFoundationBridge::*member;
  int min_v;
  int max_v;
  const char* desc;
  int cur = 0;
  int prev = 0;
};

struct FloatBind {
  const char* name;
  std::atomic<float> AcfaFoundationBridge::*member;
  float min_v;
  float max_v;
  const char* desc;
  float cur = 0.0f;
  float prev = 0.0f;
};

struct WorkbenchState {
  std::atomic<bool> running{false};
  std::atomic<uint64_t> capture_counter{0};
  std::atomic<uint64_t> pin_counter{0};
  rex::ui::IUISystem* ui = nullptr;
  std::thread sync_thread;
  bool bridge_pulled = false;
  uint64_t last_timing_frame = 0;

  std::vector<BoolBind> bools = {
      {"gtao_enabled", &AcfaFoundationBridge::gtao_enabled, "Bitmask GTAO"},
      {"gtao_half_res", &AcfaFoundationBridge::gtao_half_res, "GTAO half-resolution"},
      {"contact_shadow_enabled", &AcfaFoundationBridge::contact_shadow_enabled, "Screen-space contact shadows"},
      {"shadow_override_enabled", &AcfaFoundationBridge::shadow_override_enabled, "CSM shadow cascade upgrade"},
      {"shadow_pancaking_enabled", &AcfaFoundationBridge::shadow_pancaking_enabled, "Shadow pancaking"},
      {"gi_enabled", &AcfaFoundationBridge::gi_enabled, "Global Illumination enable (RUBICON-GI or DXR 1.1 RTGI)"},
      {"rtgi_reference_mode", &AcfaFoundationBridge::rtgi_reference_mode, "DXR 1.1 RTGI 1024-ray reference mode (slow)"},
      {"gi_csm_seed_enabled", &AcfaFoundationBridge::gi_csm_seed_enabled, "GI CSM direct-sun seed"},
      {"gi_checkerboard_enabled", &AcfaFoundationBridge::gi_checkerboard_enabled, "GI 120Hz checkerboard"},
      {"gbuf_enabled", &AcfaFoundationBridge::gbuf_enabled, "Host G-Buffer (Albedo+Bumped Normal)"},
      {"volfog_enabled", &AcfaFoundationBridge::volfog_enabled, "Volumetric fog / light shafts"},
      {"volfog_froxel_enabled", &AcfaFoundationBridge::volfog_froxel_enabled, "3D Froxel VolFog"},
      {"ggx_enabled", &AcfaFoundationBridge::ggx_enabled, "GGX specular + Hammon diffuse"},
      {"ggx_water_enabled", &AcfaFoundationBridge::ggx_water_enabled, "GGX water sun specular"},
      {"synth_normal_enabled", &AcfaFoundationBridge::synth_normal_enabled, "Synthetic normal maps (Auto-BC5)"},
      {"synth_normal_neural_enabled", &AcfaFoundationBridge::synth_normal_neural_enabled, "DirectML neural normal refiner"},
      {"synth_spec_neural_enabled", &AcfaFoundationBridge::synth_spec_neural_enabled, "DirectML neural GGX specular refiner"},
      {"smaa_enabled", &AcfaFoundationBridge::smaa_enabled, "SMAA 1x morphological AA"},
      {"image_grade_enabled", &AcfaFoundationBridge::image_grade_enabled, "Post-tonemap image grading"},
      {"zprepass_enabled", &AcfaFoundationBridge::zprepass_enabled, "Host Z-Prepass"},
      {"shadow_mask_enabled", &AcfaFoundationBridge::shadow_mask_enabled, "8x8 compute shadow mask"},
      {"rt_shadow_dynamic_actors", &AcfaFoundationBridge::rt_shadow_dynamic_actors, "DXR dynamic actors (NEXT/MT/turrets)"},
      {"rt_shadow_denoise_enabled", &AcfaFoundationBridge::rt_shadow_denoise_enabled, "DXR spatiotemporal shadow denoiser"},
      {"rt_shadow_flip_sun", &AcfaFoundationBridge::rt_shadow_flip_sun, "DXR invert sun direction"},
      {"rt_shadow_bypass_guest_csm", &AcfaFoundationBridge::rt_shadow_bypass_guest_csm, "Bypass guest 4-cascade CSM when DXR/VSM active"},
      {"vsm_static_cache_enabled", &AcfaFoundationBridge::vsm_static_cache_enabled, "VSM cache static shadow pages across frames"},
      {"vsm_debug_page_grid", &AcfaFoundationBridge::vsm_debug_page_grid, "VSM draw page borders in Debug View 35"},
      {"planar_reflection_half_res", &AcfaFoundationBridge::planar_reflection_half_res, "640x360 half-res planar water reflection"},
      {"planar_reflect_all_mappieces", &AcfaFoundationBridge::planar_reflect_all_mappieces, "Reflect all MapPieces, Buildings, Objects & Enemies in planar water"},
      {"perf_show_mini_hud", &AcfaFoundationBridge::perf_show_mini_hud, "Corner mini perf HUD"},
      {"request_frame_dump", &AcfaFoundationBridge::request_frame_dump, "Trigger 1-frame dump to out/acfa_frame_dump.txt"},
      {"request_perf_dump", &AcfaFoundationBridge::request_perf_dump, "Append 1-frame perf profile to out/acfa_perf_profile.txt"},
      {"sfx_upsample_enabled", &AcfaFoundationBridge::sfx_upsample_enabled, "Smooth 4-tap bicubic SFX/particle upsampling"},
      {"terrain_tess_enabled", &AcfaFoundationBridge::terrain_tess_enabled, "Hardware landscape tessellation enable"},
      {"terrain_tess_wireframe", &AcfaFoundationBridge::terrain_tess_wireframe, "Wireframe overlay on tessellated terrain"},
      {"terrain_tess_shadow_subdiv", &AcfaFoundationBridge::terrain_tess_shadow_subdiv, "2x Phong shadow caster alignment for terrain"},
      {"rtao_half_res", &AcfaFoundationBridge::rtao_half_res, "Half-res DXR 1.1 RTAO with bilateral upsample"},
      {"refl_half_res", &AcfaFoundationBridge::refl_half_res, "Half-res reflections with bilateral upsample"},
      {"water_tess_enabled", &AcfaFoundationBridge::water_tess_enabled, "Dynamic 3D Gerstner ocean water tessellation"},
      {"bloom_use_mission_tint", &AcfaFoundationBridge::bloom_use_mission_tint, "Use live AC:FA mission PS c110 bloom color tint & fade gate"},
      {"auto_exp_use_mission_key", &AcfaFoundationBridge::auto_exp_use_mission_key, "Preserve AC:FA mission PS c105.x middle-grey key on tf5 maps"},
      {"auto_exp_highlight_rolloff", &AcfaFoundationBridge::auto_exp_highlight_rolloff, "GGX hue-preserving highlight shoulder roll-off on non-tf5 maps"},
      {"disable_motion_blur", &AcfaFoundationBridge::disable_motion_blur, "Disable AC:FA native CameraBlur_PS camera motion blur"},
      {"disable_zoom_blur", &AcfaFoundationBridge::disable_zoom_blur, "Disable AC:FA boost radial blur (ZoomBlur)"},
      {"disable_sfx_blur", &AcfaFoundationBridge::disable_sfx_blur, "Disable AC:FA SFX radial/boost blur (Sfx_Blur)"},
      {"disable_dof", &AcfaFoundationBridge::disable_dof, "Disable AC:FA Depth of Field + Mirage"},
      {"disable_film_grain", &AcfaFoundationBridge::disable_film_grain, "Disable AC:FA OldFilm grain with exposure compensation"},
      {"disable_native_fill_light", &AcfaFoundationBridge::disable_native_fill_light, "Zero AC:FA native directional fill light (PS c68) in guest pixel shaders"},
      {"disable_native_point_lights", &AcfaFoundationBridge::disable_native_point_lights, "Mask AC:FA native pixel-shader point lights (PS b128..b135)"},
      {"show_pointlight_globes", &AcfaFoundationBridge::show_pointlight_globes, "Draw 3D green wireframe globes for point lights in game"},
      {"fplus_capture_native_lights", &AcfaFoundationBridge::fplus_capture_native_lights, "Capture non-overridden native point lights into Forward+"},
      {"fplus_shadow_blur_enabled", &AcfaFoundationBridge::fplus_shadow_blur_enabled, "Depth-aware bilateral soft penumbra filter for local pointlight shadows"},
      {"fplus_shadow_volfog", &AcfaFoundationBridge::fplus_shadow_volfog, "DXR local pointlight shadows inside Froxel volumetric fog"},
      {"space_sky_enabled", &AcfaFoundationBridge::space_sky_enabled, "Real-Space Observatory skybox (ICRS J2000 <-> Galactic)"},
      {"space_sky_replace_vanilla", &AcfaFoundationBridge::space_sky_replace_vanilla, "Skip vanilla skybox dome so Space Sky renders on outdoor maps too"},
      {"space_sky_use_live_utc", &AcfaFoundationBridge::space_sky_use_live_utc, "Use real system UTC clock for sidereal sky rotation"},
      {"space_sky_use_3d_parallax", &AcfaFoundationBridge::space_sky_use_3d_parallax, "Enable true 3D Galactic parsec parallax"},
      {"space_sky_diffraction_spikes", &AcfaFoundationBridge::space_sky_diffraction_spikes, "Optical 4-point diffraction spikes on bright stars"},
      {"space_sky_coord_grid", &AcfaFoundationBridge::space_sky_coord_grid, "ICRS J2000 + Galactic Equator debug grid overlay"},
      {"space_sky_dof_auto", &AcfaFoundationBridge::space_sky_dof_auto, "Auto-couple Space Sky blur to AC:FA live far-field DoF"},
  };

  std::vector<IntBind> ints = {
      {"ao_backend_mode", &AcfaFoundationBridge::ao_backend_mode, 0, 1,
       "0=Bitmask GTAO, 1=DXR 1.1 RTAO (AC:FA Dual-Band)"},
      {"gi_backend_mode", &AcfaFoundationBridge::gi_backend_mode, 0, 1,
       "0=RUBICON-GI (World Hash-Grid+Sweep), 1=DXR 1.1 RTGI (Screen-Probe L1-SH)"},
      {"rtgi_quality", &AcfaFoundationBridge::rtgi_quality, 0, 2,
       "DXR 1.1 RTGI quality: 0=Perf (Half-Res 16r), 1=Balanced (Full-Res 16r), 2=High (Full-Res 32r)"},
      {"rtgi_composite_mode", &AcfaFoundationBridge::rtgi_composite_mode, 0, 1,
       "DXR 1.1 RTGI composite: 0=Replace Native Ambient, 1=Additive Bounce Only"},
      {"rtgi_debug_mode", &AcfaFoundationBridge::rtgi_debug_mode, 0, 3,
       "DXR 1.1 RTGI debug: 0=Normal, 1=Hit-Tier Overlay, 2=White-Sky Furnace, 3=Geom Sky Vis"},
      {"refl_backend_mode", &AcfaFoundationBridge::refl_backend_mode, 0, 2,
       "0=Off, 1=Stochastic Hi-Z SSR (Raster), 2=DXR 1.1 Inline RTR"},
      {"rtr_debug_mode", &AcfaFoundationBridge::rtr_debug_mode, 0, 4,
       "DXR 1.1 RTR debug: 0=Normal, 1=ForceTier2, 2=Tier2Normal, 3=Tier2Albedo, 4=TierSplit"},
      {"refl_steps", &AcfaFoundationBridge::refl_steps, 16, 96,
       "Stochastic Hi-Z SSR march steps"},
      {"refl_rays", &AcfaFoundationBridge::refl_rays, 1, 2,
       "Stochastic GGX VNDF rays/px (1 or 2)"},
      {"rtao_samples", &AcfaFoundationBridge::rtao_samples, 2, 8,
       "DXR 1.1 RTAO ray samples per pixel (2=Fast, 4=Balanced, 8=Ultra)"},
      {"fplus_shadow_samples", &AcfaFoundationBridge::fplus_shadow_samples, 1, 4,
       "DXR 1.1 local pointlight shadow rays per pixel (1=Fast, 2=Balanced, 4=Ultra)"},
      {"debug_view", &AcfaFoundationBridge::debug_view, 0,
       static_cast<int>(AcfaFoundationBridge::kDebugViewCount) - 1,
       "0=Off,1=LinZ,2=Normals,3=Grid,4=MV,5=Shadows,8/9=GTAO,14=VolFog,19/20=GI,22=Albedo,23=BumpedN,24=SynthClass,25=WaterRefl,26=UpscalerWipe"},
      {"shadow_filter_mode", &AcfaFoundationBridge::shadow_filter_mode, 0, 2,
       "0=Native3x3,1=HW 5x5 Tent PCF,2=NVIDIA PCSS"},
      {"shadow_backend_mode", &AcfaFoundationBridge::shadow_backend_mode, 0, 2,
       "0=CSM,1=VSM (Raster Clipmap),2=DXR 1.1 RT Shadows"},
      {"vsm_pcf_taps", &AcfaFoundationBridge::vsm_pcf_taps, 1, 12,
       "VSM Vogel disk HW PCF tap count (4/8/12)"},
      {"vsm_max_dirty_pages", &AcfaFoundationBridge::vsm_max_dirty_pages, 16, 256,
       "VSM max dirty physical pages rasterized per frame"},
      {"upscaler_backend", &AcfaFoundationBridge::upscaler_backend, 0, 4,
       "0=Off,1=RUBICON-SR,2=DLSS,3=FSR,4=XeSS"},
      {"upscaler_mode", &AcfaFoundationBridge::upscaler_mode, 0, 3,
       "0=Perf,1=Balanced,2=Quality,3=NativeAA"},
      {"sharpen_mode", &AcfaFoundationBridge::sharpen_mode, 0, 2,
       "0=Off,1=AMD CAS,2=Intelligent"},
      {"bloom_mode", &AcfaFoundationBridge::bloom_mode, 0, 2,
       "0=Original (Vanilla),1=Upgraded HDR (Experimental),2=OG+ Bloom (High-Res Faithful)"},
      {"og_bloom_quality", &AcfaFoundationBridge::og_bloom_quality, 0, 1,
       "OG+ Bloom quality: 0=High (Quarter-Res),1=Ultra (Half-Res)"},
      {"auto_exp_mode", &AcfaFoundationBridge::auto_exp_mode, 0, 1,
       "0=Original (Vanilla),1=GGX Histogram Auto Exposure"},
      {"dof_mode", &AcfaFoundationBridge::dof_mode, 0, 2,
       "0=Original (Vanilla),1=Upgraded Bokeh (Experimental),2=OG+ DoF (High-Res Filtered)"},
      {"dof_quality", &AcfaFoundationBridge::dof_quality, 0, 2,
       "0=Fast (25-tap),1=High (37-tap+Fill),2=Ultra (61-tap+Fill)"},
      {"og_dof_quality", &AcfaFoundationBridge::og_dof_quality, 0, 2,
       "OG+ DoF quality: 0=High (Half 25x25),1=Ultra (Half 37x37),2=Native Full-Res (33x33)"},
      {"volfog_debug_mode", &AcfaFoundationBridge::volfog_debug_mode, 0, 5,
       "0=Final,1=CsmCov,2=Raw3dVis,3=DepthOcc,4=SSOnly,5=WorldGrid"},
      {"synth_spec_mode", &AcfaFoundationBridge::synth_spec_mode, 0, 2,
       "0=Off (Vanilla),1=GGX Neural (World),2=GGX Neural (All)"},
      {"water_aniso_mode", &AcfaFoundationBridge::water_aniso_mode, 0, 4,
       "Ocean water normal map AF: 0=1x,1=2x,2=4x,3=8x,4=16x"},
      {"space_sky_preset", &AcfaFoundationBridge::space_sky_preset, 0, 6,
       "Space Sky viewpoint: 0=GalacticCore,1=EarthUTC,2=Andromeda,3=Orion3D,4=Magellanic,5=Halo+2500pc,6=Custom"},
  };

  std::vector<FloatBind> floats = {
      {"split_pos", &AcfaFoundationBridge::split_pos, 0.0f, 1.0f, "Debug split wipe position"},
      {"synth_spec_rough_blend", &AcfaFoundationBridge::synth_spec_rough_blend, 0.0f, 1.0f, "Neural GGX roughness blend"},
      {"synth_spec_f0_blend", &AcfaFoundationBridge::synth_spec_f0_blend, 0.0f, 1.0f, "Neural GGX specular F0 blend"},
      {"synth_spec_f0_gain", &AcfaFoundationBridge::synth_spec_f0_gain, 0.25f, 2.5f, "Neural GGX specular F0 gain"},
      {"synth_spec_rough_scale", &AcfaFoundationBridge::synth_spec_rough_scale, 0.25f, 2.0f, "Neural GGX roughness scale"},
      {"synth_spec_rough_bias", &AcfaFoundationBridge::synth_spec_rough_bias, -0.4f, 0.4f, "Neural GGX roughness bias"},
      {"gtao_strength", &AcfaFoundationBridge::gtao_strength, 0.0f, 3.0f, "GTAO strength"},
      {"gtao_radius", &AcfaFoundationBridge::gtao_radius, 0.5f, 32.0f, "GTAO world radius"},
      {"gtao_power", &AcfaFoundationBridge::gtao_power, 0.25f, 4.0f, "GTAO power curve"},
      {"rtao_near_radius", &AcfaFoundationBridge::rtao_near_radius, 0.5f, 30.0f, "RTAO near/mech radius (m)"},
      {"rtao_macro_radius", &AcfaFoundationBridge::rtao_macro_radius, 4.0f, 200.0f, "RTAO macro/AF radius (m)"},
      {"rtao_macro_weight", &AcfaFoundationBridge::rtao_macro_weight, 0.0f, 1.0f, "RTAO macro band weight"},
      {"rtao_max_dist", &AcfaFoundationBridge::rtao_max_dist, 200.0f, 15000.0f, "RTAO max distance (m)"},
      {"rtao_falloff_power", &AcfaFoundationBridge::rtao_falloff_power, 0.5f, 4.0f, "RTAO attenuation falloff power"},
      {"rtao_bias_normal", &AcfaFoundationBridge::rtao_bias_normal, 0.01f, 0.50f, "RTAO normal bias (m)"},
      {"rtao_bias_dist_scale", &AcfaFoundationBridge::rtao_bias_dist_scale, 0.0f, 0.01f, "RTAO distance bias scale"},
      {"rtao_temporal_alpha", &AcfaFoundationBridge::rtao_temporal_alpha, 0.04f, 0.50f, "RTAO temporal alpha floor"},
      {"refl_strength", &AcfaFoundationBridge::refl_strength, 0.0f, 2.5f, "Reflections intensity"},
      {"refl_max_roughness", &AcfaFoundationBridge::refl_max_roughness, 0.10f, 0.90f, "Reflections max roughness cutoff"},
      {"refl_fresnel_boost", &AcfaFoundationBridge::refl_fresnel_boost, 0.10f, 3.0f, "Reflections Fresnel boost"},
      {"refl_max_brightness", &AcfaFoundationBridge::refl_max_brightness, 0.25f, 12.0f, "Reflections HDR cap"},
      {"refl_max_dist", &AcfaFoundationBridge::refl_max_dist, 50.0f, 5000.0f, "Reflections max ray distance (m)"},
      {"refl_thickness", &AcfaFoundationBridge::refl_thickness, 0.10f, 3.0f, "SSR thickness (m)"},
      {"refl_temporal_alpha", &AcfaFoundationBridge::refl_temporal_alpha, 0.04f, 0.40f, "Reflections temporal alpha"},
      {"water_wave_height", &AcfaFoundationBridge::water_wave_height, 0.0f, 1.5f, "3D Gerstner ocean wave height (m)"},
      {"water_normal_strength", &AcfaFoundationBridge::water_normal_strength, 0.0f, 2.5f, "Ocean water surface distortion & wave normal strength"},
      {"water_normal_mip_bias", &AcfaFoundationBridge::water_normal_mip_bias, -1.5f, 2.5f, "Ocean water wave normal mip bias"},
      {"water_res_mip_comp", &AcfaFoundationBridge::water_res_mip_comp, 0.0f, 1.0f, "Ocean water resolution mip compensation vs 720p"},
      {"water_planar_refl_strength", &AcfaFoundationBridge::water_planar_refl_strength, 0.0f, 2.0f, "Ocean water planar reflection brightness"},
      {"water_fresnel_power", &AcfaFoundationBridge::water_fresnel_power, 0.25f, 3.0f, "Ocean water Fresnel falloff power"},
      {"water_fresnel_scale", &AcfaFoundationBridge::water_fresnel_scale, 0.0f, 2.0f, "Ocean water planar reflection Fresnel blend scale"},
      {"water_refract_strength", &AcfaFoundationBridge::water_refract_strength, 0.0f, 2.0f, "Ocean water underwater/refraction brightness"},
      {"water_spec_scale", &AcfaFoundationBridge::water_spec_scale, 0.0f, 3.0f, "Ocean water sun specular glint scale"},
      {"contact_shadow_strength", &AcfaFoundationBridge::contact_shadow_strength, 0.0f, 2.0f, "Contact shadow strength"},
      {"shadow_cascade_scale", &AcfaFoundationBridge::shadow_cascade_scale, 0.5f, 4.0f, "CSM cascade scale"},
      {"shadow_c0_split_scale", &AcfaFoundationBridge::shadow_c0_split_scale, 0.25f, 3.0f, "Cascade 0 split scale"},
      {"shadow_darkness_scale", &AcfaFoundationBridge::shadow_darkness_scale, 0.5f, 3.0f, "Shadow darkness scale"},
      {"shadow_pcss_light_size", &AcfaFoundationBridge::shadow_pcss_light_size, 0.001f, 0.05f, "PCSS light size"},
      {"rt_shadow_bias_normal", &AcfaFoundationBridge::rt_shadow_bias_normal, 0.001f, 0.50f, "DXR normal origin bias (m)"},
      {"rt_shadow_bias_dist_scale", &AcfaFoundationBridge::rt_shadow_bias_dist_scale, 0.0f, 0.02f, "DXR distance origin bias"},
      {"vsm_pcf_radius", &AcfaFoundationBridge::vsm_pcf_radius, 0.0f, 4.0f, "VSM Vogel PCF filter radius (texels)"},
      {"vsm_normal_bias", &AcfaFoundationBridge::vsm_normal_bias, 0.05f, 4.0f, "VSM normal bias (texels)"},
      {"vsm_slope_bias", &AcfaFoundationBridge::vsm_slope_bias, 0.0f, 4.0f, "VSM slope bias (texels)"},
      {"gi_intensity", &AcfaFoundationBridge::gi_intensity, 0.0f, 3.0f, "GI intensity"},
      {"gi_near_bounce", &AcfaFoundationBridge::gi_near_bounce, 0.0f, 3.0f, "GI near bounce"},
      {"gi_world_bounce", &AcfaFoundationBridge::gi_world_bounce, 0.0f, 3.0f, "GI world hash bounce"},
      {"gi_sky_rebalance", &AcfaFoundationBridge::gi_sky_rebalance, 0.0f, 1.0f, "GI sky rebalance"},
      {"gi_shadow_lift", &AcfaFoundationBridge::gi_shadow_lift, 0.0f, 1.0f, "GI shadow lift"},
      {"rtgi_max_dist", &AcfaFoundationBridge::rtgi_max_dist, 100.0f, 5000.0f, "RTGI max ray distance (m)"},
      {"rtgi_bias_normal", &AcfaFoundationBridge::rtgi_bias_normal, 0.02f, 0.40f, "RTGI normal origin bias (m)"},
      {"rtgi_bias_dist_scale", &AcfaFoundationBridge::rtgi_bias_dist_scale, 0.0f, 0.01f, "RTGI distance origin bias scale"},
      {"rtgi_temporal_blend", &AcfaFoundationBridge::rtgi_temporal_blend, 0.0f, 0.96f, "RTGI probe temporal blend"},
      {"rtgi_normal_blend", &AcfaFoundationBridge::rtgi_normal_blend, 0.0f, 1.0f, "RTGI bumped detail normal blend"},
      {"rtgi_fog_fade_start", &AcfaFoundationBridge::rtgi_fog_fade_start, 100.0f, 4000.0f, "RTGI fog attenuation start (m)"},
      {"rtgi_fog_fade_end", &AcfaFoundationBridge::rtgi_fog_fade_end, 500.0f, 8000.0f, "RTGI fog attenuation end (m)"},
      {"volfog_density", &AcfaFoundationBridge::volfog_density, 0.00005f, 0.006f, "VolFog density"},
      {"volfog_sun_intensity", &AcfaFoundationBridge::volfog_sun_intensity, 0.0f, 6.0f, "VolFog sun intensity"},
      {"volfog_anisotropy", &AcfaFoundationBridge::volfog_anisotropy, 0.0f, 0.88f, "VolFog Mie g"},
      {"ggx_strength", &AcfaFoundationBridge::ggx_strength, 0.0f, 1.0f, "GGX specular blend"},
      {"ggx_env_strength", &AcfaFoundationBridge::ggx_env_strength, 0.0f, 1.0f, "GGX env split-sum"},
      {"ggx_diffuse_strength", &AcfaFoundationBridge::ggx_diffuse_strength, 0.0f, 1.0f, "Hammon rough diffuse"},
      {"synth_normal_strength", &AcfaFoundationBridge::synth_normal_strength, 0.0f, 4.0f, "Synth normal strength"},
      {"sharpen_strength", &AcfaFoundationBridge::sharpen_strength, 0.0f, 1.0f, "Sharpen strength"},
      {"bloom_intensity", &AcfaFoundationBridge::bloom_intensity, 0.0f, 2.0f, "Upgraded HDR bloom intensity"},
      {"bloom_threshold", &AcfaFoundationBridge::bloom_threshold, 0.05f, 3.0f, "Upgraded HDR bloom threshold"},
      {"bloom_knee", &AcfaFoundationBridge::bloom_knee, 0.05f, 1.0f, "Upgraded HDR bloom soft knee"},
      {"bloom_scatter", &AcfaFoundationBridge::bloom_scatter, 0.25f, 0.92f, "Upgraded HDR bloom octave scatter"},
      {"bloom_radius", &AcfaFoundationBridge::bloom_radius, 0.50f, 2.0f, "Upgraded HDR bloom tent radius"},
      {"bloom_saturation", &AcfaFoundationBridge::bloom_saturation, 0.0f, 2.0f, "Upgraded HDR bloom saturation"},
      {"auto_exp_ev_comp", &AcfaFoundationBridge::auto_exp_ev_comp, -3.0f, 3.0f, "GGX auto exposure EV compensation (stops)"},
      {"auto_exp_key_value", &AcfaFoundationBridge::auto_exp_key_value, 0.05f, 0.60f, "GGX auto exposure middle-grey key"},
      {"auto_exp_min_ev", &AcfaFoundationBridge::auto_exp_min_ev, -6.0f, 0.0f, "GGX auto exposure min EV clamp"},
      {"auto_exp_max_ev", &AcfaFoundationBridge::auto_exp_max_ev, 0.0f, 6.0f, "GGX auto exposure max EV clamp"},
      {"auto_exp_speed_up", &AcfaFoundationBridge::auto_exp_speed_up, 0.2f, 12.0f, "GGX auto exposure bright adapt speed (/s)"},
      {"auto_exp_speed_down", &AcfaFoundationBridge::auto_exp_speed_down, 0.2f, 12.0f, "GGX auto exposure dark adapt speed (/s)"},
      {"auto_exp_low_pct", &AcfaFoundationBridge::auto_exp_low_pct, 0.0f, 0.80f, "GGX auto exposure histogram low percentile"},
      {"auto_exp_high_pct", &AcfaFoundationBridge::auto_exp_high_pct, 0.50f, 0.99f, "GGX auto exposure histogram high percentile"},
      {"auto_exp_center_weight", &AcfaFoundationBridge::auto_exp_center_weight, 0.0f, 1.0f, "GGX auto exposure center metering weight"},
      {"auto_exp_sky_weight", &AcfaFoundationBridge::auto_exp_sky_weight, 0.0f, 1.0f, "GGX auto exposure sky metering weight"},
      {"auto_exp_ggx_spec_reject", &AcfaFoundationBridge::auto_exp_ggx_spec_reject, 0.0f, 1.0f, "GGX auto exposure specular glint rejection"},
      {"auto_exp_shoulder_start", &AcfaFoundationBridge::auto_exp_shoulder_start, 0.50f, 1.40f, "GGX auto exposure highlight shoulder knee"},
      {"dof_intensity_scale", &AcfaFoundationBridge::dof_intensity_scale, 0.0f, 2.5f, "Upgraded DoF overall intensity multiplier"},
      {"dof_near_scale", &AcfaFoundationBridge::dof_near_scale, 0.0f, 2.5f, "Upgraded DoF near-field multiplier"},
      {"dof_far_scale", &AcfaFoundationBridge::dof_far_scale, 0.0f, 2.5f, "Upgraded DoF far-field multiplier"},
      {"dof_focus_dist_scale", &AcfaFoundationBridge::dof_focus_dist_scale, 0.25f, 3.0f, "Upgraded DoF focus plane distance multiplier"},
      {"dof_focus_range_scale", &AcfaFoundationBridge::dof_focus_range_scale, 0.25f, 3.0f, "Upgraded DoF focus transition range multiplier"},
      {"dof_max_radius_px", &AcfaFoundationBridge::dof_max_radius_px, 4.0f, 32.0f, "Upgraded DoF max bokeh radius (1080p px)"},
      {"dof_bokeh_highlight", &AcfaFoundationBridge::dof_bokeh_highlight, 0.0f, 2.5f, "Upgraded DoF HDR bokeh highlight boost"},
      {"og_bloom_karis", &AcfaFoundationBridge::og_bloom_karis, 0.0f, 1.0f, "OG+ Bloom Karis anti-flicker suppression"},
      {"og_bloom_radius", &AcfaFoundationBridge::og_bloom_radius, 0.5f, 1.5f, "OG+ Bloom tent radius smoothness scale"},
      {"og_bloom_intensity", &AcfaFoundationBridge::og_bloom_intensity, 0.5f, 1.5f, "OG+ Bloom faithful intensity multiplier"},
      {"og_dof_radius", &AcfaFoundationBridge::og_dof_radius, 0.35f, 2.5f, "OG+ DoF Gaussian blur spread multiplier"},
      {"og_dof_edge_protect", &AcfaFoundationBridge::og_dof_edge_protect, 0.0f, 1.0f, "OG+ DoF depth-aware silhouette bleeding rejection"},
      {"og_dof_karis", &AcfaFoundationBridge::og_dof_karis, 0.0f, 1.0f, "OG+ DoF Karis anti-shimmer stabilization"},
      {"image_exposure", &AcfaFoundationBridge::image_exposure, 0.25f, 2.5f, "Image exposure"},
      {"image_contrast", &AcfaFoundationBridge::image_contrast, 0.25f, 2.5f, "Image contrast"},
      {"image_saturation", &AcfaFoundationBridge::image_saturation, 0.0f, 2.5f, "Image saturation"},
      {"terrain_tess_max_factor", &AcfaFoundationBridge::terrain_tess_max_factor, 2.0f, 32.0f, "Max terrain tessellation factor"},
      {"terrain_tess_target_px", &AcfaFoundationBridge::terrain_tess_target_px, 6.0f, 32.0f, "Terrain target screen-space tri size (px)"},
      {"terrain_tess_phong_alpha", &AcfaFoundationBridge::terrain_tess_phong_alpha, 0.0f, 1.0f, "Terrain Phong curvature alpha"},
      {"terrain_tess_disp_amp", &AcfaFoundationBridge::terrain_tess_disp_amp, 0.0f, 3.0f, "Terrain world relief amplitude (m)"},
      {"terrain_tess_tex_relief", &AcfaFoundationBridge::terrain_tess_tex_relief, 0.0f, 1.0f, "Terrain texture micro-relief blend"},
      {"terrain_tess_min_extent", &AcfaFoundationBridge::terrain_tess_min_extent, 100.0f, 1000.0f, "Min extent (m) for geometric terrain tier"},
      {"native_fill_light_scale", &AcfaFoundationBridge::native_fill_light_scale, 0.0f, 2.0f, "Multiplier on AC:FA native directional fill light (PS c68)"},
      {"space_sky_obs_lat_deg", &AcfaFoundationBridge::space_sky_obs_lat_deg, -89.9f, 89.9f, "Space Sky observer latitude (deg)"},
      {"space_sky_obs_lon_deg", &AcfaFoundationBridge::space_sky_obs_lon_deg, -180.0f, 180.0f, "Space Sky observer longitude (deg)"},
      {"space_sky_time_scale", &AcfaFoundationBridge::space_sky_time_scale, -30.0f, 30.0f, "Space Sky rotation speed (deg/sec)"},
      {"space_sky_obs_pc_x", &AcfaFoundationBridge::space_sky_obs_pc_x, -5000.0f, 5000.0f, "Space Sky 3D observer X (parsecs)"},
      {"space_sky_obs_pc_y", &AcfaFoundationBridge::space_sky_obs_pc_y, -5000.0f, 5000.0f, "Space Sky 3D observer Y (parsecs)"},
      {"space_sky_obs_pc_z", &AcfaFoundationBridge::space_sky_obs_pc_z, -5000.0f, 5000.0f, "Space Sky 3D observer Z (parsecs)"},
      {"space_sky_world_yaw_deg", &AcfaFoundationBridge::space_sky_world_yaw_deg, -180.0f, 180.0f, "Space Sky map alignment yaw (deg)"},
      {"space_sky_world_pitch_deg", &AcfaFoundationBridge::space_sky_world_pitch_deg, -90.0f, 90.0f, "Space Sky map alignment pitch (deg)"},
      {"space_sky_world_roll_deg", &AcfaFoundationBridge::space_sky_world_roll_deg, -180.0f, 180.0f, "Space Sky map alignment roll (deg)"},
      {"space_sky_exposure", &AcfaFoundationBridge::space_sky_exposure, 0.0f, 6.0f, "Space Sky global HDR exposure"},
      {"space_sky_milkyway_gain", &AcfaFoundationBridge::space_sky_milkyway_gain, 0.0f, 6.0f, "Space Sky ESO Milky Way gain"},
      {"space_sky_dso_gain", &AcfaFoundationBridge::space_sky_dso_gain, 0.0f, 6.0f, "Space Sky deep-sky photography gain"},
      {"space_sky_dso_scale", &AcfaFoundationBridge::space_sky_dso_scale, 0.25f, 4.0f, "Space Sky DSO angular scale (1.0=true)"},
      {"space_sky_star_gain", &AcfaFoundationBridge::space_sky_star_gain, 0.0f, 10.0f, "Space Sky Yale BSC5 star flux gain"},
      {"space_sky_star_size", &AcfaFoundationBridge::space_sky_star_size, 0.4f, 3.0f, "Space Sky analytic star PSF scale"},
      {"space_sky_mag_limit", &AcfaFoundationBridge::space_sky_mag_limit, 1.0f, 8.5f, "Space Sky visual magnitude limit"},
      {"space_sky_saturation", &AcfaFoundationBridge::space_sky_saturation, 0.0f, 2.0f, "Space Sky color saturation"},
      {"space_sky_glass_preserve", &AcfaFoundationBridge::space_sky_glass_preserve, 0.0f, 2.0f, "Glass surface/grime & translucent open-sky preservation"},
      {"space_sky_refl_blend", &AcfaFoundationBridge::space_sky_refl_blend, 0.0f, 2.0f, "SSR / DXR RT window reflection blend over deep space"},
      {"space_sky_glass_fresnel", &AcfaFoundationBridge::space_sky_glass_fresnel, 0.0f, 1.5f, "Physical Schlick Fresnel curve on glass window portals"},
      {"space_sky_glass_transmission", &AcfaFoundationBridge::space_sky_glass_transmission, 0.0f, 1.0f, "Armored glass clarity / deep-space transmission"},
      {"space_sky_glass_tint", &AcfaFoundationBridge::space_sky_glass_tint, -1.0f, 1.0f, "Armored glass optical tint (-1 cool cyan .. +1 warm gold)"},
      {"space_sky_blur", &AcfaFoundationBridge::space_sky_blur, 0.0f, 1.0f, "Optical lens defocus / bokeh blur across MW+DSO+Stars"},
      {"space_sky_parallax", &AcfaFoundationBridge::space_sky_parallax, 0.0f, 2.0f, "3D depth parallax (stars/DSO/MW + glass refraction)"},
      {"space_sky_contrast", &AcfaFoundationBridge::space_sky_contrast, 0.5f, 2.0f, "Deep-space filmic contrast / dust-lane punch"},
      {"space_sky_twinkle", &AcfaFoundationBridge::space_sky_twinkle, 0.0f, 1.0f, "Optional per-star optical scintillation shimmer"},
      {"space_sky_horizon_fade", &AcfaFoundationBridge::space_sky_horizon_fade, 0.0f, 1.0f, "Space Sky nadir fade"},
  };

  void PullFromBridge(const AcfaFoundationBridge& b) {
    for (auto& x : bools) {
      x.cur = x.prev = ((b.*(x.member)).load(std::memory_order_relaxed) != 0u);
    }
    for (auto& x : ints) {
      x.cur = x.prev = static_cast<int>((b.*(x.member)).load(std::memory_order_relaxed));
    }
    for (auto& x : floats) {
      x.cur = x.prev = (b.*(x.member)).load(std::memory_order_relaxed);
    }
    bridge_pulled = true;
  }

  void SyncBidirectional(AcfaFoundationBridge& b) {
    std::lock_guard<std::mutex> ipc_lk(fss::ipc::detail::GetState().data_mtx);
    if (!bridge_pulled) {
      PullFromBridge(b);
      return;
    }
    for (auto& x : bools) {
      if (x.cur != x.prev) {
        (b.*(x.member)).store(x.cur ? 1u : 0u, std::memory_order_relaxed);
        x.prev = x.cur;
      } else {
        x.cur = x.prev = ((b.*(x.member)).load(std::memory_order_relaxed) != 0u);
      }
    }
    for (auto& x : ints) {
      if (x.cur != x.prev) {
        (b.*(x.member)).store(static_cast<uint32_t>(std::max(0, x.cur)), std::memory_order_relaxed);
        x.prev = x.cur;
      } else {
        x.cur = x.prev = static_cast<int>((b.*(x.member)).load(std::memory_order_relaxed));
      }
    }
    for (auto& x : floats) {
      if (std::fabs(x.cur - x.prev) > 1e-6f) {
        (b.*(x.member)).store(x.cur, std::memory_order_relaxed);
        x.prev = x.cur;
      } else {
        x.cur = x.prev = (b.*(x.member)).load(std::memory_order_relaxed);
      }
    }
    if (b.space_sky_enabled.load(std::memory_order_relaxed) != 0u) {
      AcfaSpaceSkyManager::Get().EnsureLoaded(&b);
    }
  }

  HWND ResolveHwnd() const {
    if (!ui) return nullptr;
    auto res = ui->GetNativeWindow();
    if (!res) return nullptr;
    if (res->type == rex::NativeWindow::Type::kWin32 && res->window) {
      return static_cast<HWND>(res->window);
    }
    return nullptr;
  }
};

WorkbenchState& GetWb() {
  static WorkbenchState wb;
  return wb;
}

bool WaitForPixelProbe(uint64_t seq, AcfaPixelProbeResult& out, uint32_t timeout_ms = 400) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (InvokeTryReadPixelProbe(out) && out.seq >= seq) {
      return true;
    }
    Sleep(4);
  }
  return false;
}

bool WaitForGpuFrames(AcfaFoundationBridge* b, uint64_t delta_frames, uint32_t timeout_ms) {
  if (!b) return false;
  const uint64_t start = b->frame_index.load(std::memory_order_relaxed);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (b->frame_index.load(std::memory_order_relaxed) >= start + delta_frames) {
      return true;
    }
    Sleep(2);
  }
  return false;
}

// Resolves a named capture target (e.g. "rtao_raw", "refl", "mv", "shadow_mask", "debug:38")
// into a debug_view index (0..39). Returns -1 if target is empty or "final"/"backbuffer".
int ResolveCaptureTargetDebugView(const std::string& raw_target) {
  if (raw_target.empty()) return -1;
  std::string t = raw_target;
  std::transform(t.begin(), t.end(), t.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (t == "final" || t == "backbuffer" || t == "off" || t == "default") return -1;
  if (t.rfind("debug:", 0) == 0 || t.rfind("view:", 0) == 0) {
    const int idx = std::atoi(t.c_str() + t.find(':') + 1);
    if (idx >= 0 && idx < static_cast<int>(AcfaFoundationBridge::kDebugViewCount)) return idx;
    return -1;
  }
  if (t == "linz" || t == "depth" || t == "linear_z") return 1;
  if (t == "normals" || t == "geo_normals") return 2;
  if (t == "grid" || t == "world_grid") return 3;
  if (t == "mv" || t == "motion" || t == "velocity" || t == "dyn_vel") return 4;
  if (t == "shadows" || t == "shadow_maps") return 5;
  if (t == "scene" || t == "scene_color") return 6;
  if (t == "raw_depth") return 7;
  if (t == "gtao" || t == "gtao_raw" || t == "rtao" || t == "rtao_raw" || t == "ao_raw") return 8;
  if (t == "gtao_blur" || t == "rtao_blur" || t == "ao_blur") return 9;
  if (t == "contact" || t == "contact_shadows") return 11;
  if (t == "reactive" || t == "disocc") return 12;
  if (t == "volfog" || t == "fog") return 14;
  if (t == "smaa_edges") return 16;
  if (t == "gi" || t == "gi_indirect" || t == "rtgi") return 19;
  if (t == "bent_normal" || t == "gi_bent") return 20;
  if (t == "gi_wipe" || t == "rtgi_wipe") return 21;
  if (t == "albedo" || t == "gbuf_albedo") return 22;
  if (t == "bumped_n" || t == "gbuf_normal") return 23;
  if (t == "synth_n" || t == "synth_normal_class") return 24;
  if (t == "water_refl") return 25;
  if (t == "upscaler_wipe") return 26;
  if (t == "reproj_err" || t == "temporal_reproj") return 27;
  if (t == "upscaler_quad") return 28;
  if (t == "mv_drift" || t == "subpixel_mv") return 29;
  if (t == "shadow_mask" || t == "t33") return 30;
  if (t == "rt_shadow" || t == "rt_shadow_raw") return 31;
  if (t == "roughness") return 32;
  if (t == "spec_f0") return 33;
  if (t == "spec_tier") return 34;
  if (t == "vsm" || t == "vsm_grid") return 35;
  if (t == "tess" || t == "terrain_tess") return 36;
  if (t == "gbuf_mat" || t == "mat") return 37;
  if (t == "refl" || t == "reflections" || t == "rtr" || t == "ssr") return 38;
  if (t == "refl_wipe") return 39;
  return -1;
}

bool HasNonFinite(const float* v, int n) noexcept {
  for (int i = 0; i < n; ++i) {
    if (!std::isfinite(v[i])) return true;
  }
  return false;
}

float MaxAbsDiff(const float* a, const float* b, int n) noexcept {
  float m = 0.0f;
  for (int i = 0; i < n; ++i) {
    if (!std::isfinite(a[i]) || !std::isfinite(b[i])) return 9999.0f;
    m = std::max(m, std::fabs(a[i] - b[i]));
  }
  return m;
}

std::string FormatPerPassProbeSummary(const AcfaPixelProbeResult& cur,
                                      const AcfaPixelProbeResult* prev) {
  std::ostringstream oss;
  const bool have_prev = prev && prev->valid && prev->frame_id != cur.frame_id;
  const bool static_z = have_prev && cur.has_depth && prev->has_depth &&
                        std::isfinite(cur.linear_z) && std::isfinite(prev->linear_z) &&
                        std::fabs(cur.linear_z - prev->linear_z) <
                            std::max(0.05f, 0.005f * std::fabs(cur.linear_z));
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "F%llu(jit=%.2f,%.2f tlas=%u rtSh=%u rtao=%u refl=%u gi=%u)",
                static_cast<unsigned long long>(cur.frame_id), cur.jitter_px[0], cur.jitter_px[1],
                cur.tlas_built, cur.rt_shadows_active, cur.rtao_active, cur.refl_active,
                cur.gi_active);
  oss << buf;

  if (cur.has_depth) {
    if (have_prev && prev->has_depth) {
      std::snprintf(buf, sizeof(buf), " Z=%.2f->%.2f%s", prev->linear_z, cur.linear_z,
                    static_z ? "(static)" : "(MOVED)");
    } else {
      std::snprintf(buf, sizeof(buf), " Z=%.2f", cur.linear_z);
    }
    oss << buf;
  }
  const uint32_t m = cur.pass_valid_mask;
  const uint32_t pm = have_prev ? prev->pass_valid_mask : 0u;
  auto tag_jump = [&](bool bad_fp, float diff, float thr) -> const char* {
    if (bad_fp) return " [NaN/Inf!]";
    if (static_z && diff > thr) return " [JUMP!]";
    return "";
  };

  if (m & AcfaPixelProbeResult::kValidGbufMat) {
    std::snprintf(buf, sizeof(buf), " Mat(R=%.2f,F0=%.2f,Gls=%.2f)", cur.gbuf_mat[0],
                  cur.gbuf_mat[1], cur.gbuf_mat[2]);
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidDynVel) {
    const bool bad = HasNonFinite(cur.dyn_vel, 2);
    const float d = (pm & AcfaPixelProbeResult::kValidDynVel)
                        ? MaxAbsDiff(prev->dyn_vel, cur.dyn_vel, 2)
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " MV=(%.4f,%.4f)%s", cur.dyn_vel[0], cur.dyn_vel[1],
                  tag_jump(bad, d, 0.005f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidShadowMask) {
    const float d = (pm & AcfaPixelProbeResult::kValidShadowMask)
                        ? std::fabs(prev->shadow_mask - cur.shadow_mask)
                        : 0.0f;
    if (pm & AcfaPixelProbeResult::kValidShadowMask) {
      std::snprintf(buf, sizeof(buf), " ShMask=%.2f->%.2f%s", prev->shadow_mask, cur.shadow_mask,
                    tag_jump(false, d, 0.08f));
    } else {
      std::snprintf(buf, sizeof(buf), " ShMask=%.2f", cur.shadow_mask);
    }
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidRtShadowRaw) {
    const bool bad = HasNonFinite(cur.rt_shadow_raw, 2);
    const float d = (pm & AcfaPixelProbeResult::kValidRtShadowRaw)
                        ? std::fabs(prev->rt_shadow_raw[0] - cur.rt_shadow_raw[0])
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " RtShRaw=(%.2f,d=%.1f)%s", cur.rt_shadow_raw[0],
                  cur.rt_shadow_raw[1], tag_jump(bad, d, 0.15f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidRtShadowTemp) {
    const bool bad = HasNonFinite(cur.rt_shadow_temp, 4);
    const float d = (pm & AcfaPixelProbeResult::kValidRtShadowTemp)
                        ? std::fabs(prev->rt_shadow_temp[0] - cur.rt_shadow_temp[0])
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " RtShTmp=(%.2f,h=%.1f)%s", cur.rt_shadow_temp[0],
                  cur.rt_shadow_temp[2], tag_jump(bad, d, 0.08f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidRtaoRaw) {
    const bool bad = HasNonFinite(cur.rtao_raw, 2);
    const float d = (pm & AcfaPixelProbeResult::kValidRtaoRaw)
                        ? std::fabs(prev->rtao_raw[0] - cur.rtao_raw[0])
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " RtaoRaw=%.2f%s", cur.rtao_raw[0], tag_jump(bad, d, 0.18f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidRtaoTemp) {
    const bool bad = HasNonFinite(cur.rtao_temp, 4);
    const float d = (pm & AcfaPixelProbeResult::kValidRtaoTemp)
                        ? std::fabs(prev->rtao_temp[0] - cur.rtao_temp[0])
                        : 0.0f;
    if (pm & AcfaPixelProbeResult::kValidRtaoTemp) {
      std::snprintf(buf, sizeof(buf), " RtaoTmp=%.2f->%.2f(h=%.1f)%s", prev->rtao_temp[0],
                    cur.rtao_temp[0], cur.rtao_temp[3], tag_jump(bad, d, 0.06f));
    } else {
      std::snprintf(buf, sizeof(buf), " RtaoTmp=%.2f(h=%.1f)%s", cur.rtao_temp[0], cur.rtao_temp[3],
                    tag_jump(bad, d, 0.06f));
    }
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidAoRaw) {
    const bool bad = HasNonFinite(cur.ao_raw, 2);
    const float d = (pm & AcfaPixelProbeResult::kValidAoRaw)
                        ? std::fabs(prev->ao_raw[0] - cur.ao_raw[0])
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " AoRaw=%.2f%s", cur.ao_raw[0], tag_jump(bad, d, 0.08f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidAoBlurred) {
    const bool bad = HasNonFinite(cur.ao_blurred, 2);
    const float d = (pm & AcfaPixelProbeResult::kValidAoBlurred)
                        ? std::fabs(prev->ao_blurred[0] - cur.ao_blurred[0])
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " AoBlur=%.2f%s", cur.ao_blurred[0], tag_jump(bad, d, 0.06f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidReflRaw) {
    const bool bad = HasNonFinite(cur.refl_raw, 4);
    const float d = (pm & AcfaPixelProbeResult::kValidReflRaw)
                        ? MaxAbsDiff(prev->refl_raw, cur.refl_raw, 3)
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " ReflRaw=(%.2f,%.2f,%.2f,a=%.2f)%s", cur.refl_raw[0],
                  cur.refl_raw[1], cur.refl_raw[2], cur.refl_raw[3], tag_jump(bad, d, 0.25f));
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidReflHit) {
    const bool bad = HasNonFinite(cur.refl_hit, 2);
    std::snprintf(buf, sizeof(buf), " ReflHit=(d=%.1f,c=%.2f)%s", cur.refl_hit[0], cur.refl_hit[1],
                  bad ? " [NaN/Inf!]" : "");
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidReflFinal) {
    const bool bad = HasNonFinite(cur.refl_final, 4);
    const float d = (pm & AcfaPixelProbeResult::kValidReflFinal)
                        ? MaxAbsDiff(prev->refl_final, cur.refl_final, 3)
                        : 0.0f;
    if (pm & AcfaPixelProbeResult::kValidReflFinal) {
      std::snprintf(buf, sizeof(buf), " ReflFin=(%.2f,%.2f,%.2f)->(%.2f,%.2f,%.2f)%s",
                    prev->refl_final[0], prev->refl_final[1], prev->refl_final[2],
                    cur.refl_final[0], cur.refl_final[1], cur.refl_final[2],
                    tag_jump(bad, d, 0.10f));
    } else {
      std::snprintf(buf, sizeof(buf), " ReflFin=(%.2f,%.2f,%.2f)%s", cur.refl_final[0],
                    cur.refl_final[1], cur.refl_final[2], tag_jump(bad, d, 0.10f));
    }
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidGiRaw) {
    const bool bad = HasNonFinite(cur.gi_raw, 4);
    std::snprintf(buf, sizeof(buf), " GiRaw=(%.2f,%.2f,%.2f)%s", cur.gi_raw[0], cur.gi_raw[1],
                  cur.gi_raw[2], bad ? " [NaN/Inf!]" : "");
    oss << buf;
  }
  if (m & AcfaPixelProbeResult::kValidGiTemp) {
    const bool bad = HasNonFinite(cur.gi_temp, 4);
    const float d = (pm & AcfaPixelProbeResult::kValidGiTemp)
                        ? MaxAbsDiff(prev->gi_temp, cur.gi_temp, 3)
                        : 0.0f;
    std::snprintf(buf, sizeof(buf), " GiTmp=(%.2f,%.2f,%.2f)%s", cur.gi_temp[0], cur.gi_temp[1],
                  cur.gi_temp[2], tag_jump(bad, d, 0.08f));
    oss << buf;
  }
  return oss.str();
}

void CaptureTwoFramePixelProbe(float u, float v, AcfaPixelProbeResult& f0, AcfaPixelProbeResult& f1,
                               bool& have_f0, bool& have_f1,
                               const AcfaPixelProbeResult* preprobed = nullptr) {
  have_f0 = false;
  have_f1 = false;
  if (preprobed && preprobed->valid) {
    f0 = *preprobed;
    have_f0 = true;
  } else {
    const uint64_t s0 = RequestLivePixelProbeUv(u, v);
    have_f0 = (s0 != 0) && WaitForPixelProbe(s0, f0, 300);
  }
  if (!have_f0) return;
  WaitForGpuFrames(GetBridge(), 1, 60);
  const uint64_t s1 = RequestLivePixelProbeUv(u, v);
  have_f1 = (s1 != 0) && WaitForPixelProbe(s1, f1, 300);
}

fss::ipc::PixelInfo BuildPixelInfo(int x, int y, const AcfaPixelProbeResult* probe,
                                   const rex::gpu::AcfaPixelHistoryResult* hist = nullptr,
                                   const AcfaPixelProbeResult* prev_probe = nullptr) {
  fss::ipc::PixelInfo info;
  info.x = x;
  info.y = y;

  if (AcfaFoundationBridge* b = GetBridge()) {
    const uint32_t dv = b->debug_view.load(std::memory_order_relaxed);
    const uint32_t sh_backend = b->shadow_backend_mode.load(std::memory_order_relaxed);
    const uint32_t sh_filter = b->shadow_filter_mode.load(std::memory_order_relaxed);
    const uint32_t up = b->upscaler_backend.load(std::memory_order_relaxed);
    const auto msnap = GetLiveMissionSnapshot();
    char pbuf[320];
    std::snprintf(pbuf, sizeof(pbuf),
                  "AcfaFoundation (View=%u, Shadow=%s, Upscaler=%s, NormClass=%s, Stage=%s[%s], Preset=%s)",
                  dv, ShadowBackendName(sh_backend, sh_filter), UpscalerBackendName(up),
                  probe ? NormalClassName(probe->normal_class) : "N/A",
                  msnap.in_mission ? msnap.mission_id.c_str() : "garage",
                  msnap.in_mission ? msnap.map_id.c_str() : "global",
                  msnap.loaded_file_label.c_str());
    info.pass_name = pbuf;
    if (probe && probe->valid) {
      info.pass_name += " | ";
      info.pass_name += FormatPerPassProbeSummary(*probe, prev_probe);
    }
  }

  if (probe && probe->valid) {
    info.ok = true;
    info.linear_z = probe->linear_z;
    info.depth = (probe->has_depth && probe->linear_z < 60000.0f) ? 1.0f : 0.0f;
    for (int i = 0; i < 3; ++i) {
      info.world_pos[i] = probe->world_pos[i];
      info.normal[i] = probe->world_normal[i];
    }
    for (int i = 0; i < 4; ++i) {
      info.color[i] = probe->albedo[i];
    }
    info.draw_id = static_cast<uint32_t>(probe->frame_id & 0xFFFFFFFFu);
  } else {
    info.ok = false;
    info.error = "GPU pixel probe timed out (not in 3D scene or LinearZ/GBuf inactive)";
  }

  if (hist && hist->valid && hist->hit_count > 0u) {
    info.ok = true;
    const auto& last = hist->hits[hist->hit_count - 1u];
    info.draw_id = last.draw_id;
    char hbuf[32];
    std::snprintf(hbuf, sizeof(hbuf), "0x%016llX", static_cast<unsigned long long>(last.vs_hash));
    info.vs_hash = hbuf;
    std::snprintf(hbuf, sizeof(hbuf), "0x%016llX", static_cast<unsigned long long>(last.ps_hash));
    info.ps_hash = hbuf;
    info.shader_hash = info.ps_hash;
    info.bound_textures = last.bound_textures;

    std::ostringstream hoss;
    hoss << "[";
    for (uint32_t i = 0; i < hist->hit_count; ++i) {
      if (i) hoss << ",";
      const auto& d = hist->hits[i];
      char vsb[32], psb[32];
      std::snprintf(vsb, sizeof(vsb), "0x%016llX", static_cast<unsigned long long>(d.vs_hash));
      std::snprintf(psb, sizeof(psb), "0x%016llX", static_cast<unsigned long long>(d.ps_hash));
      hoss << "{\"draw\":" << d.draw_id << ",\"rt\":\"" << d.rt_w << "x" << d.rt_h
           << "\",\"vs\":\"" << vsb << "\",\"ps\":\"" << psb
           << "\",\"tex\":\"" << fss::ipc::detail::JsonEscape(d.bound_textures) << "\"}";
    }
    hoss << "]";
    info.pixel_history_json = hoss.str();
  }
  return info;
}

constexpr const char* kAcfaShaderSlots[] = {
    "acfa_debug_view_cs",
    "acfa_linear_z_hiz_cs",
    "acfa_gtao_trace_cs",
    "acfa_gtao_trace_gi_cs",
    "acfa_gtao_blur_cs",
    "acfa_gtao_blur_v_cs",
    "acfa_gtao_composite_cs",
    "acfa_gtao_composite_inplace_cs",
    "acfa_contact_shadow_cs",
    "acfa_gi_inject_cs",
    "acfa_gi_csm_seed_cs",
    "acfa_gi_hash_resolve_cs",
    "acfa_gi_gather_cs",
    "acfa_gi_temporal_cs",
    "acfa_gi_blur_h_cs",
    "acfa_gi_blur_v_cs",
    "acfa_gi_sweep_seed_cs",
    "acfa_gi_sweep_run_cs",
    "acfa_gi_sweep_resolve_cs",
    "acfa_volfog_inject_cs",
    "acfa_volfog_integrate_cs",
    "acfa_volfog_composite_cs",
    "acfa_froxel_inject_cs",
    "acfa_froxel_sun_sweep_cs",
    "acfa_froxel_inject_rt_cs",
    "acfa_froxel_inject_vsm_cs",
    "acfa_gi_rt_seed_cs",
    "acfa_gi_vsm_seed_cs",
    "acfa_rt_shadow_trace_cs",
    "acfa_rt_shadow_denoise_cs",
    "acfa_rtao_trace_cs",
    "acfa_rtao_temporal_cs",
    "acfa_refl_hdr_pyr_cs",
    "acfa_ssr_trace_cs",
    "acfa_refl_temporal_cs",
    "acfa_refl_spatial_h_cs",
    "acfa_refl_spatial_v_cs",
    "acfa_env_oct_update_cs",
    "acfa_env_oct_mipgen_cs",
    "acfa_rtr_trace_cs",
    "acfa_rtgi_sky_capture_cs",
    "acfa_rtgi_sky_resolve_cs",
    "acfa_rtgi_probe_place_cs",
    "acfa_rtgi_finalize_args_cs",
    "acfa_rtgi_trace_cs",
    "acfa_rtgi_probe_filter_cs",
    "acfa_rtgi_gather_cs",
    "acfa_vsm_dyn_bounds_cs",
    "acfa_vsm_mark_cs",
    "acfa_vsm_alloc_cs",
    "acfa_vsm_cull_inst_cs",
    "acfa_vsm_bin_tris_cs",
    "acfa_vsm_sample_cs",
    "acfa_froxel_integrate_cs",
    "acfa_froxel_sample_cs",
    "acfa_image_grade_cs",
    "acfa_image_grade_inplace_cs",
    "acfa_sharpen_cas_cs",
    "acfa_sharpen_intelligent_cs",
    "acfa_bloom_prefilter_cs",
    "acfa_bloom_downsample_cs",
    "acfa_bloom_upsample_cs",
    "acfa_bloom_composite_cs",
    "acfa_bloom_composite_inplace_cs",
    "acfa_auto_exp_hist_cs",
    "acfa_auto_exp_adapt_cs",
    "acfa_auto_exp_write_tf5_cs",
    "acfa_auto_exp_apply_cs",
    "acfa_auto_exp_apply_inplace_cs",
    "acfa_dof_prefilter_cs",
    "acfa_dof_tile_reduce_cs",
    "acfa_dof_tile_dilate_cs",
    "acfa_dof_gather_cs",
    "acfa_dof_floodfill_cs",
    "acfa_dof_composite_cs",
    "acfa_dof_composite_inplace_cs",
    "acfa_og_bloom_extract_cs",
    "acfa_og_dof_filter_cs",
    "acfa_shadow_mask_cs",
    "acfa_fplus_tile_cull_cs",
    "acfa_fplus_rt_shadow_trace_cs",
    "acfa_fplus_rt_shadow_blur_cs",
    "acfa_rubicon_aa_prep_cs",
    "acfa_rubicon_aa_resolve_cs",
    "acfa_smaa_edges_cs",
    "acfa_smaa_weights_cs",
    "acfa_smaa_blend_cs",
    "acfa_cubemap_capture_face_cs",
    "acfa_cubemap_prefilter_cs",
    "acfa_space_sky_bake_cube_cs",
    "acfa_space_sky_star_clear_cs",
    "acfa_space_sky_star_bin_cs",
    "acfa_space_sky_render_cs",
    "acfa_space_sky_render_inplace_cs",
};

}  // namespace

void StartWorkbenchIpc(rex::ui::IUISystem& ui) {
  auto& wb = GetWb();
  bool expected = false;
  if (!wb.running.compare_exchange_strong(expected, true)) return;
  wb.ui = &ui;

  if (AcfaFoundationBridge* b = GetBridge()) {
    wb.PullFromBridge(*b);
  }

  fss::ipc::Start("acfa", "DX12-ReXGlue");
  fss::ipc::InstallCrashHandler(GetCrashesDirectory().string(), []() -> std::string {
    if (AcfaFoundationBridge* b = GetBridge()) {
      char buf[256];
      std::snprintf(buf, sizeof(buf),
                    "{\"cam\":[%.1f,%.1f,%.1f],\"shadow_mode\":%u,\"upscaler\":%u,\"debug_view\":%u}",
                    b->volfog_cam_x.load(std::memory_order_relaxed),
                    b->volfog_cam_y.load(std::memory_order_relaxed),
                    b->volfog_cam_z.load(std::memory_order_relaxed),
                    b->shadow_filter_mode.load(std::memory_order_relaxed),
                    b->upscaler_backend.load(std::memory_order_relaxed),
                    b->debug_view.load(std::memory_order_relaxed));
      return buf;
    }
    return "{}";
  });
  if (AcfaFoundationBridge* b = GetBridge()) {
    b->gpu_crash_cb.store(
        [](uint32_t hr, const char* summary, const char* dred_json) {
          fss::ipc::WriteCrashBundle("GPU_TDR", hr, summary ? summary : "D3D12 device removed",
                                     dred_json ? dred_json : "{}");
        },
        std::memory_order_release);
  }

  for (auto& x : wb.bools) fss::ipc::RegisterBool(x.name, &x.cur, x.desc);
  for (auto& x : wb.ints) fss::ipc::RegisterInt(x.name, &x.cur, x.min_v, x.max_v, x.desc);
  for (auto& x : wb.floats) fss::ipc::RegisterFloat(x.name, &x.cur, x.min_v, x.max_v, x.desc);

  auto hot_reload_cb = [](const std::string& slot, const std::vector<uint8_t>& bytes,
                          const std::string& /*entry*/,
                          const std::string& /*profile*/) -> fss::ipc::ShaderReloadResult {
    fss::ipc::ShaderReloadResult res;
    AcfaFoundationBridge* b = GetBridge();
    if (!b) {
      res.ok = false;
      res.message = "AcfaFoundationBridge not loaded yet";
      return res;
    }
    const uint64_t seq = InvokeSubmitShaderReload(slot.c_str(), bytes.data(), bytes.size());
    if (seq == 0) {
      res.ok = false;
      res.message = "Shader bytecode rejected (empty or >256 KiB, or D3D12 DLL not ready)";
      return res;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    AcfaShaderReloadStatus st = {};
    while (std::chrono::steady_clock::now() < deadline) {
      if (InvokeTryReadShaderReloadStatus(seq, st)) {
        res.ok = st.ok;
        res.message = st.message;
        return res;
      }
      Sleep(5);
    }
    res.ok = false;
    res.message = "Timed out waiting for AcfaRenderFoundation::OnSwapComposite() to swap PSO";
    return res;
  };
  for (const char* slot_name : kAcfaShaderSlots) {
    fss::ipc::RegisterShaderSlot(slot_name, hot_reload_cb);
  }

  fss::ipc::RegisterFrameCaptureCallback([](const std::string& target,
                                            const std::string& out_path) {
    fss::ipc::FrameCaptureResult r;
    auto& state = GetWb();
    const uint64_t idx = state.capture_counter.fetch_add(1) + 1;
    const std::filesystem::path dest =
        out_path.empty() ? (GetPinsDirectory() / ("frame_" + std::to_string(idx) + ".png"))
                         : std::filesystem::path(out_path);

    // If caller requested a named intermediate debug target (e.g. "rtao_raw", "refl", "mv",
    // "shadow_mask", "debug:38"), temporarily switch debug_view, wait 3 GPU frames, capture,
    // and restore the user's prior debug_view automatically!
    AcfaFoundationBridge* b = GetBridge();
    const int req_dv = ResolveCaptureTargetDebugView(target);
    uint32_t saved_dv = 0;
    bool switched_dv = false;
    if (b && req_dv >= 0) {
      saved_dv = b->debug_view.load(std::memory_order_relaxed);
      if (static_cast<uint32_t>(req_dv) != saved_dv) {
        b->debug_view.store(static_cast<uint32_t>(req_dv), std::memory_order_relaxed);
        switched_dv = true;
        WaitForGpuFrames(b, 3, 250);
      }
    }

    std::string err;
    uint32_t w = 0, h = 0;
    const bool cap_ok = CaptureWindowToPng(state.ResolveHwnd(), dest, w, h, err);

    if (switched_dv && b) {
      b->debug_view.store(saved_dv, std::memory_order_relaxed);
    }

    if (!cap_ok) {
      r.ok = false;
      r.error = err;
      return r;
    }
    r.ok = true;
    r.path = dest.string();
    r.width = w;
    r.height = h;
    r.format = (req_dv >= 0) ? ("PNG:debug_view=" + std::to_string(req_dv)) : "PNG";

    if (b) {
      float vp[16] = {};
      if (TryReadCpuCameraVp(*b, vp)) {
        r.has_inv_view_proj = Invert4x4(vp, r.inv_view_proj);
      }
    }
    return r;
  });

  fss::ipc::RegisterPixelInspector([](int x, int y) {
    auto& state = GetWb();
    HWND hwnd = state.ResolveHwnd();
    int w = 1280, h = 720;
    if (hwnd && IsWindow(hwnd)) {
      RECT rc = {};
      if (GetClientRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
        w = rc.right - rc.left;
        h = rc.bottom - rc.top;
      }
    }
    const float u = std::clamp((static_cast<float>(x) + 0.5f) / static_cast<float>(w), 0.0f, 1.0f);
    const float v = std::clamp((static_cast<float>(y) + 0.5f) / static_cast<float>(h), 0.0f, 1.0f);
    const uint64_t hseq = RequestPixelHistoryUv(u, v);
    AcfaPixelProbeResult probe0 = {};
    AcfaPixelProbeResult probe1 = {};
    bool ok0 = false, ok1 = false;
    CaptureTwoFramePixelProbe(u, v, probe0, probe1, ok0, ok1);
    rex::gpu::AcfaPixelHistoryResult hist = {};
    const bool hok = (hseq != 0) && WaitForPixelHistory(hseq, hist, 400);
    const AcfaPixelProbeResult* cur_p = ok1 ? &probe1 : (ok0 ? &probe0 : nullptr);
    const AcfaPixelProbeResult* prev_p = (ok0 && ok1) ? &probe0 : nullptr;
    return BuildPixelInfo(x, y, cur_p, hok ? &hist : nullptr, prev_p);
  });

  wb.sync_thread = std::thread([] {
    auto& state = GetWb();
    while (state.running.load(std::memory_order_acquire)) {
      if (AcfaFoundationBridge* b = GetBridge()) {
        state.SyncBidirectional(*b);

        const uint64_t fi = b->frame_index.load(std::memory_order_relaxed);
        if (fi != state.last_timing_frame &&
            b->perf_profiler_valid.load(std::memory_order_relaxed) != 0u) {
          state.last_timing_frame = fi;
          fss::ipc::RecordPassTiming("Total GPU", b->gpu_frame_ms_avg.load(std::memory_order_relaxed));
          fss::ipc::RecordPassTiming("Engine GPU", b->perf_engine_total_ms.load(std::memory_order_relaxed));
          fss::ipc::RecordPassTiming("FX GPU", b->perf_fx_total_ms.load(std::memory_order_relaxed));
          fss::ipc::RecordPassTiming("CPU Frame", b->perf_cpu_frame_ms.load(std::memory_order_relaxed));
          fss::ipc::RecordPassTiming("CPU Fence Wait", b->perf_cpu_fence_wait_ms.load(std::memory_order_relaxed));
          for (uint32_t i = 0; i < rex::gpu::kAcfaPerfPassCount; ++i) {
            const float avg = b->perf_pass_avg_ms[i].load(std::memory_order_relaxed);
            if (avg > 0.0005f) {
              fss::ipc::RecordPassTiming(rex::gpu::AcfaPerfPassName(i), avg);
            }
          }
        }
      }
      fss::ipc::PumpOnRenderThread();
      Sleep(16);
    }
  });

  REXSYS_INFO("FSS GPU Workbench IPC started on \\\\.\\pipe\\fss_gpu_ipc_acfa");
}

void StopWorkbenchIpc() {
  auto& wb = GetWb();
  if (!wb.running.exchange(false)) return;
  if (AcfaFoundationBridge* b = GetBridge()) {
    b->gpu_crash_cb.store(nullptr, std::memory_order_release);
  }
  if (wb.sync_thread.joinable()) wb.sync_thread.join();
  fss::ipc::Stop();
  wb.ui = nullptr;
}

bool IsWorkbenchIpcRunning() noexcept {
  return GetWb().running.load(std::memory_order_acquire);
}

uint64_t RequestLivePixelProbeUv(float u, float v) noexcept {
  return InvokeRequestPixelProbe(std::clamp(u, 0.0f, 1.0f), std::clamp(v, 0.0f, 1.0f));
}

bool TryReadLivePixelProbe(AcfaPixelProbeResult& out) noexcept {
  return InvokeTryReadPixelProbe(out);
}

PinArtifactSubmissionResult SubmitPinArtifact(int center_x, int center_y, int radius,
                                              int viewport_w, int viewport_h,
                                              const std::string& user_note,
                                              const AcfaPixelProbeResult* preprobed) {
  PinArtifactSubmissionResult out;
  auto& wb = GetWb();
  AcfaFoundationBridge* b = GetBridge();

  const uint64_t pin_num = wb.pin_counter.fetch_add(1) + 1;
  const auto png_path = GetPinsDirectory() / ("pin_" + std::to_string(pin_num) + ".png");

  std::string cap_err;
  uint32_t cap_w = 0, cap_h = 0;
  const bool cap_ok = CaptureWindowToPng(wb.ResolveHwnd(), png_path, cap_w, cap_h, cap_err, true,
                                         center_x, center_y, radius, viewport_w, viewport_h);

  AcfaPixelProbeResult probe0 = {};
  AcfaPixelProbeResult probe1 = {};
  rex::gpu::AcfaPixelHistoryResult hist = {};
  bool have_probe0 = false;
  bool have_probe1 = false;
  bool have_hist = false;
  const float pin_u = (viewport_w > 0) ? std::clamp((static_cast<float>(center_x) + 0.5f) / static_cast<float>(viewport_w), 0.0f, 1.0f) : 0.5f;
  const float pin_v = (viewport_h > 0) ? std::clamp((static_cast<float>(center_y) + 0.5f) / static_cast<float>(viewport_h), 0.0f, 1.0f) : 0.5f;
  const uint64_t hseq = RequestPixelHistoryUv(pin_u, pin_v);
  if (viewport_w > 0 && viewport_h > 0) {
    CaptureTwoFramePixelProbe(pin_u, pin_v, probe0, probe1, have_probe0, have_probe1, preprobed);
  }
  const AcfaPixelProbeResult* cur_probe = have_probe1 ? &probe1 : (have_probe0 ? &probe0 : nullptr);
  const AcfaPixelProbeResult* prev_probe = (have_probe0 && have_probe1) ? &probe0 : nullptr;

  // Option A: capture 5-frame 256x256 frame-synced temporal strip around pin while GPU pixel history runs!
  const auto strip_path = GetPinsDirectory() / ("pin_" + std::to_string(pin_num) + "_temporal.png");
  double flicker_mean = 0.0, flicker_max = 0.0;
  const bool strip_ok = CaptureTemporalStrip(wb.ResolveHwnd(), strip_path, center_x, center_y,
                                             viewport_w, viewport_h, flicker_mean, flicker_max);
  have_hist = (hseq != 0) && WaitForPixelHistory(hseq, hist, 350);

  std::ostringstream note_oss;
  note_oss << (user_note.empty() ? "(no note)" : user_note);
  if (b) {
    char cbuf[384];
    std::snprintf(
        cbuf, sizeof(cbuf),
        " | Cam=(%.1f,%.1f,%.1f) FOV=%.1fdeg Near=%.2f Far=%.0f RevZ=%u"
        " | Sun=(%.2f,%.2f,%.2f) Splits=[%.0f,%.0f,%.0f,%.0f] Shadow=%s(be=%u) AO=%u Refl=%u"
        " | Upscaler=%s GI=%u GTAO=%u VolFog=%u SynthN=%u",
        b->volfog_cam_x.load(std::memory_order_relaxed),
        b->volfog_cam_y.load(std::memory_order_relaxed),
        b->volfog_cam_z.load(std::memory_order_relaxed),
        b->auto_vfov_deg.load(std::memory_order_relaxed),
        b->auto_near.load(std::memory_order_relaxed),
        b->auto_far.load(std::memory_order_relaxed),
        b->detected_reversed_z.load(std::memory_order_relaxed),
        b->sun_dir_world_x.load(std::memory_order_relaxed),
        b->sun_dir_world_y.load(std::memory_order_relaxed),
        b->sun_dir_world_z.load(std::memory_order_relaxed),
        b->shadow_active_split0.load(std::memory_order_relaxed),
        b->shadow_active_split1.load(std::memory_order_relaxed),
        b->shadow_active_split2.load(std::memory_order_relaxed),
        b->shadow_active_split3.load(std::memory_order_relaxed),
        ShadowFilterName(b->shadow_filter_mode.load(std::memory_order_relaxed)),
        b->shadow_backend_mode.load(std::memory_order_relaxed),
        b->ao_backend_mode.load(std::memory_order_relaxed),
        b->refl_backend_mode.load(std::memory_order_relaxed),
        UpscalerBackendName(b->upscaler_backend.load(std::memory_order_relaxed)),
        b->gi_enabled.load(std::memory_order_relaxed),
        b->gtao_enabled.load(std::memory_order_relaxed),
        b->volfog_enabled.load(std::memory_order_relaxed),
        b->synth_normal_enabled.load(std::memory_order_relaxed));
    note_oss << cbuf;
    if (cur_probe && cur_probe->has_gbuf) {
      char gbuf_str[128];
      std::snprintf(gbuf_str, sizeof(gbuf_str), " | Albedo=(%.2f,%.2f,%.2f) NormClass=%s",
                    cur_probe->albedo[0], cur_probe->albedo[1], cur_probe->albedo[2],
                    NormalClassName(cur_probe->normal_class));
      note_oss << gbuf_str;
    }
    if (cur_probe && cur_probe->valid) {
      note_oss << " | Passes: " << FormatPerPassProbeSummary(*cur_probe, prev_probe);
    }
  }

  fss::ipc::Annotation ann;
  ann.x = center_x;
  ann.y = center_y;
  ann.radius = radius;
  ann.note = note_oss.str();
  ann.screenshot_path = cap_ok ? png_path.string() : "";
  if (strip_ok) {
    ann.temporal_strip_path = strip_path.string();
    ann.temporal_flicker_mean = flicker_mean;
    ann.temporal_flicker_max = flicker_max;
  }
  ann.pixel = BuildPixelInfo(center_x, center_y, cur_probe, have_hist ? &hist : nullptr, prev_probe);

  out.pin_id = fss::ipc::PushAnnotation(std::move(ann));
  out.ok = true;
  out.screenshot_path = cap_ok ? png_path.string() : "";
  out.summary = cap_ok ? ("Pinned #" + std::to_string(out.pin_id) + " -> " + png_path.filename().string())
                       : ("Pinned #" + std::to_string(out.pin_id) + " (no screenshot: " + cap_err + ")");
  REXSYS_INFO("FSS GPU Workbench (ACFA): {}", out.summary);
  return out;
}

}  // namespace acfa

#else

namespace acfa {
void StartWorkbenchIpc(rex::ui::IUISystem&) {}
void StopWorkbenchIpc() {}
bool IsWorkbenchIpcRunning() noexcept { return false; }
uint64_t RequestLivePixelProbeUv(float, float) noexcept { return 0; }
bool TryReadLivePixelProbe(rex::gpu::AcfaPixelProbeResult&) noexcept { return false; }
PinArtifactSubmissionResult SubmitPinArtifact(int, int, int, int, int, const std::string&,
                                              const rex::gpu::AcfaPixelProbeResult*) {
  return {};
}
}  // namespace acfa

#endif
