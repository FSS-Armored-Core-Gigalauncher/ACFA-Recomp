#include "shader_compiler_runner.h"

#include "game_validator.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cwctype>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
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

std::string Trim(std::string_view sv) {
  std::size_t start = 0;
  while (start < sv.size() &&
         std::isspace(static_cast<unsigned char>(sv[start]))) {
    ++start;
  }
  std::size_t end = sv.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
    --end;
  }
  return std::string(sv.substr(start, end - start));
}

std::string ToLowerAscii(std::string_view sv) {
  std::string out(sv);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

std::optional<uint64_t> ParseU64Auto(std::string_view raw) {
  const std::string s = Trim(raw);
  if (s.empty()) {
    return std::nullopt;
  }
  char* end = nullptr;
  errno = 0;
  const unsigned long long val = std::strtoull(s.c_str(), &end, 0);
  if (errno != 0 || end != s.c_str() + s.size()) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(val);
}

std::optional<uint32_t> ParseU32Auto(std::string_view raw) {
  const auto v = ParseU64Auto(raw);
  if (!v || *v > 0xFFFFFFFFULL) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(*v);
}

std::optional<int> ParseInt(std::string_view raw) {
  const std::string s = Trim(raw);
  if (s.empty()) {
    return std::nullopt;
  }
  char* end = nullptr;
  errno = 0;
  const long val = std::strtol(s.c_str(), &end, 10);
  if (errno != 0 || end != s.c_str() + s.size()) {
    return std::nullopt;
  }
  return static_cast<int>(val);
}

std::optional<double> ParseDouble(std::string_view raw) {
  const std::string s = Trim(raw);
  if (s.empty()) {
    return std::nullopt;
  }
  char* end = nullptr;
  errno = 0;
  const double val = std::strtod(s.c_str(), &end);
  if (errno != 0 || end != s.c_str() + s.size()) {
    return std::nullopt;
  }
  return val;
}

std::optional<bool> ParseBool(std::string_view raw) {
  const std::string lower = ToLowerAscii(Trim(raw));
  if (lower == "true" || lower == "1") {
    return true;
  }
  if (lower == "false" || lower == "0") {
    return false;
  }
  return std::nullopt;
}

std::wstring QuoteArg(const std::wstring& arg) {
  std::wstring out;
  out.reserve(arg.size() + 4);
  out.push_back(L'"');
  std::size_t backslashes = 0;
  for (wchar_t ch : arg) {
    if (ch == L'\\') {
      ++backslashes;
    } else if (ch == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
      backslashes = 0;
    } else {
      if (backslashes > 0) {
        out.append(backslashes, L'\\');
        backslashes = 0;
      }
      out.push_back(ch);
    }
  }
  if (backslashes > 0) {
    out.append(backslashes * 2, L'\\');
  }
  out.push_back(L'"');
  return out;
}

bool EqualsIgnoreCaseAscii(const std::wstring& a, const std::wstring& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (towlower(a[i]) != towlower(b[i])) {
      return false;
    }
  }
  return true;
}

std::filesystem::path FindSubdirIgnoreCase(const std::filesystem::path& folder,
                                           const std::wstring& target_name) {
  std::error_code ec;
  const auto direct = folder / target_name;
  if (std::filesystem::is_directory(direct, ec) && !ec) {
    return direct;
  }
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (ec) {
      break;
    }
    if (EqualsIgnoreCaseAscii(entry.path().filename().wstring(), target_name) &&
        entry.is_directory(ec) && !ec) {
      return entry.path();
    }
  }
  return {};
}

std::filesystem::path FindFileIgnoreCase(const std::filesystem::path& folder,
                                         const std::wstring& target_name) {
  std::error_code ec;
  const auto direct = folder / target_name;
  if (std::filesystem::is_regular_file(direct, ec) && !ec) {
    return direct;
  }
  for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
    if (ec) {
      break;
    }
    if (EqualsIgnoreCaseAscii(entry.path().filename().wstring(), target_name) &&
        entry.is_regular_file(ec) && !ec) {
      return entry.path();
    }
  }
  return {};
}

