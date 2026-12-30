#include "acfa_cubemaps.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

namespace acfa {
namespace {

constexpr uint32_t kCubeRes = rex::gpu::AcfaCubemapProbeSnapshot::kCubeResolution;  // 512
constexpr uint32_t kCubeTotalPixels = kCubeRes * kCubeRes * 6u;

struct AcfaCubeFileHeader {
  char magic[4];       // "ACCM"
  uint32_t version;    // 1
  uint32_t resolution; // 512
  uint32_t format;     // 1 = DXGI_FORMAT_R11G11B10_FLOAT
  uint32_t face_count; // 6
  uint32_t reserved[3];
};
static_assert(sizeof(AcfaCubeFileHeader) == 32, "AcfaCubeFileHeader must be 32 bytes");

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

bool InvokeCubemapUploadSlot(uint32_t slot, uint32_t res, const uint32_t* pixels,
                             uint32_t count) {
  static std::atomic<rex::gpu::AcfaCubemapUploadSlotFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaCubemapUploadSlotFn>(
          GetProcAddress(mod, "AcfaCubemapUploadSlot"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(slot, res, pixels, count) : false;
}

void InvokeCubemapClearSlot(uint32_t slot) {
  static std::atomic<rex::gpu::AcfaCubemapClearSlotFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaCubemapClearSlotFn>(
          GetProcAddress(mod, "AcfaCubemapClearSlot"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  if (fn) fn(slot);
}

bool InvokeCubemapCopyCaptured(uint64_t done_seq, uint32_t* out_res, uint32_t* out_pixels,
                               uint32_t max_pixels) {
  static std::atomic<rex::gpu::AcfaCubemapCopyCapturedFn> fn_cache{nullptr};
  auto fn = fn_cache.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaCubemapCopyCapturedFn>(
          GetProcAddress(mod, "AcfaCubemapCopyCaptured"));
      if (fn) fn_cache.store(fn, std::memory_order_release);
    }
  }
  return fn ? fn(done_seq, out_res, out_pixels, max_pixels) : false;
}
#else
bool InvokeCubemapUploadSlot(uint32_t, uint32_t, const uint32_t*, uint32_t) { return false; }
void InvokeCubemapClearSlot(uint32_t) {}
bool InvokeCubemapCopyCaptured(uint64_t, uint32_t*, uint32_t*, uint32_t) { return false; }
#endif

std::string TrimStr(std::string_view sv) {
  size_t a = 0;
  size_t b = sv.size();
  while (a < b && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
  return std::string(sv.substr(a, b - a));
}

std::string SanitizeFilename(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (unsigned char c : raw) {
    if (std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
    } else if (c == ' ' || c == '-' || c == '_') {
      if (!out.empty() && out.back() != '_') out.push_back('_');
    }
  }
  while (!out.empty() && out.back() == '_') out.pop_back();
  if (out.empty()) out = "cubemap";
  if (out.size() > 64) out.resize(64);
  return out;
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

bool ParseI64Safe(const std::string& s, int64_t& out) {
  try {
    size_t idx = 0;
    const int64_t v = std::stoll(s, &idx, 10);
    if (idx == 0) return false;
    out = v;
    return true;
  } catch (...) {
    return false;
  }
}

std::filesystem::path FindConfigRootDir() {
  std::error_code ec;
  const auto exe_dir = rex::platform::GetExecutableFolder();
  for (auto current = exe_dir; !current.empty();) {
    const bool has_manifest =
        std::filesystem::is_regular_file(current / "acfa_manifest.toml", ec) && !ec;
    ec.clear();
    if (has_manifest) {
      return current / "config";
    }
    const auto parent = current.parent_path();
    if (parent == current) break;
    current = parent;
  }
  return exe_dir / "config";
}

bool AtomicRenameFile(const std::filesystem::path& tmp_path, const std::filesystem::path& dst) {
  std::error_code ec;
#ifdef _WIN32
  if (!MoveFileExW(tmp_path.c_str(), dst.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
  return true;
#else
  std::filesystem::rename(tmp_path, dst, ec);
  if (ec) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
  return true;
#endif
}

bool WriteCubeBinaryFile(const std::filesystem::path& path, uint32_t res,
                         const std::vector<uint32_t>& pixels) {
  if (res != kCubeRes || pixels.size() != kCubeTotalPixels) {
    return false;
  }
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  auto tmp = path;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    AcfaCubeFileHeader hdr{};
    hdr.magic[0] = 'A';
    hdr.magic[1] = 'C';
    hdr.magic[2] = 'C';
    hdr.magic[3] = 'M';
    hdr.version = 1u;
    hdr.resolution = res;
    hdr.format = 1u;
    hdr.face_count = 6u;
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    out.write(reinterpret_cast<const char*>(pixels.data()),
              static_cast<std::streamsize>(pixels.size() * sizeof(uint32_t)));
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  return AtomicRenameFile(tmp, path);
}

bool ReadCubeBinaryFile(const std::filesystem::path& path, std::vector<uint32_t>& out_pixels) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return false;
  AcfaCubeFileHeader hdr{};
  in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
  if (!in.good() || std::memcmp(hdr.magic, "ACCM", 4) != 0 || hdr.version != 1u ||
      hdr.resolution != kCubeRes || hdr.format != 1u || hdr.face_count != 6u) {
    return false;
  }
  out_pixels.resize(kCubeTotalPixels);
  in.read(reinterpret_cast<char*>(out_pixels.data()),
          static_cast<std::streamsize>(out_pixels.size() * sizeof(uint32_t)));
  return in.good();
}

}  // namespace

AcfaCubemapManager& AcfaCubemapManager::Get() {
  static AcfaCubemapManager instance;
  return instance;
}

std::filesystem::path AcfaCubemapManager::GetCubemapsDir() const {
  return FindConfigRootDir() / "cubemaps";
}

std::filesystem::path AcfaCubemapManager::GetCatalogIniPath() const {
  return GetCubemapsDir() / "cubemaps.ini";
}

void AcfaCubemapManager::EnsureLoaded(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (loaded_) return;
  loaded_ = true;
  LoadCatalogLocked();
  PublishProbesLocked(bridge);
}

bool AcfaCubemapManager::ReloadCatalog(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  loaded_ = true;
  const bool ok = LoadCatalogLocked();
  PublishProbesLocked(bridge);
  return ok;
}

bool AcfaCubemapManager::LoadCatalogLocked() {
  entries_.clear();
  const auto path = GetCatalogIniPath();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return false;
  }
  std::ifstream in(path);
  if (!in.is_open()) return false;

  SavedCubemapEntry cur{};
  bool in_section = false;
  auto flush = [&]() {
    if (in_section && !cur.name.empty() && !cur.file_rel_path.empty()) {
      entries_.push_back(cur);
    }
    cur = SavedCubemapEntry{};
    in_section = false;
  };

  std::string line;
  while (std::getline(in, line)) {
    const std::string t = TrimStr(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') continue;
    if (t.front() == '[' && t.back() == ']') {
      flush();
      in_section = true;
      continue;
    }
    if (!in_section) continue;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = TrimStr(t.substr(0, eq));
    const std::string v = TrimStr(t.substr(eq + 1));

    if (k == "name") cur.name = v;
    else if (k == "map_id") cur.map_id = v;
    else if (k == "map_name") cur.map_name = v;
    else if (k == "created_utc") ParseI64Safe(v, cur.created_utc);
    else if (k == "file") cur.file_rel_path = v;
    else if (k == "probe_x") ParseFloatSafe(v, cur.probe_pos[0]);
    else if (k == "probe_y") ParseFloatSafe(v, cur.probe_pos[1]);
    else if (k == "probe_z") ParseFloatSafe(v, cur.probe_pos[2]);
    else if (k == "box_cx") ParseFloatSafe(v, cur.box_center[0]);
    else if (k == "box_cy") ParseFloatSafe(v, cur.box_center[1]);
    else if (k == "box_cz") ParseFloatSafe(v, cur.box_center[2]);
    else if (k == "box_ex") ParseFloatSafe(v, cur.box_extents[0]);
    else if (k == "box_ey") ParseFloatSafe(v, cur.box_extents[1]);
    else if (k == "box_ez") ParseFloatSafe(v, cur.box_extents[2]);
    else if (k == "box_yaw_deg") ParseFloatSafe(v, cur.box_yaw_deg);
    else if (k == "edge_fade") ParseFloatSafe(v, cur.edge_fade);
  }
  flush();
  REXLOG_INFO("AcfaCubemaps: loaded {} saved cubemap(s) from {}", entries_.size(),
              path.generic_string());
  return true;
}

bool AcfaCubemapManager::SaveCatalogLocked() const {
  const auto path = GetCatalogIniPath();
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  auto tmp = path;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;
    out << "# Armored Core: For Answer - Authorable BPCEM Cubemaps Catalog\n\n";
    out << std::fixed << std::setprecision(4);
    for (size_t i = 0; i < entries_.size(); ++i) {
      const auto& c = entries_[i];
      out << "[cubemap_" << i << "]\n";
      out << "name=" << c.name << "\n";
      out << "map_id=" << c.map_id << "\n";
      out << "map_name=" << c.map_name << "\n";
      out << "created_utc=" << c.created_utc << "\n";
      out << "file=" << c.file_rel_path << "\n";
      out << "probe_x=" << c.probe_pos[0] << "\n";
      out << "probe_y=" << c.probe_pos[1] << "\n";
      out << "probe_z=" << c.probe_pos[2] << "\n";
      out << "box_cx=" << c.box_center[0] << "\n";
      out << "box_cy=" << c.box_center[1] << "\n";
      out << "box_cz=" << c.box_center[2] << "\n";
      out << "box_ex=" << c.box_extents[0] << "\n";
      out << "box_ey=" << c.box_extents[1] << "\n";
      out << "box_ez=" << c.box_extents[2] << "\n";
      out << "box_yaw_deg=" << c.box_yaw_deg << "\n";
      out << "edge_fade=" << c.edge_fade << "\n\n";
    }
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }
  return AtomicRenameFile(tmp, path);
}

std::vector<SavedCubemapEntry> AcfaCubemapManager::GetAllSortedByRecency() const {
  std::lock_guard<std::mutex> lk(mtx_);
  std::vector<SavedCubemapEntry> out = entries_;
  std::stable_sort(out.begin(), out.end(),
                   [](const SavedCubemapEntry& a, const SavedCubemapEntry& b) {
                     return a.created_utc > b.created_utc;
                   });
  return out;
}

bool AcfaCubemapManager::FindByName(const std::string& name, SavedCubemapEntry& out) const {
  std::lock_guard<std::mutex> lk(mtx_);
  for (const auto& e : entries_) {
    if (e.name == name) {
      out = e;
      return true;
    }
  }
  return false;
}

size_t AcfaCubemapManager::GetCount() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return entries_.size();
}

uint64_t AcfaCubemapManager::StartCaptureAt(const float pos[3],
                                            rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge || !pos) return 0u;
  bridge->cubemap_capture_pos_x.store(pos[0], std::memory_order_relaxed);
  bridge->cubemap_capture_pos_y.store(pos[1], std::memory_order_relaxed);
  bridge->cubemap_capture_pos_z.store(pos[2], std::memory_order_relaxed);
  bridge->cubemap_capture_failed.store(0u, std::memory_order_relaxed);
  return bridge->cubemap_capture_req_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

bool AcfaCubemapManager::IsCaptureFinished(uint64_t req_seq,
                                           rex::gpu::AcfaFoundationBridge* bridge,
                                           bool& out_failed) const {
  out_failed = false;
  if (!bridge || req_seq == 0u) return false;
  const uint64_t done = bridge->cubemap_capture_done_seq.load(std::memory_order_acquire);
  if (done < req_seq) return false;
  if (bridge->cubemap_capture_active.load(std::memory_order_acquire) != 0u) return false;
  out_failed = (bridge->cubemap_capture_failed.load(std::memory_order_relaxed) != 0u);
  return true;
}

uint8_t AcfaCubemapManager::UploadPixelsLocked(const SavedCubemapEntry& entry,
                                               const std::vector<uint32_t>& pixels,
                                               rex::gpu::AcfaFoundationBridge* bridge) {
  constexpr uint32_t kMax = rex::gpu::AcfaCubemapProbeSnapshot::kMaxProbes;
  uint32_t target_slot = kMax;

  // Reuse existing slot if already resident.
  for (uint32_t i = 0; i < kMax; ++i) {
    if (slots_[i].active && slots_[i].name == entry.name) {
      target_slot = i;
      break;
    }
  }
  // Otherwise pick first free slot.
  if (target_slot == kMax) {
    for (uint32_t i = 0; i < kMax; ++i) {
      if (!slots_[i].active) {
        target_slot = i;
        break;
      }
    }
  }
  // Otherwise evict LRU slot.
  if (target_slot == kMax) {
    uint64_t oldest = UINT64_MAX;
    target_slot = 0u;
    for (uint32_t i = 0; i < kMax; ++i) {
      if (slots_[i].last_used < oldest) {
        oldest = slots_[i].last_used;
        target_slot = i;
      }
    }
  }

  if (!InvokeCubemapUploadSlot(target_slot, kCubeRes, pixels.data(),
                               static_cast<uint32_t>(pixels.size()))) {
    return 0u;
  }
  slots_[target_slot].active = true;
  slots_[target_slot].name = entry.name;
  slots_[target_slot].last_used = ++lru_clock_;
  PublishProbesLocked(bridge);
  return static_cast<uint8_t>(target_slot + 1u);
}

bool AcfaCubemapManager::SaveCapturedCubemap(
    uint64_t done_seq, const std::string& raw_name, const std::string& map_id,
    const std::string& map_name, const float probe_pos[3], const float box_center[3],
    const float box_extents[3], float box_yaw_deg, float edge_fade,
    rex::gpu::AcfaFoundationBridge* bridge, std::string* out_error) {
  const std::string name = TrimStr(raw_name);
  if (name.empty()) {
    if (out_error) *out_error = "Cubemap name cannot be empty.";
    return false;
  }

  std::vector<uint32_t> pixels(kCubeTotalPixels, 0u);
  uint32_t res = 0u;
  if (!InvokeCubemapCopyCaptured(done_seq, &res, pixels.data(), kCubeTotalPixels) ||
      res != kCubeRes) {
    if (out_error) *out_error = "Captured cubemap buffer is unavailable on GPU.";
    return false;
  }

  const std::string safe_map = SanitizeFilename(map_id.empty() ? "global" : map_id);
  const std::string safe_file = SanitizeFilename(name) + ".acfacube";
  const std::string rel_path = safe_map + "/" + safe_file;
  const auto full_path = GetCubemapsDir() / rel_path;

  if (!WriteCubeBinaryFile(full_path, res, pixels)) {
    if (out_error) *out_error = "Failed to write .acfacube file to disk.";
    return false;
  }

  const int64_t now_utc = static_cast<int64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());

  SavedCubemapEntry entry{};
  entry.name = name;
  entry.map_id = map_id;
  entry.map_name = map_name;
  entry.created_utc = now_utc;
  entry.file_rel_path = rel_path;
  for (int i = 0; i < 3; ++i) {
    entry.probe_pos[i] = probe_pos[i];
    entry.box_center[i] = box_center[i];
    entry.box_extents[i] = std::max(1.0f, box_extents[i]);
  }
  entry.box_yaw_deg = box_yaw_deg;
  entry.edge_fade = std::clamp(edge_fade, 1.0f, 200.0f);

  std::lock_guard<std::mutex> lk(mtx_);
  loaded_ = true;
  bool replaced = false;
  for (auto& existing : entries_) {
    if (existing.name == entry.name) {
      existing = entry;
      replaced = true;
      break;
    }
  }
  if (!replaced) {
    entries_.push_back(entry);
  }
  if (!SaveCatalogLocked()) {
    if (out_error) *out_error = "Saved .acfacube but failed to write cubemaps.ini.";
    return false;
  }
  UploadPixelsLocked(entry, pixels, bridge);
  REXLOG_INFO("AcfaCubemaps: saved '{}' ({}) -> {}", entry.name, entry.map_id,
              full_path.generic_string());
  return true;
}

bool AcfaCubemapManager::UpdateEntryParallax(const std::string& name, const float box_center[3],
                                             const float box_extents[3], float box_yaw_deg,
                                             float edge_fade,
                                             rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  for (auto& e : entries_) {
    if (e.name == name) {
      for (int i = 0; i < 3; ++i) {
        e.box_center[i] = box_center[i];
        e.box_extents[i] = std::max(1.0f, box_extents[i]);
      }
      e.box_yaw_deg = box_yaw_deg;
      e.edge_fade = std::clamp(edge_fade, 1.0f, 200.0f);
      SaveCatalogLocked();
      PublishProbesLocked(bridge);
      return true;
    }
  }
  return false;
}

bool AcfaCubemapManager::DeleteEntry(const std::string& name,
                                     rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  std::string rel_path;
  const size_t before = entries_.size();
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const SavedCubemapEntry& e) {
                                  if (e.name == name) {
                                    rel_path = e.file_rel_path;
                                    return true;
                                  }
                                  return false;
                                }),
                 entries_.end());
  if (entries_.size() == before) return false;

