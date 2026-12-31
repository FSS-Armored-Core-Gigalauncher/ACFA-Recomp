#include "paths.h"

#include "acfa_save_paths.h"

#include <algorithm>
#include <system_error>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace acfa_launcher {
namespace {

std::filesystem::path GetExecutablePath() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    DWORD copied = GetModuleFileNameW(nullptr, buffer.data(),
                                      static_cast<DWORD>(buffer.size()));
    if (copied == 0) {
      return {};
    }
    if (copied < buffer.size()) {
      return std::filesystem::path(std::wstring(buffer.data(), copied));
    }
    if (buffer.size() >= 32768) {
      return {};
    }
    buffer.resize(buffer.size() * 2);
  }
}

bool IsRegularFileNoThrow(const std::filesystem::path& p) {
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec);
}

std::filesystem::path FindFirstExisting(
    const std::vector<std::filesystem::path>& candidates) {
  for (const auto& candidate : candidates) {
    if (!candidate.empty() && IsRegularFileNoThrow(candidate)) {
      return candidate;
    }
  }
  return {};
}

std::filesystem::path WalkUpForFile(const std::filesystem::path& start_dir,
                                    const wchar_t* filename,
                                    int max_levels = 6) {
  std::filesystem::path probe = start_dir;
  for (int level = 0; level <= max_levels && !probe.empty(); ++level) {
    if (IsRegularFileNoThrow(probe / filename)) {
      return probe;
    }
    const auto parent = probe.parent_path();
    if (parent == probe) {
      break;
    }
    probe = parent;
  }
  return {};
}

std::filesystem::path FindSiblingRepoWithManifest(const std::filesystem::path& parent_dir,
                                                  const wchar_t* manifest_filename) {
  if (parent_dir.empty()) {
    return {};
  }
  std::error_code ec;
  if (!std::filesystem::is_directory(parent_dir, ec) || ec) {
    return {};
  }
  // Check common folder names first to keep discovery instant.
  const std::vector<std::filesystem::path> fast_candidates = {
      parent_dir / L"AC Verdict Day Recomp",
      parent_dir / L"ACVD-Recomp",
      parent_dir / L"ACVD Recomp",
      parent_dir / L"Armored Core Verdict Day Recomp",
  };
  for (const auto& dir : fast_candidates) {
    if (IsRegularFileNoThrow(dir / manifest_filename)) {
      return dir;
    }
  }
  constexpr auto kDirOpts = std::filesystem::directory_options::skip_permission_denied;
  for (std::filesystem::directory_iterator it(parent_dir, kDirOpts, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code entry_ec;
    if (!it->is_directory(entry_ec) || entry_ec) {
      continue;
    }
    if (IsRegularFileNoThrow(it->path() / manifest_filename)) {
      return it->path();
    }
  }
  return {};
}

std::filesystem::path GetEnvPathW(const wchar_t* name) {
  const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
  if (needed == 0) {
    return {};
  }
  std::wstring buf(static_cast<std::size_t>(needed), L'\0');
  const DWORD written = GetEnvironmentVariableW(name, buf.data(), needed);
  if (written == 0) {
    return {};
  }
  buf.resize(written);
  return std::filesystem::path(buf);
}

}  // namespace

ResolvedPaths DiscoverPaths() {
  return DiscoverPathsForGame(GameId::kAcfa);
}