std::map<std::string, std::string> ParseIniFlat(const std::filesystem::path& path) {
  std::map<std::string, std::string> out;
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    return out;
  }
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    const std::string trimmed = Trim(line);
    if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';' ||
        trimmed.front() == '[') {
      continue;
    }
    const std::size_t eq = trimmed.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = Trim(std::string_view(trimmed).substr(0, eq));
    const std::string val = Trim(std::string_view(trimmed).substr(eq + 1));
    if (!key.empty()) {
      out[key] = val;
    }
  }
  return out;
}

bool MatchesHashField(const std::string& raw_ini_value, uint64_t computed_hash) {
  const std::string trimmed = Trim(raw_ini_value);
  if (trimmed.empty()) {
    return false;
  }
  if (const auto parsed = ParseU64Auto(trimmed)) {
    return *parsed != 0 && *parsed == computed_hash;
  }
  char* end = nullptr;
  errno = 0;
  const unsigned long long hex_val = std::strtoull(trimmed.c_str(), &end, 16);
  if (errno == 0 && end == trimmed.c_str() + trimmed.size()) {
    return hex_val != 0 && static_cast<uint64_t>(hex_val) == computed_hash;
  }
  return false;
}

std::string BuildGpuSummary(const GpuAdapterInfo& gpu) {
  if (!gpu.valid) {
    return "Unknown GPU";
  }
  std::string summary = gpu.name;
  if (!gpu.driver_version_str.empty()) {
    if (!summary.empty()) {
      summary += " \xE2\x80\xA2 ";
    }
    summary += "Driver " + gpu.driver_version_str;
  }
  return summary;
}

struct VersionCacheEntry {
  std::filesystem::path exe_path;
  std::filesystem::file_time_type write_time{};
  uintmax_t file_size = 0;
  uint32_t version = 0;
  bool valid = false;
};

std::mutex g_version_cache_mutex;
VersionCacheEntry g_version_cache;

}  // namespace

ParsedCompilerEvent ParseCompilerLine(std::string_view line) {
  ParsedCompilerEvent ev;
  const std::string trimmed = Trim(line);
  if (trimmed.empty()) {
    return ev;
  }

  if (trimmed.rfind("STAGE ", 0) == 0) {
    ev.kind = CompilerEventKind::kStage;
    ev.stage = Trim(std::string_view(trimmed).substr(6));
    return ev;
  }

  if (trimmed.rfind("PROGRESS ", 0) == 0) {
    const std::string rest = Trim(std::string_view(trimmed).substr(9));
    std::istringstream iss(rest);
    std::string done_tok;
    std::string total_tok;
    if (!(iss >> done_tok >> total_tok)) {
      return ev;
    }
    const auto done_val = ParseU32Auto(done_tok);
    const auto total_val = ParseU32Auto(total_tok);
    if (!done_val || !total_val) {
      return ev;
    }
    std::string detail_rest;
    std::getline(iss, detail_rest);

    ev.kind = CompilerEventKind::kProgress;
    ev.done = *done_val;
    ev.total = *total_val;
    ev.detail = Trim(detail_rest);
    return ev;
  }

  if (trimmed == "DONE" || trimmed.rfind("DONE ", 0) == 0) {
    ev.kind = CompilerEventKind::kDone;
    ev.done_result.ok = true;
    if (trimmed.size() > 5) {
      std::istringstream iss(trimmed.substr(5));
      std::string token;
      while (iss >> token) {
        const std::size_t eq = token.find('=');
        if (eq == std::string::npos) {
          continue;
        }
        const std::string key = token.substr(0, eq);
        const std::string val = token.substr(eq + 1);
        if (key == "shaders") {
          if (const auto v = ParseU32Auto(val)) {
            ev.done_result.shaders = *v;
          }
        } else if (key == "psos") {
          if (const auto v = ParseU32Auto(val)) {
            ev.done_result.psos = *v;
          }
        } else if (key == "hits") {
          if (const auto v = ParseU32Auto(val)) {
            ev.done_result.hits = *v;
          }
        } else if (key == "compiled") {
          if (const auto v = ParseU32Auto(val)) {
            ev.done_result.compiled = *v;
          }
        } else if (key == "plib_mb") {
          if (const auto v = ParseDouble(val)) {
            ev.done_result.plib_mb = *v;
          }
        } else if (key == "elapsed_ms") {
          if (const auto v = ParseU64Auto(val)) {
            ev.done_result.elapsed_ms = *v;
          }
        } else if (key == "pbr_normals") {
          if (const auto v = ParseU32Auto(val)) {
            ev.done_result.pbr_normals = *v;
          }
        } else if (key == "pbr_specs") {
          if (const auto v = ParseU32Auto(val)) {
            ev.done_result.pbr_specs = *v;
          }
        }
      }
    }
    return ev;
  }

  if (trimmed.rfind("ERROR ", 0) == 0) {
    ev.kind = CompilerEventKind::kError;
    ev.error_message = Trim(std::string_view(trimmed).substr(6));
    return ev;
  }

  return ev;
}

