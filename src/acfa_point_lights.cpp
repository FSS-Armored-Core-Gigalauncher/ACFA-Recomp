#include "acfa_point_lights.h"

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
#include <fstream>
#include <iomanip>
#include <sstream>

#include <rex/gpu/acfa_foundation_bridge.h>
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

std::string SanitizeMapId(std::string_view id) {
  std::string out;
  out.reserve(id.size());
  for (char ch : id) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) || ch == '_' || ch == '-') {
      out.push_back(static_cast<char>(std::tolower(u)));
    }
  }
  return out.empty() ? std::string("garage") : out;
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
    if (idx == 0 || !std::isfinite(v)) {
      return false;
    }
    out = v;
    return true;
  } catch (...) {
    return false;
  }
}

}  // namespace

AcfaPointLightManager& AcfaPointLightManager::Get() {
  static AcfaPointLightManager s_instance;
  return s_instance;
}

std::filesystem::path AcfaPointLightManager::GetPointLightsRootDir() const {
  return FindConfigRootDir() / "pointlights";
}

std::filesystem::path AcfaPointLightManager::GetMapLightsPath(std::string_view map_id) const {
  return GetPointLightsRootDir() / (SanitizeMapId(map_id) + ".ini");
}

bool AcfaPointLightManager::LoadFromPathLocked(const std::filesystem::path& path) {
  lights_.clear();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return false;
  }
  std::ifstream in(path);
  if (!in.is_open()) {
    return false;
  }

  CustomPointLight cur{};
  bool in_light = false;
  auto flush_cur = [&]() {
    if (in_light && lights_.size() < rex::gpu::AcfaPointLightSnapshot::kMaxLights) {
      lights_.push_back(cur);
    }
    cur = CustomPointLight{};
    in_light = false;
  };

  std::string line;
  while (std::getline(in, line)) {
    const std::string t = TrimStr(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') {
      continue;
    }
    if (t.front() == '[' && t.back() == ']') {
      flush_cur();
      const std::string sec = TrimStr(t.substr(1, t.size() - 2));
      if (sec.rfind("light_", 0) == 0) {
        in_light = true;
        cur = CustomPointLight{};
        cur.name = "Pointlight " + std::to_string(lights_.size() + 1);
      }
      continue;
    }
    if (!in_light) {
      continue;
    }
    const size_t eq = t.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = TrimStr(t.substr(0, eq));
    const std::string val = TrimStr(t.substr(eq + 1));
    float fv = 0.0f;
    if (key == "name") {
      cur.name = val.empty() ? "Pointlight" : val;
    } else if (key == "x" && ParseFloatSafe(val, fv)) {
      cur.pos[0] = fv;
    } else if (key == "y" && ParseFloatSafe(val, fv)) {
      cur.pos[1] = fv;
    } else if (key == "z" && ParseFloatSafe(val, fv)) {
      cur.pos[2] = fv;
    } else if (key == "r" && ParseFloatSafe(val, fv)) {
      cur.color[0] = std::clamp(fv, 0.0f, 1.0f);
    } else if (key == "g" && ParseFloatSafe(val, fv)) {
      cur.color[1] = std::clamp(fv, 0.0f, 1.0f);
    } else if (key == "b" && ParseFloatSafe(val, fv)) {
      cur.color[2] = std::clamp(fv, 0.0f, 1.0f);
    } else if (key == "intensity" && ParseFloatSafe(val, fv)) {
      cur.intensity = std::clamp(fv, 0.0f, 100.0f);
    } else if (key == "radius" && ParseFloatSafe(val, fv)) {
      cur.radius = std::clamp(fv, 0.5f, 1000.0f);
    } else if (key == "falloff" && ParseFloatSafe(val, fv)) {
      cur.falloff_exp = std::clamp(fv, 0.25f, 4.0f);
    } else if (key == "volfog" && ParseFloatSafe(val, fv)) {
      cur.volfog_amount = std::clamp(fv, 0.0f, 10.0f);
    } else if (key == "enabled") {
      cur.enabled = (val != "0" && val != "false" && val != "False");
    } else if (key == "cast_shadows") {
      cur.cast_shadows = (val != "0" && val != "false" && val != "False");
    } else if (key == "shadow_radius" && ParseFloatSafe(val, fv)) {
      cur.shadow_source_radius = std::clamp(fv, 0.02f, 5.0f);
    } else if (key == "shadow_bias" && ParseFloatSafe(val, fv)) {
      cur.shadow_bias = std::clamp(fv, 0.01f, 2.0f);
    } else if (key == "shadow_darkness" && ParseFloatSafe(val, fv)) {
      cur.shadow_darkness = std::clamp(fv, 0.0f, 2.0f);
    } else if (key == "shadow_max_dist" && ParseFloatSafe(val, fv)) {
      cur.shadow_max_dist = std::clamp(fv, 0.0f, 1000.0f);
    } else if (key == "anim_mode" && ParseFloatSafe(val, fv)) {
      cur.anim_mode = static_cast<uint32_t>(std::clamp(std::round(fv), 0.0f, 3.0f));
    } else if (key == "anim_speed" && ParseFloatSafe(val, fv)) {
      cur.anim_speed = std::clamp(fv, 0.05f, 25.0f);
    } else if (key == "anim_depth" && ParseFloatSafe(val, fv)) {
      cur.anim_depth = std::clamp(fv, 0.0f, 1.0f);
    } else if (key == "anim_roughness" && ParseFloatSafe(val, fv)) {
      cur.anim_roughness = std::clamp(fv, 0.0f, 1.0f);
    } else if (key == "anim_phase" && ParseFloatSafe(val, fv)) {
      cur.anim_phase = std::clamp(fv, 0.0f, 1.0f);
    } else if (key == "overrides_native") {
      cur.overrides_native = (val != "0" && val != "false" && val != "False");
    } else if (key == "native_x" && ParseFloatSafe(val, fv)) {
      cur.native_origin[0] = fv;
    } else if (key == "native_y" && ParseFloatSafe(val, fv)) {
      cur.native_origin[1] = fv;
    } else if (key == "native_z" && ParseFloatSafe(val, fv)) {
      cur.native_origin[2] = fv;
    }
  }
  flush_cur();
  return true;
}

