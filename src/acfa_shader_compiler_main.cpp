#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <rex/gpu/xenos/d3d12/offline_precompiler.h>

#include "acfa_shader_precompiler.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
// Request discrete high-performance GPU on NVIDIA Optimus / AMD PowerXpress hybrid laptops
// so precompiled d3d12_pso_cache.plib matches acfa.exe and launcher gpu_probe.cpp.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {

void EmitLine(const std::string& line) {
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

std::filesystem::path GetExecutableDirectory() {
#if defined(_WIN32)
  std::wstring buf(MAX_PATH, L'\0');
  for (;;) {
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0) {
      return {};
    }
    if (len < buf.size() - 1) {
      buf.resize(len);
      return std::filesystem::path(buf).parent_path();
    }
    buf.resize(buf.size() * 2);
  }
#else
  return std::filesystem::current_path();
#endif
}

std::string StripSurroundingQuotes(std::string_view sv) {
  if (sv.size() >= 2 && ((sv.front() == '"' && sv.back() == '"') ||
                         (sv.front() == '\'' && sv.back() == '\''))) {
    sv = sv.substr(1, sv.size() - 2);
  }
  return std::string(sv);
}

std::filesystem::path PathFromUtf8(std::string_view utf8) {
  return std::filesystem::path(
      std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

bool ParseFlagValue(const std::vector<std::string>& args, size_t& i, std::string_view flag_name,
                    std::string& value_out) {
  const std::string_view arg(args[i]);
  const std::string prefix = std::string(flag_name) + "=";
  if (arg.starts_with(prefix)) {
    value_out = StripSurroundingQuotes(arg.substr(prefix.size()));
    return true;
  }
  if (arg == flag_name && i + 1 < args.size()) {
    value_out = StripSurroundingQuotes(args[++i]);
    return true;
  }
  return false;
}

std::vector<std::string> CollectUtf8Args(int argc, char** argv) {
  std::vector<std::string> out;
#if defined(_WIN32)
  int wargc = 0;
  LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
  if (wargv && wargc > 0) {
    out.reserve(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
      const int need = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
      if (need > 1) {
        std::string s(static_cast<size_t>(need - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s.data(), need, nullptr, nullptr);
        out.push_back(std::move(s));
      } else {
        out.emplace_back();
      }
    }
    LocalFree(wargv);
    return out;
  }
#endif
  out.reserve(static_cast<size_t>(argc > 0 ? argc : 0));
  for (int i = 0; i < argc; ++i) {
    out.emplace_back(argv[i] ? argv[i] : "");
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  const std::vector<std::string> args = CollectUtf8Args(argc, argv);

  // Fast path: --version (<10ms, zero D3D12 initialization).
  for (size_t i = 1; i < args.size(); ++i) {
    const std::string_view arg(args[i]);
    if (arg == "--version") {
      const uint32_t ver = rex::gpu::d3d12::GetCombinedPipelineStorageVersion();
      EmitLine(std::format("PIPELINE_VERSION 0x{:08x}", ver));
      return 0;
    }
  }

  acfa::AcfaPrecompileOptions opts;
  std::string config_str;
  std::string game_data_str;
  std::string user_root_str;
  std::string catalog_str;
  std::string max_pbr_str;

  for (size_t i = 1; i < args.size(); ++i) {
    const std::string_view arg(args[i]);
    if (arg == "--force") {
      opts.force = true;
    } else if (arg == "--bake-pbr") {
      opts.bake_pbr = true;
    } else if (arg == "--bake-pbr-only") {
      opts.bake_pbr = true;
      opts.bake_pbr_only = true;
    } else if (ParseFlagValue(args, i, "--max-pbr-textures", max_pbr_str)) {
      opts.max_pbr_textures = static_cast<uint32_t>(std::strtoul(max_pbr_str.c_str(), nullptr, 10));
    } else if (ParseFlagValue(args, i, "--config_file", config_str)) {
      opts.config_file = PathFromUtf8(config_str);
    } else if (ParseFlagValue(args, i, "--game_data_root", game_data_str)) {
      opts.game_data_root = PathFromUtf8(game_data_str);
    } else if (ParseFlagValue(args, i, "--user_root", user_root_str)) {
      opts.user_root = PathFromUtf8(user_root_str);
    } else if (ParseFlagValue(args, i, "--catalog", catalog_str)) {
      opts.catalog_path = PathFromUtf8(catalog_str);
    }
  }

  if (opts.game_data_root.empty()) {
    EmitLine("ERROR --game_data_root is required.");
    return 1;
  }

  const std::filesystem::path exe_dir = GetExecutableDirectory();
  opts.exe_dir = exe_dir;
  if (opts.config_file.empty()) {
    const auto candidate = exe_dir / "acfa.toml";
    std::error_code ec;
    if (std::filesystem::exists(candidate, ec)) {
      opts.config_file = candidate;
    }
  }
  if (opts.catalog_path.empty()) {
    const auto candidate = exe_dir / "acfa_pso_catalog.xpso";
    std::error_code ec;
    if (std::filesystem::exists(candidate, ec)) {
      opts.catalog_path = candidate;
    }
  }

  std::string last_stage;
  auto progress_cb = [&](const std::string& stage, uint32_t done, uint32_t total,
                         const std::string& detail) {
    if (!stage.empty() && stage != last_stage) {
      last_stage = stage;
      EmitLine(std::format("STAGE {}", stage));
    }
    if (total > 0) {
      if (detail.empty()) {
        EmitLine(std::format("PROGRESS {} {}", done, total));
      } else {
        EmitLine(std::format("PROGRESS {} {} {}", done, total, detail));
      }
    }
  };

  const acfa::AcfaPrecompileSummary res =
      opts.bake_pbr_only ? acfa::RunAcfaNeuralPbrPrebakeOnly(opts, progress_cb)
                         : acfa::RunAcfaShaderPrecompile(opts, progress_cb);
  if (!res.ok) {
    EmitLine(std::format("ERROR {}", res.error.empty() ? "Unknown precompile failure" : res.error));
    return 1;
  }

  const double plib_mb = static_cast<double>(res.plib_size_bytes) / (1024.0 * 1024.0);
  EmitLine(std::format(
      "DONE shaders={} psos={} hits={} compiled={} plib_mb={:.2f} elapsed_ms={} pbr_normals={} pbr_specs={}",
      res.compiled_shaders, res.compiled_psos, res.library_hits, res.newly_compiled, plib_mb,
      res.elapsed_ms, res.pbr_normals_baked, res.pbr_specs_baked));
  return 0;
}