std::optional<uint32_t> ParsePipelineVersionOutput(std::string_view output) {
  std::size_t pos = 0;
  while (pos < output.size()) {
    std::size_t nl = output.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? output.substr(pos)
                                : output.substr(pos, nl - pos);
    const std::string trimmed = Trim(line);
    if (trimmed.rfind("PIPELINE_VERSION ", 0) == 0) {
      const std::string val_str = Trim(std::string_view(trimmed).substr(17));
      if (const auto parsed = ParseU32Auto(val_str)) {
        return *parsed;
      }
    }
    if (nl == std::string_view::npos) {
      break;
    }
    pos = nl + 1;
  }
  return std::nullopt;
}

uint64_t ComputeFileFnv1a64(const std::filesystem::path& path, bool* out_ok) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (out_ok) {
      *out_ok = false;
    }
    return 0;
  }

  constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
  constexpr uint64_t kFnvPrime = 1099511628211ULL;
  uint64_t hash = kFnvOffset;

  std::array<unsigned char, 16384> buf{};
  while (in) {
    in.read(reinterpret_cast<char*>(buf.data()),
            static_cast<std::streamsize>(buf.size()));
    const std::streamsize count = in.gcount();
    for (std::streamsize i = 0; i < count; ++i) {
      hash ^= static_cast<uint64_t>(buf[static_cast<std::size_t>(i)]);
      hash *= kFnvPrime;
    }
  }

  if (out_ok) {
    *out_ok = !in.bad();
  }
  return hash;
}