void AcfaPointLightManager::PublishLocked(rex::gpu::AcfaFoundationBridge* bridge) {
  if (!bridge) {
    return;
  }
  rex::gpu::AcfaPointLightSnapshot snap{};
  uint32_t count = 0u;
  uint32_t any_vf = 0u;
  uint32_t suppressed_cnt = 0u;
  auto srgb_to_linear = [](float c) -> float {
    c = std::clamp(c, 0.0f, 1.0f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
  };
  for (const auto& l : lights_) {
    // Always suppress the original native light slot even if this override is toggled off
    // (deleting or clicking Restore Native removes the suppression).
    if (l.overrides_native &&
        suppressed_cnt < rex::gpu::AcfaPointLightSnapshot::kMaxSuppressedNatives) {
      snap.suppressed_native_pos[suppressed_cnt][0] = l.native_origin[0];
      snap.suppressed_native_pos[suppressed_cnt][1] = l.native_origin[1];
      snap.suppressed_native_pos[suppressed_cnt][2] = l.native_origin[2];
      snap.suppressed_native_pos[suppressed_cnt][3] = 16.0f;  // 4.0m world match radius^2
      ++suppressed_cnt;
    }
    if (!l.enabled || l.intensity <= 1e-4f || l.radius <= 0.05f) {
      continue;
    }
    if (count >= rex::gpu::AcfaPointLightSnapshot::kMaxLights) {
      break;
    }
    auto& e = snap.lights[count++];
    e.pos_inv_range[0] = l.pos[0];
    e.pos_inv_range[1] = l.pos[1];
    e.pos_inv_range[2] = l.pos[2];
    e.pos_inv_range[3] = 1.0f / std::max(l.radius, 0.05f);

    e.color_radius[0] = srgb_to_linear(l.color[0]) * l.intensity;
    e.color_radius[1] = srgb_to_linear(l.color[1]) * l.intensity;
    e.color_radius[2] = srgb_to_linear(l.color[2]) * l.intensity;
    e.color_radius[3] = l.radius;

    e.params[0] = std::clamp(l.falloff_exp, 0.25f, 4.0f);
    e.params[1] = std::clamp(l.volfog_amount, 0.0f, 10.0f);
    e.params[2] = 1.0f;
    e.params[3] = 0.0f;

    e.shadow_params[0] = l.cast_shadows ? 1.0f : 0.0f;
    e.shadow_params[1] = std::clamp(l.shadow_source_radius, 0.02f, 5.0f);
    e.shadow_params[2] = std::clamp(l.shadow_bias, 0.01f, 2.0f);
    e.shadow_params[3] = std::clamp(l.shadow_darkness, 0.0f, 2.0f);

    e.anim_params[0] = static_cast<float>(std::min(l.anim_mode, 3u));
    e.anim_params[1] = std::clamp(l.anim_speed, 0.05f, 25.0f);
    e.anim_params[2] = std::clamp(l.anim_depth, 0.0f, 1.0f);
    e.anim_params[3] = std::clamp(l.anim_roughness, 0.0f, 1.0f);

    e.extra_params[0] = std::clamp(l.shadow_max_dist, 0.0f, 1000.0f);
    e.extra_params[1] = std::clamp(l.anim_phase, 0.0f, 1.0f);
    e.extra_params[2] = 0.0f;
    e.extra_params[3] = 0.0f;
    if (e.params[1] > 1e-4f) {
      any_vf = 1u;
    }
  }
  snap.light_count = count;
  snap.custom_light_count = count;
  snap.has_any_volfog = any_vf;
  snap.suppressed_native_count = suppressed_cnt;
  bridge->PublishCustomPointLights(snap);
}

void AcfaPointLightManager::OnActiveMapChanged(std::string_view map_id, std::string_view map_name,
                                               rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  const std::string next_id = SanitizeMapId(map_id);
  const std::string next_name =
      map_name.empty() ? (next_id == "garage" ? "Garage / Menu" : next_id) : std::string(map_name);
  if (initialized_ && active_map_id_ == next_id) {
    active_map_name_ = next_name;
    PublishLocked(bridge);
    return;
  }
  active_map_id_ = next_id;
  active_map_name_ = next_name;
  initialized_ = true;
  dirty_ = false;
  const auto path = GetMapLightsPath(active_map_id_);
  const bool loaded = LoadFromPathLocked(path);
  PublishLocked(bridge);
  if (loaded && !lights_.empty()) {
    REXSYS_INFO("AcfaPointLights: Loaded {} custom pointlights for map '{}' ({})", lights_.size(),
                active_map_id_, path.generic_string());
  }
}

bool AcfaPointLightManager::ReloadActiveMap(rex::gpu::AcfaFoundationBridge* bridge,
                                            std::filesystem::path* out_path) {
  std::lock_guard<std::mutex> lk(mtx_);
  const auto path = GetMapLightsPath(active_map_id_);
  if (out_path) {
    *out_path = path;
  }
  const bool ok = LoadFromPathLocked(path);
  dirty_ = false;
  PublishLocked(bridge);
  return ok;
}

bool AcfaPointLightManager::SaveActiveMap(std::filesystem::path* out_path) {
  std::lock_guard<std::mutex> lk(mtx_);
  const auto dir = GetPointLightsRootDir();
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const auto path = GetMapLightsPath(active_map_id_);
  if (out_path) {
    *out_path = path;
  }

  auto tmp_path = path;
  tmp_path += ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      return false;
    }
    out << std::fixed << std::setprecision(4);
    out << "# Armored Core: For Answer - Custom Dynamic Pointlights\n";
    out << "# Map: " << active_map_name_ << " (" << active_map_id_ << ")\n";
    out << "# Auto-loaded whenever this map is entered.\n\n";
    for (size_t i = 0; i < lights_.size(); ++i) {
      const auto& l = lights_[i];
      out << "[light_" << i << "]\n";
      out << "name=" << l.name << "\n";
      out << "x=" << l.pos[0] << "\n";
      out << "y=" << l.pos[1] << "\n";
      out << "z=" << l.pos[2] << "\n";
      out << "r=" << l.color[0] << "\n";
      out << "g=" << l.color[1] << "\n";
      out << "b=" << l.color[2] << "\n";
      out << "intensity=" << l.intensity << "\n";
      out << "radius=" << l.radius << "\n";
      out << "falloff=" << l.falloff_exp << "\n";
      out << "volfog=" << l.volfog_amount << "\n";
      out << "enabled=" << (l.enabled ? 1 : 0) << "\n";
      out << "cast_shadows=" << (l.cast_shadows ? 1 : 0) << "\n";
      out << "shadow_radius=" << l.shadow_source_radius << "\n";
      out << "shadow_bias=" << l.shadow_bias << "\n";
      out << "shadow_darkness=" << l.shadow_darkness << "\n";
      out << "shadow_max_dist=" << l.shadow_max_dist << "\n";
      out << "anim_mode=" << l.anim_mode << "\n";
      out << "anim_speed=" << l.anim_speed << "\n";
      out << "anim_depth=" << l.anim_depth << "\n";
      out << "anim_roughness=" << l.anim_roughness << "\n";
      out << "anim_phase=" << l.anim_phase << "\n";
      if (l.overrides_native) {
        out << "overrides_native=1\n";
        out << "native_x=" << l.native_origin[0] << "\n";
        out << "native_y=" << l.native_origin[1] << "\n";
        out << "native_z=" << l.native_origin[2] << "\n";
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
  const bool ok = MoveFileExW(tmp_path.c_str(), path.c_str(),
                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
  if (!ok) {
    std::filesystem::remove(tmp_path, ec);
  }
#else
  std::filesystem::rename(tmp_path, path, ec);
  const bool ok = !ec;
  if (!ok) {
    std::filesystem::remove(tmp_path, ec);
  }
#endif
  if (ok) {
    dirty_ = false;
    REXSYS_INFO("AcfaPointLights: Saved {} custom pointlights for map '{}' -> {}", lights_.size(),
                active_map_id_, path.generic_string());
  }
  return ok;
}

void AcfaPointLightManager::PublishToBridge(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  PublishLocked(bridge);
}

std::string AcfaPointLightManager::GetActiveMapId() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return active_map_id_;
}

std::string AcfaPointLightManager::GetActiveMapName() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return active_map_name_;
}

bool AcfaPointLightManager::IsDirty() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return dirty_;
}

