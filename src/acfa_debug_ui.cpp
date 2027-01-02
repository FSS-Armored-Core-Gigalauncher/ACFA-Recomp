#include "acfa_debug_ui.h"
#include "acfa_cubemaps.h"
#include "acfa_lod_state.h"
#include "acfa_material_studio.h"
#include "acfa_mission_presets.h"
#include "acfa_music.h"
#include "acfa_point_lights.h"
#include "acfa_space_sky.h"
#include "acfa_workbench_ipc.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#include <imgui.h>
#include <rex/gpu/acfa_foundation_bridge.h>
#include <rex/input_keys.h>
#include <rex/platform/file.h>
#include <rex/ui/ui_system.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace acfa {
namespace {

using rex::gpu::AcfaFoundationBridge;

constexpr std::array<const char*, AcfaFoundationBridge::kDebugViewCount> kDebugViewNames = {
    "0: Final (Off)",
    "1: Linear Depth",
    "2: Normals",
    "3: 3D World Grid",
    "4: Motion Vectors (Dynamic+Camera)",
    "5: Shadow Maps",
    "6: Scene Color",
    "7: Raw Depth",
    "8: Raw Bitmask GTAO",
    "9: Blurred Bitmask GTAO",
    "10: Phase 2 Split Wipe",
    "11: Contact Shadows Mask",
    "12: RUBICON-SR Reactive / Disocc / DynMV",
    "13: RUBICON-SR Split Wipe",
    "14: Volumetric Light Shafts",
    "15: Volumetric Fog Split Wipe",
    "16: SMAA Edges",
    "17: SMAA Blend Weights",
    "18: SMAA Split Wipe",
    "19: GI Indirect Irradiance",
    "20: GI Bent Normal / SkyVis",
    "21: GI Split Wipe",
    "22: G-Buffer True Albedo",
    "23: G-Buffer True Bumped Normal",
    "24: Synth Normal Class (Green=Native, Cyan=Synth)",
    "25: Planar Water Reflection",
    "26: Upscaler Split Wipe (Raw | Upscaler)",
    "27: Temporal Reproj Error (8x Jitter/MV)",
    "28: Upscaler Inputs Quad (Color/Depth/MV/Aux)",
    "29: Subpixel MVs High-Gain (x40 Drift Check)",
    "30: Shadow Mask (t33: RT / VSM / CSM)",
    "31: RT Shadow Raw / Hit Distance",
    "32: Neural Spec: GGX Linear Roughness",
    "33: Neural Spec: GGX Specular F0",
    "34: Neural Spec: Tier (Amber=V1, Cyan=V2, Mag=Ovr)",
    "35: VSM Clipmap Levels & Page Grid",
    "36: Terrain Tessellation Mask & Heatmap",
    "37: Material G-Buffer (R=Rough, G=SpecF0, B=Glass)",
    "38: Reflections Isolated (SSR / DXR RTR)",
    "39: Reflections Split Wipe (L=Refl, R=Off)",
};

constexpr std::array<const char*, 4> kSmaaPresetNames = {
    "Low",
    "Medium",
    "High",
    "Ultra",
};

constexpr std::array<const char*, 4> kSsaaFilterNames = {
    "Off (Bilinear)",
    "Lanczos2 (Linear)",
    "Mitchell Bicubic (Linear)",
    "Box / Area (Linear)",
};

constexpr std::array<const char*, 4> kSsaaStepNames = {
    "1.0x (Native / Off)",
    "1.25x",
    "1.5x",
    "2.0x",
};

constexpr std::array<const char*, 3> kDepthZModeNames = {
    "Auto",
    "Force Reversed-Z",
    "Force Standard-Z",
};

AcfaFoundationBridge* GetBridge() {
#ifdef _WIN32
  static std::atomic<AcfaFoundationBridge*> cached{nullptr};
  if (AcfaFoundationBridge* b = cached.load(std::memory_order_acquire)) {
    return b;
  }
  HMODULE module = GetModuleHandleW(L"rexgpu-xenos-d3d12.dll");
  if (!module) {
    module = GetModuleHandleW(L"rexgpu-xenos-d3d12rd.dll");
  }
  if (!module) {
    module = GetModuleHandleW(L"rexgpu-xenos-d3d12d.dll");
  }
  if (!module) {
    return nullptr;
  }
  auto* proc = reinterpret_cast<rex::gpu::AcfaGetFoundationBridgeFn>(
      GetProcAddress(module, "AcfaGetFoundationBridge"));
  if (!proc) {
    return nullptr;
  }
  AcfaFoundationBridge* b = proc();
  if (b) {
    cached.store(b, std::memory_order_release);
  }
  return b;
  return cached;
#else
  return nullptr;
#endif
}

std::filesystem::path GetF6SettingsPath() {
  std::error_code ec;
  const auto exe_dir = rex::platform::GetExecutableFolder();
  for (auto current = exe_dir; !current.empty();) {
    const bool has_manifest =
        std::filesystem::is_regular_file(current / "acfa_manifest.toml", ec) && !ec;
    ec.clear();
    if (has_manifest) {
      return current / "config" / "acfa_f6_settings.ini";
    }
    const auto parent = current.parent_path();
    if (parent == current) {
      break;
    }
    current = parent;
  }
  return exe_dir / "acfa_f6_settings.ini";
}

std::string Trim(std::string_view sv) {
  const auto is_space = [](unsigned char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
  };
  while (!sv.empty() && is_space(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && is_space(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return std::string(sv);
}

bool ParseAndStoreFloat(const std::string& val_str, float min_val, float max_val,
                        std::atomic<float>& dst) {
  try {
    const float v = std::stof(val_str);
    if (!std::isfinite(v)) {
      return false;
    }
    dst.store(std::clamp(v, min_val, max_val), std::memory_order_relaxed);
    return true;
  } catch (...) {
    return false;
  }
}

bool ParseAndStoreUint(const std::string& val_str, uint32_t min_val, uint32_t max_val,
                       std::atomic<uint32_t>& dst) {
  try {
    const long long v = std::stoll(val_str);
    if (v < 0) {
      return false;
    }
    const uint32_t clamped = static_cast<uint32_t>(
        std::clamp<long long>(v, static_cast<long long>(min_val), static_cast<long long>(max_val)));
    dst.store(clamped, std::memory_order_relaxed);
    return true;
  } catch (...) {
    return false;
  }
}

std::atomic<int> g_preserved_launcher_aa_mode{-1};
std::atomic<int> g_preserved_shadow_resolution_scale{-1};
std::atomic<uint32_t> g_ui_dev_mode{0u};  // 0 = Simple Mode (default), 1 = Dev Mode

bool SaveF6SettingsToPath(const AcfaFoundationBridge& bridge, const std::filesystem::path& path,
                          bool visual_only = false) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      return false;
    }
  }

  auto tmp_path = path;
  tmp_path += ".tmp";
  std::ofstream out(tmp_path, std::ios::out | std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    return false;
  }

  out << std::fixed << std::setprecision(6);
  if (visual_only) {
    out << "# Armored Core: For Answer - Mission / Map Visual Preset\n";
    out << "# Overrides Global Default (acfa_f6_settings.ini) visual settings for this mission/map.\n\n";
  } else {
    out << "# Armored Core: For Answer - F6 Graphics Settings\n";
    out << "# Automatically loaded on startup.\n\n";
  }

  out << "[gtao]\n";
  out << "gtao_enabled=" << bridge.gtao_enabled.load(std::memory_order_relaxed) << '\n';
  out << "ao_backend_mode=" << bridge.ao_backend_mode.load(std::memory_order_relaxed) << '\n';
  out << "gtao_strength=" << bridge.gtao_strength.load(std::memory_order_relaxed) << '\n';
  out << "gtao_power=" << bridge.gtao_power.load(std::memory_order_relaxed) << '\n';
  out << "gtao_radius=" << bridge.gtao_radius.load(std::memory_order_relaxed) << '\n';
  out << "gtao_distance_scale=" << bridge.gtao_distance_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "gtao_thickness=" << bridge.gtao_thickness.load(std::memory_order_relaxed) << '\n';
  out << "gtao_multi_bounce=" << bridge.gtao_multi_bounce.load(std::memory_order_relaxed) << '\n';
  out << "gtao_emissive_protect=" << bridge.gtao_emissive_protect.load(std::memory_order_relaxed)
      << '\n';
  out << "gtao_slices=" << bridge.gtao_slices.load(std::memory_order_relaxed) << '\n';
  out << "gtao_steps=" << bridge.gtao_steps.load(std::memory_order_relaxed) << '\n';
  out << "gtao_half_res=" << bridge.gtao_half_res.load(std::memory_order_relaxed) << '\n';
  out << "rtao_samples=" << bridge.rtao_samples.load(std::memory_order_relaxed) << '\n';
  out << "rtao_near_radius=" << bridge.rtao_near_radius.load(std::memory_order_relaxed) << '\n';
  out << "rtao_macro_radius=" << bridge.rtao_macro_radius.load(std::memory_order_relaxed) << '\n';
  out << "rtao_macro_weight=" << bridge.rtao_macro_weight.load(std::memory_order_relaxed) << '\n';
  out << "rtao_max_dist=" << bridge.rtao_max_dist.load(std::memory_order_relaxed) << '\n';
  out << "rtao_falloff_power=" << bridge.rtao_falloff_power.load(std::memory_order_relaxed) << '\n';
  out << "rtao_bias_normal=" << bridge.rtao_bias_normal.load(std::memory_order_relaxed) << '\n';
  out << "rtao_bias_dist_scale=" << bridge.rtao_bias_dist_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "rtao_temporal_alpha=" << bridge.rtao_temporal_alpha.load(std::memory_order_relaxed)
      << '\n';
  out << "rtao_half_res=" << bridge.rtao_half_res.load(std::memory_order_relaxed) << '\n';

  out << "\n[reflections]\n";
  out << "refl_backend_mode=" << bridge.refl_backend_mode.load(std::memory_order_relaxed) << '\n';
  out << "refl_strength=" << bridge.refl_strength.load(std::memory_order_relaxed) << '\n';
  out << "refl_max_roughness=" << bridge.refl_max_roughness.load(std::memory_order_relaxed) << '\n';
  out << "refl_fresnel_boost=" << bridge.refl_fresnel_boost.load(std::memory_order_relaxed) << '\n';
  out << "refl_max_brightness=" << bridge.refl_max_brightness.load(std::memory_order_relaxed)
      << '\n';
  out << "refl_max_dist=" << bridge.refl_max_dist.load(std::memory_order_relaxed) << '\n';
  out << "refl_thickness=" << bridge.refl_thickness.load(std::memory_order_relaxed) << '\n';
  out << "refl_steps=" << bridge.refl_steps.load(std::memory_order_relaxed) << '\n';
  out << "refl_rays=" << bridge.refl_rays.load(std::memory_order_relaxed) << '\n';
  out << "refl_half_res=" << bridge.refl_half_res.load(std::memory_order_relaxed) << '\n';
  out << "refl_temporal_alpha=" << bridge.refl_temporal_alpha.load(std::memory_order_relaxed)
      << '\n';
  out << "water_tess_enabled=" << bridge.water_tess_enabled.load(std::memory_order_relaxed) << '\n';
  out << "water_wave_height=" << bridge.water_wave_height.load(std::memory_order_relaxed) << '\n';
  out << "water_aniso_mode=" << bridge.water_aniso_mode.load(std::memory_order_relaxed) << '\n';
  out << "water_normal_strength=" << bridge.water_normal_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "water_normal_mip_bias=" << bridge.water_normal_mip_bias.load(std::memory_order_relaxed)
      << '\n';
  out << "water_res_mip_comp=" << bridge.water_res_mip_comp.load(std::memory_order_relaxed) << '\n';
  out << "water_planar_refl_strength="
      << bridge.water_planar_refl_strength.load(std::memory_order_relaxed) << '\n';
  out << "water_fresnel_power=" << bridge.water_fresnel_power.load(std::memory_order_relaxed)
      << '\n';
  out << "water_fresnel_scale=" << bridge.water_fresnel_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "water_refract_strength=" << bridge.water_refract_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "water_spec_scale=" << bridge.water_spec_scale.load(std::memory_order_relaxed) << '\n';

  out << "\n[contact_shadows]\n";
  out << "contact_shadow_enabled=" << bridge.contact_shadow_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "contact_shadow_strength="
      << bridge.contact_shadow_strength.load(std::memory_order_relaxed) << '\n';
  out << "contact_shadow_length=" << bridge.contact_shadow_length.load(std::memory_order_relaxed)
      << '\n';
  out << "contact_shadow_dist_scale="
      << bridge.contact_shadow_dist_scale.load(std::memory_order_relaxed) << '\n';
  out << "contact_shadow_thickness="
      << bridge.contact_shadow_thickness.load(std::memory_order_relaxed) << '\n';
  out << "contact_shadow_bias=" << bridge.contact_shadow_bias.load(std::memory_order_relaxed)
      << '\n';
  out << "contact_shadow_steps=" << bridge.contact_shadow_steps.load(std::memory_order_relaxed)
      << '\n';
  out << "contact_shadow_flip_sun="
      << bridge.contact_shadow_flip_sun.load(std::memory_order_relaxed) << '\n';

  out << "\n[shadows]\n";
  out << "shadow_backend_mode="
      << bridge.shadow_backend_mode.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_bypass_guest_csm="
      << bridge.rt_shadow_bypass_guest_csm.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_sun_radius="
      << bridge.rt_shadow_sun_radius.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_max_dist="
      << bridge.rt_shadow_max_dist.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_samples="
      << bridge.rt_shadow_samples.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_denoise_enabled="
      << bridge.rt_shadow_denoise_enabled.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_temporal_alpha="
      << bridge.rt_shadow_temporal_alpha.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_bias_normal="
      << bridge.rt_shadow_bias_normal.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_bias_dist_scale="
      << bridge.rt_shadow_bias_dist_scale.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_dynamic_actors="
      << bridge.rt_shadow_dynamic_actors.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_volfog_enabled="
      << bridge.rt_shadow_volfog_enabled.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_gi_seed_enabled="
      << bridge.rt_shadow_gi_seed_enabled.load(std::memory_order_relaxed) << '\n';
  out << "rt_shadow_flip_sun="
      << bridge.rt_shadow_flip_sun.load(std::memory_order_relaxed) << '\n';
  out << "vsm_pcf_taps=" << bridge.vsm_pcf_taps.load(std::memory_order_relaxed) << '\n';
  out << "vsm_pcf_radius=" << bridge.vsm_pcf_radius.load(std::memory_order_relaxed) << '\n';
  out << "vsm_normal_bias=" << bridge.vsm_normal_bias.load(std::memory_order_relaxed) << '\n';
  out << "vsm_slope_bias=" << bridge.vsm_slope_bias.load(std::memory_order_relaxed) << '\n';
  out << "vsm_max_dirty_pages=" << bridge.vsm_max_dirty_pages.load(std::memory_order_relaxed)
      << '\n';
  out << "vsm_static_cache_enabled="
      << bridge.vsm_static_cache_enabled.load(std::memory_order_relaxed) << '\n';
  out << "vsm_debug_page_grid=" << bridge.vsm_debug_page_grid.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_override_enabled="
      << bridge.shadow_override_enabled.load(std::memory_order_relaxed) << '\n';
  out << "shadow_filter_mode="
      << bridge.shadow_filter_mode.load(std::memory_order_relaxed) << '\n';
  out << "shadow_c0_split_scale=" << bridge.shadow_c0_split_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_cascade_scale=" << bridge.shadow_cascade_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_force_4cascade=" << bridge.shadow_force_4cascade.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pancaking_enabled="
      << bridge.shadow_pancaking_enabled.load(std::memory_order_relaxed) << '\n';
  out << "shadow_caster_extrusion="
      << bridge.shadow_caster_extrusion.load(std::memory_order_relaxed) << '\n';
  out << "shadow_disable_caster_cull="
      << bridge.shadow_disable_caster_cull.load(std::memory_order_relaxed) << '\n';
  out << "shadow_c0_bias_scale=" << bridge.shadow_c0_bias_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_c0_bias_version=2\n";
  out << "shadow_c1_bias_scale=" << bridge.shadow_c1_bias_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_param_a_scale=" << bridge.shadow_param_a_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_param_b_scale=" << bridge.shadow_param_b_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_gpu_depth_bias_scale="
      << bridge.shadow_gpu_depth_bias_scale.load(std::memory_order_relaxed) << '\n';
  out << "shadow_gpu_slope_bias_scale="
      << bridge.shadow_gpu_slope_bias_scale.load(std::memory_order_relaxed) << '\n';
  out << "shadow_gpu_slope_bias_add="
      << bridge.shadow_gpu_slope_bias_add.load(std::memory_order_relaxed) << '\n';
  out << "shadow_pcf_sync_grid=" << bridge.shadow_pcf_sync_grid.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pcf_scale=" << bridge.shadow_pcf_scale.load(std::memory_order_relaxed) << '\n';
  out << "shadow_pcf_jitter=" << bridge.shadow_pcf_jitter.load(std::memory_order_relaxed) << '\n';
  out << "shadow_darkness_scale=" << bridge.shadow_darkness_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pcss_enabled=" << bridge.shadow_pcss_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pcss_quality=" << bridge.shadow_pcss_quality.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pcss_light_size=" << bridge.shadow_pcss_light_size.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pcss_penumbra_scale="
      << bridge.shadow_pcss_penumbra_scale.load(std::memory_order_relaxed) << '\n';
  out << "shadow_pcss_max_radius=" << bridge.shadow_pcss_max_radius.load(std::memory_order_relaxed)
      << '\n';
  out << "shadow_pcss_blocker_bias="
      << bridge.shadow_pcss_blocker_bias.load(std::memory_order_relaxed) << '\n';
  if (const int srs = g_preserved_shadow_resolution_scale.load(std::memory_order_relaxed);
      srs == 1 || srs == 2) {
    out << "shadow_resolution_scale=" << srs << '\n';
  }

  out << "\n[motion_blur]\n";
  out << "disable_motion_blur=" << bridge.disable_motion_blur.load(std::memory_order_relaxed)
      << '\n';
  out << "disable_zoom_blur=" << bridge.disable_zoom_blur.load(std::memory_order_relaxed) << '\n';
  out << "disable_sfx_blur=" << bridge.disable_sfx_blur.load(std::memory_order_relaxed) << '\n';
  out << "disable_dof=" << bridge.disable_dof.load(std::memory_order_relaxed) << '\n';
  out << "disable_film_grain=" << bridge.disable_film_grain.load(std::memory_order_relaxed) << '\n';

  out << "\n[image]\n";
  out << "image_grade_enabled=" << bridge.image_grade_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "image_exposure=" << bridge.image_exposure.load(std::memory_order_relaxed) << '\n';
  out << "image_brightness=" << bridge.image_brightness.load(std::memory_order_relaxed) << '\n';
  out << "image_gamma=" << bridge.image_gamma.load(std::memory_order_relaxed) << '\n';
  out << "image_contrast=" << bridge.image_contrast.load(std::memory_order_relaxed) << '\n';
  out << "image_shadows=" << bridge.image_shadows.load(std::memory_order_relaxed) << '\n';
  out << "image_highlights=" << bridge.image_highlights.load(std::memory_order_relaxed) << '\n';
  out << "image_saturation=" << bridge.image_saturation.load(std::memory_order_relaxed) << '\n';
  out << "image_vibrance=" << bridge.image_vibrance.load(std::memory_order_relaxed) << '\n';
  out << "image_temperature=" << bridge.image_temperature.load(std::memory_order_relaxed) << '\n';
  out << "image_tint=" << bridge.image_tint.load(std::memory_order_relaxed) << '\n';

  out << "\n[sharpen]\n";
  out << "sharpen_mode=" << bridge.sharpen_mode.load(std::memory_order_relaxed) << '\n';
  out << "sharpen_strength=" << bridge.sharpen_strength.load(std::memory_order_relaxed) << '\n';
  out << "sharpen_noise_floor=" << bridge.sharpen_noise_floor.load(std::memory_order_relaxed)
      << '\n';
  out << "sharpen_edge_protect=" << bridge.sharpen_edge_protect.load(std::memory_order_relaxed)
      << '\n';
  out << "sharpen_halo_limit=" << bridge.sharpen_halo_limit.load(std::memory_order_relaxed) << '\n';

  out << "\n[bloom]\n";
  out << "bloom_mode=" << bridge.bloom_mode.load(std::memory_order_relaxed) << '\n';
  out << "bloom_intensity=" << bridge.bloom_intensity.load(std::memory_order_relaxed) << '\n';
  out << "bloom_threshold=" << bridge.bloom_threshold.load(std::memory_order_relaxed) << '\n';
  out << "bloom_knee=" << bridge.bloom_knee.load(std::memory_order_relaxed) << '\n';
  out << "bloom_scatter=" << bridge.bloom_scatter.load(std::memory_order_relaxed) << '\n';
  out << "bloom_radius=" << bridge.bloom_radius.load(std::memory_order_relaxed) << '\n';
  out << "bloom_saturation=" << bridge.bloom_saturation.load(std::memory_order_relaxed) << '\n';
  out << "bloom_use_mission_tint=" << bridge.bloom_use_mission_tint.load(std::memory_order_relaxed)
      << '\n';
  out << "og_bloom_quality=" << bridge.og_bloom_quality.load(std::memory_order_relaxed) << '\n';
  out << "og_bloom_karis=" << bridge.og_bloom_karis.load(std::memory_order_relaxed) << '\n';
  out << "og_bloom_radius=" << bridge.og_bloom_radius.load(std::memory_order_relaxed) << '\n';
  out << "og_bloom_intensity=" << bridge.og_bloom_intensity.load(std::memory_order_relaxed) << '\n';

  out << "\n[auto_exposure]\n";
  out << "auto_exp_mode=" << bridge.auto_exp_mode.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_ev_comp=" << bridge.auto_exp_ev_comp.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_key_value=" << bridge.auto_exp_key_value.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_use_mission_key="
      << bridge.auto_exp_use_mission_key.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_min_ev=" << bridge.auto_exp_min_ev.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_max_ev=" << bridge.auto_exp_max_ev.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_speed_up=" << bridge.auto_exp_speed_up.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_speed_down=" << bridge.auto_exp_speed_down.load(std::memory_order_relaxed)
      << '\n';
  out << "auto_exp_low_pct=" << bridge.auto_exp_low_pct.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_high_pct=" << bridge.auto_exp_high_pct.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_center_weight=" << bridge.auto_exp_center_weight.load(std::memory_order_relaxed)
      << '\n';
  out << "auto_exp_sky_weight=" << bridge.auto_exp_sky_weight.load(std::memory_order_relaxed)
      << '\n';
  out << "auto_exp_ggx_spec_reject="
      << bridge.auto_exp_ggx_spec_reject.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_highlight_rolloff="
      << bridge.auto_exp_highlight_rolloff.load(std::memory_order_relaxed) << '\n';
  out << "auto_exp_shoulder_start="
      << bridge.auto_exp_shoulder_start.load(std::memory_order_relaxed) << '\n';

  out << "\n[dof]\n";
  out << "dof_mode=" << bridge.dof_mode.load(std::memory_order_relaxed) << '\n';
  out << "dof_quality=" << bridge.dof_quality.load(std::memory_order_relaxed) << '\n';
  out << "dof_intensity_scale=" << bridge.dof_intensity_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "dof_near_scale=" << bridge.dof_near_scale.load(std::memory_order_relaxed) << '\n';
  out << "dof_far_scale=" << bridge.dof_far_scale.load(std::memory_order_relaxed) << '\n';
  out << "dof_focus_dist_scale=" << bridge.dof_focus_dist_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "dof_focus_range_scale=" << bridge.dof_focus_range_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "dof_max_radius_px=" << bridge.dof_max_radius_px.load(std::memory_order_relaxed) << '\n';
  out << "dof_bokeh_highlight=" << bridge.dof_bokeh_highlight.load(std::memory_order_relaxed)
      << '\n';
  out << "og_dof_quality=" << bridge.og_dof_quality.load(std::memory_order_relaxed) << '\n';
  out << "og_dof_radius=" << bridge.og_dof_radius.load(std::memory_order_relaxed) << '\n';
  out << "og_dof_edge_protect=" << bridge.og_dof_edge_protect.load(std::memory_order_relaxed)
      << '\n';
  out << "og_dof_karis=" << bridge.og_dof_karis.load(std::memory_order_relaxed) << '\n';

  if (!visual_only) {
    out << "\n[ssaa]\n";
    out << "ssaa_filter=" << bridge.ssaa_filter.load(std::memory_order_relaxed) << '\n';
    out << "ssaa_sharpness=" << bridge.ssaa_sharpness.load(std::memory_order_relaxed) << '\n';
    out << "ssaa_mode=" << bridge.ssaa_mode.load(std::memory_order_relaxed) << '\n';
    out << "ssaa_base_res=" << bridge.ssaa_base_res.load(std::memory_order_relaxed) << '\n';
    out << "ssaa_calibrated_step=" << bridge.ssaa_calibrated_step.load(std::memory_order_relaxed)
        << '\n';
    out << "ssaa_calibrated_gpu_p95_ms="
        << bridge.ssaa_calibrated_gpu_p95_ms.load(std::memory_order_relaxed) << '\n';
  }

  out << "\n[smaa]\n";
  out << "smaa_enabled=" << bridge.smaa_enabled.load(std::memory_order_relaxed) << '\n';
  out << "smaa_preset=" << bridge.smaa_preset.load(std::memory_order_relaxed) << '\n';
  out << "smaa_threshold=" << bridge.smaa_threshold.load(std::memory_order_relaxed) << '\n';
  out << "smaa_max_search_steps=" << bridge.smaa_max_search_steps.load(std::memory_order_relaxed)
      << '\n';
  out << "smaa_max_search_steps_diag="
      << bridge.smaa_max_search_steps_diag.load(std::memory_order_relaxed) << '\n';
  out << "smaa_corner_rounding=" << bridge.smaa_corner_rounding.load(std::memory_order_relaxed)
      << '\n';
  out << "smaa_local_contrast=" << bridge.smaa_local_contrast.load(std::memory_order_relaxed)
      << '\n';
  out << "smaa_predication_enabled="
      << bridge.smaa_predication_enabled.load(std::memory_order_relaxed) << '\n';
  out << "smaa_pred_threshold=" << bridge.smaa_pred_threshold.load(std::memory_order_relaxed)
      << '\n';
  out << "smaa_pred_scale=" << bridge.smaa_pred_scale.load(std::memory_order_relaxed) << '\n';
  out << "smaa_pred_strength=" << bridge.smaa_pred_strength.load(std::memory_order_relaxed) << '\n';

  out << "\n[rubicon_aa]\n";
  out << "rubicon_aa_enabled=" << bridge.rubicon_aa_enabled.load(std::memory_order_relaxed) << '\n';
  out << "rubicon_aa_jitter_enabled="
      << bridge.rubicon_aa_jitter_enabled.load(std::memory_order_relaxed) << '\n';
  out << "rubicon_aa_stability=" << bridge.rubicon_aa_stability.load(std::memory_order_relaxed)
      << '\n';
  out << "rubicon_aa_sharpness=" << bridge.rubicon_aa_sharpness.load(std::memory_order_relaxed)
      << '\n';
  out << "rubicon_aa_clamp_gamma=" << bridge.rubicon_aa_clamp_gamma.load(std::memory_order_relaxed)
      << '\n';
  out << "rubicon_aa_vfx_reactive="
      << bridge.rubicon_aa_vfx_reactive.load(std::memory_order_relaxed) << '\n';
  if (!visual_only) {
    out << "\n[rubicon_sr]\n";
    out << "rubicon_sr_mode=" << bridge.rubicon_sr_mode.load(std::memory_order_relaxed) << '\n';
    out << "rubicon_sr_dynamic_mv=" << bridge.rubicon_sr_dynamic_mv.load(std::memory_order_relaxed)
        << '\n';
    out << "rubicon_sr_mip_bias=" << bridge.rubicon_sr_mip_bias.load(std::memory_order_relaxed)
        << '\n';

    out << "\n[upscaling]\n";
    out << "upscaler_backend=" << bridge.upscaler_backend.load(std::memory_order_relaxed) << '\n';
    out << "upscaler_mode=" << bridge.upscaler_mode.load(std::memory_order_relaxed) << '\n';
    out << "upscaler_base_res=" << bridge.upscaler_base_res.load(std::memory_order_relaxed) << '\n';
    out << "upscaler_target_w=" << bridge.upscaler_target_w.load(std::memory_order_relaxed) << '\n';
    out << "upscaler_target_h=" << bridge.upscaler_target_h.load(std::memory_order_relaxed) << '\n';
    if (const int laa = g_preserved_launcher_aa_mode.load(std::memory_order_relaxed);
        laa >= 0 && laa <= 7) {
      out << "launcher_aa_mode=" << laa << '\n';
    }

    out << "\n[dlss]\n";
    out << "dlss_preset=" << bridge.dlss_preset.load(std::memory_order_relaxed) << '\n';
    out << "dlss_auto_exposure=" << bridge.dlss_auto_exposure.load(std::memory_order_relaxed) << '\n';
    out << "dlss_mip_bias_extra=" << bridge.dlss_mip_bias_extra.load(std::memory_order_relaxed)
        << '\n';
    out << "dlss_jitter_sign_flip=" << bridge.dlss_jitter_sign_flip.load(std::memory_order_relaxed)
        << '\n';
    out << "dlss_mv_sign_flip=" << bridge.dlss_mv_sign_flip.load(std::memory_order_relaxed) << '\n';

    out << "\n[fsr]\n";
    out << "fsr_auto_exposure=" << bridge.fsr_auto_exposure.load(std::memory_order_relaxed) << '\n';
    out << "fsr_sharpness=" << bridge.fsr_sharpness.load(std::memory_order_relaxed) << '\n';
    out << "fsr_mip_bias_extra=" << bridge.fsr_mip_bias_extra.load(std::memory_order_relaxed) << '\n';

    out << "\n[xess]\n";
    out << "xess_auto_exposure=" << bridge.xess_auto_exposure.load(std::memory_order_relaxed) << '\n';
    out << "xess_mip_bias_extra=" << bridge.xess_mip_bias_extra.load(std::memory_order_relaxed)
        << '\n';

    const uint32_t ll_mode_save = bridge.low_latency_mode.load(std::memory_order_relaxed);
    out << "\n[low_latency]\n";
    out << "low_latency_mode=" << ll_mode_save << '\n';
    out << "low_latency_fps_limit=" << bridge.low_latency_fps_limit.load(std::memory_order_relaxed)
        << '\n';

    out << "\n[reflex]\n";
    out << "reflex_mode=" << (ll_mode_save <= 2u ? ll_mode_save : 0u) << '\n';
    out << "reflex_fps_limit=" << bridge.low_latency_fps_limit.load(std::memory_order_relaxed)
        << '\n';
    out << "reflex_markers_enabled=" << bridge.reflex_markers_enabled.load(std::memory_order_relaxed)
        << '\n';
  }

  out << "\n[volumetric_fog]\n";
  out << "volfog_enabled=" << bridge.volfog_enabled.load(std::memory_order_relaxed) << '\n';
  out << "volfog_steps=" << bridge.volfog_steps.load(std::memory_order_relaxed) << '\n';
  out << "volfog_density=" << bridge.volfog_density.load(std::memory_order_relaxed) << '\n';
  out << "volfog_sun_intensity=" << bridge.volfog_sun_intensity.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_anisotropy=" << bridge.volfog_anisotropy.load(std::memory_order_relaxed) << '\n';
  out << "volfog_ambient_intensity="
      << bridge.volfog_ambient_intensity.load(std::memory_order_relaxed) << '\n';
  out << "volfog_extinction_scale="
      << bridge.volfog_extinction_scale.load(std::memory_order_relaxed) << '\n';
  out << "volfog_max_distance=" << bridge.volfog_max_distance.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_height_falloff=" << bridge.volfog_height_falloff.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_height_offset=" << bridge.volfog_height_offset.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_noise_strength=" << bridge.volfog_noise_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_sky_strength=" << bridge.volfog_sky_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_temporal_blend=" << bridge.volfog_temporal_blend.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_shadow_bias=" << bridge.volfog_shadow_bias.load(std::memory_order_relaxed) << '\n';
  out << "volfog_ss_strength=" << bridge.volfog_ss_strength.load(std::memory_order_relaxed) << '\n';
  out << "volfog_focus_bias=" << bridge.volfog_focus_bias.load(std::memory_order_relaxed) << '\n';
  out << "volfog_max_brightness=" << bridge.volfog_max_brightness.load(std::memory_order_relaxed)
      << '\n';
  out << "volfog_start_distance=" << bridge.volfog_start_distance.load(std::memory_order_relaxed)
      << '\n';

  out << "\n[gi]\n";
  out << "gi_enabled=" << bridge.gi_enabled.load(std::memory_order_relaxed) << '\n';
  out << "gi_backend_mode=" << bridge.gi_backend_mode.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_quality=" << bridge.rtgi_quality.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_composite_mode=" << bridge.rtgi_composite_mode.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_max_dist=" << bridge.rtgi_max_dist.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_bias_normal=" << bridge.rtgi_bias_normal.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_bias_dist_scale=" << bridge.rtgi_bias_dist_scale.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_temporal_blend=" << bridge.rtgi_temporal_blend.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_normal_blend=" << bridge.rtgi_normal_blend.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_fog_fade_start=" << bridge.rtgi_fog_fade_start.load(std::memory_order_relaxed) << '\n';
  out << "rtgi_fog_fade_end=" << bridge.rtgi_fog_fade_end.load(std::memory_order_relaxed) << '\n';
  out << "gi_intensity=" << bridge.gi_intensity.load(std::memory_order_relaxed) << '\n';
  out << "gi_near_bounce=" << bridge.gi_near_bounce.load(std::memory_order_relaxed) << '\n';
  out << "gi_world_bounce=" << bridge.gi_world_bounce.load(std::memory_order_relaxed) << '\n';
  out << "gi_sky_rebalance=" << bridge.gi_sky_rebalance.load(std::memory_order_relaxed) << '\n';
  out << "gi_shadow_lift=" << bridge.gi_shadow_lift.load(std::memory_order_relaxed) << '\n';
  out << "gi_saturation=" << bridge.gi_saturation.load(std::memory_order_relaxed) << '\n';
  out << "gi_temporal_blend=" << bridge.gi_temporal_blend.load(std::memory_order_relaxed) << '\n';
  out << "gi_csm_seed_enabled=" << bridge.gi_csm_seed_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "gi_csm_seed_strength=" << bridge.gi_csm_seed_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "gi_max_brightness=" << bridge.gi_max_brightness.load(std::memory_order_relaxed) << '\n';
  out << "gbuf_enabled=" << bridge.gbuf_enabled.load(std::memory_order_relaxed) << '\n';

  out << "\n[ggx]\n";
  out << "ggx_enabled=" << bridge.ggx_enabled.load(std::memory_order_relaxed) << '\n';
  out << "ggx_strength=" << bridge.ggx_strength.load(std::memory_order_relaxed) << '\n';
  out << "ggx_energy_match=" << bridge.ggx_energy_match.load(std::memory_order_relaxed) << '\n';
  out << "ggx_width=" << bridge.ggx_width.load(std::memory_order_relaxed) << '\n';
  out << "ggx_gain=" << bridge.ggx_gain.load(std::memory_order_relaxed) << '\n';
  out << "ggx_fresnel_strength=" << bridge.ggx_fresnel_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "ggx_max_peak=" << bridge.ggx_max_peak.load(std::memory_order_relaxed) << '\n';
  out << "ggx_water_enabled=" << bridge.ggx_water_enabled.load(std::memory_order_relaxed) << '\n';
  out << "ggx_env_strength=" << bridge.ggx_env_strength.load(std::memory_order_relaxed) << '\n';
  out << "ggx_env_energy_comp=" << bridge.ggx_env_energy_comp.load(std::memory_order_relaxed)
      << '\n';
  out << "ggx_diffuse_strength=" << bridge.ggx_diffuse_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "ggx_diffuse_retro=" << bridge.ggx_diffuse_retro.load(std::memory_order_relaxed) << '\n';
  out << "ggx_diffuse_multi=" << bridge.ggx_diffuse_multi.load(std::memory_order_relaxed) << '\n';

  out << "\n[synthetic_normals]\n";
  out << "synth_normal_enabled=" << bridge.synth_normal_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_normal_strength=" << bridge.synth_normal_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_normal_macro_balance="
      << bridge.synth_normal_macro_balance.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_chroma_guard="
      << bridge.synth_normal_chroma_guard.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_spec_fusion="
      << bridge.synth_normal_spec_fusion.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_deblock=" << bridge.synth_normal_deblock.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_normal_toksvig_strength="
      << bridge.synth_normal_toksvig_strength.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_grazing_fade="
      << bridge.synth_normal_grazing_fade.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_flip_y=" << bridge.synth_normal_flip_y.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_normal_max_gens_per_frame="
      << bridge.synth_normal_max_gens_per_frame.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_neural_enabled="
      << bridge.synth_normal_neural_enabled.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_neural_overlap="
      << bridge.synth_normal_neural_overlap.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_neural_detail_blend="
      << bridge.synth_normal_neural_detail_blend.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_neural_strength_scale="
      << bridge.synth_normal_neural_strength_scale.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_neural_pacing="
      << bridge.synth_normal_neural_pacing.load(std::memory_order_relaxed) << '\n';
  out << "synth_normal_neural_opengl_y="
      << bridge.synth_normal_neural_opengl_y.load(std::memory_order_relaxed) << '\n';

  out << "\n[neural_specular]\n";
  out << "synth_spec_mode=" << bridge.synth_spec_mode.load(std::memory_order_relaxed) << '\n';
  out << "synth_spec_rough_blend=" << bridge.synth_spec_rough_blend.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_spec_f0_blend=" << bridge.synth_spec_f0_blend.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_spec_f0_gain=" << bridge.synth_spec_f0_gain.load(std::memory_order_relaxed) << '\n';
  out << "synth_spec_rough_scale=" << bridge.synth_spec_rough_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_spec_rough_bias=" << bridge.synth_spec_rough_bias.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_spec_metallic_sens="
      << bridge.synth_spec_metallic_sens.load(std::memory_order_relaxed) << '\n';
  out << "synth_spec_cavity_strength="
      << bridge.synth_spec_cavity_strength.load(std::memory_order_relaxed) << '\n';

  out << "synth_spec_tf1_fusion=" << bridge.synth_spec_tf1_fusion.load(std::memory_order_relaxed)
      << '\n';
  out << "synth_spec_max_gens_per_frame="
      << bridge.synth_spec_max_gens_per_frame.load(std::memory_order_relaxed) << '\n';
  out << "synth_spec_neural_enabled="
      << bridge.synth_spec_neural_enabled.load(std::memory_order_relaxed) << '\n';
  out << "synth_spec_neural_overlap="
      << bridge.synth_spec_neural_overlap.load(std::memory_order_relaxed) << '\n';
  out << "synth_spec_neural_pacing="
      << bridge.synth_spec_neural_pacing.load(std::memory_order_relaxed) << '\n';

  out << "\n[detail_textures]\n";
  out << "detail_map_enabled=" << bridge.detail_map_enabled.load(std::memory_order_relaxed) << '\n';
  out << "detail_normal_strength=" << bridge.detail_normal_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "detail_rough_strength=" << bridge.detail_rough_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "detail_cavity_strength=" << bridge.detail_cavity_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "detail_tile_scale=" << bridge.detail_tile_scale.load(std::memory_order_relaxed) << '\n';
  out << "detail_max_dist=" << bridge.detail_max_dist.load(std::memory_order_relaxed) << '\n';
  out << "detail_dist_octave_falloff="
      << bridge.detail_dist_octave_falloff.load(std::memory_order_relaxed) << '\n';
  out << "detail_toksvig_strength="
      << bridge.detail_toksvig_strength.load(std::memory_order_relaxed) << '\n';

  out << "\n[terrain_tess]\n";
  out << "terrain_tess_enabled=" << bridge.terrain_tess_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "terrain_tess_max_factor="
      << bridge.terrain_tess_max_factor.load(std::memory_order_relaxed) << '\n';
  out << "terrain_tess_target_px="
      << bridge.terrain_tess_target_px.load(std::memory_order_relaxed) << '\n';
  out << "terrain_tess_phong_alpha="
      << bridge.terrain_tess_phong_alpha.load(std::memory_order_relaxed) << '\n';
  out << "terrain_tess_disp_amp="
      << bridge.terrain_tess_disp_amp.load(std::memory_order_relaxed) << '\n';
  out << "terrain_tess_tex_relief="
      << bridge.terrain_tess_tex_relief.load(std::memory_order_relaxed) << '\n';
  out << "terrain_tess_min_extent="
      << bridge.terrain_tess_min_extent.load(std::memory_order_relaxed) << '\n';
  out << "terrain_tess_shadow_subdiv="
      << bridge.terrain_tess_shadow_subdiv.load(std::memory_order_relaxed) << '\n';

  out << "\n[debug]\n";
  if (!visual_only) {
    out << "depth_reversed_mode=" << bridge.depth_reversed_mode.load(std::memory_order_relaxed)
        << '\n';
    out << "auto_camera_planes=" << bridge.auto_camera_planes.load(std::memory_order_relaxed) << '\n';
    out << "depth_near=" << bridge.depth_near.load(std::memory_order_relaxed) << '\n';
    out << "depth_far=" << bridge.depth_far.load(std::memory_order_relaxed) << '\n';
    out << "depth_vis_scale=" << bridge.depth_vis_scale.load(std::memory_order_relaxed) << '\n';
    out << "decode_scene_7e3=" << bridge.decode_scene_7e3.load(std::memory_order_relaxed) << '\n';
    out << "shadow_contrast=" << bridge.shadow_contrast.load(std::memory_order_relaxed) << '\n';
    out << "grid_scale=" << bridge.grid_scale.load(std::memory_order_relaxed) << '\n';
    out << "matrix_transpose=" << bridge.matrix_transpose.load(std::memory_order_relaxed) << '\n';
    out << "split_pos=" << bridge.split_pos.load(std::memory_order_relaxed) << '\n';
  }
  out << "planar_reflection_half_res="
      << bridge.planar_reflection_half_res.load(std::memory_order_relaxed) << '\n';
  out << "planar_reflect_all_mappieces="
      << bridge.planar_reflect_all_mappieces.load(std::memory_order_relaxed) << '\n';

  {
    const auto& lod_state = GetMeshLodState();
    out << "\n[lod]\n";
    out << "disable_mesh_lod=" << lod_state.disable_mesh_lod.load(std::memory_order_relaxed)
        << '\n';
    out << "disable_shadow_lod=" << lod_state.disable_shadow_lod.load(std::memory_order_relaxed)
        << '\n';
  }
  {
    const auto& ms = GetMapShadowState();
    out << "\n[map_shadows]\n";
    out << "enable_all_map_shadows=" << ms.enable_all_map_shadows.load(std::memory_order_relaxed)
        << '\n';
    out << "enable_object_shadows=" << ms.enable_object_shadows.load(std::memory_order_relaxed)
        << '\n';
    out << "replace_sparse_retail_smd="
        << ms.replace_sparse_retail_smd.load(std::memory_order_relaxed) << '\n';
    out << "promote_shadow_receiver=" << ms.promote_shadow_receiver.load(std::memory_order_relaxed)
        << '\n';
  }
  {
    const auto& sky = GetSkySunAlignState();
    out << "\n[sky_align]\n";
    out << "align_skybox_to_sun=" << sky.align_skybox_to_sun.load(std::memory_order_relaxed)
        << '\n';
  }

  out << "\n[sfx_upsampling]\n";
  out << "sfx_upsample_enabled=" << bridge.sfx_upsample_enabled.load(std::memory_order_relaxed)
      << '\n';
  out << "sfx_upsample_mode=" << bridge.sfx_upsample_mode.load(std::memory_order_relaxed) << '\n';
  out << "sfx_upsample_strength=" << bridge.sfx_upsample_strength.load(std::memory_order_relaxed)
      << '\n';
  out << "sfx_upsample_detail=" << bridge.sfx_upsample_detail.load(std::memory_order_relaxed)
      << '\n';
  out << "sfx_upsample_max_footprint="
      << bridge.sfx_upsample_max_footprint.load(std::memory_order_relaxed) << '\n';

  out << "\n[point_lights]\n";
  out << "fplus_enabled=" << bridge.fplus_enabled.load(std::memory_order_relaxed) << '\n';
  if (!visual_only) {
    out << "added_dynamic_pointlights="
        << bridge.added_dynamic_pointlights_enabled.load(std::memory_order_relaxed) << '\n';
  }
  out << "fplus_capture_native_lights="
      << bridge.fplus_capture_native_lights.load(std::memory_order_relaxed) << '\n';
  out << "fplus_diffuse_gain=" << bridge.fplus_diffuse_gain.load(std::memory_order_relaxed) << '\n';
  out << "fplus_spec_gain=" << bridge.fplus_spec_gain.load(std::memory_order_relaxed) << '\n';
  out << "fplus_falloff_smooth=" << bridge.fplus_falloff_smooth.load(std::memory_order_relaxed)
      << '\n';
  out << "fplus_volfog_gain=" << bridge.fplus_volfog_gain.load(std::memory_order_relaxed) << '\n';
  out << "disable_native_fill_light="
      << bridge.disable_native_fill_light.load(std::memory_order_relaxed) << '\n';
  out << "native_fill_light_scale="
      << bridge.native_fill_light_scale.load(std::memory_order_relaxed) << '\n';
  out << "disable_native_point_lights="
      << bridge.disable_native_point_lights.load(std::memory_order_relaxed) << '\n';
  out << "fplus_shadow_samples="
      << bridge.fplus_shadow_samples.load(std::memory_order_relaxed) << '\n';
  out << "fplus_shadow_blur_enabled="
      << bridge.fplus_shadow_blur_enabled.load(std::memory_order_relaxed) << '\n';
  out << "fplus_shadow_volfog="
      << bridge.fplus_shadow_volfog.load(std::memory_order_relaxed) << '\n';

  out << "\n[space_sky]\n";
  // Real-Space Observatory skybox is strictly opt-in per Map/Mission preset (active on B7 by
  // default); never persist space_sky_enabled=1 into Global Default (acfa_f6_settings.ini).
  const uint32_t save_space_sky_en =
      visual_only ? bridge.space_sky_enabled.load(std::memory_order_relaxed) : 0u;
  out << "space_sky_enabled=" << save_space_sky_en << '\n';
  out << "space_sky_replace_vanilla="
      << bridge.space_sky_replace_vanilla.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_preset=" << bridge.space_sky_preset.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_obs_lat_deg=" << bridge.space_sky_obs_lat_deg.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_obs_lon_deg=" << bridge.space_sky_obs_lon_deg.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_use_live_utc="
      << bridge.space_sky_use_live_utc.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_time_scale=" << bridge.space_sky_time_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_use_3d_parallax="
      << bridge.space_sky_use_3d_parallax.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_obs_pc_x=" << bridge.space_sky_obs_pc_x.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_obs_pc_y=" << bridge.space_sky_obs_pc_y.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_obs_pc_z=" << bridge.space_sky_obs_pc_z.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_world_yaw_deg="
      << bridge.space_sky_world_yaw_deg.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_world_pitch_deg="
      << bridge.space_sky_world_pitch_deg.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_world_roll_deg="
      << bridge.space_sky_world_roll_deg.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_exposure=" << bridge.space_sky_exposure.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_milkyway_gain="
      << bridge.space_sky_milkyway_gain.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_dso_gain=" << bridge.space_sky_dso_gain.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_dso_scale=" << bridge.space_sky_dso_scale.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_star_gain=" << bridge.space_sky_star_gain.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_star_size=" << bridge.space_sky_star_size.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_mag_limit=" << bridge.space_sky_mag_limit.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_saturation=" << bridge.space_sky_saturation.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_glass_preserve="
      << bridge.space_sky_glass_preserve.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_refl_blend="
      << bridge.space_sky_refl_blend.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_glass_fresnel="
      << bridge.space_sky_glass_fresnel.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_glass_transmission="
      << bridge.space_sky_glass_transmission.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_glass_tint="
      << bridge.space_sky_glass_tint.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_blur=" << bridge.space_sky_blur.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_dof_auto=" << bridge.space_sky_dof_auto.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_parallax=" << bridge.space_sky_parallax.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_contrast=" << bridge.space_sky_contrast.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_twinkle=" << bridge.space_sky_twinkle.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_horizon_fade=" << bridge.space_sky_horizon_fade.load(std::memory_order_relaxed)
      << '\n';
  out << "space_sky_diffraction_spikes="
      << bridge.space_sky_diffraction_spikes.load(std::memory_order_relaxed) << '\n';
  out << "space_sky_coord_grid=" << bridge.space_sky_coord_grid.load(std::memory_order_relaxed)
      << '\n';

  if (!visual_only) {
    out << "\n[ui]\n";
    out << "ui_dev_mode=" << g_ui_dev_mode.load(std::memory_order_relaxed) << '\n';
  }

  out.flush();
  const bool write_ok = out.good();
  out.close();
  if (!write_ok) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
#ifdef _WIN32
  if (!MoveFileExW(tmp_path.c_str(), path.c_str(),
                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
  return true;
#else
  std::filesystem::rename(tmp_path, path, ec);
  if (ec) {
    std::filesystem::remove(tmp_path, ec);
    return false;
  }
  return true;
#endif
}

bool SaveF6Settings(const AcfaFoundationBridge& bridge, std::filesystem::path* out_path = nullptr) {
  const auto path = GetF6SettingsPath();
  if (out_path) {
    *out_path = path;
  }
  return SaveF6SettingsToPath(bridge, path, false);
}

bool IsGlobalNonVisualSection(std::string_view sec) {
  return sec == "ssaa" || sec == "smaa" || sec == "rubicon_aa" || sec == "rubicon_sr" ||
         sec == "upscaling" || sec == "dlss" || sec == "fsr" || sec == "xess" ||
         sec == "low_latency" || sec == "reflex" || sec == "performance" || sec == "ui";
}

bool LoadF6SettingsFromPath(AcfaFoundationBridge& bridge, const std::filesystem::path& path,
                            bool visual_only = false) {
  std::ifstream in(path);
  if (!in.is_open()) {
    return false;
  }

  bool saw_shadow_filter_mode = false;
  bool saw_shadow_pcss_enabled = false;
  bool saw_shadow_c0_bias_version = false;
  bool saw_upscaler_backend = false;
  bool saw_low_latency_mode = false;
  bool saw_low_latency_fps = false;
  std::string cur_section;
  std::string line;
  while (std::getline(in, line)) {
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
      continue;
    }
    if (trimmed[0] == '[') {
      const size_t close = trimmed.find(']');
      if (close != std::string::npos && close > 1u) {
        cur_section = Trim(std::string_view(trimmed).substr(1u, close - 1u));
      }
      continue;
    }
    const size_t eq = trimmed.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = Trim(std::string_view(trimmed).substr(0, eq));
    const std::string val = Trim(std::string_view(trimmed).substr(eq + 1));
    if (key.empty() || val.empty()) {
      continue;
    }
    if (visual_only) {
      if (IsGlobalNonVisualSection(cur_section)) {
        continue;
      }
      if (cur_section == "debug" && key != "planar_reflection_half_res" &&
          key != "planar_reflect_all_mappieces") {
        continue;
      }
      // Also guard global/hardware-backend keys even if a legacy or map preset contains them so
      // entering a mission never overrides the user's GPU backend, DXR, AA, or quality choices.
      if (key.starts_with("upscaler_") || key.starts_with("rubicon_sr_") ||
          key.starts_with("dlss_") || key.starts_with("fsr_") ||
          key.starts_with("xess_") || key.starts_with("low_latency_") ||
          key.starts_with("reflex_") || key.starts_with("ssaa_") ||
          key == "launcher_aa_mode" || key == "smaa_enabled" || key == "rubicon_aa_enabled" ||
          key == "ao_backend_mode" || key == "gi_backend_mode" ||
          key == "shadow_backend_mode" || key == "refl_backend_mode" ||
          key == "gtao_enabled" || key == "gi_enabled" ||
          key == "shadow_override_enabled" || key == "shadow_filter_mode" ||
          key == "shadow_pcss_enabled" || key == "shadow_resolution_scale" ||
          key == "ggx_enabled" || key == "disable_dof" || key == "dof_mode" ||
          key == "bloom_mode" || key == "volfog_enabled" || key == "auto_exp_mode" ||
          key == "synth_spec_mode" || key == "rtao_samples" || key == "rtao_half_res" ||
          key == "refl_half_res" || key == "rt_shadow_samples" ||
          key == "planar_reflection_half_res" || key == "planar_reflect_all_mappieces" ||
          key == "single_tile_enabled" ||
          key == "xenos_disable_2x_msaa" || key == "host_resolve_bypass_enabled" ||
          key == "zprepass_enabled" || key == "shadow_mask_enabled" ||
          key == "volfog_froxel_enabled" || key == "gi_checkerboard_enabled" ||
          key == "rt_xfer_skip_color_to_stencil" || key == "perf_show_mini_hud" ||
          key == "depth_reversed_mode" || key == "auto_camera_planes" || key == "depth_near" ||
          key == "depth_far" || key == "depth_vis_scale" || key == "decode_scene_7e3" ||
          key == "shadow_contrast" || key == "grid_scale" || key == "matrix_transpose" ||
          key == "split_pos" || key == "ui_dev_mode") {
        continue;
      }
    }

    // [gtao]
    if (key == "gtao_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.gtao_enabled);
    } else if (key == "ao_backend_mode") {
      ParseAndStoreUint(val, 0u, 1u, bridge.ao_backend_mode);
    } else if (key == "gtao_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.gtao_strength);
    } else if (key == "gtao_power") {
      ParseAndStoreFloat(val, 0.5f, 3.0f, bridge.gtao_power);
    } else if (key == "gtao_radius") {
      ParseAndStoreFloat(val, 0.3f, 8.0f, bridge.gtao_radius);
    } else if (key == "gtao_distance_scale") {
      ParseAndStoreFloat(val, 0.0f, 0.10f, bridge.gtao_distance_scale);
    } else if (key == "gtao_thickness") {
      ParseAndStoreFloat(val, 0.1f, 1.0f, bridge.gtao_thickness);
    } else if (key == "gtao_multi_bounce") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.gtao_multi_bounce);
    } else if (key == "gtao_emissive_protect") {
      ParseAndStoreFloat(val, 0.05f, 2.0f, bridge.gtao_emissive_protect);
    } else if (key == "gtao_slices") {
      ParseAndStoreUint(val, 1u, 3u, bridge.gtao_slices);
    } else if (key == "gtao_steps") {
      ParseAndStoreUint(val, 4u, 8u, bridge.gtao_steps);
    } else if (key == "gtao_half_res") {
      ParseAndStoreUint(val, 0u, 1u, bridge.gtao_half_res);
    } else if (key == "rtao_samples") {
      ParseAndStoreUint(val, 2u, 8u, bridge.rtao_samples);
    } else if (key == "rtao_near_radius") {
      ParseAndStoreFloat(val, 0.5f, 30.0f, bridge.rtao_near_radius);
    } else if (key == "rtao_macro_radius") {
      ParseAndStoreFloat(val, 4.0f, 200.0f, bridge.rtao_macro_radius);
    } else if (key == "rtao_macro_weight") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.rtao_macro_weight);
    } else if (key == "rtao_max_dist") {
      ParseAndStoreFloat(val, 200.0f, 15000.0f, bridge.rtao_max_dist);
    } else if (key == "rtao_falloff_power") {
      ParseAndStoreFloat(val, 0.5f, 4.0f, bridge.rtao_falloff_power);
    } else if (key == "rtao_bias_normal") {
      ParseAndStoreFloat(val, 0.01f, 0.50f, bridge.rtao_bias_normal);
    } else if (key == "rtao_bias_dist_scale") {
      ParseAndStoreFloat(val, 0.0f, 0.01f, bridge.rtao_bias_dist_scale);
    } else if (key == "rtao_temporal_alpha") {
      ParseAndStoreFloat(val, 0.04f, 0.50f, bridge.rtao_temporal_alpha);
    } else if (key == "rtao_half_res") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rtao_half_res);
    }
    // [reflections]
    else if (key == "refl_backend_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.refl_backend_mode);
    } else if (key == "refl_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.refl_strength);
    } else if (key == "refl_max_roughness") {
      ParseAndStoreFloat(val, 0.10f, 0.90f, bridge.refl_max_roughness);
    } else if (key == "refl_fresnel_boost") {
      ParseAndStoreFloat(val, 0.10f, 3.0f, bridge.refl_fresnel_boost);
    } else if (key == "refl_max_brightness") {
      ParseAndStoreFloat(val, 0.25f, 12.0f, bridge.refl_max_brightness);
    } else if (key == "refl_max_dist") {
      ParseAndStoreFloat(val, 50.0f, 5000.0f, bridge.refl_max_dist);
    } else if (key == "refl_thickness") {
      ParseAndStoreFloat(val, 0.10f, 3.0f, bridge.refl_thickness);
    } else if (key == "refl_steps") {
      ParseAndStoreUint(val, 16u, 96u, bridge.refl_steps);
    } else if (key == "refl_rays") {
      ParseAndStoreUint(val, 1u, 2u, bridge.refl_rays);
    } else if (key == "refl_half_res") {
      ParseAndStoreUint(val, 0u, 1u, bridge.refl_half_res);
    } else if (key == "refl_temporal_alpha") {
      ParseAndStoreFloat(val, 0.04f, 0.40f, bridge.refl_temporal_alpha);
    } else if (key == "water_tess_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.water_tess_enabled);
    } else if (key == "water_wave_height") {
      ParseAndStoreFloat(val, 0.0f, 1.5f, bridge.water_wave_height);
    } else if (key == "water_aniso_mode") {
      ParseAndStoreUint(val, 0u, 4u, bridge.water_aniso_mode);
    } else if (key == "water_normal_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.water_normal_strength);
    } else if (key == "water_normal_mip_bias") {
      ParseAndStoreFloat(val, -1.5f, 2.5f, bridge.water_normal_mip_bias);
    } else if (key == "water_res_mip_comp") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.water_res_mip_comp);
    } else if (key == "water_planar_refl_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.water_planar_refl_strength);
    } else if (key == "water_fresnel_power") {
      ParseAndStoreFloat(val, 0.25f, 3.0f, bridge.water_fresnel_power);
    } else if (key == "water_fresnel_scale") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.water_fresnel_scale);
    } else if (key == "water_refract_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.water_refract_strength);
    } else if (key == "water_spec_scale") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.water_spec_scale);
    }
    // [contact_shadows]
    else if (key == "contact_shadow_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.contact_shadow_enabled);
    } else if (key == "contact_shadow_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.contact_shadow_strength);
    } else if (key == "contact_shadow_length") {
      ParseAndStoreFloat(val, 0.5f, 15.0f, bridge.contact_shadow_length);
    } else if (key == "contact_shadow_dist_scale") {
      ParseAndStoreFloat(val, 0.0f, 0.10f, bridge.contact_shadow_dist_scale);
    } else if (key == "contact_shadow_thickness") {
      ParseAndStoreFloat(val, 0.05f, 2.5f, bridge.contact_shadow_thickness);
    } else if (key == "contact_shadow_bias") {
      ParseAndStoreFloat(val, 0.005f, 0.25f, bridge.contact_shadow_bias);
    } else if (key == "contact_shadow_steps") {
      ParseAndStoreUint(val, 8u, 32u, bridge.contact_shadow_steps);
    } else if (key == "contact_shadow_flip_sun") {
      ParseAndStoreUint(val, 0u, 1u, bridge.contact_shadow_flip_sun);
    }
    // [shadows]
    else if (key == "shadow_backend_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.shadow_backend_mode);
    } else if (key == "rt_shadow_bypass_guest_csm") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rt_shadow_bypass_guest_csm);
    } else if (key == "rt_shadow_sun_radius") {
      ParseAndStoreFloat(val, 0.0f, 0.06f, bridge.rt_shadow_sun_radius);
    } else if (key == "rt_shadow_max_dist") {
      ParseAndStoreFloat(val, 500.0f, 30000.0f, bridge.rt_shadow_max_dist);
    } else if (key == "rt_shadow_samples") {
      ParseAndStoreUint(val, 1u, 2u, bridge.rt_shadow_samples);
    } else if (key == "rt_shadow_denoise_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rt_shadow_denoise_enabled);
    } else if (key == "rt_shadow_temporal_alpha") {
      ParseAndStoreFloat(val, 0.04f, 0.50f, bridge.rt_shadow_temporal_alpha);
    } else if (key == "rt_shadow_bias_normal") {
      ParseAndStoreFloat(val, 0.001f, 0.50f, bridge.rt_shadow_bias_normal);
    } else if (key == "rt_shadow_bias_dist_scale") {
      ParseAndStoreFloat(val, 0.0f, 0.02f, bridge.rt_shadow_bias_dist_scale);
    } else if (key == "rt_shadow_dynamic_actors") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rt_shadow_dynamic_actors);
    } else if (key == "rt_shadow_volfog_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rt_shadow_volfog_enabled);
    } else if (key == "rt_shadow_gi_seed_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rt_shadow_gi_seed_enabled);
    } else if (key == "rt_shadow_flip_sun") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rt_shadow_flip_sun);
    } else if (key == "vsm_pcf_taps") {
      ParseAndStoreUint(val, 1u, 12u, bridge.vsm_pcf_taps);
    } else if (key == "vsm_pcf_radius") {
      ParseAndStoreFloat(val, 0.0f, 4.0f, bridge.vsm_pcf_radius);
    } else if (key == "vsm_normal_bias") {
      ParseAndStoreFloat(val, 0.05f, 4.0f, bridge.vsm_normal_bias);
    } else if (key == "vsm_slope_bias") {
      ParseAndStoreFloat(val, 0.0f, 4.0f, bridge.vsm_slope_bias);
    } else if (key == "vsm_max_dirty_pages") {
      ParseAndStoreUint(val, 16u, 256u, bridge.vsm_max_dirty_pages);
    } else if (key == "vsm_static_cache_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.vsm_static_cache_enabled);
    } else if (key == "vsm_debug_page_grid") {
      ParseAndStoreUint(val, 0u, 1u, bridge.vsm_debug_page_grid);
    } else if (key == "shadow_override_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_override_enabled);
    } else if (key == "shadow_filter_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.shadow_filter_mode);
      saw_shadow_filter_mode = true;
    } else if (key == "shadow_c0_split_scale") {
      ParseAndStoreFloat(val, 0.25f, 2.0f, bridge.shadow_c0_split_scale);
    } else if (key == "shadow_cascade_scale") {
      ParseAndStoreFloat(val, 1.0f, 4.0f, bridge.shadow_cascade_scale);
    } else if (key == "shadow_force_4cascade") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_force_4cascade);
    } else if (key == "shadow_pancaking_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_pancaking_enabled);
    } else if (key == "shadow_caster_extrusion") {
      ParseAndStoreFloat(val, 0.0f, 4000.0f, bridge.shadow_caster_extrusion);
    } else if (key == "shadow_disable_caster_cull") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_disable_caster_cull);
    } else if (key == "shadow_c0_bias_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_c0_bias_scale);
    } else if (key == "shadow_c0_bias_version") {
      try {
        const unsigned long ver = std::stoul(val);
        saw_shadow_c0_bias_version = (ver >= 2ul);
      } catch (...) {
      }
    } else if (key == "shadow_c1_bias_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_c1_bias_scale);
    } else if (key == "shadow_param_a_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_param_a_scale);
    } else if (key == "shadow_param_b_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_param_b_scale);
    } else if (key == "shadow_gpu_depth_bias_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_gpu_depth_bias_scale);
    } else if (key == "shadow_gpu_slope_bias_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_gpu_slope_bias_scale);
    } else if (key == "shadow_gpu_slope_bias_add") {
      ParseAndStoreFloat(val, -4.0f, 4.0f, bridge.shadow_gpu_slope_bias_add);
    } else if (key == "shadow_pcf_sync_grid") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_pcf_sync_grid);
    } else if (key == "shadow_pcf_scale") {
      ParseAndStoreFloat(val, 0.50f, 2.50f, bridge.shadow_pcf_scale);
    } else if (key == "shadow_pcf_jitter") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.shadow_pcf_jitter);
    } else if (key == "shadow_darkness_scale") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.shadow_darkness_scale);
    } else if (key == "shadow_pcss_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_pcss_enabled);
      saw_shadow_pcss_enabled = true;
    } else if (key == "shadow_pcss_quality") {
      ParseAndStoreUint(val, 0u, 1u, bridge.shadow_pcss_quality);
    } else if (key == "shadow_pcss_light_size") {
      ParseAndStoreFloat(val, 0.0005f, 0.0100f, bridge.shadow_pcss_light_size);
    } else if (key == "shadow_pcss_penumbra_scale") {
      ParseAndStoreFloat(val, 0.01f, 1.00f, bridge.shadow_pcss_penumbra_scale);
    } else if (key == "shadow_pcss_max_radius") {
      ParseAndStoreFloat(val, 0.0005f, 0.0150f, bridge.shadow_pcss_max_radius);
    } else if (key == "shadow_pcss_blocker_bias") {
      ParseAndStoreFloat(val, 0.0000f, 0.0050f, bridge.shadow_pcss_blocker_bias);
    } else if (key == "shadow_resolution_scale") {
      try {
        const int v = std::stoi(val);
        if (v == 1 || v == 2) {
          g_preserved_shadow_resolution_scale.store(v, std::memory_order_relaxed);
        }
      } catch (...) {
      }
    }
    // [motion_blur]
    else if (key == "disable_motion_blur") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_motion_blur);
    } else if (key == "disable_zoom_blur") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_zoom_blur);
    } else if (key == "disable_sfx_blur") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_sfx_blur);
    } else if (key == "disable_dof") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_dof);
    } else if (key == "disable_film_grain") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_film_grain);
    }
    // [image]
    else if (key == "image_grade_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.image_grade_enabled);
    } else if (key == "image_exposure") {
      ParseAndStoreFloat(val, 0.25f, 3.00f, bridge.image_exposure);
    } else if (key == "image_brightness") {
      ParseAndStoreFloat(val, 0.50f, 1.50f, bridge.image_brightness);
    } else if (key == "image_gamma") {
      ParseAndStoreFloat(val, 0.50f, 2.00f, bridge.image_gamma);
    } else if (key == "image_contrast") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.image_contrast);
    } else if (key == "image_shadows") {
      ParseAndStoreFloat(val, 0.25f, 2.00f, bridge.image_shadows);
    } else if (key == "image_highlights") {
      ParseAndStoreFloat(val, 0.25f, 2.00f, bridge.image_highlights);
    } else if (key == "image_saturation") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.image_saturation);
    } else if (key == "image_vibrance") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.image_vibrance);
    } else if (key == "image_temperature") {
      ParseAndStoreFloat(val, 0.50f, 1.50f, bridge.image_temperature);
    } else if (key == "image_tint") {
      ParseAndStoreFloat(val, 0.50f, 1.50f, bridge.image_tint);
    }
    // [sharpen]
    else if (key == "sharpen_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.sharpen_mode);
    } else if (key == "sharpen_strength") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.sharpen_strength);
    } else if (key == "sharpen_noise_floor") {
      ParseAndStoreFloat(val, 0.002f, 0.060f, bridge.sharpen_noise_floor);
    } else if (key == "sharpen_edge_protect") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.sharpen_edge_protect);
    } else if (key == "sharpen_halo_limit") {
      ParseAndStoreFloat(val, 0.000f, 0.150f, bridge.sharpen_halo_limit);
    } else if (key == "sharpen_debug_mask") {
      bridge.sharpen_debug_mask.store(0u, std::memory_order_relaxed);
    } else if (key == "sharpen_split_compare") {
      bridge.sharpen_split_compare.store(0u, std::memory_order_relaxed);
    }
    // [bloom]
    else if (key == "bloom_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.bloom_mode);
    } else if (key == "bloom_intensity") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.bloom_intensity);
    } else if (key == "bloom_threshold") {
      ParseAndStoreFloat(val, 0.05f, 3.00f, bridge.bloom_threshold);
    } else if (key == "bloom_knee") {
      ParseAndStoreFloat(val, 0.05f, 1.00f, bridge.bloom_knee);
    } else if (key == "bloom_scatter") {
      ParseAndStoreFloat(val, 0.25f, 0.92f, bridge.bloom_scatter);
    } else if (key == "bloom_radius") {
      ParseAndStoreFloat(val, 0.50f, 2.00f, bridge.bloom_radius);
    } else if (key == "bloom_saturation") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.bloom_saturation);
    } else if (key == "bloom_use_mission_tint") {
      ParseAndStoreUint(val, 0u, 1u, bridge.bloom_use_mission_tint);
    } else if (key == "og_bloom_quality") {
      ParseAndStoreUint(val, 0u, 1u, bridge.og_bloom_quality);
    } else if (key == "og_bloom_karis") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.og_bloom_karis);
    } else if (key == "og_bloom_radius") {
      ParseAndStoreFloat(val, 0.50f, 1.50f, bridge.og_bloom_radius);
    } else if (key == "og_bloom_intensity") {
      ParseAndStoreFloat(val, 0.50f, 1.50f, bridge.og_bloom_intensity);
    }
    // [auto_exposure]
    else if (key == "auto_exp_mode") {
      ParseAndStoreUint(val, 0u, 1u, bridge.auto_exp_mode);
    } else if (key == "auto_exp_ev_comp") {
      ParseAndStoreFloat(val, -3.0f, 3.0f, bridge.auto_exp_ev_comp);
    } else if (key == "auto_exp_key_value") {
      ParseAndStoreFloat(val, 0.05f, 0.60f, bridge.auto_exp_key_value);
    } else if (key == "auto_exp_use_mission_key") {
      ParseAndStoreUint(val, 0u, 1u, bridge.auto_exp_use_mission_key);
    } else if (key == "auto_exp_min_ev") {
      ParseAndStoreFloat(val, -6.0f, 0.0f, bridge.auto_exp_min_ev);
    } else if (key == "auto_exp_max_ev") {
      ParseAndStoreFloat(val, 0.0f, 6.0f, bridge.auto_exp_max_ev);
    } else if (key == "auto_exp_speed_up") {
      ParseAndStoreFloat(val, 0.2f, 12.0f, bridge.auto_exp_speed_up);
    } else if (key == "auto_exp_speed_down") {
      ParseAndStoreFloat(val, 0.2f, 12.0f, bridge.auto_exp_speed_down);
    } else if (key == "auto_exp_low_pct") {
      ParseAndStoreFloat(val, 0.0f, 0.80f, bridge.auto_exp_low_pct);
    } else if (key == "auto_exp_high_pct") {
      ParseAndStoreFloat(val, 0.50f, 0.99f, bridge.auto_exp_high_pct);
    } else if (key == "auto_exp_center_weight") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.auto_exp_center_weight);
    } else if (key == "auto_exp_sky_weight") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.auto_exp_sky_weight);
    } else if (key == "auto_exp_ggx_spec_reject") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.auto_exp_ggx_spec_reject);
    } else if (key == "auto_exp_highlight_rolloff") {
      ParseAndStoreUint(val, 0u, 1u, bridge.auto_exp_highlight_rolloff);
    } else if (key == "auto_exp_shoulder_start") {
      ParseAndStoreFloat(val, 0.50f, 1.40f, bridge.auto_exp_shoulder_start);
    }
    // [dof]
    else if (key == "dof_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.dof_mode);
    } else if (key == "dof_quality") {
      ParseAndStoreUint(val, 0u, 2u, bridge.dof_quality);
    } else if (key == "dof_intensity_scale") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.dof_intensity_scale);
    } else if (key == "dof_near_scale") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.dof_near_scale);
    } else if (key == "dof_far_scale") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.dof_far_scale);
    } else if (key == "dof_focus_dist_scale") {
      ParseAndStoreFloat(val, 0.25f, 3.0f, bridge.dof_focus_dist_scale);
    } else if (key == "dof_focus_range_scale") {
      ParseAndStoreFloat(val, 0.25f, 3.0f, bridge.dof_focus_range_scale);
    } else if (key == "dof_max_radius_px") {
      ParseAndStoreFloat(val, 4.0f, 32.0f, bridge.dof_max_radius_px);
    } else if (key == "dof_bokeh_highlight") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.dof_bokeh_highlight);
    } else if (key == "og_dof_quality") {
      ParseAndStoreUint(val, 0u, 2u, bridge.og_dof_quality);
    } else if (key == "og_dof_radius") {
      ParseAndStoreFloat(val, 0.35f, 2.50f, bridge.og_dof_radius);
    } else if (key == "og_dof_edge_protect") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.og_dof_edge_protect);
    } else if (key == "og_dof_karis") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.og_dof_karis);
    }
    // [smaa]
    else if (key == "smaa_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.smaa_enabled);
    } else if (key == "smaa_preset") {
      ParseAndStoreUint(val, 0u, 3u, bridge.smaa_preset);
    } else if (key == "smaa_threshold") {
      ParseAndStoreFloat(val, 0.02f, 0.25f, bridge.smaa_threshold);
    } else if (key == "smaa_max_search_steps") {
      ParseAndStoreUint(val, 4u, 32u, bridge.smaa_max_search_steps);
    } else if (key == "smaa_max_search_steps_diag") {
      ParseAndStoreUint(val, 0u, 20u, bridge.smaa_max_search_steps_diag);
    } else if (key == "smaa_corner_rounding") {
      ParseAndStoreUint(val, 0u, 100u, bridge.smaa_corner_rounding);
    } else if (key == "smaa_local_contrast") {
      ParseAndStoreFloat(val, 1.0f, 4.0f, bridge.smaa_local_contrast);
    } else if (key == "smaa_predication_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.smaa_predication_enabled);
    } else if (key == "smaa_pred_threshold") {
      ParseAndStoreFloat(val, 0.002f, 0.05f, bridge.smaa_pred_threshold);
    } else if (key == "smaa_pred_scale") {
      ParseAndStoreFloat(val, 1.0f, 4.0f, bridge.smaa_pred_scale);
    } else if (key == "smaa_pred_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.smaa_pred_strength);
    }
    // [rubicon_aa]
    else if (key == "rubicon_aa_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rubicon_aa_enabled);
    } else if (key == "rubicon_aa_jitter_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rubicon_aa_jitter_enabled);
    } else if (key == "rubicon_aa_stability") {
      ParseAndStoreFloat(val, 0.50f, 0.97f, bridge.rubicon_aa_stability);
    } else if (key == "rubicon_aa_sharpness") {
      ParseAndStoreFloat(val, 0.00f, 1.00f, bridge.rubicon_aa_sharpness);
    } else if (key == "rubicon_aa_clamp_gamma") {
      ParseAndStoreFloat(val, 0.75f, 2.50f, bridge.rubicon_aa_clamp_gamma);
    } else if (key == "rubicon_aa_vfx_reactive") {
      ParseAndStoreFloat(val, 0.00f, 2.00f, bridge.rubicon_aa_vfx_reactive);
    }
    // [rubicon_sr]
    else if (key == "rubicon_sr_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.rubicon_sr_mode);
    } else if (key == "rubicon_sr_dynamic_mv") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rubicon_sr_dynamic_mv);
    } else if (key == "rubicon_sr_mip_bias") {
      ParseAndStoreFloat(val, -1.00f, 0.50f, bridge.rubicon_sr_mip_bias);
    }
    // [upscaling]
    else if (key == "upscaler_backend") {
      if (ParseAndStoreUint(val, 0u, 4u, bridge.upscaler_backend)) {
        saw_upscaler_backend = true;
      }
    } else if (key == "upscaler_mode") {
      ParseAndStoreUint(val, 0u, 3u, bridge.upscaler_mode);
    } else if (key == "upscaler_base_res") {
      ParseAndStoreUint(val, 0u, 5u, bridge.upscaler_base_res);
    } else if (key == "upscaler_target_w") {
      ParseAndStoreUint(val, 0u, 16384u, bridge.upscaler_target_w);
    } else if (key == "upscaler_target_h") {
      ParseAndStoreUint(val, 0u, 16384u, bridge.upscaler_target_h);
    } else if (key == "launcher_aa_mode") {
      try {
        const int v = std::stoi(val);
        if (v >= 0 && v <= 7) {
          g_preserved_launcher_aa_mode.store(v, std::memory_order_relaxed);
        }
      } catch (...) {
      }
    }
    // [dlss]
    else if (key == "dlss_preset") {
      ParseAndStoreUint(val, 0u, 15u, bridge.dlss_preset);
    } else if (key == "dlss_auto_exposure") {
      ParseAndStoreUint(val, 0u, 1u, bridge.dlss_auto_exposure);
    } else if (key == "dlss_mip_bias_extra") {
      ParseAndStoreFloat(val, -1.50f, 1.00f, bridge.dlss_mip_bias_extra);
    } else if (key == "dlss_jitter_sign_flip") {
      ParseAndStoreUint(val, 0u, 1u, bridge.dlss_jitter_sign_flip);
    } else if (key == "dlss_mv_sign_flip") {
      ParseAndStoreUint(val, 0u, 1u, bridge.dlss_mv_sign_flip);
    }
    // [fsr]
    else if (key == "fsr_auto_exposure") {
      ParseAndStoreUint(val, 0u, 1u, bridge.fsr_auto_exposure);
    } else if (key == "fsr_sharpness") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.fsr_sharpness);
    } else if (key == "fsr_mip_bias_extra") {
      ParseAndStoreFloat(val, -1.50f, 1.00f, bridge.fsr_mip_bias_extra);
    }
    // [xess]
    else if (key == "xess_auto_exposure") {
      ParseAndStoreUint(val, 0u, 1u, bridge.xess_auto_exposure);
    } else if (key == "xess_mip_bias_extra") {
      ParseAndStoreFloat(val, -1.50f, 1.00f, bridge.xess_mip_bias_extra);
    }
    // [low_latency] & legacy [reflex]
    else if (key == "low_latency_mode") {
      if (ParseAndStoreUint(val, 0u, 4u, bridge.low_latency_mode)) {
        saw_low_latency_mode = true;
      }
    } else if (key == "low_latency_fps_limit") {
      if (ParseAndStoreUint(val, 0u, 240u, bridge.low_latency_fps_limit)) {
        saw_low_latency_fps = true;
      }
    } else if (key == "reflex_mode") {
      if (!saw_low_latency_mode) {
        ParseAndStoreUint(val, 0u, 2u, bridge.low_latency_mode);
      }
    } else if (key == "reflex_fps_limit") {
      if (!saw_low_latency_fps) {
        ParseAndStoreUint(val, 0u, 240u, bridge.low_latency_fps_limit);
      }
    } else if (key == "reflex_markers_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.reflex_markers_enabled);
    }
    // [ssaa]
    else if (key == "ssaa_filter") {
      ParseAndStoreUint(val, 0u, 3u, bridge.ssaa_filter);
    } else if (key == "ssaa_sharpness") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ssaa_sharpness);
    } else if (key == "ssaa_mode") {
      ParseAndStoreUint(val, 0u, 4u, bridge.ssaa_mode);
    } else if (key == "ssaa_base_res") {
      ParseAndStoreUint(val, 0u, 5u, bridge.ssaa_base_res);
    } else if (key == "ssaa_calibrated_step") {
      ParseAndStoreUint(val, 0u, 3u, bridge.ssaa_calibrated_step);
    } else if (key == "ssaa_calibrated_gpu_p95_ms") {
      ParseAndStoreFloat(val, 0.0f, 200.0f, bridge.ssaa_calibrated_gpu_p95_ms);
    }
    // [volumetric_fog]
    else if (key == "volfog_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.volfog_enabled);
    } else if (key == "volfog_steps") {
      ParseAndStoreUint(val, 24u, 96u, bridge.volfog_steps);
    } else if (key == "volfog_density") {
      ParseAndStoreFloat(val, 0.00005f, 0.00600f, bridge.volfog_density);
    } else if (key == "volfog_sun_intensity") {
      ParseAndStoreFloat(val, 0.0f, 6.0f, bridge.volfog_sun_intensity);
    } else if (key == "volfog_anisotropy") {
      ParseAndStoreFloat(val, 0.0f, 0.88f, bridge.volfog_anisotropy);
    } else if (key == "volfog_ambient_intensity") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.volfog_ambient_intensity);
    } else if (key == "volfog_extinction_scale") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.volfog_extinction_scale);
    } else if (key == "volfog_max_distance") {
      ParseAndStoreFloat(val, 100.0f, 2500.0f, bridge.volfog_max_distance);
    } else if (key == "volfog_height_falloff") {
      ParseAndStoreFloat(val, 0.0f, 0.0500f, bridge.volfog_height_falloff);
    } else if (key == "volfog_height_offset") {
      ParseAndStoreFloat(val, -200.0f, 400.0f, bridge.volfog_height_offset);
    } else if (key == "volfog_noise_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.volfog_noise_strength);
    } else if (key == "volfog_sky_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.5f, bridge.volfog_sky_strength);
    } else if (key == "volfog_temporal_blend") {
      ParseAndStoreFloat(val, 0.0f, 0.96f, bridge.volfog_temporal_blend);
    } else if (key == "volfog_shadow_bias") {
      ParseAndStoreFloat(val, 0.0f, 0.0020f, bridge.volfog_shadow_bias);
    } else if (key == "volfog_ss_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.5f, bridge.volfog_ss_strength);
    } else if (key == "volfog_focus_bias") {
      ParseAndStoreFloat(val, -1.0f, 1.0f, bridge.volfog_focus_bias);
    } else if (key == "volfog_max_brightness") {
      ParseAndStoreFloat(val, 0.08f, 1.20f, bridge.volfog_max_brightness);
    } else if (key == "volfog_start_distance") {
      ParseAndStoreFloat(val, 1.0f, 150.0f, bridge.volfog_start_distance);
    }
    // [gi]
    else if (key == "gi_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.gi_enabled);
    } else if (key == "gi_backend_mode") {
      ParseAndStoreUint(val, 0u, 1u, bridge.gi_backend_mode);
    } else if (key == "rtgi_quality") {
      ParseAndStoreUint(val, 0u, 2u, bridge.rtgi_quality);
    } else if (key == "rtgi_composite_mode") {
      ParseAndStoreUint(val, 0u, 1u, bridge.rtgi_composite_mode);
    } else if (key == "rtgi_max_dist") {
      ParseAndStoreFloat(val, 100.0f, 5000.0f, bridge.rtgi_max_dist);
    } else if (key == "rtgi_bias_normal") {
      ParseAndStoreFloat(val, 0.02f, 0.40f, bridge.rtgi_bias_normal);
    } else if (key == "rtgi_bias_dist_scale") {
      ParseAndStoreFloat(val, 0.0f, 0.01f, bridge.rtgi_bias_dist_scale);
    } else if (key == "rtgi_temporal_blend") {
      ParseAndStoreFloat(val, 0.0f, 0.96f, bridge.rtgi_temporal_blend);
    } else if (key == "rtgi_normal_blend") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.rtgi_normal_blend);
    } else if (key == "rtgi_fog_fade_start") {
      ParseAndStoreFloat(val, 100.0f, 4000.0f, bridge.rtgi_fog_fade_start);
    } else if (key == "rtgi_fog_fade_end") {
      ParseAndStoreFloat(val, 500.0f, 8000.0f, bridge.rtgi_fog_fade_end);
    } else if (key == "gi_intensity") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.gi_intensity);
    } else if (key == "gi_near_bounce") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.gi_near_bounce);
    } else if (key == "gi_world_bounce") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.gi_world_bounce);
    } else if (key == "gi_sky_rebalance") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.gi_sky_rebalance);
    } else if (key == "gi_shadow_lift") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.gi_shadow_lift);
    } else if (key == "gi_saturation") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.gi_saturation);
    } else if (key == "gi_temporal_blend") {
      ParseAndStoreFloat(val, 0.0f, 0.96f, bridge.gi_temporal_blend);
    } else if (key == "gi_csm_seed_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.gi_csm_seed_enabled);
    } else if (key == "gi_csm_seed_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.gi_csm_seed_strength);
    } else if (key == "gi_max_brightness") {
      ParseAndStoreFloat(val, 0.08f, 2.0f, bridge.gi_max_brightness);
    } else if (key == "gbuf_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.gbuf_enabled);
    }
    // [ggx]
    else if (key == "ggx_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.ggx_enabled);
    } else if (key == "ggx_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_strength);
    } else if (key == "ggx_energy_match") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_energy_match);
    } else if (key == "ggx_width") {
      ParseAndStoreFloat(val, 0.25f, 4.0f, bridge.ggx_width);
    } else if (key == "ggx_gain") {
      ParseAndStoreFloat(val, 0.0f, 4.0f, bridge.ggx_gain);
    } else if (key == "ggx_fresnel_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_fresnel_strength);
    } else if (key == "ggx_max_peak") {
      ParseAndStoreFloat(val, 2.0f, 60.0f, bridge.ggx_max_peak);
    } else if (key == "ggx_water_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.ggx_water_enabled);
    } else if (key == "ggx_env_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_env_strength);
    } else if (key == "ggx_env_energy_comp") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_env_energy_comp);
    } else if (key == "ggx_diffuse_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_diffuse_strength);
    } else if (key == "ggx_diffuse_retro") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_diffuse_retro);
    } else if (key == "ggx_diffuse_multi") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.ggx_diffuse_multi);
    }
    // [synthetic_normals]
    else if (key == "synth_normal_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.synth_normal_enabled);
    } else if (key == "synth_normal_strength") {
      ParseAndStoreFloat(val, 0.0f, 4.0f, bridge.synth_normal_strength);
    } else if (key == "synth_normal_macro_balance") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_normal_macro_balance);
    } else if (key == "synth_normal_chroma_guard") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_normal_chroma_guard);
    } else if (key == "synth_normal_spec_fusion") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_normal_spec_fusion);
    } else if (key == "synth_normal_deblock") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_normal_deblock);
    } else if (key == "synth_normal_toksvig_strength") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.synth_normal_toksvig_strength);
    } else if (key == "synth_normal_grazing_fade") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.synth_normal_grazing_fade);
    } else if (key == "synth_normal_flip_y") {
      ParseAndStoreUint(val, 0u, 1u, bridge.synth_normal_flip_y);
    } else if (key == "synth_normal_max_gens_per_frame") {
      ParseAndStoreUint(val, 1u, 32u, bridge.synth_normal_max_gens_per_frame);
    } else if (key == "synth_normal_neural_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.synth_normal_neural_enabled);
    } else if (key == "synth_normal_neural_overlap") {
      ParseAndStoreUint(val, 0u, 2u, bridge.synth_normal_neural_overlap);
    } else if (key == "synth_normal_neural_detail_blend") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_normal_neural_detail_blend);
    } else if (key == "synth_normal_neural_strength_scale") {
      ParseAndStoreFloat(val, 0.25f, 3.0f, bridge.synth_normal_neural_strength_scale);
    } else if (key == "synth_normal_neural_pacing") {
      ParseAndStoreUint(val, 0u, 2u, bridge.synth_normal_neural_pacing);
    } else if (key == "detail_map_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.detail_map_enabled);
    } else if (key == "detail_normal_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.detail_normal_strength);
    } else if (key == "detail_rough_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.5f, bridge.detail_rough_strength);
    } else if (key == "detail_cavity_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.detail_cavity_strength);
    } else if (key == "detail_tile_scale") {
      ParseAndStoreFloat(val, 0.25f, 4.0f, bridge.detail_tile_scale);
    } else if (key == "detail_max_dist") {
      ParseAndStoreFloat(val, 30.0f, 1200.0f, bridge.detail_max_dist);
    } else if (key == "detail_dist_octave_falloff") {
      ParseAndStoreFloat(val, 0.0f, 0.08f, bridge.detail_dist_octave_falloff);
    } else if (key == "detail_toksvig_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.5f, bridge.detail_toksvig_strength);
    } else if (key == "synth_normal_neural_opengl_y") {
      ParseAndStoreUint(val, 0u, 1u, bridge.synth_normal_neural_opengl_y);
    }
    // [neural_specular]
    else if (key == "synth_spec_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.synth_spec_mode);
    } else if (key == "synth_spec_rough_blend") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_spec_rough_blend);
    } else if (key == "synth_spec_f0_blend") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_spec_f0_blend);
    } else if (key == "synth_spec_f0_gain") {
      ParseAndStoreFloat(val, 0.25f, 2.5f, bridge.synth_spec_f0_gain);
    } else if (key == "synth_spec_rough_scale") {
      ParseAndStoreFloat(val, 0.25f, 2.0f, bridge.synth_spec_rough_scale);
    } else if (key == "synth_spec_rough_bias") {
      ParseAndStoreFloat(val, -0.4f, 0.4f, bridge.synth_spec_rough_bias);
    } else if (key == "synth_spec_metallic_sens") {
      ParseAndStoreFloat(val, 0.0f, 1.5f, bridge.synth_spec_metallic_sens);
    } else if (key == "synth_spec_cavity_strength") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.synth_spec_cavity_strength);
    } else if (key == "synth_spec_tf1_fusion") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.synth_spec_tf1_fusion);
    } else if (key == "synth_spec_max_gens_per_frame") {
      ParseAndStoreUint(val, 1u, 32u, bridge.synth_spec_max_gens_per_frame);
    } else if (key == "synth_spec_neural_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.synth_spec_neural_enabled);
    } else if (key == "synth_spec_neural_overlap") {
      ParseAndStoreUint(val, 0u, 2u, bridge.synth_spec_neural_overlap);
    } else if (key == "synth_spec_neural_pacing") {
      ParseAndStoreUint(val, 0u, 2u, bridge.synth_spec_neural_pacing);
    }
    // [terrain_tess]
    else if (key == "terrain_tess_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.terrain_tess_enabled);
    } else if (key == "terrain_tess_max_factor") {
      ParseAndStoreFloat(val, 2.0f, 32.0f, bridge.terrain_tess_max_factor);
    } else if (key == "terrain_tess_target_px") {
      ParseAndStoreFloat(val, 6.0f, 32.0f, bridge.terrain_tess_target_px);
    } else if (key == "terrain_tess_phong_alpha") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.terrain_tess_phong_alpha);
    } else if (key == "terrain_tess_disp_amp") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.terrain_tess_disp_amp);
    } else if (key == "terrain_tess_tex_relief") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.terrain_tess_tex_relief);
    } else if (key == "terrain_tess_min_extent") {
      ParseAndStoreFloat(val, 100.0f, 1000.0f, bridge.terrain_tess_min_extent);
    } else if (key == "terrain_tess_shadow_subdiv") {
      ParseAndStoreUint(val, 0u, 1u, bridge.terrain_tess_shadow_subdiv);
    }
    // [debug]
    else if (key == "depth_reversed_mode") {
      ParseAndStoreUint(val, 0u, 2u, bridge.depth_reversed_mode);
    } else if (key == "auto_camera_planes") {
      ParseAndStoreUint(val, 0u, 1u, bridge.auto_camera_planes);
    } else if (key == "depth_near") {
      ParseAndStoreFloat(val, 0.01f, 100.0f, bridge.depth_near);
    } else if (key == "depth_far") {
      ParseAndStoreFloat(val, 1.0f, 100000.0f, bridge.depth_far);
    } else if (key == "depth_vis_scale") {
      ParseAndStoreFloat(val, 1.0f, 2000.0f, bridge.depth_vis_scale);
    } else if (key == "decode_scene_7e3") {
      ParseAndStoreUint(val, 0u, 1u, bridge.decode_scene_7e3);
    } else if (key == "shadow_contrast") {
      ParseAndStoreFloat(val, 1.0f, 100.0f, bridge.shadow_contrast);
    } else if (key == "grid_scale") {
      ParseAndStoreFloat(val, 0.5f, 200.0f, bridge.grid_scale);
    } else if (key == "matrix_transpose") {
      ParseAndStoreUint(val, 0u, 1u, bridge.matrix_transpose);
    } else if (key == "split_pos") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.split_pos);
    } else if (key == "planar_reflection_half_res") {
      ParseAndStoreUint(val, 0u, 1u, bridge.planar_reflection_half_res);
    } else if (key == "planar_reflect_all_mappieces") {
      ParseAndStoreUint(val, 0u, 1u, bridge.planar_reflect_all_mappieces);
    } else if (key == "disable_mesh_lod") {
      ParseAndStoreUint(val, 0u, 1u, GetMeshLodState().disable_mesh_lod);
    } else if (key == "disable_shadow_lod") {
      ParseAndStoreUint(val, 0u, 1u, GetMeshLodState().disable_shadow_lod);
    } else if (key == "enable_all_map_shadows") {
      ParseAndStoreUint(val, 0u, 1u, GetMapShadowState().enable_all_map_shadows);
    } else if (key == "enable_object_shadows") {
      ParseAndStoreUint(val, 0u, 1u, GetMapShadowState().enable_object_shadows);
    } else if (key == "replace_sparse_retail_smd") {
      ParseAndStoreUint(val, 0u, 1u, GetMapShadowState().replace_sparse_retail_smd);
    } else if (key == "promote_shadow_receiver") {
      ParseAndStoreUint(val, 0u, 1u, GetMapShadowState().promote_shadow_receiver);
    } else if (key == "align_skybox_to_sun") {
      ParseAndStoreUint(val, 0u, 1u, GetSkySunAlignState().align_skybox_to_sun);
    } else if (key == "sfx_upsample_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.sfx_upsample_enabled);
    } else if (key == "sfx_upsample_mode") {
      ParseAndStoreUint(val, 0u, 1u, bridge.sfx_upsample_mode);
    } else if (key == "sfx_upsample_strength") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.sfx_upsample_strength);
    } else if (key == "sfx_upsample_detail") {
      ParseAndStoreFloat(val, 0.0f, 0.65f, bridge.sfx_upsample_detail);
    } else if (key == "sfx_upsample_max_footprint") {
      ParseAndStoreFloat(val, 0.25f, 4.0f, bridge.sfx_upsample_max_footprint);
    } else if (key == "fplus_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.fplus_enabled);
    } else if (key == "added_dynamic_pointlights") {
      if (!visual_only) {
        ParseAndStoreUint(val, 0u, 1u, bridge.added_dynamic_pointlights_enabled);
      }
    } else if (key == "fplus_capture_native_lights") {
      ParseAndStoreUint(val, 0u, 1u, bridge.fplus_capture_native_lights);
    } else if (key == "fplus_diffuse_gain") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.fplus_diffuse_gain);
    } else if (key == "fplus_spec_gain") {
      ParseAndStoreFloat(val, 0.0f, 3.0f, bridge.fplus_spec_gain);
    } else if (key == "fplus_falloff_smooth") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.fplus_falloff_smooth);
    } else if (key == "fplus_volfog_gain") {
      ParseAndStoreFloat(val, 0.0f, 4.0f, bridge.fplus_volfog_gain);
    } else if (key == "disable_native_fill_light") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_native_fill_light);
    } else if (key == "native_fill_light_scale") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.native_fill_light_scale);
    } else if (key == "disable_native_point_lights") {
      ParseAndStoreUint(val, 0u, 1u, bridge.disable_native_point_lights);
    } else if (key == "fplus_shadow_samples") {
      ParseAndStoreUint(val, 1u, 4u, bridge.fplus_shadow_samples);
    } else if (key == "fplus_shadow_blur_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.fplus_shadow_blur_enabled);
    } else if (key == "fplus_shadow_volfog") {
      ParseAndStoreUint(val, 0u, 1u, bridge.fplus_shadow_volfog);
    } else if (key == "space_sky_enabled") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_enabled);
    } else if (key == "space_sky_replace_vanilla") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_replace_vanilla);
    } else if (key == "space_sky_preset") {
      ParseAndStoreUint(val, 0u, 6u, bridge.space_sky_preset);
    } else if (key == "space_sky_obs_lat_deg") {
      ParseAndStoreFloat(val, -89.9f, 89.9f, bridge.space_sky_obs_lat_deg);
    } else if (key == "space_sky_obs_lon_deg") {
      ParseAndStoreFloat(val, -180.0f, 180.0f, bridge.space_sky_obs_lon_deg);
    } else if (key == "space_sky_use_live_utc") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_use_live_utc);
    } else if (key == "space_sky_time_scale") {
      ParseAndStoreFloat(val, -30.0f, 30.0f, bridge.space_sky_time_scale);
    } else if (key == "space_sky_use_3d_parallax") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_use_3d_parallax);
    } else if (key == "space_sky_obs_pc_x") {
      ParseAndStoreFloat(val, -5000.0f, 5000.0f, bridge.space_sky_obs_pc_x);
    } else if (key == "space_sky_obs_pc_y") {
      ParseAndStoreFloat(val, -5000.0f, 5000.0f, bridge.space_sky_obs_pc_y);
    } else if (key == "space_sky_obs_pc_z") {
      ParseAndStoreFloat(val, -5000.0f, 5000.0f, bridge.space_sky_obs_pc_z);
    } else if (key == "space_sky_world_yaw_deg") {
      ParseAndStoreFloat(val, -180.0f, 180.0f, bridge.space_sky_world_yaw_deg);
    } else if (key == "space_sky_world_pitch_deg") {
      ParseAndStoreFloat(val, -90.0f, 90.0f, bridge.space_sky_world_pitch_deg);
    } else if (key == "space_sky_world_roll_deg") {
      ParseAndStoreFloat(val, -180.0f, 180.0f, bridge.space_sky_world_roll_deg);
    } else if (key == "space_sky_exposure") {
      ParseAndStoreFloat(val, 0.0f, 6.0f, bridge.space_sky_exposure);
    } else if (key == "space_sky_milkyway_gain") {
      ParseAndStoreFloat(val, 0.0f, 6.0f, bridge.space_sky_milkyway_gain);
    } else if (key == "space_sky_dso_gain") {
      ParseAndStoreFloat(val, 0.0f, 6.0f, bridge.space_sky_dso_gain);
    } else if (key == "space_sky_dso_scale") {
      ParseAndStoreFloat(val, 0.25f, 4.0f, bridge.space_sky_dso_scale);
    } else if (key == "space_sky_star_gain") {
      ParseAndStoreFloat(val, 0.0f, 10.0f, bridge.space_sky_star_gain);
    } else if (key == "space_sky_star_size") {
      ParseAndStoreFloat(val, 0.4f, 3.0f, bridge.space_sky_star_size);
    } else if (key == "space_sky_mag_limit") {
      ParseAndStoreFloat(val, 1.0f, 8.5f, bridge.space_sky_mag_limit);
    } else if (key == "space_sky_saturation") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.space_sky_saturation);
    } else if (key == "space_sky_glass_preserve") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.space_sky_glass_preserve);
    } else if (key == "space_sky_refl_blend") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.space_sky_refl_blend);
    } else if (key == "space_sky_glass_fresnel") {
      ParseAndStoreFloat(val, 0.0f, 1.5f, bridge.space_sky_glass_fresnel);
    } else if (key == "space_sky_glass_transmission") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.space_sky_glass_transmission);
    } else if (key == "space_sky_glass_tint") {
      ParseAndStoreFloat(val, -1.0f, 1.0f, bridge.space_sky_glass_tint);
    } else if (key == "space_sky_blur") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.space_sky_blur);
    } else if (key == "space_sky_dof_auto") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_dof_auto);
    } else if (key == "space_sky_parallax") {
      ParseAndStoreFloat(val, 0.0f, 2.0f, bridge.space_sky_parallax);
    } else if (key == "space_sky_contrast") {
      ParseAndStoreFloat(val, 0.5f, 2.0f, bridge.space_sky_contrast);
    } else if (key == "space_sky_twinkle") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.space_sky_twinkle);
    } else if (key == "space_sky_horizon_fade") {
      ParseAndStoreFloat(val, 0.0f, 1.0f, bridge.space_sky_horizon_fade);
    } else if (key == "space_sky_diffraction_spikes") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_diffraction_spikes);
    } else if (key == "space_sky_coord_grid") {
      ParseAndStoreUint(val, 0u, 1u, bridge.space_sky_coord_grid);
    } else if (key == "ui_dev_mode") {
      if (!visual_only) {
        ParseAndStoreUint(val, 0u, 1u, g_ui_dev_mode);
      }
    }
  }
  if (!saw_shadow_filter_mode && saw_shadow_pcss_enabled) {
    const uint32_t pcss_on = bridge.shadow_pcss_enabled.load(std::memory_order_relaxed);
    bridge.shadow_filter_mode.store(pcss_on != 0u ? 2u : 1u, std::memory_order_relaxed);
  }
  if (!saw_shadow_c0_bias_version &&
      bridge.shadow_c0_bias_scale.load(std::memory_order_relaxed) <= 0.001f) {
    bridge.shadow_c0_bias_scale.store(1.0f, std::memory_order_relaxed);
  }
  if (!visual_only && !saw_upscaler_backend &&
      bridge.rubicon_aa_enabled.load(std::memory_order_relaxed) != 0u) {
    bridge.upscaler_backend.store(1u, std::memory_order_relaxed);
  }
  if (bridge.gtao_enabled.load(std::memory_order_relaxed) == 0u &&
      bridge.gi_backend_mode.load(std::memory_order_relaxed) == 0u) {
    bridge.gi_enabled.store(0u, std::memory_order_relaxed);
  }
  return true;
}

bool LoadF6Settings(AcfaFoundationBridge& bridge, std::filesystem::path* out_path = nullptr) {
  const auto path = GetF6SettingsPath();
  if (out_path) {
    *out_path = path;
  }
  return LoadF6SettingsFromPath(bridge, path, false);
}

void ResetF6SettingsToDefaults(AcfaFoundationBridge& bridge) {
  const AcfaFoundationBridge defaults{};
  // [gtao]
  bridge.gtao_enabled.store(defaults.gtao_enabled.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.ao_backend_mode.store(defaults.ao_backend_mode.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.gtao_strength.store(defaults.gtao_strength.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.gtao_power.store(defaults.gtao_power.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.gtao_radius.store(defaults.gtao_radius.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.gtao_distance_scale.store(defaults.gtao_distance_scale.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.gtao_thickness.store(defaults.gtao_thickness.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.gtao_multi_bounce.store(defaults.gtao_multi_bounce.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.gtao_emissive_protect.store(
      defaults.gtao_emissive_protect.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.gtao_slices.store(defaults.gtao_slices.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.gtao_steps.store(defaults.gtao_steps.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.gtao_half_res.store(defaults.gtao_half_res.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.rtao_samples.store(defaults.rtao_samples.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.rtao_near_radius.store(defaults.rtao_near_radius.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.rtao_macro_radius.store(defaults.rtao_macro_radius.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.rtao_macro_weight.store(defaults.rtao_macro_weight.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.rtao_max_dist.store(defaults.rtao_max_dist.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.rtao_falloff_power.store(defaults.rtao_falloff_power.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.rtao_bias_normal.store(defaults.rtao_bias_normal.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.rtao_bias_dist_scale.store(defaults.rtao_bias_dist_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.rtao_temporal_alpha.store(defaults.rtao_temporal_alpha.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.rtao_half_res.store(defaults.rtao_half_res.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  // [reflections]
  bridge.refl_backend_mode.store(defaults.refl_backend_mode.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.refl_strength.store(defaults.refl_strength.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.refl_max_roughness.store(defaults.refl_max_roughness.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.refl_fresnel_boost.store(defaults.refl_fresnel_boost.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.refl_max_brightness.store(defaults.refl_max_brightness.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.refl_max_dist.store(defaults.refl_max_dist.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.refl_thickness.store(defaults.refl_thickness.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.refl_steps.store(defaults.refl_steps.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.refl_rays.store(defaults.refl_rays.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
  bridge.refl_half_res.store(defaults.refl_half_res.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.refl_temporal_alpha.store(defaults.refl_temporal_alpha.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.water_tess_enabled.store(defaults.water_tess_enabled.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.water_wave_height.store(defaults.water_wave_height.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.water_aniso_mode.store(defaults.water_aniso_mode.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.water_normal_strength.store(defaults.water_normal_strength.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.water_normal_mip_bias.store(defaults.water_normal_mip_bias.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.water_res_mip_comp.store(defaults.water_res_mip_comp.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.water_planar_refl_strength.store(
      defaults.water_planar_refl_strength.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.water_fresnel_power.store(defaults.water_fresnel_power.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.water_fresnel_scale.store(defaults.water_fresnel_scale.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.water_refract_strength.store(
      defaults.water_refract_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.water_spec_scale.store(defaults.water_spec_scale.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  // [contact_shadows]
  bridge.contact_shadow_enabled.store(
      defaults.contact_shadow_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.contact_shadow_strength.store(
      defaults.contact_shadow_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.contact_shadow_length.store(
      defaults.contact_shadow_length.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.contact_shadow_dist_scale.store(
      defaults.contact_shadow_dist_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.contact_shadow_thickness.store(
      defaults.contact_shadow_thickness.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.contact_shadow_bias.store(defaults.contact_shadow_bias.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.contact_shadow_steps.store(defaults.contact_shadow_steps.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.contact_shadow_flip_sun.store(
      defaults.contact_shadow_flip_sun.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [shadows]
  bridge.shadow_backend_mode.store(defaults.shadow_backend_mode.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.rt_shadow_bypass_guest_csm.store(
      defaults.rt_shadow_bypass_guest_csm.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.rt_shadow_sun_radius.store(defaults.rt_shadow_sun_radius.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.rt_shadow_max_dist.store(defaults.rt_shadow_max_dist.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.rt_shadow_samples.store(defaults.rt_shadow_samples.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.rt_shadow_denoise_enabled.store(
      defaults.rt_shadow_denoise_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.rt_shadow_temporal_alpha.store(
      defaults.rt_shadow_temporal_alpha.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.rt_shadow_bias_normal.store(defaults.rt_shadow_bias_normal.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.rt_shadow_bias_dist_scale.store(
      defaults.rt_shadow_bias_dist_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.rt_shadow_dynamic_actors.store(
      defaults.rt_shadow_dynamic_actors.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.rt_shadow_volfog_enabled.store(
      defaults.rt_shadow_volfog_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.rt_shadow_gi_seed_enabled.store(
      defaults.rt_shadow_gi_seed_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.rt_shadow_flip_sun.store(defaults.rt_shadow_flip_sun.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.vsm_pcf_taps.store(defaults.vsm_pcf_taps.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.vsm_pcf_radius.store(defaults.vsm_pcf_radius.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.vsm_normal_bias.store(defaults.vsm_normal_bias.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.vsm_slope_bias.store(defaults.vsm_slope_bias.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.vsm_max_dirty_pages.store(defaults.vsm_max_dirty_pages.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.vsm_static_cache_enabled.store(
      defaults.vsm_static_cache_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.vsm_debug_page_grid.store(defaults.vsm_debug_page_grid.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.shadow_override_enabled.store(
      defaults.shadow_override_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_filter_mode.store(
      defaults.shadow_filter_mode.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_c0_split_scale.store(
      defaults.shadow_c0_split_scale.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_cascade_scale.store(defaults.shadow_cascade_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.shadow_force_4cascade.store(
      defaults.shadow_force_4cascade.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_pancaking_enabled.store(
      defaults.shadow_pancaking_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_caster_extrusion.store(
      defaults.shadow_caster_extrusion.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_disable_caster_cull.store(
      defaults.shadow_disable_caster_cull.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.shadow_c0_bias_scale.store(defaults.shadow_c0_bias_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.shadow_c1_bias_scale.store(defaults.shadow_c1_bias_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.shadow_param_a_scale.store(defaults.shadow_param_a_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.shadow_param_b_scale.store(defaults.shadow_param_b_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.shadow_gpu_depth_bias_scale.store(
      defaults.shadow_gpu_depth_bias_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.shadow_gpu_slope_bias_scale.store(
      defaults.shadow_gpu_slope_bias_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.shadow_gpu_slope_bias_add.store(
      defaults.shadow_gpu_slope_bias_add.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.shadow_pcf_sync_grid.store(defaults.shadow_pcf_sync_grid.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.shadow_pcf_scale.store(defaults.shadow_pcf_scale.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.shadow_pcf_jitter.store(defaults.shadow_pcf_jitter.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.shadow_darkness_scale.store(
      defaults.shadow_darkness_scale.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_pcss_enabled.store(defaults.shadow_pcss_enabled.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.shadow_pcss_quality.store(defaults.shadow_pcss_quality.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.shadow_pcss_light_size.store(
      defaults.shadow_pcss_light_size.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_pcss_penumbra_scale.store(
      defaults.shadow_pcss_penumbra_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.shadow_pcss_max_radius.store(
      defaults.shadow_pcss_max_radius.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.shadow_pcss_blocker_bias.store(
      defaults.shadow_pcss_blocker_bias.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [motion_blur]
  bridge.disable_motion_blur.store(defaults.disable_motion_blur.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.disable_zoom_blur.store(defaults.disable_zoom_blur.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.disable_sfx_blur.store(defaults.disable_sfx_blur.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.disable_dof.store(defaults.disable_dof.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.disable_film_grain.store(defaults.disable_film_grain.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  // [image]
  bridge.image_grade_enabled.store(defaults.image_grade_enabled.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.image_exposure.store(defaults.image_exposure.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.image_brightness.store(defaults.image_brightness.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.image_gamma.store(defaults.image_gamma.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.image_contrast.store(defaults.image_contrast.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.image_shadows.store(defaults.image_shadows.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.image_highlights.store(defaults.image_highlights.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.image_saturation.store(defaults.image_saturation.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.image_vibrance.store(defaults.image_vibrance.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.image_temperature.store(defaults.image_temperature.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.image_tint.store(defaults.image_tint.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  // [sharpen]
  bridge.sharpen_mode.store(defaults.sharpen_mode.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.sharpen_strength.store(defaults.sharpen_strength.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.sharpen_noise_floor.store(defaults.sharpen_noise_floor.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.sharpen_edge_protect.store(defaults.sharpen_edge_protect.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.sharpen_halo_limit.store(defaults.sharpen_halo_limit.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.sharpen_debug_mask.store(defaults.sharpen_debug_mask.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.sharpen_split_compare.store(defaults.sharpen_split_compare.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  // [bloom]
  bridge.bloom_mode.store(defaults.bloom_mode.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.bloom_intensity.store(defaults.bloom_intensity.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.bloom_threshold.store(defaults.bloom_threshold.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.bloom_knee.store(defaults.bloom_knee.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.bloom_scatter.store(defaults.bloom_scatter.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.bloom_radius.store(defaults.bloom_radius.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.bloom_saturation.store(defaults.bloom_saturation.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.bloom_use_mission_tint.store(
      defaults.bloom_use_mission_tint.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.og_bloom_quality.store(defaults.og_bloom_quality.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.og_bloom_karis.store(defaults.og_bloom_karis.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.og_bloom_radius.store(defaults.og_bloom_radius.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.og_bloom_intensity.store(defaults.og_bloom_intensity.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  // [auto_exposure]
  bridge.auto_exp_mode.store(defaults.auto_exp_mode.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.auto_exp_ev_comp.store(defaults.auto_exp_ev_comp.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.auto_exp_key_value.store(defaults.auto_exp_key_value.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.auto_exp_use_mission_key.store(
      defaults.auto_exp_use_mission_key.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.auto_exp_min_ev.store(defaults.auto_exp_min_ev.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.auto_exp_max_ev.store(defaults.auto_exp_max_ev.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.auto_exp_speed_up.store(defaults.auto_exp_speed_up.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.auto_exp_speed_down.store(defaults.auto_exp_speed_down.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.auto_exp_low_pct.store(defaults.auto_exp_low_pct.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.auto_exp_high_pct.store(defaults.auto_exp_high_pct.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.auto_exp_center_weight.store(
      defaults.auto_exp_center_weight.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.auto_exp_sky_weight.store(defaults.auto_exp_sky_weight.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.auto_exp_ggx_spec_reject.store(
      defaults.auto_exp_ggx_spec_reject.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.auto_exp_highlight_rolloff.store(
      defaults.auto_exp_highlight_rolloff.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.auto_exp_shoulder_start.store(
      defaults.auto_exp_shoulder_start.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [dof]
  bridge.dof_mode.store(defaults.dof_mode.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
  bridge.dof_quality.store(defaults.dof_quality.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.dof_intensity_scale.store(defaults.dof_intensity_scale.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.dof_near_scale.store(defaults.dof_near_scale.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.dof_far_scale.store(defaults.dof_far_scale.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.dof_focus_dist_scale.store(defaults.dof_focus_dist_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.dof_focus_range_scale.store(
      defaults.dof_focus_range_scale.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.dof_max_radius_px.store(defaults.dof_max_radius_px.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.dof_bokeh_highlight.store(defaults.dof_bokeh_highlight.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.og_dof_quality.store(defaults.og_dof_quality.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.og_dof_radius.store(defaults.og_dof_radius.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.og_dof_edge_protect.store(defaults.og_dof_edge_protect.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.og_dof_karis.store(defaults.og_dof_karis.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  // [ssaa] (keep launcher ssaa_mode/ssaa_base_res/calibration intact)
  bridge.ssaa_filter.store(defaults.ssaa_filter.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.ssaa_sharpness.store(defaults.ssaa_sharpness.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  // [smaa] (keep disabled if an upscaler is active so SMAA never stacks on top of RUBICON-SR/DLSS)
  const uint32_t cur_upscaler_be = bridge.upscaler_backend.load(std::memory_order_relaxed);
  const uint32_t cur_upscaler_mode = bridge.upscaler_mode.load(std::memory_order_relaxed);
  bridge.smaa_enabled.store(
      cur_upscaler_be != 0u ? 0u : defaults.smaa_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.smaa_preset.store(defaults.smaa_preset.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.smaa_threshold.store(defaults.smaa_threshold.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.smaa_max_search_steps.store(defaults.smaa_max_search_steps.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.smaa_max_search_steps_diag.store(
      defaults.smaa_max_search_steps_diag.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.smaa_corner_rounding.store(defaults.smaa_corner_rounding.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.smaa_local_contrast.store(defaults.smaa_local_contrast.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.smaa_predication_enabled.store(
      defaults.smaa_predication_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.smaa_pred_threshold.store(defaults.smaa_pred_threshold.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.smaa_pred_scale.store(defaults.smaa_pred_scale.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.smaa_pred_strength.store(defaults.smaa_pred_strength.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  // [rubicon_aa] (keep synced with active upscaler_backend)
  bridge.rubicon_aa_enabled.store(cur_upscaler_be == 1u ? 1u : 0u, std::memory_order_relaxed);
  bridge.rubicon_aa_jitter_enabled.store(
      defaults.rubicon_aa_jitter_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.rubicon_aa_stability.store(defaults.rubicon_aa_stability.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.rubicon_aa_sharpness.store(defaults.rubicon_aa_sharpness.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.rubicon_aa_clamp_gamma.store(
      defaults.rubicon_aa_clamp_gamma.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.rubicon_aa_vfx_reactive.store(
      defaults.rubicon_aa_vfx_reactive.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [rubicon_sr] (keep synced with active upscaler_backend / upscaler_mode)
  bridge.rubicon_sr_mode.store(
      (cur_upscaler_be == 1u && cur_upscaler_mode == 3u) ? 1u : 0u, std::memory_order_relaxed);
  bridge.rubicon_sr_dynamic_mv.store(defaults.rubicon_sr_dynamic_mv.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.rubicon_sr_mip_bias.store(defaults.rubicon_sr_mip_bias.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  // [dlss] (keep launcher upscaler_backend/mode/base_res/target intact)
  bridge.dlss_preset.store(defaults.dlss_preset.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.dlss_auto_exposure.store(defaults.dlss_auto_exposure.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.dlss_mip_bias_extra.store(defaults.dlss_mip_bias_extra.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.dlss_jitter_sign_flip.store(defaults.dlss_jitter_sign_flip.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.dlss_mv_sign_flip.store(defaults.dlss_mv_sign_flip.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  // [fsr]
  bridge.fsr_auto_exposure.store(defaults.fsr_auto_exposure.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.fsr_sharpness.store(defaults.fsr_sharpness.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.fsr_mip_bias_extra.store(defaults.fsr_mip_bias_extra.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  // [xess]
  bridge.xess_auto_exposure.store(defaults.xess_auto_exposure.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.xess_mip_bias_extra.store(defaults.xess_mip_bias_extra.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  // [low_latency] & [reflex]
  bridge.low_latency_fps_limit.store(
      defaults.low_latency_fps_limit.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.reflex_markers_enabled.store(
      defaults.reflex_markers_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [volumetric_fog]
  bridge.volfog_enabled.store(defaults.volfog_enabled.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.volfog_steps.store(defaults.volfog_steps.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.volfog_density.store(defaults.volfog_density.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.volfog_sun_intensity.store(defaults.volfog_sun_intensity.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.volfog_anisotropy.store(defaults.volfog_anisotropy.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.volfog_ambient_intensity.store(
      defaults.volfog_ambient_intensity.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.volfog_extinction_scale.store(
      defaults.volfog_extinction_scale.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.volfog_max_distance.store(defaults.volfog_max_distance.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.volfog_height_falloff.store(
      defaults.volfog_height_falloff.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.volfog_height_offset.store(defaults.volfog_height_offset.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.volfog_noise_strength.store(
      defaults.volfog_noise_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.volfog_sky_strength.store(defaults.volfog_sky_strength.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.volfog_temporal_blend.store(
      defaults.volfog_temporal_blend.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.volfog_shadow_bias.store(defaults.volfog_shadow_bias.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.volfog_ss_strength.store(defaults.volfog_ss_strength.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.volfog_focus_bias.store(defaults.volfog_focus_bias.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.volfog_max_brightness.store(
      defaults.volfog_max_brightness.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.volfog_start_distance.store(
      defaults.volfog_start_distance.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [gi]
  bridge.gi_enabled.store(defaults.gi_enabled.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.gi_backend_mode.store(defaults.gi_backend_mode.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.rtgi_quality.store(defaults.rtgi_quality.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.rtgi_composite_mode.store(defaults.rtgi_composite_mode.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.rtgi_max_dist.store(defaults.rtgi_max_dist.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.rtgi_bias_normal.store(defaults.rtgi_bias_normal.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.rtgi_bias_dist_scale.store(defaults.rtgi_bias_dist_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.rtgi_temporal_blend.store(defaults.rtgi_temporal_blend.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.rtgi_normal_blend.store(defaults.rtgi_normal_blend.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.rtgi_fog_fade_start.store(defaults.rtgi_fog_fade_start.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.rtgi_fog_fade_end.store(defaults.rtgi_fog_fade_end.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.rtgi_debug_mode.store(defaults.rtgi_debug_mode.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.rtgi_reference_mode.store(defaults.rtgi_reference_mode.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.gi_intensity.store(defaults.gi_intensity.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.gi_near_bounce.store(defaults.gi_near_bounce.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.gi_world_bounce.store(defaults.gi_world_bounce.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.gi_sky_rebalance.store(defaults.gi_sky_rebalance.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.gi_shadow_lift.store(defaults.gi_shadow_lift.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.gi_saturation.store(defaults.gi_saturation.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.gi_temporal_blend.store(defaults.gi_temporal_blend.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.gi_csm_seed_enabled.store(defaults.gi_csm_seed_enabled.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.gi_csm_seed_strength.store(defaults.gi_csm_seed_strength.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.gi_max_brightness.store(defaults.gi_max_brightness.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.gbuf_enabled.store(defaults.gbuf_enabled.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  // [ggx]
  bridge.ggx_enabled.store(defaults.ggx_enabled.load(std::memory_order_relaxed),
                           std::memory_order_relaxed);
  bridge.ggx_strength.store(defaults.ggx_strength.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.ggx_energy_match.store(defaults.ggx_energy_match.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.ggx_width.store(defaults.ggx_width.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
  bridge.ggx_gain.store(defaults.ggx_gain.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
  bridge.ggx_fresnel_strength.store(defaults.ggx_fresnel_strength.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.ggx_max_peak.store(defaults.ggx_max_peak.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
  bridge.ggx_water_enabled.store(defaults.ggx_water_enabled.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.ggx_env_strength.store(defaults.ggx_env_strength.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.ggx_env_energy_comp.store(defaults.ggx_env_energy_comp.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.ggx_diffuse_strength.store(defaults.ggx_diffuse_strength.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.ggx_diffuse_retro.store(defaults.ggx_diffuse_retro.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.ggx_diffuse_multi.store(defaults.ggx_diffuse_multi.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  // [synthetic_normals]
  bridge.synth_normal_enabled.store(defaults.synth_normal_enabled.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.synth_normal_strength.store(defaults.synth_normal_strength.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.synth_normal_macro_balance.store(
      defaults.synth_normal_macro_balance.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_chroma_guard.store(
      defaults.synth_normal_chroma_guard.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_spec_fusion.store(
      defaults.synth_normal_spec_fusion.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_normal_deblock.store(defaults.synth_normal_deblock.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.synth_normal_toksvig_strength.store(
      defaults.synth_normal_toksvig_strength.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_grazing_fade.store(
      defaults.synth_normal_grazing_fade.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_flip_y.store(defaults.synth_normal_flip_y.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.synth_normal_max_gens_per_frame.store(
      defaults.synth_normal_max_gens_per_frame.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  // [detail_textures]
  bridge.detail_map_enabled.store(defaults.detail_map_enabled.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.detail_normal_strength.store(
      defaults.detail_normal_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.detail_rough_strength.store(
      defaults.detail_rough_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.detail_cavity_strength.store(
      defaults.detail_cavity_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.detail_tile_scale.store(defaults.detail_tile_scale.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.detail_max_dist.store(defaults.detail_max_dist.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.detail_dist_octave_falloff.store(
      defaults.detail_dist_octave_falloff.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.detail_toksvig_strength.store(
      defaults.detail_toksvig_strength.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_normal_neural_enabled.store(
      defaults.synth_normal_neural_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_neural_overlap.store(
      defaults.synth_normal_neural_overlap.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_neural_detail_blend.store(
      defaults.synth_normal_neural_detail_blend.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_neural_strength_scale.store(
      defaults.synth_normal_neural_strength_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_neural_pacing.store(
      defaults.synth_normal_neural_pacing.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_normal_neural_opengl_y.store(
      defaults.synth_normal_neural_opengl_y.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  // [neural_specular]
  bridge.synth_spec_mode.store(defaults.synth_spec_mode.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.synth_spec_rough_blend.store(
      defaults.synth_spec_rough_blend.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_spec_f0_blend.store(defaults.synth_spec_f0_blend.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.synth_spec_f0_gain.store(defaults.synth_spec_f0_gain.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.synth_spec_rough_scale.store(
      defaults.synth_spec_rough_scale.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_spec_rough_bias.store(
      defaults.synth_spec_rough_bias.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_spec_metallic_sens.store(
      defaults.synth_spec_metallic_sens.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_spec_cavity_strength.store(
      defaults.synth_spec_cavity_strength.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_spec_tf1_fusion.store(
      defaults.synth_spec_tf1_fusion.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.synth_spec_max_gens_per_frame.store(
      defaults.synth_spec_max_gens_per_frame.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_spec_neural_enabled.store(
      defaults.synth_spec_neural_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_spec_neural_overlap.store(
      defaults.synth_spec_neural_overlap.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.synth_spec_neural_pacing.store(
      defaults.synth_spec_neural_pacing.load(std::memory_order_relaxed), std::memory_order_relaxed);
  // [terrain_tess]
  bridge.terrain_tess_enabled.store(defaults.terrain_tess_enabled.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.terrain_tess_max_factor.store(
      defaults.terrain_tess_max_factor.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_target_px.store(
      defaults.terrain_tess_target_px.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_phong_alpha.store(
      defaults.terrain_tess_phong_alpha.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_disp_amp.store(
      defaults.terrain_tess_disp_amp.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_tex_relief.store(
      defaults.terrain_tess_tex_relief.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_min_extent.store(
      defaults.terrain_tess_min_extent.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_wireframe.store(
      defaults.terrain_tess_wireframe.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.terrain_tess_shadow_subdiv.store(
      defaults.terrain_tess_shadow_subdiv.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  // [debug]
  bridge.depth_reversed_mode.store(defaults.depth_reversed_mode.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.auto_camera_planes.store(defaults.auto_camera_planes.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.depth_near.store(defaults.depth_near.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.depth_far.store(defaults.depth_far.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
  bridge.depth_vis_scale.store(defaults.depth_vis_scale.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.decode_scene_7e3.store(defaults.decode_scene_7e3.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.shadow_contrast.store(defaults.shadow_contrast.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.grid_scale.store(defaults.grid_scale.load(std::memory_order_relaxed),
                          std::memory_order_relaxed);
  bridge.matrix_transpose.store(defaults.matrix_transpose.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.split_pos.store(defaults.split_pos.load(std::memory_order_relaxed),
                         std::memory_order_relaxed);
  bridge.planar_reflection_half_res.store(
      defaults.planar_reflection_half_res.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.planar_reflect_all_mappieces.store(
      defaults.planar_reflect_all_mappieces.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  {
    const MeshLodState lod_defaults{};
    auto& lod_state = GetMeshLodState();
    lod_state.disable_mesh_lod.store(
        lod_defaults.disable_mesh_lod.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    lod_state.disable_shadow_lod.store(
        lod_defaults.disable_shadow_lod.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
  }
  {
    const MapShadowState ms_defaults{};
    auto& ms = GetMapShadowState();
    ms.enable_all_map_shadows.store(
        ms_defaults.enable_all_map_shadows.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    ms.enable_object_shadows.store(
        ms_defaults.enable_object_shadows.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    ms.replace_sparse_retail_smd.store(
        ms_defaults.replace_sparse_retail_smd.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    ms.promote_shadow_receiver.store(
        ms_defaults.promote_shadow_receiver.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
  }
  {
    const SkySunAlignState sky_defaults{};
    auto& sky = GetSkySunAlignState();
    sky.align_skybox_to_sun.store(
        sky_defaults.align_skybox_to_sun.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
  }
  bridge.sfx_upsample_enabled.store(defaults.sfx_upsample_enabled.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.sfx_upsample_mode.store(defaults.sfx_upsample_mode.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.sfx_upsample_strength.store(defaults.sfx_upsample_strength.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.sfx_upsample_detail.store(defaults.sfx_upsample_detail.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.sfx_upsample_max_footprint.store(
      defaults.sfx_upsample_max_footprint.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.fplus_enabled.store(defaults.fplus_enabled.load(std::memory_order_relaxed),
                             std::memory_order_relaxed);
  bridge.added_dynamic_pointlights_enabled.store(
      defaults.added_dynamic_pointlights_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.fplus_capture_native_lights.store(
      defaults.fplus_capture_native_lights.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.fplus_diffuse_gain.store(defaults.fplus_diffuse_gain.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.fplus_spec_gain.store(defaults.fplus_spec_gain.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
  bridge.fplus_falloff_smooth.store(defaults.fplus_falloff_smooth.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.fplus_volfog_gain.store(defaults.fplus_volfog_gain.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.fplus_debug_mode.store(defaults.fplus_debug_mode.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.disable_native_fill_light.store(
      defaults.disable_native_fill_light.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.native_fill_light_scale.store(
      defaults.native_fill_light_scale.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.disable_native_point_lights.store(
      defaults.disable_native_point_lights.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.fplus_shadow_samples.store(
      defaults.fplus_shadow_samples.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.fplus_shadow_blur_enabled.store(
      defaults.fplus_shadow_blur_enabled.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.fplus_shadow_volfog.store(
      defaults.fplus_shadow_volfog.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_enabled.store(defaults.space_sky_enabled.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.space_sky_replace_vanilla.store(
      defaults.space_sky_replace_vanilla.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.space_sky_preset.store(defaults.space_sky_preset.load(std::memory_order_relaxed),
                                std::memory_order_relaxed);
  bridge.space_sky_obs_lat_deg.store(defaults.space_sky_obs_lat_deg.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.space_sky_obs_lon_deg.store(defaults.space_sky_obs_lon_deg.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
  bridge.space_sky_use_live_utc.store(
      defaults.space_sky_use_live_utc.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_time_scale.store(defaults.space_sky_time_scale.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.space_sky_use_3d_parallax.store(
      defaults.space_sky_use_3d_parallax.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.space_sky_obs_pc_x.store(defaults.space_sky_obs_pc_x.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_obs_pc_y.store(defaults.space_sky_obs_pc_y.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_obs_pc_z.store(defaults.space_sky_obs_pc_z.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_world_yaw_deg.store(
      defaults.space_sky_world_yaw_deg.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_world_pitch_deg.store(
      defaults.space_sky_world_pitch_deg.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.space_sky_world_roll_deg.store(
      defaults.space_sky_world_roll_deg.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_exposure.store(defaults.space_sky_exposure.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_milkyway_gain.store(
      defaults.space_sky_milkyway_gain.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_dso_gain.store(defaults.space_sky_dso_gain.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_dso_scale.store(defaults.space_sky_dso_scale.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.space_sky_star_gain.store(defaults.space_sky_star_gain.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.space_sky_star_size.store(defaults.space_sky_star_size.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.space_sky_mag_limit.store(defaults.space_sky_mag_limit.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
  bridge.space_sky_saturation.store(defaults.space_sky_saturation.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
  bridge.space_sky_glass_preserve.store(
      defaults.space_sky_glass_preserve.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_refl_blend.store(
      defaults.space_sky_refl_blend.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_glass_fresnel.store(
      defaults.space_sky_glass_fresnel.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_glass_transmission.store(
      defaults.space_sky_glass_transmission.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.space_sky_glass_tint.store(
      defaults.space_sky_glass_tint.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_blur.store(defaults.space_sky_blur.load(std::memory_order_relaxed),
                              std::memory_order_relaxed);
  bridge.space_sky_dof_auto.store(defaults.space_sky_dof_auto.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_parallax.store(defaults.space_sky_parallax.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_contrast.store(defaults.space_sky_contrast.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);
  bridge.space_sky_twinkle.store(defaults.space_sky_twinkle.load(std::memory_order_relaxed),
                                 std::memory_order_relaxed);
  bridge.space_sky_horizon_fade.store(
      defaults.space_sky_horizon_fade.load(std::memory_order_relaxed), std::memory_order_relaxed);
  bridge.space_sky_diffraction_spikes.store(
      defaults.space_sky_diffraction_spikes.load(std::memory_order_relaxed),
      std::memory_order_relaxed);
  bridge.space_sky_coord_grid.store(defaults.space_sky_coord_grid.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
}

void EnsureF6SettingsLoaded(AcfaFoundationBridge* bridge) {
  static std::mutex s_load_mtx;
  static bool loaded = false;
  std::lock_guard<std::mutex> lk(s_load_mtx);
  if (!loaded && bridge) {
    loaded = true;
    LoadF6Settings(*bridge);
    // Space Sky is per-map/mission opt-in only (e.g. B7), never enabled globally or in Garage.
    bridge->space_sky_enabled.store(0u, std::memory_order_relaxed);
    const auto snap = GetLiveMissionSnapshot();
    AcfaPointLightManager::Get().OnActiveMapChanged(
        snap.in_mission ? snap.map_id : "garage",
        snap.in_mission ? snap.map_name : "Garage / Menu", bridge);
    AcfaMaterialStudioManager::Get().EnsureLoaded(bridge);
    AcfaSpaceSkyManager::Get().EnsureLoaded(bridge);
  }
}

void ResetVisualSettingsToDefaults(AcfaFoundationBridge& bridge) {
  // Preserve hardware / upscaler / low-latency / SSAA / performance / debug-view settings so
  // switching missions never changes resolution, DLSS/FSR/XeSS, Reflex FPS cap, or debug views.
  const uint32_t s_up_backend = bridge.upscaler_backend.load(std::memory_order_relaxed);
  const uint32_t s_up_mode = bridge.upscaler_mode.load(std::memory_order_relaxed);
  const uint32_t s_up_base = bridge.upscaler_base_res.load(std::memory_order_relaxed);
  const uint32_t s_up_tw = bridge.upscaler_target_w.load(std::memory_order_relaxed);
  const uint32_t s_up_th = bridge.upscaler_target_h.load(std::memory_order_relaxed);
  const uint32_t s_dlss_pre = bridge.dlss_preset.load(std::memory_order_relaxed);
  const uint32_t s_dlss_ae = bridge.dlss_auto_exposure.load(std::memory_order_relaxed);
  const float s_dlss_mb = bridge.dlss_mip_bias_extra.load(std::memory_order_relaxed);
  const uint32_t s_dlss_jf = bridge.dlss_jitter_sign_flip.load(std::memory_order_relaxed);
  const uint32_t s_dlss_mf = bridge.dlss_mv_sign_flip.load(std::memory_order_relaxed);
  const uint32_t s_fsr_ae = bridge.fsr_auto_exposure.load(std::memory_order_relaxed);
  const float s_fsr_sh = bridge.fsr_sharpness.load(std::memory_order_relaxed);
  const float s_fsr_mb = bridge.fsr_mip_bias_extra.load(std::memory_order_relaxed);
  const uint32_t s_xess_ae = bridge.xess_auto_exposure.load(std::memory_order_relaxed);
  const float s_xess_mb = bridge.xess_mip_bias_extra.load(std::memory_order_relaxed);
  const uint32_t s_ll_mode = bridge.low_latency_mode.load(std::memory_order_relaxed);
  const uint32_t s_ll_fps = bridge.low_latency_fps_limit.load(std::memory_order_relaxed);
  const uint32_t s_ref_mk = bridge.reflex_markers_enabled.load(std::memory_order_relaxed);
  const uint32_t s_ssaa_f = bridge.ssaa_filter.load(std::memory_order_relaxed);
  const float s_ssaa_s = bridge.ssaa_sharpness.load(std::memory_order_relaxed);
  const uint32_t s_ssaa_m = bridge.ssaa_mode.load(std::memory_order_relaxed);
  const uint32_t s_ssaa_b = bridge.ssaa_base_res.load(std::memory_order_relaxed);
  const uint32_t s_ssaa_c = bridge.ssaa_calibrated_step.load(std::memory_order_relaxed);
  const float s_ssaa_p = bridge.ssaa_calibrated_gpu_p95_ms.load(std::memory_order_relaxed);
  const uint32_t s_single_tile = bridge.single_tile_enabled.load(std::memory_order_relaxed);
  const uint32_t s_no_msaa = bridge.xenos_disable_2x_msaa.load(std::memory_order_relaxed);
  const uint32_t s_hrb = bridge.host_resolve_bypass_enabled.load(std::memory_order_relaxed);
  const uint32_t s_zpre = bridge.zprepass_enabled.load(std::memory_order_relaxed);
  const uint32_t s_smask = bridge.shadow_mask_enabled.load(std::memory_order_relaxed);
  const uint32_t s_frox = bridge.volfog_froxel_enabled.load(std::memory_order_relaxed);
  const uint32_t s_gicb = bridge.gi_checkerboard_enabled.load(std::memory_order_relaxed);
  const uint32_t s_rtxf = bridge.rt_xfer_skip_color_to_stencil.load(std::memory_order_relaxed);
  const uint32_t s_mini = bridge.perf_show_mini_hud.load(std::memory_order_relaxed);
  const uint32_t s_dr = bridge.depth_reversed_mode.load(std::memory_order_relaxed);
  const uint32_t s_acp = bridge.auto_camera_planes.load(std::memory_order_relaxed);
  const float s_dn = bridge.depth_near.load(std::memory_order_relaxed);
  const float s_df = bridge.depth_far.load(std::memory_order_relaxed);
  const float s_dv = bridge.depth_vis_scale.load(std::memory_order_relaxed);
  const uint32_t s_7e3 = bridge.decode_scene_7e3.load(std::memory_order_relaxed);
  const float s_sc = bridge.shadow_contrast.load(std::memory_order_relaxed);
  const float s_gs = bridge.grid_scale.load(std::memory_order_relaxed);
  const uint32_t s_mt = bridge.matrix_transpose.load(std::memory_order_relaxed);
  const float s_sp = bridge.split_pos.load(std::memory_order_relaxed);
  const uint32_t s_added_pl =
      bridge.added_dynamic_pointlights_enabled.load(std::memory_order_relaxed);
  const uint32_t s_smaa_en = bridge.smaa_enabled.load(std::memory_order_relaxed);
  const uint32_t s_raa_en = bridge.rubicon_aa_enabled.load(std::memory_order_relaxed);
  const uint32_t s_rsr_mode = bridge.rubicon_sr_mode.load(std::memory_order_relaxed);
  const uint32_t s_rsr_dmv = bridge.rubicon_sr_dynamic_mv.load(std::memory_order_relaxed);
  const float s_rsr_mb = bridge.rubicon_sr_mip_bias.load(std::memory_order_relaxed);
  const uint32_t s_gtao_en = bridge.gtao_enabled.load(std::memory_order_relaxed);
  const uint32_t s_ao_mode = bridge.ao_backend_mode.load(std::memory_order_relaxed);
  const uint32_t s_gi_en = bridge.gi_enabled.load(std::memory_order_relaxed);
  const uint32_t s_gi_mode = bridge.gi_backend_mode.load(std::memory_order_relaxed);
  const uint32_t s_sh_ov = bridge.shadow_override_enabled.load(std::memory_order_relaxed);
  const uint32_t s_sh_mode = bridge.shadow_backend_mode.load(std::memory_order_relaxed);
  const uint32_t s_sh_flt = bridge.shadow_filter_mode.load(std::memory_order_relaxed);
  const uint32_t s_sh_pcss = bridge.shadow_pcss_enabled.load(std::memory_order_relaxed);
  const uint32_t s_refl_mode = bridge.refl_backend_mode.load(std::memory_order_relaxed);
  const uint32_t s_ggx_en = bridge.ggx_enabled.load(std::memory_order_relaxed);
  const uint32_t s_dis_dof = bridge.disable_dof.load(std::memory_order_relaxed);
  const uint32_t s_dof_mode = bridge.dof_mode.load(std::memory_order_relaxed);
  const uint32_t s_bloom_mode = bridge.bloom_mode.load(std::memory_order_relaxed);
  const uint32_t s_volfog_en = bridge.volfog_enabled.load(std::memory_order_relaxed);
  const uint32_t s_ae_mode = bridge.auto_exp_mode.load(std::memory_order_relaxed);
  const uint32_t s_spec_mode = bridge.synth_spec_mode.load(std::memory_order_relaxed);
  const uint32_t s_rtao_spp = bridge.rtao_samples.load(std::memory_order_relaxed);
  const uint32_t s_rtao_hr = bridge.rtao_half_res.load(std::memory_order_relaxed);
  const uint32_t s_refl_hr = bridge.refl_half_res.load(std::memory_order_relaxed);
  const uint32_t s_rtsh_spp = bridge.rt_shadow_samples.load(std::memory_order_relaxed);
  const uint32_t s_pr_hr = bridge.planar_reflection_half_res.load(std::memory_order_relaxed);
  const uint32_t s_pr_all = bridge.planar_reflect_all_mappieces.load(std::memory_order_relaxed);

  ResetF6SettingsToDefaults(bridge);

  bridge.upscaler_backend.store(s_up_backend, std::memory_order_relaxed);
  bridge.upscaler_mode.store(s_up_mode, std::memory_order_relaxed);
  bridge.upscaler_base_res.store(s_up_base, std::memory_order_relaxed);
  bridge.upscaler_target_w.store(s_up_tw, std::memory_order_relaxed);
  bridge.upscaler_target_h.store(s_up_th, std::memory_order_relaxed);
  bridge.dlss_preset.store(s_dlss_pre, std::memory_order_relaxed);
  bridge.dlss_auto_exposure.store(s_dlss_ae, std::memory_order_relaxed);
  bridge.dlss_mip_bias_extra.store(s_dlss_mb, std::memory_order_relaxed);
  bridge.dlss_jitter_sign_flip.store(s_dlss_jf, std::memory_order_relaxed);
  bridge.dlss_mv_sign_flip.store(s_dlss_mf, std::memory_order_relaxed);
  bridge.fsr_auto_exposure.store(s_fsr_ae, std::memory_order_relaxed);
  bridge.fsr_sharpness.store(s_fsr_sh, std::memory_order_relaxed);
  bridge.fsr_mip_bias_extra.store(s_fsr_mb, std::memory_order_relaxed);
  bridge.xess_auto_exposure.store(s_xess_ae, std::memory_order_relaxed);
  bridge.xess_mip_bias_extra.store(s_xess_mb, std::memory_order_relaxed);
  bridge.low_latency_mode.store(s_ll_mode, std::memory_order_relaxed);
  bridge.low_latency_fps_limit.store(s_ll_fps, std::memory_order_relaxed);
  bridge.reflex_markers_enabled.store(s_ref_mk, std::memory_order_relaxed);
  bridge.ssaa_filter.store(s_ssaa_f, std::memory_order_relaxed);
  bridge.ssaa_sharpness.store(s_ssaa_s, std::memory_order_relaxed);
  bridge.ssaa_mode.store(s_ssaa_m, std::memory_order_relaxed);
  bridge.ssaa_base_res.store(s_ssaa_b, std::memory_order_relaxed);
  bridge.ssaa_calibrated_step.store(s_ssaa_c, std::memory_order_relaxed);
  bridge.ssaa_calibrated_gpu_p95_ms.store(s_ssaa_p, std::memory_order_relaxed);
  bridge.single_tile_enabled.store(s_single_tile, std::memory_order_relaxed);
  bridge.xenos_disable_2x_msaa.store(s_no_msaa, std::memory_order_relaxed);
  bridge.host_resolve_bypass_enabled.store(s_hrb, std::memory_order_relaxed);
  bridge.zprepass_enabled.store(s_zpre, std::memory_order_relaxed);
  bridge.shadow_mask_enabled.store(s_smask, std::memory_order_relaxed);
  bridge.volfog_froxel_enabled.store(s_frox, std::memory_order_relaxed);
  bridge.gi_checkerboard_enabled.store(s_gicb, std::memory_order_relaxed);
  bridge.rt_xfer_skip_color_to_stencil.store(s_rtxf, std::memory_order_relaxed);
  bridge.perf_show_mini_hud.store(s_mini, std::memory_order_relaxed);
  bridge.depth_reversed_mode.store(s_dr, std::memory_order_relaxed);
  bridge.auto_camera_planes.store(s_acp, std::memory_order_relaxed);
  bridge.depth_near.store(s_dn, std::memory_order_relaxed);
  bridge.depth_far.store(s_df, std::memory_order_relaxed);
  bridge.depth_vis_scale.store(s_dv, std::memory_order_relaxed);
  bridge.decode_scene_7e3.store(s_7e3, std::memory_order_relaxed);
  bridge.shadow_contrast.store(s_sc, std::memory_order_relaxed);
  bridge.grid_scale.store(s_gs, std::memory_order_relaxed);
  bridge.matrix_transpose.store(s_mt, std::memory_order_relaxed);
  bridge.split_pos.store(s_sp, std::memory_order_relaxed);
  bridge.added_dynamic_pointlights_enabled.store(s_added_pl, std::memory_order_relaxed);
  bridge.smaa_enabled.store(s_smaa_en, std::memory_order_relaxed);
  bridge.rubicon_aa_enabled.store(s_raa_en, std::memory_order_relaxed);
  bridge.rubicon_sr_mode.store(s_rsr_mode, std::memory_order_relaxed);
  bridge.rubicon_sr_dynamic_mv.store(s_rsr_dmv, std::memory_order_relaxed);
  bridge.rubicon_sr_mip_bias.store(s_rsr_mb, std::memory_order_relaxed);
  bridge.gtao_enabled.store(s_gtao_en, std::memory_order_relaxed);
  bridge.ao_backend_mode.store(s_ao_mode, std::memory_order_relaxed);
  bridge.gi_enabled.store(s_gi_en, std::memory_order_relaxed);
  bridge.gi_backend_mode.store(s_gi_mode, std::memory_order_relaxed);
  bridge.shadow_override_enabled.store(s_sh_ov, std::memory_order_relaxed);
  bridge.shadow_backend_mode.store(s_sh_mode, std::memory_order_relaxed);
  bridge.shadow_filter_mode.store(s_sh_flt, std::memory_order_relaxed);
  bridge.shadow_pcss_enabled.store(s_sh_pcss, std::memory_order_relaxed);
  bridge.refl_backend_mode.store(s_refl_mode, std::memory_order_relaxed);
  bridge.ggx_enabled.store(s_ggx_en, std::memory_order_relaxed);
  bridge.disable_dof.store(s_dis_dof, std::memory_order_relaxed);
  bridge.dof_mode.store(s_dof_mode, std::memory_order_relaxed);
  bridge.bloom_mode.store(s_bloom_mode, std::memory_order_relaxed);
  bridge.volfog_enabled.store(s_volfog_en, std::memory_order_relaxed);
  bridge.auto_exp_mode.store(s_ae_mode, std::memory_order_relaxed);
  bridge.synth_spec_mode.store(s_spec_mode, std::memory_order_relaxed);
  bridge.rtao_samples.store(s_rtao_spp, std::memory_order_relaxed);
  bridge.rtao_half_res.store(s_rtao_hr, std::memory_order_relaxed);
  bridge.refl_half_res.store(s_refl_hr, std::memory_order_relaxed);
  bridge.rt_shadow_samples.store(s_rtsh_spp, std::memory_order_relaxed);
  bridge.planar_reflection_half_res.store(s_pr_hr, std::memory_order_relaxed);
  bridge.planar_reflect_all_mappieces.store(s_pr_all, std::memory_order_relaxed);
}

std::mutex g_preset_apply_mtx;

PresetLoadTier ApplyVisualPresetFor(std::string_view mission_id, std::string_view map_id,
                                    std::string* out_loaded_label) {
  std::lock_guard<std::mutex> lk(g_preset_apply_mtx);
  AcfaFoundationBridge* bridge = GetBridge();
  if (!bridge) {
    if (out_loaded_label) *out_loaded_label = "defaults (waiting for GPU bridge)";
    return PresetLoadTier::kGlobalDefault;
  }
  EnsureF6SettingsLoaded(bridge);

  // 1. Clean Global Default baseline (prevents previous mission's tweaks from bleeding over).
  ResetVisualSettingsToDefaults(*bridge);
  const auto global_path = GetF6SettingsPath();
  LoadF6SettingsFromPath(*bridge, global_path, /*visual_only=*/true);
  // Real-Space Observatory skybox is strictly per-map/mission opt-in (active on B7 by default,
  // or any other map/mission where the user explicitly enables and saves it).
  bridge->space_sky_enabled.store(0u, std::memory_order_relaxed);
  PresetLoadTier tier = PresetLoadTier::kGlobalDefault;
  std::string label = "Global Default (" + global_path.filename().generic_string() + ")";

  // 2. Map Default layer (shared across all missions reusing this physical map).
  if (!map_id.empty()) {
    const auto map_path = GetMapPresetPath(map_id);
    std::error_code ec;
    if (std::filesystem::is_regular_file(map_path, ec) && !ec) {
      if (LoadF6SettingsFromPath(*bridge, map_path, /*visual_only=*/true)) {
        tier = PresetLoadTier::kMapDefault;
        label = "Map Default (maps/" + map_path.filename().generic_string() + ")";
      }
    }
  }

  // 3. Per-Mission Custom override (highest priority).
  if (!mission_id.empty()) {
    const auto mission_path = GetMissionPresetPath(mission_id);
    std::error_code ec;
    if (std::filesystem::is_regular_file(mission_path, ec) && !ec) {
      if (LoadF6SettingsFromPath(*bridge, mission_path, /*visual_only=*/true)) {
        tier = PresetLoadTier::kMissionCustom;
        label = "Mission Custom (missions/" + mission_path.filename().generic_string() + ")";
      }
    }
  }

  if (out_loaded_label) {
    *out_loaded_label = std::move(label);
  }
  const AcfaMapInfo* map_info = map_id.empty() ? nullptr : FindMapById(map_id);
  AcfaPointLightManager::Get().OnActiveMapChanged(
      map_id.empty() ? "garage" : map_id,
      map_info ? map_info->map_name : (map_id.empty() ? "Garage / Menu" : map_id), bridge);
  AcfaCubemapManager::Get().EnsureLoaded(bridge);
  AcfaSpaceSkyManager::Get().EnsureLoaded(bridge);
  AcfaMaterialStudioManager::Get().PublishToBridge(bridge);
  return tier;
}

const AcfaFoundationBridge& GetDefaults() {
  static const AcfaFoundationBridge kDefaults{};
  return kDefaults;
}

bool SliderFloatWithRevert(const char* label, std::atomic<float>& field, float default_val,
                           float v_min, float v_max, const char* format = "%.2f",
                           ImGuiSliderFlags flags = 0, const char* tooltip = nullptr) {
  float val = field.load(std::memory_order_relaxed);
  const float slider_w = std::clamp(ImGui::GetContentRegionAvail().x * 0.44f, 110.0f, 240.0f);
  ImGui::PushID(label);
  ImGui::PushItemWidth(slider_w);
  const bool changed = ImGui::SliderFloat(label, &val, v_min, v_max, format, flags);
  ImGui::PopItemWidth();
  if (tooltip) {
    ImGui::SetItemTooltip("%s", tooltip);
  }
  if (changed) {
    field.store(val, std::memory_order_relaxed);
  }
  const float eps = std::max(1e-6f, std::fabs(default_val) * 1e-5f);
  if (std::fabs(val - default_val) > eps) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Revert")) {
      field.store(default_val, std::memory_order_relaxed);
    }
    char def_buf[64];
    std::snprintf(def_buf, sizeof(def_buf), format, default_val);
    ImGui::SetItemTooltip("Revert to default (%s)", def_buf);
  }
  ImGui::PopID();
  return changed;
}

bool SliderIntWithRevert(const char* label, std::atomic<uint32_t>& field, uint32_t default_val,
                         int v_min, int v_max, const char* format = "%d",
                         const char* tooltip = nullptr) {
  int val = std::clamp(static_cast<int>(field.load(std::memory_order_relaxed)), v_min, v_max);
  const float slider_w = std::clamp(ImGui::GetContentRegionAvail().x * 0.44f, 110.0f, 240.0f);
  ImGui::PushID(label);
  ImGui::PushItemWidth(slider_w);
  const bool changed = ImGui::SliderInt(label, &val, v_min, v_max, format);
  ImGui::PopItemWidth();
  if (tooltip) {
    ImGui::SetItemTooltip("%s", tooltip);
  }
  if (changed) {
    field.store(static_cast<uint32_t>(val), std::memory_order_relaxed);
  }
  if (val != static_cast<int>(default_val)) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Revert")) {
      field.store(default_val, std::memory_order_relaxed);
    }
    char def_buf[64];
    std::snprintf(def_buf, sizeof(def_buf), format, static_cast<int>(default_val));
    ImGui::SetItemTooltip("Revert to default (%s)", def_buf);
  }
  ImGui::PopID();
  return changed;
}

bool DragFloatWithRevert(const char* label, std::atomic<float>& field, float default_val,
                         float v_speed, float v_min, float v_max, const char* format = "%.2f",
                         const char* tooltip = nullptr) {
  float val = field.load(std::memory_order_relaxed);
  const float item_w = std::clamp(ImGui::GetContentRegionAvail().x * 0.44f, 110.0f, 240.0f);
  ImGui::PushID(label);
  ImGui::PushItemWidth(item_w);
  const bool changed = ImGui::DragFloat(label, &val, v_speed, v_min, v_max, format);
  ImGui::PopItemWidth();
  if (tooltip) {
    ImGui::SetItemTooltip("%s", tooltip);
  }
  if (changed) {
    field.store(val, std::memory_order_relaxed);
  }
  const float eps = std::max(1e-6f, std::fabs(default_val) * 1e-5f);
  if (std::fabs(val - default_val) > eps) {
    ImGui::SameLine();
    if (ImGui::SmallButton("Revert")) {
      field.store(default_val, std::memory_order_relaxed);
    }
    char def_buf[64];
    std::snprintf(def_buf, sizeof(def_buf), format, default_val);
    ImGui::SetItemTooltip("Revert to default (%s)", def_buf);
  }
  ImGui::PopID();
  return changed;
}

int DrawThreeTierSelector(const char* id, int current_tier, const char* sub0, const char* sub1,
                          const char* sub2, bool dxr_ok) {
  ImGui::PushID(id);
  int clicked = -1;
  const float spacing = ImGui::GetStyle().ItemSpacing.x;
  const float avail = ImGui::GetContentRegionAvail().x;
  const float btn_w = std::max(90.0f, (avail - spacing * 2.0f) / 3.0f);
  const float btn_h = 44.0f;

  struct TierSpec {
    const char* title;
    const char* sub;
    bool enabled;
  };
  const TierSpec tiers[3] = {
      {"Original", sub0, true},
      {"Enhanced Rasterization", sub1, true},
      {"Raytracing", sub2, dxr_ok},
  };

  for (int i = 0; i < 3; ++i) {
    if (i > 0) ImGui::SameLine();
    const bool selected = (current_tier == i);
    ImGui::BeginDisabled(!tiers[i].enabled);
    if (selected) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.78f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.56f, 0.88f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.40f, 0.68f, 1.0f));
    } else {
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.20f, 0.24f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.29f, 0.35f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.21f, 0.24f, 0.30f, 1.0f));
    }
    char label[128];
    std::snprintf(label, sizeof(label), "%s\n(%s)##tier_%d", tiers[i].title, tiers[i].sub, i);
    if (ImGui::Button(label, ImVec2(btn_w, btn_h))) {
      clicked = i;
    }
    ImGui::PopStyleColor(3);
    if (i == 2 && !dxr_ok && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Requires a DXR 1.1 capable GPU and driver.");
    }
    ImGui::EndDisabled();
  }
  ImGui::PopID();
  return clicked;
}

class AcfaDebugPanelOverlay final : public rex::ui::DialogBase {
 public:
  explicit AcfaDebugPanelOverlay(rex::ui::IUISystem& ui) : ui_(ui) {}

  bool WantsExclusiveInput() const override { return false; }

  bool Draw(ImGuiIO& /*io*/) override {
    bool open = true;
    ImGui::SetNextWindowSize(ImVec2(540.0f, 600.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("AC:FA Graphics Settings (F6)", &open)) {
      ImGui::End();
      return open;
    }

    AcfaFoundationBridge* bridge = GetBridge();
    EnsureF6SettingsLoaded(bridge);
    if (!bridge) {
      ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "D3D12 Foundation: Not loaded");
      ImGui::TextDisabled("Waiting for rexgpu-xenos-d3d12.dll...");
      ImGui::End();
      return open;
    }

    const AcfaFoundationBridge& defs = GetDefaults();

    // Row 1: Identical position in both Simple Mode and Dev Mode so toggling stays under the cursor.
    bool dev_mode = g_ui_dev_mode.load(std::memory_order_relaxed) != 0u;
    if (ImGui::Checkbox("Dev Mode", &dev_mode)) {
      g_ui_dev_mode.store(dev_mode ? 1u : 0u, std::memory_order_relaxed);
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip(
          dev_mode ? "Switch back to Simple Mode"
                   : "Switch to full Developer Mode with all advanced settings & diagnostics");
    }
    ImGui::SameLine();
    const bool active = bridge->foundation_active.load(std::memory_order_relaxed) != 0;
    if (active) {
      ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.4f, 1.0f), "D3D12 Foundation: Active");
    } else {
      ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Waiting for first frame...");
    }
    if (dev_mode && IsWorkbenchIpcRunning()) {
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "[IPC: acfa]");
    }

    if (!dev_mode) {
      if (ImGui::Button("Save Settings")) {
        std::filesystem::path saved_path;
        if (SaveF6Settings(*bridge, &saved_path)) {
          status_ok_ = true;
          status_msg_ = "Saved settings to " + saved_path.filename().generic_string();
          NotifyPresetFilesChanged("", "", PresetLoadTier::kGlobalDefault,
                                   "Global Default (" + saved_path.filename().generic_string() + ")");
        } else {
          status_ok_ = false;
          status_msg_ = "Failed to save settings";
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("Reload")) {
        const auto snap = ReapplyLiveMissionPreset();
        status_ok_ = true;
        status_msg_ = "Reloaded " + snap.loaded_file_label;
      }
      ImGui::SameLine();
      if (ImGui::Button("Reset Defaults")) {
        ResetF6SettingsToDefaults(*bridge);
        g_preserved_shadow_resolution_scale.store(2, std::memory_order_relaxed);
        status_ok_ = true;
        status_msg_ = "Reset to defaults (unsaved)";
      }

      if (!status_msg_.empty()) {
        const ImVec4 color =
            status_ok_ ? ImVec4(0.4f, 1.0f, 0.5f, 1.0f) : ImVec4(1.0f, 0.55f, 0.3f, 1.0f);
        ImGui::TextColored(color, "%s", status_msg_.c_str());
      }

      const bool dxr_ok = bridge->dxr_supported.load(std::memory_order_relaxed) != 0u;
      ImGui::Separator();

      if (ImGui::BeginTabBar("##AcfaSimpleTabs")) {
        // ==================== SIMPLE: REFLECTIONS ====================
        if (ImGui::BeginTabItem("Reflections")) {
          ImGui::PushID("simple_refl");
          const uint32_t raw_mode =
              std::min(bridge->refl_backend_mode.load(std::memory_order_relaxed), 2u);
          int cur_tier = 0;
          if (raw_mode == 2u && dxr_ok) {
            cur_tier = 2;
          } else if (raw_mode >= 1u) {
            cur_tier = 1;
          }

          const int picked = DrawThreeTierSelector("refl_tier", cur_tier, "Planar Only", "SSR",
                                                   "RT Reflections", dxr_ok);
          if (picked == 0) {
            bridge->refl_backend_mode.store(0u, std::memory_order_relaxed);
            bridge->planar_reflect_all_mappieces.store(0u, std::memory_order_relaxed);
            bridge->planar_reflection_half_res.store(0u, std::memory_order_relaxed);
            cur_tier = 0;
          } else if (picked == 1) {
            bridge->refl_backend_mode.store(1u, std::memory_order_relaxed);
            bridge->planar_reflect_all_mappieces.store(1u, std::memory_order_relaxed);
            bridge->planar_reflection_half_res.store(1u, std::memory_order_relaxed);
            cur_tier = 1;
          } else if (picked == 2 && dxr_ok) {
            bridge->refl_backend_mode.store(2u, std::memory_order_relaxed);
            bridge->planar_reflect_all_mappieces.store(1u, std::memory_order_relaxed);
            bridge->planar_reflection_half_res.store(1u, std::memory_order_relaxed);
            cur_tier = 2;
          }

          ImGui::Separator();
          if (cur_tier == 0) {
            ImGui::TextWrapped(
                "Original mode: solid-surface SSR/RT reflections are off and planar reflections "
                "are used only where the original game placed them.");
          } else {
            SliderFloatWithRevert("Reflection Strength", bridge->refl_strength,
                                  defs.refl_strength.load(std::memory_order_relaxed), 0.0f, 2.5f);
            SliderFloatWithRevert("Max Roughness", bridge->refl_max_roughness,
                                  defs.refl_max_roughness.load(std::memory_order_relaxed), 0.10f,
                                  0.90f);
            int rays_val = static_cast<int>(
                std::clamp(bridge->refl_rays.load(std::memory_order_relaxed), 1u, 2u));
            int rays_idx = (rays_val <= 1) ? 0 : 1;
            const char* rays_items[] = {"1 Ray/px (Fast)", "2 Rays/px (Smooth)"};
            if (ImGui::Combo("Quality (Rays)", &rays_idx, rays_items, 2)) {
              bridge->refl_rays.store(rays_idx == 0 ? 1u : 2u, std::memory_order_relaxed);
            }
            bool refl_half = bridge->refl_half_res.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Half-Res Reflections (Performance)", &refl_half)) {
              bridge->refl_half_res.store(refl_half ? 1u : 0u, std::memory_order_relaxed);
            }
          }
          ImGui::Separator();
          SliderFloatWithRevert("Water Planar Reflection Strength",
                                bridge->water_planar_refl_strength,
                                defs.water_planar_refl_strength.load(std::memory_order_relaxed),
                                0.0f, 2.0f);
          ImGui::PopID();
          ImGui::EndTabItem();
        }

        // ==================== SIMPLE: SHADOWS ====================
        if (ImGui::BeginTabItem("Shadows")) {
          ImGui::PushID("simple_shadows");
          const uint32_t sh_backend =
              std::min(bridge->shadow_backend_mode.load(std::memory_order_relaxed), 2u);
          const bool sh_override =
              bridge->shadow_override_enabled.load(std::memory_order_relaxed) != 0u;
          const uint32_t sh_filter =
              std::min(bridge->shadow_filter_mode.load(std::memory_order_relaxed), 2u);
          int cur_tier = 1;
          if (sh_backend == 2u && dxr_ok) {
            cur_tier = 2;
          } else if (sh_backend == 0u && !sh_override && sh_filter == 0u) {
            cur_tier = 0;
          } else {
            cur_tier = 1;
          }

          const int picked = DrawThreeTierSelector("shadow_tier", cur_tier, "Original",
                                                   "2x Res + Better Filter", "RT Shadows", dxr_ok);
          if (picked == 0) {
            bridge->shadow_backend_mode.store(0u, std::memory_order_relaxed);
            bridge->shadow_override_enabled.store(0u, std::memory_order_relaxed);
            bridge->shadow_filter_mode.store(0u, std::memory_order_relaxed);
            bridge->shadow_pcss_enabled.store(0u, std::memory_order_relaxed);
            bridge->shadow_pcf_sync_grid.store(0u, std::memory_order_relaxed);
            bridge->contact_shadow_enabled.store(0u, std::memory_order_relaxed);
            g_preserved_shadow_resolution_scale.store(1, std::memory_order_relaxed);
            cur_tier = 0;
          } else if (picked == 1) {
            bridge->shadow_backend_mode.store(0u, std::memory_order_relaxed);
            bridge->shadow_override_enabled.store(1u, std::memory_order_relaxed);
            bridge->shadow_pcf_sync_grid.store(1u, std::memory_order_relaxed);
            if (bridge->shadow_filter_mode.load(std::memory_order_relaxed) == 0u) {
              bridge->shadow_filter_mode.store(1u, std::memory_order_relaxed);
              bridge->shadow_pcss_enabled.store(0u, std::memory_order_relaxed);
            }
            g_preserved_shadow_resolution_scale.store(2, std::memory_order_relaxed);
            cur_tier = 1;
          } else if (picked == 2 && dxr_ok) {
            bridge->shadow_backend_mode.store(2u, std::memory_order_relaxed);
            bridge->shadow_override_enabled.store(1u, std::memory_order_relaxed);
            g_preserved_shadow_resolution_scale.store(2, std::memory_order_relaxed);
            cur_tier = 2;
          }

          ImGui::Separator();
          if (cur_tier == 0) {
            ImGui::TextWrapped(
                "Original mode: vanilla cascade ranges and native 3x3 shadow filtering are active "
                "immediately. Save Settings and relaunch to restore the original 1920x1920 shadow "
                "atlas resolution.");
          } else if (cur_tier == 1) {
            int filter_idx =
                (bridge->shadow_filter_mode.load(std::memory_order_relaxed) == 2u) ? 1 : 0;
            const char* filter_items[] = {
                "HW 5x5 Tent PCF (Crisp, Zero-Noise)",
                "NVIDIA PCSS (Contact-Hardening Soft)",
            };
            if (ImGui::Combo("Shadow Filtering", &filter_idx, filter_items, 2)) {
              const uint32_t fm = (filter_idx == 1) ? 2u : 1u;
              bridge->shadow_filter_mode.store(fm, std::memory_order_relaxed);
              bridge->shadow_pcss_enabled.store(fm == 2u ? 1u : 0u, std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Shadow Darkness", bridge->shadow_darkness_scale,
                                  defs.shadow_darkness_scale.load(std::memory_order_relaxed), 0.00f,
                                  2.00f, "%.2fx");
            bool cs_en = bridge->contact_shadow_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Screen-Space Contact Shadows", &cs_en)) {
              bridge->contact_shadow_enabled.store(cs_en ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::TextDisabled(
                "2x shadow atlas resolution (3840x3840) is saved for startup if not already active.");
          } else {
            int spp = static_cast<int>(
                std::clamp(bridge->rt_shadow_samples.load(std::memory_order_relaxed), 1u, 2u));
            int spp_idx = spp - 1;
            const char* spp_items[] = {"1 Ray/px (Fast)", "2 Rays/px (Ultra)"};
            if (ImGui::Combo("RT Shadow Quality", &spp_idx, spp_items, 2)) {
              bridge->rt_shadow_samples.store(static_cast<uint32_t>(spp_idx + 1),
                                              std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Sun Softness (rad)", bridge->rt_shadow_sun_radius,
                                  defs.rt_shadow_sun_radius.load(std::memory_order_relaxed), 0.0f,
                                  0.05f, "%.4f");
            SliderFloatWithRevert("Shadow Darkness", bridge->shadow_darkness_scale,
                                  defs.shadow_darkness_scale.load(std::memory_order_relaxed), 0.00f,
                                  2.00f, "%.2fx");
            bool dyn_actors =
                bridge->rt_shadow_dynamic_actors.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Dynamic Actor RT Shadows (NEXTs / MTs)", &dyn_actors)) {
              bridge->rt_shadow_dynamic_actors.store(dyn_actors ? 1u : 0u,
                                                     std::memory_order_relaxed);
            }
          }
          ImGui::PopID();
          ImGui::EndTabItem();
        }

        // ==================== SIMPLE: AO ====================
        if (ImGui::BeginTabItem("AO")) {
          ImGui::PushID("simple_ao");
          const bool ao_on = bridge->gtao_enabled.load(std::memory_order_relaxed) != 0u;
          const uint32_t ao_mode =
              std::min(bridge->ao_backend_mode.load(std::memory_order_relaxed), 1u);
          int cur_tier = 0;
          if (ao_on) {
            cur_tier = (ao_mode == 1u && dxr_ok) ? 2 : 1;
          }

          const int picked =
              DrawThreeTierSelector("ao_tier", cur_tier, "No AO", "GTAO", "RTAO", dxr_ok);
          if (picked == 0) {
            bridge->gtao_enabled.store(0u, std::memory_order_relaxed);
            if (bridge->gi_backend_mode.load(std::memory_order_relaxed) == 0u) {
              bridge->gi_enabled.store(0u, std::memory_order_relaxed);
            }
            cur_tier = 0;
          } else if (picked == 1) {
            bridge->gtao_enabled.store(1u, std::memory_order_relaxed);
            bridge->ao_backend_mode.store(0u, std::memory_order_relaxed);
            cur_tier = 1;
          } else if (picked == 2 && dxr_ok) {
            bridge->gtao_enabled.store(1u, std::memory_order_relaxed);
            bridge->ao_backend_mode.store(1u, std::memory_order_relaxed);
            cur_tier = 2;
          }

          ImGui::Separator();
          if (cur_tier == 0) {
            ImGui::TextWrapped(
                "Original mode: ambient occlusion is disabled. (Note: RUBICON-GI shares GTAO's "
                "pass; RTGI can still run independently.)");
          } else {
            SliderFloatWithRevert("AO Strength", bridge->gtao_strength,
                                  defs.gtao_strength.load(std::memory_order_relaxed), 0.0f, 2.0f);
            SliderFloatWithRevert("Multi-Bounce", bridge->gtao_multi_bounce,
                                  defs.gtao_multi_bounce.load(std::memory_order_relaxed), 0.0f,
                                  1.0f);
            if (cur_tier == 2) {
              int spp_val = static_cast<int>(bridge->rtao_samples.load(std::memory_order_relaxed));
              int spp_idx = (spp_val <= 2) ? 0 : ((spp_val <= 4) ? 1 : 2);
              const char* spp_items[] = {"2 Rays/px (Fast)", "4 Rays/px (Balanced)",
                                         "8 Rays/px (Ultra)"};
              if (ImGui::Combo("RTAO Quality", &spp_idx, spp_items, 3)) {
                const uint32_t mapped[3] = {2u, 4u, 8u};
                bridge->rtao_samples.store(mapped[spp_idx], std::memory_order_relaxed);
              }
              bool rtao_half = bridge->rtao_half_res.load(std::memory_order_relaxed) != 0u;
              if (ImGui::Checkbox("Half-Res RTAO (Performance)", &rtao_half)) {
                bridge->rtao_half_res.store(rtao_half ? 1u : 0u, std::memory_order_relaxed);
              }
            } else {
              bool gtao_half = bridge->gtao_half_res.load(std::memory_order_relaxed) != 0u;
              if (ImGui::Checkbox("Half-Res GTAO (Performance)", &gtao_half)) {
                bridge->gtao_half_res.store(gtao_half ? 1u : 0u, std::memory_order_relaxed);
              }
            }
          }
          ImGui::PopID();
          ImGui::EndTabItem();
        }

        // ==================== SIMPLE: GI ====================
        if (ImGui::BeginTabItem("GI")) {
          ImGui::PushID("simple_gi");
          const bool gi_on = bridge->gi_enabled.load(std::memory_order_relaxed) != 0u;
          const uint32_t gi_mode =
              std::min(bridge->gi_backend_mode.load(std::memory_order_relaxed), 1u);
          int cur_tier = 0;
          if (gi_on) {
            cur_tier = (gi_mode == 1u && dxr_ok) ? 2 : 1;
          }

          const int picked =
              DrawThreeTierSelector("gi_tier", cur_tier, "No GI", "RUBICON-GI", "RTGI", dxr_ok);
          if (picked == 0) {
            bridge->gi_enabled.store(0u, std::memory_order_relaxed);
            cur_tier = 0;
          } else if (picked == 1) {
            bridge->gi_enabled.store(1u, std::memory_order_relaxed);
            bridge->gi_backend_mode.store(0u, std::memory_order_relaxed);
            bridge->gtao_enabled.store(1u, std::memory_order_relaxed);
            cur_tier = 1;
          } else if (picked == 2 && dxr_ok) {
            bridge->gi_enabled.store(1u, std::memory_order_relaxed);
            bridge->gi_backend_mode.store(1u, std::memory_order_relaxed);
            cur_tier = 2;
          }

          ImGui::Separator();
          if (cur_tier == 0) {
            ImGui::TextWrapped("Original mode: global illumination is disabled.");
          } else {
            SliderFloatWithRevert("GI Intensity", bridge->gi_intensity,
                                  defs.gi_intensity.load(std::memory_order_relaxed), 0.0f, 3.0f);
            SliderFloatWithRevert("Color Saturation", bridge->gi_saturation,
                                  defs.gi_saturation.load(std::memory_order_relaxed), 0.0f, 2.0f);
            if (cur_tier == 1) {
              SliderFloatWithRevert("Near Bounce", bridge->gi_near_bounce,
                                    defs.gi_near_bounce.load(std::memory_order_relaxed), 0.0f,
                                    3.0f);
              SliderFloatWithRevert("World Bounce", bridge->gi_world_bounce,
                                    defs.gi_world_bounce.load(std::memory_order_relaxed), 0.0f,
                                    3.0f);
            } else {
              int rtgi_q = static_cast<int>(
                  std::min(bridge->rtgi_quality.load(std::memory_order_relaxed), 2u));
              const char* rtgi_q_items[] = {
                  "Performance (Half-Res Gather)",
                  "Balanced (Full-Res Gather)",
                  "High (Full-Res, 32 Rays)",
              };
              if (ImGui::Combo("RTGI Quality", &rtgi_q, rtgi_q_items, 3)) {
                bridge->rtgi_quality.store(static_cast<uint32_t>(rtgi_q),
                                           std::memory_order_relaxed);
              }
              int rtgi_comp = static_cast<int>(
                  std::min(bridge->rtgi_composite_mode.load(std::memory_order_relaxed), 1u));
              const char* rtgi_comp_items[] = {
                  "Replace Native Ambient (Recommended)",
                  "Additive Bounce Only",
              };
              if (ImGui::Combo("Composite Mode", &rtgi_comp, rtgi_comp_items, 2)) {
                bridge->rtgi_composite_mode.store(static_cast<uint32_t>(rtgi_comp),
                                                  std::memory_order_relaxed);
              }
            }
          }
          ImGui::PopID();
          ImGui::EndTabItem();
        }

        // ==================== SIMPLE: AA ====================
        if (ImGui::BeginTabItem("AA")) {
          ImGui::PushID("simple_aa");
          uint32_t raw_backend = bridge->upscaler_backend.load(std::memory_order_relaxed);
          if (raw_backend == 0u &&
              bridge->rubicon_aa_enabled.load(std::memory_order_relaxed) != 0u) {
            raw_backend = 1u;
          }
          int backend_idx = std::clamp(static_cast<int>(raw_backend), 0, 4);
          static constexpr const char* kSimpleUpscalers[] = {
              "Off (Use Standard AA)",
              "RUBICON-SR (Temporal)",
              "NVIDIA DLSS (SR / DLAA)",
              "AMD FSR (4 / 3.1)",
              "Intel XeSS (XMX / DP4a)",
          };
          const bool up_avail[5] = {
              true,
              true,
              bridge->dlss_supported.load(std::memory_order_relaxed) != 0u,
              bridge->fsr_supported.load(std::memory_order_relaxed) != 0u,
              bridge->xess_supported.load(std::memory_order_relaxed) != 0u,
          };
          if (ImGui::BeginCombo("Upscaling", kSimpleUpscalers[backend_idx])) {
            for (int u = 0; u < 5; ++u) {
              const bool sel = (backend_idx == u);
              ImGui::BeginDisabled(!up_avail[u]);
              if (ImGui::Selectable(kSimpleUpscalers[u], sel)) {
                backend_idx = u;
                bridge->upscaler_backend.store(static_cast<uint32_t>(backend_idx),
                                               std::memory_order_relaxed);
                bridge->rubicon_aa_enabled.store(backend_idx == 1 ? 1u : 0u,
                                                 std::memory_order_relaxed);
                if (backend_idx == 1) {
                  const uint32_t cur_m = bridge->upscaler_mode.load(std::memory_order_relaxed);
                  bridge->rubicon_sr_mode.store(cur_m == 3u ? 1u : 0u, std::memory_order_relaxed);
                }
                if (backend_idx != 0) {
                  bridge->smaa_enabled.store(0u, std::memory_order_relaxed);
                }
              }
              if (sel) ImGui::SetItemDefaultFocus();
              ImGui::EndDisabled();
            }
            ImGui::EndCombo();
          }

          int up_mode = std::clamp(
              static_cast<int>(bridge->upscaler_mode.load(std::memory_order_relaxed)), 0, 3);
          const char* native_lbl = "Native Res (DLAA)";
          if (backend_idx == 1) {
            native_lbl = "Native Res (RUBICON-AA)";
          } else if (backend_idx == 3) {
            native_lbl = "Native Res (FSR Native AA)";
          } else if (backend_idx == 4) {
            native_lbl = "Native Res (XeSS Native AA)";
          }
          const char* up_modes[4] = {"Performance", "Balanced", "Quality", native_lbl};
          ImGui::BeginDisabled(backend_idx == 0);
          if (ImGui::Combo("Upscaling Mode", &up_mode, up_modes, 4)) {
            bridge->upscaler_mode.store(static_cast<uint32_t>(up_mode), std::memory_order_relaxed);
            if (backend_idx == 1) {
              bridge->rubicon_sr_mode.store(up_mode == 3 ? 1u : 0u, std::memory_order_relaxed);
            }
          }
          ImGui::EndDisabled();

          ImGui::Separator();
          const bool external_upscaler_active = (backend_idx >= 2);
          ImGui::BeginDisabled(external_upscaler_active);
          ImGui::TextUnformatted("Standard Anti-Aliasing");
          bool smaa_en = bridge->smaa_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("SMAA 1x (Post-Process Edge AA)", &smaa_en)) {
            bridge->smaa_enabled.store(smaa_en ? 1u : 0u, std::memory_order_relaxed);
            if (smaa_en) {
              bridge->upscaler_backend.store(0u, std::memory_order_relaxed);
              bridge->rubicon_aa_enabled.store(0u, std::memory_order_relaxed);
            }
          }
          ImGui::TextDisabled(
              "Original MSAA / FXAA / RUBICON-SR startup AA is configured in the Launcher.");
          ImGui::EndDisabled();
          if (external_upscaler_active) {
            ImGui::TextDisabled("Disabled while DLSS / FSR / XeSS is active.");
          }

          ImGui::Separator();
          const bool r_sup = bridge->reflex_supported.load(std::memory_order_relaxed) != 0;
          const bool al_sup = bridge->antilag2_supported.load(std::memory_order_relaxed) != 0;
          const bool xl_sup = bridge->xell_supported.load(std::memory_order_relaxed) != 0;
          static constexpr const char* kSimpleLLModes[] = {
              "Off", "NVIDIA Reflex", "NVIDIA Reflex + Boost", "AMD Anti-Lag 2", "Intel XeLL",
          };
          auto ll_ok = [&](int idx) -> bool {
            if (idx == 0) return true;
            if (idx == 1 || idx == 2) return r_sup;
            if (idx == 3) return al_sup;
            if (idx == 4) return xl_sup;
            return false;
          };
          int ll_mode = std::clamp(
              static_cast<int>(bridge->low_latency_mode.load(std::memory_order_relaxed)), 0, 4);
          if (ImGui::BeginCombo("Low Latency", kSimpleLLModes[ll_mode])) {
            for (int i = 0; i < 5; ++i) {
              ImGui::BeginDisabled(!ll_ok(i));
              if (ImGui::Selectable(kSimpleLLModes[i], ll_mode == i)) {
                ll_mode = i;
                bridge->low_latency_mode.store(static_cast<uint32_t>(i),
                                               std::memory_order_relaxed);
              }
              ImGui::EndDisabled();
            }
            ImGui::EndCombo();
          }
          const bool fps_cap_ok =
              (ll_mode == 0 && r_sup) || (ll_mode != 0 && ll_ok(ll_mode));
          ImGui::BeginDisabled(!fps_cap_ok);
          int ll_fps =
              static_cast<int>(bridge->low_latency_fps_limit.load(std::memory_order_relaxed));
          if (ImGui::SliderInt("FPS Limit (0=Unlimited)", &ll_fps, 0, 240)) {
            if (ll_fps > 0 && ll_fps < 30) ll_fps = 30;
            bridge->low_latency_fps_limit.store(static_cast<uint32_t>(ll_fps),
                                                std::memory_order_relaxed);
          }
          ImGui::EndDisabled();
          ImGui::PopID();
          ImGui::EndTabItem();
        }

        // ==================== SIMPLE: IMAGE ====================
        if (ImGui::BeginTabItem("Image")) {
          ImGui::PushID("simple_image");
          bool img_enabled = bridge->image_grade_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Image Adjustments", &img_enabled)) {
            bridge->image_grade_enabled.store(img_enabled ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Reset Image")) {
            bridge->image_exposure.store(defs.image_exposure.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
            bridge->image_brightness.store(defs.image_brightness.load(std::memory_order_relaxed),
                                           std::memory_order_relaxed);
            bridge->image_gamma.store(defs.image_gamma.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
            bridge->image_contrast.store(defs.image_contrast.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
            bridge->image_saturation.store(defs.image_saturation.load(std::memory_order_relaxed),
                                           std::memory_order_relaxed);
            bridge->image_vibrance.store(defs.image_vibrance.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
            bridge->image_temperature.store(defs.image_temperature.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Exposure", bridge->image_exposure,
                                defs.image_exposure.load(std::memory_order_relaxed), 0.25f, 3.00f);
          SliderFloatWithRevert("Brightness", bridge->image_brightness,
                                defs.image_brightness.load(std::memory_order_relaxed), 0.50f,
                                1.50f);
          SliderFloatWithRevert("Contrast", bridge->image_contrast,
                                defs.image_contrast.load(std::memory_order_relaxed), 0.00f, 2.00f);
          SliderFloatWithRevert("Gamma", bridge->image_gamma,
                                defs.image_gamma.load(std::memory_order_relaxed), 0.50f, 2.00f);
          SliderFloatWithRevert("Saturation", bridge->image_saturation,
                                defs.image_saturation.load(std::memory_order_relaxed), 0.00f,
                                2.00f);
          SliderFloatWithRevert("Vibrance", bridge->image_vibrance,
                                defs.image_vibrance.load(std::memory_order_relaxed), 0.00f, 2.00f);
          SliderFloatWithRevert("Temperature", bridge->image_temperature,
                                defs.image_temperature.load(std::memory_order_relaxed), 0.50f,
                                1.50f);

          ImGui::Separator();
          static const char* const kSimpleSharpen[] = {"Off", "AMD FidelityFX CAS",
                                                       "Detail-Adaptive"};
          int sh_mode = std::clamp(
              static_cast<int>(bridge->sharpen_mode.load(std::memory_order_relaxed)), 0, 2);
          if (ImGui::Combo("Sharpening", &sh_mode, kSimpleSharpen, 3)) {
            bridge->sharpen_mode.store(static_cast<uint32_t>(sh_mode), std::memory_order_relaxed);
          }
          if (sh_mode > 0) {
            SliderFloatWithRevert("Sharpen Strength", bridge->sharpen_strength,
                                  defs.sharpen_strength.load(std::memory_order_relaxed), 0.00f,
                                  1.00f);
          }

          ImGui::Separator();
          const uint32_t cur_bl_mode = bridge->bloom_mode.load(std::memory_order_relaxed);
          int bl_idx = (cur_bl_mode == 2u) ? 1 : 0;
          const char* bl_items[] = {"Original", "OG+ (High-Res Faithful)"};
          if (ImGui::Combo("Bloom", &bl_idx, bl_items, 2)) {
            bridge->bloom_mode.store(bl_idx == 1 ? 2u : 0u, std::memory_order_relaxed);
          }
          if (bl_idx == 1) {
            const char* bl_q_items[] = {"High (Quarter-Res)", "Ultra (Half-Res)"};
            int bl_q = std::clamp(
                static_cast<int>(bridge->og_bloom_quality.load(std::memory_order_relaxed)), 0, 1);
            if (ImGui::Combo("Bloom Quality", &bl_q, bl_q_items, 2)) {
              bridge->og_bloom_quality.store(static_cast<uint32_t>(bl_q),
                                             std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Bloom Intensity", bridge->og_bloom_intensity,
                                  defs.og_bloom_intensity.load(std::memory_order_relaxed), 0.50f,
                                  1.50f, "%.2fx");
          }

          const bool dof_off = bridge->disable_dof.load(std::memory_order_relaxed) != 0u;
          const uint32_t cur_dof_mode = bridge->dof_mode.load(std::memory_order_relaxed);
          int dof_idx = dof_off ? 2 : (cur_dof_mode == 2u ? 1 : 0);
          const char* dof_items[] = {"Original", "OG+ (High-Res Filtered)", "Off"};
          if (ImGui::Combo("Depth of Field", &dof_idx, dof_items, 3)) {
            if (dof_idx == 2) {
              bridge->disable_dof.store(1u, std::memory_order_relaxed);
            } else {
              bridge->disable_dof.store(0u, std::memory_order_relaxed);
              bridge->dof_mode.store(dof_idx == 1 ? 2u : 0u, std::memory_order_relaxed);
            }
          }
          if (dof_idx == 1) {
            const char* dof_q_items[] = {"High (Half-Res)", "Ultra (Half-Res)", "Native Full-Res"};
            int dof_q = std::clamp(
                static_cast<int>(bridge->og_dof_quality.load(std::memory_order_relaxed)), 0, 2);
            if (ImGui::Combo("DoF Quality", &dof_q, dof_q_items, 3)) {
              bridge->og_dof_quality.store(static_cast<uint32_t>(dof_q), std::memory_order_relaxed);
            }
            SliderFloatWithRevert("DoF Blur Radius", bridge->og_dof_radius,
                                  defs.og_dof_radius.load(std::memory_order_relaxed), 0.35f, 2.50f,
                                  "%.2fx");
          }

          ImGui::Separator();
          bool disable_mb = bridge->disable_motion_blur.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Motion Blur", &disable_mb)) {
            bridge->disable_motion_blur.store(disable_mb ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          bool disable_zb = bridge->disable_zoom_blur.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Zoom Blur", &disable_zb)) {
            bridge->disable_zoom_blur.store(disable_zb ? 1u : 0u, std::memory_order_relaxed);
          }
          bool disable_fg = bridge->disable_film_grain.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Film Grain", &disable_fg)) {
            bridge->disable_film_grain.store(disable_fg ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          bool volfog_en = bridge->volfog_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Volumetric Fog (Experimental)", &volfog_en)) {
            bridge->volfog_enabled.store(volfog_en ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::PopID();
          ImGui::EndTabItem();
        }

        // ==================== SIMPLE: MUSIC ====================
        if (ImGui::BeginTabItem("Music")) {
          DrawMusicTabContent();
          ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
      }

      ImGui::End();
      return open;
    }

    if (ImGui::Button("Save Global")) {
      std::filesystem::path saved_path;
      if (SaveF6Settings(*bridge, &saved_path)) {
        status_ok_ = true;
        status_msg_ = "Saved Global Default to " + saved_path.filename().generic_string();
        NotifyPresetFilesChanged("", "", PresetLoadTier::kGlobalDefault,
                                 "Global Default (" + saved_path.filename().generic_string() + ")");
      } else {
        status_ok_ = false;
        status_msg_ = "Failed to save Global Default";
      }
    }
    ImGui::SetItemTooltip("Save all settings (including upscaler/system) as Global Default");
    ImGui::SameLine();
    if (ImGui::Button("Reload")) {
      const auto snap = ReapplyLiveMissionPreset();
      status_ok_ = true;
      status_msg_ = "Reloaded " + snap.loaded_file_label;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset Defaults")) {
      ResetF6SettingsToDefaults(*bridge);
      status_ok_ = true;
      status_msg_ = "Reset to defaults (unsaved)";
    }
    ImGui::SameLine();
    if (ImGui::Button("Create Pointlight")) {
      ui_.ShowOverlay("acfa_debug", false);
      ui_.ShowOverlay("acfa_pointlight_editor", true);
    }
    ImGui::SetItemTooltip(
        "Click in the 3D scene to place a dynamic Forward+ pointlight, move it in Z space, "
        "tune intensity/falloff/color/volfog, and save it permanently for this map.");
    ImGui::SameLine();
    if (ImGui::Button("Material Studio")) {
      ui_.ShowOverlay("acfa_debug", false);
      ui_.ShowOverlay("acfa_material_studio", true);
    }
    ImGui::SetItemTooltip(
        "Click any singular 3D surface (glass panel, armor, wall) to inspect its albedo/normal/"
        "specular texture, tune roughness/metallic/glass reflections and normal intensity live, "
        "and regenerate its Neural Normal / Neural Specular maps per-texture.");
    ImGui::SameLine();
    if (ImGui::Button("Pin Artifact (F10)")) {
      ui_.ShowOverlay("acfa_debug", false);
      ui_.ShowOverlay("acfa_pin_artifact", true);
    }

    // ==================== ALWAYS-VISIBLE MISSION (MAP) PRESET BAR ====================
    {
      const LiveMissionSnapshot live = GetLiveMissionSnapshot();
      if (live.change_seq != last_seen_mission_seq_) {
        last_seen_mission_seq_ = live.change_seq;
        manual_preset_selection_ = false;
        if (live.in_mission && !live.mission_id.empty()) {
          selected_target_kind_ = 1;  // Mission
          selected_mission_id_ = live.mission_id;
          selected_map_id_ = live.map_id;
        } else {
          selected_target_kind_ = 0;  // Global Default
          selected_mission_id_.clear();
          selected_map_id_.clear();
        }
      }

      auto format_mission_label = [](const std::string& mid, const std::string& mname,
                                     const std::string& map_id, const std::string& map_name) {
        const char* tag = HasMissionPresetFile(mid)
                              ? " [Custom]"
                              : (HasMapPresetFile(map_id) ? " [Map Default]" : "");
        return mid + ": " + mname + " (" + map_name + ")" + tag;
      };

      std::string preview_label;
      if (selected_target_kind_ == 1 && !selected_mission_id_.empty()) {
        const auto* mi = FindMissionById(selected_mission_id_);
        const std::string mname =
            mi ? std::string(mi->mission_name)
               : (live.mission_id == selected_mission_id_ ? live.mission_name : selected_mission_id_);
        const std::string map_name =
            mi ? std::string(mi->map_name)
               : (live.mission_id == selected_mission_id_ ? live.map_name : selected_map_id_);
        preview_label = format_mission_label(selected_mission_id_, mname, selected_map_id_, map_name);
      } else if (selected_target_kind_ == 2 && !selected_map_id_.empty()) {
        const auto* mpi = FindMapById(selected_map_id_);
        const std::string map_name = mpi ? std::string(mpi->map_name) : selected_map_id_;
        preview_label = "Map Default: " + map_name +
                        (HasMapPresetFile(selected_map_id_) ? " [Saved]" : " [Global]");
      } else {
        preview_label = "Global Default (Garage / All Missions)";
      }

      const bool has_custom_override =
          (selected_target_kind_ == 1 && HasMissionPresetFile(selected_mission_id_)) ||
          (selected_target_kind_ == 2 && HasMapPresetFile(selected_map_id_));
      const float save_btn_w = (selected_target_kind_ == 1 ? 128.0f : 56.0f) +
                               (has_custom_override ? 52.0f : 0.0f);
      const float combo_w = std::max(180.0f, ImGui::GetContentRegionAvail().x - save_btn_w);

      ImGui::PushItemWidth(combo_w);
      if (ImGui::BeginCombo("##MissionMapPresetCombo", preview_label.c_str(),
                            ImGuiComboFlags_HeightLarge)) {
        // 0. Global Default
        if (ImGui::Selectable("Global Default (Garage / All Missions)",
                              selected_target_kind_ == 0)) {
          selected_target_kind_ = 0;
          selected_mission_id_.clear();
          selected_map_id_.clear();
          manual_preset_selection_ = live.in_mission;
          std::string lbl;
          ApplyVisualPresetFor("", "", &lbl);
          status_ok_ = true;
          status_msg_ = "Loaded " + lbl;
        }

        // Live detected mission & map shortcuts at the very top
        if (live.in_mission && !live.mission_id.empty()) {
          ImGui::Separator();
          const std::string live_m_lbl =
              "LIVE: " + format_mission_label(live.mission_id, live.mission_name, live.map_id,
                                              live.map_name);
          const bool sel_live_m =
              (selected_target_kind_ == 1 && selected_mission_id_ == live.mission_id);
          if (ImGui::Selectable(live_m_lbl.c_str(), sel_live_m)) {
            selected_target_kind_ = 1;
            selected_mission_id_ = live.mission_id;
            selected_map_id_ = live.map_id;
            manual_preset_selection_ = false;
            std::string lbl;
            ApplyVisualPresetFor(selected_mission_id_, selected_map_id_, &lbl);
            status_ok_ = true;
            status_msg_ = "Loaded " + lbl;
          }
          const std::string live_map_lbl =
              "LIVE MAP DEFAULT: " + live.map_name +
              (HasMapPresetFile(live.map_id) ? " [Saved]" : " [Global]");
          const bool sel_live_map =
              (selected_target_kind_ == 2 && selected_map_id_ == live.map_id);
          if (ImGui::Selectable(live_map_lbl.c_str(), sel_live_map)) {
            selected_target_kind_ = 2;
            selected_mission_id_.clear();
            selected_map_id_ = live.map_id;
            manual_preset_selection_ = true;
            std::string lbl;
            ApplyVisualPresetFor("", selected_map_id_, &lbl);
            status_ok_ = true;
            status_msg_ = "Loaded " + lbl;
          }
        }

        // Story Missions (42)
        ImGui::SeparatorText("Story Missions (42)");
        for (const auto& m : GetAllMissions()) {
          if (m.category != MissionCategory::kStory) continue;
          const std::string item =
              format_mission_label(m.mission_id, m.mission_name, m.map_id, m.map_name);
          const bool is_sel = (selected_target_kind_ == 1 && selected_mission_id_ == m.mission_id);
          if (ImGui::Selectable(item.c_str(), is_sel)) {
            selected_target_kind_ = 1;
            selected_mission_id_ = m.mission_id;
            selected_map_id_ = m.map_id;
            manual_preset_selection_ = !(live.in_mission && live.mission_id == m.mission_id);
            std::string lbl;
            ApplyVisualPresetFor(selected_mission_id_, selected_map_id_, &lbl);
            status_ok_ = true;
            status_msg_ = "Loaded " + lbl;
          }
        }

        // Map Defaults (35)
        ImGui::SeparatorText("Map Defaults (Shared Across Missions)");
        for (const auto& mp : GetAllMaps()) {
          const std::string item = std::string("Map Default: ") + mp.map_name +
                                   (HasMapPresetFile(mp.map_id) ? " [Saved]" : "");
          const bool is_sel = (selected_target_kind_ == 2 && selected_map_id_ == mp.map_id);
          if (ImGui::Selectable(item.c_str(), is_sel)) {
            selected_target_kind_ = 2;
            selected_mission_id_.clear();
            selected_map_id_ = mp.map_id;
            manual_preset_selection_ = true;
            std::string lbl;
            ApplyVisualPresetFor("", selected_map_id_, &lbl);
            status_ok_ = true;
            status_msg_ = "Loaded " + lbl;
          }
        }

        // Order Match / Arena / VS / AC Test
        ImGui::SeparatorText("Order Match / VS / AC Test");
        for (const auto& m : GetAllMissions()) {
          if (m.category == MissionCategory::kStory) continue;
          const std::string item =
              format_mission_label(m.mission_id, m.mission_name, m.map_id, m.map_name);
          const bool is_sel = (selected_target_kind_ == 1 && selected_mission_id_ == m.mission_id);
          if (ImGui::Selectable(item.c_str(), is_sel)) {
            selected_target_kind_ = 1;
            selected_mission_id_ = m.mission_id;
            selected_map_id_ = m.map_id;
            manual_preset_selection_ = !(live.in_mission && live.mission_id == m.mission_id);
            std::string lbl;
            ApplyVisualPresetFor(selected_mission_id_, selected_map_id_, &lbl);
            status_ok_ = true;
            status_msg_ = "Loaded " + lbl;
          }
        }
        ImGui::EndCombo();
      }
      ImGui::PopItemWidth();

      // Primary Save button directly next to Mission (Map) dropdown
      ImGui::SameLine();
      if (ImGui::Button("Save##PresetSave")) {
        if (selected_target_kind_ == 1 && !selected_mission_id_.empty()) {
          const auto p = GetMissionPresetPath(selected_mission_id_);
          if (SaveF6SettingsToPath(*bridge, p, /*visual_only=*/true)) {
            const std::string lbl = "Mission Custom (missions/" + p.filename().generic_string() + ")";
            NotifyPresetFilesChanged(selected_mission_id_, selected_map_id_,
                                     PresetLoadTier::kMissionCustom, lbl);
            status_ok_ = true;
            status_msg_ = "Saved " + lbl;
          } else {
            status_ok_ = false;
            status_msg_ = "Failed to save mission preset";
          }
        } else if (selected_target_kind_ == 2 && !selected_map_id_.empty()) {
          const auto p = GetMapPresetPath(selected_map_id_);
          if (SaveF6SettingsToPath(*bridge, p, /*visual_only=*/true)) {
            const std::string lbl = "Map Default (maps/" + p.filename().generic_string() + ")";
            NotifyPresetFilesChanged("", selected_map_id_, PresetLoadTier::kMapDefault, lbl);
            status_ok_ = true;
            status_msg_ = "Saved " + lbl;
          } else {
            status_ok_ = false;
            status_msg_ = "Failed to save map preset";
          }
        } else {
          std::filesystem::path saved_path;
          if (SaveF6Settings(*bridge, &saved_path)) {
            const std::string lbl =
                "Global Default (" + saved_path.filename().generic_string() + ")";
            NotifyPresetFilesChanged("", "", PresetLoadTier::kGlobalDefault, lbl);
            status_ok_ = true;
            status_msg_ = "Saved " + lbl;
          } else {
            status_ok_ = false;
            status_msg_ = "Failed to save Global Default";
          }
        }
      }
      ImGui::SetItemTooltip(
          "Save current visual settings to the selected Mission, Map Default, or Global Default");

      // Quick 1-click Save Map Default when a Mission is selected
      if (selected_target_kind_ == 1 && !selected_map_id_.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Save Map")) {
          const auto p = GetMapPresetPath(selected_map_id_);
          if (SaveF6SettingsToPath(*bridge, p, /*visual_only=*/true)) {
            const std::string lbl = "Map Default (maps/" + p.filename().generic_string() + ")";
            NotifyPresetFilesChanged("", selected_map_id_, PresetLoadTier::kMapDefault, lbl);
            status_ok_ = true;
            status_msg_ = "Saved " + lbl + " (applies to all missions on this map)";
          } else {
            status_ok_ = false;
            status_msg_ = "Failed to save map preset";
          }
        }
        ImGui::SetItemTooltip("Save as shared Map Default for ALL missions on '%s'",
                              selected_map_id_.c_str());
      }

      // Clear custom override button (falls back to Map Default -> Global Default)
      if (has_custom_override) {
        ImGui::SameLine();
        if (ImGui::Button("Clear##PresetClear")) {
          const auto p = (selected_target_kind_ == 1) ? GetMissionPresetPath(selected_mission_id_)
                                                      : GetMapPresetPath(selected_map_id_);
          std::error_code ec;
          std::filesystem::remove(p, ec);
          std::string lbl;
          const PresetLoadTier new_tier = ApplyVisualPresetFor(
              selected_target_kind_ == 1 ? selected_mission_id_ : "", selected_map_id_, &lbl);
          NotifyPresetFilesChanged(selected_target_kind_ == 1 ? selected_mission_id_ : "",
                                   selected_map_id_, new_tier, lbl);
          status_ok_ = true;
          status_msg_ = "Cleared override -> fell back to " + lbl;
        }
        ImGui::SetItemTooltip("Delete saved override file and fall back to Map / Global Default");
      }

      // 1-line live detection readout
      const ImVec4 tier_col =
          (live.loaded_tier == PresetLoadTier::kMissionCustom)
              ? ImVec4(0.35f, 0.90f, 1.0f, 1.0f)
              : (live.loaded_tier == PresetLoadTier::kMapDefault
                     ? ImVec4(1.0f, 0.85f, 0.35f, 1.0f)
                     : ImVec4(0.70f, 0.72f, 0.75f, 1.0f));
      if (live.in_mission) {
        ImGui::TextColored(tier_col, "Detected: %s - %s (%s) | %s", live.mission_id.c_str(),
                           live.mission_name.c_str(), live.map_name.c_str(),
                           live.loaded_file_label.c_str());
      } else {
        ImGui::TextColored(tier_col, "Detected: Garage / Menu | %s",
                           live.loaded_file_label.c_str());
      }
      if (manual_preset_selection_) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Sync Live")) {
          const auto snap = ReapplyLiveMissionPreset();
          manual_preset_selection_ = false;
          if (snap.in_mission && !snap.mission_id.empty()) {
            selected_target_kind_ = 1;
            selected_mission_id_ = snap.mission_id;
            selected_map_id_ = snap.map_id;
          } else {
            selected_target_kind_ = 0;
            selected_mission_id_.clear();
            selected_map_id_.clear();
          }
          status_ok_ = true;
          status_msg_ = "Synced to live stage -> " + snap.loaded_file_label;
        }
      }
    }

    if (!status_msg_.empty()) {
      const ImVec4 color =
          status_ok_ ? ImVec4(0.4f, 1.0f, 0.5f, 1.0f) : ImVec4(1.0f, 0.55f, 0.3f, 1.0f);
      ImGui::TextColored(color, "%s", status_msg_.c_str());
    }

    int debug_view = static_cast<int>(bridge->debug_view.load(std::memory_order_relaxed));
    if (debug_view < 0 || debug_view >= static_cast<int>(AcfaFoundationBridge::kDebugViewCount)) {
      debug_view = 0;
    }
    if (debug_view != 0) {
      ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.25f, 1.0f), "Active Debug View: %s",
                         kDebugViewNames[static_cast<size_t>(debug_view)]);
      ImGui::SameLine();
      if (ImGui::SmallButton("Reset View")) {
        bridge->debug_view.store(0u, std::memory_order_relaxed);
        debug_view = 0;
      }
    }

    static constexpr std::array<const char*, 6> kVolFogDiagNames = {
        "0: Final Light Shafts",
        "1: CSM Cascade Coverage (G/C/B/Y, Red=Miss)",
        "2: Raw 3D CSM Visibility (pre-blocker)",
        "3: 3D Depth Blocker (Green=Lit, Red=Blocked)",
        "4: Screen-Space Shafts Only (Red=CSM Gated)",
        "5: World Pos Grid (invVP check)",
    };

    ImGui::Separator();

    if (ImGui::BeginTabBar("##AcfaF6Tabs")) {
      // ==================== IMAGE ====================
      if (ImGui::BeginTabItem("Image")) {
        ImGui::PushID("image_grade");
        bool img_enabled = bridge->image_grade_enabled.load(std::memory_order_relaxed) != 0;
        if (ImGui::Checkbox("Enable Image Adjustments", &img_enabled)) {
          bridge->image_grade_enabled.store(img_enabled ? 1u : 0u, std::memory_order_relaxed);
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset Image to 1.0")) {
          bridge->image_exposure.store(defs.image_exposure.load(std::memory_order_relaxed),
                                       std::memory_order_relaxed);
          bridge->image_brightness.store(defs.image_brightness.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
          bridge->image_gamma.store(defs.image_gamma.load(std::memory_order_relaxed),
                                    std::memory_order_relaxed);
          bridge->image_contrast.store(defs.image_contrast.load(std::memory_order_relaxed),
                                       std::memory_order_relaxed);
          bridge->image_shadows.store(defs.image_shadows.load(std::memory_order_relaxed),
                                      std::memory_order_relaxed);
          bridge->image_highlights.store(defs.image_highlights.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
          bridge->image_saturation.store(defs.image_saturation.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
          bridge->image_vibrance.store(defs.image_vibrance.load(std::memory_order_relaxed),
                                       std::memory_order_relaxed);
          bridge->image_temperature.store(defs.image_temperature.load(std::memory_order_relaxed),
                                          std::memory_order_relaxed);
          bridge->image_tint.store(defs.image_tint.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
        }
        ImGui::TextDisabled("1.00 = Default | < 1.00 lowers | > 1.00 raises");
        ImGui::Separator();

        ImGui::TextUnformatted("Tone & Exposure");
        SliderFloatWithRevert("Exposure", bridge->image_exposure,
                              defs.image_exposure.load(std::memory_order_relaxed), 0.25f, 3.00f);
        SliderFloatWithRevert("Brightness", bridge->image_brightness,
                              defs.image_brightness.load(std::memory_order_relaxed), 0.50f, 1.50f);
        SliderFloatWithRevert("Gamma", bridge->image_gamma,
                              defs.image_gamma.load(std::memory_order_relaxed), 0.50f, 2.00f);
        SliderFloatWithRevert("Contrast", bridge->image_contrast,
                              defs.image_contrast.load(std::memory_order_relaxed), 0.00f, 2.00f);
        SliderFloatWithRevert("Shadows", bridge->image_shadows,
                              defs.image_shadows.load(std::memory_order_relaxed), 0.25f, 2.00f);
        SliderFloatWithRevert("Highlights", bridge->image_highlights,
                              defs.image_highlights.load(std::memory_order_relaxed), 0.25f, 2.00f);

        ImGui::Separator();
        ImGui::TextUnformatted("Color & White Balance");
        SliderFloatWithRevert("Saturation", bridge->image_saturation,
                              defs.image_saturation.load(std::memory_order_relaxed), 0.00f, 2.00f);
        SliderFloatWithRevert("Vibrance", bridge->image_vibrance,
                              defs.image_vibrance.load(std::memory_order_relaxed), 0.00f, 2.00f);
        SliderFloatWithRevert("Temperature", bridge->image_temperature,
                              defs.image_temperature.load(std::memory_order_relaxed), 0.50f, 1.50f,
                              "%.2f", 0, "< 1.00 Cooler | > 1.00 Warmer");
        SliderFloatWithRevert("Tint", bridge->image_tint,
                              defs.image_tint.load(std::memory_order_relaxed), 0.50f, 1.50f,
                              "%.2f", 0, "< 1.00 Green | > 1.00 Magenta");

        ImGui::Separator();
        const bool img_applied =
            bridge->image_grade_applied_this_frame.load(std::memory_order_relaxed) != 0;
        if (img_applied) {
          ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f), "Image Grade: Active");
        } else {
          ImGui::TextDisabled("Image Grade: Bypassed (Default 1.0 / Disabled)");
        }
        ImGui::PopID();

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Detail-Adaptive Sharpening (AC6 Port)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("sharpen");
          static const char* const kSharpenModes[] = {
              "Off",
              "AMD FidelityFX CAS",
              "Intelligent Detail-Adaptive",
          };
          int sh_mode = static_cast<int>(bridge->sharpen_mode.load(std::memory_order_relaxed));
          sh_mode = std::clamp(sh_mode, 0, 2);
          if (ImGui::Combo("Mode", &sh_mode, kSharpenModes, 3)) {
            bridge->sharpen_mode.store(static_cast<uint32_t>(sh_mode), std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Strength", bridge->sharpen_strength,
                                defs.sharpen_strength.load(std::memory_order_relaxed), 0.00f,
                                1.00f);
          if (sh_mode == 2) {
            SliderFloatWithRevert("Noise Floor", bridge->sharpen_noise_floor,
                                  defs.sharpen_noise_floor.load(std::memory_order_relaxed), 0.002f,
                                  0.060f, "%.3f", 0,
                                  "Suppresses sharpening on flat sky, fog gradients, and noise");
            SliderFloatWithRevert("Edge Protect", bridge->sharpen_edge_protect,
                                  defs.sharpen_edge_protect.load(std::memory_order_relaxed), 0.00f,
                                  1.00f, "%.2f", 0,
                                  "Prevents ringing halos on already-crisp high-contrast edges");
            SliderFloatWithRevert("Halo Limit", bridge->sharpen_halo_limit,
                                  defs.sharpen_halo_limit.load(std::memory_order_relaxed), 0.000f,
                                  0.150f, "%.3f", 0, "Maximum overshoot padding at hard edges");
          }
          bool sh_debug = bridge->sharpen_debug_mask.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Debug Gate Mask", &sh_debug)) {
            bridge->sharpen_debug_mask.store(sh_debug ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          bool sh_split = bridge->sharpen_split_compare.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Split A/B Compare (L=Off | R=On)", &sh_split)) {
            bridge->sharpen_split_compare.store(sh_split ? 1u : 0u, std::memory_order_relaxed);
          }
          const bool sh_applied =
              bridge->sharpen_applied_this_frame.load(std::memory_order_relaxed) != 0;
          const uint32_t sh_active =
              bridge->sharpen_active_mode.load(std::memory_order_relaxed);
          if (sh_applied && sh_active == 2u) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                               "Sharpen: Active (Intelligent)");
          } else if (sh_applied && sh_active == 1u) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f), "Sharpen: Active (AMD CAS)");
          } else {
            ImGui::TextDisabled("Sharpen: Off");
          }
          ImGui::PopID();
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("OG+ Bloom (High-Res Faithful Upgrade)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("og_plus_bloom");
          const uint32_t cur_bl_mode = bridge->bloom_mode.load(std::memory_order_relaxed);
          bool og_bl_en = (cur_bl_mode == 2u);
          if (ImGui::Checkbox("Enable OG+ Bloom", &og_bl_en)) {
            bridge->bloom_mode.store(og_bl_en ? 2u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Upgrades AC:FA's original 160x90 bloom pipeline to Quarter/Half resolution\n"
                "using 13-tap Karis anti-flicker extraction and smooth multi-octave tent blur.\n"
                "Preserves AC:FA's exact native bright-pass (c112/c113), mission tint (c110),\n"
                "and tonemapper by feeding directly into the game's native tf1 bloom slot.");
          }
          if (cur_bl_mode == 1u) {
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f),
                               "Experimental Upgraded HDR Bloom is currently active (see Experimental tab)");
          }
          if (og_bl_en) {
            static const char* const kOgBloomQualities[] = {
                "High (Quarter-Res, 16x Vanilla Pixels)",
                "Ultra (Half-Res, 64x Vanilla Pixels)",
            };
            int q = static_cast<int>(bridge->og_bloom_quality.load(std::memory_order_relaxed));
            q = std::clamp(q, 0, 1);
            if (ImGui::Combo("Resolution Quality", &q, kOgBloomQualities, 2)) {
              bridge->og_bloom_quality.store(static_cast<uint32_t>(q), std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Anti-Flicker (Karis)", bridge->og_bloom_karis,
                                  defs.og_bloom_karis.load(std::memory_order_relaxed), 0.00f,
                                  1.00f, "%.2f", 0,
                                  "Suppresses specular firefly shimmer on thin highlights");
            SliderFloatWithRevert("Halo Smoothness (Radius)", bridge->og_bloom_radius,
                                  defs.og_bloom_radius.load(std::memory_order_relaxed), 0.50f,
                                  1.50f, "%.2fx", 0,
                                  "3x3 tent filter spread (1.0x matches vanilla 160x90 Gaussian)");
            SliderFloatWithRevert("Intensity Scale", bridge->og_bloom_intensity,
                                  defs.og_bloom_intensity.load(std::memory_order_relaxed), 0.50f,
                                  1.50f, "%.2fx", 0,
                                  "Faithful bloom brightness multiplier (1.0x = exact vanilla)");
            if (ImGui::SmallButton("Reset OG+ Bloom")) {
              bridge->og_bloom_quality.store(defs.og_bloom_quality.load(std::memory_order_relaxed),
                                             std::memory_order_relaxed);
              bridge->og_bloom_karis.store(defs.og_bloom_karis.load(std::memory_order_relaxed),
                                           std::memory_order_relaxed);
              bridge->og_bloom_radius.store(defs.og_bloom_radius.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
              bridge->og_bloom_intensity.store(
                  defs.og_bloom_intensity.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
            }
          }
          const bool og_bl_applied =
              bridge->og_bloom_applied_this_frame.load(std::memory_order_relaxed) != 0u;
          const float bp_c112 = bridge->og_bloom_c112.load(std::memory_order_relaxed);
          const float bp_c113 = bridge->og_bloom_c113.load(std::memory_order_relaxed);
          const bool bp_ae = bridge->og_bloom_uses_ae.load(std::memory_order_relaxed) != 0u;
          const float c110_r = bridge->bloom_vanilla_c110_r.load(std::memory_order_relaxed);
          const float c110_g = bridge->bloom_vanilla_c110_g.load(std::memory_order_relaxed);
          const float c110_b = bridge->bloom_vanilla_c110_b.load(std::memory_order_relaxed);
          if (!og_bl_en) {
            ImGui::TextDisabled("OG+ Bloom: Off (%s)  |  c110=(%.2f,%.2f,%.2f)",
                                cur_bl_mode == 1u ? "Experimental Active" : "Original 160x90",
                                c110_r, c110_g, c110_b);
          } else if (og_bl_applied) {
            ImGui::TextColored(
                ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                "OG+ Bloom: Active (%s)  |  c112=%.2f c113=%.2f  c110=(%.2f,%.2f,%.2f)",
                bp_ae ? "AE-Aware" : "Direct", bp_c112, bp_c113, c110_r, c110_g, c110_b);
          } else {
            ImGui::TextDisabled("OG+ Bloom: Standby  |  c112=%.2f c113=%.2f", bp_c112, bp_c113);
          }
          ImGui::PopID();
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("OG+ DoF (High-Res Filtered Upgrade)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("og_plus_dof");
          const uint32_t cur_dof_mode = bridge->dof_mode.load(std::memory_order_relaxed);
          bool og_dof_en = (cur_dof_mode == 2u);
          if (ImGui::Checkbox("Enable OG+ DoF", &og_dof_en)) {
            bridge->dof_mode.store(og_dof_en ? 2u : 0u, std::memory_order_relaxed);
            if (og_dof_en) {
              bridge->disable_dof.store(0u, std::memory_order_relaxed);
            }
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Upgrades AC:FA's original blocky 320x180 5-tap DoF buffer (tf4) to Half/Full\n"
                "resolution using a 2-pass separable bilateral Gaussian blur (625-1369 effective\n"
                "2D taps) with depth-aware silhouette protection and energy-preserving firefly\n"
                "limiting. Keeps 100%% of the game's original focus distance, intensity, and CoC.");
          }
          if (cur_dof_mode == 1u) {
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f),
                               "Experimental Upgraded Bokeh DoF is currently active (see Experimental tab)");
          }
          const bool dof_disabled =
              bridge->disable_dof.load(std::memory_order_relaxed) != 0u;
          if (og_dof_en && dof_disabled) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                               "Suppressed by Misc Effects -> Disable Depth of Field");
            ImGui::SameLine();
            if (ImGui::SmallButton("Re-enable DoF")) {
              bridge->disable_dof.store(0u, std::memory_order_relaxed);
            }
          }
          if (og_dof_en) {
            static const char* const kOgDofQualities[] = {
                "High (Half-Res, 25x25 Gaussian)",
                "Ultra (Half-Res, 37x37 Gaussian)",
                "Native Full-Res (33x33 Gaussian)",
            };
            int q = static_cast<int>(bridge->og_dof_quality.load(std::memory_order_relaxed));
            q = std::clamp(q, 0, 2);
            if (ImGui::Combo("Filter Quality", &q, kOgDofQualities, 3)) {
              bridge->og_dof_quality.store(static_cast<uint32_t>(q), std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Blur Radius Scale", bridge->og_dof_radius,
                                  defs.og_dof_radius.load(std::memory_order_relaxed), 0.35f, 2.50f,
                                  "%.2fx", 0,
                                  "Gaussian blur spread (1.0x matches vanilla softness at 16x-64x resolution)");
            SliderFloatWithRevert("Edge Bleeding Protection", bridge->og_dof_edge_protect,
                                  defs.og_dof_edge_protect.load(std::memory_order_relaxed), 0.00f,
                                  1.00f, "%.2f", 0,
                                  "Prevents sharp foreground mech silhouettes from bleeding into distant blur");
            SliderFloatWithRevert("Highlight Anti-Shimmer", bridge->og_dof_karis,
                                  defs.og_dof_karis.load(std::memory_order_relaxed), 0.00f, 1.00f,
                                  "%.2f", 0,
                                  "Softly tames extreme HDR specular spikes without darkening bright sky");
            if (ImGui::SmallButton("Reset OG+ DoF")) {
              bridge->og_dof_quality.store(defs.og_dof_quality.load(std::memory_order_relaxed),
                                           std::memory_order_relaxed);
              bridge->og_dof_radius.store(defs.og_dof_radius.load(std::memory_order_relaxed),
                                          std::memory_order_relaxed);
              bridge->og_dof_edge_protect.store(
                  defs.og_dof_edge_protect.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->og_dof_karis.store(defs.og_dof_karis.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
            }
          }
          const bool og_dof_applied =
              bridge->og_dof_applied_this_frame.load(std::memory_order_relaxed) != 0u;
          const float dof_near_d =
              bridge->dof_vanilla_near_dist.load(std::memory_order_relaxed);
          const float dof_far_d =
              bridge->dof_vanilla_far_dist.load(std::memory_order_relaxed);
          const float dof_near_b =
              bridge->dof_vanilla_near_blend.load(std::memory_order_relaxed);
          const float dof_far_b =
              bridge->dof_vanilla_far_blend.load(std::memory_order_relaxed);
          if (!og_dof_en) {
            ImGui::TextDisabled("OG+ DoF: Off (%s)  |  c31=%.1f c32=%.1f  Blend=(%.2f,%.2f)",
                                cur_dof_mode == 1u ? "Experimental Active" : "Original 320x180 5-Tap",
                                dof_near_d, dof_far_d, dof_near_b, dof_far_b);
          } else if (og_dof_applied) {
            ImGui::TextColored(
                ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                "OG+ DoF: Active  |  Focus=(%.1f, %.1f)  Game Blend=(%.2f, %.2f)",
                dof_near_d, dof_far_d, dof_near_b, dof_far_b);
          } else {
            ImGui::TextDisabled(
                "OG+ DoF: Standby (c35=0 or Off)  |  Focus=(%.1f, %.1f)  Blend=(%.2f, %.2f)",
                dof_near_d, dof_far_d, dof_near_b, dof_far_b);
          }
          ImGui::PopID();
        }
        ImGui::EndTabItem();
      }

      // ==================== AA & UPSCALING ====================
      if (ImGui::BeginTabItem("AA & Upscaling")) {
        if (ImGui::CollapsingHeader("Upscaling (DLSS / FSR / XeSS / RUBICON-SR)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("dlss_upscaler");
          uint32_t raw_backend = bridge->upscaler_backend.load(std::memory_order_relaxed);
          if (raw_backend == 0u &&
              bridge->rubicon_aa_enabled.load(std::memory_order_relaxed) != 0u) {
            raw_backend = 1u;
          }
          int backend_idx = std::clamp(static_cast<int>(raw_backend), 0, 4);
          static constexpr const char* kUpscalerBackends[] = {
              "Off (Use Standard AA)",
              "RUBICON-SR (Temporal)",
              "NVIDIA DLSS (SR / DLAA)",
              "AMD FSR (4 / 3.1)",
              "Intel XeSS (XMX / DP4a)",
          };
          const bool dev_up_avail[5] = {
              true,
              true,
              bridge->dlss_supported.load(std::memory_order_relaxed) != 0u,
              bridge->fsr_supported.load(std::memory_order_relaxed) != 0u,
              bridge->xess_supported.load(std::memory_order_relaxed) != 0u,
          };
          if (ImGui::BeginCombo("Upscaling", kUpscalerBackends[backend_idx])) {
            for (int u = 0; u < 5; ++u) {
              const bool sel = (backend_idx == u);
              ImGui::BeginDisabled(!dev_up_avail[u]);
              if (ImGui::Selectable(kUpscalerBackends[u], sel)) {
                backend_idx = u;
                bridge->upscaler_backend.store(static_cast<uint32_t>(backend_idx),
                                               std::memory_order_relaxed);
                bridge->rubicon_aa_enabled.store(backend_idx == 1 ? 1u : 0u,
                                                 std::memory_order_relaxed);
                if (backend_idx == 1) {
                  const uint32_t cur_m = bridge->upscaler_mode.load(std::memory_order_relaxed);
                  bridge->rubicon_sr_mode.store(cur_m == 3u ? 1u : 0u, std::memory_order_relaxed);
                }
                if (backend_idx != 0) {
                  bridge->smaa_enabled.store(0u, std::memory_order_relaxed);
                }
              }
              if (sel) ImGui::SetItemDefaultFocus();
              ImGui::EndDisabled();
            }
            ImGui::EndCombo();
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Select temporal upscaler/AA backend (live-switchable in-game).\n"
                "Switching to Off restores native internal resolution; use Launcher to permanently\n"
                "change acfa.toml startup resolution or re-enable standard AA.");
          }

          int up_mode = std::clamp(
              static_cast<int>(bridge->upscaler_mode.load(std::memory_order_relaxed)), 0, 3);
          const char* native_label = "Native Res (DLAA)";
          if (backend_idx == 1) {
            native_label = "Native Res (RUBICON-AA)";
          } else if (backend_idx == 3) {
            native_label = "Native Res (FSR Native AA)";
          } else if (backend_idx == 4) {
            native_label = "Native Res (XeSS Native AA)";
          }
          const char* up_modes[4] = {
              "Performance",
              "Balanced",
              "Quality",
              native_label,
          };
          ImGui::BeginDisabled(backend_idx == 0);
          if (ImGui::Combo("Upscaling Mode", &up_mode, up_modes, 4)) {
            bridge->upscaler_mode.store(static_cast<uint32_t>(up_mode), std::memory_order_relaxed);
            if (backend_idx == 1) {
              bridge->rubicon_sr_mode.store(up_mode == 3 ? 1u : 0u, std::memory_order_relaxed);
            }
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Switches internal render resolution live between frames:\n"
                "Native Res runs 1:1 pre-tonemap HDR (DLAA / FSR Native AA / XeSS Native AA / RUBICON-AA);\n"
                "Quality / Balanced / Performance render lower internally and upscale to target resolution.");
          }
          {
            const uint32_t cur_int_w = bridge->perf_internal_w.load(std::memory_order_relaxed);
            const uint32_t cur_int_h = bridge->perf_internal_h.load(std::memory_order_relaxed);
            const uint32_t cur_tgt_w = bridge->upscaler_target_w.load(std::memory_order_relaxed);
            const uint32_t cur_tgt_h = bridge->upscaler_target_h.load(std::memory_order_relaxed);
            if (backend_idx != 0 && cur_int_w > 0u && cur_int_h > 0u) {
              if (up_mode != 3 && cur_tgt_w > cur_int_w + 16u && cur_tgt_h > cur_int_h + 16u) {
                ImGui::TextDisabled(
                    "Internal -> Output: %ux%u -> %ux%u (%.0f%%)", cur_int_w, cur_int_h, cur_tgt_w,
                    cur_tgt_h,
                    100.0 * static_cast<double>(cur_int_w) / static_cast<double>(cur_tgt_w));
              } else {
                ImGui::TextDisabled("Internal Resolution: %ux%u (100%% Native)", cur_int_w,
                                    cur_int_h);
              }
            }
          }
          ImGui::EndDisabled();

          const bool sl_loaded = bridge->dlss_interposer_loaded.load(std::memory_order_relaxed) != 0;
          const bool dlss_sup = bridge->dlss_supported.load(std::memory_order_relaxed) != 0;
          const uint32_t msaa_now = bridge->perf_msaa_samples.load(std::memory_order_relaxed);
          if (backend_idx != 0 && msaa_now > 1u) {
            ImGui::TextColored(
                ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                "Warning: %ux MSAA active; disable MSAA via Launcher for best temporal quality.",
                msaa_now);
          }

          // DLSS Preset selector (maps discrete sl::DLSSPreset values)
          static constexpr uint32_t kDlssPresetValues[] = {0u, 5u, 11u, 13u, 12u, 10u, 1u};
          static constexpr const char* kDlssPresetNames[] = {
              "Recommended (Auto: E DLAA, K Qual/Bal, M Perf)",
              "Preset E (CNN Fast — Lowest GPU Cost)",
              "Preset K (Transformer — Sharp & Fast)",
              "Preset M (DLSS 4.5 Transformer — Heavy)",
              "Preset L (Transformer — UltraPerf)",
              "Preset J (Transformer)",
              "Driver Default",
          };
          const uint32_t cur_preset = bridge->dlss_preset.load(std::memory_order_relaxed);
          int preset_idx = 0;
          for (int i = 0; i < 7; ++i) {
            if (kDlssPresetValues[i] == cur_preset) {
              preset_idx = i;
              break;
            }
          }
          ImGui::BeginDisabled(backend_idx != 2 || !dlss_sup);
          if (ImGui::Combo("DLSS Preset", &preset_idx, kDlssPresetNames, 7)) {
            bridge->dlss_preset.store(kDlssPresetValues[preset_idx], std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Select NVIDIA NGX DLSS model preset (live-switchable).");
          }

          bool auto_exp = bridge->dlss_auto_exposure.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("DLSS Auto-Exposure (HDR DLAA)", &auto_exp)) {
            bridge->dlss_auto_exposure.store(auto_exp ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Enables NGX auto-exposure for pre-tonemap linear HDR Native Res (DLAA).\n"
                "Ignored during post-tonemap LDR Super Resolution upscaling.");
          }
          SliderFloatWithRevert("DLSS Extra Mip LOD Bias", bridge->dlss_mip_bias_extra,
                                defs.dlss_mip_bias_extra.load(std::memory_order_relaxed), -1.50f,
                                1.00f, "%+.2f", 0,
                                "Offset added to automatic -log2(scale) - 1.0 DLSS mip bias (also applies in DLAA)");
          ImGui::EndDisabled();

          // AMD FSR (4 / 3.1) controls
          const bool fsr_loaded = bridge->fsr_loader_loaded.load(std::memory_order_relaxed) != 0;
          const bool fsr_sup = bridge->fsr_supported.load(std::memory_order_relaxed) != 0;
          ImGui::BeginDisabled(backend_idx != 3 || !fsr_sup);
          bool fsr_auto_exp = bridge->fsr_auto_exposure.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("FSR Auto-Exposure (HDR Native AA)", &fsr_auto_exp)) {
            bridge->fsr_auto_exposure.store(fsr_auto_exp ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Enables FidelityFX auto-exposure for pre-tonemap linear HDR FSR Native AA.\n"
                "Ignored during post-tonemap LDR Super Resolution upscaling.");
          }
          SliderFloatWithRevert("FSR Built-in RCAS Sharpness", bridge->fsr_sharpness,
                                defs.fsr_sharpness.load(std::memory_order_relaxed), 0.0f, 1.0f,
                                "%.2f", 0,
                                "Optional FidelityFX RCAS sharpening inside FSR (0.00 = use AC:FA post sharpen)");
          SliderFloatWithRevert("FSR Extra Mip LOD Bias", bridge->fsr_mip_bias_extra,
                                defs.fsr_mip_bias_extra.load(std::memory_order_relaxed), -1.50f,
                                1.00f, "%+.2f", 0,
                                "Offset added to automatic -log2(scale) - 1.0 FSR mip bias");
          ImGui::EndDisabled();

          // Intel XeSS controls
          const bool xess_loaded = bridge->xess_loader_loaded.load(std::memory_order_relaxed) != 0;
          const bool xess_sup = bridge->xess_supported.load(std::memory_order_relaxed) != 0;
          ImGui::BeginDisabled(backend_idx != 4 || !xess_sup);
          bool xess_auto_exp = bridge->xess_auto_exposure.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("XeSS Auto-Exposure (HDR Native AA)", &xess_auto_exp)) {
            bridge->xess_auto_exposure.store(xess_auto_exp ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "Enables XeSS auto-exposure for pre-tonemap linear HDR XeSS Native AA.\n"
                "Ignored during post-tonemap LDR Super Resolution upscaling.");
          }
          SliderFloatWithRevert("XeSS Extra Mip LOD Bias", bridge->xess_mip_bias_extra,
                                defs.xess_mip_bias_extra.load(std::memory_order_relaxed), -1.50f,
                                1.00f, "%+.2f", 0,
                                "Offset added to automatic -log2(scale) Intel XeSS mip bias");
          ImGui::EndDisabled();

          ImGui::BeginDisabled((backend_idx != 2 || !dlss_sup) && (backend_idx != 3 || !fsr_sup) &&
                               (backend_idx != 4 || !xess_sup));
          if (ImGui::TreeNode("Upscaler Diagnostics (Sign Calibration)")) {
            bool j_flip = bridge->dlss_jitter_sign_flip.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("Flip Jitter Sign", &j_flip)) {
              bridge->dlss_jitter_sign_flip.store(j_flip ? 1u : 0u, std::memory_order_relaxed);
            }
            bool mv_flip = bridge->dlss_mv_sign_flip.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("Flip Motion Vector Sign", &mv_flip)) {
              bridge->dlss_mv_sign_flip.store(mv_flip ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::TreePop();
          }
          ImGui::EndDisabled();

          const bool dlss_act = bridge->dlss_active_this_frame.load(std::memory_order_relaxed) != 0;
          const bool dlss_dlaa = bridge->dlss_is_dlaa.load(std::memory_order_relaxed) != 0;
          const uint32_t in_w = bridge->dlss_in_width.load(std::memory_order_relaxed);
          const uint32_t in_h = bridge->dlss_in_height.load(std::memory_order_relaxed);
          const uint32_t out_w = bridge->dlss_out_width.load(std::memory_order_relaxed);
          const uint32_t out_h = bridge->dlss_out_height.load(std::memory_order_relaxed);
          const uint64_t vram_b = bridge->dlss_vram_bytes.load(std::memory_order_relaxed);
          const uint32_t sl_maj = bridge->dlss_sl_ver_major.load(std::memory_order_relaxed);
          const uint32_t sl_min = bridge->dlss_sl_ver_minor.load(std::memory_order_relaxed);
          const uint32_t sl_pat = bridge->dlss_sl_ver_patch.load(std::memory_order_relaxed);
          const uint32_t ngx_maj = bridge->dlss_ngx_ver_major.load(std::memory_order_relaxed);
          const uint32_t ngx_min = bridge->dlss_ngx_ver_minor.load(std::memory_order_relaxed);
          const uint32_t ngx_pat = bridge->dlss_ngx_ver_patch.load(std::memory_order_relaxed);
          const int32_t last_res = bridge->dlss_last_result.load(std::memory_order_relaxed);
          const uint64_t evals = bridge->dlss_eval_count.load(std::memory_order_relaxed);
          const uint32_t fallbacks = bridge->dlss_fallback_count.load(std::memory_order_relaxed);
          const bool sc_upgraded =
              bridge->dlss_swapchain_upgraded.load(std::memory_order_relaxed) != 0;
          const float dlss_ms = bridge->perf_pass_avg_ms[static_cast<size_t>(
                                    rex::gpu::AcfaPerfPass::kFxDlss)]
                                    .load(std::memory_order_relaxed);
          const float prep_ms = bridge->perf_pass_avg_ms[static_cast<size_t>(
                                    rex::gpu::AcfaPerfPass::kFxRubiconSrAa)]
                                    .load(std::memory_order_relaxed);
          const uint32_t jit_ok = bridge->jitter_applied_draws.load(std::memory_order_relaxed);
          const uint32_t jit_skip =
              bridge->jitter_skipped_depth_draws.load(std::memory_order_relaxed);
          const uint64_t jit_skip_vs =
              bridge->jitter_top_skipped_vs_hash.load(std::memory_order_relaxed);

          if (dlss_act) {
            if (dlss_dlaa) {
              ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                                 "DLSS Active: Native Res (DLAA) %ux%u | %.2f ms (Prep %.2f ms) | "
                                 "VRAM: %.1f MB",
                                 in_w, in_h, dlss_ms, prep_ms,
                                 static_cast<double>(vram_b) / (1024.0 * 1024.0));
            } else {
              ImGui::TextColored(
                  ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                  "DLSS Active: %ux%u -> %ux%u | %.2f ms (Prep %.2f ms) | VRAM: %.1f MB", in_w,
                  in_h, out_w, out_h, dlss_ms, prep_ms,
                  static_cast<double>(vram_b) / (1024.0 * 1024.0));
            }
            ImGui::TextDisabled(
                "SL %u.%u.%u | NGX %u.%u.%u | ProxySC: %s | Evals: %llu | Fallbacks: %u", sl_maj,
                sl_min, sl_pat, ngx_maj, ngx_min, ngx_pat, sc_upgraded ? "OK" : "OFF",
                static_cast<unsigned long long>(evals), fallbacks);
          } else if (dlss_sup) {
            ImGui::TextDisabled("DLSS Ready (Idle) | SL %u.%u.%u | NGX %u.%u.%u | ProxySC: %s",
                                sl_maj, sl_min, sl_pat, ngx_maj, ngx_min, ngx_pat,
                                sc_upgraded ? "OK" : "OFF");
          } else if (sl_loaded) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                               "DLSS Unavailable on this GPU/Driver (sl::Result=%d)", last_res);
          } else {
            ImGui::TextDisabled("DLSS Unavailable (NVIDIA RTX GPU + Streamline DLLs required)");
          }

          const bool fsr_act = bridge->fsr_active_this_frame.load(std::memory_order_relaxed) != 0;
          const bool fsr_naa = bridge->fsr_is_native_aa.load(std::memory_order_relaxed) != 0;
          const bool fsr_is4 = bridge->fsr_is_fsr4.load(std::memory_order_relaxed) != 0;
          const uint32_t fsr_maj = bridge->fsr_ver_major.load(std::memory_order_relaxed);
          const uint32_t fsr_min = bridge->fsr_ver_minor.load(std::memory_order_relaxed);
          const uint32_t fsr_pat = bridge->fsr_ver_patch.load(std::memory_order_relaxed);
          const uint32_t fsr_iw = bridge->fsr_in_width.load(std::memory_order_relaxed);
          const uint32_t fsr_ih = bridge->fsr_in_height.load(std::memory_order_relaxed);
          const uint32_t fsr_ow = bridge->fsr_out_width.load(std::memory_order_relaxed);
          const uint32_t fsr_oh = bridge->fsr_out_height.load(std::memory_order_relaxed);
          const uint64_t fsr_vram = bridge->fsr_vram_bytes.load(std::memory_order_relaxed);
          const int32_t fsr_rc = bridge->fsr_last_result.load(std::memory_order_relaxed);
          const uint64_t fsr_evals = bridge->fsr_eval_count.load(std::memory_order_relaxed);
          const uint32_t fsr_fb = bridge->fsr_fallback_count.load(std::memory_order_relaxed);
          const float fsr_ms = bridge->perf_pass_avg_ms[static_cast<size_t>(
                                   rex::gpu::AcfaPerfPass::kFxFsr)]
                                   .load(std::memory_order_relaxed);
          const char* fsr_tier = fsr_is4 ? "FSR 4 (ML)" : "FSR 3.1";
          if (fsr_act) {
            if (fsr_naa) {
              ImGui::TextColored(
                  ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                  "%s Active: Native AA %ux%u | %.2f ms (Prep %.2f ms) | VRAM: %.1f MB", fsr_tier,
                  fsr_iw, fsr_ih, fsr_ms, prep_ms,
                  static_cast<double>(fsr_vram) / (1024.0 * 1024.0));
            } else {
              ImGui::TextColored(
                  ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                  "%s Active: %ux%u -> %ux%u | %.2f ms (Prep %.2f ms) | VRAM: %.1f MB", fsr_tier,
                  fsr_iw, fsr_ih, fsr_ow, fsr_oh, fsr_ms, prep_ms,
                  static_cast<double>(fsr_vram) / (1024.0 * 1024.0));
            }
            ImGui::TextDisabled("FidelityFX %u.%u.%u | Evals: %llu | Fallbacks: %u", fsr_maj,
                                fsr_min, fsr_pat, static_cast<unsigned long long>(fsr_evals),
                                fsr_fb);
          } else if (fsr_sup) {
            ImGui::TextDisabled("%s Ready (Idle) | FidelityFX %u.%u.%u", fsr_tier, fsr_maj,
                                fsr_min, fsr_pat);
          } else if (fsr_loaded) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                               "AMD FSR Unavailable on this GPU/Driver (ffxReturnCode=%d)", fsr_rc);
          } else {
            ImGui::TextDisabled("AMD FSR Unavailable (FidelityFX SDK 2.4 DLLs missing)");
          }

          const bool xess_act = bridge->xess_active_this_frame.load(std::memory_order_relaxed) != 0;
          const bool xess_naa = bridge->xess_is_native_aa.load(std::memory_order_relaxed) != 0;
          const bool xess_xmx = bridge->xess_is_xmx.load(std::memory_order_relaxed) != 0;
          const uint32_t xess_maj = bridge->xess_ver_major.load(std::memory_order_relaxed);
          const uint32_t xess_min = bridge->xess_ver_minor.load(std::memory_order_relaxed);
          const uint32_t xess_pat = bridge->xess_ver_patch.load(std::memory_order_relaxed);
          const uint32_t xefx_maj = bridge->xess_xefx_ver_major.load(std::memory_order_relaxed);
          const uint32_t xefx_min = bridge->xess_xefx_ver_minor.load(std::memory_order_relaxed);
          const uint32_t xefx_pat = bridge->xess_xefx_ver_patch.load(std::memory_order_relaxed);
          const uint32_t xess_iw = bridge->xess_in_width.load(std::memory_order_relaxed);
          const uint32_t xess_ih = bridge->xess_in_height.load(std::memory_order_relaxed);
          const uint32_t xess_ow = bridge->xess_out_width.load(std::memory_order_relaxed);
          const uint32_t xess_oh = bridge->xess_out_height.load(std::memory_order_relaxed);
          const uint64_t xess_vram = bridge->xess_vram_bytes.load(std::memory_order_relaxed);
          const int32_t xess_rc = bridge->xess_last_result.load(std::memory_order_relaxed);
          const uint64_t xess_evals = bridge->xess_eval_count.load(std::memory_order_relaxed);
          const uint32_t xess_fb = bridge->xess_fallback_count.load(std::memory_order_relaxed);
          const float xess_ms = bridge->perf_pass_avg_ms[static_cast<size_t>(
                                    rex::gpu::AcfaPerfPass::kFxXess)]
                                    .load(std::memory_order_relaxed);
          const char* xess_path = xess_xmx ? "Intel XMX/XeFX" : "DP4a SM6.4";
          if (xess_act) {
            if (xess_naa) {
              ImGui::TextColored(
                  ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                  "XeSS Active (%s): Native AA %ux%u | %.2f ms (Prep %.2f ms) | VRAM: %.1f MB",
                  xess_path, xess_iw, xess_ih, xess_ms, prep_ms,
                  static_cast<double>(xess_vram) / (1024.0 * 1024.0));
            } else {
              ImGui::TextColored(
                  ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                  "XeSS Active (%s): %ux%u -> %ux%u | %.2f ms (Prep %.2f ms) | VRAM: %.1f MB",
                  xess_path, xess_iw, xess_ih, xess_ow, xess_oh, xess_ms, prep_ms,
                  static_cast<double>(xess_vram) / (1024.0 * 1024.0));
            }
            ImGui::TextDisabled("XeSS %u.%u.%u (XeFX %u.%u.%u) | Evals: %llu | Fallbacks: %u",
                                xess_maj, xess_min, xess_pat, xefx_maj, xefx_min, xefx_pat,
                                static_cast<unsigned long long>(xess_evals), xess_fb);
          } else if (xess_sup) {
            ImGui::TextDisabled("XeSS Ready (Idle, %s) | SDK %u.%u.%u", xess_path, xess_maj,
                                xess_min, xess_pat);
          } else if (xess_loaded) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                               "Intel XeSS Unavailable on this GPU/Driver (xess_result=%d)",
                               xess_rc);
          } else {
            ImGui::TextDisabled("Intel XeSS Unavailable (xess/libxess.dll missing)");
          }
          if (jit_ok > 0u || jit_skip > 0u) {
            ImGui::TextDisabled("Jitter 3D Draws: %u applied | %u skipped (top VS: %016llX)",
                                jit_ok, jit_skip, static_cast<unsigned long long>(jit_skip_vs));
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Low Latency (Reflex / Anti-Lag 2 / XeLL)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("low_latency");
          const bool r_sup = bridge->reflex_supported.load(std::memory_order_relaxed) != 0;
          const bool al_sup = bridge->antilag2_supported.load(std::memory_order_relaxed) != 0;
          const bool xl_sup = bridge->xell_supported.load(std::memory_order_relaxed) != 0;

          static constexpr const char* kLowLatencyModes[] = {
              "Off",
              "NVIDIA Reflex",
              "NVIDIA Reflex + Boost",
              "AMD Anti-Lag 2",
              "Intel XeLL",
          };
          auto ll_item_enabled = [&](int idx) -> bool {
            switch (idx) {
              case 0:
                return true;
              case 1:
              case 2:
                return r_sup;
              case 3:
                return al_sup;
              case 4:
                return xl_sup;
              default:
                return false;
            }
          };
          int ll_mode = std::clamp(
              static_cast<int>(bridge->low_latency_mode.load(std::memory_order_relaxed)), 0, 4);
          if (ImGui::BeginCombo("Low Latency", kLowLatencyModes[ll_mode])) {
            for (int i = 0; i < 5; ++i) {
              const bool item_ok = ll_item_enabled(i);
              const bool is_sel = (ll_mode == i);
              ImGui::BeginDisabled(!item_ok);
              if (ImGui::Selectable(kLowLatencyModes[i], is_sel)) {
                ll_mode = i;
                bridge->low_latency_mode.store(static_cast<uint32_t>(i),
                                               std::memory_order_relaxed);
              }
              if (is_sel) {
                ImGui::SetItemDefaultFocus();
              }
              ImGui::EndDisabled();
            }
            ImGui::EndCombo();
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Select low-latency frame pacing technology:\n"
                "- NVIDIA Reflex / Reflex + Boost: NVIDIA GPUs.\n"
                "- AMD Anti-Lag 2: AMD RDNA 1+ GPUs (Adrenalin 24.7.1+; Alt+Shift+L for overlay).\n"
                "- Intel XeLL: Intel Arc / compatible Xe GPUs.");
          }

          const bool selected_supported =
              (ll_mode == 1 || ll_mode == 2) ? r_sup
                                             : (ll_mode == 3 ? al_sup : (ll_mode == 4 ? xl_sup : r_sup));
          const bool fps_limit_enabled =
              (ll_mode == 0 && r_sup) || (ll_mode != 0 && selected_supported);
          ImGui::BeginDisabled(!fps_limit_enabled);
          int ll_fps =
              static_cast<int>(bridge->low_latency_fps_limit.load(std::memory_order_relaxed));
          if (ImGui::SliderInt("Low Latency FPS Limit (0=Unlimited)", &ll_fps, 0, 240)) {
            if (ll_fps > 0 && ll_fps < 30) ll_fps = 30;
            bridge->low_latency_fps_limit.store(static_cast<uint32_t>(ll_fps),
                                                std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "0 = Unlimited; 30..240 caps frame rate via Reflex Sleep, Anti-Lag 2, or XeLL\n"
                "(on AMD Anti-Lag 2 and Intel XeLL, the matching Low Latency option must be selected).");
          }
          ImGui::EndDisabled();

          if (r_sup) {
            bool r_markers = bridge->reflex_markers_enabled.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("Emit PCL Latency Markers", &r_markers)) {
              bridge->reflex_markers_enabled.store(r_markers ? 1u : 0u, std::memory_order_relaxed);
            }
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                  "Emits Simulation/RenderSubmit/Present PCL markers for Reflex telemetry.");
            }
          }

          if (ll_mode == 1 || ll_mode == 2) {
            if (r_sup) {
              const bool r_act = bridge->reflex_active.load(std::memory_order_relaxed) != 0;
              const uint32_t r_be = bridge->reflex_backend.load(std::memory_order_relaxed);
              const uint64_t r_sleeps = bridge->reflex_sleep_count.load(std::memory_order_relaxed);
              const char* be_name = (r_be == 1u) ? "Streamline" : (r_be == 2u ? "NVAPI" : "None");
              if (r_act) {
                ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                                   "NVIDIA Reflex Active (%s) | Sleeps: %llu", be_name,
                                   static_cast<unsigned long long>(r_sleeps));
              } else {
                ImGui::TextDisabled("NVIDIA Reflex Initializing (%s)...", be_name);
              }
              if (bridge->reflex_has_latency_report.load(std::memory_order_relaxed) != 0u) {
                const float tot = bridge->reflex_total_ms.load(std::memory_order_relaxed);
                const float sim = bridge->reflex_sim_ms.load(std::memory_order_relaxed);
                const float sub = bridge->reflex_render_submit_ms.load(std::memory_order_relaxed);
                const float osq = bridge->reflex_os_queue_ms.load(std::memory_order_relaxed);
                const float gact = bridge->reflex_gpu_active_ms.load(std::memory_order_relaxed);
                const float gfrm = bridge->reflex_gpu_frame_ms.load(std::memory_order_relaxed);
                ImGui::TextDisabled(
                    "PC Latency: %.2f ms (Sim %.2f | Sub %.2f | OSQ %.2f | GPU %.2f | Frame %.2f)",
                    tot, sim, sub, osq, gact, gfrm);
              }
            } else {
              ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                                 "NVIDIA Reflex unavailable on this GPU");
            }
          } else if (ll_mode == 3) {
            if (al_sup) {
              const bool al_act = bridge->antilag2_active.load(std::memory_order_relaxed) != 0;
              const uint64_t al_upd = bridge->antilag2_update_count.load(std::memory_order_relaxed);
              const uint64_t al_eof =
                  bridge->antilag2_end_of_frame_count.load(std::memory_order_relaxed);
              if (al_act) {
                ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                                   "AMD Anti-Lag 2 Active | Updates: %llu | EOF: %llu",
                                   static_cast<unsigned long long>(al_upd),
                                   static_cast<unsigned long long>(al_eof));
              } else {
                ImGui::TextDisabled("AMD Anti-Lag 2 Initializing...");
              }
              ImGui::TextDisabled("Tip: Press Alt+Shift+L for Radeon Anti-Lag 2 Latency Monitor");
            } else {
              ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                                 "AMD Anti-Lag 2 unavailable (requires AMD RDNA 1+ & Adrenalin 24.7.1+)");
            }
          } else if (ll_mode == 4) {
            if (xl_sup) {
              const bool xl_act = bridge->xell_active.load(std::memory_order_relaxed) != 0;
              const uint32_t xl_maj = bridge->xell_ver_major.load(std::memory_order_relaxed);
              const uint32_t xl_min = bridge->xell_ver_minor.load(std::memory_order_relaxed);
              const uint32_t xl_pat = bridge->xell_ver_patch.load(std::memory_order_relaxed);
              const uint64_t xl_sleeps = bridge->xell_sleep_count.load(std::memory_order_relaxed);
              if (xl_act) {
                ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                                   "Intel XeLL %u.%u.%u Active | Sleeps: %llu", xl_maj, xl_min,
                                   xl_pat, static_cast<unsigned long long>(xl_sleeps));
              } else {
                ImGui::TextDisabled("Intel XeLL %u.%u.%u Initializing...", xl_maj, xl_min, xl_pat);
              }
              if (bridge->xell_has_latency_report.load(std::memory_order_relaxed) != 0u) {
                const float tot = bridge->xell_total_ms.load(std::memory_order_relaxed);
                const float sim = bridge->xell_sim_ms.load(std::memory_order_relaxed);
                const float sub = bridge->xell_render_submit_ms.load(std::memory_order_relaxed);
                const float pres = bridge->xell_present_ms.load(std::memory_order_relaxed);
                ImGui::TextDisabled("XeLL Latency: %.2f ms (Sim %.2f | Sub %.2f | Pres %.2f)", tot,
                                    sim, sub, pres);
              }
            } else {
              ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                                 "Intel XeLL unavailable (requires Intel Arc / compatible Xe GPU)");
            }
          } else {
            if (r_sup) {
              const uint32_t r_be = bridge->reflex_backend.load(std::memory_order_relaxed);
              const char* be_name = (r_be == 1u) ? "Streamline" : (r_be == 2u ? "NVAPI" : "None");
              ImGui::TextDisabled("Available on this GPU: NVIDIA Reflex (%s)", be_name);
            } else if (al_sup) {
              ImGui::TextDisabled("Available on this GPU: AMD Anti-Lag 2");
            } else if (xl_sup) {
              ImGui::TextDisabled("Available on this GPU: Intel XeLL");
            } else {
              ImGui::TextDisabled("No hardware low-latency backend detected on this GPU/driver");
            }
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Supersampling (SSAA) & GPU Headroom")) {
          ImGui::PushID("ssaa");
          int filter_idx = static_cast<int>(bridge->ssaa_filter.load(std::memory_order_relaxed));
          filter_idx = std::clamp(filter_idx, 0, 3);
          if (ImGui::Combo("Downsample Filter", &filter_idx, kSsaaFilterNames.data(),
                           static_cast<int>(kSsaaFilterNames.size()))) {
            bridge->ssaa_filter.store(static_cast<uint32_t>(filter_idx), std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Micro-Sharpen", bridge->ssaa_sharpness,
                                defs.ssaa_sharpness.load(std::memory_order_relaxed), 0.0f, 1.0f,
                                "%.2f", 0,
                                "Subtle anti-ringed unsharp mask applied inside linear core bounds");

          const bool ssaa_active = bridge->ssaa_active.load(std::memory_order_relaxed) != 0;
          const uint32_t ssaa_af = std::min<uint32_t>(
              bridge->ssaa_active_filter.load(std::memory_order_relaxed), 3u);
          const uint32_t src_w = bridge->ssaa_src_w.load(std::memory_order_relaxed);
          const uint32_t src_h = bridge->ssaa_src_h.load(std::memory_order_relaxed);
          const uint32_t dst_w = bridge->ssaa_dst_w.load(std::memory_order_relaxed);
          const uint32_t dst_h = bridge->ssaa_dst_h.load(std::memory_order_relaxed);
          if (ssaa_active && dst_w > 0 && dst_h > 0) {
            const float ratio = static_cast<float>(src_w) / static_cast<float>(dst_w);
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                               "SSAA Active: %ux%u -> %ux%u (%.2fx) | %s", src_w, src_h, dst_w,
                               dst_h, ratio, kSsaaFilterNames[ssaa_af]);
          } else {
            ImGui::TextDisabled(
                "SSAA Downsampler Idle (%ux%u -> %ux%u; raise Internal Res or enable SSAA in "
                "Launcher)",
                src_w, src_h, dst_w, dst_h);
          }

          ImGui::Spacing();
          const bool timing_valid = bridge->gpu_timing_valid.load(std::memory_order_relaxed) != 0;
          if (timing_valid) {
            const float avg_ms = bridge->gpu_frame_ms_avg.load(std::memory_order_relaxed);
            const float p95_ms = bridge->gpu_frame_ms_p95.load(std::memory_order_relaxed);
            const float headroom = bridge->gpu_headroom_pct.load(std::memory_order_relaxed);
            const uint32_t rec_step = std::min<uint32_t>(
                bridge->ssaa_recommended_step.load(std::memory_order_relaxed), 3u);
            const uint32_t rec_w = bridge->ssaa_recommended_w.load(std::memory_order_relaxed);
            const uint32_t rec_h = bridge->ssaa_recommended_h.load(std::memory_order_relaxed);
            ImVec4 hr_color(0.35f, 1.0f, 0.45f, 1.0f);
            if (headroom < 5.0f) {
              hr_color = ImVec4(1.0f, 0.35f, 0.35f, 1.0f);
            } else if (headroom < 20.0f) {
              hr_color = ImVec4(1.0f, 0.85f, 0.30f, 1.0f);
            }
            ImGui::TextColored(hr_color,
                               "GPU Frame Time: %.2f ms avg | %.2f ms P95 (%.0f%% headroom to 60 "
                               "fps)",
                               avg_ms, p95_ms, headroom);
            ImGui::Text("Recommended SSAA (60 fps target): %s (%ux%u)", kSsaaStepNames[rec_step],
                        rec_w, rec_h);

            static std::string cal_status;
            if (ImGui::Button("Save GPU Calibration for Launcher Auto-SSAA")) {
              bridge->ssaa_calibrated_step.store(rec_step, std::memory_order_relaxed);
              bridge->ssaa_calibrated_gpu_p95_ms.store(p95_ms, std::memory_order_relaxed);
              std::filesystem::path saved_path;
              if (SaveF6Settings(*bridge, &saved_path)) {
                cal_status = "Saved calibration: " + std::string(kSsaaStepNames[rec_step]) +
                             " -> " + saved_path.filename().string();
              } else {
                cal_status = "Failed to save calibration INI.";
              }
            }
            if (!cal_status.empty()) {
              ImGui::TextDisabled("%s", cal_status.c_str());
            }
          } else {
            ImGui::TextDisabled("GPU Headroom: Collecting D3D12 timestamp samples...");
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("SMAA 1x (Morphological AA)", ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("smaa");
          const bool smaa_suppressed_by_upscaler =
              (bridge->upscaler_backend.load(std::memory_order_relaxed) != 0u) ||
              (bridge->rubicon_aa_enabled.load(std::memory_order_relaxed) != 0u);
          if (smaa_suppressed_by_upscaler) {
            ImGui::TextDisabled(
                "Disabled while Upscaling (DLSS / FSR / XeSS / RUBICON-SR) is active.");
          }
          ImGui::BeginDisabled(smaa_suppressed_by_upscaler);
          bool smaa_enabled = bridge->smaa_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable SMAA 1x (Default Pre-HUD AA)", &smaa_enabled)) {
            bridge->smaa_enabled.store(smaa_enabled ? 1u : 0u, std::memory_order_relaxed);
          }
          int preset = static_cast<int>(bridge->smaa_preset.load(std::memory_order_relaxed));
          preset = std::clamp(preset, 0, 3);
          if (ImGui::Combo("Quality Preset", &preset, kSmaaPresetNames.data(),
                           static_cast<int>(kSmaaPresetNames.size()))) {
            bridge->smaa_preset.store(static_cast<uint32_t>(preset), std::memory_order_relaxed);
            if (preset == 0) {
              bridge->smaa_threshold.store(0.15f, std::memory_order_relaxed);
              bridge->smaa_max_search_steps.store(4u, std::memory_order_relaxed);
              bridge->smaa_max_search_steps_diag.store(0u, std::memory_order_relaxed);
              bridge->smaa_corner_rounding.store(100u, std::memory_order_relaxed);
              bridge->smaa_local_contrast.store(2.0f, std::memory_order_relaxed);
            } else if (preset == 1) {
              bridge->smaa_threshold.store(0.10f, std::memory_order_relaxed);
              bridge->smaa_max_search_steps.store(8u, std::memory_order_relaxed);
              bridge->smaa_max_search_steps_diag.store(0u, std::memory_order_relaxed);
              bridge->smaa_corner_rounding.store(100u, std::memory_order_relaxed);
              bridge->smaa_local_contrast.store(2.0f, std::memory_order_relaxed);
            } else if (preset == 2) {
              bridge->smaa_threshold.store(0.08f, std::memory_order_relaxed);
              bridge->smaa_max_search_steps.store(16u, std::memory_order_relaxed);
              bridge->smaa_max_search_steps_diag.store(8u, std::memory_order_relaxed);
              bridge->smaa_corner_rounding.store(25u, std::memory_order_relaxed);
              bridge->smaa_local_contrast.store(2.0f, std::memory_order_relaxed);
            } else {
              bridge->smaa_threshold.store(0.05f, std::memory_order_relaxed);
              bridge->smaa_max_search_steps.store(32u, std::memory_order_relaxed);
              bridge->smaa_max_search_steps_diag.store(16u, std::memory_order_relaxed);
              bridge->smaa_corner_rounding.store(25u, std::memory_order_relaxed);
              bridge->smaa_local_contrast.store(2.0f, std::memory_order_relaxed);
            }
          }
          SliderFloatWithRevert("Edge Threshold", bridge->smaa_threshold,
                                defs.smaa_threshold.load(std::memory_order_relaxed), 0.02f, 0.25f,
                                "%.3f");
          SliderIntWithRevert("Max Search Steps", bridge->smaa_max_search_steps,
                              defs.smaa_max_search_steps.load(std::memory_order_relaxed), 4, 32);
          SliderIntWithRevert("Diagonal Search Steps", bridge->smaa_max_search_steps_diag,
                              defs.smaa_max_search_steps_diag.load(std::memory_order_relaxed), 0,
                              20);
          SliderIntWithRevert("Corner Rounding", bridge->smaa_corner_rounding,
                              defs.smaa_corner_rounding.load(std::memory_order_relaxed), 0, 100,
                              "%d",
                              "0 = sharpest corners, 25 = Ultra default, 100 = corner detection off");
          SliderFloatWithRevert("Local Contrast Adapt.", bridge->smaa_local_contrast,
                                defs.smaa_local_contrast.load(std::memory_order_relaxed), 1.0f,
                                4.0f);
          bool pred_en = bridge->smaa_predication_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Depth Predication (Seam-Safe Log-Z)", &pred_en)) {
            bridge->smaa_predication_enabled.store(pred_en ? 1u : 0u, std::memory_order_relaxed);
          }
          if (pred_en) {
            SliderFloatWithRevert("Pred Threshold", bridge->smaa_pred_threshold,
                                  defs.smaa_pred_threshold.load(std::memory_order_relaxed), 0.002f,
                                  0.05f, "%.3f");
            SliderFloatWithRevert("Pred Scale", bridge->smaa_pred_scale,
                                  defs.smaa_pred_scale.load(std::memory_order_relaxed), 1.0f, 4.0f);
            SliderFloatWithRevert("Pred Strength", bridge->smaa_pred_strength,
                                  defs.smaa_pred_strength.load(std::memory_order_relaxed), 0.0f,
                                  1.0f);
          }
          const bool smaa_applied =
              bridge->smaa_applied_this_frame.load(std::memory_order_relaxed) != 0;
          const uint32_t smaa_w = bridge->smaa_width.load(std::memory_order_relaxed);
          const uint32_t smaa_h = bridge->smaa_height.load(std::memory_order_relaxed);
          const bool smaa_pred =
              bridge->smaa_predication_active.load(std::memory_order_relaxed) != 0;
          if (smaa_applied) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                               "SMAA 1x: Applied (%ux%u | Depth Pred: %s)", smaa_w, smaa_h,
                               smaa_pred ? "On" : "Off");
          } else {
            ImGui::TextDisabled("SMAA 1x: Idle");
          }
          ImGui::EndDisabled();
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("RUBICON-SR (Temporal Upscaler & Native AA)")) {
          ImGui::PushID("rubicon_aa");
          const uint32_t be_now = bridge->upscaler_backend.load(std::memory_order_relaxed);
          bool aa_enabled = (be_now == 1u) ||
                            (be_now == 0u &&
                             bridge->rubicon_aa_enabled.load(std::memory_order_relaxed) != 0u);
          if (ImGui::Checkbox("Enable RUBICON-SR", &aa_enabled)) {
            bridge->rubicon_aa_enabled.store(aa_enabled ? 1u : 0u, std::memory_order_relaxed);
            if (aa_enabled) {
              bridge->upscaler_backend.store(1u, std::memory_order_relaxed);
              const uint32_t cur_m = bridge->upscaler_mode.load(std::memory_order_relaxed);
              bridge->rubicon_sr_mode.store(cur_m == 3u ? 1u : 0u, std::memory_order_relaxed);
              bridge->smaa_enabled.store(0u, std::memory_order_relaxed);
            } else if (be_now == 1u) {
              bridge->upscaler_backend.store(0u, std::memory_order_relaxed);
            }
          }
          static constexpr const char* kSrModes[] = {
              "Auto (Upscale to Display / Native AA)",
              "Native AA (100% Pre-Tonemap HDR)",
              "Upscale to Display",
          };
          int sr_mode = static_cast<int>(bridge->rubicon_sr_mode.load(std::memory_order_relaxed));
          if (sr_mode < 0 || sr_mode > 2) sr_mode = 0;
          if (ImGui::Combo("Mode", &sr_mode, kSrModes, 3)) {
            bridge->rubicon_sr_mode.store(static_cast<uint32_t>(sr_mode),
                                          std::memory_order_relaxed);
            if (bridge->upscaler_backend.load(std::memory_order_relaxed) == 1u) {
              if (sr_mode == 1) {
                bridge->upscaler_mode.store(3u, std::memory_order_relaxed);
              } else if (bridge->upscaler_mode.load(std::memory_order_relaxed) == 3u) {
                bridge->upscaler_mode.store(2u, std::memory_order_relaxed);
              }
            }
          }
          bool dyn_mv = bridge->rubicon_sr_dynamic_mv.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Dynamic Object Motion Vectors (GPU)", &dyn_mv)) {
            bridge->rubicon_sr_dynamic_mv.store(dyn_mv ? 1u : 0u, std::memory_order_relaxed);
          }
          bool jitter_enabled =
              bridge->rubicon_aa_jitter_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Subpixel Camera Jitter (Halton)", &jitter_enabled)) {
            bridge->rubicon_aa_jitter_enabled.store(jitter_enabled ? 1u : 0u,
                                                    std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Temporal Stability", bridge->rubicon_aa_stability,
                                defs.rubicon_aa_stability.load(std::memory_order_relaxed), 0.50f,
                                0.97f);
          SliderFloatWithRevert("Sharpness (RCAS/Deconv)", bridge->rubicon_aa_sharpness,
                                defs.rubicon_aa_sharpness.load(std::memory_order_relaxed), 0.00f,
                                1.00f);
          SliderFloatWithRevert("Variance Clamp Gamma", bridge->rubicon_aa_clamp_gamma,
                                defs.rubicon_aa_clamp_gamma.load(std::memory_order_relaxed), 0.75f,
                                2.50f);
          SliderFloatWithRevert("VFX Reactive Strength", bridge->rubicon_aa_vfx_reactive,
                                defs.rubicon_aa_vfx_reactive.load(std::memory_order_relaxed), 0.00f,
                                2.00f);
          SliderFloatWithRevert("Texture Mip LOD Bias", bridge->rubicon_sr_mip_bias,
                                defs.rubicon_sr_mip_bias.load(std::memory_order_relaxed), -1.00f,
                                0.50f, "%+.2f");
          const bool aa_applied =
              bridge->rubicon_aa_applied_this_frame.load(std::memory_order_relaxed) != 0;
          const bool sr_up =
              bridge->rubicon_sr_upscale_active.load(std::memory_order_relaxed) != 0;
          const uint32_t aa_w = bridge->rubicon_aa_width.load(std::memory_order_relaxed);
          const uint32_t aa_h = bridge->rubicon_aa_height.load(std::memory_order_relaxed);
          const uint32_t out_w = bridge->rubicon_sr_out_width.load(std::memory_order_relaxed);
          const uint32_t out_h = bridge->rubicon_sr_out_height.load(std::memory_order_relaxed);
          const uint32_t aa_phase = bridge->rubicon_aa_jitter_phase.load(std::memory_order_relaxed);
          const uint32_t phase_cnt =
              bridge->rubicon_sr_jitter_phase_count.load(std::memory_order_relaxed);
          const uint32_t dyn_draws = bridge->rubicon_sr_dyn_draws.load(std::memory_order_relaxed);
          const bool aa_pre_vfx =
              bridge->rubicon_aa_has_pre_vfx.load(std::memory_order_relaxed) != 0;
          const bool pre_hud =
              bridge->rubicon_sr_pre_hud_captured.load(std::memory_order_relaxed) != 0;
          const float act_bias =
              bridge->rubicon_sr_active_mip_bias.load(std::memory_order_relaxed);
          if (aa_applied) {
            if (sr_up) {
              ImGui::TextColored(
                  ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                  "RUBICON-SR: Upscale %ux%u -> %ux%u | DynMVs: %u | Phase %u/%u", aa_w, aa_h,
                  out_w, out_h, dyn_draws, aa_phase, phase_cnt);
            } else {
              ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                                 "RUBICON-SR: Native AA %ux%u | DynMVs: %u | Phase %u/%u", aa_w,
                                 aa_h, dyn_draws, aa_phase, phase_cnt);
            }
            ImGui::TextDisabled("MipBias: %+.2f | PreVFX: %s | PreHUD: %s", act_bias,
                                aa_pre_vfx ? "Yes" : "No", pre_hud ? "Yes" : "No");
          } else {
            ImGui::TextDisabled("RUBICON-SR: Idle");
          }
          ImGui::PopID();
        }
        ImGui::EndTabItem();
      }

      // ==================== LIGHTING & AO ====================
      if (ImGui::BeginTabItem("Lighting & AO")) {
        if (ImGui::CollapsingHeader("Native Scene Fill & Point Lights (Guest Shader)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("native_scene_lights");
          const bool fill_valid =
              bridge->native_fill_light_valid.load(std::memory_order_relaxed) != 0u;
          if (fill_valid) {
            const float fdx = bridge->native_fill_dir_x.load(std::memory_order_relaxed);
            const float fdy = bridge->native_fill_dir_y.load(std::memory_order_relaxed);
            const float fdz = bridge->native_fill_dir_z.load(std::memory_order_relaxed);
            const float fcr = bridge->native_fill_color_r.load(std::memory_order_relaxed);
            const float fcg = bridge->native_fill_color_g.load(std::memory_order_relaxed);
            const float fcb = bridge->native_fill_color_b.load(std::memory_order_relaxed);
            ImGui::ColorButton("##native_fill_swatch",
                               ImVec4(std::clamp(fcr, 0.0f, 1.0f), std::clamp(fcg, 0.0f, 1.0f),
                                      std::clamp(fcb, 0.0f, 1.0f), 1.0f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(16.0f, 16.0f));
            ImGui::SameLine();
            ImGui::Text("Directional Fill (PS c65/c68): RGB (%.2f, %.2f, %.2f)  Dir (%.2f, %.2f, %.2f)",
                        fcr, fcg, fcb, fdx, fdy, fdz);
          } else {
            ImGui::TextDisabled("Directional Fill (PS c65/c68): Not active on current frame");
          }

          bool dis_fill =
              bridge->disable_native_fill_light.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Native Fill Light (PS c68)", &dis_fill)) {
            bridge->disable_native_fill_light.store(dis_fill ? 1u : 0u,
                                                    std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Zeroes the unshadowed opposite-direction directional fill light (PS c68) in guest "
              "pixel shaders so RT shadows and GI control shadow-side illumination cleanly.");

          ImGui::BeginDisabled(dis_fill);
          SliderFloatWithRevert("Native Fill Light Scale", bridge->native_fill_light_scale,
                                defs.native_fill_light_scale.load(std::memory_order_relaxed), 0.0f,
                                2.0f);
          ImGui::EndDisabled();

          bool dis_nat_pt =
              bridge->disable_native_point_lights.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Native Point Lights in Shader (PS b128..b135)",
                              &dis_nat_pt)) {
            bridge->disable_native_point_lights.store(dis_nat_pt ? 1u : 0u,
                                                      std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Masks out the game's built-in unshadowed pixel-shader point lights (PS b128..b135 / "
              "c2..c13) so you can inspect or replace them with Forward+ lights.");

          bool show_globes =
              bridge->show_pointlight_globes.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Show 3D Green Wireframe Pointlight Globes in Game", &show_globes)) {
            bridge->show_pointlight_globes.store(show_globes ? 1u : 0u,
                                                 std::memory_order_relaxed);
            ui_.ShowOverlay("acfa_pointlight_globes", show_globes);
          }
          ImGui::SetItemTooltip(
              "Displays 3D projected green wireframe globes in Z-space for all custom and native "
              "scene pointlights even while flying with the editor closed.");

          rex::gpu::AcfaPointLightSnapshot nat_snap{};
          if (bridge->TryReadNativePointLights(nat_snap) && nat_snap.light_count > 0u) {
            ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.65f, 1.0f),
                               "Native Scene Point Lights Harvested: %u%s", nat_snap.light_count,
                               dis_nat_pt ? " (DISABLED in shader)" : "");
          } else if (show_globes ||
                     bridge->fplus_capture_native_lights.load(std::memory_order_relaxed) != 0u) {
            ImGui::TextDisabled("Native Scene Point Lights Harvested: 0 in current view");
          } else {
            ImGui::TextDisabled(
                "Enable 3D Globes or open Pointlight Editor to visualize native scene point lights.");
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Forward+ Dynamic Point Lights",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("fplus_lights");
          bool fplus_on = bridge->fplus_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Forward+ 16x16 Point Lights", &fplus_on)) {
            bridge->fplus_enabled.store(fplus_on ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::Button("Create Pointlight")) {
            ui_.ShowOverlay("acfa_debug", false);
            ui_.ShowOverlay("acfa_pointlight_editor", true);
          }
          ImGui::SetItemTooltip(
              "Enter interactive 3D placement mode: click to place, scroll to move in Z space, "
              "adjust intensity/falloff/color/volfog, and save for this map.");

          bool added_pl_on =
              bridge->added_dynamic_pointlights_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Added Dynamic Pointlights (Saved Map Lights)", &added_pl_on)) {
            bridge->added_dynamic_pointlights_enabled.store(added_pl_on ? 1u : 0u,
                                                            std::memory_order_relaxed);
          }
          bool cap_native =
              bridge->fplus_capture_native_lights.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Capture Native Engine Point Lights (Experimental)", &cap_native)) {
            bridge->fplus_capture_native_lights.store(cap_native ? 1u : 0u,
                                                      std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Diffuse Gain", bridge->fplus_diffuse_gain,
                                defs.fplus_diffuse_gain.load(std::memory_order_relaxed), 0.0f,
                                3.0f);
          SliderFloatWithRevert("GGX Specular Gain", bridge->fplus_spec_gain,
                                defs.fplus_spec_gain.load(std::memory_order_relaxed), 0.0f, 3.0f);
          SliderFloatWithRevert("Falloff Smoothness", bridge->fplus_falloff_smooth,
                                defs.fplus_falloff_smooth.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("VolFog Scatter Gain", bridge->fplus_volfog_gain,
                                defs.fplus_volfog_gain.load(std::memory_order_relaxed), 0.0f, 4.0f);
          int fp_dbg = static_cast<int>(
              std::min(bridge->fplus_debug_mode.load(std::memory_order_relaxed), 2u));
          const char* fp_dbg_items[] = {"Off", "16x16 Tile Light Heatmap", "Forward+ Only"};
          if (ImGui::Combo("Forward+ Debug View", &fp_dbg, fp_dbg_items, 3)) {
            bridge->fplus_debug_mode.store(static_cast<uint32_t>(fp_dbg),
                                           std::memory_order_relaxed);
          }

          {
            const uint32_t cur_spp = bridge->fplus_shadow_samples.load(std::memory_order_relaxed);
            int sh_q = (cur_spp <= 1u) ? 0 : ((cur_spp <= 2u) ? 1 : 2);
            const char* sh_q_items[] = {"Fast (1 Ray/px)", "Balanced (2 Rays/px)",
                                        "Ultra (4 Rays/px)"};
            if (ImGui::Combo("Local Pointlight Shadow Quality", &sh_q, sh_q_items, 3)) {
              const uint32_t spp_vals[3] = {1u, 2u, 4u};
              bridge->fplus_shadow_samples.store(spp_vals[sh_q], std::memory_order_relaxed);
            }
            bool sh_blur = bridge->fplus_shadow_blur_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Local Shadow Soft Penumbra Filter", &sh_blur)) {
              bridge->fplus_shadow_blur_enabled.store(sh_blur ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SameLine();
            bool sh_vf = bridge->fplus_shadow_volfog.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Shadowed VolFog Shafts", &sh_vf)) {
              bridge->fplus_shadow_volfog.store(sh_vf ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SetItemTooltip(
                "Traces DXR 1.1 local pointlight shadows inside Froxel volumetric fog for real "
                "shadowed light beams around pillars and NEXTs.");
          }

          auto& pl_mgr = AcfaPointLightManager::Get();
          const std::string map_name = pl_mgr.GetActiveMapName();
          const std::string map_id = pl_mgr.GetActiveMapId();
          const size_t pl_count = pl_mgr.GetLightCount();
          ImGui::Text("Map: %s (%s)  |  Custom Lights: %zu%s", map_name.c_str(), map_id.c_str(),
                      pl_count, pl_mgr.IsDirty() ? " *" : "");
          if (ImGui::Button("Save Map Pointlights")) {
            std::filesystem::path saved_p;
            if (pl_mgr.SaveActiveMap(&saved_p)) {
              status_ok_ = true;
              status_msg_ = "Saved " + std::to_string(pl_count) + " pointlights -> " +
                            saved_p.filename().generic_string();
            } else {
              status_ok_ = false;
              status_msg_ = "Failed to save map pointlights";
            }
          }
          ImGui::SameLine();
          if (ImGui::Button("Reload Map Lights")) {
            std::filesystem::path rel_p;
            pl_mgr.ReloadActiveMap(bridge, &rel_p);
            status_ok_ = true;
            status_msg_ = "Reloaded pointlights for " + map_name;
          }
          ImGui::SameLine();
          if (ImGui::Button("Edit / Move Lights")) {
            ui_.ShowOverlay("acfa_debug", false);
            ui_.ShowOverlay("acfa_pointlight_editor", true);
          }

          const uint32_t act_tot = bridge->fplus_active_lights.load(std::memory_order_relaxed);
          const uint32_t act_cus =
              bridge->fplus_custom_lights_active.load(std::memory_order_relaxed);
          const uint32_t act_nat =
              bridge->fplus_native_lights_active.load(std::memory_order_relaxed);
          const uint32_t act_sh =
              bridge->fplus_shadow_lights_active.load(std::memory_order_relaxed);
          const uint32_t tx = bridge->fplus_tiles_x.load(std::memory_order_relaxed);
          const uint32_t ty = bridge->fplus_tiles_y.load(std::memory_order_relaxed);
          if (act_tot > 0u) {
            ImGui::TextColored(
                ImVec4(0.35f, 1.0f, 0.55f, 1.0f),
                "Forward+ Active: %u lights (%u custom, %u native, %u shadowed) | Grid %ux%u",
                act_tot, act_cus, act_nat, act_sh, tx, ty);
          } else {
            ImGui::TextDisabled("Forward+: Standby (0 active lights)");
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Real-Space Observatory Skybox (ICRS J2000 / Galactic)")) {
          ImGui::PushID("space_sky");
          bool ss_on = bridge->space_sky_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Enable Real-Space Skybox (B7 Observatory)", &ss_on)) {
            bridge->space_sky_enabled.store(ss_on ? 1u : 0u, std::memory_order_relaxed);
            if (ss_on) {
              AcfaSpaceSkyManager::Get().EnsureLoaded(bridge);
            }
          }
          ImGui::SetItemTooltip(
              "Replaces empty deep-space sky pixels (e.g. B7 orbital void) with exact ICRS J2000 "
              "<-> Galactic coordinates, ESO eso0932a Milky Way (CC BY 4.0), NASA/STScI/ESO "
              "deep-sky photography, and 9,096 real Yale BSC5 stars.");
          if (ss_on) {
            AcfaSpaceSkyManager::Get().EnsureLoaded(bridge);
          }
          bool ss_rep = bridge->space_sky_replace_vanilla.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Replace Vanilla Skybox Dome (Outdoor Maps)", &ss_rep)) {
            bridge->space_sky_replace_vanilla.store(ss_rep ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Not needed on B7 (which has no skybox dome). Enable on outdoor missions to skip "
              "the vanilla sky dome and view real space anywhere.");

          int ss_preset = static_cast<int>(
              std::min(bridge->space_sky_preset.load(std::memory_order_relaxed), 6u));
          const char* ss_presets[] = {
              "0: Galactic Core Observatory (B7 Default)",
              "1: Earth Orbit — Live Real-Time UTC Sidereal",
              "2: Andromeda (M31) & Perseus Arm",
              "3: Orion Spur — 3D Parallax (200 pc)",
              "4: Magellanic Southern Sky (LMC & Carina)",
              "5: Galactic Halo (+2,500 pc Above Disk)",
              "6: Custom Astronomical Coordinates",
          };
          if (ImGui::Combo("Astronomical Viewpoint", &ss_preset, ss_presets, 7)) {
            bridge->space_sky_preset.store(static_cast<uint32_t>(ss_preset),
                                           std::memory_order_relaxed);
          }

          if (ss_preset == 1 || ss_preset == 6) {
            SliderFloatWithRevert("Observer Latitude (deg)", bridge->space_sky_obs_lat_deg,
                                  defs.space_sky_obs_lat_deg.load(std::memory_order_relaxed),
                                  -89.9f, 89.9f, "%.2f deg");
            SliderFloatWithRevert("Observer Longitude (deg)", bridge->space_sky_obs_lon_deg,
                                  defs.space_sky_obs_lon_deg.load(std::memory_order_relaxed),
                                  -180.0f, 180.0f, "%.2f deg");
            if (ss_preset == 6) {
              bool live_utc = bridge->space_sky_use_live_utc.load(std::memory_order_relaxed) != 0u;
              if (ImGui::Checkbox("Use Live System UTC Clock (GMST -> LST)", &live_utc)) {
                bridge->space_sky_use_live_utc.store(live_utc ? 1u : 0u, std::memory_order_relaxed);
              }
              bool use_3d =
                  bridge->space_sky_use_3d_parallax.load(std::memory_order_relaxed) != 0u;
              if (ImGui::Checkbox("Enable 3D Galactic Parsec Parallax", &use_3d)) {
                bridge->space_sky_use_3d_parallax.store(use_3d ? 1u : 0u,
                                                        std::memory_order_relaxed);
              }
              if (use_3d) {
                SliderFloatWithRevert("Observer ICRS X (pc)", bridge->space_sky_obs_pc_x,
                                      defs.space_sky_obs_pc_x.load(std::memory_order_relaxed),
                                      -3000.0f, 3000.0f, "%.1f pc");
                SliderFloatWithRevert("Observer ICRS Y (pc)", bridge->space_sky_obs_pc_y,
                                      defs.space_sky_obs_pc_y.load(std::memory_order_relaxed),
                                      -3000.0f, 3000.0f, "%.1f pc");
                SliderFloatWithRevert("Observer ICRS Z (pc)", bridge->space_sky_obs_pc_z,
                                      defs.space_sky_obs_pc_z.load(std::memory_order_relaxed),
                                      -3000.0f, 3000.0f, "%.1f pc");
              }
            }
          }

          SliderFloatWithRevert("Orbital Rotation Rate (deg/s)", bridge->space_sky_time_scale,
                                defs.space_sky_time_scale.load(std::memory_order_relaxed), -10.0f,
                                10.0f, "%.3f deg/s", 0,
                                "0 = locked sidereal sky; positive/negative drifts slowly.");
          ImGui::Separator();
          ImGui::TextDisabled("Map World Alignment & Photometry:");
          SliderFloatWithRevert("World Yaw (deg)", bridge->space_sky_world_yaw_deg,
                                defs.space_sky_world_yaw_deg.load(std::memory_order_relaxed),
                                -180.0f, 180.0f, "%.1f deg");
          SliderFloatWithRevert("World Pitch (deg)", bridge->space_sky_world_pitch_deg,
                                defs.space_sky_world_pitch_deg.load(std::memory_order_relaxed),
                                -90.0f, 90.0f, "%.1f deg");
          SliderFloatWithRevert("World Roll (deg)", bridge->space_sky_world_roll_deg,
                                defs.space_sky_world_roll_deg.load(std::memory_order_relaxed),
                                -180.0f, 180.0f, "%.1f deg");
          SliderFloatWithRevert("HDR Exposure", bridge->space_sky_exposure,
                                defs.space_sky_exposure.load(std::memory_order_relaxed), 0.0f, 4.0f);
          SliderFloatWithRevert("Milky Way Gain (ESO)", bridge->space_sky_milkyway_gain,
                                defs.space_sky_milkyway_gain.load(std::memory_order_relaxed), 0.0f,
                                4.0f);
          SliderFloatWithRevert("Deep-Sky Photos Gain", bridge->space_sky_dso_gain,
                                defs.space_sky_dso_gain.load(std::memory_order_relaxed), 0.0f, 4.0f);
          SliderFloatWithRevert("DSO Angular Scale", bridge->space_sky_dso_scale,
                                defs.space_sky_dso_scale.load(std::memory_order_relaxed), 0.5f,
                                3.0f, "%.2fx", 0, "1.00x = mathematically true sky angular diameter");
          SliderFloatWithRevert("Starfield Flux Gain (BSC5)", bridge->space_sky_star_gain,
                                defs.space_sky_star_gain.load(std::memory_order_relaxed), 0.0f,
                                5.0f);
          SliderFloatWithRevert("Star PSF Size", bridge->space_sky_star_size,
                                defs.space_sky_star_size.load(std::memory_order_relaxed), 0.5f,
                                2.5f);
          SliderFloatWithRevert("Magnitude Limit (V)", bridge->space_sky_mag_limit,
                                defs.space_sky_mag_limit.load(std::memory_order_relaxed), 2.0f,
                                7.5f, "%.2f mag", 0, "6.50 = dark-site naked eye limit");
          SliderFloatWithRevert("Color Saturation", bridge->space_sky_saturation,
                                defs.space_sky_saturation.load(std::memory_order_relaxed), 0.0f,
                                2.0f);
          SliderFloatWithRevert("Deep-Space Contrast", bridge->space_sky_contrast,
                                defs.space_sky_contrast.load(std::memory_order_relaxed), 0.5f, 2.0f,
                                "%.2f", 0,
                                "1.00 = linear calibrated; >1 deepens dark dust rifts & core punch.");

          ImGui::Separator();
          ImGui::TextDisabled("Window Glass, Reflections & Optics (SSR / RT / DoF):");
          SliderFloatWithRevert("Reflection Blend (SSR / RT)", bridge->space_sky_refl_blend,
                                defs.space_sky_refl_blend.load(std::memory_order_relaxed), 0.0f,
                                2.0f, "%.2fx", 0,
                                "Blends live SSR or DXR RT window reflections directly over deep "
                                "space (0 = clear space, 1 = physical glass, 2 = strong mirror).");
          SliderFloatWithRevert("Glass Fresnel Curve", bridge->space_sky_glass_fresnel,
                                defs.space_sky_glass_fresnel.load(std::memory_order_relaxed), 0.0f,
                                1.5f, "%.2f", 0,
                                "Physical Schlick Fresnel: clearer straight-on, stronger reflections "
                                "at grazing angles (0 = uniform across angle).");
          SliderFloatWithRevert("Glass Clarity / Transmission",
                                bridge->space_sky_glass_transmission,
                                defs.space_sky_glass_transmission.load(std::memory_order_relaxed),
                                0.0f, 1.0f, "%.2f", 0,
                                "0 = opaque original window, 1 = crystal-clear space viewport.");
          SliderFloatWithRevert("Glass Surface / Grime", bridge->space_sky_glass_preserve,
                                defs.space_sky_glass_preserve.load(std::memory_order_relaxed), 0.0f,
                                2.0f, "%.2f", 0,
                                "Preserves physical window surface body/grime and open-sky "
                                "translucent glow.");
          SliderFloatWithRevert("Glass Tint (Cool <-> Warm)", bridge->space_sky_glass_tint,
                                defs.space_sky_glass_tint.load(std::memory_order_relaxed), -1.0f,
                                1.0f, "%.2f", 0,
                                "Subtle armored glass tint: negative = cool cyan, positive = warm "
                                "gold visor.");
          SliderFloatWithRevert("Optical Blur / DoF Match", bridge->space_sky_blur,
                                defs.space_sky_blur.load(std::memory_order_relaxed), 0.0f, 1.0f,
                                "%.2f", 0,
                                "Cinematic lens defocus: softens Milky Way & DSO mipmaps and turns "
                                "stars into soft circular bokeh discs.");
          bool ss_dof_auto = bridge->space_sky_dof_auto.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Auto-Match Scene Depth of Field", &ss_dof_auto)) {
            bridge->space_sky_dof_auto.store(ss_dof_auto ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Automatically adds extra optical defocus matching AC:FA's live far-field DoF.");
          SliderFloatWithRevert("3D Depth Parallax", bridge->space_sky_parallax,
                                defs.space_sky_parallax.load(std::memory_order_relaxed), 0.0f, 2.0f,
                                "%.2fx", 0,
                                "Real BSC5-distance-weighted multi-layer star/DSO/Milky-Way "
                                "parallax + armored-glass refraction as your NEXT moves (0 = exact "
                                "static infinity).");
          SliderFloatWithRevert("Star Scintillation / Twinkle", bridge->space_sky_twinkle,
                                defs.space_sky_twinkle.load(std::memory_order_relaxed), 0.0f, 1.0f,
                                "%.2f", 0,
                                "Subtle per-star optical scintillation shimmer (0 = vacuum still).");
          SliderFloatWithRevert("Nadir Horizon Fade", bridge->space_sky_horizon_fade,
                                defs.space_sky_horizon_fade.load(std::memory_order_relaxed), 0.0f,
                                1.0f);

          bool ss_spikes =
              bridge->space_sky_diffraction_spikes.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Optical Diffraction Spikes (V < 1.35)", &ss_spikes)) {
            bridge->space_sky_diffraction_spikes.store(ss_spikes ? 1u : 0u,
                                                       std::memory_order_relaxed);
          }
          ImGui::SameLine();
          bool ss_grid = bridge->space_sky_coord_grid.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("ICRS + Galactic Grid", &ss_grid)) {
            bridge->space_sky_coord_grid.store(ss_grid ? 1u : 0u, std::memory_order_relaxed);
          }

          if (ImGui::SmallButton("Reload Space Assets")) {
            AcfaSpaceSkyManager::Get().ReloadAssets(bridge);
          }
          const bool ss_active =
              bridge->space_sky_active_this_frame.load(std::memory_order_relaxed) != 0u;
          const uint32_t ss_stars =
              bridge->space_sky_star_count.load(std::memory_order_relaxed);
          const uint32_t ss_dsos = bridge->space_sky_dso_count.load(std::memory_order_relaxed);
          const bool ss_mw = bridge->space_sky_mw_ready.load(std::memory_order_relaxed) != 0u;
          ImGui::SameLine();
          if (ss_active) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                               "Active | MW:%s | Stars:%u | DSOs:%u", ss_mw ? "ESO" : "Analytic",
                               ss_stars, ss_dsos);
          } else {
            ImGui::TextDisabled("%s", AcfaSpaceSkyManager::Get().GetStatusText().c_str());
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Ambient Occlusion (GTAO / DXR 1.1 RTAO)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("gtao");
          bool gtao_enabled = bridge->gtao_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Ambient Occlusion", &gtao_enabled)) {
            bridge->gtao_enabled.store(gtao_enabled ? 1u : 0u, std::memory_order_relaxed);
            if (!gtao_enabled && bridge->gi_backend_mode.load(std::memory_order_relaxed) == 0u) {
              bridge->gi_enabled.store(0u, std::memory_order_relaxed);
            }
          }
          const bool dxr_ok = bridge->dxr_supported.load(std::memory_order_relaxed) != 0u;
          int ao_mode = static_cast<int>(
              std::min(bridge->ao_backend_mode.load(std::memory_order_relaxed), 1u));
          const char* ao_mode_items[] = {
              "Bitmask GTAO (Screen-Space)",
              "Ray Traced AO (DXR 1.1 Inline - AC:FA Dual-Band)",
          };
          if (ImGui::Combo("AO Backend", &ao_mode, ao_mode_items, 2)) {
            bridge->ao_backend_mode.store(static_cast<uint32_t>(ao_mode),
                                          std::memory_order_relaxed);
          }
          if (ao_mode == 1 && !dxr_ok) {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.25f, 1.0f),
                               "DXR 1.1 unsupported on this GPU — falling back to Bitmask GTAO.");
          }

          SliderFloatWithRevert("Strength", bridge->gtao_strength,
                                defs.gtao_strength.load(std::memory_order_relaxed), 0.0f, 2.0f);
          SliderFloatWithRevert("Power", bridge->gtao_power,
                                defs.gtao_power.load(std::memory_order_relaxed), 0.5f, 3.0f);
          SliderFloatWithRevert("Multi-Bounce", bridge->gtao_multi_bounce,
                                defs.gtao_multi_bounce.load(std::memory_order_relaxed), 0.0f, 1.0f);
          SliderFloatWithRevert("Emissive Protect", bridge->gtao_emissive_protect,
                                defs.gtao_emissive_protect.load(std::memory_order_relaxed), 0.05f,
                                2.0f);

          if (ao_mode == 1) {
            int spp_val = static_cast<int>(bridge->rtao_samples.load(std::memory_order_relaxed));
            int spp_idx = (spp_val <= 2) ? 0 : ((spp_val <= 4) ? 1 : 2);
            const char* spp_items[] = {
                "2 Rays/px (Fast: 1 Near + 1 Macro)",
                "4 Rays/px (Balanced: 2 Near + 2 Macro)",
                "8 Rays/px (Ultra: 4 Near + 4 Macro)",
            };
            if (ImGui::Combo("RTAO Samples", &spp_idx, spp_items, 3)) {
              const uint32_t mapped[3] = {2u, 4u, 8u};
              bridge->rtao_samples.store(mapped[spp_idx], std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Near / Mech Radius (m)", bridge->rtao_near_radius,
                                  defs.rtao_near_radius.load(std::memory_order_relaxed), 0.5f,
                                  20.0f, "%.1f m");
            SliderFloatWithRevert("Macro / AF Radius (m)", bridge->rtao_macro_radius,
                                  defs.rtao_macro_radius.load(std::memory_order_relaxed), 6.0f,
                                  150.0f, "%.1f m");
            SliderFloatWithRevert("Macro Weight", bridge->rtao_macro_weight,
                                  defs.rtao_macro_weight.load(std::memory_order_relaxed), 0.0f,
                                  1.0f);
            SliderFloatWithRevert("Max Distance (m)", bridge->rtao_max_dist,
                                  defs.rtao_max_dist.load(std::memory_order_relaxed), 300.0f,
                                  15000.0f, "%.0f m");
            SliderFloatWithRevert("Falloff Power", bridge->rtao_falloff_power,
                                  defs.rtao_falloff_power.load(std::memory_order_relaxed), 0.5f,
                                  4.0f);
            SliderFloatWithRevert("Temporal Alpha", bridge->rtao_temporal_alpha,
                                  defs.rtao_temporal_alpha.load(std::memory_order_relaxed), 0.04f,
                                  0.50f);
            SliderFloatWithRevert("Normal Bias (m)", bridge->rtao_bias_normal,
                                  defs.rtao_bias_normal.load(std::memory_order_relaxed), 0.01f,
                                  0.35f, "%.3f m");
            SliderFloatWithRevert("Dist Bias Scale", bridge->rtao_bias_dist_scale,
                                  defs.rtao_bias_dist_scale.load(std::memory_order_relaxed), 0.0f,
                                  0.008f, "%.4f");
            bool rtao_half = bridge->rtao_half_res.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("Half-Res RTAO (4K / Perf Mode)", &rtao_half)) {
              bridge->rtao_half_res.store(rtao_half ? 1u : 0u, std::memory_order_relaxed);
            }
          } else {
            SliderFloatWithRevert("Radius (m)", bridge->gtao_radius,
                                  defs.gtao_radius.load(std::memory_order_relaxed), 0.3f, 8.0f);
            SliderFloatWithRevert("Dist Scale", bridge->gtao_distance_scale,
                                  defs.gtao_distance_scale.load(std::memory_order_relaxed), 0.0f,
                                  0.10f, "%.3f");
            SliderFloatWithRevert("Thickness", bridge->gtao_thickness,
                                  defs.gtao_thickness.load(std::memory_order_relaxed), 0.1f, 1.0f);
            SliderIntWithRevert("Slices", bridge->gtao_slices,
                                defs.gtao_slices.load(std::memory_order_relaxed), 1, 3);
            SliderIntWithRevert("Steps", bridge->gtao_steps,
                                defs.gtao_steps.load(std::memory_order_relaxed), 4, 8);
            bool gtao_half_res = bridge->gtao_half_res.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("Half-Res GTAO (Bilateral Upsample)", &gtao_half_res)) {
              bridge->gtao_half_res.store(gtao_half_res ? 1u : 0u, std::memory_order_relaxed);
            }
          }

          const bool gtao_applied =
              bridge->gtao_applied_this_frame.load(std::memory_order_relaxed) != 0;
          const bool rtao_active =
              bridge->rtao_active_this_frame.load(std::memory_order_relaxed) != 0;
          const bool rtao_shared =
              bridge->rtao_tlas_shared_this_frame.load(std::memory_order_relaxed) != 0;
          const uint32_t gtao_w = bridge->gtao_width.load(std::memory_order_relaxed);
          const uint32_t gtao_h = bridge->gtao_height.load(std::memory_order_relaxed);
          if (rtao_active) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.55f, 1.0f),
                               "DXR 1.1 RTAO: Active (%ux%u, %u spp, TLAS %s)", gtao_w, gtao_h,
                               bridge->rtao_samples.load(std::memory_order_relaxed),
                               rtao_shared ? "Shared" : "Standalone");
          } else if (gtao_applied) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f), "Bitmask GTAO: Applied (%ux%u)",
                               gtao_w, gtao_h);
          } else {
            ImGui::TextDisabled("AO: Idle");
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Reflections (Solid Surfaces: SSR & DXR RTR)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("reflections_section");
          ImGui::TextDisabled(
              "Ocean water planar reflections, wave distortion & Fresnel moved to the Water tab.");
          int refl_mode = static_cast<int>(
              std::min(bridge->refl_backend_mode.load(std::memory_order_relaxed), 2u));
          const char* refl_mode_items[] = {
              "Off",
              "Stochastic Hi-Z SSR (Raster)",
              "DXR 1.1 Inline RT Reflections (360 EnvOct + GI)",
          };
          if (ImGui::Combo("Reflection Backend", &refl_mode, refl_mode_items, 3)) {
            bridge->refl_backend_mode.store(static_cast<uint32_t>(refl_mode),
                                            std::memory_order_relaxed);
          }
          if (refl_mode == 2 && bridge->dxr_supported.load(std::memory_order_relaxed) == 0u) {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.25f, 1.0f),
                               "DXR 1.1 unsupported on this GPU — falling back to Stochastic SSR.");
          }
          if (refl_mode > 0) {
            SliderFloatWithRevert("Strength", bridge->refl_strength,
                                  defs.refl_strength.load(std::memory_order_relaxed), 0.0f, 2.5f);
            SliderFloatWithRevert("Max Roughness", bridge->refl_max_roughness,
                                  defs.refl_max_roughness.load(std::memory_order_relaxed), 0.10f,
                                  0.90f);
            SliderFloatWithRevert("Fresnel Boost", bridge->refl_fresnel_boost,
                                  defs.refl_fresnel_boost.load(std::memory_order_relaxed), 0.10f,
                                  3.0f);
            SliderFloatWithRevert("HDR Firefly Cap", bridge->refl_max_brightness,
                                  defs.refl_max_brightness.load(std::memory_order_relaxed), 0.25f,
                                  12.0f, "%.2f");
            SliderFloatWithRevert("Max Distance (m)", bridge->refl_max_dist,
                                  defs.refl_max_dist.load(std::memory_order_relaxed), 50.0f,
                                  5000.0f, "%.0f m");
            SliderFloatWithRevert("SSR Thickness (m)", bridge->refl_thickness,
                                  defs.refl_thickness.load(std::memory_order_relaxed), 0.10f,
                                  3.0f, "%.2f m");
            SliderIntWithRevert("Hi-Z Steps", bridge->refl_steps,
                                defs.refl_steps.load(std::memory_order_relaxed), 16, 96);
            int rays_val = static_cast<int>(
                std::clamp(bridge->refl_rays.load(std::memory_order_relaxed), 1u, 2u));
            int rays_idx = (rays_val <= 1) ? 0 : 1;
            const char* rays_items[] = {"1 Ray/px (Fast)", "2 Rays/px (Smooth Rough)"};
            if (ImGui::Combo("GGX VNDF Rays", &rays_idx, rays_items, 2)) {
              bridge->refl_rays.store(rays_idx == 0 ? 1u : 2u, std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Temporal Alpha", bridge->refl_temporal_alpha,
                                  defs.refl_temporal_alpha.load(std::memory_order_relaxed), 0.04f,
                                  0.40f);
            bool refl_half = bridge->refl_half_res.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Half-Res Reflections (Bilateral Upsample)", &refl_half)) {
              bridge->refl_half_res.store(refl_half ? 1u : 0u, std::memory_order_relaxed);
            }
          }
          const bool refl_active =
              bridge->refl_active_this_frame.load(std::memory_order_relaxed) != 0u;
          const uint32_t rw = bridge->refl_width.load(std::memory_order_relaxed);
          const uint32_t rh = bridge->refl_height.load(std::memory_order_relaxed);
          if (refl_active) {
            const uint32_t alb_ready =
                bridge->rtr_albedo_slices_ready.load(std::memory_order_relaxed);
            const uint32_t alb_total =
                bridge->rtr_albedo_slices_total.load(std::memory_order_relaxed);
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 1.0f, 1.0f),
                               "Reflections: Active (%ux%u, %s | RT Albedo Slices: %u/%u)", rw, rh,
                               refl_mode == 2 ? "DXR RTR" : "Stochastic Hi-Z SSR", alb_ready,
                               alb_total);
          } else {
            ImGui::TextDisabled("Reflections: Idle");
          }
          if (refl_mode == 2) {
            static const char* kRtrDbgNames[] = {
                "Normal (Tier 1 + 3D Textured Tier 2)",
                "Calibrate: Force Tier 2 Everywhere",
                "Debug: Tier 2 World Normal",
                "Debug: Tier 2 Textured Albedo",
                "Debug: Tier Split (Grn=T1, Cyn=T2Tex, Yel=T2Fb, Blu=Sky)"};
            int rtr_dbg = static_cast<int>(
                std::min<uint32_t>(bridge->rtr_debug_mode.load(std::memory_order_relaxed), 4u));
            if (ImGui::Combo("RTR Calibration View", &rtr_dbg, kRtrDbgNames, 5)) {
              bridge->rtr_debug_mode.store(static_cast<uint32_t>(rtr_dbg),
                                           std::memory_order_relaxed);
            }
            ImGui::SetItemTooltip(
                "Compare Phase B off-screen 3D textured+lit Tier 2 shading directly against Tier 1.");
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("GGX BRDF (Direct + Env + Diffuse)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("ggx_section");
          bool ggx_enabled = bridge->ggx_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable GGX BRDF", &ggx_enabled)) {
            bridge->ggx_enabled.store(ggx_enabled ? 1u : 0u, std::memory_order_relaxed);
          }
          const uint32_t ggx_shaders =
              bridge->ggx_shaders_patched.load(std::memory_order_relaxed);
          const uint32_t ggx_env_shaders =
              bridge->ggx_env_shaders_patched.load(std::memory_order_relaxed);
          const uint32_t ggx_lobes = bridge->ggx_lobes_patched.load(std::memory_order_relaxed);
          const uint32_t ggx_diff_lobes =
              bridge->ggx_diffuse_lobes_patched.load(std::memory_order_relaxed);
          ImGui::TextDisabled("Patched Shaders: %u (Env: %u) | Spec Lobes: %u | Diff Lobes: %u",
                              ggx_shaders, ggx_env_shaders, ggx_lobes, ggx_diff_lobes);

          SliderFloatWithRevert("Strength", bridge->ggx_strength,
                                defs.ggx_strength.load(std::memory_order_relaxed), 0.0f, 1.0f);
          SliderFloatWithRevert("Energy Match", bridge->ggx_energy_match,
                                defs.ggx_energy_match.load(std::memory_order_relaxed), 0.0f, 1.0f);
          SliderFloatWithRevert("Lobe Width", bridge->ggx_width,
                                defs.ggx_width.load(std::memory_order_relaxed), 0.25f, 4.0f);
          SliderFloatWithRevert("Spec Gain", bridge->ggx_gain,
                                defs.ggx_gain.load(std::memory_order_relaxed), 0.0f, 4.0f);
          SliderFloatWithRevert("Fresnel Strength", bridge->ggx_fresnel_strength,
                                defs.ggx_fresnel_strength.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("HDR Peak Cap", bridge->ggx_max_peak,
                                defs.ggx_max_peak.load(std::memory_order_relaxed), 4.0f, 48.0f,
                                "%.1f");
          bool ggx_water = bridge->ggx_water_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Apply to Water", &ggx_water)) {
            bridge->ggx_water_enabled.store(ggx_water ? 1u : 0u, std::memory_order_relaxed);
          }
          {
            auto& sky = GetSkySunAlignState();
            bool align_sky = sky.align_skybox_to_sun.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Align Skybox Sun & Lens Flare to Sun Light", &align_sky)) {
              sky.align_skybox_to_sun.store(align_sky ? 1u : 0u, std::memory_order_relaxed);
            }
            if (sky.active.load(std::memory_order_relaxed) != 0u) {
              ImGui::SameLine();
              ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f), "(dYaw %+.1f deg)",
                                 sky.delta_yaw_deg.load(std::memory_order_relaxed));
            }
          }

          ImGui::Separator();
          SliderFloatWithRevert("Env Split-Sum Strength", bridge->ggx_env_strength,
                                defs.ggx_env_strength.load(std::memory_order_relaxed), 0.0f, 1.0f);
          SliderFloatWithRevert("Env Energy Comp", bridge->ggx_env_energy_comp,
                                defs.ggx_env_energy_comp.load(std::memory_order_relaxed), 0.0f,
                                1.0f);

          ImGui::Separator();
          SliderFloatWithRevert("Hammon Diffuse Strength", bridge->ggx_diffuse_strength,
                                defs.ggx_diffuse_strength.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("Diffuse Retroreflection", bridge->ggx_diffuse_retro,
                                defs.ggx_diffuse_retro.load(std::memory_order_relaxed), 0.0f, 1.0f);
          SliderFloatWithRevert("Diffuse Multi-Scatter", bridge->ggx_diffuse_multi,
                                defs.ggx_diffuse_multi.load(std::memory_order_relaxed), 0.0f, 1.0f);
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Synthetic Normal Maps (Auto-BC5 + Toksvig)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("synth_normal_section");
          bool synth_enabled = bridge->synth_normal_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Synthetic Normal Maps", &synth_enabled)) {
            bridge->synth_normal_enabled.store(synth_enabled ? 1u : 0u, std::memory_order_relaxed);
          }

          SliderFloatWithRevert("Normal Strength", bridge->synth_normal_strength,
                                defs.synth_normal_strength.load(std::memory_order_relaxed), 0.0f,
                                4.0f);
          ImGui::TextDisabled("Macro/Chroma/Spec/Deblock auto-regen cache (~0.35s).");
          SliderFloatWithRevert("Macro / Micro Balance", bridge->synth_normal_macro_balance,
                                defs.synth_normal_macro_balance.load(std::memory_order_relaxed),
                                0.0f, 1.0f);
          SliderFloatWithRevert("Chromaticity Guard", bridge->synth_normal_chroma_guard,
                                defs.synth_normal_chroma_guard.load(std::memory_order_relaxed),
                                0.0f, 1.0f);
          SliderFloatWithRevert("Specular (tf1) Fusion", bridge->synth_normal_spec_fusion,
                                defs.synth_normal_spec_fusion.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("DXT1 Deblock", bridge->synth_normal_deblock,
                                defs.synth_normal_deblock.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("Toksvig Roughness Coupling", bridge->synth_normal_toksvig_strength,
                                defs.synth_normal_toksvig_strength.load(std::memory_order_relaxed),
                                0.0f, 3.0f);
          SliderFloatWithRevert("Grazing Fade", bridge->synth_normal_grazing_fade,
                                defs.synth_normal_grazing_fade.load(std::memory_order_relaxed),
                                0.0f, 2.0f);
          SliderIntWithRevert("Max GPU Gens / Frame", bridge->synth_normal_max_gens_per_frame,
                              defs.synth_normal_max_gens_per_frame.load(std::memory_order_relaxed),
                              1, 32);

          bool synth_flip_y = bridge->synth_normal_flip_y.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Flip Normal Y", &synth_flip_y)) {
            bridge->synth_normal_flip_y.store(synth_flip_y ? 1u : 0u, std::memory_order_relaxed);
          }

          if (ImGui::SmallButton("Class View")) {
            bridge->debug_view.store(24u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("G-Buf Normals")) {
            bridge->debug_view.store(23u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Off")) {
            bridge->debug_view.store(0u, std::memory_order_relaxed);
          }

          if (ImGui::Button("Dump Visible Unbumped Hashes")) {
            bridge->request_synth_normal_dump.store(1u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          const uint32_t dump_count =
              bridge->synth_normal_dump_completed_count.load(std::memory_order_relaxed);
          const uint32_t last_dump_count =
              bridge->synth_normal_last_dump_count.load(std::memory_order_relaxed);
          ImGui::TextDisabled("Dumps: %u (Last: %u) -> out/acfa_unbumped_hashes.txt", dump_count,
                              last_dump_count);

          if (ImGui::Button("Reload Overrides")) {
            bridge->request_synth_normal_reload_overrides.store(1u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::Button("Clear Normal Cache")) {
            bridge->request_synth_normal_clear_cache.store(1u, std::memory_order_relaxed);
          }

          const uint32_t cache_entries =
              bridge->synth_normal_cache_entries.load(std::memory_order_relaxed);
          const double disk_mb =
              static_cast<double>(bridge->synth_normal_disk_bytes.load(std::memory_order_relaxed)) /
              (1024.0 * 1024.0);
          const uint32_t cache_hits =
              bridge->synth_normal_cache_hits.load(std::memory_order_relaxed);
          const uint32_t cache_misses =
              bridge->synth_normal_cache_misses.load(std::memory_order_relaxed);
          const uint32_t gpu_gen =
              bridge->synth_normal_gpu_generated.load(std::memory_order_relaxed);
          const uint32_t overrides_loaded =
              bridge->synth_normal_overrides_loaded.load(std::memory_order_relaxed);
          const uint32_t visible_count =
              bridge->synth_normal_visible_count.load(std::memory_order_relaxed);
          const double vram_mb =
              static_cast<double>(bridge->synth_normal_vram_bytes.load(std::memory_order_relaxed)) /
              (1024.0 * 1024.0);
          ImGui::TextDisabled(
              "Cache: %u entries (%.1f MB) | Hits/Misses: %u/%u | GPU Gen: %u | Overrides: %u | "
              "Visible: %u | VRAM: %.1f MB",
              cache_entries, disk_mb, cache_hits, cache_misses, gpu_gen, overrides_loaded,
              visible_count, vram_mb);

          ImGui::Separator();
          ImGui::TextColored(ImVec4(0.45f, 0.90f, 1.0f, 1.0f),
                             "Phase 2: Async Neural Refiner (DirectML / ONNX)");
          bool neural_en =
              bridge->synth_normal_neural_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Async Neural Upgrade (Tier 2)", &neural_en)) {
            bridge->synth_normal_neural_enabled.store(neural_en ? 1u : 0u,
                                                      std::memory_order_relaxed);
          }
          const uint32_t neural_status =
              bridge->synth_normal_neural_status.load(std::memory_order_relaxed);
          static constexpr const char* kNeuralStatusLabels[] = {
              "Idle / Off", "DirectML GPU Ready", "CPU Fallback Ready",
              "Missing onnxruntime.dll", "Missing .onnx Model", "Init Error",
          };
          const char* st_label =
              (neural_status < 6u) ? kNeuralStatusLabels[neural_status] : "Unknown";
          const ImVec4 st_color =
              (neural_status == 1u)
                  ? ImVec4(0.35f, 1.0f, 0.45f, 1.0f)
                  : ((neural_status == 2u) ? ImVec4(1.0f, 0.85f, 0.30f, 1.0f)
                                           : ImVec4(0.75f, 0.75f, 0.75f, 1.0f));
          ImGui::SameLine();
          ImGui::TextColored(st_color, "[%s]", st_label);

          static constexpr const char* kOverlapModes[] = {"Small (32px)", "Medium (64px)",
                                                          "Large (128px)"};
          int overlap = static_cast<int>(
              bridge->synth_normal_neural_overlap.load(std::memory_order_relaxed));
          if (overlap < 0 || overlap > 2) overlap = 1;
          if (ImGui::Combo("Tile Overlap", &overlap, kOverlapModes, 3)) {
            bridge->synth_normal_neural_overlap.store(static_cast<uint32_t>(overlap),
                                                      std::memory_order_relaxed);
          }
          static constexpr const char* kPacingModes[] = {"Background (12ms)", "Balanced (4ms)",
                                                         "Fast (0ms)"};
          int pacing = static_cast<int>(
              bridge->synth_normal_neural_pacing.load(std::memory_order_relaxed));
          if (pacing < 0 || pacing > 2) pacing = 1;
          if (ImGui::Combo("GPU Pacing", &pacing, kPacingModes, 3)) {
            bridge->synth_normal_neural_pacing.store(static_cast<uint32_t>(pacing),
                                                     std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Neural XY Gain", bridge->synth_normal_neural_strength_scale,
                                defs.synth_normal_neural_strength_scale.load(
                                    std::memory_order_relaxed),
                                0.25f, 3.0f);
          SliderFloatWithRevert("Hybrid Micro-Detail", bridge->synth_normal_neural_detail_blend,
                                defs.synth_normal_neural_detail_blend.load(
                                    std::memory_order_relaxed),
                                0.0f, 1.0f);
          bool opengl_y =
              bridge->synth_normal_neural_opengl_y.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Flip OpenGL +Y -> DirectX +V", &opengl_y)) {
            bridge->synth_normal_neural_opengl_y.store(opengl_y ? 1u : 0u,
                                                       std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::Button("Re-Refine Neural Cache")) {
            bridge->request_synth_normal_neural_rerefine.store(1u, std::memory_order_relaxed);
          }
          const uint32_t n_queued =
              bridge->synth_normal_neural_queued.load(std::memory_order_relaxed);
          const uint32_t n_done =
              bridge->synth_normal_neural_completed.load(std::memory_order_relaxed);
          const uint32_t n_cached =
              bridge->synth_normal_neural_cached.load(std::memory_order_relaxed);
          const float n_last_ms =
              bridge->synth_normal_neural_last_ms.load(std::memory_order_relaxed);
          ImGui::TextDisabled("Neural: %u upgraded | %u queued | Tier2 Disk: %u | Last: %.1f ms",
                              n_done, n_queued, n_cached, n_last_ms);
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Neural Specular & Roughness Maps (GGX + Auto-BC3)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("synth_spec_section");
          static constexpr const char* kSpecModes[] = {
              "Off (Vanilla Specular Maps)",
              "GGX Neural (World — Missing Specular Only)",
              "GGX Neural (All Surfaces — Missing Specular Only)",
          };
          int spec_mode =
              static_cast<int>(bridge->synth_spec_mode.load(std::memory_order_relaxed));
          if (spec_mode < 0 || spec_mode > 2) spec_mode = 0;
          if (ImGui::Combo("Specular Mode", &spec_mode, kSpecModes, 3)) {
            bridge->synth_spec_mode.store(static_cast<uint32_t>(spec_mode),
                                          std::memory_order_relaxed);
            if (spec_mode != 0 && bridge->ggx_enabled.load(std::memory_order_relaxed) == 0u) {
              bridge->ggx_enabled.store(1u, std::memory_order_relaxed);
            }
          }
          ImGui::TextDisabled(
              "Automatically bypasses surfaces with an authored unmodded specular map (tf1) and "
              "only creates BC3 GGX F0/Roughness maps for surfaces lacking one (no tf1, "
              "diffuse-reused tf1==tf0, or flat/tiny dummy tf1).");

          SliderFloatWithRevert("GGX Roughness Blend", bridge->synth_spec_rough_blend,
                                defs.synth_spec_rough_blend.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("GGX Specular F0 Blend", bridge->synth_spec_f0_blend,
                                defs.synth_spec_f0_blend.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("Specular F0 Gain", bridge->synth_spec_f0_gain,
                                defs.synth_spec_f0_gain.load(std::memory_order_relaxed), 0.25f,
                                2.5f);
          SliderFloatWithRevert("Roughness Scale", bridge->synth_spec_rough_scale,
                                defs.synth_spec_rough_scale.load(std::memory_order_relaxed), 0.25f,
                                2.0f);
          SliderFloatWithRevert("Roughness Bias", bridge->synth_spec_rough_bias,
                                defs.synth_spec_rough_bias.load(std::memory_order_relaxed), -0.40f,
                                0.40f);

          ImGui::TextDisabled("Generator params auto-regen cache (~0.35s):");
          SliderFloatWithRevert("Metallic Sensitivity", bridge->synth_spec_metallic_sens,
                                defs.synth_spec_metallic_sens.load(std::memory_order_relaxed), 0.0f,
                                1.5f);
          SliderFloatWithRevert("Micro-Cavity Strength", bridge->synth_spec_cavity_strength,
                                defs.synth_spec_cavity_strength.load(std::memory_order_relaxed),
                                0.0f, 2.0f);
          SliderIntWithRevert("Max GPU Gens / Frame", bridge->synth_spec_max_gens_per_frame,
                              defs.synth_spec_max_gens_per_frame.load(std::memory_order_relaxed), 1,
                              32);

          if (ImGui::SmallButton("GGX Roughness")) {
            bridge->gbuf_enabled.store(1u, std::memory_order_relaxed);
            bridge->debug_view.store(32u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("GGX Spec F0")) {
            bridge->gbuf_enabled.store(1u, std::memory_order_relaxed);
            bridge->debug_view.store(33u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Spec Tier")) {
            bridge->gbuf_enabled.store(1u, std::memory_order_relaxed);
            bridge->debug_view.store(34u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Off")) {
            bridge->debug_view.store(0u, std::memory_order_relaxed);
          }

          if (ImGui::Button("Reload Spec Overrides")) {
            bridge->request_synth_spec_reload_overrides.store(1u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::Button("Clear Spec Cache")) {
            bridge->request_synth_spec_clear_cache.store(1u, std::memory_order_relaxed);
          }

          const uint32_t sc_entries =
              bridge->synth_spec_cache_entries.load(std::memory_order_relaxed);
          const double sc_disk_mb =
              static_cast<double>(bridge->synth_spec_disk_bytes.load(std::memory_order_relaxed)) /
              (1024.0 * 1024.0);
          const uint32_t sc_hits = bridge->synth_spec_cache_hits.load(std::memory_order_relaxed);
          const uint32_t sc_misses =
              bridge->synth_spec_cache_misses.load(std::memory_order_relaxed);
          const uint32_t sc_gpu = bridge->synth_spec_gpu_generated.load(std::memory_order_relaxed);
          const uint32_t sc_ovr =
              bridge->synth_spec_overrides_loaded.load(std::memory_order_relaxed);
          const double sc_vram_mb =
              static_cast<double>(bridge->synth_spec_vram_bytes.load(std::memory_order_relaxed)) /
              (1024.0 * 1024.0);
          ImGui::TextDisabled(
              "Cache: %u entries (%.1f MB) | Hits/Miss: %u/%u | V1 GPU: %u | Overrides: %u | "
              "VRAM: %.1f MB",
              sc_entries, sc_disk_mb, sc_hits, sc_misses, sc_gpu, sc_ovr, sc_vram_mb);

          ImGui::Separator();
          ImGui::TextColored(ImVec4(0.45f, 0.90f, 1.0f, 1.0f),
                             "Tier 2: Async DirectML ONNX (PBRify RoughnessV2 + Height)");
          bool sn_en = bridge->synth_spec_neural_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Async Neural Upgrade (Tier 2)", &sn_en)) {
            bridge->synth_spec_neural_enabled.store(sn_en ? 1u : 0u, std::memory_order_relaxed);
          }
          const uint32_t sn_st = bridge->synth_spec_neural_status.load(std::memory_order_relaxed);
          const bool sn_h = bridge->synth_spec_neural_has_height.load(std::memory_order_relaxed) != 0;
          static constexpr const char* kSpecNeuralLabels[] = {
              "Idle / Off", "DirectML GPU Ready", "CPU Fallback Ready",
              "Missing onnxruntime.dll", "Missing .onnx Model", "Init Error",
          };
          const char* sn_lbl = (sn_st < 6u) ? kSpecNeuralLabels[sn_st] : "Unknown";
          const ImVec4 sn_col =
              (sn_st == 1u) ? ImVec4(0.35f, 1.0f, 0.45f, 1.0f)
                            : ((sn_st == 2u) ? ImVec4(1.0f, 0.85f, 0.30f, 1.0f)
                                             : ImVec4(0.75f, 0.75f, 0.75f, 1.0f));
          ImGui::SameLine();
          ImGui::TextColored(sn_col, "[%s%s]", sn_lbl,
                             (sn_st == 1u || sn_st == 2u) ? (sn_h ? " +Height" : " RoughOnly") : "");

          static constexpr const char* kSpecOverlapModes[] = {"Small (32px)", "Medium (64px)",
                                                              "Large (128px)"};
          int sn_ov =
              static_cast<int>(bridge->synth_spec_neural_overlap.load(std::memory_order_relaxed));
          if (sn_ov < 0 || sn_ov > 2) sn_ov = 1;
          if (ImGui::Combo("Tile Overlap", &sn_ov, kSpecOverlapModes, 3)) {
            bridge->synth_spec_neural_overlap.store(static_cast<uint32_t>(sn_ov),
                                                    std::memory_order_relaxed);
          }
          static constexpr const char* kSpecPacingModes[] = {"Background (12ms)", "Balanced (4ms)",
                                                             "Fast (0ms)"};
          int sn_pac =
              static_cast<int>(bridge->synth_spec_neural_pacing.load(std::memory_order_relaxed));
          if (sn_pac < 0 || sn_pac > 2) sn_pac = 1;
          if (ImGui::Combo("GPU Pacing", &sn_pac, kSpecPacingModes, 3)) {
            bridge->synth_spec_neural_pacing.store(static_cast<uint32_t>(sn_pac),
                                                   std::memory_order_relaxed);
          }
          if (ImGui::Button("Re-Refine Neural Spec Cache")) {
            bridge->request_synth_spec_neural_rerefine.store(1u, std::memory_order_relaxed);
          }
          const uint32_t sn_q = bridge->synth_spec_neural_queued.load(std::memory_order_relaxed);
          const uint32_t sn_done =
              bridge->synth_spec_neural_completed.load(std::memory_order_relaxed);
          const uint32_t sn_cached =
              bridge->synth_spec_neural_cached.load(std::memory_order_relaxed);
          const float sn_ms = bridge->synth_spec_neural_last_ms.load(std::memory_order_relaxed);
          ImGui::TextDisabled("Neural: %u upgraded | %u queued | Tier2 Disk: %u | Last: %.1f ms",
                              sn_done, sn_q, sn_cached, sn_ms);
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Global Illumination (RUBICON-GI / DXR 1.1 RTGI)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("rubicon_gi");
          const bool dxr_ok_gi = bridge->dxr_supported.load(std::memory_order_relaxed) != 0u;
          int gi_backend = static_cast<int>(
              std::min(bridge->gi_backend_mode.load(std::memory_order_relaxed), 1u));
          bool gi_en = bridge->gi_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Global Illumination", &gi_en)) {
            bridge->gi_enabled.store(gi_en ? 1u : 0u, std::memory_order_relaxed);
            if (gi_en && gi_backend == 0) {
              bridge->gtao_enabled.store(1u, std::memory_order_relaxed);
            }
          }
          const char* gi_backend_items[] = {
              "RUBICON-GI (World Hash-Grid + Sweep)",
              "DXR 1.1 RTGI (Screen-Probe L1-SH)",
          };
          if (ImGui::Combo("GI Backend", &gi_backend, gi_backend_items, 2)) {
            bridge->gi_backend_mode.store(static_cast<uint32_t>(gi_backend),
                                          std::memory_order_relaxed);
            if (gi_backend == 0 && gi_en) {
              bridge->gtao_enabled.store(1u, std::memory_order_relaxed);
            }
          }
          if (gi_backend == 1 && !dxr_ok_gi) {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.25f, 1.0f),
                               "DXR 1.1 unsupported on this GPU — falling back to RUBICON-GI.");
          }
          if (gi_backend == 0) {
            ImGui::TextDisabled("Note: RUBICON-GI shares Bitmask GTAO's trace pass (disabling AO turns off RUBICON-GI).");
          } else {
            ImGui::TextDisabled("DXR 1.1 RTGI runs independently of AO and shares the frame TLAS + 4 MiB hash-grid.");
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Split Wipe")) {
            bridge->debug_view.store(21u, std::memory_order_relaxed);
            bridge->split_pos.store(0.5f, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("GI Only")) {
            bridge->debug_view.store(19u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("BentN")) {
            bridge->debug_view.store(20u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Albedo")) {
            bridge->debug_view.store(22u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("WorldN")) {
            bridge->debug_view.store(23u, std::memory_order_relaxed);
          }
          bool gbuf_en = bridge->gbuf_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Capture True Albedo + Bumped Normal (RT1/RT2)", &gbuf_en)) {
            bridge->gbuf_enabled.store(gbuf_en ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          ImGui::TextDisabled(
              "G-Buf: %s (%ux%u %ux) | Shaders: %u | Draws: %u",
              bridge->gbuf_active_this_frame.load(std::memory_order_relaxed) ? "Active" : "Idle",
              bridge->gbuf_width.load(std::memory_order_relaxed),
              bridge->gbuf_height.load(std::memory_order_relaxed),
              bridge->gbuf_msaa_samples.load(std::memory_order_relaxed),
              bridge->gbuf_shaders_patched.load(std::memory_order_relaxed),
              bridge->gbuf_draws_this_frame.load(std::memory_order_relaxed));
          if (ImGui::SmallButton("Reset World Cache")) {
            bridge->gi_reset_hash.store(1u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          if (gi_backend == 1 && dxr_ok_gi) {
            ImGui::TextDisabled(
                "RTGI: %s (%ux%u) | TLAS: %s | Hash Seed: %s",
                bridge->rtgi_active_this_frame.load(std::memory_order_relaxed) ? "Active" : "Idle",
                bridge->rtgi_width.load(std::memory_order_relaxed),
                bridge->rtgi_height.load(std::memory_order_relaxed),
                bridge->rtgi_tlas_shared_this_frame.load(std::memory_order_relaxed) ? "Shared" : "Own",
                bridge->gi_csm_seeded_this_frame.load(std::memory_order_relaxed) ? "On" : "Off");
          } else {
            ImGui::TextDisabled(
                "GI: %s (%ux%u) | CSM Seed: %s | Resets: %u",
                bridge->gi_applied_this_frame.load(std::memory_order_relaxed) ? "Active" : "Idle",
                bridge->gi_width.load(std::memory_order_relaxed),
                bridge->gi_height.load(std::memory_order_relaxed),
                bridge->gi_csm_seeded_this_frame.load(std::memory_order_relaxed) ? "On" : "Off",
                bridge->gi_hash_reset_count.load(std::memory_order_relaxed));
          }

          SliderFloatWithRevert("Intensity", bridge->gi_intensity,
                                defs.gi_intensity.load(std::memory_order_relaxed), 0.0f, 3.0f);
          if (gi_backend == 0 || !dxr_ok_gi) {
            SliderFloatWithRevert("Near Horizon Bounce", bridge->gi_near_bounce,
                                  defs.gi_near_bounce.load(std::memory_order_relaxed), 0.0f, 3.0f);
            SliderFloatWithRevert("World Hash Bounce", bridge->gi_world_bounce,
                                  defs.gi_world_bounce.load(std::memory_order_relaxed), 0.0f, 3.0f);
            SliderFloatWithRevert("Shadow Lift", bridge->gi_shadow_lift,
                                  defs.gi_shadow_lift.load(std::memory_order_relaxed), 0.0f, 1.0f);
          } else {
            int rtgi_q = static_cast<int>(
                std::min(bridge->rtgi_quality.load(std::memory_order_relaxed), 2u));
            const char* rtgi_q_items[] = {
                "Performance (Half-Res Gather, 16 rays)",
                "Balanced (Full-Res Gather, 16 rays)",
                "High (Full-Res Gather, 32 rays)",
            };
            if (ImGui::Combo("RTGI Quality", &rtgi_q, rtgi_q_items, 3)) {
              bridge->rtgi_quality.store(static_cast<uint32_t>(rtgi_q), std::memory_order_relaxed);
            }
            int rtgi_comp = static_cast<int>(
                std::min(bridge->rtgi_composite_mode.load(std::memory_order_relaxed), 1u));
            const char* rtgi_comp_items[] = {
                "Replace Native Ambient (Recommended)",
                "Additive Bounce Only",
            };
            if (ImGui::Combo("RTGI Composite Mode", &rtgi_comp, rtgi_comp_items, 2)) {
              bridge->rtgi_composite_mode.store(static_cast<uint32_t>(rtgi_comp),
                                                std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Max Ray Distance (m)", bridge->rtgi_max_dist,
                                  defs.rtgi_max_dist.load(std::memory_order_relaxed), 100.0f,
                                  5000.0f, "%.0f");
            SliderFloatWithRevert("Detail Normal Blend", bridge->rtgi_normal_blend,
                                  defs.rtgi_normal_blend.load(std::memory_order_relaxed), 0.0f,
                                  1.0f);
            SliderFloatWithRevert("Probe Temporal Blend", bridge->rtgi_temporal_blend,
                                  defs.rtgi_temporal_blend.load(std::memory_order_relaxed), 0.0f,
                                  0.96f);
            SliderFloatWithRevert("Origin Bias (Normal)", bridge->rtgi_bias_normal,
                                  defs.rtgi_bias_normal.load(std::memory_order_relaxed), 0.02f,
                                  0.40f, "%.3f");
            SliderFloatWithRevert("Origin Bias (Dist Scale)", bridge->rtgi_bias_dist_scale,
                                  defs.rtgi_bias_dist_scale.load(std::memory_order_relaxed), 0.0f,
                                  0.01f, "%.4f");
            SliderFloatWithRevert("Fog Fade Start (m)", bridge->rtgi_fog_fade_start,
                                  defs.rtgi_fog_fade_start.load(std::memory_order_relaxed), 100.0f,
                                  4000.0f, "%.0f");
            SliderFloatWithRevert("Fog Fade End (m)", bridge->rtgi_fog_fade_end,
                                  defs.rtgi_fog_fade_end.load(std::memory_order_relaxed), 500.0f,
                                  8000.0f, "%.0f");
          }
          SliderFloatWithRevert("Sky Ambient Rebalance", bridge->gi_sky_rebalance,
                                defs.gi_sky_rebalance.load(std::memory_order_relaxed), 0.0f, 1.0f);
          SliderFloatWithRevert("Bounce Saturation", bridge->gi_saturation,
                                defs.gi_saturation.load(std::memory_order_relaxed), 0.0f, 2.0f);
          if (gi_backend == 0 || !dxr_ok_gi) {
            SliderFloatWithRevert("Temporal Stability", bridge->gi_temporal_blend,
                                  defs.gi_temporal_blend.load(std::memory_order_relaxed), 0.0f,
                                  0.96f);
          }
          SliderFloatWithRevert("Max GI Brightness", bridge->gi_max_brightness,
                                defs.gi_max_brightness.load(std::memory_order_relaxed), 0.08f,
                                2.0f);

          if (gi_backend == 1 && dxr_ok_gi) {
            ImGui::Separator();
            int rtgi_dbg = static_cast<int>(
                std::min(bridge->rtgi_debug_mode.load(std::memory_order_relaxed), 3u));
            const char* rtgi_dbg_items[] = {
                "Normal Radiance",
                "Hit-Tier Overlay (G=Screen, B=Hash, R=Sky, Y=Ghost)",
                "White-Sky Furnace Test",
                "Geometric Sky Visibility",
            };
            if (ImGui::Combo("RTGI Diagnostic Mode", &rtgi_dbg, rtgi_dbg_items, 4)) {
              bridge->rtgi_debug_mode.store(static_cast<uint32_t>(rtgi_dbg),
                                            std::memory_order_relaxed);
            }
            bool rtgi_ref = bridge->rtgi_reference_mode.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("1024-Ray Ground-Truth Reference (Slow!)", &rtgi_ref)) {
              bridge->rtgi_reference_mode.store(rtgi_ref ? 1u : 0u, std::memory_order_relaxed);
            }
          } else {
            ImGui::Separator();
            bool csm_seed = bridge->gi_csm_seed_enabled.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("360° CSM Shadow Seeding (Milestone 2)", &csm_seed)) {
              bridge->gi_csm_seed_enabled.store(csm_seed ? 1u : 0u, std::memory_order_relaxed);
            }
            SliderFloatWithRevert("CSM Seed Strength", bridge->gi_csm_seed_strength,
                                  defs.gi_csm_seed_strength.load(std::memory_order_relaxed), 0.0f,
                                  2.0f);
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Volumetric Light Shafts (Experimental)")) {
          ImGui::PushID("volumetric_fog");
          int vf_diag_hdr =
              static_cast<int>(bridge->volfog_debug_mode.load(std::memory_order_relaxed));
          if (vf_diag_hdr < 0 || vf_diag_hdr >= static_cast<int>(kVolFogDiagNames.size())) {
            vf_diag_hdr = 0;
          }
          if (ImGui::Combo("VolFog Diag Mode", &vf_diag_hdr, kVolFogDiagNames.data(),
                           static_cast<int>(kVolFogDiagNames.size()))) {
            bridge->volfog_debug_mode.store(static_cast<uint32_t>(vf_diag_hdr),
                                            std::memory_order_relaxed);
          }
          bool vf_enabled = bridge->volfog_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Volumetric Fog / Shafts", &vf_enabled)) {
            bridge->volfog_enabled.store(vf_enabled ? 1u : 0u, std::memory_order_relaxed);
          }
          SliderIntWithRevert("Raymarch Steps", bridge->volfog_steps,
                              defs.volfog_steps.load(std::memory_order_relaxed), 24, 96);
          SliderFloatWithRevert("Density", bridge->volfog_density,
                                defs.volfog_density.load(std::memory_order_relaxed), 0.00005f,
                                0.00600f, "%.5f");
          SliderFloatWithRevert("Sun Shaft Intensity", bridge->volfog_sun_intensity,
                                defs.volfog_sun_intensity.load(std::memory_order_relaxed), 0.0f,
                                6.0f);
          SliderFloatWithRevert("Screen-Space Shafts", bridge->volfog_ss_strength,
                                defs.volfog_ss_strength.load(std::memory_order_relaxed), 0.0f,
                                2.5f);
          SliderFloatWithRevert("Shaft Focus (Source <-> Target)", bridge->volfog_focus_bias,
                                defs.volfog_focus_bias.load(std::memory_order_relaxed), -1.0f,
                                1.0f);
          SliderFloatWithRevert("Max Shaft Brightness", bridge->volfog_max_brightness,
                                defs.volfog_max_brightness.load(std::memory_order_relaxed), 0.08f,
                                1.20f);
          SliderFloatWithRevert("Start Distance (m)", bridge->volfog_start_distance,
                                defs.volfog_start_distance.load(std::memory_order_relaxed), 1.0f,
                                150.0f, "%.0f");
          SliderFloatWithRevert("Mie Anisotropy (g)", bridge->volfog_anisotropy,
                                defs.volfog_anisotropy.load(std::memory_order_relaxed), 0.0f,
                                0.88f);
          SliderFloatWithRevert("Ambient Haze", bridge->volfog_ambient_intensity,
                                defs.volfog_ambient_intensity.load(std::memory_order_relaxed), 0.0f,
                                2.0f);
          SliderFloatWithRevert("Extinction Scale", bridge->volfog_extinction_scale,
                                defs.volfog_extinction_scale.load(std::memory_order_relaxed), 0.0f,
                                2.0f);
          SliderFloatWithRevert("Max Distance (m)", bridge->volfog_max_distance,
                                defs.volfog_max_distance.load(std::memory_order_relaxed), 100.0f,
                                2500.0f, "%.0f");
          SliderFloatWithRevert("Height Falloff", bridge->volfog_height_falloff,
                                defs.volfog_height_falloff.load(std::memory_order_relaxed), 0.0f,
                                0.0500f, "%.4f");
          SliderFloatWithRevert("Height Offset (m)", bridge->volfog_height_offset,
                                defs.volfog_height_offset.load(std::memory_order_relaxed), -200.0f,
                                400.0f, "%.0f");
          SliderFloatWithRevert("Wispy Noise", bridge->volfog_noise_strength,
                                defs.volfog_noise_strength.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("Sky Shaft Strength", bridge->volfog_sky_strength,
                                defs.volfog_sky_strength.load(std::memory_order_relaxed), 0.0f,
                                1.5f);
          SliderFloatWithRevert("Temporal Blend", bridge->volfog_temporal_blend,
                                defs.volfog_temporal_blend.load(std::memory_order_relaxed), 0.0f,
                                0.96f);
          SliderFloatWithRevert("Shadow Bias", bridge->volfog_shadow_bias,
                                defs.volfog_shadow_bias.load(std::memory_order_relaxed), 0.0f,
                                0.0020f, "%.5f");
          const bool vf_applied =
              bridge->volfog_applied_this_frame.load(std::memory_order_relaxed) != 0;
          const uint32_t vf_sw = bridge->volfog_shadow_atlas_w.load(std::memory_order_relaxed);
          const uint32_t vf_sh = bridge->volfog_shadow_atlas_h.load(std::memory_order_relaxed);
          const bool vf_hist = bridge->volfog_has_history.load(std::memory_order_relaxed) != 0;
          const float vf_sr = bridge->volfog_sun_r.load(std::memory_order_relaxed);
          const float vf_sg = bridge->volfog_sun_g.load(std::memory_order_relaxed);
          const float vf_sb = bridge->volfog_sun_b.load(std::memory_order_relaxed);
          const uint32_t vf_csm = bridge->volfog_csm_status.load(std::memory_order_relaxed);
          const uint32_t vf_proj = bridge->volfog_csm_proj_ok.load(std::memory_order_relaxed);
          const uint32_t vf_reg = bridge->volfog_cam_reg.load(std::memory_order_relaxed);
          const float vf_cx = bridge->volfog_cam_x.load(std::memory_order_relaxed);
          const float vf_cy = bridge->volfog_cam_y.load(std::memory_order_relaxed);
          const float vf_cz = bridge->volfog_cam_z.load(std::memory_order_relaxed);
          const float vf_sfwd = bridge->volfog_sun_fwd.load(std::memory_order_relaxed);
          const char* vf_csm_str = (vf_csm == 1u)   ? "LiveGPU"
                                   : (vf_csm == 4u) ? "LiveCPU"
                                   : (vf_csm == 2u) ? "Cached"
                                   : (vf_csm == 3u) ? "NoAtlas"
                                                    : "None";
          if (vf_applied) {
            const ImVec4 vf_col = (vf_proj != 0u && (vf_reg == 8u || vf_reg == 999u))
                                      ? ImVec4(0.35f, 1.0f, 0.45f, 1.0f)
                                      : ImVec4(1.0f, 0.45f, 0.25f, 1.0f);
            char vf_reg_buf[16];
            if (vf_reg == 999u) {
              std::snprintf(vf_reg_buf, sizeof(vf_reg_buf), "CPU");
            } else {
              std::snprintf(vf_reg_buf, sizeof(vf_reg_buf), "c%u", vf_reg);
            }
            ImGui::TextColored(vf_col,
                               "VolFog: Applied | Atlas %ux%u | CSM: %s | Proj: %s | Hist: %s",
                               vf_sw, vf_sh, vf_csm_str, vf_proj ? "OK" : "MISS",
                               vf_hist ? "Yes" : "No");
            ImGui::TextColored(vf_col,
                               "Reg: %s | Cam (%.0f,%.0f,%.0f) | SunFwd %.2f | Sun (%.2f,%.2f,%.2f)",
                               vf_reg_buf, vf_cx, vf_cy, vf_cz, vf_sfwd, vf_sr, vf_sg, vf_sb);
          } else {
            ImGui::TextDisabled("VolFog: Idle");
          }
          ImGui::PopID();
        }
        ImGui::EndTabItem();
      }

      // ==================== SHADOWS ====================
      if (ImGui::BeginTabItem("Shadows")) {
        if (ImGui::CollapsingHeader("Shadow Backend (Unified Mesh Cache: CSM / DXR 1.1 / VSM)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("shadow_backend");
          const bool dxr_ok = bridge->dxr_supported.load(std::memory_order_relaxed) != 0u;
          const bool vsm_ok = bridge->vsm_ready.load(std::memory_order_relaxed) != 0u;
          const uint32_t rt_tier = bridge->dxr_raytracing_tier.load(std::memory_order_relaxed);
          const uint32_t sm_hex = bridge->dxr_shader_model.load(std::memory_order_relaxed);
          int backend_mode = static_cast<int>(
              std::min(bridge->shadow_backend_mode.load(std::memory_order_relaxed), 2u));
          const char* backend_items[] = {
              "Original CSM (4-Cascade Atlas)",
              vsm_ok ? "Virtual Shadow Maps (Raster Clipmap)"
                     : "Virtual Shadow Maps (Unavailable)",
              dxr_ok ? "Ray Traced Shadows (DXR 1.1 Inline)" : "Ray Traced Shadows (Unsupported GPU)",
          };
          if (ImGui::Combo("Shadow Backend", &backend_mode, backend_items,
                           IM_ARRAYSIZE(backend_items))) {
            if (backend_mode == 2 && !dxr_ok) {
              backend_mode = 0;
            } else if (backend_mode == 1 && !vsm_ok) {
              backend_mode = 0;
            }
            bridge->shadow_backend_mode.store(static_cast<uint32_t>(backend_mode),
                                              std::memory_order_relaxed);
          }
          ImGui::TextDisabled(
              "DXR 1.1: %s (Tier %u, SM 0x%X) | VSM: %s | Active: %s | CSM Bypassed: %s",
              dxr_ok ? "Ready" : "Off", rt_tier, sm_hex, vsm_ok ? "Ready (SM 5.1)" : "Off",
              bridge->rt_shadows_active_this_frame.load(std::memory_order_relaxed)
                  ? (bridge->vsm_active_this_frame.load(std::memory_order_relaxed) ? "VSM" : "DXR")
                  : "NO",
              bridge->rt_guest_csm_bypassed.load(std::memory_order_relaxed) ? "YES" : "NO");

          if (backend_mode == 1 && vsm_ok) {
            bool bypass_csm =
                bridge->rt_shadow_bypass_guest_csm.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Skip Guest 4-Cascade CSM Pass (Option A Perf Win)", &bypass_csm)) {
              bridge->rt_shadow_bypass_guest_csm.store(bypass_csm ? 1u : 0u,
                                                       std::memory_order_relaxed);
            }
            bool dyn_actors =
                bridge->rt_shadow_dynamic_actors.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Include Dynamic Actors (NEXTs / MTs / Turrets)", &dyn_actors)) {
              bridge->rt_shadow_dynamic_actors.store(dyn_actors ? 1u : 0u,
                                                     std::memory_order_relaxed);
            }
            bool static_cache =
                bridge->vsm_static_cache_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Cache Static Shadow Pages Across Frames", &static_cache)) {
              bridge->vsm_static_cache_enabled.store(static_cache ? 1u : 0u,
                                                     std::memory_order_relaxed);
            }
            const uint32_t cur_taps = bridge->vsm_pcf_taps.load(std::memory_order_relaxed);
            int pcf_idx = (cur_taps <= 4u) ? 0 : ((cur_taps <= 8u) ? 1 : 2);
            const char* pcf_items[] = {"4-Tap Vogel PCF (Fast)", "8-Tap Vogel PCF (Balanced)",
                                       "12-Tap Vogel PCF (Smooth)"};
            if (ImGui::Combo("VSM Filter Quality", &pcf_idx, pcf_items, IM_ARRAYSIZE(pcf_items))) {
              const uint32_t tap_vals[3] = {4u, 8u, 12u};
              bridge->vsm_pcf_taps.store(tap_vals[pcf_idx], std::memory_order_relaxed);
            }
            SliderFloatWithRevert("VSM PCF Radius (texels)", bridge->vsm_pcf_radius,
                                  defs.vsm_pcf_radius.load(std::memory_order_relaxed), 0.0f, 4.0f,
                                  "%.2f tx");
            SliderFloatWithRevert("VSM Normal Bias (texels)", bridge->vsm_normal_bias,
                                  defs.vsm_normal_bias.load(std::memory_order_relaxed), 0.10f, 4.0f,
                                  "%.2f tx");
            SliderFloatWithRevert("VSM Slope Bias (texels)", bridge->vsm_slope_bias,
                                  defs.vsm_slope_bias.load(std::memory_order_relaxed), 0.0f, 4.0f,
                                  "%.2f tx");
            SliderFloatWithRevert("Max Shadow Distance (m)", bridge->rt_shadow_max_dist,
                                  defs.rt_shadow_max_dist.load(std::memory_order_relaxed), 1000.0f,
                                  25000.0f, "%.0f m");
            int max_dirty = static_cast<int>(
                std::clamp(bridge->vsm_max_dirty_pages.load(std::memory_order_relaxed), 16u, 256u));
            if (ImGui::SliderInt("Max Dirty Pages / Frame", &max_dirty, 16, 256)) {
              bridge->vsm_max_dirty_pages.store(static_cast<uint32_t>(max_dirty),
                                                std::memory_order_relaxed);
            }
            bool vsm_vf = bridge->rt_shadow_volfog_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("VSM Froxel Volumetric Fog (Horizon Shafts)", &vsm_vf)) {
              bridge->rt_shadow_volfog_enabled.store(vsm_vf ? 1u : 0u, std::memory_order_relaxed);
            }
            bool vsm_gi = bridge->rt_shadow_gi_seed_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("VSM RUBICON-GI World Seeding", &vsm_gi)) {
              bridge->rt_shadow_gi_seed_enabled.store(vsm_gi ? 1u : 0u, std::memory_order_relaxed);
            }
            bool dbg_grid = bridge->vsm_debug_page_grid.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Show Page Borders in Debug View 35", &dbg_grid)) {
              bridge->vsm_debug_page_grid.store(dbg_grid ? 1u : 0u, std::memory_order_relaxed);
            }
            bool flip_sun = bridge->rt_shadow_flip_sun.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Flip Sun Direction (Diagnostic)", &flip_sun)) {
              bridge->rt_shadow_flip_sun.store(flip_sun ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::TextDisabled(
                "VSM Atlas (4096^2): %u/1024 resident | Dirty: %u | Cached: %u | Binned: %u tris | "
                "VSM VRAM: %.1f MiB",
                bridge->vsm_resident_pages.load(std::memory_order_relaxed),
                bridge->vsm_dirty_pages_last_frame.load(std::memory_order_relaxed),
                bridge->vsm_cached_pages_last_frame.load(std::memory_order_relaxed),
                bridge->vsm_binned_tris_last_frame.load(std::memory_order_relaxed),
                static_cast<double>(bridge->vsm_vram_bytes.load(std::memory_order_relaxed)) /
                    (1024.0 * 1024.0));
          }

          if (backend_mode == 2 && dxr_ok) {
            bool bypass_csm =
                bridge->rt_shadow_bypass_guest_csm.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Skip Guest 4-Cascade CSM Pass (Option A Perf Win)", &bypass_csm)) {
              bridge->rt_shadow_bypass_guest_csm.store(bypass_csm ? 1u : 0u,
                                                       std::memory_order_relaxed);
            }
            bool dyn_actors =
                bridge->rt_shadow_dynamic_actors.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Include Dynamic Actors (NEXTs / MTs / Turrets)", &dyn_actors)) {
              bridge->rt_shadow_dynamic_actors.store(dyn_actors ? 1u : 0u,
                                                     std::memory_order_relaxed);
            }
            bool denoise = bridge->rt_shadow_denoise_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Contact-Hardening Spatiotemporal Denoiser", &denoise)) {
              bridge->rt_shadow_denoise_enabled.store(denoise ? 1u : 0u, std::memory_order_relaxed);
            }
            int spp = static_cast<int>(
                std::clamp(bridge->rt_shadow_samples.load(std::memory_order_relaxed), 1u, 2u));
            const char* spp_items[] = {"1 Ray/px (Fast)", "2 Rays/px (Ultra)"};
            int spp_idx = spp - 1;
            if (ImGui::Combo("Ray Samples", &spp_idx, spp_items, IM_ARRAYSIZE(spp_items))) {
              bridge->rt_shadow_samples.store(static_cast<uint32_t>(spp_idx + 1),
                                              std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Sun Disk Radius (rad)", bridge->rt_shadow_sun_radius,
                                  defs.rt_shadow_sun_radius.load(std::memory_order_relaxed), 0.0f,
                                  0.05f, "%.4f");
            SliderFloatWithRevert("Max Shadow Distance (m)", bridge->rt_shadow_max_dist,
                                  defs.rt_shadow_max_dist.load(std::memory_order_relaxed), 1000.0f,
                                  25000.0f, "%.0f m");
            SliderFloatWithRevert("Temporal Alpha", bridge->rt_shadow_temporal_alpha,
                                  defs.rt_shadow_temporal_alpha.load(std::memory_order_relaxed),
                                  0.04f, 0.50f, "%.2f");
            SliderFloatWithRevert("Normal Bias (m)", bridge->rt_shadow_bias_normal,
                                  defs.rt_shadow_bias_normal.load(std::memory_order_relaxed),
                                  0.002f, 0.25f, "%.3f m");
            SliderFloatWithRevert("Distance Bias Scale", bridge->rt_shadow_bias_dist_scale,
                                  defs.rt_shadow_bias_dist_scale.load(std::memory_order_relaxed),
                                  0.0f, 0.01f, "%.4f");
            bool rt_vf = bridge->rt_shadow_volfog_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("RT Froxel Volumetric Fog (Horizon Shafts)", &rt_vf)) {
              bridge->rt_shadow_volfog_enabled.store(rt_vf ? 1u : 0u, std::memory_order_relaxed);
            }
            bool rt_gi = bridge->rt_shadow_gi_seed_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("RT RUBICON-GI World Seeding", &rt_gi)) {
              bridge->rt_shadow_gi_seed_enabled.store(rt_gi ? 1u : 0u, std::memory_order_relaxed);
            }
            bool flip_sun = bridge->rt_shadow_flip_sun.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Flip Sun Ray Direction (Diagnostic)", &flip_sun)) {
              bridge->rt_shadow_flip_sun.store(flip_sun ? 1u : 0u, std::memory_order_relaxed);
            }
          }
          ImGui::TextDisabled(
              "Unified Cache: %u meshes | BLAS: %u built (%u pending) | Insts: %u static + %u dyn",
              bridge->rt_static_meshes_cached.load(std::memory_order_relaxed),
              bridge->rt_static_blas_built.load(std::memory_order_relaxed),
              bridge->rt_static_blas_pending.load(std::memory_order_relaxed),
              bridge->rt_static_instances.load(std::memory_order_relaxed),
              bridge->rt_dynamic_instances.load(std::memory_order_relaxed));
          ImGui::TextDisabled(
              "Scene Geometry: %u tris | RT VRAM: %.1f MiB | t33 Receivers: %u hit / %u miss",
              bridge->rt_total_triangles.load(std::memory_order_relaxed),
              static_cast<double>(bridge->rt_vram_bytes.load(std::memory_order_relaxed)) /
                  (1024.0 * 1024.0),
              bridge->rt_t33_hit_draws.load(std::memory_order_relaxed),
              bridge->rt_t33_miss_draws.load(std::memory_order_relaxed));
          ImGui::TextDisabled(
              "RT CamLock: c%u (dist %.2fm) | DynRej: mvp=%u static=%u",
              bridge->rt_cam_lock_reg.load(std::memory_order_relaxed),
              bridge->rt_cam_lock_dist.load(std::memory_order_relaxed),
              bridge->rt_dyn_rej_mvp.load(std::memory_order_relaxed),
              bridge->rt_dyn_rej_static.load(std::memory_order_relaxed));
          ImGui::PopID();
        }
        if (ImGui::CollapsingHeader("Shadow Cascade Upgrade", ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("shadow_cascade");
          bool shadow_override =
              bridge->shadow_override_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Cascade Scale", &shadow_override)) {
            bridge->shadow_override_enabled.store(shadow_override ? 1u : 0u,
                                                  std::memory_order_relaxed);
          }
          bool force_4c = bridge->shadow_force_4cascade.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Force Full 4-Cascade Receiver", &force_4c)) {
            bridge->shadow_force_4cascade.store(force_4c ? 1u : 0u, std::memory_order_relaxed);
          }
          bool pancaking = bridge->shadow_pancaking_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Shadow Pancaking (No Near Clip)", &pancaking)) {
            bridge->shadow_pancaking_enabled.store(pancaking ? 1u : 0u, std::memory_order_relaxed);
          }
          bool disable_cull =
              bridge->shadow_disable_caster_cull.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Disable Caster Frustum Cull", &disable_cull)) {
            bridge->shadow_disable_caster_cull.store(disable_cull ? 1u : 0u,
                                                     std::memory_order_relaxed);
          }
          {
            auto& lod_state = GetMeshLodState();
            bool disable_shadow_lod =
                lod_state.disable_shadow_lod.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Disable Shadow Mesh LODs & Pop-In", &disable_shadow_lod)) {
              lod_state.disable_shadow_lod.store(disable_shadow_lod ? 1u : 0u,
                                                 std::memory_order_relaxed);
            }
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                  "Forces shadow caster slot (slot 3) to highest existing LOD (0 with null-LOD0 "
                  "fallback) and prevents shadow-slot distance pop-out.");
            }
          }
          ImGui::Separator();
          {
            auto& ms = GetMapShadowState();
            ImGui::TextUnformatted("All Map & Object FLVER Shadows (Single-Sided SMD4)");
            bool all_map_sh = ms.enable_all_map_shadows.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Enable All Map/Object FLVER Shadows (Live A/B)", &all_map_sh)) {
              ms.enable_all_map_shadows.store(all_map_sh ? 1u : 0u, std::memory_order_relaxed);
            }
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                  "Promotes non-casting MSB MapPieces/Objects (Gate 1) and synthesizes retail-"
                  "identical single-sided SMD4 shadow meshes from FLVER0 (Gate 2, zero CULL_NONE). "
                  "Toggle live in-mission for instant A/B comparison!");
            }
            bool obj_sh = ms.enable_object_shadows.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Include Objects (Cranes/Towers/Props) [Next Load]", &obj_sh)) {
              ms.enable_object_shadows.store(obj_sh ? 1u : 0u, std::memory_order_relaxed);
            }
            bool rep_sparse = ms.replace_sparse_retail_smd.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Replace Simplified Retail Shadow Meshes (<85% tris) [Next Load]",
                                &rep_sparse)) {
              ms.replace_sparse_retail_smd.store(rep_sparse ? 1u : 0u, std::memory_order_relaxed);
            }
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                  "Replaces simplified retail *_s.smd proxies (<85%% of FLVER0 opaque tris, e.g. "
                  "m060 hallways & rooftop decks) with exact 1:1 FLVER0 shadow geometry.");
            }
            bool prom_recv = ms.promote_shadow_receiver.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Also Promote Shadow Receiver (IsShadowDest) [Next Load]",
                                &prom_recv)) {
              ms.promote_shadow_receiver.store(prom_recv ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::TextDisabled(
                "Gate 1 Promoted: %u MapPieces, %u Objects",
                ms.promoted_map_parts.load(std::memory_order_relaxed),
                ms.promoted_obj_parts.load(std::memory_order_relaxed));
            ImGui::TextDisabled(
                "Gate 2 Synthesized: %u models (%u LODs, %u meshes, %u multi-bone, %u sparse)",
                ms.synth_models.load(std::memory_order_relaxed),
                ms.synth_lods.load(std::memory_order_relaxed),
                ms.synth_meshes.load(std::memory_order_relaxed),
                ms.synth_multibone_models.load(std::memory_order_relaxed),
                ms.replaced_sparse_smds.load(std::memory_order_relaxed));
            ImGui::TextDisabled(
                "Filtered: %u translucent, %u skinned | Failures: %u",
                ms.skipped_translucent_meshes.load(std::memory_order_relaxed),
                ms.skipped_skinned_meshes.load(std::memory_order_relaxed),
                ms.synth_failures.load(std::memory_order_relaxed));
          }
          SliderFloatWithRevert("Cascade 0 Split Scale", bridge->shadow_c0_split_scale,
                                defs.shadow_c0_split_scale.load(std::memory_order_relaxed), 0.25f,
                                2.00f, "%.2fx");
          SliderFloatWithRevert("Cascade Dist Scale", bridge->shadow_cascade_scale,
                                defs.shadow_cascade_scale.load(std::memory_order_relaxed), 1.0f,
                                4.0f, "%.2fx");
          SliderFloatWithRevert("Caster Extrusion (m)", bridge->shadow_caster_extrusion,
                                defs.shadow_caster_extrusion.load(std::memory_order_relaxed), 0.0f,
                                4000.0f, "%.0f m");
          ImGui::Separator();
          ImGui::TextUnformatted("Directional Shadow Bias");
          SliderFloatWithRevert("C0 Bias Scale", bridge->shadow_c0_bias_scale,
                                defs.shadow_c0_bias_scale.load(std::memory_order_relaxed), 0.00f,
                                2.00f, "%.2fx");
          SliderFloatWithRevert("C1+ Bias Scale", bridge->shadow_c1_bias_scale,
                                defs.shadow_c1_bias_scale.load(std::memory_order_relaxed), 0.00f,
                                2.00f, "%.2fx");
          SliderFloatWithRevert("Bias Param A Scale", bridge->shadow_param_a_scale,
                                defs.shadow_param_a_scale.load(std::memory_order_relaxed), 0.00f,
                                2.00f, "%.2fx");
          SliderFloatWithRevert("Bias Param B Scale", bridge->shadow_param_b_scale,
                                defs.shadow_param_b_scale.load(std::memory_order_relaxed), 0.00f,
                                2.00f, "%.2fx");
          SliderFloatWithRevert("GPU DepthBias Scale", bridge->shadow_gpu_depth_bias_scale,
                                defs.shadow_gpu_depth_bias_scale.load(std::memory_order_relaxed),
                                0.00f, 2.00f, "%.2fx");
          SliderFloatWithRevert("GPU SlopeBias Scale", bridge->shadow_gpu_slope_bias_scale,
                                defs.shadow_gpu_slope_bias_scale.load(std::memory_order_relaxed),
                                0.00f, 2.00f, "%.2fx");
          SliderFloatWithRevert("GPU SlopeBias Add", bridge->shadow_gpu_slope_bias_add,
                                defs.shadow_gpu_slope_bias_add.load(std::memory_order_relaxed),
                                -4.0f, 4.0f, "%+.2f");
          ImGui::Separator();
          ImGui::TextUnformatted("Shadow Softness & Contrast");
          int filter_mode = static_cast<int>(
              std::min(bridge->shadow_filter_mode.load(std::memory_order_relaxed), 2u));
          const char* filter_mode_items[] = {"Native 3x3 Bilinear",
                                             "HW 5x5 Tent PCF (Zero-Noise)",
                                             "NVIDIA PCSS (Soft)"};
          if (ImGui::Combo("Shadow Filter Mode", &filter_mode, filter_mode_items,
                           IM_ARRAYSIZE(filter_mode_items))) {
            bridge->shadow_filter_mode.store(static_cast<uint32_t>(filter_mode),
                                             std::memory_order_relaxed);
            bridge->shadow_pcss_enabled.store(filter_mode == 2 ? 1u : 0u,
                                              std::memory_order_relaxed);
          }
          if (filter_mode == 0) {
            bool pcf_sync_grid = bridge->shadow_pcf_sync_grid.load(std::memory_order_relaxed) != 0;
            if (ImGui::Checkbox("Sync 3x3 Bilinear Grid (Fix Sawtooth)", &pcf_sync_grid)) {
              bridge->shadow_pcf_sync_grid.store(pcf_sync_grid ? 1u : 0u,
                                                 std::memory_order_relaxed);
            }
          }
          if (filter_mode != 2) {
            SliderFloatWithRevert("PCF Softness", bridge->shadow_pcf_scale,
                                  defs.shadow_pcf_scale.load(std::memory_order_relaxed), 0.50f,
                                  2.50f, "%.2fx", 0,
                                  filter_mode == 1
                                      ? "HW 5x5 Tent radius scale (1.00x = crisp, 1.50x = softer)"
                                      : "1.00x = exact matched 3x3 bilinear tent");
          }
          SliderFloatWithRevert("Shadow Contrast / Darkness", bridge->shadow_darkness_scale,
                                defs.shadow_darkness_scale.load(std::memory_order_relaxed), 0.00f,
                                2.00f, "%.2fx");
          if (filter_mode == 2) {
            ImGui::Separator();
            ImGui::TextUnformatted("NVIDIA PCSS Soft Shadows");
            int pcss_quality = static_cast<int>(
                bridge->shadow_pcss_quality.load(std::memory_order_relaxed) != 0 ? 1u : 0u);
            const char* pcss_quality_items[] = {"Fast (8+12 HW PCF)", "Smooth (8+20 HW PCF)"};
            if (ImGui::Combo("PCSS Quality", &pcss_quality, pcss_quality_items,
                             IM_ARRAYSIZE(pcss_quality_items))) {
              bridge->shadow_pcss_quality.store(static_cast<uint32_t>(pcss_quality),
                                                std::memory_order_relaxed);
            }
            SliderFloatWithRevert("PCSS Light Size", bridge->shadow_pcss_light_size,
                                  defs.shadow_pcss_light_size.load(std::memory_order_relaxed),
                                  0.0005f, 0.0100f, "%.4f");
            SliderFloatWithRevert("PCSS Penumbra Scale", bridge->shadow_pcss_penumbra_scale,
                                  defs.shadow_pcss_penumbra_scale.load(std::memory_order_relaxed),
                                  0.01f, 1.00f);
            SliderFloatWithRevert("PCSS Max Penumbra", bridge->shadow_pcss_max_radius,
                                  defs.shadow_pcss_max_radius.load(std::memory_order_relaxed),
                                  0.0005f, 0.0150f, "%.4f");
            SliderFloatWithRevert("PCSS Blocker Bias", bridge->shadow_pcss_blocker_bias,
                                  defs.shadow_pcss_blocker_bias.load(std::memory_order_relaxed),
                                  0.0000f, 0.0050f, "%.5f");
          }
          const bool shadow_hook_active =
              bridge->shadow_hook_active.load(std::memory_order_relaxed) != 0;
          if (shadow_hook_active) {
            ImGui::Text("Vanilla Splits: %.1f / %.1f / %.1f / %.1f / %.1f",
                        bridge->shadow_orig_split0.load(std::memory_order_relaxed),
                        bridge->shadow_orig_split1.load(std::memory_order_relaxed),
                        bridge->shadow_orig_split2.load(std::memory_order_relaxed),
                        bridge->shadow_orig_split3.load(std::memory_order_relaxed),
                        bridge->shadow_orig_split4.load(std::memory_order_relaxed));
            ImGui::Text("Active Splits:  %.1f / %.1f / %.1f / %.1f / %.1f",
                        bridge->shadow_active_split0.load(std::memory_order_relaxed),
                        bridge->shadow_active_split1.load(std::memory_order_relaxed),
                        bridge->shadow_active_split2.load(std::memory_order_relaxed),
                        bridge->shadow_active_split3.load(std::memory_order_relaxed),
                        bridge->shadow_active_split4.load(std::memory_order_relaxed));
            ImGui::Text("Single-Cascade Shortcuts/Frame: %u (%s)",
                        bridge->shadow_single_cascade_last_frame.load(std::memory_order_relaxed),
                        force_4c ? "Bypassed" : "Active");
            ImGui::Text("Caster Extrusion: %.0f m -> %.0f m | Culled/Frame: %u",
                        bridge->shadow_orig_extrusion.load(std::memory_order_relaxed),
                        bridge->shadow_active_extrusion.load(std::memory_order_relaxed),
                        bridge->shadow_caster_culled_last_frame.load(std::memory_order_relaxed));
            ImGui::Text("CPU Bias Orig (C0/C1+/A/B): %.5f / %.5f / %.5f / %.5f",
                        bridge->shadow_orig_c0_bias.load(std::memory_order_relaxed),
                        bridge->shadow_orig_c1_bias.load(std::memory_order_relaxed),
                        bridge->shadow_orig_param_a.load(std::memory_order_relaxed),
                        bridge->shadow_orig_param_b.load(std::memory_order_relaxed));
            ImGui::Text("CPU Bias Active (C0/C1+): %.5f / %.5f",
                        bridge->shadow_active_c0_bias.load(std::memory_order_relaxed),
                        bridge->shadow_active_c1_bias.load(std::memory_order_relaxed));
            ImGui::Text("GPU Bias (Const/Slope): %.2f / %.2f",
                        bridge->shadow_gpu_orig_depth_bias.load(std::memory_order_relaxed),
                        bridge->shadow_gpu_orig_slope_bias.load(std::memory_order_relaxed));
            ImGui::Text("Shadow Darkness (c73): %.2f -> %.2f",
                        bridge->shadow_orig_darkness.load(std::memory_order_relaxed),
                        bridge->shadow_active_darkness.load(std::memory_order_relaxed));
            ImGui::Text("PCF Bilinear Grid: %.0f -> %.0f",
                        bridge->shadow_orig_pcf_grid_freq.load(std::memory_order_relaxed),
                        bridge->shadow_active_pcf_grid_freq.load(std::memory_order_relaxed));
          } else {
            ImGui::TextDisabled("Shadow Hook: Waiting for 3D scene...");
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Contact Shadows (Experimental)")) {
          ImGui::PushID("contact_shadows");
          bool cs_enabled = bridge->contact_shadow_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Contact Shadows", &cs_enabled)) {
            bridge->contact_shadow_enabled.store(cs_enabled ? 1u : 0u, std::memory_order_relaxed);
          }
          SliderFloatWithRevert("Strength", bridge->contact_shadow_strength,
                                defs.contact_shadow_strength.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("Ray Length (m)", bridge->contact_shadow_length,
                                defs.contact_shadow_length.load(std::memory_order_relaxed), 0.5f,
                                15.0f);
          SliderFloatWithRevert("Dist Scale", bridge->contact_shadow_dist_scale,
                                defs.contact_shadow_dist_scale.load(std::memory_order_relaxed),
                                0.0f, 0.10f, "%.3f");
          SliderFloatWithRevert("Thickness (m)", bridge->contact_shadow_thickness,
                                defs.contact_shadow_thickness.load(std::memory_order_relaxed),
                                0.05f, 2.5f);
          SliderFloatWithRevert("Depth Bias (m)", bridge->contact_shadow_bias,
                                defs.contact_shadow_bias.load(std::memory_order_relaxed), 0.005f,
                                0.25f, "%.3f");
          SliderIntWithRevert("Steps", bridge->contact_shadow_steps,
                              defs.contact_shadow_steps.load(std::memory_order_relaxed), 8, 32);
          bool cs_flip_sun = bridge->contact_shadow_flip_sun.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Flip Sun Dir", &cs_flip_sun)) {
            bridge->contact_shadow_flip_sun.store(cs_flip_sun ? 1u : 0u, std::memory_order_relaxed);
          }
          const bool sun_locked = bridge->sun_dir_locked.load(std::memory_order_relaxed) != 0;
          if (sun_locked) {
            const float sx = bridge->sun_dir_world_x.load(std::memory_order_relaxed);
            const float sy = bridge->sun_dir_world_y.load(std::memory_order_relaxed);
            const float sz = bridge->sun_dir_world_z.load(std::memory_order_relaxed);
            const bool cs_applied =
                bridge->contact_shadow_applied.load(std::memory_order_relaxed) != 0;
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                               "Sun Dir: Locked (%.2f, %.2f, %.2f) | %s", sx, sy, sz,
                               cs_applied ? "Applied" : "Idle");
          } else {
            ImGui::TextDisabled("Sun Dir: Searching...");
          }
          ImGui::PopID();
        }
        ImGui::EndTabItem();
      }

      // ==================== WATER ====================
      if (ImGui::BeginTabItem("Water")) {
        ImGui::PushID("water_tab");
        if (ImGui::CollapsingHeader("Surface Waves, Normals & Distortion",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          SliderFloatWithRevert("Surface Distortion / Wave Strength",
                                bridge->water_normal_strength,
                                defs.water_normal_strength.load(std::memory_order_relaxed), 0.0f,
                                2.50f, "%.2fx");
          ImGui::SetItemTooltip(
              "Scales AC:FA's 3-octave scrolling ocean normal map (tf2). Controls both scrolling "
              "wave relief and how strongly waves distort planar reflections & refraction.");

          int water_aniso = static_cast<int>(
              std::min(bridge->water_aniso_mode.load(std::memory_order_relaxed), 4u));
          const char* water_aniso_items[] = {
              "Off (1x Trilinear — Smoothest)",
              "2x Anisotropic (Balanced Default)",
              "4x Anisotropic (Crisper Waves)",
              "8x Anisotropic (Sharp / More Shimmer)",
              "16x Anisotropic (Raw PC Override)",
          };
          if (ImGui::Combo("Wave Normal Filtering", &water_aniso, water_aniso_items, 5)) {
            bridge->water_aniso_mode.store(static_cast<uint32_t>(water_aniso),
                                           std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Controls anisotropic filtering exclusively on the scrolling ocean normal map (tf2). "
              "2x-4x preserves authentic scrolling ripples at grazing angles without 16x AF "
              "salt-and-pepper aliasing.");

          SliderFloatWithRevert("Wave Normal Mip Bias", bridge->water_normal_mip_bias,
                                defs.water_normal_mip_bias.load(std::memory_order_relaxed), -1.50f,
                                2.50f, "%+.2f");
          ImGui::SetItemTooltip(
              "Shifts water normal map mip selection. Negative = sharper fine scrolling ripples; "
              "positive = calmer, smoother distant swells.");

          SliderFloatWithRevert("Resolution Mip Compensation", bridge->water_res_mip_comp,
                                defs.water_res_mip_comp.load(std::memory_order_relaxed), 0.0f,
                                1.0f, "%.2f");
          ImGui::SetItemTooltip(
              "Compensates wave normal mip gradients for PC render resolution vs Xbox 360 720p "
              "(0.0 = raw PC resolution detail, 1.0 = exact 720p wave mip filtering).");

          SliderFloatWithRevert("Sun Specular Glint Scale", bridge->water_spec_scale,
                                defs.water_spec_scale.load(std::memory_order_relaxed), 0.0f, 3.0f,
                                "%.2fx");
          ImGui::SetItemTooltip("Scales direct sunlight specular highlights on ocean waves.");

          bool ggx_water = bridge->ggx_water_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("GGX Water Sun Specular", &ggx_water)) {
            bridge->ggx_water_enabled.store(ggx_water ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Replaces vanilla Blinn-Phong sun glint on water with physical GGX specular.");
        }

        if (ImGui::CollapsingHeader("Planar Reflections & Fresnel Balance",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          SliderFloatWithRevert("Planar Reflection Blend (Fresnel Scale)",
                                bridge->water_fresnel_scale,
                                defs.water_fresnel_scale.load(std::memory_order_relaxed), 0.0f,
                                2.0f, "%.2fx");
          ImGui::SetItemTooltip(
              "Scales the Fresnel blend factor between AC:FA's scrolling water surface and the "
              "planar reflection. Lowering this stops planar reflections from overriding the "
              "water's scrolling surface without darkening the ocean.");

          SliderFloatWithRevert("Fresnel Angle Falloff (Power)", bridge->water_fresnel_power,
                                defs.water_fresnel_power.load(std::memory_order_relaxed), 0.25f,
                                3.0f, "%.2fx");
          ImGui::SetItemTooltip(
              "Multiplies AC:FA's water Fresnel exponent (c185). Higher values reduce planar "
              "reflections when looking straight down while keeping strong reflections toward the "
              "horizon.");

          SliderFloatWithRevert("Planar Reflection Brightness", bridge->water_planar_refl_strength,
                                defs.water_planar_refl_strength.load(std::memory_order_relaxed),
                                0.0f, 2.0f, "%.2fx");
          ImGui::SetItemTooltip("Directly scales the brightness of the planar reflection (tf5).");

          SliderFloatWithRevert("Underwater / Refraction Brightness", bridge->water_refract_strength,
                                defs.water_refract_strength.load(std::memory_order_relaxed), 0.0f,
                                2.0f, "%.2fx");
          ImGui::SetItemTooltip(
              "Scales AC:FA's underwater/refraction color pass (tf6) blended beneath the waves.");

          ImGui::Separator();
          bool pr_half =
              bridge->planar_reflection_half_res.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Half-Res Planar Reflections (640x360, restart)", &pr_half)) {
            bridge->planar_reflection_half_res.store(pr_half ? 1u : 0u,
                                                     std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Upgrades AC:FA's native planar water reflection targets from 512x288 to 640x360 "
              "(exact half internal resolution: 960x540 @ 1080p, 1280x720 @ 1440p, 1920x1080 @ "
              "4K).");

          bool pr_all_mp =
              bridge->planar_reflect_all_mappieces.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Reflect All MapPieces & Objects in Planar Pass (live A/B)",
                              &pr_all_mp)) {
            bridge->planar_reflect_all_mappieces.store(pr_all_mp ? 1u : 0u,
                                                       std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Promotes all visible non-water MapPieces, Buildings/Objects, and Enemies into "
              "AC:FA's planar water reflection pass.");

          const uint32_t pr_w =
              bridge->planar_reflection_active_w.load(std::memory_order_relaxed);
          const uint32_t pr_h =
              bridge->planar_reflection_active_h.load(std::memory_order_relaxed);
          const uint32_t pr_mp =
              bridge->planar_promoted_map_parts.load(std::memory_order_relaxed);
          const uint32_t iw = bridge->perf_internal_w.load(std::memory_order_relaxed);
          const uint32_t ih = bridge->perf_internal_h.load(std::memory_order_relaxed);
          if (pr_w > 0u && pr_h > 0u) {
            const uint32_t host_pr_w = (iw > 0u) ? ((pr_w * iw) / 1280u) : pr_w;
            const uint32_t host_pr_h = (ih > 0u) ? ((pr_h * ih) / 720u) : pr_h;
            ImGui::TextColored(
                ImVec4(0.35f, 0.92f, 1.0f, 1.0f),
                "Planar RT: %ux%u guest (%ux%u host) | +%u parts promoted", pr_w, pr_h, host_pr_w,
                host_pr_h, pr_mp);
          }

          const bool viewing_planar = (debug_view == 25);
          if (ImGui::Button(viewing_planar ? "Exit Planar Reflection Debug View"
                                           : "Preview Planar Reflection Buffer (View 25)")) {
            debug_view = viewing_planar ? 0 : 25;
            bridge->debug_view.store(static_cast<uint32_t>(debug_view),
                                     std::memory_order_relaxed);
          }
        }

        if (ImGui::CollapsingHeader("3D Water Tessellation (Experimental)")) {
          bool water_tess = bridge->water_tess_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Dynamic 3D Water Tessellation (Gerstner Waves)", &water_tess)) {
            bridge->water_tess_enabled.store(water_tess ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Hardware-tessellates AC:FA's flat ocean plane into 4-octave 3D trochoidal "
              "Gerstner swells with physical wave height.");
          if (water_tess) {
            SliderFloatWithRevert("Ocean Wave Height (m)", bridge->water_wave_height,
                                  defs.water_wave_height.load(std::memory_order_relaxed), 0.0f,
                                  1.5f, "%.2f m");
          }
        }

        ImGui::Separator();
        if (ImGui::Button("Reset Water Settings to Defaults")) {
          bridge->water_aniso_mode.store(defs.water_aniso_mode.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
          bridge->water_normal_strength.store(
              defs.water_normal_strength.load(std::memory_order_relaxed),
              std::memory_order_relaxed);
          bridge->water_normal_mip_bias.store(
              defs.water_normal_mip_bias.load(std::memory_order_relaxed),
              std::memory_order_relaxed);
          bridge->water_res_mip_comp.store(
              defs.water_res_mip_comp.load(std::memory_order_relaxed), std::memory_order_relaxed);
          bridge->water_planar_refl_strength.store(
              defs.water_planar_refl_strength.load(std::memory_order_relaxed),
              std::memory_order_relaxed);
          bridge->water_fresnel_power.store(
              defs.water_fresnel_power.load(std::memory_order_relaxed), std::memory_order_relaxed);
          bridge->water_fresnel_scale.store(
              defs.water_fresnel_scale.load(std::memory_order_relaxed), std::memory_order_relaxed);
          bridge->water_refract_strength.store(
              defs.water_refract_strength.load(std::memory_order_relaxed),
              std::memory_order_relaxed);
          bridge->water_spec_scale.store(defs.water_spec_scale.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
          bridge->ggx_water_enabled.store(defs.ggx_water_enabled.load(std::memory_order_relaxed),
                                          std::memory_order_relaxed);
          bridge->planar_reflection_half_res.store(
              defs.planar_reflection_half_res.load(std::memory_order_relaxed),
              std::memory_order_relaxed);
          bridge->planar_reflect_all_mappieces.store(
              defs.planar_reflect_all_mappieces.load(std::memory_order_relaxed),
              std::memory_order_relaxed);
          bridge->water_tess_enabled.store(
              defs.water_tess_enabled.load(std::memory_order_relaxed), std::memory_order_relaxed);
          bridge->water_wave_height.store(defs.water_wave_height.load(std::memory_order_relaxed),
                                          std::memory_order_relaxed);
        }
        ImGui::PopID();
        ImGui::EndTabItem();
      }

      // ==================== MISC EFFECTS ====================
      if (ImGui::BeginTabItem("Misc Effects")) {
        ImGui::PushID("motion_blur");
        if (ImGui::CollapsingHeader("Smooth Particle & Alpha-Card Filtering",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("sfx_upsample");
          bool sfx_up_on = bridge->sfx_upsample_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Enable Bicubic Smooth Filtering (Particles & Alpha-Card Lights)",
                              &sfx_up_on)) {
            bridge->sfx_upsample_enabled.store(sfx_up_on ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Applies magnification-gated 4-tap Cubic B-Spline upsampling to low-res 3D "
                "explosion flipbooks, smoke, flares, and hand-placed alpha-card light textures "
                "(zero ringing/dark halos; never touches HUD, fonts, or opaque world geometry).");
          }
          if (sfx_up_on) {
            int sfx_mode = static_cast<int>(
                std::min(bridge->sfx_upsample_mode.load(std::memory_order_relaxed), 1u));
            const char* sfx_mode_items[] = {
                "Cubic B-Spline (Zero-Ring Silky Smooth)",
                "Balanced Smooth (Detail-Preserving)",
            };
            if (ImGui::Combo("Filter Kernel", &sfx_mode, sfx_mode_items, 2)) {
              bridge->sfx_upsample_mode.store(static_cast<uint32_t>(sfx_mode),
                                              std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Smooth Strength", bridge->sfx_upsample_strength,
                                  defs.sfx_upsample_strength.load(std::memory_order_relaxed), 0.0f,
                                  1.0f);
            if (sfx_mode == 1) {
              SliderFloatWithRevert("Detail Preserve", bridge->sfx_upsample_detail,
                                    defs.sfx_upsample_detail.load(std::memory_order_relaxed), 0.0f,
                                    0.65f);
            }
            SliderFloatWithRevert("Magnification Gate (tx/px)", bridge->sfx_upsample_max_footprint,
                                  defs.sfx_upsample_max_footprint.load(std::memory_order_relaxed),
                                  0.25f, 4.0f);
            ImGui::Text("Smoothed 3D Particle/Alpha-Card Draws/Frame: %u",
                        bridge->sfx_upsample_draws_this_frame.load(std::memory_order_relaxed));
          }
          ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Landscape Tessellation (Terrain Only)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          bool tess_on = bridge->terrain_tess_enabled.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Enable Hardware Landscape Tessellation", &tess_on)) {
            bridge->terrain_tess_enabled.store(tess_on ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Distance-adaptive D3D12 hardware VS->HS->DS tessellation + Phong silhouette "
                "smoothing + crack-free relief targeted strictly at mountains, dunes, cliffs, and "
                "terrain (excludes buildings, bridges, skyboxes, water, and mechs).");
          }
          if (tess_on) {
            ImGui::Indent();
            float max_tf = bridge->terrain_tess_max_factor.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Max Tessellation Factor", &max_tf, 2.0f, 32.0f, "%.0fx")) {
              bridge->terrain_tess_max_factor.store(max_tf, std::memory_order_relaxed);
            }
            float target_px = bridge->terrain_tess_target_px.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Target Triangle Size (px)", &target_px, 6.0f, 32.0f,
                                   "%.0f px")) {
              bridge->terrain_tess_target_px.store(target_px, std::memory_order_relaxed);
            }
            float phong = bridge->terrain_tess_phong_alpha.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Silhouette Curvature (Phong)", &phong, 0.0f, 1.0f, "%.2f")) {
              bridge->terrain_tess_phong_alpha.store(phong, std::memory_order_relaxed);
            }
            float disp_amp = bridge->terrain_tess_disp_amp.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Surface Relief Amplitude (m)", &disp_amp, 0.0f, 3.0f,
                                   "%.2f m")) {
              bridge->terrain_tess_disp_amp.store(disp_amp, std::memory_order_relaxed);
            }
            float tex_rel = bridge->terrain_tess_tex_relief.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Texture Micro-Relief", &tex_rel, 0.0f, 1.0f, "%.2f")) {
              bridge->terrain_tess_tex_relief.store(tex_rel, std::memory_order_relaxed);
            }
            float min_ext = bridge->terrain_tess_min_extent.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Terrain Tile Min Extent (m)", &min_ext, 100.0f, 1000.0f,
                                   "%.0f m")) {
              bridge->terrain_tess_min_extent.store(min_ext, std::memory_order_relaxed);
            }
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                  "Minimum horizontal extent for generic Default/Bumpmap meshes to qualify as "
                  "terrain. Raise if any large sloped structure gets tessellated; lower to catch "
                  "smaller hills. Explicit terrain materials (MultiGround/snow/desert) always "
                  "qualify.");
            }
            bool shadow_sub =
                bridge->terrain_tess_shadow_subdiv.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Align VSM/DXR Terrain Shadow Silhouettes (2x Phong)",
                                &shadow_sub)) {
              bridge->terrain_tess_shadow_subdiv.store(shadow_sub ? 1u : 0u,
                                                       std::memory_order_relaxed);
            }
            bool wire = bridge->terrain_tess_wireframe.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Terrain Wireframe Overlay (Diagnostic)", &wire)) {
              bridge->terrain_tess_wireframe.store(wire ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::Text("Terrain Cache: %u submeshes | Active/Frame: %u draws, %u patches | IBs: %u",
                        bridge->terrain_tess_registered_meshes.load(std::memory_order_relaxed),
                        bridge->terrain_tess_draws_last_frame.load(std::memory_order_relaxed),
                        bridge->terrain_tess_patches_last_frame.load(std::memory_order_relaxed),
                        bridge->terrain_tess_cached_ibs.load(std::memory_order_relaxed));
            ImGui::Unindent();
          }
        }
        if (ImGui::CollapsingHeader("Mesh LOD & Pop-In", ImGuiTreeNodeFlags_DefaultOpen)) {
          auto& lod_state = GetMeshLodState();
          bool disable_mesh_lod = lod_state.disable_mesh_lod.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Mesh LODs & Pop-In (Main + Reflections)",
                              &disable_mesh_lod)) {
            lod_state.disable_mesh_lod.store(disable_mesh_lod ? 1u : 0u,
                                             std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Forces main & reflection model slots (0, 1) to LOD 0 (with fallback to lowest "
                "existing LOD 1..3 if LOD 0 is null) and disables distance pop-out. Also prevents "
                "LOD1/LOD2 low-res _l texture swaps and Bumpmap->Default shader downgrades.");
          }
          bool disable_shadow_lod =
              lod_state.disable_shadow_lod.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Disable Shadow Mesh LODs & Pop-In", &disable_shadow_lod)) {
            lod_state.disable_shadow_lod.store(disable_shadow_lod ? 1u : 0u,
                                               std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Forces shadow caster slot (slot 3) to highest existing LOD (0 with null-LOD0 "
                "fallback) and disables shadow-slot distance pop-out.");
          }
          ImGui::Text("LOD Overrides/Frame: Main/Refl %u | Shadow %u | Non-LOD0 Fallback %u",
                      lod_state.main_override_last_frame.load(std::memory_order_relaxed),
                      lod_state.shadow_override_last_frame.load(std::memory_order_relaxed),
                      lod_state.fallback_non_lod0_last_frame.load(std::memory_order_relaxed));
        }

        if (ImGui::CollapsingHeader("Motion Blur", ImGuiTreeNodeFlags_DefaultOpen)) {
          bool disable_mb = bridge->disable_motion_blur.load(std::memory_order_relaxed) != 0;
          bool disable_zb = bridge->disable_zoom_blur.load(std::memory_order_relaxed) != 0;
          bool disable_sb = bridge->disable_sfx_blur.load(std::memory_order_relaxed) != 0;
          bool disable_all_mb = disable_mb && disable_zb && disable_sb;
          if (ImGui::Checkbox("Disable All Motion Blur", &disable_all_mb)) {
            const uint32_t val = disable_all_mb ? 1u : 0u;
            bridge->disable_motion_blur.store(val, std::memory_order_relaxed);
            bridge->disable_zoom_blur.store(val, std::memory_order_relaxed);
            bridge->disable_sfx_blur.store(val, std::memory_order_relaxed);
            disable_mb = disable_zb = disable_sb = disable_all_mb;
          }
          ImGui::Indent();
          const bool temporal_aa_mb =
              (bridge->upscaler_backend.load(std::memory_order_relaxed) != 0u) ||
              (bridge->rubicon_aa_enabled.load(std::memory_order_relaxed) != 0u) ||
              (bridge->rubicon_sr_upscale_active.load(std::memory_order_relaxed) != 0u);
          if (ImGui::Checkbox("Camera Motion Blur (CameraBlur)", &disable_mb)) {
            bridge->disable_motion_blur.store(disable_mb ? 1u : 0u, std::memory_order_relaxed);
          }
          if (temporal_aa_mb && !disable_mb) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
                               "(Auto-disabled by Temporal AA / Upscaler)");
            if (ImGui::IsItemHovered()) {
              ImGui::SetTooltip(
                  "CameraBlur smears discrete multi-tap copies into scene color before DLSS/DLAA, "
                  "FSR, XeSS, and RUBICON-SR/AA, causing compounded stepped ghosting trails. It is "
                  "automatically suppressed whenever any temporal AA or upscaler is active.");
            }
          }
          if (ImGui::Checkbox("Boost Radial Blur (ZoomBlur)", &disable_zb)) {
            bridge->disable_zoom_blur.store(disable_zb ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::Checkbox("SFX Radial/Boost Blur (Sfx_Blur)", &disable_sb)) {
            bridge->disable_sfx_blur.store(disable_sb ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::Unindent();
        }

        if (ImGui::CollapsingHeader("Depth of Field", ImGuiTreeNodeFlags_DefaultOpen)) {
          bool disable_dof = bridge->disable_dof.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Disable Depth of Field (DoF + Mirage)", &disable_dof)) {
            bridge->disable_dof.store(disable_dof ? 1u : 0u, std::memory_order_relaxed);
          }
        }

        if (ImGui::CollapsingHeader("Film Grain", ImGuiTreeNodeFlags_DefaultOpen)) {
          bool disable_fg = bridge->disable_film_grain.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Disable Film Grain (OldFilm Noise)", &disable_fg)) {
            bridge->disable_film_grain.store(disable_fg ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Disables the OldFilm film grain overlay (PS c69.z) in HDR_FinalScenePassMulti* "
                "with mean-exposure compensation (PS c71/c72) to preserve original brightness "
                "and color grading.");
          }
        }

        ImGui::Separator();
        ImGui::Text("Suppressed/Frame: Cam %u | Zoom %u | Sfx %u | DoF %u | Grain %u",
                    bridge->motion_blur_draws_suppressed.load(std::memory_order_relaxed),
                    bridge->zoom_blur_draws_suppressed.load(std::memory_order_relaxed),
                    bridge->sfx_blur_draws_suppressed.load(std::memory_order_relaxed),
                    bridge->dof_draws_suppressed.load(std::memory_order_relaxed),
                    bridge->film_grain_draws_suppressed.load(std::memory_order_relaxed));
        ImGui::PopID();
        ImGui::EndTabItem();
      }

      // ==================== MUSIC ====================
      if (ImGui::BeginTabItem("Music")) {
        DrawMusicTabContent();
        ImGui::EndTabItem();
      }

      // ==================== DEBUG ====================
      if (ImGui::BeginTabItem("Debug")) {
        if (ImGui::Combo("Debug View", &debug_view, kDebugViewNames.data(),
                         static_cast<int>(kDebugViewNames.size()))) {
          bridge->debug_view.store(static_cast<uint32_t>(debug_view), std::memory_order_relaxed);
          if ((debug_view == 10 || debug_view == 13 || debug_view == 15 || debug_view == 18 ||
               debug_view == 21 || debug_view == 26) &&
              bridge->split_pos.load(std::memory_order_relaxed) >= 0.99f) {
            bridge->split_pos.store(0.5f, std::memory_order_relaxed);
          }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(F8 to cycle)");

        SliderFloatWithRevert("Split Wipe", bridge->split_pos,
                              defs.split_pos.load(std::memory_order_relaxed), 0.0f, 1.0f);

        if (debug_view == 14) {
          int vf_diag = static_cast<int>(bridge->volfog_debug_mode.load(std::memory_order_relaxed));
          if (vf_diag < 0 || vf_diag >= static_cast<int>(kVolFogDiagNames.size())) {
            vf_diag = 0;
          }
          if (ImGui::Combo("VolFog Diag", &vf_diag, kVolFogDiagNames.data(),
                           static_cast<int>(kVolFogDiagNames.size()))) {
            bridge->volfog_debug_mode.store(static_cast<uint32_t>(vf_diag),
                                            std::memory_order_relaxed);
          }
          const uint32_t t_csm = bridge->volfog_csm_status.load(std::memory_order_relaxed);
          const uint32_t t_proj = bridge->volfog_csm_proj_ok.load(std::memory_order_relaxed);
          const uint32_t t_reg = bridge->volfog_cam_reg.load(std::memory_order_relaxed);
          const float t_cx = bridge->volfog_cam_x.load(std::memory_order_relaxed);
          const float t_cy = bridge->volfog_cam_y.load(std::memory_order_relaxed);
          const float t_cz = bridge->volfog_cam_z.load(std::memory_order_relaxed);
          const float t_sfwd = bridge->volfog_sun_fwd.load(std::memory_order_relaxed);
          const char* t_csm_str = (t_csm == 1u)   ? "LiveGPU"
                                  : (t_csm == 4u) ? "LiveCPU"
                                  : (t_csm == 2u) ? "Cached"
                                  : (t_csm == 3u) ? "NoAtlas"
                                                  : "None";
          const ImVec4 status_col = (t_proj != 0u && (t_reg == 8u || t_reg == 999u))
                                        ? ImVec4(0.35f, 1.0f, 0.45f, 1.0f)
                                        : ImVec4(1.0f, 0.45f, 0.25f, 1.0f);
          char t_reg_buf[16];
          if (t_reg == 999u) {
            std::snprintf(t_reg_buf, sizeof(t_reg_buf), "CPU");
          } else {
            std::snprintf(t_reg_buf, sizeof(t_reg_buf), "c%u", t_reg);
          }
          ImGui::TextColored(status_col,
                             "CSM: %s | Proj: %s | Reg: %s | Cam (%.0f,%.0f,%.0f) | SunFwd %.2f",
                             t_csm_str, t_proj ? "OK" : "MISS", t_reg_buf, t_cx, t_cy, t_cz,
                             t_sfwd);
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Depth & Camera Planes");
        int depth_mode =
            static_cast<int>(bridge->depth_reversed_mode.load(std::memory_order_relaxed));
        if (depth_mode < 0 || depth_mode >= static_cast<int>(kDepthZModeNames.size())) {
          depth_mode = 0;
        }
        if (ImGui::Combo("Depth Z Mode", &depth_mode, kDepthZModeNames.data(),
                         static_cast<int>(kDepthZModeNames.size()))) {
          bridge->depth_reversed_mode.store(static_cast<uint32_t>(depth_mode),
                                            std::memory_order_relaxed);
        }
        const bool detected_reversed =
            bridge->detected_reversed_z.load(std::memory_order_relaxed) != 0;
        ImGui::Text("Auto-Detected Z: %s", detected_reversed ? "Reversed-Z" : "Standard-Z");

        bool auto_planes = bridge->auto_camera_planes.load(std::memory_order_relaxed) != 0;
        if (ImGui::Checkbox("Auto Camera Planes", &auto_planes)) {
          bridge->auto_camera_planes.store(auto_planes ? 1u : 0u, std::memory_order_relaxed);
        }
        const bool pair_locked = bridge->camera_pair_locked.load(std::memory_order_relaxed) != 0;
        const float auto_near = bridge->auto_near.load(std::memory_order_relaxed);
        const float auto_far = bridge->auto_far.load(std::memory_order_relaxed);
        const float auto_vfov = bridge->auto_vfov_deg.load(std::memory_order_relaxed);
        const uint32_t locked_reg = bridge->active_matrix_reg.load(std::memory_order_relaxed);
        if (pair_locked) {
          ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                             "Locked: c%u | Near %.2f | Far %.0f | VFOV %.1f", locked_reg,
                             auto_near, auto_far, auto_vfov);
        } else {
          ImGui::TextDisabled("Unlocked | Near %.2f | Far %.0f | VFOV %.1f", auto_near, auto_far,
                              auto_vfov);
        }

        DragFloatWithRevert("Near", bridge->depth_near,
                            defs.depth_near.load(std::memory_order_relaxed), 0.05f, 0.01f, 100.0f);
        DragFloatWithRevert("Far", bridge->depth_far,
                            defs.depth_far.load(std::memory_order_relaxed), 10.0f, 1.0f, 100000.0f,
                            "%.1f");
        SliderFloatWithRevert("Vis Scale", bridge->depth_vis_scale,
                              defs.depth_vis_scale.load(std::memory_order_relaxed), 1.0f, 2000.0f,
                              "%.1f", ImGuiSliderFlags_Logarithmic);

        bool decode_7e3 = bridge->decode_scene_7e3.load(std::memory_order_relaxed) != 0;
        if (ImGui::Checkbox("Decode 7e3 HDR (View 6)", &decode_7e3)) {
          bridge->decode_scene_7e3.store(decode_7e3 ? 1u : 0u, std::memory_order_relaxed);
        }
        SliderFloatWithRevert("Shadow Map Contrast (View 5)", bridge->shadow_contrast,
                              defs.shadow_contrast.load(std::memory_order_relaxed), 1.0f, 100.0f,
                              "%.1f");

        ImGui::Separator();
        ImGui::TextUnformatted("3D Grid / Camera Matrix");
        const uint32_t cand_count =
            bridge->matrix_candidate_count.load(std::memory_order_relaxed);
        const int max_cand = cand_count > 0 ? static_cast<int>(cand_count - 1) : 0;
        SliderIntWithRevert("Matrix Candidate", bridge->matrix_candidate_index,
                            defs.matrix_candidate_index.load(std::memory_order_relaxed), 0,
                            max_cand);
        const uint32_t active_reg = bridge->active_matrix_reg.load(std::memory_order_relaxed);
        const bool active_valid = bridge->active_matrix_valid.load(std::memory_order_relaxed) != 0;
        ImGui::Text("Active Matrix: VS c%u (%s, %u candidates)", active_reg,
                    active_valid ? "Valid" : "None", cand_count);

        bool transpose = bridge->matrix_transpose.load(std::memory_order_relaxed) != 0;
        if (ImGui::Checkbox("Transpose Matrix", &transpose)) {
          bridge->matrix_transpose.store(transpose ? 1u : 0u, std::memory_order_relaxed);
        }

        SliderFloatWithRevert("Grid Scale", bridge->grid_scale,
                              defs.grid_scale.load(std::memory_order_relaxed), 0.5f, 200.0f,
                              "%.1f", ImGuiSliderFlags_Logarithmic);

        ImGui::Separator();
        if (ImGui::Button("Dump Frame + Perf (F9)")) {
          bridge->request_frame_dump.store(1u, std::memory_order_relaxed);
          bridge->request_perf_dump.store(1u, std::memory_order_relaxed);
        }
        const uint32_t dumps_written = bridge->dump_completed_count.load(std::memory_order_relaxed);
        ImGui::Text("Dumps written: %u (out/acfa_frame_dump.txt + acfa_perf_profile.txt)", dumps_written);

        ImGui::Separator();
        if (ImGui::CollapsingHeader("Live Telemetry", ImGuiTreeNodeFlags_DefaultOpen)) {
          const uint64_t frame_idx = bridge->frame_index.load(std::memory_order_relaxed);
          const uint32_t draws = bridge->draws_this_frame.load(std::memory_order_relaxed);
          const uint32_t resolves = bridge->resolves_this_frame.load(std::memory_order_relaxed);
          const uint32_t depth_addr = bridge->scene_depth_addr.load(std::memory_order_relaxed);
          const uint32_t depth_w = bridge->scene_depth_w.load(std::memory_order_relaxed);
          const uint32_t depth_h = bridge->scene_depth_h.load(std::memory_order_relaxed);
          const uint32_t depth_fmt = bridge->scene_depth_fmt.load(std::memory_order_relaxed);
          const uint32_t color_addr = bridge->scene_color_addr.load(std::memory_order_relaxed);
          const uint32_t color_w = bridge->scene_color_w.load(std::memory_order_relaxed);
          const uint32_t color_h = bridge->scene_color_h.load(std::memory_order_relaxed);
          const uint32_t color_fmt = bridge->scene_color_fmt.load(std::memory_order_relaxed);
          const uint32_t s0_addr = bridge->shadow0_addr.load(std::memory_order_relaxed);
          const uint32_t s0_w = bridge->shadow0_w.load(std::memory_order_relaxed);
          const uint32_t s0_h = bridge->shadow0_h.load(std::memory_order_relaxed);
          const uint32_t s1_addr = bridge->shadow1_addr.load(std::memory_order_relaxed);
          const uint32_t s1_w = bridge->shadow1_w.load(std::memory_order_relaxed);
          const uint32_t s1_h = bridge->shadow1_h.load(std::memory_order_relaxed);

          ImGui::Text("Frame #: %llu", static_cast<unsigned long long>(frame_idx));
          ImGui::Text("Draws / Resolves: %u / %u", draws, resolves);
          ImGui::Text("Scene Depth: 0x%08X %ux%u fmt %u", depth_addr, depth_w, depth_h, depth_fmt);
          ImGui::Text("Scene Color: 0x%08X %ux%u fmt %u", color_addr, color_w, color_h, color_fmt);
          ImGui::Text("Shadow 0: 0x%08X %ux%u", s0_addr, s0_w, s0_h);
          ImGui::Text("Shadow 1: 0x%08X %ux%u", s1_addr, s1_w, s1_h);
          if (bridge->rubicon_aa_enabled.load(std::memory_order_relaxed) != 0) {
            const bool sr_up =
                bridge->rubicon_sr_upscale_active.load(std::memory_order_relaxed) != 0;
            const bool aa_app =
                bridge->rubicon_aa_applied_this_frame.load(std::memory_order_relaxed) != 0;
            const uint32_t in_w = bridge->rubicon_aa_width.load(std::memory_order_relaxed);
            const uint32_t in_h = bridge->rubicon_aa_height.load(std::memory_order_relaxed);
            const uint32_t out_w = bridge->rubicon_sr_out_width.load(std::memory_order_relaxed);
            const uint32_t out_h = bridge->rubicon_sr_out_height.load(std::memory_order_relaxed);
            const uint32_t dyn_draws = bridge->rubicon_sr_dyn_draws.load(std::memory_order_relaxed);
            const bool pre_hud =
                bridge->rubicon_sr_pre_hud_captured.load(std::memory_order_relaxed) != 0;
            ImGui::Text("RUBICON-SR: %s %ux%u->%ux%u | DynMVs: %u | PreHUD: %s",
                        aa_app ? (sr_up ? "Upscale" : "NativeAA") : "Idle", in_w, in_h, out_w,
                        out_h, dyn_draws, pre_hud ? "Yes" : "No");
          }
        }
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Profiler")) {
        const float gpu_avg = bridge->gpu_frame_ms_avg.load(std::memory_order_relaxed);
        const float gpu_p95 = bridge->gpu_frame_ms_p95.load(std::memory_order_relaxed);
        const float eng_tot = bridge->perf_engine_total_ms.load(std::memory_order_relaxed);
        const float fx_tot = bridge->perf_fx_total_ms.load(std::memory_order_relaxed);
        const float wall_ms = bridge->perf_cpu_frame_ms.load(std::memory_order_relaxed);
        const float cmd_ms = bridge->perf_cpu_cmd_proc_ms.load(std::memory_order_relaxed);
        const float wait_ms = bridge->perf_cpu_fence_wait_ms.load(std::memory_order_relaxed);
        const float sleep_ms = bridge->cpu_reflex_sleep_ms.load(std::memory_order_relaxed);
        const float replay_wait_ms = bridge->cpu_replay_wait_ms.load(std::memory_order_relaxed);
        const uint32_t draws = bridge->draws_this_frame.load(std::memory_order_relaxed);
        const uint32_t resolves = bridge->resolves_this_frame.load(std::memory_order_relaxed);
        const uint32_t subs = bridge->perf_submissions_per_frame.load(std::memory_order_relaxed);
        const uint32_t stalls = bridge->perf_fence_stalls_per_frame.load(std::memory_order_relaxed);
        const uint32_t rbs = bridge->perf_readbacks_per_frame.load(std::memory_order_relaxed);
        const uint32_t oqs =
            bridge->perf_occlusion_queries_per_frame.load(std::memory_order_relaxed);
        const uint32_t barriers = bridge->perf_barriers_per_frame.load(std::memory_order_relaxed);
        const uint32_t msaa = bridge->perf_msaa_samples.load(std::memory_order_relaxed);
        const uint32_t iw = bridge->perf_internal_w.load(std::memory_order_relaxed);
        const uint32_t ih = bridge->perf_internal_h.load(std::memory_order_relaxed);
        const bool valid = bridge->perf_profiler_valid.load(std::memory_order_relaxed) != 0u;

        if (!valid) {
          ImGui::TextDisabled("Waiting for GPU timestamp frames...");
        } else {
          constexpr float kBudget60 = 16.6667f;
          const ImVec4 budget_col = (gpu_p95 < 13.0f)
                                        ? ImVec4(0.35f, 0.95f, 0.45f, 1.0f)
                                        : ((gpu_p95 < 15.5f)
                                               ? ImVec4(0.95f, 0.85f, 0.25f, 1.0f)
                                               : ImVec4(1.0f, 0.35f, 0.30f, 1.0f));
          ImGui::TextColored(budget_col, "GPU Avg: %.2f ms | P95: %.2f ms (%.0f%% of 16.67 ms)",
                             gpu_avg, gpu_p95, gpu_p95 / kBudget60 * 100.0f);
          ImGui::Text("Frame Wall: %.2f ms (%.1f FPS) | Internal: %ux%u | MSAA: %ux", wall_ms,
                      wall_ms > 0.01f ? 1000.0f / wall_ms : 0.0f, iw, ih, msaa);
          ImGui::Text("Engine GPU: %.2f ms | Visual FX GPU: %.2f ms", eng_tot, fx_tot);
          ImGui::Text("CPU CmdProc: %.2f ms | Fence Wait: %.2f ms", cmd_ms, wait_ms);
          ImGui::Text("ReflexSleep: %.2f ms | ReplayWait: %.2f ms", sleep_ms, replay_wait_ms);
          ImGui::Text(
              "Draws: %u | Resolves: %u | Sub: %u | Stalls: %u | RB: %u | OccQ: %u | Bar: %u",
              draws, resolves, subs, stalls, rbs, oqs, barriers);
          {
            const bool can_single_tile =
                bridge->xenos_disable_2x_msaa.load(std::memory_order_relaxed) != 0u;
            bool st_en = bridge->single_tile_enabled.load(std::memory_order_relaxed) != 0u;
            if (!can_single_tile) {
              ImGui::BeginDisabled();
            }
            if (ImGui::Checkbox("Single-Tile 1280x720 (Skip 2-Tile Predication)", &st_en)) {
              bridge->single_tile_enabled.store(st_en ? 1u : 0u, std::memory_order_relaxed);
            }
            if (!can_single_tile) {
              ImGui::EndDisabled();
            }
            ImGui::SameLine();
            const uint32_t bt_calls =
                bridge->perf_begin_tiling_last_frame.load(std::memory_order_relaxed);
            const uint32_t bt_rects =
                bridge->perf_begin_tiling_last_rects.load(std::memory_order_relaxed);
            const uint32_t bt_w = bridge->perf_begin_tiling_last_w.load(std::memory_order_relaxed);
            const uint32_t bt_h = bridge->perf_begin_tiling_last_h.load(std::memory_order_relaxed);
            ImGui::TextDisabled("BeginTiling/f: %u (%ux %ux%u)", bt_calls, bt_rects, bt_w, bt_h);
          }
          {
            bool hb_en = bridge->host_resolve_bypass_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Host-to-Host Resolve Bypass (Wave 2)", &hb_en)) {
              bridge->host_resolve_bypass_enabled.store(hb_en ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SameLine();
            ImGui::TextDisabled(
                "ResByp:%u (Copy:%u CS:%u) FB:%u | TexHit:%u Miss:%u",
                bridge->perf_host_resolve_bypasses.load(std::memory_order_relaxed),
                bridge->perf_host_resolve_copy_count.load(std::memory_order_relaxed),
                bridge->perf_host_resolve_cs_count.load(std::memory_order_relaxed),
                bridge->perf_host_resolve_fallbacks.load(std::memory_order_relaxed),
                bridge->perf_host_tex_bypass_hits.load(std::memory_order_relaxed),
                bridge->perf_host_tex_bypass_misses.load(std::memory_order_relaxed));
          }
          {
            bool zp_en = bridge->zprepass_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Host Z-Prepass (Wave 3)", &zp_en)) {
              bridge->zprepass_enabled.store(zp_en ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SameLine();
            bool sm_en = bridge->shadow_mask_enabled.load(std::memory_order_relaxed) != 0u;
            if (!zp_en) {
              ImGui::BeginDisabled();
            }
            if (ImGui::Checkbox("8x8 Shadow Mask", &sm_en)) {
              bridge->shadow_mask_enabled.store(sm_en ? 1u : 0u, std::memory_order_relaxed);
            }
            if (!zp_en) {
              ImGui::EndDisabled();
            }
            ImGui::SameLine();
            ImGui::TextDisabled(
                "ZPre:%u/%u Fl:%u | Mask:%s",
                bridge->perf_zprepass_draws.load(std::memory_order_relaxed),
                bridge->perf_zprepass_replayed.load(std::memory_order_relaxed),
                bridge->perf_zprepass_flushes.load(std::memory_order_relaxed),
                bridge->perf_shadow_mask_active.load(std::memory_order_relaxed) ? "ON" : "OFF");
          }
          {
            bool fr_en = bridge->volfog_froxel_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("3D Froxel VolFog (Wave 4)", &fr_en)) {
              bridge->volfog_froxel_enabled.store(fr_en ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SameLine();
            bool gi_cb = bridge->gi_checkerboard_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("120Hz Checkerboard GI", &gi_cb)) {
              bridge->gi_checkerboard_enabled.store(gi_cb ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SameLine();
            ImGui::TextDisabled(
                "Froxel:%s",
                bridge->perf_volfog_froxel_active.load(std::memory_order_relaxed) ? "ON" : "OFF");
          }
          {
            bool pr_half =
                bridge->planar_reflection_half_res.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Half-Res Planar Reflections (640x360 guest, game restart)",
                                &pr_half)) {
              bridge->planar_reflection_half_res.store(pr_half ? 1u : 0u,
                                                       std::memory_order_relaxed);
            }
            const uint32_t pr_w =
                bridge->planar_reflection_active_w.load(std::memory_order_relaxed);
            const uint32_t pr_h =
                bridge->planar_reflection_active_h.load(std::memory_order_relaxed);
            if (pr_w > 0u && pr_h > 0u) {
              ImGui::SameLine();
              const uint32_t host_pr_w = (iw > 0u) ? ((pr_w * iw) / 1280u) : pr_w;
              const uint32_t host_pr_h = (ih > 0u) ? ((pr_h * ih) / 720u) : pr_h;
              ImGui::TextDisabled("Active: %ux%u (%ux%u host)", pr_w, pr_h, host_pr_w, host_pr_h);
            }
          }
          const uint32_t rb_addr = bridge->perf_last_rb_addr.load(std::memory_order_relaxed);
          if (rb_addr != 0u) {
            ImGui::TextDisabled("Last RB: 0x%08X (%ux%u)", rb_addr,
                                bridge->perf_last_rb_w.load(std::memory_order_relaxed),
                                bridge->perf_last_rb_h.load(std::memory_order_relaxed));
          }
          if (bridge->pso_cache_active.load(std::memory_order_relaxed) != 0) {
            const uint32_t pso_hits = bridge->pso_cache_hits.load(std::memory_order_relaxed);
            const uint32_t pso_misses = bridge->pso_cache_misses.load(std::memory_order_relaxed);
            const uint32_t pso_stored = bridge->pso_cache_stored.load(std::memory_order_relaxed);
            const double pso_mb =
                static_cast<double>(bridge->pso_cache_file_bytes.load(std::memory_order_relaxed)) /
                (1024.0 * 1024.0);
            ImGui::Text("PSO Library: Active | Hits: %u | Compiled: %u | New Stored: %u (%.2f MB)",
                        pso_hits, pso_misses, pso_stored, pso_mb);
          }

          // Automatic bottleneck warnings
          const ImVec4 warn_col(1.0f, 0.65f, 0.20f, 1.0f);
          if (wait_ms > 1.0f) {
            ImGui::TextColored(warn_col, "! High GPU Fence Wait (%.2f ms) — CPU stalling on GPU",
                               wait_ms);
          }
          if (subs > 2u) {
            ImGui::TextColored(warn_col, "! %u submissions/frame (extra flushes / stalls)", subs);
          }
          if (oqs > 0u) {
            ImGui::TextColored(warn_col, "! %u occlusion queries/frame (causes mid-frame flush!)",
                               oqs);
          }
          if (rbs > 0u) {
            ImGui::TextColored(warn_col, "! %u EDRAM readbacks/frame (GPU->CPU copy cost)", rbs);
          }
          if (msaa > 1u) {
            ImGui::TextColored(warn_col, "! Native 2x MSAA active (doubles RT0+GBuf fillrate)");
          }
          if (gpu_p95 > 15.5f) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f),
                               "! GPU P95 near/over 60 FPS budget (%.2f ms)", gpu_p95);
          }

          ImGui::Separator();
          if (ImGui::Button("Dump Profile Snapshot")) {
            bridge->request_perf_dump.store(1u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          bool show_mini = bridge->perf_show_mini_hud.load(std::memory_order_relaxed) != 0u;
          if (ImGui::Checkbox("Show Mini Perf HUD", &show_mini)) {
            bridge->perf_show_mini_hud.store(show_mini ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SameLine();
          ImGui::Checkbox("Show 0.00ms", &show_inactive_passes_);
          const uint32_t pdumps =
              bridge->perf_dump_completed_count.load(std::memory_order_relaxed);
          ImGui::TextDisabled("Snapshots written: %u (out/acfa_perf_profile.txt)", pdumps);

          auto draw_pass_table = [&](const char* table_id, uint32_t start_idx, uint32_t end_idx) {
            std::vector<uint32_t> order;
            order.reserve(end_idx - start_idx);
            for (uint32_t i = start_idx; i < end_idx; ++i) {
              const float avg = bridge->perf_pass_avg_ms[i].load(std::memory_order_relaxed);
              if (show_inactive_passes_ || avg >= 0.005f) {
                order.push_back(i);
              }
            }
            std::sort(order.begin(), order.end(), [bridge](uint32_t a, uint32_t b) {
              return bridge->perf_pass_avg_ms[a].load(std::memory_order_relaxed) >
                     bridge->perf_pass_avg_ms[b].load(std::memory_order_relaxed);
            });
            if (ImGui::BeginTable(table_id, 5,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_SizingFixedFit)) {
              ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch);
              ImGui::TableSetupColumn("Avg", ImGuiTableColumnFlags_WidthFixed, 54.0f);
              ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed, 54.0f);
              ImGui::TableSetupColumn("%60", ImGuiTableColumnFlags_WidthFixed, 44.0f);
              ImGui::TableSetupColumn("Load", ImGuiTableColumnFlags_WidthFixed, 76.0f);
              ImGui::TableHeadersRow();
              for (uint32_t idx : order) {
                const float avg = bridge->perf_pass_avg_ms[idx].load(std::memory_order_relaxed);
                const float mx = bridge->perf_pass_max_ms[idx].load(std::memory_order_relaxed);
                const float pct = avg / kBudget60 * 100.0f;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(rex::gpu::AcfaPerfPassName(idx));
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%.2f", avg);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.2f", mx);
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%.0f%%", pct);
                ImGui::TableSetColumnIndex(4);
                ImGui::ProgressBar(std::clamp(avg / kBudget60, 0.0f, 1.0f), ImVec2(72.0f, 12.0f),
                                   "");
              }
              ImGui::EndTable();
            }
          };

          ImGui::Separator();
          if (ImGui::CollapsingHeader("Visual Effects GPU Cost", ImGuiTreeNodeFlags_DefaultOpen)) {
            draw_pass_table("##fx_perf_tbl", rex::gpu::kAcfaPerfFxStart,
                            rex::gpu::kAcfaPerfPassCount);
          }
          if (ImGui::CollapsingHeader("Game Engine GPU Cost", ImGuiTreeNodeFlags_DefaultOpen)) {
            draw_pass_table("##eng_perf_tbl", 0u, rex::gpu::kAcfaPerfFxStart);
          }
        }
        ImGui::EndTabItem();
      }
      if (ImGui::BeginTabItem("Experimental")) {
        ImGui::TextColored(
            ImVec4(1.0f, 0.78f, 0.30f, 1.0f),
            "Experimental features are off by default and under active tuning.");
        ImGui::Separator();

        if (ImGui::CollapsingHeader("Multi-Scale Detail Textures (Power-of-2 Octaves)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          ImGui::PushID("detail_map_section");
          bool detail_en = bridge->detail_map_enabled.load(std::memory_order_relaxed) != 0;
          if (ImGui::Checkbox("Enable Multi-Scale Detail Maps", &detail_en)) {
            bridge->detail_map_enabled.store(detail_en ? 1u : 0u, std::memory_order_relaxed);
          }
          ImGui::SetItemTooltip(
              "Continuous power-of-2 octave micro-detail (normal + roughness + subtle cavity) "
              "driven by real-world UV footprint. Off by default.");
          if (!detail_en) {
            ImGui::BeginDisabled();
          }
          SliderFloatWithRevert("Detail Normal Strength", bridge->detail_normal_strength,
                                defs.detail_normal_strength.load(std::memory_order_relaxed), 0.0f,
                                2.0f);
          SliderFloatWithRevert("Detail Roughness Strength", bridge->detail_rough_strength,
                                defs.detail_rough_strength.load(std::memory_order_relaxed), 0.0f,
                                1.5f);
          SliderFloatWithRevert("Detail Micro-Cavity", bridge->detail_cavity_strength,
                                defs.detail_cavity_strength.load(std::memory_order_relaxed), 0.0f,
                                1.0f);
          SliderFloatWithRevert("Global Tile Scale (m)", bridge->detail_tile_scale,
                                defs.detail_tile_scale.load(std::memory_order_relaxed), 0.25f,
                                4.0f);
          SliderFloatWithRevert("Max Fade Distance (m)", bridge->detail_max_dist,
                                defs.detail_max_dist.load(std::memory_order_relaxed), 30.0f,
                                1200.0f, "%.0f m");
          SliderFloatWithRevert("Distance Octave Step-Down", bridge->detail_dist_octave_falloff,
                                defs.detail_dist_octave_falloff.load(std::memory_order_relaxed),
                                0.0f, 0.08f, "%.3f");
          SliderFloatWithRevert("Anti-Shimmer Toksvig", bridge->detail_toksvig_strength,
                                defs.detail_toksvig_strength.load(std::memory_order_relaxed), 0.0f,
                                1.5f);
          if (!detail_en) {
            ImGui::EndDisabled();
          }
          ImGui::PopID();
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Upgraded HDR Multi-Octave Bloom (Experimental)")) {
          ImGui::PushID("exp_bloom");
          const uint32_t cur_bl_mode = bridge->bloom_mode.load(std::memory_order_relaxed);
          bool exp_bl_en = (cur_bl_mode == 1u);
          if (ImGui::Checkbox("Enable Upgraded HDR Bloom", &exp_bl_en)) {
            bridge->bloom_mode.store(exp_bl_en ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Replaces AC:FA's bloom with a custom 6-mip Karis-weighted 13-tap Downsample +\n"
                "9-tap Tent Upsample HDR bloom injected before tonemapping (overrides OG+ Bloom).");
          }
          if (exp_bl_en) {
            SliderFloatWithRevert("Intensity", bridge->bloom_intensity,
                                  defs.bloom_intensity.load(std::memory_order_relaxed), 0.00f,
                                  2.00f, "%.2f", 0, "Linear HDR bloom additive strength");
            SliderFloatWithRevert("Threshold", bridge->bloom_threshold,
                                  defs.bloom_threshold.load(std::memory_order_relaxed), 0.05f,
                                  3.00f, "%.2f", 0, "Linear HDR luminance threshold for bloom");
            SliderFloatWithRevert("Soft Knee", bridge->bloom_knee,
                                  defs.bloom_knee.load(std::memory_order_relaxed), 0.05f, 1.00f,
                                  "%.2f", 0, "Soft transition curve around threshold");
            SliderFloatWithRevert("Octave Scatter", bridge->bloom_scatter,
                                  defs.bloom_scatter.load(std::memory_order_relaxed), 0.25f, 0.92f,
                                  "%.2f", 0,
                                  "Energy spread from tight core glow to wide atmospheric halo");
            SliderFloatWithRevert("Filter Radius", bridge->bloom_radius,
                                  defs.bloom_radius.load(std::memory_order_relaxed), 0.50f, 2.00f,
                                  "%.2f", 0, "3x3 tent upsample kernel radius");
            SliderFloatWithRevert("Saturation", bridge->bloom_saturation,
                                  defs.bloom_saturation.load(std::memory_order_relaxed), 0.00f,
                                  2.00f, "%.2f", 0, "Bloom chroma richness (1.0 = neutral)");
            bool use_tint =
                bridge->bloom_use_mission_tint.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Use Mission Bloom Tint (PS c110)", &use_tint)) {
              bridge->bloom_use_mission_tint.store(use_tint ? 1u : 0u, std::memory_order_relaxed);
            }
            if (ImGui::SmallButton("Reset Bloom Sliders")) {
              bridge->bloom_intensity.store(defs.bloom_intensity.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
              bridge->bloom_threshold.store(defs.bloom_threshold.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
              bridge->bloom_knee.store(defs.bloom_knee.load(std::memory_order_relaxed),
                                       std::memory_order_relaxed);
              bridge->bloom_scatter.store(defs.bloom_scatter.load(std::memory_order_relaxed),
                                          std::memory_order_relaxed);
              bridge->bloom_radius.store(defs.bloom_radius.load(std::memory_order_relaxed),
                                         std::memory_order_relaxed);
              bridge->bloom_saturation.store(defs.bloom_saturation.load(std::memory_order_relaxed),
                                             std::memory_order_relaxed);
              bridge->bloom_use_mission_tint.store(
                  defs.bloom_use_mission_tint.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
            }
          }
          const bool bl_applied =
              bridge->bloom_applied_this_frame.load(std::memory_order_relaxed) != 0u;
          const float c110_r = bridge->bloom_vanilla_c110_r.load(std::memory_order_relaxed);
          const float c110_g = bridge->bloom_vanilla_c110_g.load(std::memory_order_relaxed);
          const float c110_b = bridge->bloom_vanilla_c110_b.load(std::memory_order_relaxed);
          if (!exp_bl_en) {
            ImGui::TextDisabled("Upgraded Bloom: Off  |  Mission c110=(%.2f, %.2f, %.2f)",
                                c110_r, c110_g, c110_b);
          } else if (bl_applied) {
            ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                               "Upgraded Bloom: Active  |  Mission c110=(%.2f, %.2f, %.2f)",
                               c110_r, c110_g, c110_b);
          } else {
            ImGui::TextDisabled("Upgraded Bloom: Standby  |  Mission c110=(%.2f, %.2f, %.2f)",
                                c110_r, c110_g, c110_b);
          }
          ImGui::PopID();
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("GGX Histogram Auto Exposure (Experimental)")) {
          ImGui::PushID("exp_auto_exposure");
          bool ae_en = bridge->auto_exp_mode.load(std::memory_order_relaxed) == 1u;
          if (ImGui::Checkbox("Enable GGX Histogram Auto Exposure", &ae_en)) {
            bridge->auto_exp_mode.store(ae_en ? 1u : 0u, std::memory_order_relaxed);
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "256-bin log2 EV100 histogram with G-Buffer GGX specular glint rejection,\n"
                "depth-aware sky weighting, percentile trimming, and wall-clock adaptation.");
          }
          if (ae_en) {
            SliderFloatWithRevert("Exposure Comp (EV)", bridge->auto_exp_ev_comp,
                                  defs.auto_exp_ev_comp.load(std::memory_order_relaxed), -3.00f,
                                  3.00f, "%+.2f EV", 0, "Manual exposure bias in photographic stops");
            bool use_mkey =
                bridge->auto_exp_use_mission_key.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Use Mission Middle-Grey Key (PS c105)", &use_mkey)) {
              bridge->auto_exp_use_mission_key.store(use_mkey ? 1u : 0u,
                                                     std::memory_order_relaxed);
            }
            if (!use_mkey || bridge->auto_exp_using_tf5_path.load(std::memory_order_relaxed) == 0u) {
              SliderFloatWithRevert("Middle-Grey Key", bridge->auto_exp_key_value,
                                    defs.auto_exp_key_value.load(std::memory_order_relaxed), 0.05f,
                                    0.60f, "%.2f", 0, "Photographic middle grey (0.18 = 18% grey)");
            }
            SliderFloatWithRevert("GGX Specular Reject", bridge->auto_exp_ggx_spec_reject,
                                  defs.auto_exp_ggx_spec_reject.load(std::memory_order_relaxed),
                                  0.00f, 1.00f, "%.2f", 0,
                                  "Down-weights glossy/metallic GGX glints in metering");
            SliderFloatWithRevert("Sky Metering Weight", bridge->auto_exp_sky_weight,
                                  defs.auto_exp_sky_weight.load(std::memory_order_relaxed), 0.00f,
                                  1.00f, "%.2f", 0, "Reduces sky dome influence in metering");
            SliderFloatWithRevert("Center Metering", bridge->auto_exp_center_weight,
                                  defs.auto_exp_center_weight.load(std::memory_order_relaxed),
                                  0.00f, 1.00f, "%.2f", 0, "Radial center-weighted metering");
            SliderFloatWithRevert("Histogram Low %", bridge->auto_exp_low_pct,
                                  defs.auto_exp_low_pct.load(std::memory_order_relaxed), 0.00f,
                                  0.80f, "%.2f", 0, "Discards darkest shadow fraction");
            SliderFloatWithRevert("Histogram High %", bridge->auto_exp_high_pct,
                                  defs.auto_exp_high_pct.load(std::memory_order_relaxed), 0.50f,
                                  0.99f, "%.2f", 0, "Discards top bright specular fraction");
            SliderFloatWithRevert("Min EV Clamp", bridge->auto_exp_min_ev,
                                  defs.auto_exp_min_ev.load(std::memory_order_relaxed), -6.00f,
                                  0.00f, "%+.2f EV", 0, "Darkest allowed exposure adjustment");
            SliderFloatWithRevert("Max EV Clamp", bridge->auto_exp_max_ev,
                                  defs.auto_exp_max_ev.load(std::memory_order_relaxed), 0.00f,
                                  6.00f, "%+.2f EV", 0, "Brightest allowed exposure adjustment");
            SliderFloatWithRevert("Bright Adapt Speed", bridge->auto_exp_speed_up,
                                  defs.auto_exp_speed_up.load(std::memory_order_relaxed), 0.20f,
                                  12.00f, "%.2f /s", 0, "Wall-clock bright adaptation speed");
            SliderFloatWithRevert("Dark Adapt Speed", bridge->auto_exp_speed_down,
                                  defs.auto_exp_speed_down.load(std::memory_order_relaxed), 0.20f,
                                  12.00f, "%.2f /s", 0, "Wall-clock dark adaptation speed");
            if (bridge->auto_exp_using_tf5_path.load(std::memory_order_relaxed) == 0u) {
              bool roll =
                  bridge->auto_exp_highlight_rolloff.load(std::memory_order_relaxed) != 0u;
              if (ImGui::Checkbox("GGX Highlight Shoulder Roll-Off", &roll)) {
                bridge->auto_exp_highlight_rolloff.store(roll ? 1u : 0u, std::memory_order_relaxed);
              }
              if (roll) {
                SliderFloatWithRevert("Shoulder Start", bridge->auto_exp_shoulder_start,
                                      defs.auto_exp_shoulder_start.load(std::memory_order_relaxed),
                                      0.50f, 1.40f, "%.2f", 0,
                                      "Hue-preserving highlight compression knee");
              }
            }
            if (ImGui::SmallButton("Reset Auto Exposure Sliders")) {
              bridge->auto_exp_ev_comp.store(defs.auto_exp_ev_comp.load(std::memory_order_relaxed),
                                             std::memory_order_relaxed);
              bridge->auto_exp_key_value.store(
                  defs.auto_exp_key_value.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_use_mission_key.store(
                  defs.auto_exp_use_mission_key.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_min_ev.store(defs.auto_exp_min_ev.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
              bridge->auto_exp_max_ev.store(defs.auto_exp_max_ev.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
              bridge->auto_exp_speed_up.store(
                  defs.auto_exp_speed_up.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_speed_down.store(
                  defs.auto_exp_speed_down.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_low_pct.store(defs.auto_exp_low_pct.load(std::memory_order_relaxed),
                                             std::memory_order_relaxed);
              bridge->auto_exp_high_pct.store(
                  defs.auto_exp_high_pct.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_center_weight.store(
                  defs.auto_exp_center_weight.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_sky_weight.store(
                  defs.auto_exp_sky_weight.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_ggx_spec_reject.store(
                  defs.auto_exp_ggx_spec_reject.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_highlight_rolloff.store(
                  defs.auto_exp_highlight_rolloff.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->auto_exp_shoulder_start.store(
                  defs.auto_exp_shoulder_start.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
            }
          }
          const bool ae_applied =
              bridge->auto_exp_applied_this_frame.load(std::memory_order_relaxed) != 0u;
          const bool ae_tf5 =
              bridge->auto_exp_using_tf5_path.load(std::memory_order_relaxed) != 0u;
          const float ae_exp = bridge->auto_exp_cur_exposure.load(std::memory_order_relaxed);
          const float ae_ev = bridge->auto_exp_cur_ev.load(std::memory_order_relaxed);
          const float ae_tev = bridge->auto_exp_target_ev.load(std::memory_order_relaxed);
          const float ae_lum = bridge->auto_exp_avg_luma.load(std::memory_order_relaxed);
          const float ae_c105 = bridge->auto_exp_mission_c105.load(std::memory_order_relaxed);
          if (!ae_en) {
            ImGui::TextDisabled("Auto Exposure: Original (Vanilla)  |  Mission c105=%.3f", ae_c105);
          } else if (ae_applied) {
            ImGui::TextColored(
                ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                "Auto Exposure: GGX Active (%s)  |  Exp=%.2fx  EV=%+.2f (Tgt %+.2f)  Lum=%.3f  c105=%.3f",
                ae_tf5 ? "Native tf5" : "Linear HDR", ae_exp, ae_ev, ae_tev, ae_lum, ae_c105);
          } else {
            ImGui::TextDisabled("Auto Exposure: GGX Standby  |  Mission c105=%.3f", ae_c105);
          }
          ImGui::PopID();
        }

        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Upgraded High-Res Bokeh DoF (Experimental)")) {
          ImGui::PushID("exp_upgraded_dof");
          const uint32_t cur_dof_mode = bridge->dof_mode.load(std::memory_order_relaxed);
          bool exp_dof_en = (cur_dof_mode == 1u);
          if (ImGui::Checkbox("Enable Upgraded Bokeh DoF", &exp_dof_en)) {
            bridge->dof_mode.store(exp_dof_en ? 1u : 0u, std::memory_order_relaxed);
            if (exp_dof_en) {
              bridge->disable_dof.store(0u, std::memory_order_relaxed);
            }
          }
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Replaces AC:FA's DoF with a separated Near/Far concentric disc bokeh pipeline\n"
                "(8x8 tile dilation + flood-fill + full-res composite; overrides OG+ DoF).");
          }
          const bool dof_disabled =
              bridge->disable_dof.load(std::memory_order_relaxed) != 0u;
          if (exp_dof_en && dof_disabled) {
            ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                               "Suppressed by Misc Effects -> Disable Depth of Field");
            ImGui::SameLine();
            if (ImGui::SmallButton("Re-enable DoF")) {
              bridge->disable_dof.store(0u, std::memory_order_relaxed);
            }
          }
          if (exp_dof_en) {
            static const char* const kDofQualities[] = {
                "Fast (25-tap Disc)",
                "High (37-tap Disc + Fill)",
                "Ultra (61-tap Disc + Fill)",
            };
            int dof_q = static_cast<int>(bridge->dof_quality.load(std::memory_order_relaxed));
            dof_q = std::clamp(dof_q, 0, 2);
            if (ImGui::Combo("Quality", &dof_q, kDofQualities, 3)) {
              bridge->dof_quality.store(static_cast<uint32_t>(dof_q), std::memory_order_relaxed);
            }
            SliderFloatWithRevert("Intensity Scale", bridge->dof_intensity_scale,
                                  defs.dof_intensity_scale.load(std::memory_order_relaxed), 0.00f,
                                  2.50f, "%.2fx", 0,
                                  "Overall multiplier on AC:FA's authored DoF blend (PS c35)");
            SliderFloatWithRevert("Near Blur Scale", bridge->dof_near_scale,
                                  defs.dof_near_scale.load(std::memory_order_relaxed), 0.00f, 2.50f,
                                  "%.2fx", 0, "Foreground (near-field) DoF intensity multiplier");
            SliderFloatWithRevert("Far Blur Scale", bridge->dof_far_scale,
                                  defs.dof_far_scale.load(std::memory_order_relaxed), 0.00f, 2.50f,
                                  "%.2fx", 0, "Background (far-field) DoF intensity multiplier");
            SliderFloatWithRevert("Focus Distance Scale", bridge->dof_focus_dist_scale,
                                  defs.dof_focus_dist_scale.load(std::memory_order_relaxed), 0.25f,
                                  3.00f, "%.2fx", 0,
                                  "Scales AC:FA's authored near/far focus planes (PS c31/c32)");
            SliderFloatWithRevert("Focus Range Scale", bridge->dof_focus_range_scale,
                                  defs.dof_focus_range_scale.load(std::memory_order_relaxed), 0.25f,
                                  3.00f, "%.2fx", 0,
                                  "Scales AC:FA's authored CoC transition softness (PS c34)");
            SliderFloatWithRevert("Max Bokeh Radius", bridge->dof_max_radius_px,
                                  defs.dof_max_radius_px.load(std::memory_order_relaxed), 4.0f,
                                  32.0f, "%.1f px", 0,
                                  "Max disc radius in 1080p-equivalent px (scales cleanly to 1440p/4K)");
            SliderFloatWithRevert("Bokeh Highlight Boost", bridge->dof_bokeh_highlight,
                                  defs.dof_bokeh_highlight.load(std::memory_order_relaxed), 0.00f,
                                  2.50f, "%.2f", 0,
                                  "HDR circular bokeh highlight emphasis (Karis-stabilized)");
            if (ImGui::SmallButton("Reset DoF Sliders")) {
              bridge->dof_quality.store(defs.dof_quality.load(std::memory_order_relaxed),
                                        std::memory_order_relaxed);
              bridge->dof_intensity_scale.store(
                  defs.dof_intensity_scale.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->dof_near_scale.store(defs.dof_near_scale.load(std::memory_order_relaxed),
                                           std::memory_order_relaxed);
              bridge->dof_far_scale.store(defs.dof_far_scale.load(std::memory_order_relaxed),
                                          std::memory_order_relaxed);
              bridge->dof_focus_dist_scale.store(
                  defs.dof_focus_dist_scale.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->dof_focus_range_scale.store(
                  defs.dof_focus_range_scale.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->dof_max_radius_px.store(
                  defs.dof_max_radius_px.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
              bridge->dof_bokeh_highlight.store(
                  defs.dof_bokeh_highlight.load(std::memory_order_relaxed),
                  std::memory_order_relaxed);
            }
          }
          const bool dof_applied =
              bridge->dof_applied_this_frame.load(std::memory_order_relaxed) != 0u;
          const float dof_near_d =
              bridge->dof_vanilla_near_dist.load(std::memory_order_relaxed);
          const float dof_far_d =
              bridge->dof_vanilla_far_dist.load(std::memory_order_relaxed);
          const float dof_near_b =
              bridge->dof_vanilla_near_blend.load(std::memory_order_relaxed);
          const float dof_far_b =
              bridge->dof_vanilla_far_blend.load(std::memory_order_relaxed);
          if (!exp_dof_en) {
            ImGui::TextDisabled("Upgraded DoF: Off  |  Game c31=%.1f c32=%.1f  Blend=(%.2f, %.2f)",
                                dof_near_d, dof_far_d, dof_near_b, dof_far_b);
          } else if (dof_applied) {
            ImGui::TextColored(
                ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                "Upgraded DoF: Active  |  Focus=(%.1f, %.1f)  Game Blend=(%.2f, %.2f)",
                dof_near_d, dof_far_d, dof_near_b, dof_far_b);
          } else {
            ImGui::TextDisabled(
                "Upgraded DoF: Standby (c35=0 or Off)  |  Focus=(%.1f, %.1f)  Blend=(%.2f, %.2f)",
                dof_near_d, dof_far_d, dof_near_b, dof_far_b);
          }
          ImGui::PopID();
        }
        ImGui::EndTabItem();
      }
      ImGui::EndTabBar();
    }

    ImGui::End();
    return open;
  }

 private:
  static std::string FormatOstTrackLabel(const music::OstTrackInfo& t) {
    const uint32_t mins = t.duration_sec / 60u;
    const uint32_t secs = t.duration_sec % 60u;
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%s (%u:%02u)", t.title, mins, secs);
    return std::string(buf);
  }

  void DrawMusicTabContent() {
    ImGui::PushID("acfa_music_tab");

    const music::MusicStatusSnapshot snap = music::GetStatusSnapshot();
    const LiveMissionSnapshot live = GetLiveMissionSnapshot();

    if (live.change_seq != music_last_live_seq_) {
      music_last_live_seq_ = live.change_seq;
      music_manual_target_ = false;
      if (live.in_mission && !live.mission_id.empty()) {
        music_target_mission_id_ = live.mission_id;
        music_target_map_id_ = live.map_id;
      } else {
        music_target_mission_id_.clear();
        music_target_map_id_.clear();
      }
    }

    // ---- 1. Live Status Banner ----
    if (!snap.wavebanks_ready) {
      ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f),
                         "OST WaveBank (sound/bgm.xwb) not found in game data root.");
      ImGui::Separator();
    }

    if (snap.in_mission && !snap.mission_id.empty()) {
      ImGui::Text("Stage: %s - %s", snap.mission_id.c_str(), snap.mission_name.c_str());
      ImGui::TextDisabled("Map: %s  |  Loaded Preset: %s", snap.map_name.c_str(),
                          snap.loaded_file_label.c_str());
    } else {
      ImGui::TextDisabled("Location: Garage / Menu (Custom OST plays during missions only)");
      ImGui::TextDisabled("Loaded Preset: %s", snap.loaded_file_label.c_str());
    }

    switch (snap.state) {
      case music::PlaybackState::kPlayingCustom: {
        const uint32_t mins = snap.current_track_duration_sec / 60u;
        const uint32_t secs = snap.current_track_duration_sec % 60u;
        ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.45f, 1.0f),
                           "Now Playing (Custom OST): %s (%u:%02u)",
                           snap.current_track_title.empty() ? snap.current_track_id.c_str()
                                                            : snap.current_track_title.c_str(),
                           mins, secs);
        break;
      }
      case music::PlaybackState::kFadingOutForGameBgm:
        ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f),
                           "Fading out Custom OST for Game BGM (%s)...",
                           snap.game_bgm_title.empty() ? snap.game_bgm_cue.c_str()
                                                       : snap.game_bgm_title.c_str());
        break;
      case music::PlaybackState::kFadingOutStop:
        ImGui::TextColored(ImVec4(0.85f, 0.85f, 0.55f, 1.0f), "Stopping Custom OST...");
        break;
      case music::PlaybackState::kYieldingToGameBgm:
        if (!snap.game_bgm_cue.empty()) {
          ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f),
                             "Yielding to Game Planned BGM: %s (cue: %s)",
                             snap.game_bgm_title.c_str(), snap.game_bgm_cue.c_str());
        } else {
          ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f), "Yielding to Game Planned BGM");
        }
        break;
      case music::PlaybackState::kWaitingForMission:
        if (snap.active_config.enabled) {
          ImGui::TextDisabled("Status: Standby (will play in missions without planned game BGM)");
        } else {
          ImGui::TextDisabled("Status: Off");
        }
        break;
      case music::PlaybackState::kIdle:
      default:
        ImGui::TextDisabled("Status: Off (Custom OST disabled)");
        break;
    }

    if (snap.game_bgm_volume_pct == 0u) {
      ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.25f, 1.0f),
                         "Note: In-game BGM Volume is currently 0%% (Options -> Sound).");
    }

    ImGui::Separator();

    // ---- 2. Main Toggle & Random / Manual OST Controls ----
    bool enabled = snap.active_config.enabled;
    if (ImGui::Checkbox("Play Random OST Track in Missions", &enabled)) {
      music::SetLiveEnabled(enabled);
    }
    ImGui::SetItemTooltip(
        "Plays a random track from the AC:FA OST during mission gameplay whenever the game's own "
        "planned BGM is not playing.\n"
        "If the game triggers planned music, our OST smoothly fades out to let the game's track "
        "play.\n"
        "Turning this off live stops our custom OST immediately, but never interrupts the game's "
        "planned music.");

    if (enabled && !snap.active_config.manual_select) {
      ImGui::SameLine();
      const bool can_reroll = snap.in_mission && !snap.game_bgm_active && snap.wavebanks_ready;
      ImGui::BeginDisabled(!can_reroll);
      if (ImGui::SmallButton("Reroll Track")) {
        music::RerollRandomTrack();
      }
      ImGui::EndDisabled();
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(can_reroll
                              ? "Pick a different random OST track right now"
                              : "Available during missions when Custom OST is active");
      }
    }

    bool include_menu = snap.active_config.include_menu_in_random;
    ImGui::BeginDisabled(snap.active_config.manual_select);
    if (ImGui::Checkbox("Include Menu / Garage / Title Tracks in Random Pool", &include_menu)) {
      music::SetLiveIncludeMenuInRandom(include_menu);
    }
    ImGui::EndDisabled();

    ImGui::Spacing();

    bool manual_select = snap.active_config.manual_select;
    if (ImGui::Checkbox("Manually Select OST Track", &manual_select)) {
      music::SetLiveManualSelect(manual_select);
    }
    ImGui::SetItemTooltip(
        "Override random selection and play a specific song from the AC:FA OST.");

    const music::OstTrackInfo* selected_track =
        music::FindOstTrackById(snap.active_config.manual_track_id);
    if (!selected_track && !music::GetAllOstTracks().empty()) {
      selected_track = &music::GetAllOstTracks().front();
    }
    const std::string track_preview =
        selected_track ? FormatOstTrackLabel(*selected_track) : std::string("Select OST Track...");

    ImGui::BeginDisabled(!manual_select);
    ImGui::PushItemWidth(-1.0f);
    if (ImGui::BeginCombo("##ManualOstTrackCombo", track_preview.c_str(),
                          ImGuiComboFlags_HeightLarge)) {
      ImGui::SeparatorText("Mission & Arena OST (21)");
      for (const auto& t : music::GetAllOstTracks()) {
        if (!t.is_mission_track) continue;
        const bool is_sel = (selected_track && std::string_view(selected_track->id) == t.id);
        const std::string lbl = FormatOstTrackLabel(t);
        if (ImGui::Selectable(lbl.c_str(), is_sel)) {
          music::SetLiveManualTrack(t.id);
        }
        if (is_sel) {
          ImGui::SetItemDefaultFocus();
        }
      }
      ImGui::SeparatorText("Menu, Garage & Title OST (9)");
      for (const auto& t : music::GetAllOstTracks()) {
        if (t.is_mission_track) continue;
        const bool is_sel = (selected_track && std::string_view(selected_track->id) == t.id);
        const std::string lbl = FormatOstTrackLabel(t);
        if (ImGui::Selectable(lbl.c_str(), is_sel)) {
          music::SetLiveManualTrack(t.id);
        }
        if (is_sel) {
          ImGui::SetItemDefaultFocus();
        }
      }
      ImGui::EndCombo();
    }
    ImGui::PopItemWidth();
    ImGui::EndDisabled();

    ImGui::Spacing();

    float vol_pct = snap.custom_volume * 100.0f;
    ImGui::PushItemWidth(220.0f);
    if (ImGui::SliderFloat("Custom OST Volume", &vol_pct, 0.0f, 150.0f, "%.0f%%")) {
      music::SetCustomVolume(vol_pct * 0.01f);
    }
    ImGui::PopItemWidth();
    ImGui::SetItemTooltip(
        "Volume multiplier for our Custom OST (also scales with AC:FA's in-game BGM Volume: %u%%).",
        snap.game_bgm_volume_pct);
    if (std::fabs(snap.custom_volume - 1.0f) > 0.005f) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Reset##VolReset")) {
        music::SetCustomVolume(1.0f);
      }
    }

    ImGui::Separator();

    // ---- 3. 3-Tier Preset Saving (Map Default / Mission Default / Global Default) ----
    ImGui::SeparatorText("Save Music Default");

    // Target Stage / Map picker (defaults to live mission; lets user configure any stage from Garage).
    std::string target_preview;
    if (!music_target_mission_id_.empty()) {
      const AcfaMissionInfo* mi = FindMissionById(music_target_mission_id_);
      const std::string mname =
          mi ? std::string(mi->mission_name)
             : (live.mission_id == music_target_mission_id_ ? live.mission_name
                                                            : music_target_mission_id_);
      const std::string map_name =
          mi ? std::string(mi->map_name)
             : (live.mission_id == music_target_mission_id_ ? live.map_name : music_target_map_id_);
      const char* tag = music::HasMissionMusicPreset(music_target_mission_id_)
                            ? " [Mission Saved]"
                            : (music::HasMapMusicPreset(music_target_map_id_) ? " [Map Saved]" : "");
      target_preview = music_target_mission_id_ + ": " + mname + " (" + map_name + ")" + tag;
    } else if (!music_target_map_id_.empty()) {
      const AcfaMapInfo* mp = FindMapById(music_target_map_id_);
      target_preview = std::string("Map Only: ") +
                       (mp ? std::string(mp->map_name) : music_target_map_id_) +
                       (music::HasMapMusicPreset(music_target_map_id_) ? " [Map Saved]" : "");
    } else {
      target_preview = "Global Only (pick a mission or map below to save per-stage)";
    }

    const float follow_btn_w = (music_manual_target_ && live.in_mission) ? 92.0f : 0.0f;
    ImGui::PushItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - follow_btn_w - 60.0f));
    if (ImGui::BeginCombo("Target##MusicTargetCombo", target_preview.c_str(),
                          ImGuiComboFlags_HeightLarge)) {
      if (live.in_mission && !live.mission_id.empty()) {
        const std::string live_lbl = "LIVE: " + live.mission_id + ": " + live.mission_name +
                                     " (" + live.map_name + ")";
        const bool sel_live =
            (!music_manual_target_ && music_target_mission_id_ == live.mission_id);
        if (ImGui::Selectable(live_lbl.c_str(), sel_live)) {
          music_target_mission_id_ = live.mission_id;
          music_target_map_id_ = live.map_id;
          music_manual_target_ = false;
        }
        ImGui::Separator();
      }

      ImGui::SeparatorText("Story Missions (42)");
      for (const auto& m : GetAllMissions()) {
        if (m.category != MissionCategory::kStory) continue;
        const char* tag = music::HasMissionMusicPreset(m.mission_id)
                              ? " [Mission Saved]"
                              : (music::HasMapMusicPreset(m.map_id) ? " [Map Saved]" : "");
        const std::string item = std::string(m.mission_id) + ": " + m.mission_name + " (" +
                                 m.map_name + ")" + tag;
        const bool sel = (music_target_mission_id_ == m.mission_id);
        if (ImGui::Selectable(item.c_str(), sel)) {
          music_target_mission_id_ = m.mission_id;
          music_target_map_id_ = m.map_id;
          music_manual_target_ = !(live.in_mission && live.mission_id == m.mission_id);
        }
      }

      ImGui::SeparatorText("Order Match / VS / AC Test");
      for (const auto& m : GetAllMissions()) {
        if (m.category == MissionCategory::kStory) continue;
        const char* tag = music::HasMissionMusicPreset(m.mission_id)
                              ? " [Mission Saved]"
                              : (music::HasMapMusicPreset(m.map_id) ? " [Map Saved]" : "");
        const std::string item = std::string(m.mission_id) + ": " + m.mission_name + " (" +
                                 m.map_name + ")" + tag;
        const bool sel = (music_target_mission_id_ == m.mission_id);
        if (ImGui::Selectable(item.c_str(), sel)) {
          music_target_mission_id_ = m.mission_id;
          music_target_map_id_ = m.map_id;
          music_manual_target_ = !(live.in_mission && live.mission_id == m.mission_id);
        }
      }

      ImGui::SeparatorText("Maps Only (35)");
      for (const auto& mp : GetAllMaps()) {
        const std::string item = std::string("Map: ") + mp.map_name +
                                 (music::HasMapMusicPreset(mp.map_id) ? " [Map Saved]" : "");
        const bool sel = (music_target_mission_id_.empty() && music_target_map_id_ == mp.map_id);
        if (ImGui::Selectable(item.c_str(), sel)) {
          music_target_mission_id_.clear();
          music_target_map_id_ = mp.map_id;
          music_manual_target_ = true;
        }
      }
      ImGui::EndCombo();
    }
    ImGui::PopItemWidth();

    if (music_manual_target_ && live.in_mission) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Follow Live")) {
        music_target_mission_id_ = live.mission_id;
        music_target_map_id_ = live.map_id;
        music_manual_target_ = false;
      }
    }

    const bool has_map_target = !music_target_map_id_.empty();
    const bool has_mission_target = !music_target_mission_id_.empty();
    const bool map_override_exists =
        has_map_target && music::HasMapMusicPreset(music_target_map_id_);
    const bool mission_override_exists =
        has_mission_target && music::HasMissionMusicPreset(music_target_mission_id_);

    const AcfaMapInfo* target_map_info =
        has_map_target ? FindMapById(music_target_map_id_) : nullptr;
    const std::string target_map_label =
        target_map_info ? std::string(target_map_info->map_name) : music_target_map_id_;

    // Row A: Save as Map Default + Clear Map Override
    ImGui::BeginDisabled(!has_map_target);
    if (ImGui::Button("Save as Map Default")) {
      std::filesystem::path saved;
      if (music::SaveMapMusicPreset(music_target_map_id_, snap.active_config, &saved)) {
        music_status_ok_ = true;
        music_status_msg_ = "Saved Map Default for " + target_map_label + " (" +
                            saved.filename().generic_string() + ")";
      } else {
        music_status_ok_ = false;
        music_status_msg_ = "Failed to save Map Default";
      }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (has_map_target) {
        ImGui::SetTooltip(
            "Save current music toggle/track as the default for all missions on map '%s' "
            "(whenever planned game music isn't playing).",
            target_map_label.c_str());
      } else {
        ImGui::SetTooltip(
            "Enter a mission or pick a target stage/map above to save a Map Default.");
      }
    }
    if (map_override_exists) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Clear Map##ClearMusicMap")) {
        if (music::ClearMapMusicPreset(music_target_map_id_)) {
          music_status_ok_ = true;
          music_status_msg_ = "Cleared Map Default for " + target_map_label;
        }
      }
    }

    // Row B: Save as Mission Default Only + Clear Mission Override
    ImGui::BeginDisabled(!has_mission_target);
    if (ImGui::Button("Save as Mission Default Only")) {
      std::filesystem::path saved;
      if (music::SaveMissionMusicPreset(music_target_mission_id_, snap.active_config, &saved)) {
        music_status_ok_ = true;
        music_status_msg_ = "Saved Mission Default for " + music_target_mission_id_ + " (" +
                            saved.filename().generic_string() + ")";
      } else {
        music_status_ok_ = false;
        music_status_msg_ = "Failed to save Mission Default";
      }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      if (has_mission_target) {
        ImGui::SetTooltip(
            "Save current music toggle/track for mission '%s' only (overrides Map & Global).",
            music_target_mission_id_.c_str());
      } else {
        ImGui::SetTooltip(
            "Enter a mission or pick a target mission above to save a Mission Default.");
      }
    }
    if (mission_override_exists) {
      ImGui::SameLine();
      if (ImGui::SmallButton("Clear Mission##ClearMusicMission")) {
        if (music::ClearMissionMusicPreset(music_target_mission_id_)) {
          music_status_ok_ = true;
          music_status_msg_ = "Cleared Mission Default for " + music_target_mission_id_;
        }
      }
    }

    // Row C: Save as Global Default (All Missions)
    if (ImGui::Button("Save as Global Default (All Missions)")) {
      std::filesystem::path saved;
      if (music::SaveGlobalMusicPreset(snap.active_config, snap.custom_volume, &saved)) {
        music_status_ok_ = true;
        music_status_msg_ = "Saved Global Mission Music Default (" +
                            saved.filename().generic_string() + ")";
      } else {
        music_status_ok_ = false;
        music_status_msg_ = "Failed to save Global Music Default";
      }
    }
    ImGui::SetItemTooltip(
        "Save current music toggle, track selection, and Custom OST Volume as the global default "
        "for all mission gameplay (used when no Mission or Map default overrides it).");

    if (!music_status_msg_.empty()) {
      const ImVec4 col =
          music_status_ok_ ? ImVec4(0.4f, 1.0f, 0.5f, 1.0f) : ImVec4(1.0f, 0.55f, 0.3f, 1.0f);
      ImGui::TextColored(col, "%s", music_status_msg_.c_str());
    }

    ImGui::PopID();
  }

  rex::ui::IUISystem& ui_;
  std::string status_msg_;
  bool status_ok_ = true;
  bool show_inactive_passes_ = false;
  uint64_t last_seen_mission_seq_ = ~0ull;
  int selected_target_kind_ = 0;  // 0=Global, 1=Mission, 2=Map Default
  std::string selected_mission_id_;
  std::string selected_map_id_;
  bool manual_preset_selection_ = false;

  // Music tab UI state
  std::string music_status_msg_;
  bool music_status_ok_ = true;
  uint64_t music_last_live_seq_ = ~0ull;
  std::string music_target_mission_id_;
  std::string music_target_map_id_;
  bool music_manual_target_ = false;
};

class AcfaMiniPerfHudOverlay final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO& io) override {
    AcfaFoundationBridge* bridge = GetBridge();
    if (!bridge || bridge->perf_show_mini_hud.load(std::memory_order_relaxed) == 0u ||
        bridge->perf_profiler_valid.load(std::memory_order_relaxed) == 0u) {
      return false;
    }
    const ImVec2 pos(io.DisplaySize.x - 12.0f, 12.0f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.72f);
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (!ImGui::Begin("##acfa_mini_perf_hud", nullptr, flags)) {
      ImGui::End();
      return false;
    }
    const float gpu_avg = bridge->gpu_frame_ms_avg.load(std::memory_order_relaxed);
    const float eng_tot = bridge->perf_engine_total_ms.load(std::memory_order_relaxed);
    const float fx_tot = bridge->perf_fx_total_ms.load(std::memory_order_relaxed);
    const float wall_ms = bridge->perf_cpu_frame_ms.load(std::memory_order_relaxed);
    const float wait_ms = bridge->perf_cpu_fence_wait_ms.load(std::memory_order_relaxed);
    const uint32_t subs = bridge->perf_submissions_per_frame.load(std::memory_order_relaxed);
    const uint32_t rbs = bridge->perf_readbacks_per_frame.load(std::memory_order_relaxed);
    const uint32_t oqs = bridge->perf_occlusion_queries_per_frame.load(std::memory_order_relaxed);
    ImGui::Text("GPU: %.2f ms (Eng %.2f | FX %.2f)", gpu_avg, eng_tot, fx_tot);
    ImGui::Text("Wall: %.2f ms (%.0f FPS) | Wait: %.2f ms", wall_ms,
                wall_ms > 0.01f ? 1000.0f / wall_ms : 0.0f, wait_ms);
    ImGui::Text("Sub: %u | RB: %u | OccQ: %u", subs, rbs, oqs);
    uint32_t top[3] = {0u, 1u, 2u};
    float top_v[3] = {-1.0f, -1.0f, -1.0f};
    for (uint32_t i = 0; i < rex::gpu::kAcfaPerfPassCount; ++i) {
      const float v = bridge->perf_pass_avg_ms[i].load(std::memory_order_relaxed);
      if (v > top_v[0]) {
        top_v[2] = top_v[1];
        top[2] = top[1];
        top_v[1] = top_v[0];
        top[1] = top[0];
        top_v[0] = v;
        top[0] = i;
      } else if (v > top_v[1]) {
        top_v[2] = top_v[1];
        top[2] = top[1];
        top_v[1] = v;
        top[1] = i;
      } else if (v > top_v[2]) {
        top_v[2] = v;
        top[2] = i;
      }
    }
    ImGui::Separator();
    for (int k = 0; k < 3; ++k) {
      if (top_v[k] > 0.005f) {
        ImGui::Text("%.2f ms  %s", top_v[k], rex::gpu::AcfaPerfPassName(top[k]));
      }
    }
    ImGui::End();
    return true;
  }
};

class AcfaDebugViewCyclerOverlay final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO& /*io*/) override { return false; }

  bool OnToggle() override {
    if (AcfaFoundationBridge* bridge = GetBridge()) {
      const uint32_t cur = bridge->debug_view.load(std::memory_order_relaxed);
      const uint32_t next = (cur + 1u) % AcfaFoundationBridge::kDebugViewCount;
      bridge->debug_view.store(next, std::memory_order_relaxed);
    }
    return true;
  }
};

class AcfaFrameDumperOverlay final : public rex::ui::DialogBase {
 public:
  bool Draw(ImGuiIO& /*io*/) override { return false; }

  bool OnToggle() override {
    if (AcfaFoundationBridge* bridge = GetBridge()) {
      bridge->request_frame_dump.store(1u, std::memory_order_relaxed);
      bridge->request_perf_dump.store(1u, std::memory_order_relaxed);
    }
    return true;
  }
};

class AcfaPinArtifactOverlay final : public rex::ui::DialogBase {
 public:
  bool WantsExclusiveInput() const override { return true; }

  void OnShow() override {
    phase_ = Phase::kCircle;
    dragging_ = false;
    has_circle_ = false;
    focus_input_ = false;
    pending_submit_frames_ = 0;
    probe_seq_ = 0;
    have_probe_ = false;
    note_buf_[0] = '\0';
  }

  bool Draw(ImGuiIO& io) override {
    if (pending_submit_frames_ > 0) {
      --pending_submit_frames_;
      if (pending_submit_frames_ == 0) {
        const auto res = SubmitPinArtifact(
            static_cast<int>(std::lround(circle_center_.x)),
            static_cast<int>(std::lround(circle_center_.y)),
            static_cast<int>(std::lround(circle_radius_)),
            static_cast<int>(std::lround(io.DisplaySize.x)),
            static_cast<int>(std::lround(io.DisplaySize.y)),
            note_buf_, have_probe_ ? &probe_res_ : nullptr);
        (void)res;
        return false;
      }
      return true;
    }

    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
      return false;
    }

    if (probe_seq_ != 0 && !have_probe_) {
      rex::gpu::AcfaPixelProbeResult pr = {};
      if (TryReadLivePixelProbe(pr) && pr.seq >= probe_seq_) {
        probe_res_ = pr;
        have_probe_ = true;
      }
    }

    ImDrawList* fg = ImGui::GetForegroundDrawList();
    const ImVec2 disp = io.DisplaySize;

    fg->AddRect(ImVec2(2.0f, 2.0f), ImVec2(disp.x - 2.0f, disp.y - 2.0f),
                IM_COL32(92, 212, 255, 210), 0.0f, 0, 2.5f);

    const char* banner =
        (phase_ == Phase::kCircle)
            ? "F10 PIN ARTIFACT FOR NEON  |  Click & drag to circle the issue  |  ESC to cancel"
            : "F10 PIN ARTIFACT FOR NEON  |  Add a short note and press Enter to send  |  ESC to cancel";
    const ImVec2 txt_sz = ImGui::CalcTextSize(banner);
    const float bx0 = (disp.x - txt_sz.x) * 0.5f - 16.0f;
    const float bx1 = (disp.x + txt_sz.x) * 0.5f + 16.0f;
    fg->AddRectFilled(ImVec2(bx0, 12.0f), ImVec2(bx1, 42.0f), IM_COL32(12, 18, 24, 228), 5.0f);
    fg->AddRect(ImVec2(bx0, 12.0f), ImVec2(bx1, 42.0f), IM_COL32(92, 212, 255, 230), 5.0f, 0, 1.5f);
    fg->AddText(ImVec2(bx0 + 16.0f, 20.0f), IM_COL32(215, 245, 255, 255), banner);

    if (phase_ == Phase::kCircle) {
      ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
      ImGui::SetNextWindowSize(disp);
      constexpr ImGuiWindowFlags kCanvasFlags =
          ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
      if (ImGui::Begin("##acfa_pin_canvas", nullptr, kCanvasFlags)) {
        ImGui::InvisibleButton("##acfa_pin_drag_area", disp, ImGuiButtonFlags_MouseButtonLeft);
        if (ImGui::IsItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
          dragging_ = true;
          has_circle_ = true;
          circle_center_ = io.MousePos;
          circle_radius_ = 28.0f;
        }
        if (dragging_ && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
          const float dx = io.MousePos.x - circle_center_.x;
          const float dy = io.MousePos.y - circle_center_.y;
          circle_radius_ = std::max(18.0f, std::hypot(dx, dy));
        }
        if (dragging_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
          dragging_ = false;
          phase_ = Phase::kAnnotate;
          focus_input_ = true;
          have_probe_ = false;
          const float u = (disp.x > 1.0f) ? (circle_center_.x / disp.x) : 0.5f;
          const float v = (disp.y > 1.0f) ? (circle_center_.y / disp.y) : 0.5f;
          probe_seq_ = RequestLivePixelProbeUv(u, v);
        }
      }
      ImGui::End();
    }

    if (has_circle_) {
      fg->AddCircle(circle_center_, circle_radius_ + 2.0f, IM_COL32(100, 220, 255, 235), 64, 2.0f);
      fg->AddCircle(circle_center_, circle_radius_, IM_COL32(255, 64, 48, 255), 64, 3.0f);
      fg->AddLine(ImVec2(circle_center_.x - 10.0f, circle_center_.y),
                  ImVec2(circle_center_.x - 3.0f, circle_center_.y), IM_COL32(120, 235, 255, 255), 1.5f);
      fg->AddLine(ImVec2(circle_center_.x + 3.0f, circle_center_.y),
                  ImVec2(circle_center_.x + 10.0f, circle_center_.y), IM_COL32(120, 235, 255, 255), 1.5f);
      fg->AddLine(ImVec2(circle_center_.x, circle_center_.y - 10.0f),
                  ImVec2(circle_center_.x, circle_center_.y - 3.0f), IM_COL32(120, 235, 255, 255), 1.5f);
      fg->AddLine(ImVec2(circle_center_.x, circle_center_.y + 3.0f),
                  ImVec2(circle_center_.x, circle_center_.y + 10.0f), IM_COL32(120, 235, 255, 255), 1.5f);
    }

    if (phase_ == Phase::kAnnotate) {
      constexpr float kPopW = 470.0f;
      constexpr float kPopH = 175.0f;
      float px = circle_center_.x + circle_radius_ + 18.0f;
      if (px + kPopW > disp.x - 16.0f) {
        px = std::max(16.0f, circle_center_.x - circle_radius_ - kPopW - 18.0f);
      }
      float py = std::clamp(circle_center_.y - kPopH * 0.5f, 54.0f,
                            std::max(54.0f, disp.y - kPopH - 16.0f));

      ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.10f, 0.96f));
      ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.36f, 0.82f, 0.98f, 0.95f));
      ImGui::SetNextWindowPos(ImVec2(px, py), ImGuiCond_Always);
      ImGui::SetNextWindowSize(ImVec2(kPopW, 0.0f), ImGuiCond_Always);

      constexpr ImGuiWindowFlags kPopFlags =
          ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
          ImGuiWindowFlags_NoSavedSettings;
      if (ImGui::Begin("Pin Artifact -> Neon (AC:FA)", nullptr, kPopFlags)) {
        ImGui::Text("Center: (%d, %d)   Radius: %d px",
                    static_cast<int>(std::lround(circle_center_.x)),
                    static_cast<int>(std::lround(circle_center_.y)),
                    static_cast<int>(std::lround(circle_radius_)));

        if (have_probe_) {
          if (probe_res_.has_depth && probe_res_.linear_z < 60000.0f) {
            ImGui::TextColored(ImVec4(0.42f, 0.92f, 0.58f, 1.0f),
                               "GPU Probe: Z=%.1fm | W=(%.1f, %.1f, %.1f)",
                               probe_res_.linear_z, probe_res_.world_pos[0],
                               probe_res_.world_pos[1], probe_res_.world_pos[2]);
          } else {
            ImGui::TextColored(ImVec4(0.88f, 0.80f, 0.40f, 1.0f),
                               "GPU Probe: Sky / Background (LinearZ=%.0f)", probe_res_.linear_z);
          }
          if (probe_res_.has_gbuf) {
            const char* ncls = (probe_res_.normal_class == 1u)
                                   ? "Native"
                                   : ((probe_res_.normal_class == 2u)
                                          ? "Synth"
                                          : ((probe_res_.normal_class == 3u) ? "Neural/Ovr"
                                                                             : "Empty"));
            ImGui::TextColored(ImVec4(0.55f, 0.86f, 1.0f, 1.0f),
                               "GBuf: N=(%.2f,%.2f,%.2f) [%s] | Alb=(%.2f,%.2f,%.2f)",
                               probe_res_.world_normal[0], probe_res_.world_normal[1],
                               probe_res_.world_normal[2], ncls, probe_res_.albedo[0],
                               probe_res_.albedo[1], probe_res_.albedo[2]);
          }
        } else {
          ImGui::TextDisabled("Probing GPU Linear-Z & G-Buffer...");
        }

        ImGui::Spacing();
        if (focus_input_) {
          ImGui::SetKeyboardFocusHere();
          focus_input_ = false;
        }
        ImGui::SetNextItemWidth(-1.0f);
        const bool enter_pressed = ImGui::InputTextWithHint(
            "##acfa_pin_note", "What looks wrong here? (press Enter to send)", note_buf_,
            sizeof(note_buf_), ImGuiInputTextFlags_EnterReturnsTrue);

        ImGui::Spacing();
        if (enter_pressed || ImGui::Button("Send Pin to Neon (Enter)")) {
          pending_submit_frames_ = 2;
        }
        ImGui::SameLine();
        if (ImGui::Button("Re-circle")) {
          phase_ = Phase::kCircle;
          has_circle_ = false;
          have_probe_ = false;
          probe_seq_ = 0;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel (ESC)")) {
          ImGui::End();
          ImGui::PopStyleColor(2);
          return false;
        }
      }
      ImGui::End();
      ImGui::PopStyleColor(2);
    }

    return true;
  }

 private:
  enum class Phase { kCircle, kAnnotate };

  Phase phase_ = Phase::kCircle;
  bool dragging_ = false;
  bool has_circle_ = false;
  bool focus_input_ = false;
  int pending_submit_frames_ = 0;
  ImVec2 circle_center_{0.0f, 0.0f};
  float circle_radius_ = 32.0f;
  uint64_t probe_seq_ = 0;
  bool have_probe_ = false;
  rex::gpu::AcfaPixelProbeResult probe_res_{};
  char note_buf_[256]{};
};

void DrawClippedSegment3D(ImDrawList* fg, const rex::gpu::AcfaLiveCameraSnapshot& cam,
                          const ImVec2& disp, const float a[3], const float b[3], ImU32 col,
                          float thickness) {
  float ax = cam.vp[0] * a[0] + cam.vp[1] * a[1] + cam.vp[2] * a[2] + cam.vp[3];
  float ay = cam.vp[4] * a[0] + cam.vp[5] * a[1] + cam.vp[6] * a[2] + cam.vp[7];
  float aw = cam.vp[12] * a[0] + cam.vp[13] * a[1] + cam.vp[14] * a[2] + cam.vp[15];

  float bx = cam.vp[0] * b[0] + cam.vp[1] * b[1] + cam.vp[2] * b[2] + cam.vp[3];
  float by = cam.vp[4] * b[0] + cam.vp[5] * b[1] + cam.vp[6] * b[2] + cam.vp[7];
  float bw = cam.vp[12] * b[0] + cam.vp[13] * b[1] + cam.vp[14] * b[2] + cam.vp[15];

  constexpr float kNearW = 0.15f;
  if (aw < kNearW && bw < kNearW) {
    return;
  }
  if (aw < kNearW) {
    const float denom = bw - aw;
    if (std::abs(denom) <= 1e-6f) return;
    const float t = (kNearW - aw) / denom;
    ax += (bx - ax) * t;
    ay += (by - ay) * t;
    aw = kNearW;
  } else if (bw < kNearW) {
    const float denom = aw - bw;
    if (std::abs(denom) <= 1e-6f) return;
    const float t = (kNearW - bw) / denom;
    bx += (ax - bx) * t;
    by += (ay - by) * t;
    bw = kNearW;
  }

  const ImVec2 p0((ax / aw * 0.5f + 0.5f) * disp.x, (0.5f - ay / aw * 0.5f) * disp.y);
  const ImVec2 p1((bx / bw * 0.5f + 0.5f) * disp.x, (0.5f - by / bw * 0.5f) * disp.y);
  const float max_x = disp.x * 4.0f;
  const float max_y = disp.y * 4.0f;
  if (!std::isfinite(p0.x) || !std::isfinite(p0.y) || !std::isfinite(p1.x) ||
      !std::isfinite(p1.y)) {
    return;
  }
  if ((p0.x < -max_x && p1.x < -max_x) || (p0.x > disp.x + max_x && p1.x > disp.x + max_x) ||
      (p0.y < -max_y && p1.y < -max_y) || (p0.y > disp.y + max_y && p1.y > disp.y + max_y)) {
    return;
  }
  fg->AddLine(p0, p1, col, thickness);
}

void DrawWireframeGlobe3D(ImDrawList* fg, const rex::gpu::AcfaLiveCameraSnapshot& cam,
                          const ImVec2& disp, const float center[3], float radius,
                          ImU32 col_equator, ImU32 col_rings, float thickness, int lat_bands,
                          int lon_meridians, int circle_segs) {
  if (radius <= 1e-3f || disp.x <= 1.0f || disp.y <= 1.0f) {
    return;
  }
  constexpr float kPi = 3.14159265359f;
  constexpr float kTwoPi = 6.28318530718f;

  // Latitude rings (equator + symmetric north/south parallels)
  for (int b = -lat_bands; b <= lat_bands; ++b) {
    const float phi = (static_cast<float>(b) / static_cast<float>(lat_bands + 1)) * (kPi * 0.5f);
    const float y = center[1] + radius * std::sin(phi);
    const float r_ring = radius * std::cos(phi);
    const bool is_eq = (b == 0);
    const ImU32 col = is_eq ? col_equator : col_rings;
    const float thick = is_eq ? (thickness * 1.25f) : thickness;
    float prev[3] = {center[0] + r_ring, y, center[2]};
    for (int s = 1; s <= circle_segs; ++s) {
      const float th = (static_cast<float>(s) / static_cast<float>(circle_segs)) * kTwoPi;
      const float cur[3] = {center[0] + r_ring * std::cos(th), y,
                            center[2] + r_ring * std::sin(th)};
      DrawClippedSegment3D(fg, cam, disp, prev, cur, col, thick);
      prev[0] = cur[0];
      prev[1] = cur[1];
      prev[2] = cur[2];
    }
  }

  // Full great-circle longitude meridians
  for (int m = 0; m < lon_meridians; ++m) {
    const float az = (static_cast<float>(m) / static_cast<float>(lon_meridians)) * kPi;
    const float cos_az = std::cos(az);
    const float sin_az = std::sin(az);
    float prev[3] = {center[0] + radius * cos_az, center[1], center[2] + radius * sin_az};
    for (int s = 1; s <= circle_segs; ++s) {
      const float ang = (static_cast<float>(s) / static_cast<float>(circle_segs)) * kTwoPi;
      const float c = std::cos(ang);
      const float sn = std::sin(ang);
      const float cur[3] = {center[0] + radius * c * cos_az, center[1] + radius * sn,
                            center[2] + radius * c * sin_az};
      DrawClippedSegment3D(fg, cam, disp, prev, cur, col_rings, thickness);
      prev[0] = cur[0];
      prev[1] = cur[1];
      prev[2] = cur[2];
    }
  }
}

bool ProjectWorldPoint3D(const rex::gpu::AcfaLiveCameraSnapshot& cam, const ImVec2& disp,
                         const float w[3], ImVec2& out_px, float& out_depth) {
  if (!cam.valid || disp.x <= 1.0f || disp.y <= 1.0f) {
    return false;
  }
  const float cx = cam.vp[0] * w[0] + cam.vp[1] * w[1] + cam.vp[2] * w[2] + cam.vp[3];
  const float cy = cam.vp[4] * w[0] + cam.vp[5] * w[1] + cam.vp[6] * w[2] + cam.vp[7];
  const float cw = cam.vp[12] * w[0] + cam.vp[13] * w[1] + cam.vp[14] * w[2] + cam.vp[15];
  if (cw <= 0.1f) {
    return false;
  }
  out_px.x = (cx / cw * 0.5f + 0.5f) * disp.x;
  out_px.y = (0.5f - cy / cw * 0.5f) * disp.y;
  out_depth = cw;
  return true;
}

void DrawWireframeBox3D(ImDrawList* fg, const rex::gpu::AcfaLiveCameraSnapshot& cam,
                        const ImVec2& disp, const float center[3], const float extents[3],
                        float yaw_deg, ImU32 col, float thickness = 1.4f) {
  if (!cam.valid || disp.x <= 1.0f || disp.y <= 1.0f) {
    return;
  }
  const float rad = yaw_deg * (3.14159265358979323846f / 180.0f);
  const float c = std::cos(rad);
  const float s = std::sin(rad);
  ImVec2 pts[8]{};
  bool vis[8]{};
  for (int i = 0; i < 8; ++i) {
    const float lx = ((i & 1) ? 1.0f : -1.0f) * extents[0];
    const float ly = ((i & 2) ? 1.0f : -1.0f) * extents[1];
    const float lz = ((i & 4) ? 1.0f : -1.0f) * extents[2];
    const float w[3] = {
        center[0] + lx * c + lz * s,
        center[1] + ly,
        center[2] - lx * s + lz * c,
    };
    float d = 0.0f;
    vis[i] = ProjectWorldPoint3D(cam, disp, w, pts[i], d);
  }
  static constexpr int kEdges[12][2] = {
      {0, 1}, {2, 3}, {4, 5}, {6, 7},
      {0, 2}, {1, 3}, {4, 6}, {5, 7},
      {0, 4}, {1, 5}, {2, 6}, {3, 7},
  };
  for (const auto& e : kEdges) {
    if (vis[e[0]] && vis[e[1]]) {
      fg->AddLine(pts[e[0]], pts[e[1]], col, thickness);
    }
  }
}

void DrawAllPointLightGlobes3D(ImDrawList* fg, const rex::gpu::AcfaLiveCameraSnapshot& cam,
                               const ImVec2& disp, const std::vector<CustomPointLight>& custom_lights,
                               size_t selected_idx, bool has_selection,
                               const rex::gpu::AcfaPointLightSnapshot* native_snap,
                               bool show_outer_all, bool show_native, bool native_disabled,
                               std::vector<ImVec2>* out_screen_pts,
                               std::vector<bool>* out_screen_vis,
                               std::vector<ImVec2>* out_native_pts = nullptr,
                               std::vector<bool>* out_native_vis = nullptr,
                               bool in_editor = false) {
  if (!cam.valid || disp.x <= 1.0f || disp.y <= 1.0f) {
    return;
  }

  // 1. Custom map pointlights: 3D green wireframe core globe + outer attenuation wireframe globe.
  for (size_t i = 0; i < custom_lights.size(); ++i) {
    const auto& l = custom_lights[i];
    const bool is_sel = has_selection && (i == selected_idx);
    const float core_r = std::clamp(l.radius * 0.06f, 0.75f, 3.0f);

    if (l.enabled) {
      if (is_sel) {
        // Outer attenuation-radius 3D green wireframe globe for selected light
        DrawWireframeGlobe3D(fg, cam, disp, l.pos, l.radius, IM_COL32(95, 255, 145, 150),
                             IM_COL32(55, 235, 105, 88), 1.0f, 2, 4, 28);
        // Bright neon green core 3D wireframe globe
        DrawWireframeGlobe3D(fg, cam, disp, l.pos, core_r, IM_COL32(115, 255, 150, 255),
                             IM_COL32(60, 245, 110, 215), 1.55f, 2, 5, 22);
      } else {
        if (show_outer_all) {
          DrawWireframeGlobe3D(fg, cam, disp, l.pos, l.radius, IM_COL32(65, 230, 110, 95),
                               IM_COL32(45, 200, 90, 58), 0.9f, 1, 3, 22);
        }
        DrawWireframeGlobe3D(fg, cam, disp, l.pos, core_r, IM_COL32(65, 235, 112, 225),
                             IM_COL32(42, 200, 88, 175), 1.15f, 2, 4, 18);
      }
    } else {
      DrawWireframeGlobe3D(fg, cam, disp, l.pos, core_r, IM_COL32(95, 145, 105, 110),
                           IM_COL32(70, 115, 80, 75), 1.0f, 1, 3, 14);
    }

    ImVec2 pt{};
    float d = 0.0f;
    if (ProjectWorldPoint3D(cam, disp, l.pos, pt, d)) {
      if (out_screen_pts && i < out_screen_pts->size()) (*out_screen_pts)[i] = pt;
      if (out_screen_vis && i < out_screen_vis->size()) (*out_screen_vis)[i] = true;

      // Tiny inner emitter color dot so the user can see the light's tint inside the green globe
      const ImU32 emit_col = IM_COL32(
          static_cast<int>(std::clamp(l.color[0] * 255.0f, 0.0f, 255.0f)),
          static_cast<int>(std::clamp(l.color[1] * 255.0f, 0.0f, 255.0f)),
          static_cast<int>(std::clamp(l.color[2] * 255.0f, 0.0f, 255.0f)),
          l.enabled ? 245 : 90);
      fg->AddCircleFilled(pt, is_sel ? 4.5f : 3.2f, emit_col, 14);
      if (is_sel) {
        fg->AddLine(ImVec2(pt.x - 10.0f, pt.y), ImVec2(pt.x + 10.0f, pt.y),
                    IM_COL32(140, 255, 165, 220), 1.2f);
        fg->AddLine(ImVec2(pt.x, pt.y - 10.0f), ImVec2(pt.x, pt.y + 10.0f),
                    IM_COL32(140, 255, 165, 220), 1.2f);
      }
      static const char* kAnimBadges[] = {"", " [SlowPulse]", " [FastPulse]", " [Flicker]"};
      const char* anim_tag = kAnimBadges[std::min(l.anim_mode, 3u)];
      char lbl[140];
      std::snprintf(lbl, sizeof(lbl), "#%zu%s (%.1fm, R=%.0fm)%s%s%s", i + 1,
                    l.overrides_native ? " [Native Ovr]" : "", d, l.radius,
                    l.cast_shadows ? " [S]" : "", anim_tag, l.enabled ? "" : " [Off]");
      fg->AddText(ImVec2(pt.x + 12.0f, pt.y - 8.0f),
                  is_sel ? IM_COL32(165, 255, 185, 255) : IM_COL32(195, 250, 210, 225), lbl);
    }
  }

  // 2. Harvested native in-game scene pointlights: emerald/mint-green 3D wireframe globes.
  if (show_native && native_snap && native_snap->light_count > 0u) {
    const uint32_t cnt =
        std::min(native_snap->light_count, rex::gpu::AcfaPointLightSnapshot::kMaxLights);
    for (uint32_t i = 0; i < cnt; ++i) {
      const auto& nl = native_snap->lights[i];
      const float pos[3] = {nl.pos_inv_range[0], nl.pos_inv_range[1], nl.pos_inv_range[2]};

      // Skip drawing duplicate wireframe globe if this native light is already overridden by a custom light.
      bool is_overridden = false;
      for (const auto& cl : custom_lights) {
        if (!cl.overrides_native) continue;
        const float dx = cl.native_origin[0] - pos[0];
        const float dy = cl.native_origin[1] - pos[1];
        const float dz = cl.native_origin[2] - pos[2];
        if ((dx * dx + dy * dy + dz * dz) <= 4.0f) {
          is_overridden = true;
          break;
        }
      }
      if (is_overridden) {
        continue;
      }

      const float rad = std::clamp(nl.color_radius[3], 1.0f, 500.0f);
      const float core_r = std::clamp(rad * 0.055f, 0.75f, 2.75f);

      if (show_outer_all) {
        DrawWireframeGlobe3D(fg, cam, disp, pos, rad,
                             native_disabled ? IM_COL32(160, 145, 95, 60)
                                             : IM_COL32(85, 255, 195, 85),
                             native_disabled ? IM_COL32(130, 115, 75, 40)
                                             : IM_COL32(55, 215, 165, 50),
                             0.85f, 1, 3, 20);
      }
      DrawWireframeGlobe3D(fg, cam, disp, pos, core_r,
                           native_disabled ? IM_COL32(195, 160, 95, 150)
                                           : IM_COL32(95, 255, 190, 235),
                           native_disabled ? IM_COL32(155, 125, 75, 110)
                                           : IM_COL32(55, 225, 155, 180),
                           1.15f, 2, 4, 18);

      ImVec2 pt{};
      float d = 0.0f;
      if (ProjectWorldPoint3D(cam, disp, pos, pt, d)) {
        if (out_native_pts && i < out_native_pts->size()) (*out_native_pts)[i] = pt;
        if (out_native_vis && i < out_native_vis->size()) (*out_native_vis)[i] = true;
        const float max_c =
            std::max({nl.color_radius[0], nl.color_radius[1], nl.color_radius[2], 1.0f});
        const ImU32 emit_col = IM_COL32(
            static_cast<int>(std::clamp((nl.color_radius[0] / max_c) * 255.0f, 0.0f, 255.0f)),
            static_cast<int>(std::clamp((nl.color_radius[1] / max_c) * 255.0f, 0.0f, 255.0f)),
            static_cast<int>(std::clamp((nl.color_radius[2] / max_c) * 255.0f, 0.0f, 255.0f)),
            native_disabled ? 110 : 240);
        fg->AddCircleFilled(pt, 3.2f, emit_col, 12);
        char lbl[112];
        std::snprintf(lbl, sizeof(lbl), "Native #%u (%.1fm, R=%.0fm)%s%s", i + 1u, d, rad,
                      native_disabled ? " [OFF]" : "",
                      in_editor ? " [Click to Override]" : "");
        fg->AddText(ImVec2(pt.x + 10.0f, pt.y - 8.0f),
                    native_disabled ? IM_COL32(215, 185, 120, 175)
                                    : IM_COL32(155, 255, 215, 230),
                    lbl);
      }
    }
  }
}

class AcfaPointLightGlobesOverlay final : public rex::ui::DialogBase {
 public:
  bool WantsExclusiveInput() const override { return false; }
  bool NeedsContinuousPaint() const override { return true; }

  bool Draw(ImGuiIO& io) override {
    AcfaFoundationBridge* bridge = GetBridge();
    if (!bridge || bridge->show_pointlight_globes.load(std::memory_order_relaxed) == 0u) {
      return false;
    }
    if (bridge->pointlight_editor_open.load(std::memory_order_relaxed) != 0u) {
      return true;  // Pointlight Editor draws the globes itself while open.
    }
    rex::gpu::AcfaLiveCameraSnapshot cam{};
    if (!bridge->TryReadLiveCamera(cam)) {
      return true;
    }
    const auto custom_lights = AcfaPointLightManager::Get().GetLightsCopy();
    rex::gpu::AcfaPointLightSnapshot nat_snap{};
    const bool have_nat = bridge->TryReadNativePointLights(nat_snap);
    const bool nat_disabled =
        bridge->disable_native_point_lights.load(std::memory_order_relaxed) != 0u;
    DrawAllPointLightGlobes3D(ImGui::GetForegroundDrawList(), cam, io.DisplaySize, custom_lights,
                              0, false, have_nat ? &nat_snap : nullptr, false, true, nat_disabled,
                              nullptr, nullptr);
    return true;
  }
};

class AcfaPointLightEditorOverlay final : public rex::ui::DialogBase {
 public:
  explicit AcfaPointLightEditorOverlay(rex::ui::IUISystem& ui) : ui_(ui) {}

  bool WantsExclusiveInput() const override { return true; }

  void OnShow() override {
    place_mode_ = true;
    cubemap_place_mode_ = false;
    cube_pos_initialized_ = false;
    cube_capture_req_seq_ = 0;
    cube_ready_done_seq_ = 0;
    cube_open_name_modal_ = false;
    cube_selected_name_.clear();
    dragging_xy_ = false;
    pending_probe_seq_ = 0;
    status_msg_.clear();
    if (auto* bridge = GetBridge()) {
      bridge->pointlight_editor_open.store(1u, std::memory_order_relaxed);
      const auto snap = GetLiveMissionSnapshot();
      AcfaPointLightManager::Get().OnActiveMapChanged(
          snap.in_mission ? snap.map_id : "garage",
          snap.in_mission ? snap.map_name : "Garage / Menu", bridge);
      AcfaCubemapManager::Get().EnsureLoaded(bridge);
    }
    const size_t cnt = AcfaPointLightManager::Get().GetLightCount();
    if (selected_idx_ >= cnt) {
      selected_idx_ = (cnt > 0) ? (cnt - 1) : 0;
    }
  }

  void OnClose() override {
    if (auto* bridge = GetBridge()) {
      bridge->pointlight_editor_open.store(0u, std::memory_order_relaxed);
    }
  }

  bool Draw(ImGuiIO& io) override {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsPopupOpen("Name & Save Cubemap")) {
      if (cubemap_place_mode_ && cube_capture_req_seq_ == 0u) {
        cubemap_place_mode_ = false;
        status_msg_.clear();
      } else if (cube_capture_req_seq_ == 0u) {
        OnClose();
        ui_.ShowOverlay("acfa_debug", true);
        return false;
      }
    }

    AcfaFoundationBridge* bridge = GetBridge();
    if (!bridge) {
      return false;
    }
    bridge->pointlight_editor_open.store(1u, std::memory_order_relaxed);

    auto& mgr = AcfaPointLightManager::Get();
    rex::gpu::AcfaLiveCameraSnapshot cam{};
    const bool have_cam = bridge->TryReadLiveCamera(cam);
    const ImVec2 disp = io.DisplaySize;

    auto screen_ray_dir = [&](float u, float v, float out_dir[3]) -> bool {
      if (!have_cam) {
        return false;
      }
      const float ndc_x = u * 2.0f - 1.0f;
      const float ndc_y = 1.0f - v * 2.0f;
      const float ndc_z = cam.is_reversed_z ? 0.1f : 0.9f;
      const float wx = cam.inv_vp[0] * ndc_x + cam.inv_vp[1] * ndc_y + cam.inv_vp[2] * ndc_z +
                       cam.inv_vp[3];
      const float wy = cam.inv_vp[4] * ndc_x + cam.inv_vp[5] * ndc_y + cam.inv_vp[6] * ndc_z +
                       cam.inv_vp[7];
      const float wz = cam.inv_vp[8] * ndc_x + cam.inv_vp[9] * ndc_y + cam.inv_vp[10] * ndc_z +
                       cam.inv_vp[11];
      const float ww = cam.inv_vp[12] * ndc_x + cam.inv_vp[13] * ndc_y + cam.inv_vp[14] * ndc_z +
                       cam.inv_vp[15];
      if (std::abs(ww) <= 1e-6f) {
        return false;
      }
      float dx = (wx / ww) - cam.cam_pos[0];
      float dy = (wy / ww) - cam.cam_pos[1];
      float dz = (wz / ww) - cam.cam_pos[2];
      const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (len <= 1e-6f) {
        return false;
      }
      out_dir[0] = dx / len;
      out_dir[1] = dy / len;
      out_dir[2] = dz / len;
      return true;
    };

    // Poll active 6-face GPU cubemap capture; open naming modal as soon as it finishes!
    if (cube_capture_req_seq_ != 0u) {
      bool cap_failed = false;
      if (AcfaCubemapManager::Get().IsCaptureFinished(cube_capture_req_seq_, bridge, cap_failed)) {
        const uint64_t finished_seq = cube_capture_req_seq_;
        cube_capture_req_seq_ = 0u;
        if (cap_failed) {
          status_ok_ = false;
          status_msg_ = "Cubemap capture failed on GPU.";
        } else {
          cube_ready_done_seq_ = finished_seq;
          const size_t next_idx = AcfaCubemapManager::Get().GetCount() + 1u;
          std::snprintf(cube_name_buf_, sizeof(cube_name_buf_), "%s Room %zu",
                        mgr.GetActiveMapName().c_str(), next_idx);
          cube_open_name_modal_ = true;
          status_ok_ = true;
          status_msg_ = "6-face HDR cubemap captured! Name and Submit to save.";
        }
      }
    }

    // Resolve pending 1-frame GPU pixel probe from a viewport click to spawn a new light or cubemap probe.
    if (pending_probe_seq_ != 0) {
      rex::gpu::AcfaPixelProbeResult pr{};
      if (TryReadLivePixelProbe(pr) && pr.seq >= pending_probe_seq_) {
        pending_probe_seq_ = 0;
        float hit_pos[3]{};
        if (pr.has_depth && pr.has_world_pos && pr.linear_z > 0.2f && pr.linear_z < 50000.0f) {
          float dx = pr.world_pos[0] - cam.cam_pos[0];
          float dy = pr.world_pos[1] - cam.cam_pos[1];
          float dz = pr.world_pos[2] - cam.cam_pos[2];
          const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
          if (have_cam && dist > 2.5f) {
            const float pull = std::min(cubemap_place_mode_ ? 3.5f : 1.5f, dist * 0.18f);
            const float s = (dist - pull) / dist;
            hit_pos[0] = cam.cam_pos[0] + dx * s;
            hit_pos[1] = cam.cam_pos[1] + dy * s;
            hit_pos[2] = cam.cam_pos[2] + dz * s;
          } else {
            hit_pos[0] = pr.world_pos[0];
            hit_pos[1] = pr.world_pos[1];
            hit_pos[2] = pr.world_pos[2];
          }
        } else {
          float rdir[3] = {cam.cam_forward[0], cam.cam_forward[1], cam.cam_forward[2]};
          screen_ray_dir(pending_click_u_, pending_click_v_, rdir);
          hit_pos[0] = cam.cam_pos[0] + rdir[0] * 25.0f;
          hit_pos[1] = cam.cam_pos[1] + rdir[1] * 25.0f;
          hit_pos[2] = cam.cam_pos[2] + rdir[2] * 25.0f;
        }
        if (cubemap_place_mode_) {
          cube_pos_[0] = hit_pos[0];
          cube_pos_[1] = hit_pos[1];
          cube_pos_[2] = hit_pos[2];
          cube_pos_initialized_ = true;
          status_ok_ = true;
          status_msg_ = "Cubemap probe placed (Scroll = Z space, Drag = X/Y, then Generate)";
        } else {
          CustomPointLight nl{};
          nl.name = "Pointlight " + std::to_string(mgr.GetLightCount() + 1);
          nl.pos[0] = hit_pos[0];
          nl.pos[1] = hit_pos[1];
          nl.pos[2] = hit_pos[2];
          selected_idx_ = mgr.AddLight(nl, bridge);
          place_mode_ = false;
          status_ok_ = true;
          status_msg_ = "Created " + nl.name + " (Scroll wheel to move in Z space)";
        }
      }
    }

    auto lights = mgr.GetLightsCopy();
    if (!lights.empty() && selected_idx_ >= lights.size()) {
      selected_idx_ = lights.size() - 1;
    }

    rex::gpu::AcfaPointLightSnapshot native_snap{};
    const bool have_native = bridge->TryReadNativePointLights(native_snap);
    const bool native_disabled =
        bridge->disable_native_point_lights.load(std::memory_order_relaxed) != 0u;

    ImDrawList* fg = ImGui::GetForegroundDrawList();

    // Subtle editor border & top instruction banner.
    fg->AddRect(ImVec2(2.0f, 2.0f), ImVec2(disp.x - 2.0f, disp.y - 2.0f),
                place_mode_ ? IM_COL32(255, 196, 64, 210) : IM_COL32(72, 245, 120, 195), 0.0f, 0,
                2.0f);
    // Helper: select an existing override for a native light, or clone it into a Forward+
    // replacement light (surgically suppressing the original native slot in the guest shader).
    auto select_or_override_native = [&](const rex::gpu::AcfaPointLightEntry& nl,
                                         uint32_t native_idx) {
      const float npos[3] = {nl.pos_inv_range[0], nl.pos_inv_range[1], nl.pos_inv_range[2]};
      for (size_t k = 0; k < lights.size(); ++k) {
        if (!lights[k].overrides_native) continue;
        const float dx = lights[k].native_origin[0] - npos[0];
        const float dy = lights[k].native_origin[1] - npos[1];
        const float dz = lights[k].native_origin[2] - npos[2];
        if ((dx * dx + dy * dy + dz * dz) <= 4.0f) {
          selected_idx_ = k;
          place_mode_ = false;
          status_ok_ = true;
          status_msg_ = "Selected existing override: " + lights[k].name;
          return;
        }
      }
      auto linear_to_srgb = [](float c) -> float {
        c = std::clamp(c, 0.0f, 1.0f);
        return (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f);
      };
      const float r_lin = std::max(0.0f, nl.color_radius[0]);
      const float g_lin = std::max(0.0f, nl.color_radius[1]);
      const float b_lin = std::max(0.0f, nl.color_radius[2]);
      const float peak = std::max({r_lin, g_lin, b_lin, 1e-4f});

      CustomPointLight cl{};
      cl.name = "Native Light #" + std::to_string(native_idx + 1u);
      cl.pos[0] = npos[0];
      cl.pos[1] = npos[1];
      cl.pos[2] = npos[2];
      cl.color[0] = linear_to_srgb(r_lin / peak);
      cl.color[1] = linear_to_srgb(g_lin / peak);
      cl.color[2] = linear_to_srgb(b_lin / peak);
      cl.intensity = std::clamp(peak * 2.5f, 0.25f, 30.0f);
      cl.radius = std::clamp(nl.color_radius[3], 1.0f, 500.0f);
      cl.falloff_exp = 0.35f;  // Wide smooth falloff matching native AC:FA pointlights
      cl.volfog_amount = 0.0f;
      cl.enabled = true;
      cl.cast_shadows = false;
      cl.anim_mode = 0u;
      cl.overrides_native = true;
      cl.native_origin[0] = npos[0];
      cl.native_origin[1] = npos[1];
      cl.native_origin[2] = npos[2];

      selected_idx_ = mgr.AddLight(cl, bridge);
      lights = mgr.GetLightsCopy();
      place_mode_ = false;
      status_ok_ = true;
      status_msg_ = "Overriding " + cl.name + " (Configure Shadows/Pulse/Flicker & Save)";
    };

    const char* banner =
        cubemap_place_mode_
            ? "CREATE CUBEMAP (BPCEM)  |  Click scene to drop probe  |  Scroll = Z Space  |  "
              "Left-Drag = Move X/Y  |  Click 'Generate Cubemap Here'"
            : (place_mode_
                   ? "CREATE POINTLIGHT  |  Click empty scene to place OR click any green globe to "
                     "select/override  |  ESC to finish"
                   : "POINTLIGHT EDITOR  |  Click globe = Select/Override  |  Scroll = Z Space  |  "
                     "Left-Drag = Move X/Y  |  ESC to finish");
    const ImVec2 txt_sz = ImGui::CalcTextSize(banner);
    const float bx0 = (disp.x - txt_sz.x) * 0.5f - 16.0f;
    const float bx1 = (disp.x + txt_sz.x) * 0.5f + 16.0f;
    fg->AddRectFilled(ImVec2(bx0, 10.0f), ImVec2(bx1, 38.0f), IM_COL32(12, 16, 22, 232), 5.0f);
    fg->AddRect(ImVec2(bx0, 10.0f), ImVec2(bx1, 38.0f),
                cubemap_place_mode_
                    ? IM_COL32(64, 232, 255, 240)
                    : (place_mode_ ? IM_COL32(255, 200, 72, 230) : IM_COL32(72, 245, 120, 220)),
                5.0f, 0, 1.5f);
    fg->AddText(ImVec2(bx0 + 16.0f, 17.0f), IM_COL32(230, 255, 238, 255), banner);

    // Draw 3D-projected green wireframe globes for all custom & native point lights in Z space,
    // plus cyan 3D probe globe & parallax box when placing or inspecting a cubemap.
    std::vector<ImVec2> screen_pts(lights.size(), ImVec2(-1000.0f, -1000.0f));
    std::vector<bool> screen_vis(lights.size(), false);
    const uint32_t nat_vis_cnt =
        have_native ? std::min(native_snap.light_count, rex::gpu::AcfaPointLightSnapshot::kMaxLights)
                    : 0u;
    std::vector<ImVec2> native_pts(nat_vis_cnt, ImVec2(-1000.0f, -1000.0f));
    std::vector<bool> native_vis(nat_vis_cnt, false);
    if (have_cam) {
      DrawAllPointLightGlobes3D(fg, cam, disp, lights, selected_idx_, !lights.empty(),
                                have_native ? &native_snap : nullptr, show_outer_all_,
                                show_native_lights_, native_disabled, &screen_pts, &screen_vis,
                                &native_pts, &native_vis, true);
      if (cubemap_place_mode_ && cube_pos_initialized_) {
        const float box_c[3] = {cube_pos_[0] + cube_box_offset_[0],
                                cube_pos_[1] + cube_box_offset_[1],
                                cube_pos_[2] + cube_box_offset_[2]};
        DrawWireframeBox3D(fg, cam, disp, box_c, cube_box_extents_, cube_box_yaw_deg_,
                           IM_COL32(72, 235, 255, 165), 1.5f);
        DrawWireframeGlobe3D(fg, cam, disp, cube_pos_, 1.8f, IM_COL32(95, 248, 255, 255),
                             IM_COL32(45, 200, 240, 210), 1.8f, 2, 5, 22);
        ImVec2 cpt{};
        float cd = 0.0f;
        if (ProjectWorldPoint3D(cam, disp, cube_pos_, cpt, cd)) {
          fg->AddCircleFilled(cpt, 5.0f, IM_COL32(120, 255, 255, 255), 16);
          char clbl[96];
          std::snprintf(clbl, sizeof(clbl), "CUBEMAP PROBE (%.1fm)", cd);
          fg->AddText(ImVec2(cpt.x + 12.0f, cpt.y - 8.0f), IM_COL32(150, 250, 255, 255), clbl);
        }
      } else if (!cube_selected_name_.empty()) {
        SavedCubemapEntry sel_cm{};
        if (AcfaCubemapManager::Get().FindByName(cube_selected_name_, sel_cm)) {
          DrawWireframeBox3D(fg, cam, disp, sel_cm.box_center, sel_cm.box_extents,
                             sel_cm.box_yaw_deg, IM_COL32(255, 215, 90, 170), 1.5f);
          DrawWireframeGlobe3D(fg, cam, disp, sel_cm.probe_pos, 1.5f, IM_COL32(90, 240, 255, 240),
                               IM_COL32(45, 190, 235, 190), 1.5f, 2, 4, 18);
        }
      }
    }

    // Full-screen interactive viewport canvas (sits behind the inspector window).
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(disp);
    constexpr ImGuiWindowFlags kCanvasFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (ImGui::Begin("##acfa_pl_canvas", nullptr, kCanvasFlags)) {
      ImGui::InvisibleButton("##acfa_pl_hit", disp, ImGuiButtonFlags_MouseButtonLeft);
      const bool hovered = ImGui::IsItemHovered();

      if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (cubemap_place_mode_) {
          // Check if clicking near the existing cubemap probe globe to drag X/Y, else drop at scene depth!
          bool hit_probe = false;
          if (have_cam && cube_pos_initialized_) {
            ImVec2 cpt{};
            float cd = 0.0f;
            if (ProjectWorldPoint3D(cam, disp, cube_pos_, cpt, cd)) {
              const float dx = io.MousePos.x - cpt.x;
              const float dy = io.MousePos.y - cpt.y;
              if (dx * dx + dy * dy < 36.0f * 36.0f) {
                hit_probe = true;
              }
            }
          }
          if (hit_probe) {
            dragging_xy_ = true;
          } else {
            pending_click_u_ = (disp.x > 1.0f) ? std::clamp(io.MousePos.x / disp.x, 0.0f, 1.0f) : 0.5f;
            pending_click_v_ = (disp.y > 1.0f) ? std::clamp(io.MousePos.y / disp.y, 0.0f, 1.0f) : 0.5f;
            pending_probe_seq_ = RequestLivePixelProbeUv(pending_click_u_, pending_click_v_);
            dragging_xy_ = true;
          }
        } else {
          // 1. Check if clicking an existing custom / overridden pointlight globe first.
          size_t hit_idx = SIZE_MAX;
          float best_d2 = 28.0f * 28.0f;
          for (size_t i = 0; i < lights.size(); ++i) {
            if (!screen_vis[i]) continue;
            const float dx = io.MousePos.x - screen_pts[i].x;
            const float dy = io.MousePos.y - screen_pts[i].y;
            const float d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
              best_d2 = d2;
              hit_idx = i;
            }
          }
          // 2. Check if clicking an un-overridden native scene pointlight globe.
          uint32_t hit_native = UINT32_MAX;
          float best_nat_d2 = 34.0f * 34.0f;
          if (hit_idx == SIZE_MAX && show_native_lights_ && have_native) {
            for (uint32_t i = 0u; i < nat_vis_cnt; ++i) {
              if (!native_vis[i]) continue;
              const float dx = io.MousePos.x - native_pts[i].x;
              const float dy = io.MousePos.y - native_pts[i].y;
              const float d2 = dx * dx + dy * dy;
              if (d2 < best_nat_d2) {
                best_nat_d2 = d2;
                hit_native = i;
              }
            }
          }

          if (hit_idx != SIZE_MAX) {
            selected_idx_ = hit_idx;
            place_mode_ = false;
            dragging_xy_ = true;
          } else if (hit_native != UINT32_MAX) {
            select_or_override_native(native_snap.lights[hit_native], hit_native);
          } else if (place_mode_) {
            pending_click_u_ = (disp.x > 1.0f) ? std::clamp(io.MousePos.x / disp.x, 0.0f, 1.0f) : 0.5f;
            pending_click_v_ = (disp.y > 1.0f) ? std::clamp(io.MousePos.y / disp.y, 0.0f, 1.0f) : 0.5f;
            pending_probe_seq_ = RequestLivePixelProbeUv(pending_click_u_, pending_click_v_);
          } else if (!lights.empty()) {
            dragging_xy_ = true;
          }
        }
      }

      // Left-drag repositions the cubemap probe or selected light along its current camera Z-depth plane.
      if (dragging_xy_ && ImGui::IsMouseDown(ImGuiMouseButton_Left) && have_cam &&
          pending_probe_seq_ == 0u) {
        if (cubemap_place_mode_ && cube_pos_initialized_) {
          const float rx = cube_pos_[0] - cam.cam_pos[0];
          const float ry = cube_pos_[1] - cam.cam_pos[1];
          const float rz = cube_pos_[2] - cam.cam_pos[2];
          const float cur_z = std::max(
              1.0f, rx * cam.cam_forward[0] + ry * cam.cam_forward[1] + rz * cam.cam_forward[2]);
          const float u = (disp.x > 1.0f) ? std::clamp(io.MousePos.x / disp.x, 0.0f, 1.0f) : 0.5f;
          const float v = (disp.y > 1.0f) ? std::clamp(io.MousePos.y / disp.y, 0.0f, 1.0f) : 0.5f;
          float rdir[3]{};
          if (screen_ray_dir(u, v, rdir)) {
            const float denom = rdir[0] * cam.cam_forward[0] + rdir[1] * cam.cam_forward[1] +
                                rdir[2] * cam.cam_forward[2];
            if (denom > 0.05f) {
              const float t = cur_z / denom;
              cube_pos_[0] = cam.cam_pos[0] + rdir[0] * t;
              cube_pos_[1] = cam.cam_pos[1] + rdir[1] * t;
              cube_pos_[2] = cam.cam_pos[2] + rdir[2] * t;
            }
          }
        } else if (!cubemap_place_mode_ && !lights.empty()) {
          CustomPointLight l = lights[selected_idx_];
          const float rx = l.pos[0] - cam.cam_pos[0];
          const float ry = l.pos[1] - cam.cam_pos[1];
          const float rz = l.pos[2] - cam.cam_pos[2];
          const float cur_z = std::max(
              1.0f, rx * cam.cam_forward[0] + ry * cam.cam_forward[1] + rz * cam.cam_forward[2]);
          const float u = (disp.x > 1.0f) ? std::clamp(io.MousePos.x / disp.x, 0.0f, 1.0f) : 0.5f;
          const float v = (disp.y > 1.0f) ? std::clamp(io.MousePos.y / disp.y, 0.0f, 1.0f) : 0.5f;
          float rdir[3]{};
          if (screen_ray_dir(u, v, rdir)) {
            const float denom =
                rdir[0] * cam.cam_forward[0] + rdir[1] * cam.cam_forward[1] + rdir[2] * cam.cam_forward[2];
            if (denom > 0.05f) {
              const float t = cur_z / denom;
              l.pos[0] = cam.cam_pos[0] + rdir[0] * t;
              l.pos[1] = cam.cam_pos[1] + rdir[1] * t;
              l.pos[2] = cam.cam_pos[2] + rdir[2] * t;
              mgr.UpdateLight(selected_idx_, l, bridge);
              lights[selected_idx_] = l;
            }
          }
        }
      }
      if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        dragging_xy_ = false;
      }

      // Mouse wheel moves the cubemap probe or selected light smoothly forward/backward in Z space!
      if (hovered && std::abs(io.MouseWheel) > 1e-4f && have_cam) {
        if (cubemap_place_mode_ && cube_pos_initialized_) {
          float dx = cube_pos_[0] - cam.cam_pos[0];
          float dy = cube_pos_[1] - cam.cam_pos[1];
          float dz = cube_pos_[2] - cam.cam_pos[2];
          const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
          float dir_x = cam.cam_forward[0], dir_y = cam.cam_forward[1], dir_z = cam.cam_forward[2];
          if (dist > 0.25f) {
            dir_x = dx / dist;
            dir_y = dy / dist;
            dir_z = dz / dist;
          }
          float step = std::max(0.5f, dist * 0.07f);
          if (io.KeyShift) step *= 0.25f;
          if (io.KeyCtrl) step *= 3.0f;
          const float new_dist = std::clamp(dist + io.MouseWheel * step, 1.0f, 2000.0f);
          cube_pos_[0] = cam.cam_pos[0] + dir_x * new_dist;
          cube_pos_[1] = cam.cam_pos[1] + dir_y * new_dist;
          cube_pos_[2] = cam.cam_pos[2] + dir_z * new_dist;
        } else if (!cubemap_place_mode_ && !lights.empty()) {
          CustomPointLight l = lights[selected_idx_];
          float dx = l.pos[0] - cam.cam_pos[0];
          float dy = l.pos[1] - cam.cam_pos[1];
          float dz = l.pos[2] - cam.cam_pos[2];
          const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
          float dir_x = cam.cam_forward[0], dir_y = cam.cam_forward[1], dir_z = cam.cam_forward[2];
          if (dist > 0.25f) {
            dir_x = dx / dist;
            dir_y = dy / dist;
            dir_z = dz / dist;
          }
          float step = std::max(0.5f, dist * 0.07f);
          if (io.KeyShift) step *= 0.25f;
          if (io.KeyCtrl) step *= 3.0f;
          const float new_dist = std::clamp(dist + io.MouseWheel * step, 1.0f, 2000.0f);
          l.pos[0] = cam.cam_pos[0] + dir_x * new_dist;
          l.pos[1] = cam.cam_pos[1] + dir_y * new_dist;
          l.pos[2] = cam.cam_pos[2] + dir_z * new_dist;
          mgr.UpdateLight(selected_idx_, l, bridge);
          lights[selected_idx_] = l;
        }
      }
    }
    ImGui::End();

    // Floating Pointlight Inspector Panel (top-right).
    ImGui::SetNextWindowPos(ImVec2(disp.x - 375.0f, 52.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(360.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.08f, 0.11f, 0.94f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.36f, 0.80f, 0.98f, 0.90f));
    if (ImGui::Begin("Pointlight Editor (AC:FA)", nullptr,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
      ImGui::Text("Map: %s (%s)", mgr.GetActiveMapName().c_str(), mgr.GetActiveMapId().c_str());

      if (place_mode_ && !cubemap_place_mode_) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.52f, 0.10f, 1.0f));
        if (ImGui::Button("Click Scene... (Cancel)")) {
          place_mode_ = false;
        }
        ImGui::PopStyleColor();
      } else {
        if (ImGui::Button("+ Create Pointlight")) {
          place_mode_ = true;
          cubemap_place_mode_ = false;
          status_msg_.clear();
        }
      }
      ImGui::SameLine();
      if (cubemap_place_mode_) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.10f, 0.58f, 0.68f, 1.0f));
        if (ImGui::Button("Cancel Cubemap")) {
          if (cube_capture_req_seq_ == 0u) cubemap_place_mode_ = false;
        }
        ImGui::PopStyleColor();
      } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.44f, 0.58f, 1.0f));
        if (ImGui::Button("+ Create Cubemap")) {
          cubemap_place_mode_ = true;
          place_mode_ = false;
          cube_selected_name_.clear();
          if (have_cam) {
            cube_pos_[0] = cam.cam_pos[0] + cam.cam_forward[0] * 14.0f;
            cube_pos_[1] = cam.cam_pos[1] + cam.cam_forward[1] * 14.0f;
            cube_pos_[2] = cam.cam_pos[2] + cam.cam_forward[2] * 14.0f;
            cube_pos_initialized_ = true;
          }
          status_ok_ = true;
          status_msg_ = "Pick spot in Z-space (Click/Drag/Scroll), then click Generate Cubemap Here.";
        }
        ImGui::PopStyleColor();
      }
      ImGui::SameLine();
      if (ImGui::Button("Done (ESC)")) {
        ImGui::End();
        ImGui::PopStyleColor(2);
        OnClose();
        ui_.ShowOverlay("acfa_debug", true);
        return false;
      }

      if (cubemap_place_mode_) {
        ImGui::SeparatorText("Create Parallax Cubemap (BPCEM)");
        ImGui::TextDisabled("Click scene to drop, Scroll = Z space, Drag = X/Y");
        if (have_cam && cube_pos_initialized_) {
          const float cdx = cube_pos_[0] - cam.cam_pos[0];
          const float cdy = cube_pos_[1] - cam.cam_pos[1];
          const float cdz = cube_pos_[2] - cam.cam_pos[2];
          const float cdist = std::sqrt(cdx * cdx + cdy * cdy + cdz * cdz);
          ImGui::TextColored(cdist > 150.0f ? ImVec4(1.0f, 0.45f, 0.35f, 1.0f)
                                            : ImVec4(0.42f, 0.94f, 1.0f, 1.0f),
                             "Distance from camera: %.1f m%s", cdist,
                             cdist > 150.0f ? " (VERY FAR!)" : "");
        }
        if (have_cam) {
          if (ImGui::SmallButton("Snap to Camera")) {
            cube_pos_[0] = cam.cam_pos[0];
            cube_pos_[1] = cam.cam_pos[1];
            cube_pos_[2] = cam.cam_pos[2];
            cube_pos_initialized_ = true;
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Snap 12m Ahead")) {
            cube_pos_[0] = cam.cam_pos[0] + cam.cam_forward[0] * 12.0f;
            cube_pos_[1] = cam.cam_pos[1] + cam.cam_forward[1] * 12.0f;
            cube_pos_[2] = cam.cam_pos[2] + cam.cam_forward[2] * 12.0f;
            cube_pos_initialized_ = true;
          }
        }
        ImGui::DragFloat3("Probe XYZ", cube_pos_, 0.5f, -50000.0f, 50000.0f, "%.1f");
        ImGui::DragFloat3("Room Half-Size (m)", cube_box_extents_, 1.0f, 5.0f, 500.0f, "%.1f m");
        ImGui::SetItemTooltip(
            "Parallax correction room box half-extents (X, Y, Z) matching the surrounding walls.");
        ImGui::DragFloat3("Box Offset (m)", cube_box_offset_, 0.5f, -200.0f, 200.0f, "%.1f m");
        ImGui::SliderFloat("Box Yaw (deg)", &cube_box_yaw_deg_, -180.0f, 180.0f, "%.1f deg");
        ImGui::SliderFloat("Parallax Edge Fade (m)", &cube_edge_fade_, 1.0f, 100.0f, "%.1f m");

        if (cube_capture_req_seq_ != 0u) {
          const uint32_t f = bridge->cubemap_capture_face.load(std::memory_order_relaxed);
          ImGui::BeginDisabled();
          char cap_lbl[64];
          std::snprintf(cap_lbl, sizeof(cap_lbl), "Capturing 6 HDR Faces (%u/6)...",
                        std::min(f + 1u, 6u));
          ImGui::Button(cap_lbl, ImVec2(-1.0f, 0.0f));
          ImGui::EndDisabled();
        } else {
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.62f, 0.34f, 1.0f));
          if (ImGui::Button("Generate Cubemap Here (512x512 HDR)", ImVec2(-1.0f, 0.0f))) {
            cube_capture_req_seq_ =
                AcfaCubemapManager::Get().StartCaptureAt(cube_pos_, bridge);
            status_ok_ = true;
            status_msg_ = "Capturing 6 clean HDR faces (actors hidden)...";
          }
          ImGui::PopStyleColor();
        }
      }

      ImGui::Checkbox("Show Outer Radius Globes (All)", &show_outer_all_);
      ImGui::Checkbox("Show Native Scene Pointlights", &show_native_lights_);
      bool keep_globes = bridge->show_pointlight_globes.load(std::memory_order_relaxed) != 0u;
      if (ImGui::Checkbox("Keep 3D Globes Visible in Game", &keep_globes)) {
        bridge->show_pointlight_globes.store(keep_globes ? 1u : 0u, std::memory_order_relaxed);
        ui_.ShowOverlay("acfa_pointlight_globes", keep_globes);
      }

      if (!lights.empty()) {
        ImGui::Separator();
        std::string preview =
            "#" + std::to_string(selected_idx_ + 1) + "  " + lights[selected_idx_].name;
        if (ImGui::BeginCombo("Active Light", preview.c_str())) {
          for (size_t i = 0; i < lights.size(); ++i) {
            std::string item = "#" + std::to_string(i + 1) + "  " + lights[i].name +
                               (lights[i].enabled ? "" : " [Off]");
            if (ImGui::Selectable(item.c_str(), i == selected_idx_)) {
              selected_idx_ = i;
            }
          }
          ImGui::EndCombo();
        }

        CustomPointLight l = lights[selected_idx_];
        bool changed = false;

        if (l.overrides_native) {
          ImGui::TextColored(ImVec4(0.35f, 0.96f, 0.72f, 1.0f),
                             "Overrides Native Light @ (%.0f, %.0f, %.0f)", l.native_origin[0],
                             l.native_origin[1], l.native_origin[2]);
        }

        char name_buf[64]{};
        std::snprintf(name_buf, sizeof(name_buf), "%s", l.name.c_str());
        if (ImGui::InputText("Name", name_buf, sizeof(name_buf))) {
          l.name = name_buf;
          changed = true;
        }

        if (ImGui::Checkbox("Enabled", &l.enabled)) {
          changed = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("Duplicate")) {
          selected_idx_ = mgr.DuplicateLight(selected_idx_, bridge);
          lights = mgr.GetLightsCopy();
          if (selected_idx_ < lights.size()) {
            l = lights[selected_idx_];
          } else if (!lights.empty()) {
            selected_idx_ = lights.size() - 1;
            l = lights[selected_idx_];
          }
        }
        ImGui::SameLine();
        if (ImGui::Button(l.overrides_native ? "Restore Native" : "Delete")) {
          const bool was_ovr = l.overrides_native;
          mgr.RemoveLight(selected_idx_, bridge);
          lights = mgr.GetLightsCopy();
          if (selected_idx_ >= lights.size() && !lights.empty()) {
            selected_idx_ = lights.size() - 1;
          }
          if (selected_idx_ < lights.size()) {
            l = lights[selected_idx_];
          }
          status_ok_ = true;
          status_msg_ = was_ovr ? "Restored original native pointlight (unsaved)"
                                : "Deleted pointlight (unsaved)";
          changed = false;
        }

        if (!lights.empty()) {
          // Camera-relative Z-space depth control (moves straight along camera->light ray!).
          if (have_cam) {
            float dx = l.pos[0] - cam.cam_pos[0];
            float dy = l.pos[1] - cam.cam_pos[1];
            float dz = l.pos[2] - cam.cam_pos[2];
            float z_dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            float prev_z = z_dist;
            if (ImGui::DragFloat("Z Space (Cam Depth)", &z_dist, std::max(0.15f, z_dist * 0.01f),
                                 1.0f, 2000.0f, "%.2f m")) {
              float dir_x = cam.cam_forward[0], dir_y = cam.cam_forward[1],
                    dir_z = cam.cam_forward[2];
              if (prev_z > 0.1f) {
                dir_x = dx / prev_z;
                dir_y = dy / prev_z;
                dir_z = dz / prev_z;
              }
              l.pos[0] = cam.cam_pos[0] + dir_x * z_dist;
              l.pos[1] = cam.cam_pos[1] + dir_y * z_dist;
              l.pos[2] = cam.cam_pos[2] + dir_z * z_dist;
              changed = true;
            }
            ImGui::SetItemTooltip(
                "Moves the pointlight closer or farther along the camera ray (or use Mouse Wheel)");
          }

          if (ImGui::DragFloat3("World Pos (X/Y/Z)", l.pos, 0.25f, -50000.0f, 50000.0f, "%.2f")) {
            changed = true;
          }
          if (ImGui::ColorEdit3("Color", l.color)) {
            changed = true;
          }
          if (ImGui::SliderFloat("Intensity", &l.intensity, 0.0f, 30.0f, "%.2f",
                                 ImGuiSliderFlags_Logarithmic)) {
            changed = true;
          }
          if (ImGui::SliderFloat("Falloff Radius (m)", &l.radius, 1.0f, 300.0f, "%.1f m",
                                 ImGuiSliderFlags_Logarithmic)) {
            changed = true;
          }
          if (ImGui::SliderFloat("Inverse Falloff", &l.falloff_exp, 0.25f, 4.0f, "%.2f")) {
            changed = true;
          }
          ImGui::SetItemTooltip("Smooth-windowed inverse-square 1/(1 + 16*k^2*(d/R)^2): 0.5 = Wide, 1.0 = Natural Physical, 2.5 = Tight Hot Core");
          if (ImGui::SliderFloat("VolFog Amount", &l.volfog_amount, 0.0f, 5.0f, "%.2f")) {
            changed = true;
          }
          ImGui::SetItemTooltip(
              "Controls volumetric fog glow & light scatter injected around this pointlight.");

          // ==================== LOCAL SHADOWS (DXR 1.1) ====================
          ImGui::SeparatorText("Local Shadows (DXR 1.1)");
          const bool dxr_ok = bridge->dxr_supported.load(std::memory_order_relaxed) != 0u;
          ImGui::BeginDisabled(!dxr_ok);
          if (ImGui::Checkbox("Cast Local Shadows", &l.cast_shadows)) {
            changed = true;
          }
          ImGui::EndDisabled();
          ImGui::SetItemTooltip(
              dxr_ok ? "Traces DXR 1.1 local shadows from this pointlight against all static map "
                       "geometry and dynamic actors (up to 16 shadowed lights per map)."
                     : "Requires DXR 1.1 hardware raytracing support.");
          if (l.cast_shadows && dxr_ok) {
            if (ImGui::SliderFloat("Shadow Softness (m)", &l.shadow_source_radius, 0.02f, 4.0f,
                                   "%.2f m", ImGuiSliderFlags_Logarithmic)) {
              changed = true;
            }
            ImGui::SetItemTooltip(
                "Physical light emitter sphere radius: smaller = crisp hard shadows, larger = "
                "soft contact-hardening penumbras.");
            if (ImGui::SliderFloat("Shadow Bias (m)", &l.shadow_bias, 0.01f, 1.50f, "%.2f m",
                                   ImGuiSliderFlags_Logarithmic)) {
              changed = true;
            }
            ImGui::SetItemTooltip(
                "Surface normal origin bias to prevent self-shadow acne on curved/tessellated surfaces.");
            if (ImGui::SliderFloat("Shadow Darkness", &l.shadow_darkness, 0.0f, 2.0f, "%.2f")) {
              changed = true;
            }
            ImGui::SetItemTooltip(
                "0.00-1.00 = direct light shadow (1.00 = pitch-black direct shadow); "
                "1.00-2.00 = extra ambient/GI shadow contrast.");
            if (ImGui::SliderFloat("Shadow Max Dist (m)", &l.shadow_max_dist, 0.0f, 300.0f,
                                   l.shadow_max_dist < 0.1f ? "Full Radius" : "%.1f m")) {
              changed = true;
            }
            ImGui::SetItemTooltip("0 = trace up to full Falloff Radius, or set a tighter cap.");

            const uint32_t cur_spp = bridge->fplus_shadow_samples.load(std::memory_order_relaxed);
            int sh_q = (cur_spp <= 1u) ? 0 : ((cur_spp <= 2u) ? 1 : 2);
            const char* sh_q_items[] = {"Fast (1 Ray)", "Balanced (2 Rays)", "Ultra (4 Rays)"};
            if (ImGui::Combo("Global Shadow Quality", &sh_q, sh_q_items, 3)) {
              const uint32_t spp_vals[3] = {1u, 2u, 4u};
              bridge->fplus_shadow_samples.store(spp_vals[sh_q], std::memory_order_relaxed);
            }
            bool sh_blur = bridge->fplus_shadow_blur_enabled.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Soft Penumbra Filter", &sh_blur)) {
              bridge->fplus_shadow_blur_enabled.store(sh_blur ? 1u : 0u, std::memory_order_relaxed);
            }
            ImGui::SameLine();
            bool sh_vf = bridge->fplus_shadow_volfog.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("VolFog Shadows", &sh_vf)) {
              bridge->fplus_shadow_volfog.store(sh_vf ? 1u : 0u, std::memory_order_relaxed);
            }
          }

          // ==================== LIGHT ANIMATION (PULSE / FLICKER) ====================
          ImGui::SeparatorText("Light Animation");
          int anim_mode_i = static_cast<int>(std::min(l.anim_mode, 3u));
          const char* anim_items[] = {"Steady (Static)", "Slow Pulse", "Fast Pulse", "Flicker"};
          if (ImGui::Combo("Animation Mode", &anim_mode_i, anim_items, 4)) {
            l.anim_mode = static_cast<uint32_t>(anim_mode_i);
            if (l.anim_mode == 1u) {
              l.anim_speed = 0.45f;
              l.anim_depth = 0.70f;
              l.anim_roughness = 0.15f;
            } else if (l.anim_mode == 2u) {
              l.anim_speed = 2.60f;
              l.anim_depth = 0.88f;
              l.anim_roughness = 0.65f;
            } else if (l.anim_mode == 3u) {
              l.anim_speed = 1.60f;
              l.anim_depth = 0.75f;
              l.anim_roughness = 0.65f;
            }
            changed = true;
          }
          if (l.anim_mode != 0u) {
            const bool is_flicker = (l.anim_mode == 3u);
            if (ImGui::SliderFloat(is_flicker ? "Flicker Speed" : "Pulse Speed (Hz)",
                                   &l.anim_speed, 0.05f, 15.0f,
                                   is_flicker ? "%.2fx" : "%.2f Hz",
                                   ImGuiSliderFlags_Logarithmic)) {
              changed = true;
            }
            if (ImGui::SliderFloat("Intensity Range (Depth)", &l.anim_depth, 0.0f, 1.0f, "%.2f")) {
              changed = true;
            }
            ImGui::SetItemTooltip(
                "0.0 = steady, 0.5 = dips to 50%% brightness, 1.0 = dips all the way to off.");
            if (ImGui::SliderFloat(is_flicker ? "Flicker Chaos" : "Pulse Shape (Sine->Beacon)",
                                   &l.anim_roughness, 0.0f, 1.0f, "%.2f")) {
              changed = true;
            }
            ImGui::SetItemTooltip(
                is_flicker ? "0.0 = gentle candle/arc waver, 0.5 = unstable lamp, 1.0 = dying "
                             "fluorescent tube with sudden dropouts."
                           : "0.0 = smooth breathing sine wave, 1.0 = crisp industrial beacon.");
            if (ImGui::SliderFloat("Phase / Seed Offset", &l.anim_phase, 0.0f, 1.0f, "%.2f")) {
              changed = true;
            }
            ImGui::SetItemTooltip("Offset timing or flicker pattern so nearby lights aren't identical.");
          }

          if (changed) {
            mgr.UpdateLight(selected_idx_, l, bridge);
          }
        }
      } else {
        ImGui::TextDisabled("No custom pointlights on this map yet.");
        ImGui::TextDisabled("Click anywhere in the 3D scene to create one!");
      }

      ImGui::Separator();
      const uint32_t nat_cnt = have_native ? native_snap.light_count : 0u;
      char nat_hdr[64];
      std::snprintf(nat_hdr, sizeof(nat_hdr), "Native Scene Lights (%u Point + Fill)###NatLightsHdr",
                    nat_cnt);
      if (ImGui::TreeNode(nat_hdr)) {
        const bool fill_valid =
            bridge->native_fill_light_valid.load(std::memory_order_relaxed) != 0u;
        if (fill_valid) {
          const float fdx = bridge->native_fill_dir_x.load(std::memory_order_relaxed);
          const float fdy = bridge->native_fill_dir_y.load(std::memory_order_relaxed);
          const float fdz = bridge->native_fill_dir_z.load(std::memory_order_relaxed);
          const float fcr = bridge->native_fill_color_r.load(std::memory_order_relaxed);
          const float fcg = bridge->native_fill_color_g.load(std::memory_order_relaxed);
          const float fcb = bridge->native_fill_color_b.load(std::memory_order_relaxed);
          ImGui::ColorButton("##pl_fill_sw",
                             ImVec4(std::clamp(fcr, 0.0f, 1.0f), std::clamp(fcg, 0.0f, 1.0f),
                                    std::clamp(fcb, 0.0f, 1.0f), 1.0f),
                             ImGuiColorEditFlags_NoTooltip, ImVec2(14.0f, 14.0f));
          ImGui::SameLine();
          ImGui::Text("Fill (c68): (%.2f,%.2f,%.2f)", fcr, fcg, fcb);
          ImGui::TextDisabled("  Dir (c65): (%.2f, %.2f, %.2f)", fdx, fdy, fdz);
        } else {
          ImGui::TextDisabled("Directional Fill (c65/c68): None detected");
        }
        bool dis_fill = bridge->disable_native_fill_light.load(std::memory_order_relaxed) != 0u;
        if (ImGui::Checkbox("Disable Native Fill Light", &dis_fill)) {
          bridge->disable_native_fill_light.store(dis_fill ? 1u : 0u, std::memory_order_relaxed);
        }
        if (!dis_fill) {
          float fscale = bridge->native_fill_light_scale.load(std::memory_order_relaxed);
          if (ImGui::SliderFloat("Fill Light Scale", &fscale, 0.0f, 2.0f, "%.2f")) {
            bridge->native_fill_light_scale.store(fscale, std::memory_order_relaxed);
          }
        }
        bool dis_nat_pt =
            bridge->disable_native_point_lights.load(std::memory_order_relaxed) != 0u;
        if (ImGui::Checkbox("Disable Native Point Lights", &dis_nat_pt)) {
          bridge->disable_native_point_lights.store(dis_nat_pt ? 1u : 0u,
                                                    std::memory_order_relaxed);
        }
        if (nat_cnt > 0u) {
          const uint32_t show_cnt = std::min(nat_cnt, 16u);
          for (uint32_t i = 0; i < show_cnt; ++i) {
            const auto& nl = native_snap.lights[i];
            const float max_c =
                std::max({nl.color_radius[0], nl.color_radius[1], nl.color_radius[2], 1.0f});
            bool already_ovr = false;
            for (const auto& cl : lights) {
              if (!cl.overrides_native) continue;
              const float dx = cl.native_origin[0] - nl.pos_inv_range[0];
              const float dy = cl.native_origin[1] - nl.pos_inv_range[1];
              const float dz = cl.native_origin[2] - nl.pos_inv_range[2];
              if ((dx * dx + dy * dy + dz * dz) <= 4.0f) {
                already_ovr = true;
                break;
              }
            }
            ImGui::PushID(static_cast<int>(i));
            ImGui::ColorButton("##nat_pt_sw",
                               ImVec4(nl.color_radius[0] / max_c, nl.color_radius[1] / max_c,
                                      nl.color_radius[2] / max_c, 1.0f),
                               ImGuiColorEditFlags_NoTooltip, ImVec2(12.0f, 12.0f));
            ImGui::SameLine();
            char nbtn[96];
            std::snprintf(nbtn, sizeof(nbtn), "#%u (%.0f,%.0f,%.0f) R=%.0fm [%s]##nat_ovr",
                          i + 1u, nl.pos_inv_range[0], nl.pos_inv_range[1], nl.pos_inv_range[2],
                          nl.color_radius[3], already_ovr ? "Edit Override" : "Override");
            if (ImGui::SmallButton(nbtn)) {
              select_or_override_native(nl, i);
            }
            ImGui::PopID();
          }
          if (nat_cnt > show_cnt) {
            ImGui::TextDisabled("... +%u more native point lights", nat_cnt - show_cnt);
          }
        } else {
          ImGui::TextDisabled("No active native point lights in current view.");
        }
        ImGui::TreePop();
      }

      ImGui::Separator();
      const auto saved_cubes = AcfaCubemapManager::Get().GetAllSortedByRecency();
      char cm_hdr[64];
      std::snprintf(cm_hdr, sizeof(cm_hdr), "Saved Cubemaps (%zu)###SavedCubesHdr",
                    saved_cubes.size());
      if (ImGui::TreeNode(cm_hdr)) {
        if (saved_cubes.empty()) {
          ImGui::TextDisabled("No cubemaps saved yet. Click '+ Create Cubemap' above!");
        } else {
          for (size_t ci = 0; ci < saved_cubes.size(); ++ci) {
            const auto& cm = saved_cubes[ci];
            const bool is_sel = (cube_selected_name_ == cm.name);
            char row[160];
            std::snprintf(row, sizeof(row), "%s  [%s]##cm_%zu", cm.name.c_str(),
                          cm.map_id.empty() ? "global" : cm.map_id.c_str(), ci);
            if (ImGui::Selectable(row, is_sel)) {
              cube_selected_name_ = is_sel ? std::string() : cm.name;
            }
          }
          if (!cube_selected_name_.empty()) {
            SavedCubemapEntry edit_cm{};
            if (AcfaCubemapManager::Get().FindByName(cube_selected_name_, edit_cm)) {
              ImGui::Separator();
              ImGui::TextColored(ImVec4(0.45f, 0.92f, 1.0f, 1.0f), "Parallax Box: %s",
                                 edit_cm.name.c_str());
              bool cm_changed = false;
              cm_changed |= ImGui::DragFloat3("Box Center##cm_bc", edit_cm.box_center, 0.5f,
                                              -50000.0f, 50000.0f, "%.1f");
              cm_changed |= ImGui::DragFloat3("Half-Extents##cm_be", edit_cm.box_extents, 0.5f,
                                              2.0f, 500.0f, "%.1f m");
              cm_changed |= ImGui::SliderFloat("Box Yaw##cm_by", &edit_cm.box_yaw_deg, -180.0f,
                                               180.0f, "%.1f deg");
              cm_changed |= ImGui::SliderFloat("Edge Fade (m)##cm_ef", &edit_cm.edge_fade, 1.0f,
                                               100.0f, "%.1f m");
              if (cm_changed) {
                AcfaCubemapManager::Get().UpdateEntryParallax(
                    edit_cm.name, edit_cm.box_center, edit_cm.box_extents, edit_cm.box_yaw_deg,
                    edit_cm.edge_fade, bridge);
              }
              ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.18f, 1.0f));
              if (ImGui::SmallButton("Delete Cubemap")) {
                const std::string del_name = edit_cm.name;
                AcfaCubemapManager::Get().DeleteEntry(del_name, bridge);
                AcfaMaterialStudioManager::Get().PublishToBridge(bridge);
                cube_selected_name_.clear();
                status_ok_ = true;
                status_msg_ = "Deleted cubemap '" + del_name + "'";
              }
              ImGui::PopStyleColor();
            }
          }
        }
        ImGui::TreePop();
      }

      ImGui::Separator();
      const std::string save_btn =
          "Save Pointlights (" + mgr.GetActiveMapName() + ")";
      if (ImGui::Button(save_btn.c_str())) {
        std::filesystem::path saved_path;
        if (mgr.SaveActiveMap(&saved_path)) {
          status_ok_ = true;
          status_msg_ = "Saved " + std::to_string(mgr.GetLightCount()) + " lights -> " +
                        saved_path.filename().generic_string();
        } else {
          status_ok_ = false;
          status_msg_ = "Failed to save pointlights!";
        }
      }
      ImGui::SetItemTooltip(
          "Saves all pointlights for this map to config/pointlights/<map_id>.ini — auto-loaded "
          "every time you visit this map in the future.");
      if (!status_msg_.empty()) {
        ImGui::TextColored(status_ok_ ? ImVec4(0.35f, 1.0f, 0.55f, 1.0f)
                                      : ImVec4(1.0f, 0.40f, 0.35f, 1.0f),
                           "%s", status_msg_.c_str());
      }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);

    // Modal dialog: Name & Save Cubemap (opens automatically after 6-face GPU capture completes).
    if (cube_open_name_modal_) {
      ImGui::OpenPopup("Name & Save Cubemap");
      cube_open_name_modal_ = false;
    }
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(420.0f, 0.0f), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Name & Save Cubemap", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextWrapped(
          "Enter a name for this 512x512 HDR parallax cubemap. It will be saved to disk and "
          "available in Material Studio under 'Apply Cubemap'.");
      ImGui::Spacing();
      if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
      }
      bool submit_now = ImGui::InputText("Cubemap Name", cube_name_buf_, sizeof(cube_name_buf_),
                                         ImGuiInputTextFlags_EnterReturnsTrue);
      ImGui::Spacing();
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.62f, 0.34f, 1.0f));
      if (ImGui::Button("Submit", ImVec2(120.0f, 0.0f))) {
        submit_now = true;
      }
      ImGui::PopStyleColor();
      ImGui::SameLine();
      if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
        cube_ready_done_seq_ = 0u;
        ImGui::CloseCurrentPopup();
      }
      if (submit_now) {
        const float box_c[3] = {cube_pos_[0] + cube_box_offset_[0],
                                cube_pos_[1] + cube_box_offset_[1],
                                cube_pos_[2] + cube_box_offset_[2]};
        std::string err;
        if (AcfaCubemapManager::Get().SaveCapturedCubemap(
                cube_ready_done_seq_, cube_name_buf_, mgr.GetActiveMapId(), mgr.GetActiveMapName(),
                cube_pos_, box_c, cube_box_extents_, cube_box_yaw_deg_, cube_edge_fade_, bridge,
                &err)) {
          status_ok_ = true;
          status_msg_ = std::string("Saved cubemap '") + cube_name_buf_ +
                        "'! Apply it in Material Studio.";
          cube_selected_name_ = cube_name_buf_;
          cube_ready_done_seq_ = 0u;
          cubemap_place_mode_ = false;
          ImGui::CloseCurrentPopup();
        } else {
          status_ok_ = false;
          status_msg_ = err.empty() ? "Failed to save cubemap." : err;
        }
      }
      ImGui::EndPopup();
    }

    return true;
  }

 private:
  rex::ui::IUISystem& ui_;
  bool place_mode_ = true;
  bool cubemap_place_mode_ = false;
  bool cube_pos_initialized_ = false;
  float cube_pos_[3] = {0.0f, 0.0f, 0.0f};
  float cube_box_offset_[3] = {0.0f, 0.0f, 0.0f};
  float cube_box_extents_[3] = {120.0f, 60.0f, 120.0f};
  float cube_box_yaw_deg_ = 0.0f;
  float cube_edge_fade_ = 15.0f;
  uint64_t cube_capture_req_seq_ = 0;
  uint64_t cube_ready_done_seq_ = 0;
  bool cube_open_name_modal_ = false;
  char cube_name_buf_[96] = {};
  std::string cube_selected_name_;
  bool dragging_xy_ = false;
  size_t selected_idx_ = 0;
  uint64_t pending_probe_seq_ = 0;
  float pending_click_u_ = 0.5f;
  float pending_click_v_ = 0.5f;
  bool status_ok_ = true;
  bool show_outer_all_ = false;
  bool show_native_lights_ = true;
  std::string status_msg_;
};

class AcfaMaterialStudioOverlay final : public rex::ui::DialogBase {
 public:
  explicit AcfaMaterialStudioOverlay(rex::ui::IUISystem& ui) : ui_(ui) {}

  bool WantsExclusiveInput() const override { return true; }

  void OnShow() override {
    pending_pick_seq_ = 0;
    highlight_enabled_ = true;
    open_cube_picker_modal_ = false;
    status_msg_.clear();
    if (auto* bridge = GetBridge()) {
      AcfaCubemapManager::Get().EnsureLoaded(bridge);
      AcfaMaterialStudioManager::Get().EnsureLoaded(bridge);
      SyncHighlightToBridge(bridge);
    }
  }

  void OnClose() override {
    if (auto* bridge = GetBridge()) {
      bridge->mat_studio_highlight_enabled.store(0u, std::memory_order_relaxed);
    }
  }

  bool Draw(ImGuiIO& io) override {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsPopupOpen("Apply Cubemap")) {
      OnClose();
      ui_.ShowOverlay("acfa_debug", true);
      return false;
    }

    AcfaFoundationBridge* bridge = GetBridge();
    if (!bridge) {
      return false;
    }

    auto& mgr = AcfaMaterialStudioManager::Get();
    const ImVec2 disp = io.DisplaySize;

    auto tier_name = [](uint8_t t) -> const char* {
      switch (t) {
        case 1:
          return "Heuristic V1 (GPU)";
        case 2:
          return "Neural ONNX V2 (DirectML)";
        case 3:
          return "DDS Override";
        default:
          return "Off / Vanilla";
      }
    };

    // Poll pending 1-frame singular-surface GPU pixel history pick.
    if (pending_pick_seq_ != 0u) {
      rex::gpu::AcfaPixelHistoryResult hist{};
      bool got_hist = false;
      for (int attempt = 0; attempt < 4; ++attempt) {
        const uint64_t s1 = bridge->pixel_history_seqlock.load(std::memory_order_acquire);
        if ((s1 & 1u) != 0u) continue;
        const auto tmp = bridge->pixel_history_data;
        std::atomic_thread_fence(std::memory_order_acquire);
        const uint64_t s2 = bridge->pixel_history_seqlock.load(std::memory_order_relaxed);
        if (s1 == s2) {
          hist = tmp;
          got_hist = true;
          break;
        }
      }
      if (got_hist && hist.seq >= pending_pick_seq_) {
        pending_pick_seq_ = 0u;
        last_had_msaa_ = hist.had_msaa_rt0;
        picked_layers_.clear();
        // Walk hits in reverse order (frontmost winning 3D surface first) and filter out
        // fullscreen post-FX / HUD / sky draws that have no 3D albedo tf0 texture.
        for (int i = static_cast<int>(hist.hit_count) - 1; i >= 0; --i) {
          const auto& h = hist.hits[i];
          if (h.is_3d_scene && h.tf0_base_hash != 0u) {
            bool dup = false;
            for (const auto& ex : picked_layers_) {
              if (ex.tf0_base_hash == h.tf0_base_hash && ex.ps_hash == h.ps_hash) {
                dup = true;
                break;
              }
            }
            if (!dup) {
              picked_layers_.push_back(h);
            }
          }
        }
        if (!picked_layers_.empty()) {
          picked_layer_idx_ = 0u;
          SelectPickedLayer(picked_layers_[0], bridge);
          status_ok_ = true;
          char msg[160];
          std::snprintf(msg, sizeof(msg),
                        "Picked singular surface tf0=0x%016llX (%ux%u, %zu 3D layer%s at cursor)",
                        static_cast<unsigned long long>(picked_layers_[0].tf0_base_hash),
                        picked_layers_[0].tf0_w, picked_layers_[0].tf0_h, picked_layers_.size(),
                        picked_layers_.size() == 1 ? "" : "s");
          status_msg_ = msg;
        } else {
          status_ok_ = false;
          if (hist.had_msaa_rt0) {
            status_msg_ =
                "2x MSAA is active on RT0 — click 'Switch to 1x for Picking' below to pick surfaces";
          } else {
            status_msg_ =
                "No textured 3D surface at cursor (clicked sky/HUD?) — click a wall, glass panel, or NEXT";
          }
        }
      }
    }

    // Track per-texture neural regen completion notices.
    if (pending_regen_norm_seq_ != 0u &&
        bridge->mat_regen_normal_done_seq.load(std::memory_order_acquire) >=
            pending_regen_norm_seq_) {
      pending_regen_norm_seq_ = 0u;
      status_ok_ = true;
      status_msg_ = "Regenerated Neural Normal Map for selected texture (V1 -> ONNX V2 queued)";
    }
    if (pending_regen_spec_seq_ != 0u &&
        bridge->mat_regen_spec_done_seq.load(std::memory_order_acquire) >=
            pending_regen_spec_seq_) {
      pending_regen_spec_seq_ = 0u;
      status_ok_ = true;
      status_msg_ = "Regenerated Neural Specular Map for selected texture (V1 -> ONNX V2 queued)";
    }

    // Foreground viewport outline, top instruction banner & crosshair at last pick point.
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    fg->AddRect(ImVec2(2.0f, 2.0f), ImVec2(disp.x - 2.0f, disp.y - 2.0f),
                IM_COL32(55, 228, 255, 190), 0.0f, 0, 2.0f);
    const char* banner =
        pending_pick_seq_ != 0u
            ? "MATERIAL STUDIO  |  Sampling GPU surface at cursor..."
            : "MATERIAL STUDIO  |  Left-Click any 3D surface (glass, armor, wall) to select it  |  "
              "ESC to return to F6";
    const ImVec2 txt_sz = ImGui::CalcTextSize(banner);
    const float bx0 = (disp.x - txt_sz.x) * 0.5f - 16.0f;
    const float bx1 = (disp.x + txt_sz.x) * 0.5f + 16.0f;
    fg->AddRectFilled(ImVec2(bx0, 10.0f), ImVec2(bx1, 38.0f), IM_COL32(10, 18, 24, 232), 5.0f);
    fg->AddRect(ImVec2(bx0, 10.0f), ImVec2(bx1, 38.0f), IM_COL32(55, 228, 255, 225), 5.0f, 0, 1.5f);
    fg->AddText(ImVec2(bx0 + 16.0f, 17.0f), IM_COL32(225, 250, 255, 255), banner);

    if (has_pick_cursor_) {
      const ImVec2 pt(last_pick_u_ * disp.x, last_pick_v_ * disp.y);
      fg->AddCircle(pt, 9.0f, IM_COL32(55, 235, 255, 235), 24, 2.0f);
      fg->AddLine(ImVec2(pt.x - 14.0f, pt.y), ImVec2(pt.x + 14.0f, pt.y),
                  IM_COL32(55, 235, 255, 200), 1.3f);
      fg->AddLine(ImVec2(pt.x, pt.y - 14.0f), ImVec2(pt.x, pt.y + 14.0f),
                  IM_COL32(55, 235, 255, 200), 1.3f);
    }

    // Full-screen interactive viewport pick canvas behind the Material Studio window.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(disp);
    constexpr ImGuiWindowFlags kCanvasFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    if (ImGui::Begin("##acfa_mat_canvas", nullptr, kCanvasFlags)) {
      ImGui::InvisibleButton("##acfa_mat_hit", disp, ImGuiButtonFlags_MouseButtonLeft);
      if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
          pending_pick_seq_ == 0u) {
        last_pick_u_ = (disp.x > 1.0f) ? std::clamp(io.MousePos.x / disp.x, 0.0f, 1.0f) : 0.5f;
        last_pick_v_ = (disp.y > 1.0f) ? std::clamp(io.MousePos.y / disp.y, 0.0f, 1.0f) : 0.5f;
        has_pick_cursor_ = true;
        bridge->pixel_history_req_u.store(last_pick_u_, std::memory_order_relaxed);
        bridge->pixel_history_req_v.store(last_pick_v_, std::memory_order_relaxed);
        pending_pick_seq_ =
            bridge->pixel_history_req_seq.fetch_add(1u, std::memory_order_acq_rel) + 1u;
      }
    }
    ImGui::End();

    // Floating Material Studio Inspector Window.
    ImGui::SetNextWindowPos(ImVec2(18.0f, 52.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(430.0f, std::min(760.0f, disp.y - 72.0f)),
                             ImGuiCond_FirstUseEver);
    bool open = true;
    if (ImGui::Begin("Material Studio (Per-Texture PBR & Neural Editor)", &open)) {
      if (ImGui::Button("Back to F6")) {
        open = false;
      }
      ImGui::SameLine();
      if (ImGui::Button("Save Materials")) {
        std::filesystem::path saved_path;
        if (mgr.SaveToDisk(&saved_path)) {
          status_ok_ = true;
          status_msg_ = "Saved " + std::to_string(mgr.GetCount()) + " material(s) to " +
                        saved_path.filename().generic_string();
        } else {
          status_ok_ = false;
          status_msg_ = "Failed to save acfa_materials.ini";
        }
      }
      ImGui::SameLine();
      if (ImGui::Button("Reload")) {
        mgr.ReloadFromDisk(bridge);
        if (has_selection_) {
          SavedMaterialEntry reloaded{};
          if (mgr.FindEntry(active_.entry.tf0_base_hash, active_.last_ps_hash, reloaded)) {
            active_ = reloaded;
          }
        }
        status_ok_ = true;
        status_msg_ = "Reloaded saved materials from config/acfa_materials.ini";
      }
      ImGui::SameLine();
      if (ImGui::Checkbox("Highlight", &highlight_enabled_)) {
        SyncHighlightToBridge(bridge);
      }
      if (mgr.IsDirty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.25f, 1.0f), "*Unsaved");
      }

      if (!status_msg_.empty()) {
        ImGui::TextColored(
            status_ok_ ? ImVec4(0.35f, 0.95f, 0.55f, 1.0f) : ImVec4(1.0f, 0.55f, 0.30f, 1.0f),
            "%s", status_msg_.c_str());
      }
      if (last_had_msaa_) {
        if (ImGui::Button("Switch RT0 to 1x (Disable 2x MSAA for Picking)")) {
          bridge->xenos_disable_2x_msaa.store(1u, std::memory_order_relaxed);
          last_had_msaa_ = false;
          status_ok_ = true;
          status_msg_ = "Switched to 1x RT0 — click any 3D surface now!";
        }
      }

      ImGui::Separator();

      if (!has_selection_) {
        ImGui::TextWrapped(
            "Left-click any singular surface in the 3D scene (e.g., a glass window panel, "
            "NEXT armor plate, or concrete wall) to identify its exact albedo texture hash and "
            "configure its specular/reflection/glass properties and neural normal/specular maps.");
      } else {
        auto& e = active_.entry;
        bool changed = false;

        // Layer switcher when cursor hit multiple overlapping 3D surfaces (e.g. glass over wall).
        if (picked_layers_.size() > 1u) {
          ImGui::Text("3D Layers at Cursor (%zu/%zu):", picked_layer_idx_ + 1u,
                      picked_layers_.size());
          ImGui::SameLine();
          if (ImGui::SmallButton("< Front") && picked_layer_idx_ > 0u) {
            --picked_layer_idx_;
            SelectPickedLayer(picked_layers_[picked_layer_idx_], bridge);
          }
          ImGui::SameLine();
          if (ImGui::SmallButton("Back >") && picked_layer_idx_ + 1u < picked_layers_.size()) {
            ++picked_layer_idx_;
            SelectPickedLayer(picked_layers_[picked_layer_idx_], bridge);
          }
        }

        // Singular Surface Identity Header
        ImGui::TextColored(ImVec4(0.35f, 0.90f, 1.0f, 1.0f),
                           "Singular Texture tf0: 0x%016llX (%ux%u)",
                           static_cast<unsigned long long>(e.tf0_base_hash), active_.tf0_w,
                           active_.tf0_h);
        if (picked_layer_idx_ < picked_layers_.size() &&
            picked_layers_[picked_layer_idx_].tf0_base_hash == e.tf0_base_hash) {
          const auto& pl = picked_layers_[picked_layer_idx_];
          ImGui::TextDisabled("PS: 0x%016llX | %s | G-Buf: %s | Normal: %s | Spec: %s",
                              static_cast<unsigned long long>(pl.ps_hash),
                              pl.is_alpha_blend ? "Alpha/Glass" : "Opaque",
                              pl.has_gbuf_mrt ? "YES" : "NO", tier_name(pl.synth_normal_tier),
                              tier_name(pl.synth_spec_tier));
        } else if (active_.last_ps_hash != 0u) {
          ImGui::TextDisabled("PS: 0x%016llX | Map: %s",
                              static_cast<unsigned long long>(active_.last_ps_hash),
                              active_.map_hint.empty() ? "Global" : active_.map_hint.c_str());
        }

        // Editable label
        char lbl_buf[96]{};
        std::snprintf(lbl_buf, sizeof(lbl_buf), "%s", active_.label.c_str());
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::InputText("Surface Name", lbl_buf, sizeof(lbl_buf))) {
          active_.label = lbl_buf;
          changed = true;
        }
        ImGui::SameLine();
        bool en_b = (e.enabled != 0u);
        if (ImGui::Checkbox("Active", &en_b)) {
          e.enabled = en_b ? 1u : 0u;
          changed = true;
        }

        // Scope toggle: singular texture vs exact (texture + pixel shader)
        if (active_.last_ps_hash != 0u) {
          bool exact_ps = (e.ps_hash_filter != 0u);
          if (ImGui::Checkbox("Restrict to exact shader (tf0 + PS) only", &exact_ps)) {
            const uint64_t old_filter = e.ps_hash_filter;
            e.ps_hash_filter = exact_ps ? active_.last_ps_hash : 0u;
            mgr.RemoveEntry(e.tf0_base_hash, old_filter, bridge);
            SyncHighlightToBridge(bridge);
            changed = true;
          }
          ImGui::SetItemTooltip(
              "Default matches every draw using this singular albedo texture. "
              "Enable to narrow to ONLY this specific shader + texture combination.");
        }

        // Per-surface baked vertex color / AO bypass toggle
        {
          bool disable_vcol =
              (e.flags & rex::gpu::AcfaMaterialOverrideEntry::kFlagDisableVertexColorBake) != 0u;
          if (ImGui::Checkbox("Disable Vertex Color / AO Bake", &disable_vcol)) {
            if (disable_vcol) {
              e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagDisableVertexColorBake;
            } else {
              e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagDisableVertexColorBake;
            }
            changed = true;
          }
          ImGui::SetItemTooltip(
              "Neutralizes FLVER0 per-vertex baked color & ambient occlusion to white (1,1,1) "
              "on this surface while preserving vertex alpha. Useful for removing baked directional "
              "shadowing or uneven baked shading on map geometry (e.g. B7 pillars).");
        }

        // Per-surface Real-Space Observatory Window Portal toggle
        {
          bool space_portal =
              (e.flags & rex::gpu::AcfaMaterialOverrideEntry::kFlagSpaceSkyPortal) != 0u;
          if (ImGui::Checkbox("Space Sky Window Portal (See-Through to Deep Space)", &space_portal)) {
            if (space_portal) {
              e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagSpaceSkyPortal;
            } else {
              e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagSpaceSkyPortal;
            }
            changed = true;
          }
          ImGui::SetItemTooltip(
              "Marks solid Z-writing exterior glass panels (e.g. B7 tunnel & atrium windows) so "
              "the Real-Space Observatory renders the Milky Way, stars & deep-sky photos right "
              "through the glass while preserving its reflections and highlights.");
        }

        // One-Click Surface Material Presets
        ImGui::SeparatorText("Quick Material Presets");
        if (ImGui::SmallButton("Reflective Glass")) {
          e.enabled = 1u;
          e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
          e.rough_scale = 0.08f;
          e.rough_bias = -0.55f;
          e.spec_f0_gain = 1.35f;
          e.glass_refl_boost = 0.88f;
          e.normal_intensity = 0.15f;
          e.refl_mode = 3u;  // RTR ON
          e.refl_intensity = 1.25f;
          e.refl_fresnel_scale = 1.15f;
          e.refl_roughness_bias = -0.10f;
          e.refl_max_roughness = 0.65f;
          e.refl_albedo_darken = 0.35f;
          e.refl_tint_override = 0.0f;
          e.refl_normal_flatten = 0.95f;
          changed = true;
        }
        ImGui::SetItemTooltip(
            "Turns matte/non-glass panels (like B7 glass windows) into crisp flat RT reflective glass.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Chrome / Mirror")) {
          e.enabled = 1u;
          e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
          e.rough_scale = 0.06f;
          e.rough_bias = -0.60f;
          e.metallic = 0.96f;
          e.spec_f0_gain = 1.40f;
          e.glass_refl_boost = 0.65f;
          e.refl_mode = 3u;  // RTR ON
          e.refl_intensity = 1.45f;
          e.refl_fresnel_scale = 1.20f;
          e.refl_roughness_bias = -0.12f;
          e.refl_max_roughness = 0.50f;
          e.refl_albedo_darken = 0.92f;
          e.refl_tint_override = 0.95f;
          e.refl_normal_flatten = 0.90f;
          changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Brushed Metal")) {
          e.enabled = 1u;
          e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
          e.rough_scale = 0.42f;
          e.rough_bias = -0.10f;
          e.metallic = 0.78f;
          e.spec_f0_gain = 1.15f;
          e.glass_refl_boost = 0.15f;
          e.refl_mode = 0u;  // Inherit Global
          e.refl_intensity = 1.00f;
          e.refl_fresnel_scale = 1.00f;
          e.refl_roughness_bias = 0.00f;
          e.refl_max_roughness = 0.55f;
          e.refl_albedo_darken = 0.50f;
          e.refl_tint_override = -1.0f;
          e.refl_normal_flatten = 0.45f;
          changed = true;
        }
        if (ImGui::SmallButton("Glossy Armor")) {
          e.enabled = 1u;
          e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
          e.rough_scale = 0.35f;
          e.rough_bias = -0.12f;
          e.metallic = 0.55f;
          e.spec_f0_gain = 1.10f;
          e.glass_refl_boost = 0.12f;
          e.refl_mode = 0u;  // Inherit Global
          e.refl_intensity = 1.00f;
          e.refl_fresnel_scale = 1.00f;
          e.refl_roughness_bias = 0.00f;
          e.refl_max_roughness = 0.50f;
          e.refl_albedo_darken = 0.45f;
          e.refl_tint_override = -1.0f;
          e.refl_normal_flatten = 0.50f;
          changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Matte Concrete")) {
          e.enabled = 1u;
          e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
          e.rough_scale = 1.35f;
          e.rough_bias = 0.20f;
          e.spec_f0_gain = 0.65f;
          e.glass_refl_boost = 0.0f;
          e.refl_mode = 1u;  // Reflection OFF
          changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset Vanilla")) {
          const uint64_t keep_h = e.tf0_base_hash;
          const uint64_t keep_ps = e.ps_hash_filter;
          e = rex::gpu::AcfaMaterialOverrideEntry{};
          e.tf0_base_hash = keep_h;
          e.ps_hash_filter = keep_ps;
          changed = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Delete")) {
          mgr.RemoveEntry(e.tf0_base_hash, e.ps_hash_filter, bridge);
          status_ok_ = true;
          status_msg_ = "Removed override for selected surface";
          const uint64_t keep_h = e.tf0_base_hash;
          e = rex::gpu::AcfaMaterialOverrideEntry{};
          e.tf0_base_hash = keep_h;
        }

        // ==================== PER-MATERIAL REFLECTION CONFIGURATION ====================
        if (ImGui::CollapsingHeader("Reflection Configuration (Live)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          const uint32_t global_refl =
              bridge->refl_backend_mode.load(std::memory_order_relaxed);
          const bool dxr_ok = bridge->dxr_supported.load(std::memory_order_relaxed) != 0u;
          // Effective mode for this material: 1=OFF, 2=SSR, 3=RTR
          const uint32_t eff_mode =
              (e.refl_mode != 0u) ? static_cast<uint32_t>(e.refl_mode) : (global_refl + 1u);

          auto mode_btn = [&](const char* label, uint8_t target_mode, const ImVec4& act_col,
                              const char* tip) {
            const bool is_explicit = (e.refl_mode == target_mode);
            const bool is_effective = (eff_mode == static_cast<uint32_t>(target_mode));
            if (is_explicit) {
              ImGui::PushStyleColor(ImGuiCol_Button, act_col);
              ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                                    ImVec4(std::min(1.0f, act_col.x * 1.15f),
                                           std::min(1.0f, act_col.y * 1.15f),
                                           std::min(1.0f, act_col.z * 1.15f), 1.0f));
            } else if (is_effective) {
              ImGui::PushStyleColor(
                  ImGuiCol_Button,
                  ImVec4(act_col.x * 0.42f, act_col.y * 0.42f, act_col.z * 0.42f, 0.90f));
              ImGui::PushStyleColor(
                  ImGuiCol_ButtonHovered,
                  ImVec4(act_col.x * 0.65f, act_col.y * 0.65f, act_col.z * 0.65f, 1.0f));
            }
            if (ImGui::Button(label)) {
              const uint8_t prev = e.refl_mode;
              e.refl_mode = target_mode;
              if ((target_mode == 2u || target_mode == 3u || target_mode == 4u ||
                   target_mode == 5u) &&
                  prev <= 1u && e.refl_max_roughness <= 0.001f && e.glass_refl_boost < 0.05f) {
                // Raise per-material roughness cutoff from Global (often 0.15) so turning
                // SSR/RTR/Planar ON for a surface immediately reveals reflections while staying
                // slider-tunable.
                e.refl_max_roughness = 0.65f;
              }
              changed = true;
            }
            if (is_explicit || is_effective) {
              ImGui::PopStyleColor(2);
            }
            if (tip) ImGui::SetItemTooltip("%s", tip);
          };

          mode_btn("Reflection OFF", 1u, ImVec4(0.68f, 0.22f, 0.22f, 1.0f),
                   "Disable all reflections (SSR, RTR & Planar) for this surface.");
          ImGui::SameLine();
          mode_btn("SSR ON", 2u, ImVec4(0.14f, 0.52f, 0.68f, 1.0f),
                   "Screen-Space Reflections ONLY for this surface (can mix with RTR/Planar on other surfaces).");
          ImGui::SameLine();
          mode_btn("RTR ON", 3u, ImVec4(0.16f, 0.62f, 0.34f, 1.0f),
                   "DXR 1.1 Ray-Traced Reflections ONLY for this surface (360 EnvOct + GI; falls back to SSR if DXR unavailable).");
          mode_btn("Planar 1/2 Res", 4u, ImVec4(0.58f, 0.34f, 0.78f, 1.0f),
                   "True Multi-Plane Planar Reflections at Half Display Resolution (auto-separates facing walls like left/right hallway windows!).");
          ImGui::SameLine();
          mode_btn("Planar 1/4 Up", 5u, ImVec4(0.46f, 0.28f, 0.70f, 1.0f),
                   "True Multi-Plane Planar Reflections at Quarter Display Resolution with edge-aware bilateral upsample (faster for multi-wall hallways!).");
          if (e.refl_mode != 0u) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Global")) {
              e.refl_mode = 0u;
              changed = true;
            }
            ImGui::SetItemTooltip("Revert this surface to inherit the global F6 Reflection Backend.");
          }

          const char* mode_desc =
              (e.refl_mode == 0u)
                  ? (global_refl == 2u
                         ? "Inheriting Global (DXR RTR)"
                         : (global_refl == 1u ? "Inheriting Global (SSR)"
                                              : "Inheriting Global (OFF)"))
                  : (e.refl_mode == 1u
                         ? "Per-Material: Reflection OFF"
                         : (e.refl_mode == 2u
                                ? "Per-Material: Screen-Space (SSR Only)"
                                : (e.refl_mode == 4u
                                       ? "Per-Material: Multi-Plane Planar (Half Display Res)"
                                       : (e.refl_mode == 5u
                                              ? "Per-Material: Multi-Plane Planar (Quarter Res + Bilateral Upsample)"
                                              : (dxr_ok
                                                     ? "Per-Material: DXR Ray-Traced (RTR Only)"
                                                     : "Per-Material: RTR (DXR unavailable -> SSR fallback)")))));
          ImGui::TextDisabled("%s", mode_desc);

          if (e.refl_mode == 4u || e.refl_mode == 5u) {
            const uint32_t act_planes =
                bridge->planar_custom_active_planes.load(std::memory_order_relaxed);
            const uint32_t pw = bridge->planar_custom_w.load(std::memory_order_relaxed);
            const uint32_t ph = bridge->planar_custom_h.load(std::memory_order_relaxed);
            const uint32_t pdraws =
                bridge->planar_custom_draws_last_frame.load(std::memory_order_relaxed);
            const bool is_static_baked =
                bridge->planar_custom_static_baked.load(std::memory_order_relaxed) != 0u;
            bool static_mode =
                bridge->planar_custom_static_mode.load(std::memory_order_relaxed) != 0u;
            if (is_static_baked) {
              ImGui::TextColored(ImVec4(0.35f, 0.95f, 0.65f, 1.0f),
                                 "Static Frozen: %u plane(s) (%ux%u, 0 replay draws/frame!)",
                                 act_planes, pw, ph);
            } else {
              ImGui::TextColored(ImVec4(0.76f, 0.58f, 1.0f, 1.0f),
                                 "Active Mirror Planes: %u (%ux%u, %u draws)", act_planes, pw, ph,
                                 pdraws);
            }
            bool planar_cfg_changed = false;
            if (ImGui::Checkbox("Static Planar (Bake Once — Zero Replay Cost)", &static_mode)) {
              bridge->planar_custom_static_mode.store(static_mode ? 1u : 0u,
                                                      std::memory_order_relaxed);
              bridge->planar_custom_rebake_seq.fetch_add(1u, std::memory_order_release);
            }
            ImGui::SetItemTooltip(
                "Renders the planar reflection ONCE and freezes it in VRAM with world-space "
                "parallax reprojection (0 replay draws/frame!). Tweaking any slider below "
                "automatically re-bakes live so you can dial in the exact look first.");
            if (static_mode) {
              ImGui::SameLine();
              if (ImGui::SmallButton("Re-Bake Now")) {
                bridge->planar_custom_rebake_seq.fetch_add(1u, std::memory_order_release);
              }
              float sp_dist =
                  bridge->planar_custom_static_parallax.load(std::memory_order_relaxed);
              if (ImGui::SliderFloat("Static Parallax Dist", &sp_dist, 10.0f, 500.0f, "%.0f m")) {
                bridge->planar_custom_static_parallax.store(sp_dist, std::memory_order_relaxed);
              }
              ImGui::SetItemTooltip(
                  "Controls how strongly the frozen static reflection shifts as you move past "
                  "the glass.");
            }
            int max_pl = static_cast<int>(
                std::clamp(bridge->planar_custom_max_planes.load(std::memory_order_relaxed), 1u,
                           4u));
            if (ImGui::SliderInt("Max Mirror Planes", &max_pl, 1, 4)) {
              bridge->planar_custom_max_planes.store(static_cast<uint32_t>(max_pl),
                                                     std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            ImGui::SetItemTooltip(
                "How many distinct mirror walls/floors to render independently per frame (2+ "
                "separates left and right hallway windows automatically even under one selection!).");
            float cbias = bridge->planar_custom_clip_bias.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Planar Clip Bias (m)", &cbias, -1.00f, 1.00f, "%.2f m")) {
              bridge->planar_custom_clip_bias.store(cbias, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            ImGui::SetItemTooltip(
                "Oblique near-plane offset along the mirror normal to hide geometry behind glass.");
            float cull_dist = bridge->planar_custom_cull_dist.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Planar Mesh Cull Dist", &cull_dist, 0.0f, 3000.0f,
                                   cull_dist < 1.0f ? "Main Frustum Only" : "%.0f m")) {
              bridge->planar_custom_cull_dist.store(cull_dist, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            ImGui::SetItemTooltip(
                "Keeps meshes within this radius un-culled so off-screen/distant geometry never "
                "pops out in planar reflections (0 = main camera frustum only).");
            int orient_mode = static_cast<int>(
                std::min(bridge->planar_custom_orient_mode.load(std::memory_order_relaxed), 2u));
            const char* kOrientModes[] = {"Auto (Surface Angle)", "Force Vertical Walls",
                                          "Force Horizontal Floor"};
            if (ImGui::Combo("Plane Orientation", &orient_mode, kOrientModes, 3)) {
              bridge->planar_custom_orient_mode.store(static_cast<uint32_t>(orient_mode),
                                                      std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            ImGui::SetItemTooltip(
                "Override how mirror planes are oriented (useful for slanted windows or beveled "
                "glass).");
            float p_pitch = bridge->planar_custom_pitch_deg.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Plane Pitch / Tilt", &p_pitch, -60.0f, 60.0f, "%.1f deg")) {
              bridge->planar_custom_pitch_deg.store(p_pitch, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            float p_yaw = bridge->planar_custom_yaw_deg.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Plane Yaw", &p_yaw, -60.0f, 60.0f, "%.1f deg")) {
              bridge->planar_custom_yaw_deg.store(p_yaw, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            float p_roll = bridge->planar_custom_roll_deg.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Reflection Roll / Orient", &p_roll, -180.0f, 180.0f,
                                   "%.1f deg")) {
              bridge->planar_custom_roll_deg.store(p_roll, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            float p_off = bridge->planar_custom_plane_offset.load(std::memory_order_relaxed);
            if (ImGui::SliderFloat("Plane Depth Offset", &p_off, -20.0f, 20.0f, "%.2f m")) {
              bridge->planar_custom_plane_offset.store(p_off, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            bool mirror_yaw =
                bridge->planar_custom_mirror_yaw.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Symmetric Left/Right Yaw & Roll", &mirror_yaw)) {
              bridge->planar_custom_mirror_yaw.store(mirror_yaw ? 1u : 0u,
                                                     std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset Angles")) {
              bridge->planar_custom_orient_mode.store(0u, std::memory_order_relaxed);
              bridge->planar_custom_pitch_deg.store(0.0f, std::memory_order_relaxed);
              bridge->planar_custom_yaw_deg.store(0.0f, std::memory_order_relaxed);
              bridge->planar_custom_roll_deg.store(0.0f, std::memory_order_relaxed);
              bridge->planar_custom_plane_offset.store(0.0f, std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            bool hide_act =
                bridge->planar_custom_hide_actors.load(std::memory_order_relaxed) != 0u;
            if (ImGui::Checkbox("Hide Skinned Mechs in Planar Mirrors", &hide_act)) {
              bridge->planar_custom_hide_actors.store(hide_act ? 1u : 0u,
                                                      std::memory_order_relaxed);
              planar_cfg_changed = true;
            }
            if (planar_cfg_changed && static_mode) {
              bridge->planar_custom_rebake_seq.fetch_add(1u, std::memory_order_release);
            }
          }

          // ==================== PARALLAX CUBEMAP (BPCEM) ====================
          ImGui::SeparatorText("Parallax Cubemap (BPCEM)");
          if (!active_.cubemap_name.empty()) {
            ImGui::TextColored(ImVec4(0.42f, 0.94f, 1.0f, 1.0f), "Cubemap: %s",
                               active_.cubemap_name.c_str());
          } else {
            ImGui::TextDisabled("Cubemap: None");
          }
          ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.12f, 0.48f, 0.62f, 1.0f));
          if (ImGui::Button("Apply Cubemap")) {
            cube_picker_list_ = AcfaCubemapManager::Get().GetAllSortedByRecency();
            cube_picker_sel_idx_ = 0;
            for (size_t ci = 0; ci < cube_picker_list_.size(); ++ci) {
              if (cube_picker_list_[ci].name == active_.cubemap_name) {
                cube_picker_sel_idx_ = ci;
                break;
              }
            }
            open_cube_picker_modal_ = true;
          }
          ImGui::PopStyleColor();
          ImGui::SetItemTooltip(
              "Choose a generated high-res parallax cubemap (ordered newest first) to project "
              "onto this surface.");
          if (!active_.cubemap_name.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear##clear_cube")) {
              active_.cubemap_name.clear();
              e.cubemap_slot = 0u;
              changed = true;
            }
            int cmode = (e.cubemap_mode != 0u) ? 1 : 0;
            const char* cmode_items[] = {"Cubemap Only (BPCEM — Clean Glass)",
                                         "Hybrid (RT Hits -> Cubemap Fallback)"};
            if (ImGui::Combo("Cubemap Mode", &cmode, cmode_items, 2)) {
              e.cubemap_mode = static_cast<uint8_t>(cmode);
              changed = true;
            }
            changed |= ImGui::SliderFloat("Cubemap Strength", &e.cubemap_strength, 0.00f, 3.00f,
                                          "%.2fx");
          }

          if (eff_mode != 1u || !active_.cubemap_name.empty()) {
            changed |= ImGui::SliderFloat("Reflection Intensity", &e.refl_intensity, 0.00f, 2.50f,
                                          "%.2fx");
            ImGui::SetItemTooltip("Per-material reflection brightness / blend weight multiplier.");
            changed |= ImGui::SliderFloat("Glass / Mirror Floor", &e.glass_refl_boost, 0.00f, 1.00f,
                                          "%.2f");
            ImGui::SetItemTooltip(
                "Boosts head-on (0 deg) reflectivity via G-Buffer o3.b so glass & mirrors reflect "
                "strongly even when viewed straight-on.");
            changed |= ImGui::SliderFloat("Reflection Blur / Gloss", &e.refl_roughness_bias, -0.50f,
                                          0.50f, "%+.2f");
            ImGui::SetItemTooltip(
                "Reflection-only roughness offset (- = sharper mirror, + = frosted/blurry) "
                "without altering direct sun specular.");
            changed |= ImGui::SliderFloat("Fresnel Strength", &e.refl_fresnel_scale, 0.00f, 3.00f,
                                          "%.2fx");
            ImGui::SetItemTooltip("Scales Schlick Fresnel grazing-angle reflectivity for this surface.");
            changed |= ImGui::SliderFloat("Mirror Base Darkening", &e.refl_albedo_darken, 0.00f,
                                          1.00f, "%.2f");
            ImGui::SetItemTooltip(
                "Energy conservation: 0.00 = pure additive glass sheen, 0.45 = balanced PBR, "
                "1.00 = pure chrome/mirror replacing underlying diffuse color.");
            changed |= ImGui::SliderFloat("Normal Flatness (Plane Lock)", &e.refl_normal_flatten,
                                          0.00f, 1.00f, "%.2f");
            ImGui::SetItemTooltip(
                "0.00 = full bumped normals (wavy hammered metal), 0.55 = default stabilized, "
                "1.00 = razor-flat architectural glass/mirror plane.");

            if (eff_mode == 3u) {
              ImGui::SeparatorText("RT Reflection Angle & Orientation");
              int rtr_om = static_cast<int>(std::min<uint8_t>(e.refl_orient_mode, 2u));
              const char* kRtrOrientModes[] = {"Auto (Surface Angle)", "Force Vertical Wall",
                                               "Force Horizontal Floor"};
              if (ImGui::Combo("RT Orientation##rtr_om", &rtr_om, kRtrOrientModes, 3)) {
                e.refl_orient_mode = static_cast<uint8_t>(rtr_om);
                changed = true;
              }
              ImGui::SetItemTooltip(
                  "Override the virtual mirror normal for this surface's RT reflections "
                  "(e.g. Force Vertical Wall turns angled windows into straight wall mirrors).");
              changed |= ImGui::SliderFloat("Reflection Pitch / Tilt##rtr_pitch",
                                            &e.refl_pitch_deg, -60.0f, 60.0f, "%+.1f deg");
              ImGui::SetItemTooltip(
                  "Tilts the RT reflection angle up (+) or down (-) on this surface.");
              changed |= ImGui::SliderFloat("Reflection Yaw##rtr_yaw", &e.refl_yaw_deg, -90.0f,
                                            90.0f, "%+.1f deg");
              ImGui::SetItemTooltip(
                  "Rotates the RT reflection angle horizontally left/right around world Up.");
              changed |= ImGui::SliderFloat("Reflection Roll / Orient##rtr_roll", &e.refl_roll_deg,
                                            -180.0f, 180.0f, "%+.1f deg");
              ImGui::SetItemTooltip(
                  "Rotates the RT reflection image orientation around the mirror axis.");
              if (ImGui::SmallButton("Reset RT Angles##rtr_angles")) {
                e.refl_orient_mode = 0u;
                e.refl_pitch_deg = 0.0f;
                e.refl_yaw_deg = 0.0f;
                e.refl_roll_deg = 0.0f;
                changed = true;
              }
            }

            bool use_tint_ov = (e.refl_tint_override >= 0.0f);
            if (ImGui::Checkbox("Override Reflection Tint", &use_tint_ov)) {
              e.refl_tint_override = use_tint_ov ? 0.0f : -1.0f;
              changed = true;
            }
            ImGui::SetItemTooltip(
                "Default auto-derives reflection tint from Metallic/F0. Enable to force clean white "
                "dielectric glass (0.0) or colored metallic reflection (1.0).");
            if (use_tint_ov) {
              changed |= ImGui::SliderFloat("Albedo Tint Blend", &e.refl_tint_override, 0.00f,
                                            1.00f, "%.2f");
            }

            if (ImGui::TreeNode("Range, Cutoff & Ray Controls")) {
              changed |= ImGui::SliderFloat(
                  "Max Roughness Cutoff", &e.refl_max_roughness, 0.00f, 1.00f,
                  (e.refl_max_roughness <= 0.001f) ? "Global" : "%.2f");
              ImGui::SetItemTooltip(
                  "0 = use Global F6 Max Roughness. Raise to let a rougher surface reflect without "
                  "tracing matte walls elsewhere.");
              changed |= ImGui::SliderFloat(
                  "Max Ray Distance (m)", &e.refl_max_dist, 0.0f, 5000.0f,
                  (e.refl_max_dist <= 1.0f) ? "Global" : "%.0f m");
              ImGui::SetItemTooltip("0 = use Global F6 Max Distance. Shorter distances are faster & cleaner on floors.");
              changed |= ImGui::SliderFloat(
                  "HDR Firefly Cap", &e.refl_max_brightness, 0.00f, 12.00f,
                  (e.refl_max_brightness <= 0.001f) ? "Global" : "%.2f");
              ImGui::SetItemTooltip("0 = use Global F6 HDR Firefly Cap. Per-material specular peak knee.");
              if (eff_mode == 2u) {
                changed |= ImGui::SliderFloat(
                    "SSR Slab Thickness (m)", &e.refl_ssr_thickness, 0.00f, 3.00f,
                    (e.refl_ssr_thickness <= 0.001f) ? "Global" : "%.2f m");
                ImGui::SetItemTooltip("0 = use Global F6 SSR Thickness. Controls screen-space hit depth tolerance.");
              }
              if (ImGui::SmallButton("Reset Reflection Sliders")) {
                e.refl_intensity = 1.0f;
                e.refl_fresnel_scale = 1.0f;
                e.refl_roughness_bias = 0.0f;
                e.refl_max_roughness = 0.0f;
                e.refl_max_dist = 0.0f;
                e.refl_max_brightness = 0.0f;
                e.refl_albedo_darken = 0.45f;
                e.refl_tint_override = -1.0f;
                e.refl_normal_flatten = 0.55f;
                e.refl_ssr_thickness = 0.0f;
                e.glass_refl_boost = 0.0f;
                e.refl_orient_mode = 0u;
                e.refl_pitch_deg = 0.0f;
                e.refl_yaw_deg = 0.0f;
                e.refl_roll_deg = 0.0f;
                changed = true;
              }
              ImGui::TreePop();
            }
          }
        }

        // ==================== SPECULAR / GLOSS / METALLIC ====================
        if (ImGui::CollapsingHeader("Specular, Roughness & Metallic (Live)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          changed |= ImGui::SliderFloat("Roughness Scale", &e.rough_scale, 0.05f, 2.50f, "%.2f");
          ImGui::SetItemTooltip("Lower = glossier / sharper reflections; Higher = rougher / matte.");
          changed |= ImGui::SliderFloat("Roughness Bias", &e.rough_bias, -0.95f, 0.95f, "%+.2f");

          bool use_metal =
              (e.flags & rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride) != 0u;
          if (ImGui::Checkbox("Override Metallic F0", &use_metal)) {
            if (use_metal) {
              e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
            } else {
              e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagUseMetallicOverride;
            }
            changed = true;
          }
          if (use_metal) {
            changed |= ImGui::SliderFloat("Metallic", &e.metallic, 0.00f, 1.00f, "%.2f");
          }

          changed |= ImGui::SliderFloat("Specular F0 Gain", &e.spec_f0_gain, 0.05f, 3.00f, "%.2f");

          bool bypass_spec =
              (e.flags & rex::gpu::AcfaMaterialOverrideEntry::kFlagBypassSynthSpec) != 0u;
          if (ImGui::Checkbox("Bypass Neural Specular Map (Use Vanilla)", &bypass_spec)) {
            if (bypass_spec) {
              e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagBypassSynthSpec;
            } else {
              e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagBypassSynthSpec;
            }
            changed = true;
          }

          if (ImGui::TreeNode("Neural Specular Map Configurators (Per-Texture)")) {
            if (bridge->synth_spec_mode.load(std::memory_order_relaxed) == 0u) {
              ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f),
                                 "Note: Global Neural Specular Mode is currently Off (F6 -> Lighting).");
            }
            changed |= ImGui::SliderFloat("Metallic Classifier Sens", &e.gen_spec_metallic_sens,
                                          0.00f, 1.50f, "%.2f");
            changed |= ImGui::SliderFloat("Micro-Cavity Strength", &e.gen_spec_cavity_strength,
                                          0.00f, 2.00f, "%.2f");
            if (ImGui::Button("Regenerate Neural Specular Map (This Texture)")) {
              mgr.UpsertEntry(active_, bridge);
              pending_regen_spec_seq_ = mgr.RequestRegenerateNeuralSpec(e.tf0_base_hash, bridge);
              status_ok_ = true;
              status_msg_ = "Queued per-texture Neural Specular regeneration...";
            }
            ImGui::TreePop();
          }
        }

        // ==================== NORMAL MAP & NEURAL NORMAL EDITOR ====================
        if (ImGui::CollapsingHeader("Normal Map & Neural Normal Config (Live)",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
          changed |=
              ImGui::SliderFloat("Normal Map Intensity", &e.normal_intensity, 0.00f, 3.00f, "%.2f");
          ImGui::SetItemTooltip("0.00 = completely flat; 1.00 = default; up to 3.00 = deep relief.");
          changed |= ImGui::SliderFloat("Toksvig Roughness Scale", &e.normal_toksvig_scale, 0.00f,
                                        3.00f, "%.2f");
          changed |= ImGui::SliderFloat("Grazing Angle Fade", &e.normal_grazing_fade, 0.00f, 2.00f,
                                        "%.2f");

          if (bridge->detail_map_enabled.load(std::memory_order_relaxed) != 0u &&
              ImGui::TreeNode("Experimental: Multi-Scale Detail Override")) {
            static const char* kDetailArchLabels[] = {
                "Auto (Biome / Material Heuristic)",
                "Off (Neutral)",
                "1: Concrete / Asphalt",
                "2: Canyon Rock / Cliff",
                "3: Sand / Dirt / Ash",
                "4: Snow / Frost",
                "5: Weathered Painted Steel",
                "6: Brushed / Bare Metal",
                "7: Industrial Composite",
            };
            int arch_combo =
                (e.detail_archetype <= 7u) ? static_cast<int>(e.detail_archetype) + 1 : 0;
            if (ImGui::Combo("Detail Archetype", &arch_combo, kDetailArchLabels,
                             IM_ARRAYSIZE(kDetailArchLabels))) {
              e.detail_archetype =
                  (arch_combo == 0) ? 0xFFu : static_cast<uint8_t>(arch_combo - 1);
              changed = true;
            }
            changed |= ImGui::SliderFloat("Detail Normal Mult", &e.detail_normal_strength, 0.00f,
                                          3.00f, "%.2f");
            changed |= ImGui::SliderFloat("Detail Roughness Mult", &e.detail_rough_strength, 0.00f,
                                          3.00f, "%.2f");
            changed |= ImGui::SliderFloat("Detail Tile Size (m, 0=Auto)", &e.detail_tile_meters,
                                          0.00f, 16.00f, "%.2f");
            ImGui::TreePop();
          }

          bool flip_y = (e.flags & rex::gpu::AcfaMaterialOverrideEntry::kFlagNormalFlipY) != 0u;
          if (ImGui::Checkbox("Invert Normal Y", &flip_y)) {
            if (flip_y) {
              e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagNormalFlipY;
            } else {
              e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagNormalFlipY;
            }
            changed = true;
          }
          ImGui::SameLine();
          bool bypass_norm =
              (e.flags & rex::gpu::AcfaMaterialOverrideEntry::kFlagBypassSynthNormal) != 0u;
          if (ImGui::Checkbox("Bypass Synth Normal", &bypass_norm)) {
            if (bypass_norm) {
              e.flags |= rex::gpu::AcfaMaterialOverrideEntry::kFlagBypassSynthNormal;
            } else {
              e.flags &= ~rex::gpu::AcfaMaterialOverrideEntry::kFlagBypassSynthNormal;
            }
            changed = true;
          }

          if (ImGui::TreeNode("Neural Normal Map Configurators (Per-Texture)")) {
            if (bridge->synth_normal_enabled.load(std::memory_order_relaxed) == 0u) {
              ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f),
                                 "Note: Global Synthetic Normals are currently Off (F6 -> Lighting).");
            }
            changed |= ImGui::SliderFloat("Macro / Fine Balance", &e.gen_norm_macro_balance, 0.00f,
                                          1.00f, "%.2f");
            changed |= ImGui::SliderFloat("Chroma Guard", &e.gen_norm_chroma_guard, 0.00f, 1.00f,
                                          "%.2f");
            changed |= ImGui::SliderFloat("Specular Fusion", &e.gen_norm_spec_fusion, 0.00f, 1.00f,
                                          "%.2f");
            changed |=
                ImGui::SliderFloat("DXT Deblock", &e.gen_norm_deblock, 0.00f, 1.00f, "%.2f");
            changed |= ImGui::SliderFloat("Neural Detail Blend", &e.gen_norm_neural_detail_blend,
                                          0.00f, 1.00f, "%.2f");
            changed |= ImGui::SliderFloat("Neural Strength Scale",
                                          &e.gen_norm_neural_strength_scale, 0.25f, 3.00f, "%.2f");
            if (ImGui::Button("Regenerate Neural Normal Map (This Texture)")) {
              mgr.UpsertEntry(active_, bridge);
              pending_regen_norm_seq_ = mgr.RequestRegenerateNeuralNormal(e.tf0_base_hash, bridge);
              status_ok_ = true;
              status_msg_ = "Queued per-texture Neural Normal regeneration...";
            }
            ImGui::TreePop();
          }
        }

        if (changed) {
          mgr.UpsertEntry(active_, bridge);
        }
      }

      // ==================== SAVED MATERIALS LIBRARY ====================
      const auto all_saved = mgr.GetEntriesCopy();
      char hdr[64];
      std::snprintf(hdr, sizeof(hdr), "Saved Material Overrides (%zu)###SavedMatsHdr",
                    all_saved.size());
      if (ImGui::CollapsingHeader(hdr)) {
        if (all_saved.empty()) {
          ImGui::TextDisabled("No saved materials yet. Click any surface in-game to start.");
        } else {
          for (size_t i = 0; i < all_saved.size(); ++i) {
            const auto& m = all_saved[i];
            const bool is_sel =
                has_selection_ && active_.entry.tf0_base_hash == m.entry.tf0_base_hash &&
                active_.entry.ps_hash_filter == m.entry.ps_hash_filter;
            const char* rm_tag = (m.entry.refl_mode == 1u)
                                     ? "OFF"
                                     : (m.entry.refl_mode == 2u
                                            ? "SSR"
                                            : (m.entry.refl_mode == 3u ? "RTR" : "GLB"));
            char row_lbl[192];
            std::snprintf(row_lbl, sizeof(row_lbl),
                          "%s [%s] [0x%08llX] (r=%.2f g=%.2f i=%.2f)##mat%zu", m.label.c_str(),
                          rm_tag,
                          static_cast<unsigned long long>(m.entry.tf0_base_hash & 0xFFFFFFFFull),
                          m.entry.rough_scale, m.entry.glass_refl_boost, m.entry.refl_intensity,
                          i);
            if (ImGui::Selectable(row_lbl, is_sel)) {
              active_ = m;
              has_selection_ = true;
              picked_layers_.clear();
              SyncHighlightToBridge(bridge);
            }
          }
        }
      }
    }
    ImGui::End();

    // Modal popup: Select Cubemap (ordered by recency, newest first) -> Submit to apply live!
    if (open_cube_picker_modal_) {
      ImGui::OpenPopup("Apply Cubemap");
      open_cube_picker_modal_ = false;
    }
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(440.0f, 0.0f), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Apply Cubemap", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::TextDisabled("Generated cubemaps (most recent first):");
      ImGui::Spacing();
      if (cube_picker_list_.empty()) {
        ImGui::TextWrapped(
            "No cubemaps generated yet! Open the Pointlight Editor and click '+ Create Cubemap' "
            "to capture one first.");
      } else {
        ImGui::BeginChild("##cube_picker_list", ImVec2(410.0f, 220.0f), true);
        for (size_t ci = 0; ci < cube_picker_list_.size(); ++ci) {
          const auto& cm = cube_picker_list_[ci];
          const bool is_sel = (ci == cube_picker_sel_idx_);
          char lbl[200];
          std::snprintf(lbl, sizeof(lbl), "%s   [%s  |  Box %.0fx%.0fx%.0fm]##cp_%zu",
                        cm.name.c_str(),
                        cm.map_name.empty() ? cm.map_id.c_str() : cm.map_name.c_str(),
                        cm.box_extents[0] * 2.0f, cm.box_extents[1] * 2.0f,
                        cm.box_extents[2] * 2.0f, ci);
          if (ImGui::Selectable(lbl, is_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
            cube_picker_sel_idx_ = ci;
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
              active_.cubemap_name = cm.name;
              if (active_.entry.cubemap_strength <= 0.01f) active_.entry.cubemap_strength = 1.0f;
              mgr.UpsertEntry(active_, bridge);
              status_ok_ = true;
              status_msg_ = "Applied cubemap '" + cm.name + "' (Hit Save Materials to persist)";
              ImGui::CloseCurrentPopup();
            }
          }
        }
        ImGui::EndChild();
      }
      ImGui::Spacing();
      ImGui::BeginDisabled(cube_picker_list_.empty() ||
                           cube_picker_sel_idx_ >= cube_picker_list_.size());
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.62f, 0.34f, 1.0f));
      if (ImGui::Button("Submit", ImVec2(120.0f, 0.0f))) {
        const auto& cm = cube_picker_list_[cube_picker_sel_idx_];
        active_.cubemap_name = cm.name;
        if (active_.entry.cubemap_strength <= 0.01f) active_.entry.cubemap_strength = 1.0f;
        mgr.UpsertEntry(active_, bridge);
        status_ok_ = true;
        status_msg_ = "Applied cubemap '" + cm.name + "' (Hit Save Materials to persist)";
        ImGui::CloseCurrentPopup();
      }
      ImGui::PopStyleColor();
      ImGui::EndDisabled();
      ImGui::SameLine();
      if (ImGui::Button("Cancel", ImVec2(100.0f, 0.0f))) {
        ImGui::CloseCurrentPopup();
      }
      ImGui::EndPopup();
    }

    if (!open) {
      OnClose();
      ui_.ShowOverlay("acfa_debug", true);
      return false;
    }
    return true;
  }

 private:
  void SelectPickedLayer(const rex::gpu::AcfaPixelHistoryDraw& h, AcfaFoundationBridge* bridge) {
    SavedMaterialEntry existing{};
    if (AcfaMaterialStudioManager::Get().FindEntry(h.tf0_base_hash, h.ps_hash, existing)) {
      active_ = existing;
      active_.tf0_w = h.tf0_w;
      active_.tf0_h = h.tf0_h;
      active_.last_ps_hash = h.ps_hash;
    } else {
      active_ = SavedMaterialEntry{};
      char def_lbl[64];
      std::snprintf(def_lbl, sizeof(def_lbl), "%s %08llX",
                    h.is_alpha_blend ? "Glass/Alpha" : "Surface",
                    static_cast<unsigned long long>(h.tf0_base_hash & 0xFFFFFFFFull));
      active_.label = def_lbl;
      const auto snap = GetLiveMissionSnapshot();
      active_.map_hint = snap.in_mission ? snap.map_id : "garage";
      active_.tf0_w = h.tf0_w;
      active_.tf0_h = h.tf0_h;
      active_.last_ps_hash = h.ps_hash;
      active_.entry.tf0_base_hash = h.tf0_base_hash;
      active_.entry.ps_hash_filter = 0u;
      if (bridge) {
        active_.entry.gen_norm_macro_balance =
            bridge->synth_normal_macro_balance.load(std::memory_order_relaxed);
        active_.entry.gen_norm_chroma_guard =
            bridge->synth_normal_chroma_guard.load(std::memory_order_relaxed);
        active_.entry.gen_norm_spec_fusion =
            bridge->synth_normal_spec_fusion.load(std::memory_order_relaxed);
        active_.entry.gen_norm_deblock =
            bridge->synth_normal_deblock.load(std::memory_order_relaxed);
        active_.entry.gen_norm_neural_detail_blend =
            bridge->synth_normal_neural_detail_blend.load(std::memory_order_relaxed);
        active_.entry.gen_norm_neural_strength_scale =
            bridge->synth_normal_neural_strength_scale.load(std::memory_order_relaxed);
        active_.entry.gen_spec_metallic_sens =
            bridge->synth_spec_metallic_sens.load(std::memory_order_relaxed);
        active_.entry.gen_spec_cavity_strength =
            bridge->synth_spec_cavity_strength.load(std::memory_order_relaxed);
        active_.entry.gen_spec_tf1_fusion =
            bridge->synth_spec_tf1_fusion.load(std::memory_order_relaxed);
      }
    }
    has_selection_ = true;
    SyncHighlightToBridge(bridge);
  }

  void SyncHighlightToBridge(AcfaFoundationBridge* bridge) {
    if (!bridge) return;
    if (has_selection_ && highlight_enabled_ && active_.entry.tf0_base_hash != 0u) {
      bridge->mat_studio_selected_tf0_hash.store(active_.entry.tf0_base_hash,
                                                 std::memory_order_relaxed);
      bridge->mat_studio_selected_ps_hash.store(active_.entry.ps_hash_filter,
                                                std::memory_order_relaxed);
      bridge->mat_studio_highlight_enabled.store(1u, std::memory_order_relaxed);
    } else {
      bridge->mat_studio_highlight_enabled.store(0u, std::memory_order_relaxed);
    }
  }

  rex::ui::IUISystem& ui_;
  bool has_selection_ = false;
  bool highlight_enabled_ = true;
  bool last_had_msaa_ = false;
  bool has_pick_cursor_ = false;
  float last_pick_u_ = 0.5f;
  float last_pick_v_ = 0.5f;
  uint64_t pending_pick_seq_ = 0u;
  uint64_t pending_regen_norm_seq_ = 0u;
  uint64_t pending_regen_spec_seq_ = 0u;
  std::vector<rex::gpu::AcfaPixelHistoryDraw> picked_layers_;
  size_t picked_layer_idx_ = 0u;
  SavedMaterialEntry active_{};
  std::vector<SavedCubemapEntry> cube_picker_list_;
  size_t cube_picker_sel_idx_ = 0u;
  bool open_cube_picker_modal_ = false;
  bool status_ok_ = true;
  std::string status_msg_;
};

std::unique_ptr<rex::ui::IDialog> CreateAcfaDebugPanelOverlay(rex::ui::IUISystem& ui) {
  return std::make_unique<AcfaDebugPanelOverlay>(ui);
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaPointLightEditorOverlay(rex::ui::IUISystem& ui) {
  return std::make_unique<AcfaPointLightEditorOverlay>(ui);
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaPointLightGlobesOverlay(rex::ui::IUISystem& /*ui*/) {
  return std::make_unique<AcfaPointLightGlobesOverlay>();
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaMaterialStudioOverlay(rex::ui::IUISystem& ui) {
  return std::make_unique<AcfaMaterialStudioOverlay>(ui);
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaDebugViewCyclerOverlay(rex::ui::IUISystem& /*ui*/) {
  return std::make_unique<AcfaDebugViewCyclerOverlay>();
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaFrameDumperOverlay(rex::ui::IUISystem& /*ui*/) {
  return std::make_unique<AcfaFrameDumperOverlay>();
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaMiniPerfHudOverlay(rex::ui::IUISystem& /*ui*/) {
  return std::make_unique<AcfaMiniPerfHudOverlay>();
}

std::unique_ptr<rex::ui::IDialog> CreateAcfaPinArtifactOverlay(rex::ui::IUISystem& /*ui*/) {
  return std::make_unique<AcfaPinArtifactOverlay>();
}

}  // namespace

void InitializeVisualSettingsAndPresets() {
  EnsureF6SettingsLoaded(GetBridge());
  RegisterVisualPresetApplier(&ApplyVisualPresetFor);
  InstallMissionFileObserver();
}

rex::Result<void> RegisterAcfaDebugOverlays(rex::ui::IUISystem& ui) {
  EnsureF6SettingsLoaded(GetBridge());
  static constexpr std::array<rex::ui::OverlayConfig, 8> kOverlays = {{
      {"acfa_debug", {rex::VirtualKey::kF6}, &CreateAcfaDebugPanelOverlay},
      {"acfa_debug_view_cycle", {rex::VirtualKey::kF8}, &CreateAcfaDebugViewCyclerOverlay},
      {"acfa_frame_dump", {rex::VirtualKey::kF9}, &CreateAcfaFrameDumperOverlay},
      {"acfa_pin_artifact", {rex::VirtualKey::kF10}, &CreateAcfaPinArtifactOverlay},
      {"acfa_pointlight_editor", {}, &CreateAcfaPointLightEditorOverlay},
      {"acfa_pointlight_globes", {}, &CreateAcfaPointLightGlobesOverlay},
      {"acfa_material_studio", {}, &CreateAcfaMaterialStudioOverlay},
      {"acfa_mini_perf_hud", {}, &CreateAcfaMiniPerfHudOverlay},
  }};
  return ui.AddOverlays(kOverlays);
}

}  // namespace acfa