std::optional<uint32_t> QueryCompilerPipelineVersion(
    const std::filesystem::path& shader_compiler_exe) {
  std::error_code ec;
  if (shader_compiler_exe.empty() ||
      !std::filesystem::is_regular_file(shader_compiler_exe, ec) || ec) {
    return std::nullopt;
  }

  const auto write_time = std::filesystem::last_write_time(shader_compiler_exe, ec);
  const auto file_size = std::filesystem::file_size(shader_compiler_exe, ec);

  {
    std::lock_guard<std::mutex> lock(g_version_cache_mutex);
    if (g_version_cache.valid &&
        g_version_cache.exe_path == shader_compiler_exe &&
        g_version_cache.write_time == write_time &&
        g_version_cache.file_size == file_size) {
      return g_version_cache.version;
    }
  }

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE read_pipe = nullptr;
  HANDLE write_pipe = nullptr;
  if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
    return std::nullopt;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = write_pipe;
  si.hStdError = write_pipe;

  PROCESS_INFORMATION pi{};
  std::wstring cmdline = QuoteArg(shader_compiler_exe.wstring()) + L" --version";
  const std::wstring work_dir = shader_compiler_exe.parent_path().wstring();

  const BOOL started = CreateProcessW(
      nullptr, cmdline.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
      nullptr, work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);

  CloseHandle(write_pipe);
  if (!started) {
    CloseHandle(read_pipe);
    return std::nullopt;
  }

  std::string output;
  std::array<char, 1024> chunk{};
  const ULONGLONG deadline_ms = GetTickCount64() + 5000ULL;
  bool timed_out = false;
  for (;;) {
    DWORD avail = 0;
    if (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
      DWORD bytes_read = 0;
      const DWORD to_read = (avail < chunk.size()) ? avail : static_cast<DWORD>(chunk.size());
      if (ReadFile(read_pipe, chunk.data(), to_read, &bytes_read, nullptr) && bytes_read > 0) {
        output.append(chunk.data(), bytes_read);
        continue;
      }
    }
    if (WaitForSingleObject(pi.hProcess, 15) == WAIT_OBJECT_0) {
      // Drain any remaining buffered stdout after process exit.
      DWORD avail_after = 0;
      while (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &avail_after, nullptr) &&
             avail_after > 0) {
        DWORD bytes_read = 0;
        const DWORD to_read =
            (avail_after < chunk.size()) ? avail_after : static_cast<DWORD>(chunk.size());
        if (!ReadFile(read_pipe, chunk.data(), to_read, &bytes_read, nullptr) || bytes_read == 0) {
          break;
        }
        output.append(chunk.data(), bytes_read);
      }
      break;
    }
    if (GetTickCount64() >= deadline_ms) {
      timed_out = true;
      TerminateProcess(pi.hProcess, 1);
      WaitForSingleObject(pi.hProcess, 500);
      break;
    }
  }
  CloseHandle(read_pipe);

  DWORD exit_code = 1;
  if (!timed_out) {
    GetExitCodeProcess(pi.hProcess, &exit_code);
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);

  if (exit_code != 0) {
    return std::nullopt;
  }

  const auto parsed = ParsePipelineVersionOutput(output);
  if (parsed) {
    std::lock_guard<std::mutex> lock(g_version_cache_mutex);
    g_version_cache.exe_path = shader_compiler_exe;
    g_version_cache.write_time = write_time;
    g_version_cache.file_size = file_size;
    g_version_cache.version = *parsed;
    g_version_cache.valid = true;
  }
  return parsed;
}

