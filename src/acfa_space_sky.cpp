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
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string_view>
#include <system_error>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

namespace acfa {
namespace {

constexpr uint32_t kDsoSliceSize = 512u;
constexpr uint32_t kMaxDsoSlices = 8u;

struct AcfaStarFileHeader {
  char magic[4];      // "ACST"
  uint32_t version;   // 1
  uint32_t count;     // star count (9096)
  uint32_t stride;    // 32 bytes
  uint32_t reserved[4];
};
static_assert(sizeof(AcfaStarFileHeader) == 32, "AcfaStarFileHeader must be 32 bytes");

#ifdef _WIN32
HMODULE GetD3d12Module() {
  static std::atomic<HMODULE> cached{nullptr};
  if (HMODULE m = cached.load(std::memory_order_acquire)) return m;
  HMODULE mod = GetModuleHandleW(L"rexgpu-xenos-d3d12.dll");
  if (!mod) mod = GetModuleHandleW(L"rexgpu-xenos-d3d12rd.dll");
  if (!mod) mod = GetModuleHandleW(L"rexgpu-xenos-d3d12d.dll");
  if (mod) cached.store(mod, std::memory_order_release);
  return mod;
}

bool InvokeUploadStars(const void* records_32b, uint32_t count) {
  static std::atomic<rex::gpu::AcfaSpaceSkyUploadStarsFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaSpaceSkyUploadStarsFn>(
          GetProcAddress(mod, "AcfaSpaceSkyUploadStars"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(records_32b, count) : false;
}

bool InvokeUploadMilkyWay(uint32_t w, uint32_t h, const uint8_t* rgba8, float hdr_boost,
                          float black_floor) {
  static std::atomic<rex::gpu::AcfaSpaceSkyUploadMilkyWayFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaSpaceSkyUploadMilkyWayFn>(
          GetProcAddress(mod, "AcfaSpaceSkyUploadMilkyWay"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(w, h, rgba8, hdr_boost, black_floor) : false;
}

bool InvokeUploadDsoSlice(const rex::gpu::AcfaSpaceSkyDsoUploadDesc* desc, const uint8_t* rgba8) {
  static std::atomic<rex::gpu::AcfaSpaceSkyUploadDsoSliceFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaSpaceSkyUploadDsoSliceFn>(
          GetProcAddress(mod, "AcfaSpaceSkyUploadDsoSlice"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(desc, rgba8) : false;
}

void InvokeClearAssets() {
  static std::atomic<rex::gpu::AcfaSpaceSkyClearAssetsFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaSpaceSkyClearAssetsFn>(
          GetProcAddress(mod, "AcfaSpaceSkyClearAssets"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  if (fn) fn();
}

// Decodes a JPEG/PNG image via Windows WIC into RGBA8 sRGB.
// If max_fit_square > 0, preserves aspect ratio using Fant scaling and centers inside a
// black-padded (max_fit_square x max_fit_square) canvas so galaxies are never distorted.
bool DecodeImageWicRgba8(IWICImagingFactory* factory, const std::filesystem::path& path,
                         uint32_t max_fit_square, uint32_t& out_w, uint32_t& out_h,
                         std::vector<uint8_t>& out_rgba) {
  if (!factory) return false;
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICBitmapDecoder> decoder;
  HRESULT hr = factory->CreateDecoderFromFilename(
      path.wstring().c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad,
      decoder.GetAddressOf());
  if (FAILED(hr) || !decoder) return false;

  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, frame.GetAddressOf());
  if (FAILED(hr) || !frame) return false;

  UINT src_w = 0, src_h = 0;
  if (FAILED(frame->GetSize(&src_w, &src_h)) || src_w == 0 || src_h == 0) return false;

  ComPtr<IWICBitmapSource> source = frame;
  uint32_t dec_w = src_w;
  uint32_t dec_h = src_h;
  if (max_fit_square > 0u) {
    const double scale =
        static_cast<double>(max_fit_square) / static_cast<double>(std::max(src_w, src_h));
    dec_w = std::clamp(static_cast<uint32_t>(std::lround(src_w * scale)), 1u, max_fit_square);
    dec_h = std::clamp(static_cast<uint32_t>(std::lround(src_h * scale)), 1u, max_fit_square);
    if (dec_w != src_w || dec_h != src_h) {
      ComPtr<IWICBitmapScaler> scaler;
      hr = factory->CreateBitmapScaler(scaler.GetAddressOf());
      if (FAILED(hr) || !scaler) return false;
      hr = scaler->Initialize(frame.Get(), dec_w, dec_h, WICBitmapInterpolationModeFant);
      if (FAILED(hr)) return false;
      source = scaler;
    }
  }

  ComPtr<IWICFormatConverter> converter;
  hr = factory->CreateFormatConverter(converter.GetAddressOf());
  if (FAILED(hr) || !converter) return false;
  hr = converter->Initialize(source.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                             nullptr, 0.0, WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) return false;

  const uint32_t stride = dec_w * 4u;
  std::vector<uint8_t> bgra(static_cast<size_t>(stride) * dec_h);
  hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(bgra.size()), bgra.data());
  if (FAILED(hr)) return false;

  if (max_fit_square > 0u) {
    out_w = max_fit_square;
    out_h = max_fit_square;
    out_rgba.assign(static_cast<size_t>(max_fit_square) * max_fit_square * 4u, 0u);
    for (size_t i = 3u; i < out_rgba.size(); i += 4u) {
      out_rgba[i] = 255u;
    }
    const uint32_t off_x = (max_fit_square - dec_w) / 2u;
    const uint32_t off_y = (max_fit_square - dec_h) / 2u;
    for (uint32_t y = 0; y < dec_h; ++y) {
      const uint8_t* srow = bgra.data() + static_cast<size_t>(y) * stride;
      uint8_t* drow =
          out_rgba.data() +
          (static_cast<size_t>(off_y + y) * max_fit_square + static_cast<size_t>(off_x)) * 4u;
      for (uint32_t x = 0; x < dec_w; ++x) {
        drow[x * 4u + 0u] = srow[x * 4u + 2u];
        drow[x * 4u + 1u] = srow[x * 4u + 1u];
        drow[x * 4u + 2u] = srow[x * 4u + 0u];
        drow[x * 4u + 3u] = 255u;
      }
    }
  } else {
    out_w = dec_w;
    out_h = dec_h;
    out_rgba.resize(bgra.size());
    const size_t px_count = static_cast<size_t>(dec_w) * dec_h;
    for (size_t i = 0; i < px_count; ++i) {
      out_rgba[i * 4u + 0u] = bgra[i * 4u + 2u];
      out_rgba[i * 4u + 1u] = bgra[i * 4u + 1u];
      out_rgba[i * 4u + 2u] = bgra[i * 4u + 0u];
      out_rgba[i * 4u + 3u] = 255u;
    }
  }
  return true;
}
#else
bool InvokeUploadStars(const void*, uint32_t) { return false; }
bool InvokeUploadMilkyWay(uint32_t, uint32_t, const uint8_t*, float, float) { return false; }
bool InvokeUploadDsoSlice(const rex::gpu::AcfaSpaceSkyDsoUploadDesc*, const uint8_t*) {
  return false;
}
void InvokeClearAssets() {}
#endif

std::string TrimStr(std::string_view sv) {
  size_t a = 0;
  size_t b = sv.size();
  while (a < b && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
  return std::string(sv.substr(a, b - a));
}

bool ParseFloatSafe(const std::string& s, float& out) {
  try {
    size_t idx = 0;
    const float v = std::stof(s, &idx);
    if (idx == 0 || !std::isfinite(v)) return false;
    out = v;
    return true;
  } catch (...) {
    return false;
  }
}

struct ParsedDsoEntry {
  uint32_t slice = 0;
  std::string rel_file;
  rex::gpu::AcfaSpaceSkyDsoUploadDesc desc{};
};

std::vector<ParsedDsoEntry> ParseDsoCatalog(const std::filesystem::path& ini_path) {
  std::vector<ParsedDsoEntry> entries;
  std::ifstream in(ini_path);
  if (!in.is_open()) return entries;

  ParsedDsoEntry cur{};
  bool in_section = false;
  auto flush = [&]() {
    if (in_section && !cur.rel_file.empty() && cur.slice < kMaxDsoSlices) {
      cur.desc.slice_index = cur.slice;
      cur.desc.width = kDsoSliceSize;
      cur.desc.height = kDsoSliceSize;
      entries.push_back(cur);
    }
    in_section = false;
    cur = {};
  };

  std::string line;
  while (std::getline(in, line)) {
    std::string t = TrimStr(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') continue;
    if (t.front() == '[' && t.back() == ']') {
      flush();
      const std::string sec = TrimStr(std::string_view(t).substr(1, t.size() - 2));
      if (sec.rfind("dso_", 0) == 0) {
        try {
          const unsigned long idx = std::stoul(sec.substr(4));
          if (idx < kMaxDsoSlices) {
            cur = {};
            cur.slice = static_cast<uint32_t>(idx);
            in_section = true;
          }
        } catch (...) {
        }
      }
      continue;
    }
    if (!in_section) continue;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = TrimStr(std::string_view(t).substr(0, eq));
    const std::string val = TrimStr(std::string_view(t).substr(eq + 1));
    if (key == "file") {
      cur.rel_file = val;
    } else if (key == "ra_deg") {
      ParseFloatSafe(val, cur.desc.ra_deg);
    } else if (key == "dec_deg") {
      ParseFloatSafe(val, cur.desc.dec_deg);
    } else if (key == "ang_deg") {
      ParseFloatSafe(val, cur.desc.ang_deg);
    } else if (key == "pa_deg") {
      ParseFloatSafe(val, cur.desc.pa_deg);
    } else if (key == "dist_pc") {
      ParseFloatSafe(val, cur.desc.dist_pc);
    } else if (key == "hdr_gain") {
      ParseFloatSafe(val, cur.desc.hdr_gain);
    } else if (key == "vignette_inner") {
      ParseFloatSafe(val, cur.desc.vignette_inner);
    } else if (key == "vignette_outer") {
      ParseFloatSafe(val, cur.desc.vignette_outer);
    } else if (key == "black_floor") {
      ParseFloatSafe(val, cur.desc.black_floor);
    }
  }
  flush();
  return entries;
}

}  // namespace

AcfaSpaceSkyManager& AcfaSpaceSkyManager::Get() {
  static AcfaSpaceSkyManager instance;
  return instance;
}

AcfaSpaceSkyManager::~AcfaSpaceSkyManager() {
  if (worker_.joinable()) {
    worker_.join();
  }
}

std::filesystem::path AcfaSpaceSkyManager::GetSpaceSkyDir() const {
  std::error_code ec;
  const auto exe_dir = rex::platform::GetExecutableFolder();
  const auto deployed = exe_dir / "config" / "space_sky";
  if (std::filesystem::is_directory(deployed, ec) && !ec) {
    return deployed;
  }
  ec.clear();
  for (auto cur = exe_dir; !cur.empty();) {
    const auto cand = cur / "config" / "space_sky";
    if (std::filesystem::is_directory(cand, ec) && !ec) {
      return cand;
    }
    ec.clear();
    const auto parent = cur.parent_path();
    if (parent == cur) break;
    cur = parent;
  }
  return deployed;
}

std::string AcfaSpaceSkyManager::GetStatusText() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return status_text_;
}

void AcfaSpaceSkyManager::EnsureLoaded(rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge || bridge->space_sky_enabled.load(std::memory_order_relaxed) == 0u) {
    return;
  }
  if (loaded_.load(std::memory_order_acquire) || loading_.load(std::memory_order_acquire) ||
      attempted_.load(std::memory_order_acquire)) {
    return;
  }
  StartLoadAsync(false);
}

void AcfaSpaceSkyManager::ReloadAssets(rex::gpu::AcfaFoundationBridge* /*bridge*/) {
  if (loading_.load(std::memory_order_acquire)) {
    return;
  }
  StartLoadAsync(true);
}

void AcfaSpaceSkyManager::StartLoadAsync(bool force_clear) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (loading_.load(std::memory_order_relaxed)) {
    return;
  }
  if (worker_.joinable()) {
    worker_.join();
  }
  loading_.store(true, std::memory_order_release);
  attempted_.store(true, std::memory_order_release);
  status_text_ = "Loading real-space catalog & ESO/NASA imagery...";
  worker_ = std::thread([this, force_clear]() { LoadWorker(force_clear); });
}

void AcfaSpaceSkyManager::LoadWorker(bool force_clear) {
  const auto root = GetSpaceSkyDir();
  if (force_clear) {
    InvokeClearAssets();
    loaded_.store(false, std::memory_order_release);
  }

  uint32_t star_count = 0u;
  bool mw_ok = false;
  uint32_t dso_ok = 0u;

  // 1. Load Yale Bright Star Catalog (bsc5.acfastar)
  {
    const auto star_path = root / "bsc5.acfastar";
    std::ifstream in(star_path, std::ios::binary);
    if (in.is_open()) {
      AcfaStarFileHeader hdr{};
      in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
      if (in.good() && std::memcmp(hdr.magic, "ACST", 4) == 0 && hdr.version == 1u &&
          hdr.stride == 32u && hdr.count > 0u && hdr.count <= 100000u) {
        std::vector<uint8_t> recs(static_cast<size_t>(hdr.count) * 32u);
        in.read(reinterpret_cast<char*>(recs.data()),
                static_cast<std::streamsize>(recs.size()));
        if (in.good() && InvokeUploadStars(recs.data(), hdr.count)) {
          star_count = hdr.count;
        }
      }
    }
  }

#ifdef _WIN32
  const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool need_uninit = SUCCEEDED(co_hr);
  Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
  if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                 IID_PPV_ARGS(factory.GetAddressOf()))) &&
      factory) {
    // 2. Load Official ESO eso0932a 360 deg Milky Way Panorama
    {
      const auto mw_path = root / "milkyway_eso0932a.jpg";
      uint32_t mw_w = 0, mw_h = 0;
      std::vector<uint8_t> mw_rgba;
      if (DecodeImageWicRgba8(factory.Get(), mw_path, 0u, mw_w, mw_h, mw_rgba)) {
        mw_ok = InvokeUploadMilkyWay(mw_w, mw_h, mw_rgba.data(), 0.85f, 0.0025f);
      }
    }

    // 3. Load Official NASA/STScI/ESO Deep-Sky Photography Catalog (512x512 aspect-preserved)
    {
      const auto dso_entries = ParseDsoCatalog(root / "deepsky_catalog.ini");
      for (const auto& entry : dso_entries) {
        const auto img_path = root / entry.rel_file;
        uint32_t dw = 0, dh = 0;
        std::vector<uint8_t> dso_rgba;
        if (DecodeImageWicRgba8(factory.Get(), img_path, kDsoSliceSize, dw, dh, dso_rgba) &&
            dw == kDsoSliceSize && dh == kDsoSliceSize) {
          if (InvokeUploadDsoSlice(&entry.desc, dso_rgba.data())) {
            ++dso_ok;
          }
        }
      }
    }
  }
  if (need_uninit) {
    CoUninitialize();
  }
#endif

  {
    std::lock_guard<std::mutex> lk(mtx_);
    std::ostringstream oss;
    if (star_count == 0u && !mw_ok && dso_ok == 0u) {
      oss << "Missing assets in " << root.generic_string();
    } else {
      oss << "Ready: " << star_count << " BSC5 stars | MilkyWay=" << (mw_ok ? "ESO0932a" : "Analytic")
          << " | " << dso_ok << " DSO photos";
    }
    status_text_ = oss.str();
  }
  REXSYS_INFO("AcfaSpaceSky: {} (dir={})", GetStatusText(), root.generic_string());
  loaded_.store(star_count > 0u || mw_ok || dso_ok > 0u, std::memory_order_release);
  loading_.store(false, std::memory_order_release);
}

}  // namespace acfa
