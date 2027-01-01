#include "acfa_material_studio.h"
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
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

namespace acfa {
namespace {

std::string TrimStr(std::string_view sv) {
  size_t a = 0;
  size_t b = sv.size();
  while (a < b && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
  return std::string(sv.substr(a, b - a));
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
    if (parent == current) {
      break;
    }
    current = parent;
  }
  return exe_dir / "config";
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

bool ParseU64Safe(const std::string& s, uint64_t& out) {
  try {
    size_t idx = 0;
    const uint64_t v = std::stoull(s, &idx, 0);
    if (idx == 0) return false;
    out = v;
    return true;
  } catch (...) {
    return false;
  }
}

bool ParseU32Safe(const std::string& s, uint32_t& out) {
  uint64_t v = 0;
  if (!ParseU64Safe(s, v)) return false;
  out = static_cast<uint32_t>(v);
  return true;
}

std::string Hex64(uint64_t v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "0x%016llX", static_cast<unsigned long long>(v));
  return std::string(buf);
}

}  // namespace

AcfaMaterialStudioManager& AcfaMaterialStudioManager::Get() {
  static AcfaMaterialStudioManager instance;
  return instance;
}

std::filesystem::path AcfaMaterialStudioManager::GetMaterialsIniPath() const {
  return FindConfigRootDir() / "acfa_materials.ini";
}

void AcfaMaterialStudioManager::EnsureLoaded(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (loaded_) {
    return;
  }
  loaded_ = true;
  LoadFromPathLocked(GetMaterialsIniPath());
  PublishLocked(bridge);
}

bool AcfaMaterialStudioManager::ReloadFromDisk(rex::gpu::AcfaFoundationBridge* bridge,
                                               std::filesystem::path* out_path) {
  std::lock_guard<std::mutex> lk(mtx_);
  const auto path = GetMaterialsIniPath();
  if (out_path) *out_path = path;
  loaded_ = true;
  const bool ok = LoadFromPathLocked(path);
  dirty_ = false;
  PublishLocked(bridge);
  return ok;
}

bool AcfaMaterialStudioManager::LoadFromPathLocked(const std::filesystem::path& path) {
  entries_.clear();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return false;
  }
  std::ifstream in(path);
  if (!in.is_open()) {
    return false;
  }

  SavedMaterialEntry cur{};
  bool in_section = false;
  auto flush_cur = [&]() {
    if (in_section && cur.entry.tf0_base_hash != 0u &&
        entries_.size() < rex::gpu::AcfaMaterialOverrideSnapshot::kMaxMaterials) {
      if (cur.label.empty()) {
        cur.label = "Material " + Hex64(cur.entry.tf0_base_hash).substr(10);
      }
      entries_.push_back(cur);
    }
    cur = SavedMaterialEntry{};
    in_section = false;
  };