ShaderCacheStatus EvaluateShaderCacheStatusWithVersion(
    const ResolvedPaths& paths,
    const LauncherSettings& settings,
    const GpuAdapterInfo& gpu,
    std::optional<uint32_t> expected_pipeline_version) {
  ShaderCacheStatus status;
  status.gpu_summary = BuildGpuSummary(gpu);

  const bool is_acvd = (paths.game_id == GameId::kAcvd);
  const char* compiler_name =
      is_acvd ? "acvd_shader_compiler.exe" : "acfa_shader_compiler.exe";
  const char* game_short = is_acvd ? "AC:VD" : "AC:FA";

  std::error_code ec;
  if (paths.shader_compiler_exe.empty() ||
      !std::filesystem::is_regular_file(paths.shader_compiler_exe, ec) || ec) {
    status.state = ShaderCacheState::kMissingCompiler;
    status.reason = std::string("Shader compiler (") + compiler_name + ") not found";
    return status;
  }

  const auto game_root_path = PathFromUtf8(settings.game_root);
  const auto validation = ValidateGameSource(game_root_path, game_short);
  if (!validation.valid) {
    status.state = ShaderCacheState::kMissingGameData;
    status.reason = std::string("Select valid ") + game_short + " game files first";
    return status;
  }
  if (validation.IsDiscImage()) {
    status.state = ShaderCacheState::kMissingGameData;
    status.reason = "Extract ISO/XISO to a folder before compiling shaders";
    return status;
  }

  const auto local_cache_dir = paths.user_root / "cache" / "shaders" / "local";
  const auto plib_path = local_cache_dir / "d3d12_pso_cache.plib";
  const auto state_path = local_cache_dir / "precompile_state.ini";

  if (!std::filesystem::is_regular_file(plib_path, ec) || ec) {
    status.state = ShaderCacheState::kNeedsCompile;
    status.reason = "Shaders not yet compiled for this GPU";
    return status;
  }
  const uint64_t plib_size = std::filesystem::file_size(plib_path, ec);
  if (ec || plib_size == 0) {
    status.state = ShaderCacheState::kNeedsCompile;
    status.reason = "Shaders not yet compiled for this GPU";
    return status;
  }
  status.plib_size_bytes = plib_size;

  if (!std::filesystem::is_regular_file(state_path, ec) || ec) {
    status.state = ShaderCacheState::kNeedsCompile;
    status.reason = "Shaders not yet compiled for this GPU";
    return status;
  }

  const auto ini = ParseIniFlat(state_path);
  auto find_str = [&](const char* key) -> std::optional<std::string> {
    const auto it = ini.find(key);
    if (it == ini.end()) {
      return std::nullopt;
    }
    return it->second;
  };

  if (const auto v = find_str("compiled_shaders")) {
    if (const auto n = ParseU32Auto(*v)) {
      status.compiled_shaders = *n;
    }
  }
  if (const auto v = find_str("compiled_psos")) {
    if (const auto n = ParseU32Auto(*v)) {
      status.compiled_psos = *n;
    }
  }

  // 1. Metadata schema version check.
  {
    const auto ver_str = find_str("version");
    const auto ver = ver_str ? ParseInt(*ver_str) : std::nullopt;
    if (!ver || *ver != 1) {
      status.state = ShaderCacheState::kNeedsCompile;
      status.reason = "Shader cache metadata format updated";
      return status;
    }
  }

  // 2. GPU hardware + driver identity check.
  if (gpu.valid) {
    const auto vendor = find_str("vendor_id") ? ParseU32Auto(*find_str("vendor_id")) : std::nullopt;
    const auto device = find_str("device_id") ? ParseU32Auto(*find_str("device_id")) : std::nullopt;
    const auto subsys = find_str("subsys_id") ? ParseU32Auto(*find_str("subsys_id")) : std::nullopt;
    const auto rev = find_str("revision") ? ParseU32Auto(*find_str("revision")) : std::nullopt;

    if (!vendor || !device || !subsys || !rev ||
        *vendor != gpu.vendor_id || *device != gpu.device_id ||
        *subsys != gpu.subsys_id || *rev != gpu.revision) {
      status.state = ShaderCacheState::kNeedsCompile;
      status.reason = "GPU hardware changed";
      return status;
    }

    const auto driver = find_str("umd_driver_version")
                            ? ParseU64Auto(*find_str("umd_driver_version"))
                            : std::nullopt;
    if (!driver || *driver != gpu.umd_driver_version) {
      status.state = ShaderCacheState::kNeedsCompile;
      status.reason = "GPU driver updated";
      return status;
    }
  }

  // 3. Engine / pipeline storage version check.
  if (expected_pipeline_version.has_value()) {
    const auto stored_ver =
        find_str("pipeline_storage_version")
            ? ParseU32Auto(*find_str("pipeline_storage_version"))
            : std::nullopt;
    if (!stored_ver || *stored_ver != *expected_pipeline_version) {
      status.state = ShaderCacheState::kNeedsCompile;
      status.reason = "Engine build updated";
      return status;
    }
  }

  // 4. Graphics settings that affect D3D12 PSOs (must match SaveSettings in config_io.cpp).
  if (is_acvd) {
    const EffectiveResolution eff = ComputeEffectiveResolution(
        settings.resolution_scale, AaMode::kMsaaOriginal, AaMode::kSsaa150x,
        UpscalerBackend::kOff, UpscalerMode::kNativeRes);
    const auto sx = find_str("resolution_scale_x") ? ParseInt(*find_str("resolution_scale_x")) : std::nullopt;
    const auto sy = find_str("resolution_scale_y") ? ParseInt(*find_str("resolution_scale_y")) : std::nullopt;
    if (!sx || !sy || *sx != eff.x_num || *sy != eff.y_num) {
      status.state = ShaderCacheState::kNeedsCompile;
      status.reason = "Graphics settings changed";
      return status;
    }
  } else {
    const bool upscaler_active = (settings.upscaler_backend != UpscalerBackend::kOff);
    const EffectiveResolution eff = ComputeEffectiveResolution(
        settings.resolution_scale, settings.aa_mode, settings.ssaa_auto_resolved_step,
        settings.upscaler_backend, settings.upscaler_mode);
    const bool want_disable_msaa = upscaler_active || (settings.aa_mode != AaMode::kMsaaOriginal);

    const auto sx = find_str("resolution_scale_x") ? ParseInt(*find_str("resolution_scale_x")) : std::nullopt;
    const auto sy = find_str("resolution_scale_y") ? ParseInt(*find_str("resolution_scale_y")) : std::nullopt;
    const auto sxd = find_str("resolution_scale_x_denom") ? ParseInt(*find_str("resolution_scale_x_denom")) : std::nullopt;
    const auto syd = find_str("resolution_scale_y_denom") ? ParseInt(*find_str("resolution_scale_y_denom")) : std::nullopt;
    const auto msaa = find_str("disable_2x_msaa") ? ParseBool(*find_str("disable_2x_msaa")) : std::nullopt;

    if (!sx || !sy || !sxd || !syd || !msaa ||
        *sx != eff.x_num || *sy != eff.y_num ||
        *sxd != eff.x_denom || *syd != eff.y_denom ||
        *msaa != want_disable_msaa) {
      status.state = ShaderCacheState::kNeedsCompile;
      status.reason = "Graphics settings changed";
      return status;
    }
  }

  // 5. Game data archive hash check (AC:FA bind/boot_2nd.bnd or AC:VD bind/dvdbnd5_layer0.bhd).
  if (validation.kind == GameSourceKind::kExtractedFolder) {
    if (is_acvd) {
      if (const auto stored_bhd_hash = find_str("bhd_hash")) {
        std::filesystem::path bhd_path;
        const auto bind_dir = FindSubdirIgnoreCase(game_root_path, L"bind");
        if (!bind_dir.empty()) {
          bhd_path = FindFileIgnoreCase(bind_dir, L"dvdbnd5_layer0.bhd");
        }
        if (bhd_path.empty()) {
          bhd_path = FindFileIgnoreCase(game_root_path, L"dvdbnd5_layer0.bhd");
        }
        if (!bhd_path.empty()) {
          bool ok = false;
          const uint64_t computed_hash = ComputeFileFnv1a64(bhd_path, &ok);
          if (ok && !MatchesHashField(*stored_bhd_hash, computed_hash)) {
            status.state = ShaderCacheState::kNeedsCompile;
            status.reason = "Game shader archive changed";
            return status;
          }
        }
      }
    } else if (const auto stored_boot2nd_hash = find_str("boot2nd_hash")) {
      const auto bind_dir = FindSubdirIgnoreCase(game_root_path, L"bind");
      if (!bind_dir.empty()) {
        const auto boot2nd_path = FindFileIgnoreCase(bind_dir, L"boot_2nd.bnd");
        if (!boot2nd_path.empty()) {
          bool ok = false;
          const uint64_t computed_hash = ComputeFileFnv1a64(boot2nd_path, &ok);
          if (ok && !MatchesHashField(*stored_boot2nd_hash, computed_hash)) {
            status.state = ShaderCacheState::kNeedsCompile;
            status.reason = "Game shader archive changed";
            return status;
          }
        }
      }
    }
  }

  // 6. Optional PSO catalog hash check.
  if (!paths.catalog_xpso.empty() &&
      std::filesystem::is_regular_file(paths.catalog_xpso, ec) && !ec) {
    if (const auto stored_cat_hash = find_str("catalog_hash")) {
      bool ok = false;
      const uint64_t computed_hash = ComputeFileFnv1a64(paths.catalog_xpso, &ok);
      if (ok && !MatchesHashField(*stored_cat_hash, computed_hash)) {
        status.state = ShaderCacheState::kNeedsCompile;
        status.reason = "Shader catalog updated";
        return status;
      }
    }
  }

  status.state = ShaderCacheState::kCompiled;
  status.reason = "Shaders compiled and up to date";
  return status;
}