size_t AcfaPointLightManager::GetLightCount() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return lights_.size();
}

std::vector<CustomPointLight> AcfaPointLightManager::GetLightsCopy() const {
  std::lock_guard<std::mutex> lk(mtx_);
  return lights_;
}

size_t AcfaPointLightManager::AddLight(const CustomPointLight& light,
                                       rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (lights_.size() >= rex::gpu::AcfaPointLightSnapshot::kMaxLights) {
    return lights_.size() - 1u;
  }
  CustomPointLight copy = light;
  if (copy.name.empty()) {
    copy.name = "Pointlight " + std::to_string(lights_.size() + 1);
  }
  lights_.push_back(std::move(copy));
  dirty_ = true;
  PublishLocked(bridge);
  return lights_.size() - 1u;
}

bool AcfaPointLightManager::UpdateLight(size_t index, const CustomPointLight& light,
                                        rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (index >= lights_.size()) {
    return false;
  }
  lights_[index] = light;
  dirty_ = true;
  PublishLocked(bridge);
  return true;
}

bool AcfaPointLightManager::RemoveLight(size_t index, rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (index >= lights_.size()) {
    return false;
  }
  lights_.erase(lights_.begin() + static_cast<ptrdiff_t>(index));
  dirty_ = true;
  PublishLocked(bridge);
  return true;
}

size_t AcfaPointLightManager::DuplicateLight(size_t index, rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  if (index >= lights_.size() || lights_.size() >= rex::gpu::AcfaPointLightSnapshot::kMaxLights) {
    return index;
  }
  CustomPointLight copy = lights_[index];
  copy.name = "Pointlight " + std::to_string(lights_.size() + 1);
  copy.pos[0] += 3.0f;
  copy.overrides_native = false;
  lights_.push_back(std::move(copy));
  dirty_ = true;
  PublishLocked(bridge);
  return lights_.size() - 1u;
}

void AcfaPointLightManager::ClearLights(rex::gpu::AcfaFoundationBridge* bridge) {
  std::lock_guard<std::mutex> lk(mtx_);
  lights_.clear();
  dirty_ = true;
  PublishLocked(bridge);
}

}  // namespace acfa
