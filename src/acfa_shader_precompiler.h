#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include <rex/gpu/xenos/d3d12/offline_precompiler.h>

namespace acfa {

struct AcfaTomlGpuSettings {
  std::string user_root_override;

  // Match AcfaApp::OnConfigure kTitle defaults in src/main.cpp when acfa.toml omits keys.
  uint32_t resolution_scale_x = 2;
  uint32_t resolution_scale_y = 2;
  uint32_t resolution_scale_x_denom = 1;
  uint32_t resolution_scale_y_denom = 1;

  bool native_2x_msaa = true;
  bool disable_2x_msaa = true;
  bool shadow_pancaking = false;
  bool gamma_render_target_as_unorm16 = true;
  bool depth_float24_round = false;
  bool depth_float24_convert_in_pixel_shader = false;

  int32_t adapter_index = -1;
  bool bindless = true;
  std::string render_target_path;
  bool dxbc_source_map = false;
  bool dxbc_switch = true;
  bool use_fuzzy_alpha_epsilon = false;
  bool draw_resolution_scaled_texture_offsets = true;
  bool tessellation_wireframe = false;
};

struct AcfaPrecompileOptions {
  std::filesystem::path config_file;
  std::filesystem::path game_data_root;
  std::filesystem::path user_root;
  std::filesystem::path catalog_path;
  std::filesystem::path exe_dir;
  bool force = false;
  bool bake_pbr = false;
  bool bake_pbr_only = false;
  uint32_t max_pbr_textures = 0;  // 0 = unlimited (all unique eligible albedos)
};

struct AcfaPrecompileSummary {
  bool ok = false;
  std::string error;

  rex::gpu::d3d12::OfflineAdapterIdentity adapter{};
  uint32_t pipeline_storage_version = 0;
  uint32_t effective_scale_x = 1;
  uint32_t effective_scale_y = 1;
  uint32_t effective_scale_x_denom = 1;
  uint32_t effective_scale_y_denom = 1;
  bool disable_2x_msaa = false;
  bool shadow_pancaking = false;
  uint64_t catalog_hash = 0;
  uint64_t boot2nd_hash = 0;

  uint32_t extracted_xvu = 0;
  uint32_t extracted_xpu = 0;
  uint32_t parsed_mtds = 0;
  uint32_t compiled_shaders = 0;
  uint32_t compiled_psos = 0;
  uint32_t library_hits = 0;
  uint32_t newly_compiled = 0;
  uint64_t plib_size_bytes = 0;
  uint32_t pbr_unique_textures = 0;
  uint32_t pbr_normals_baked = 0;
  uint32_t pbr_normals_cached = 0;
  uint32_t pbr_specs_baked = 0;
  uint32_t pbr_specs_cached = 0;
  bool pbr_used_directml = false;
  uint64_t elapsed_ms = 0;
};

using PrecompileProgressFn = std::function<void(
    const std::string& stage, uint32_t done, uint32_t total, const std::string& detail)>;

struct ExtractedShader {
  rex::gpu::d3d12::OfflineShaderType type = rex::gpu::d3d12::OfflineShaderType::kVertex;
  uint64_t ucode_data_hash = 0;
  std::vector<uint32_t> ucode_dwords_be;
  std::string name;
  uint32_t interpolator_mask_hint = 0;
  uint32_t param_gen_pos_hint = 0xFFFFFFFFu;
  uint32_t num_reg_hint = 0;
  bool is_alpha_blended_hint = false;
};

struct AcfaBindExtractStats {
  uint32_t archives_found = 0;
  uint32_t xvu_count = 0;
  uint32_t xpu_count = 0;
  uint32_t mtd_count = 0;
};

bool LoadAcfaTomlGpuSettings(const std::filesystem::path& toml_path, AcfaTomlGpuSettings& out,
                             std::string& error_out);

bool ExtractAcfaShaders(const std::filesystem::path& game_data_root,
                        std::vector<ExtractedShader>& shaders_out,
                        AcfaBindExtractStats& stats_out, std::string& error_out,
                        const PrecompileProgressFn& progress_cb = {});

uint64_t ComputeFileFnv1a64(const std::filesystem::path& path);

AcfaPrecompileSummary RunAcfaShaderPrecompile(const AcfaPrecompileOptions& options,
                                              const PrecompileProgressFn& progress_cb = {});

AcfaPrecompileSummary RunAcfaNeuralPbrPrebakeOnly(const AcfaPrecompileOptions& options,
                                                  const PrecompileProgressFn& progress_cb = {});

}  // namespace acfa