  constexpr uint32_t kMax = rex::gpu::AcfaCubemapProbeSnapshot::kMaxProbes;
  for (uint32_t i = 0; i < kMax; ++i) {
    if (slots_[i].active && slots_[i].name == name) {
      slots_[i] = ResidentSlot{};
      InvokeCubemapClearSlot(i);
    }
  }
  if (!rel_path.empty()) {
    std::error_code ec;
    std::filesystem::remove(GetCubemapsDir() / rel_path, ec);
  }
  SaveCatalogLocked();
  PublishProbesLocked(bridge);
  return true;
}

uint8_t AcfaCubemapManager::ResolveOrLoadSlot(const std::string& name,
                                              rex::gpu::AcfaFoundationBridge* bridge) {
  if (name.empty()) return 0u;
  std::lock_guard<std::mutex> lk(mtx_);
  if (!loaded_) {
    loaded_ = true;
    LoadCatalogLocked();
  }
  constexpr uint32_t kMax = rex::gpu::AcfaCubemapProbeSnapshot::kMaxProbes;
  for (uint32_t i = 0; i < kMax; ++i) {
    if (slots_[i].active && slots_[i].name == name) {
      slots_[i].last_used = ++lru_clock_;
      return static_cast<uint8_t>(i + 1u);
    }
  }
  for (const auto& e : entries_) {
    if (e.name == name) {
      std::vector<uint32_t> pixels;
      if (!ReadCubeBinaryFile(GetCubemapsDir() / e.file_rel_path, pixels)) {
        REXLOG_WARN("AcfaCubemaps: failed to read cubemap file '{}'",
                    (GetCubemapsDir() / e.file_rel_path).generic_string());
        return 0u;
      }
      return UploadPixelsLocked(e, pixels, bridge);
    }
  }
  return 0u;
}

