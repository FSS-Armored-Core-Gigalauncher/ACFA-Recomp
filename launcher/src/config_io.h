#pragma once
#include <filesystem>
#include <string>

#include "paths.h"

namespace acfa_launcher {

enum class ResolutionScale : int {
  k720p_1x = 0,
  k800p_SteamDeck = 1,
  k900p_1_25x = 2,
  k1080p_1_5x = 3,
  k1440p_2x = 4,
  k2160p_3x = 5,
};

enum class AoMode : int {
  kOriginal = 0,
  kBitmaskGtao = 1,
  kRtao = 2,
};

enum class GiMode : int {
  kOriginal = 0,
  kRubiconGi = 1,
  kRtgi = 2,
};

enum class ShadowMode : int {
  kOriginal = 0,      // Original 1920x1920 + vanilla 3x3 filtering (shadow_override_enabled=0)
  kEnhanced2x = 1,    // 2x (3840x3840) + HW 5x5 Tent PCF (AC:VD: Full-Res PCF)
  kNvidiaPcss = 2,    // 2x (3840x3840) + NVIDIA PCSS soft shadows (AC:VD: Full-Res PCSS)
  kRtShadows = 3,     // DXR 1.1 Inline RT Shadows (AC:FA: backend=2, AC:VD: shadow_mode=4)
  kClipmapVsm = 4,    // AC:VD Universal Clipmap Virtual Shadow Maps (shadow_mode=3)
};

enum class ReflectionMode : int {
  kOriginalPlanar = 0,  // Original planar reflections only (refl_backend_mode=0, planar_reflect_all_mappieces=0)
  kSsr = 1,             // Enhanced Raster: Stochastic Hi-Z SSR + improved planar reflections
  kRtReflections = 2,   // Raytracing: DXR 1.1 Inline RT Reflections + improved planar reflections
};

enum class DofMode : int {
  kOriginal = 0,  // Original Xbox 360 DoF (disable_dof=0, dof_mode=0)
  kOgPlus = 1,    // OG+ High-Res Filtered DoF (disable_dof=0, dof_mode=2)
  kOff = 2,       // Disabled (disable_dof=1, dof_mode=0)
};

enum class BloomMode : int {
  kOriginal = 0,  // Original vanilla bloom (bloom_mode=0)
  kOgPlus = 1,    // OG+ High-Res Faithful Bloom (bloom_mode=2)
};

enum class AaMode {
  kMsaaOriginal,  // Default: native_2x_msaa=true, disable_2x_msaa=false, swap_post_effect="none", smaa_enabled=0, ssaa_mode=0
  kFxaa,          // native_2x_msaa=true, disable_2x_msaa=true, swap_post_effect="fxaa", smaa_enabled=0, ssaa_mode=0
  kSmaa,          // native_2x_msaa=true, disable_2x_msaa=true, swap_post_effect="none", smaa_enabled=1, ssaa_mode=0
  kSsaa125x,      // native_2x_msaa=true, disable_2x_msaa=true, swap_post_effect="none", smaa_enabled=0, ssaa_mode=1 (1.25x)
  kSsaa150x,      // native_2x_msaa=true, disable_2x_msaa=true, swap_post_effect="none", smaa_enabled=0, ssaa_mode=2 (1.5x)
  kSsaa200x,      // native_2x_msaa=true, disable_2x_msaa=true, swap_post_effect="none", smaa_enabled=0, ssaa_mode=3 (2.0x)
  kSsaaAuto,      // native_2x_msaa=true, disable_2x_msaa=true, swap_post_effect="none", smaa_enabled=0, ssaa_mode=4 (Auto)
  kRubiconSr,     // Hardware-agnostic temporal AA/upscaler (mapped to upscaler_backend=1)
};

enum class UpscalerBackend : int {
  kOff = 0,
  kRubiconSr = 1,
  kDlss = 2,
  kFsr = 3,
  kXess = 4,
};

enum class UpscalerMode : int {
  kPerformance = 0,
  kBalanced = 1,
  kQuality = 2,
  kNativeRes = 3,  // Native Res (DLAA / FSR Native AA / XeSS Native AA / RUBICON-AA)
};

enum class LowLatencyMode : int {
  kOff = 0,
  kOn = 1,       // NVIDIA Reflex
  kOnBoost = 2,  // NVIDIA Reflex + Boost
  kAntiLag2 = 3, // AMD Anti-Lag 2
  kXell = 4,     // Intel XeLL
};
using ReflexMode = LowLatencyMode;

struct EffectiveResolution {
  int x_num = 2;
  int x_denom = 1;
  int y_num = 2;
  int y_denom = 1;
  int width = 2560;
  int height = 1440;
  int target_width = 2560;
  int target_height = 1440;
  bool clamped = false;
  std::string present_aspect;
  std::string ui_resolution;
};

enum class AnisoMode : int {
  kOff = 0,   // xenos::AnisoFilter::kDisabled
  k4x = 3,    // xenos::AnisoFilter::kMax41
  k8x = 4,    // xenos::AnisoFilter::kMax81
  k16x = 5,   // xenos::AnisoFilter::kMax161
};

enum class ShadowResolution : int {
  kOriginal1920 = 1,  // Original (1920x1920)
  k2x3840 = 2,        // 2x (3840x3840)
};

enum class ShadingModel {
  kOriginalPhong,  // Original (Unnormalized Phong) -> ggx_enabled=0
  kGgx,            // GGX Diffuse/Specular -> ggx_enabled=1
};

struct LauncherSettings {
  std::string game_root;
  ResolutionScale resolution_scale = ResolutionScale::k1440p_2x;
  UpscalerBackend upscaler_backend = UpscalerBackend::kOff;
  UpscalerMode upscaler_mode = UpscalerMode::kQuality;
  LowLatencyMode low_latency_mode = LowLatencyMode::kOff;
  bool vsync = true;
  AoMode ao_mode = AoMode::kBitmaskGtao;
  GiMode gi_mode = GiMode::kRubiconGi;
  ShadowMode shadow_mode = ShadowMode::kEnhanced2x;
  ReflectionMode reflection_mode = ReflectionMode::kSsr;
  DofMode dof_mode = DofMode::kOriginal;
  BloomMode bloom_mode = BloomMode::kOriginal;
  AaMode aa_mode = AaMode::kMsaaOriginal;
  AnisoMode aniso_mode = AnisoMode::k16x;
  ShadowResolution shadow_resolution = ShadowResolution::k2x3840;
  bool depth_of_field = true;
  ShadingModel shading_model = ShadingModel::kGgx;
  bool nvidia_pcss = false;     // [shadows] shadow_pcss_enabled=0|1
  bool volumetric_fog = false;  // [volumetric_fog] volfog_enabled=0|1 (OFF by default)
  bool neural_pbr_maps = false; // [synthetic_normals] synth_normal_enabled + [neural_specular] synth_spec_mode (OFF by default)
  bool added_dynamic_pointlights = true;  // [point_lights] added_dynamic_pointlights=0|1
  bool improved_planar_reflections = true;  // [debug] planar_reflection_half_res=0|1
  int ssaa_calibrated_step = 0;           // [ssaa] 0=none, 1=1.25x, 2=1.5x, 3=2.0x
  float ssaa_calibrated_gpu_p95_ms = 0.0f;
  AaMode ssaa_auto_resolved_step = AaMode::kSsaa150x;
};

struct ConfigIoResult {
  bool ok = false;
  std::string error;
};

LauncherSettings LoadSettings(const std::filesystem::path& acfa_toml_path,
                              const std::filesystem::path& f6_settings_ini_path);

ConfigIoResult SaveSettings(const LauncherSettings& settings,
                            const std::filesystem::path& acfa_toml_path,
                            const std::filesystem::path& f6_settings_ini_path);

LauncherSettings LoadSettingsForGame(GameId game_id,
                                     const std::filesystem::path& game_toml_path,
                                     const std::filesystem::path& f6_settings_ini_path);

ConfigIoResult SaveSettingsForGame(GameId game_id,
                                   const LauncherSettings& settings,
                                   const std::filesystem::path& game_toml_path,
                                   const std::filesystem::path& f6_settings_ini_path);

bool IsSsaaMode(AaMode mode);
int AaModeToSsaaModeInt(AaMode mode);
AaMode SsaaModeIntToAaMode(int value);
EffectiveResolution ComputeEffectiveResolution(
    ResolutionScale base_res,
    AaMode aa_mode,
    AaMode auto_resolved_step = AaMode::kSsaa150x,
    UpscalerBackend upscaler_backend = UpscalerBackend::kOff,
    UpscalerMode upscaler_mode = UpscalerMode::kQuality);
std::string AaModeToSwapPostEffect(AaMode mode);
AnisoMode IntToAnisoMode(int value);

}  // namespace acfa_launcher