  std::string line;
  while (std::getline(in, line)) {
    const std::string t = TrimStr(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') continue;
    if (t.front() == '[' && t.back() == ']') {
      flush_cur();
      in_section = true;
      continue;
    }
    if (!in_section) continue;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = TrimStr(t.substr(0, eq));
    const std::string v = TrimStr(t.substr(eq + 1));

    if (k == "label") {
      cur.label = v;
    } else if (k == "map_hint") {
      cur.map_hint = v;
    } else if (k == "tf0_hash") {
      ParseU64Safe(v, cur.entry.tf0_base_hash);
    } else if (k == "ps_hash_filter") {
      ParseU64Safe(v, cur.entry.ps_hash_filter);
    } else if (k == "last_ps_hash") {
      ParseU64Safe(v, cur.last_ps_hash);
    } else if (k == "tf0_w") {
      uint32_t w = 0;
      if (ParseU32Safe(v, w)) cur.tf0_w = static_cast<uint16_t>(w);
    } else if (k == "tf0_h") {
      uint32_t h = 0;
      if (ParseU32Safe(v, h)) cur.tf0_h = static_cast<uint16_t>(h);
    } else if (k == "enabled") {
      ParseU32Safe(v, cur.entry.enabled);
    } else if (k == "flags") {
      ParseU32Safe(v, cur.entry.flags);
    } else if (k == "rough_scale") {
      ParseFloatSafe(v, cur.entry.rough_scale);
    } else if (k == "rough_bias") {
      ParseFloatSafe(v, cur.entry.rough_bias);
    } else if (k == "metallic") {
      ParseFloatSafe(v, cur.entry.metallic);
    } else if (k == "spec_f0_gain") {
      ParseFloatSafe(v, cur.entry.spec_f0_gain);
    } else if (k == "glass_refl_boost") {
      ParseFloatSafe(v, cur.entry.glass_refl_boost);
    } else if (k == "normal_intensity") {
      ParseFloatSafe(v, cur.entry.normal_intensity);
    } else if (k == "normal_toksvig_scale") {
      ParseFloatSafe(v, cur.entry.normal_toksvig_scale);
    } else if (k == "normal_grazing_fade") {
      ParseFloatSafe(v, cur.entry.normal_grazing_fade);
    } else if (k == "gen_norm_macro_balance") {
      ParseFloatSafe(v, cur.entry.gen_norm_macro_balance);
    } else if (k == "gen_norm_chroma_guard") {
      ParseFloatSafe(v, cur.entry.gen_norm_chroma_guard);
    } else if (k == "gen_norm_spec_fusion") {
      ParseFloatSafe(v, cur.entry.gen_norm_spec_fusion);
    } else if (k == "gen_norm_deblock") {
      ParseFloatSafe(v, cur.entry.gen_norm_deblock);
    } else if (k == "gen_norm_neural_detail_blend") {
      ParseFloatSafe(v, cur.entry.gen_norm_neural_detail_blend);
    } else if (k == "gen_norm_neural_strength_scale") {
      ParseFloatSafe(v, cur.entry.gen_norm_neural_strength_scale);
    } else if (k == "gen_spec_metallic_sens") {
      ParseFloatSafe(v, cur.entry.gen_spec_metallic_sens);
    } else if (k == "gen_spec_cavity_strength") {
      ParseFloatSafe(v, cur.entry.gen_spec_cavity_strength);
    } else if (k == "gen_spec_tf1_fusion") {
      ParseFloatSafe(v, cur.entry.gen_spec_tf1_fusion);
    } else if (k == "detail_archetype") {
      uint32_t a = 0xFFu;
      if (ParseU32Safe(v, a)) {
        cur.entry.detail_archetype = static_cast<uint8_t>(a <= 7u ? a : 0xFFu);
      }
    } else if (k == "detail_normal_strength") {
      ParseFloatSafe(v, cur.entry.detail_normal_strength);
    } else if (k == "detail_rough_strength") {
      ParseFloatSafe(v, cur.entry.detail_rough_strength);
    } else if (k == "detail_tile_meters") {
      ParseFloatSafe(v, cur.entry.detail_tile_meters);
    } else if (k == "refl_mode") {
      uint32_t rm = 0u;
      if (ParseU32Safe(v, rm)) {
        cur.entry.refl_mode = static_cast<uint8_t>(rm <= 5u ? rm : 0u);
      }
    } else if (k == "refl_intensity") {
      ParseFloatSafe(v, cur.entry.refl_intensity);
    } else if (k == "refl_fresnel_scale") {
      ParseFloatSafe(v, cur.entry.refl_fresnel_scale);
    } else if (k == "refl_roughness_bias") {
      ParseFloatSafe(v, cur.entry.refl_roughness_bias);
    } else if (k == "refl_max_roughness") {
      ParseFloatSafe(v, cur.entry.refl_max_roughness);
    } else if (k == "refl_max_dist") {
      ParseFloatSafe(v, cur.entry.refl_max_dist);
    } else if (k == "refl_max_brightness") {
      ParseFloatSafe(v, cur.entry.refl_max_brightness);
    } else if (k == "refl_albedo_darken") {
      ParseFloatSafe(v, cur.entry.refl_albedo_darken);
    } else if (k == "refl_tint_override") {
      ParseFloatSafe(v, cur.entry.refl_tint_override);
    } else if (k == "refl_normal_flatten") {
      ParseFloatSafe(v, cur.entry.refl_normal_flatten);
    } else if (k == "refl_ssr_thickness") {
      ParseFloatSafe(v, cur.entry.refl_ssr_thickness);
    } else if (k == "refl_orient_mode") {
      uint32_t om = 0u;
      if (ParseU32Safe(v, om)) {
        cur.entry.refl_orient_mode = static_cast<uint8_t>(om <= 2u ? om : 0u);
      }
    } else if (k == "refl_pitch_deg") {
      ParseFloatSafe(v, cur.entry.refl_pitch_deg);
    } else if (k == "refl_yaw_deg") {
      ParseFloatSafe(v, cur.entry.refl_yaw_deg);
    } else if (k == "refl_roll_deg") {
      ParseFloatSafe(v, cur.entry.refl_roll_deg);
    } else if (k == "cubemap_name") {
      cur.cubemap_name = v;
    } else if (k == "cubemap_mode") {
      uint32_t cm = 0u;
      if (ParseU32Safe(v, cm)) {
        cur.entry.cubemap_mode = static_cast<uint8_t>(cm ? 1u : 0u);
      }
    } else if (k == "cubemap_strength") {
      ParseFloatSafe(v, cur.entry.cubemap_strength);
    }
  }
  flush_cur();
  REXLOG_INFO("AcfaMaterialStudio: loaded {} saved per-texture material override(s) from {}",
              entries_.size(), path.generic_string());
  return true;
}

bool AcfaMaterialStudioManager::SaveToDisk(std::filesystem::path* out_path) {
  std::lock_guard<std::mutex> lk(mtx_);
  const auto path = GetMaterialsIniPath();
  if (out_path) *out_path = path;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);