void AcfaCubemapManager::PublishProbesToBridge(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  PublishProbesLocked(bridge);
}

void AcfaCubemapManager::PublishProbesLocked(rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge) return;
  rex::gpu::AcfaCubemapProbeSnapshot snap{};
  constexpr uint32_t kMax = rex::gpu::AcfaCubemapProbeSnapshot::kMaxProbes;
  uint32_t mask = 0u;
  for (uint32_t i = 0; i < kMax; ++i) {
    if (!slots_[i].active) continue;
    for (const auto& e : entries_) {
      if (e.name != slots_[i].name) continue;
      auto& dst = snap.probes[i];
      dst.probe_pos[0] = e.probe_pos[0];
      dst.probe_pos[1] = e.probe_pos[1];
      dst.probe_pos[2] = e.probe_pos[2];
      dst.probe_pos[3] = 1.0f;  // valid
      dst.box_center[0] = e.box_center[0];
      dst.box_center[1] = e.box_center[1];
      dst.box_center[2] = e.box_center[2];
      const float yaw_rad = e.box_yaw_deg * (3.14159265358979323846f / 180.0f);
      dst.box_center[3] = yaw_rad;
      dst.box_extents[0] = std::max(1.0f, e.box_extents[0]);
      dst.box_extents[1] = std::max(1.0f, e.box_extents[1]);
      dst.box_extents[2] = std::max(1.0f, e.box_extents[2]);
      dst.box_extents[3] = std::clamp(e.edge_fade, 1.0f, 200.0f);
      dst.params[0] = 1.0f;
      dst.params[1] = 0.0f;
      dst.params[2] = 0.0f;
      dst.params[3] = 0.0f;
      mask |= (1u << i);
      break;
    }
  }
  snap.active_mask = mask;
  bridge->PublishCubemapProbes(snap);
}

}  // namespace acfa