ResolvedPaths DiscoverPathsForGame(GameId game_id) {
  ResolvedPaths resolved;
  resolved.game_id = game_id;

  const auto exe_path = GetExecutablePath();
  if (!exe_path.empty()) {
    resolved.launcher_dir = exe_path.parent_path();
  } else {
    std::error_code ec;
    resolved.launcher_dir = std::filesystem::current_path(ec);
  }

  const auto acfa_repo_root = WalkUpForFile(resolved.launcher_dir, L"acfa_manifest.toml", 6);

  if (game_id == GameId::kAcvd) {
    // 1. Locate AC:VD repository root (optional; standalone builds work without it).
    const auto env_acvd_root = GetEnvPathW(L"ACVD_RECOMP_ROOT");
    if (!env_acvd_root.empty() && IsRegularFileNoThrow(env_acvd_root / L"acvd_manifest.toml")) {
      resolved.repo_root = env_acvd_root;
    }
    if (resolved.repo_root.empty()) {
      resolved.repo_root = WalkUpForFile(resolved.launcher_dir, L"acvd_manifest.toml", 6);
    }
    if (resolved.repo_root.empty() && !acfa_repo_root.empty()) {
      resolved.repo_root =
          FindSiblingRepoWithManifest(acfa_repo_root.parent_path(), L"acvd_manifest.toml");
    }
    if (resolved.repo_root.empty()) {
      resolved.repo_root =
          FindSiblingRepoWithManifest(resolved.launcher_dir.parent_path(), L"acvd_manifest.toml");
    }

    // 2. Locate acvd.exe (standalone sibling, standalone acvd/ subdir, or dev repo build).
    std::vector<std::filesystem::path> exe_candidates;
    exe_candidates.push_back(resolved.launcher_dir / "acvd.exe");
    exe_candidates.push_back(resolved.launcher_dir / "acvd" / "acvd.exe");
    if (!resolved.repo_root.empty()) {
      exe_candidates.push_back(resolved.repo_root / "out/build/win-amd64/Release/acvd.exe");
      exe_candidates.push_back(resolved.repo_root / "out/build/win-amd64/RelWithDebInfo/acvd.exe");
      exe_candidates.push_back(resolved.repo_root / "out/build/win-amd64/Debug/acvd.exe");
    }
    resolved.acfa_exe = FindFirstExisting(exe_candidates);

    // 3. Locate rexglue.exe (for optional ISO extraction; game-agnostic).
    std::vector<std::filesystem::path> rexglue_candidates;
    rexglue_candidates.push_back(resolved.launcher_dir / "rexglue.exe");
    rexglue_candidates.push_back(resolved.launcher_dir / "acvd" / "rexglue.exe");
    if (!resolved.repo_root.empty()) {
      rexglue_candidates.push_back(
          resolved.repo_root / "sdk/rexglue-0.15.0/win-amd64/bin/rexglue.exe");
      rexglue_candidates.push_back(
          resolved.repo_root / "thirdparty/rexglue-sdk/out/win-amd64/Release/rexglue.exe");
      rexglue_candidates.push_back(
          resolved.repo_root / "out/build/win-amd64/Release/rexglue.exe");
      rexglue_candidates.push_back(
          resolved.repo_root / "out/build/win-amd64/RelWithDebInfo/rexglue.exe");
    }
    if (!acfa_repo_root.empty()) {
      rexglue_candidates.push_back(
          acfa_repo_root / "sdk/rexglue-0.15.0/win-amd64/bin/rexglue.exe");
      rexglue_candidates.push_back(
          acfa_repo_root / "thirdparty/rexglue-sdk/out/win-amd64/Release/rexglue.exe");
      rexglue_candidates.push_back(acfa_repo_root / "out/build/win-amd64/Release/rexglue.exe");
    }
    resolved.rexglue_exe = FindFirstExisting(rexglue_candidates);

    // 4. Locate acvd_shader_compiler.exe (prefer sibling of acvd.exe so pipeline versions match).
    std::vector<std::filesystem::path> compiler_candidates;
    if (!resolved.acfa_exe.empty()) {
      compiler_candidates.push_back(
          resolved.acfa_exe.parent_path() / "acvd_shader_compiler.exe");
    }
    compiler_candidates.push_back(resolved.launcher_dir / "acvd_shader_compiler.exe");
    compiler_candidates.push_back(resolved.launcher_dir / "acvd" / "acvd_shader_compiler.exe");
    if (!resolved.repo_root.empty()) {
      compiler_candidates.push_back(
          resolved.repo_root / "out/build/win-amd64/Release/acvd_shader_compiler.exe");
      compiler_candidates.push_back(
          resolved.repo_root / "out/build/win-amd64/RelWithDebInfo/acvd_shader_compiler.exe");
      compiler_candidates.push_back(
          resolved.repo_root / "out/build/win-amd64/Debug/acvd_shader_compiler.exe");
    }
    resolved.shader_compiler_exe = FindFirstExisting(compiler_candidates);

    // 5. Locate acvd_pso_catalog.xpso (optional).
    std::vector<std::filesystem::path> catalog_candidates;
    if (!resolved.shader_compiler_exe.empty()) {
      catalog_candidates.push_back(
          resolved.shader_compiler_exe.parent_path() / "acvd_pso_catalog.xpso");
    }
    if (!resolved.acfa_exe.empty()) {
      catalog_candidates.push_back(
          resolved.acfa_exe.parent_path() / "acvd_pso_catalog.xpso");
    }
    catalog_candidates.push_back(resolved.launcher_dir / "acvd_pso_catalog.xpso");
    catalog_candidates.push_back(resolved.launcher_dir / "acvd" / "acvd_pso_catalog.xpso");
    if (!resolved.repo_root.empty()) {
      catalog_candidates.push_back(resolved.repo_root / "config/acvd_pso_catalog.xpso");
    }
    resolved.catalog_xpso = FindFirstExisting(catalog_candidates);

    resolved.user_root = acfa::GetCentralUserRootForApp("ACVD-Recomp");

    resolved.config_dir = !resolved.acfa_exe.empty()
                              ? resolved.acfa_exe.parent_path()
                              : resolved.launcher_dir;
    resolved.acfa_toml = resolved.config_dir / "acvd.toml";

    // Match acvd_map_presets.cpp::GetConfigRootDir():
    // Walk up from acvd.exe dir looking for acvd_manifest.toml -> <repo>/config/acvd_f6_settings.ini,
    // otherwise <acvd_exe_dir>/config/acvd_f6_settings.ini.
    const auto exe_manifest_root = WalkUpForFile(resolved.config_dir, L"acvd_manifest.toml", 8);
    if (!exe_manifest_root.empty()) {
      resolved.f6_settings_ini = exe_manifest_root / "config" / "acvd_f6_settings.ini";
    } else if (resolved.acfa_exe.empty() && !resolved.repo_root.empty()) {
      resolved.f6_settings_ini = resolved.repo_root / "config" / "acvd_f6_settings.ini";
    } else {
      resolved.f6_settings_ini = resolved.config_dir / "config" / "acvd_f6_settings.ini";
    }
    return resolved;
  }

  // --- Default: Armored Core: For Answer ---
  resolved.repo_root = acfa_repo_root;

  // Locate acfa.exe.
  std::vector<std::filesystem::path> acfa_candidates;
  acfa_candidates.push_back(resolved.launcher_dir / "acfa.exe");
  if (!resolved.repo_root.empty()) {
    acfa_candidates.push_back(resolved.repo_root / "out/build/win-amd64/Release/acfa.exe");
    acfa_candidates.push_back(resolved.repo_root / "out/build/win-amd64/RelWithDebInfo/acfa.exe");
    acfa_candidates.push_back(resolved.repo_root / "out/build/win-amd64/Debug/acfa.exe");
  }
  resolved.acfa_exe = FindFirstExisting(acfa_candidates);

  // Locate rexglue.exe.
  std::vector<std::filesystem::path> rexglue_candidates;
  rexglue_candidates.push_back(resolved.launcher_dir / "rexglue.exe");
  if (!resolved.repo_root.empty()) {
    rexglue_candidates.push_back(resolved.repo_root / "sdk/rexglue-0.15.0/win-amd64/bin/rexglue.exe");
    rexglue_candidates.push_back(resolved.repo_root / "thirdparty/rexglue-sdk/out/win-amd64/Release/rexglue.exe");
    rexglue_candidates.push_back(resolved.repo_root / "out/build/win-amd64/Release/rexglue.exe");
  }
  resolved.rexglue_exe = FindFirstExisting(rexglue_candidates);

  // Locate acfa_shader_compiler.exe (prefer sibling of acfa.exe so pipeline versions match).
  std::vector<std::filesystem::path> compiler_candidates;
  if (!resolved.acfa_exe.empty()) {
    compiler_candidates.push_back(resolved.acfa_exe.parent_path() / "acfa_shader_compiler.exe");
  }
  compiler_candidates.push_back(resolved.launcher_dir / "acfa_shader_compiler.exe");
  if (!resolved.repo_root.empty()) {
    compiler_candidates.push_back(
        resolved.repo_root / "out/build/win-amd64/Release/acfa_shader_compiler.exe");
    compiler_candidates.push_back(
        resolved.repo_root / "out/build/win-amd64/RelWithDebInfo/acfa_shader_compiler.exe");
    compiler_candidates.push_back(
        resolved.repo_root / "out/build/win-amd64/Debug/acfa_shader_compiler.exe");
  }
  resolved.shader_compiler_exe = FindFirstExisting(compiler_candidates);

  // Locate acfa_pso_catalog.xpso.
  std::vector<std::filesystem::path> catalog_candidates;
  if (!resolved.shader_compiler_exe.empty()) {
    catalog_candidates.push_back(
        resolved.shader_compiler_exe.parent_path() / "acfa_pso_catalog.xpso");
  }
  if (!resolved.acfa_exe.empty()) {
    catalog_candidates.push_back(resolved.acfa_exe.parent_path() / "acfa_pso_catalog.xpso");
  }
  catalog_candidates.push_back(resolved.launcher_dir / "acfa_pso_catalog.xpso");
  if (!resolved.repo_root.empty()) {
    catalog_candidates.push_back(resolved.repo_root / "config/acfa_pso_catalog.xpso");
  }
  resolved.catalog_xpso = FindFirstExisting(catalog_candidates);

  resolved.user_root = acfa::GetCentralUserRoot();

  resolved.config_dir = !resolved.acfa_exe.empty()
                            ? resolved.acfa_exe.parent_path()
                            : resolved.launcher_dir;
  resolved.acfa_toml = resolved.config_dir / "acfa.toml";
  if (!resolved.repo_root.empty()) {
    resolved.f6_settings_ini =
        resolved.repo_root / "config" / "acfa_f6_settings.ini";
  } else {
    resolved.f6_settings_ini = resolved.config_dir / "acfa_f6_settings.ini";
  }

  return resolved;
}