  auto tmp_path = path;
  tmp_path += ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return false;
    }
    out << "# Armored Core: For Answer - Material Studio Per-Texture Overrides\n";
    out << "# Keyed by singular tf0 XXH3_64 texture content hash (+ optional ps_hash_filter).\n\n";
    out << std::fixed << std::setprecision(4);

    for (size_t i = 0; i < entries_.size(); ++i) {
      const auto& m = entries_[i];
      const auto& e = m.entry;
      out << "[material_" << i << "]\n";
      out << "label=" << m.label << "\n";
      if (!m.map_hint.empty()) {
        out << "map_hint=" << m.map_hint << "\n";
      }
      out << "tf0_hash=" << Hex64(e.tf0_base_hash) << "\n";
      out << "ps_hash_filter=" << Hex64(e.ps_hash_filter) << "\n";
      out << "last_ps_hash=" << Hex64(m.last_ps_hash) << "\n";
      out << "tf0_w=" << m.tf0_w << "\n";
      out << "tf0_h=" << m.tf0_h << "\n";
      out << "enabled=" << e.enabled << "\n";
      out << "flags=" << e.flags << "\n";
      out << "rough_scale=" << e.rough_scale << "\n";
      out << "rough_bias=" << e.rough_bias << "\n";
      out << "metallic=" << e.metallic << "\n";
      out << "spec_f0_gain=" << e.spec_f0_gain << "\n";
      out << "glass_refl_boost=" << e.glass_refl_boost << "\n";
      out << "normal_intensity=" << e.normal_intensity << "\n";
      out << "normal_toksvig_scale=" << e.normal_toksvig_scale << "\n";
      out << "normal_grazing_fade=" << e.normal_grazing_fade << "\n";
      out << "gen_norm_macro_balance=" << e.gen_norm_macro_balance << "\n";
      out << "gen_norm_chroma_guard=" << e.gen_norm_chroma_guard << "\n";
      out << "gen_norm_spec_fusion=" << e.gen_norm_spec_fusion << "\n";
      out << "gen_norm_deblock=" << e.gen_norm_deblock << "\n";
      out << "gen_norm_neural_detail_blend=" << e.gen_norm_neural_detail_blend << "\n";
      out << "gen_norm_neural_strength_scale=" << e.gen_norm_neural_strength_scale << "\n";
      out << "gen_spec_metallic_sens=" << e.gen_spec_metallic_sens << "\n";
      out << "gen_spec_cavity_strength=" << e.gen_spec_cavity_strength << "\n";
      out << "gen_spec_tf1_fusion=" << e.gen_spec_tf1_fusion << "\n";
      out << "detail_archetype=" << static_cast<uint32_t>(e.detail_archetype) << "\n";
      out << "detail_normal_strength=" << e.detail_normal_strength << "\n";
      out << "detail_rough_strength=" << e.detail_rough_strength << "\n";
      out << "detail_tile_meters=" << e.detail_tile_meters << "\n";
      out << "refl_mode=" << static_cast<uint32_t>(e.refl_mode) << "\n";
      out << "refl_intensity=" << e.refl_intensity << "\n";
      out << "refl_fresnel_scale=" << e.refl_fresnel_scale << "\n";
      out << "refl_roughness_bias=" << e.refl_roughness_bias << "\n";
      out << "refl_max_roughness=" << e.refl_max_roughness << "\n";
      out << "refl_max_dist=" << e.refl_max_dist << "\n";
      out << "refl_max_brightness=" << e.refl_max_brightness << "\n";
      out << "refl_albedo_darken=" << e.refl_albedo_darken << "\n";
      out << "refl_tint_override=" << e.refl_tint_override << "\n";
      out << "refl_normal_flatten=" << e.refl_normal_flatten << "\n";
      out << "refl_ssr_thickness=" << e.refl_ssr_thickness << "\n";
      out << "refl_orient_mode=" << static_cast<uint32_t>(e.refl_orient_mode) << "\n";
      out << "refl_pitch_deg=" << e.refl_pitch_deg << "\n";
      out << "refl_yaw_deg=" << e.refl_yaw_deg << "\n";
      out << "refl_roll_deg=" << e.refl_roll_deg << "\n";
      if (!m.cubemap_name.empty()) {
        out << "cubemap_name=" << m.cubemap_name << "\n";
        out << "cubemap_mode=" << static_cast<uint32_t>(e.cubemap_mode) << "\n";
        out << "cubemap_strength=" << e.cubemap_strength << "\n";
      }
      out << "\n";
    }
    out.flush();
    if (!out.good()) {
      out.close();
      std::filesystem::remove(tmp_path, ec);
      return false;
    }
  }