ShaderCacheStatus EvaluateShaderCacheStatus(const ResolvedPaths& paths,
                                            const LauncherSettings& settings,
                                            const GpuAdapterInfo& gpu) {
  std::error_code ec;
  std::optional<uint32_t> expected_ver;
  if (!paths.shader_compiler_exe.empty() &&
      std::filesystem::is_regular_file(paths.shader_compiler_exe, ec) && !ec) {
    expected_ver = QueryCompilerPipelineVersion(paths.shader_compiler_exe);
  }
  return EvaluateShaderCacheStatusWithVersion(paths, settings, gpu, expected_ver);
}

ShaderCompilerRunner::~ShaderCompilerRunner() {
  Cancel();
  if (worker_.joinable()) {
    worker_.join();
  }
}

bool ShaderCompilerRunner::Start(
    const ResolvedPaths& paths,
    const LauncherSettings& settings,
    bool force,
    std::function<void(const ShaderCompileProgress&)> on_progress,
    std::function<void(const ShaderCompileResult&)> on_complete,
    ShaderCompileMode mode) {
  bool expected = false;
  if (!running_.compare_exchange_strong(expected, true)) {
    return false;
  }

  if (worker_.joinable()) {
    worker_.join();
  }

  cancel_requested_.store(false);

  worker_ = std::thread([this, paths, settings, force, mode,
                         on_progress = std::move(on_progress),
                         on_complete = std::move(on_complete)]() {
    ShaderCompileResult result;

    const std::string compiler_name =
        (paths.game_id == GameId::kAcvd) ? "acvd_shader_compiler.exe" : "acfa_shader_compiler.exe";

    std::error_code ec;
    if (paths.shader_compiler_exe.empty() ||
        !std::filesystem::is_regular_file(paths.shader_compiler_exe, ec) || ec) {
      result.error = compiler_name + " was not found.";
      running_.store(false);
      if (on_complete) {
        on_complete(result);
      }
      return;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
      result.error = "Failed to create output pipe for shader compiler.";
      running_.store(false);
      if (on_complete) {
        on_complete(result);
      }
      return;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    PROCESS_INFORMATION pi{};
    const auto game_root_path = PathFromUtf8(settings.game_root);
    std::wstring cmdline = QuoteArg(paths.shader_compiler_exe.wstring());
    cmdline += L" --config_file=" + QuoteArg(paths.acfa_toml.wstring());
    cmdline += L" --game_data_root=" + QuoteArg(game_root_path.wstring());
    if (!paths.user_root.empty()) {
      cmdline += L" --user_root=" + QuoteArg(paths.user_root.wstring());
    }
    if (!paths.catalog_xpso.empty() &&
        std::filesystem::is_regular_file(paths.catalog_xpso, ec) && !ec) {
      cmdline += L" --catalog=" + QuoteArg(paths.catalog_xpso.wstring());
    }
    if (force) {
      cmdline += L" --force";
    }
    if (paths.game_id != GameId::kAcvd) {
      if (mode == ShaderCompileMode::kShadersAndPbr) {
        cmdline += L" --bake-pbr";
      } else if (mode == ShaderCompileMode::kBakePbrOnly) {
        cmdline += L" --bake-pbr-only";
      }
    }

    const std::wstring work_dir = paths.shader_compiler_exe.parent_path().wstring();
    const BOOL started = CreateProcessW(
        nullptr, cmdline.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi);

    CloseHandle(write_pipe);
    write_pipe = nullptr;

    if (!started) {
      CloseHandle(read_pipe);
      result.error = "Failed to launch " + compiler_name + " (error " +
                     std::to_string(GetLastError()) + ").";
      running_.store(false);
      if (on_complete) {
        on_complete(result);
      }
      return;
    }

    // Attach child to a KILL_ON_JOB_CLOSE Job Object so crashing/killing the launcher never
    // leaves an orphaned acfa_shader_compiler.exe holding d3d12_pso_cache.plib open.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
      jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
      AssignProcessToJobObject(job, pi.hProcess);
    }

    {
      std::lock_guard<std::mutex> lock(process_mutex_);
      process_handle_ = pi.hProcess;
      if (cancel_requested_.load()) {
        TerminateProcess(pi.hProcess, 1);
      }
    }

    std::string current_stage = "Initializing shader compiler...";
    std::string last_error;
    std::string last_non_empty_line;
    bool saw_done = false;
    ShaderCompileResult parsed_done;

    auto handle_line = [&](const std::string& raw_line) {
      const std::string line = Trim(raw_line);
      if (line.empty()) {
        return;
      }
      last_non_empty_line = line;

      const ParsedCompilerEvent ev = ParseCompilerLine(line);
      switch (ev.kind) {
        case CompilerEventKind::kStage:
          current_stage = ev.stage;
          if (on_progress) {
            on_progress({current_stage, 0, 0, {}});
          }
          break;
        case CompilerEventKind::kProgress:
          if (on_progress) {
            on_progress({current_stage, ev.done, ev.total, ev.detail});
          }
          break;
        case CompilerEventKind::kDone:
          saw_done = true;
          parsed_done = ev.done_result;
          break;
        case CompilerEventKind::kError:
          last_error = ev.error_message;
          break;
        case CompilerEventKind::kIgnore:
          break;
      }
    };

    std::array<char, 4096> chunk{};
    std::string pending;
    DWORD bytes_read = 0;
    while (ReadFile(read_pipe, chunk.data(), static_cast<DWORD>(chunk.size()),
                    &bytes_read, nullptr) &&
           bytes_read > 0) {
      pending.append(chunk.data(), bytes_read);
      std::size_t pos = 0;
      while (pos < pending.size()) {
        const std::size_t br = pending.find_first_of("\r\n", pos);
        if (br == std::string::npos) {
          break;
        }
        handle_line(pending.substr(pos, br - pos));
        pos = br + 1;
      }
      if (pos > 0) {
        pending.erase(0, pos);
      }
    }
    if (!pending.empty()) {
      handle_line(pending);
    }

    CloseHandle(read_pipe);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);

    {
      std::lock_guard<std::mutex> lock(process_mutex_);
      process_handle_ = nullptr;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (job) {
      CloseHandle(job);
    }

    if (cancel_requested_.load()) {
      result.ok = false;
      result.cancelled = true;
      result.error = "Shader compilation cancelled.";
    } else if (exit_code == 0 && saw_done) {
      result = parsed_done;
      result.ok = true;
      result.cancelled = false;
    } else if (!last_error.empty()) {
      result.ok = false;
      result.error = last_error;
    } else if (exit_code == 0) {
      result.ok = false;
      result.error = "Shader compiler exited without reporting completion.";
    } else {
      result.ok = false;
      result.error = "Shader compilation failed (exit code " +
                     std::to_string(exit_code) + ")";
      if (!last_non_empty_line.empty()) {
        result.error += ": " + last_non_empty_line;
      }
    }

    running_.store(false);
    if (on_complete) {
      on_complete(result);
    }
  });

  return true;
}

void ShaderCompilerRunner::Cancel() {
  cancel_requested_.store(true);
  std::lock_guard<std::mutex> lock(process_mutex_);
  if (process_handle_ != nullptr) {
    TerminateProcess(static_cast<HANDLE>(process_handle_), 1);
  }
}

void ShaderCompilerRunner::StopAndJoin() {
  Cancel();
  if (worker_.joinable()) {
    worker_.join();
  }
}

}  // namespace acfa_launcher