std::filesystem::path DefaultExtractDestination(const ResolvedPaths& paths) {
  if (!paths.repo_root.empty()) {
    return paths.repo_root / "assets";
  }
  if (paths.game_id == GameId::kAcvd && paths.config_dir == paths.launcher_dir) {
    return paths.config_dir / "assets_acvd";
  }
  return paths.config_dir / "assets";
}

std::string PathToUtf8ForwardSlash(const std::filesystem::path& path) {
  const std::wstring wide = path.wstring();
  if (wide.empty()) {
    return {};
  }
  const int required = WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
      nullptr, 0, nullptr, nullptr);
  if (required <= 0) {
    return {};
  }
  std::string utf8(static_cast<std::size_t>(required), '\0');
  const int written = WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
      utf8.data(), required, nullptr, nullptr);
  if (written <= 0) {
    return {};
  }
  std::replace(utf8.begin(), utf8.end(), '\\', '/');
  return utf8;
}

std::filesystem::path PathFromUtf8(const std::string& utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int required = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (required <= 0) {
    return {};
  }
  std::wstring wide(static_cast<std::size_t>(required), L'\0');
  const int written = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
      wide.data(), required);
  if (written <= 0) {
    return {};
  }
  return std::filesystem::path(wide);
}

}  // namespace acfa_launcher