#ifdef _WIN32
  if (!MoveFileExW(tmp_path.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
#else
  std::filesystem::rename(tmp_path, path, ec);
  if (ec) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
#endif

  dirty_ = false;
  REXLOG_INFO("AcfaMaterialStudio: saved {} per-texture material override(s) to {}",
              entries_.size(), path.generic_string());
  return true;
}

void AcfaMaterialStudioManager::PublishToBridge(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  PublishLocked(bridge);
}

void AcfaMaterialStudioManager::PublishLocked(rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge) return;
  auto& cube_mgr = AcfaCubemapManager::Get();
  cube_mgr.EnsureLoaded(bridge);
  rex::gpu::AcfaMaterialOverrideSnapshot snap{};
  const size_t n = std::min<size_t>(entries_.size(),
                                    rex::gpu::AcfaMaterialOverrideSnapshot::kMaxMaterials);
  snap.count = static_cast<uint32_t>(n);
  for (size_t i = 0; i < n; ++i) {
    auto entry_copy = entries_[i].entry;
    if (!entries_[i].cubemap_name.empty()) {
      entry_copy.cubemap_slot = cube_mgr.ResolveOrLoadSlot(entries_[i].cubemap_name, bridge);
    } else {
      entry_copy.cubemap_slot = 0u;
    }
    entries_[i].entry.cubemap_slot = entry_copy.cubemap_slot;
    snap.entries[i] = entry_copy;
  }
  bridge->PublishMaterialOverrides(snap);
}

bool AcfaMaterialStudioManager::IsDirty() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return dirty_;
}

size_t AcfaMaterialStudioManager::GetCount() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return entries_.size();
}

std::vector<SavedMaterialEntry> AcfaMaterialStudioManager::GetEntriesCopy() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return entries_;
}

bool AcfaMaterialStudioManager::FindEntry(uint64_t tf0_base_hash, uint64_t ps_hash,
                                          SavedMaterialEntry& out) const {
  if (tf0_base_hash == 0u) return false;
  std::lock_guard<std::mutex> lk(mtx_);
  const SavedMaterialEntry* wildcard = nullptr;
  for (const auto& m : entries_) {
    if (m.entry.tf0_base_hash != tf0_base_hash) continue;
    if (m.entry.ps_hash_filter != 0u && m.entry.ps_hash_filter == ps_hash) {
      out = m;
      return true;
    }
    if (m.entry.ps_hash_filter == 0u && !wildcard) {
      wildcard = &m;
    }
  }
  if (wildcard) {
    out = *wildcard;
    return true;
  }
  return false;
}

void AcfaMaterialStudioManager::UpsertEntry(const SavedMaterialEntry& item,
                                            rex::gpu::AcfaFoundationBridge* bridge) {
  if (item.entry.tf0_base_hash == 0u) return;
  std::lock_guard<std::mutex> lk(mtx_);
  bool updated = false;
  for (auto& m : entries_) {
    if (m.entry.tf0_base_hash == item.entry.tf0_base_hash &&
        m.entry.ps_hash_filter == item.entry.ps_hash_filter) {
      m = item;
      updated = true;
      break;
    }
  }
  if (!updated && entries_.size() < rex::gpu::AcfaMaterialOverrideSnapshot::kMaxMaterials) {
    entries_.push_back(item);
  }
  dirty_ = true;
  PublishLocked(bridge);
}

bool AcfaMaterialStudioManager::RemoveEntry(uint64_t tf0_base_hash, uint64_t ps_hash_filter,
                                            rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  const size_t before = entries_.size();
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                [&](const SavedMaterialEntry& m) {
                                  return m.entry.tf0_base_hash == tf0_base_hash &&
                                         m.entry.ps_hash_filter == ps_hash_filter;
                                }),
                 entries_.end());
  if (entries_.size() != before) {
    dirty_ = true;
    PublishLocked(bridge);
    return true;
  }
  return false;
}

uint64_t AcfaMaterialStudioManager::RequestRegenerateNeuralNormal(
    uint64_t tf0_base_hash, rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge || tf0_base_hash == 0u) return 0u;
  PublishToBridge(bridge);
  bridge->mat_regen_normal_tf0_hash.store(tf0_base_hash, std::memory_order_relaxed);
  return bridge->mat_regen_normal_req_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

uint64_t AcfaMaterialStudioManager::RequestRegenerateNeuralSpec(
    uint64_t tf0_base_hash, rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge || tf0_base_hash == 0u) return 0u;
  PublishToBridge(bridge);
  bridge->mat_regen_spec_tf0_hash.store(tf0_base_hash, std::memory_order_relaxed);
  return bridge->mat_regen_spec_req_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
}

}  // namespace acfa
