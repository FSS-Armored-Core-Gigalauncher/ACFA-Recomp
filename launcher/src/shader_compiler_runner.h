#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

#include "config_io.h"
#include "gpu_probe.h"
#include "paths.h"

namespace acfa_launcher {

enum class ShaderCacheState {
  kCompiled,
  kNeedsCompile,
  kMissingCompiler,
  kMissingGameData,
};

struct ShaderCacheStatus {
  ShaderCacheState state = ShaderCacheState::kNeedsCompile;
  std::string reason;
  uint32_t compiled_shaders = 0;
  uint32_t compiled_psos = 0;
  uint64_t plib_size_bytes = 0;
  std::string gpu_summary;
};

struct ShaderCompileProgress {
  std::string stage;
  uint32_t done = 0;
  uint32_t total = 0;
  std::string detail;
};

struct ShaderCompileResult {
  bool ok = false;
  bool cancelled = false;
  uint32_t shaders = 0;
  uint32_t psos = 0;
  uint32_t hits = 0;
  uint32_t compiled = 0;
  double plib_mb = 0.0;
  uint64_t elapsed_ms = 0;
  uint32_t pbr_normals = 0;
  uint32_t pbr_specs = 0;
  std::string error;
};

enum class ShaderCompileMode {
  kShadersOnly = 0,
  kShadersAndPbr = 1,
  kBakePbrOnly = 2,
};

enum class CompilerEventKind {
  kIgnore,
  kStage,
  kProgress,
  kDone,
  kError,
};

struct ParsedCompilerEvent {
  CompilerEventKind kind = CompilerEventKind::kIgnore;
  std::string stage;
  uint32_t done = 0;
  uint32_t total = 0;
  std::string detail;
  ShaderCompileResult done_result;
  std::string error_message;
};

// Pure helpers (unit-tested without spawning processes).
ParsedCompilerEvent ParseCompilerLine(std::string_view line);
std::optional<uint32_t> ParsePipelineVersionOutput(std::string_view output);
uint64_t ComputeFileFnv1a64(const std::filesystem::path& path,
                            bool* out_ok = nullptr);

// Queries `acfa_shader_compiler.exe --version` and caches the parsed hex version.
std::optional<uint32_t> QueryCompilerPipelineVersion(
    const std::filesystem::path& shader_compiler_exe);

// Evaluates whether the D3D12 PSO library cache is compiled and up to date
// for the current GPU, driver, engine build, graphics settings, and game data.
ShaderCacheStatus EvaluateShaderCacheStatus(const ResolvedPaths& paths,
                                            const LauncherSettings& settings,
                                            const GpuAdapterInfo& gpu);

// Testable overload allowing an explicit pipeline_storage_version instead of
// spawning `acfa_shader_compiler.exe --version`.
ShaderCacheStatus EvaluateShaderCacheStatusWithVersion(
    const ResolvedPaths& paths,
    const LauncherSettings& settings,
    const GpuAdapterInfo& gpu,
    std::optional<uint32_t> expected_pipeline_version);

class ShaderCompilerRunner {
 public:
  ShaderCompilerRunner() = default;
  ~ShaderCompilerRunner();

  ShaderCompilerRunner(const ShaderCompilerRunner&) = delete;
  ShaderCompilerRunner& operator=(const ShaderCompilerRunner&) = delete;

  bool IsRunning() const { return running_.load(); }

  bool Start(const ResolvedPaths& paths,
             const LauncherSettings& settings,
             bool force,
             std::function<void(const ShaderCompileProgress&)> on_progress,
             std::function<void(const ShaderCompileResult&)> on_complete,
             ShaderCompileMode mode = ShaderCompileMode::kShadersOnly);

  void Cancel();
  void StopAndJoin();

 private:
  std::atomic<bool> running_{false};
  std::atomic<bool> cancel_requested_{false};
  std::thread worker_;
  std::mutex process_mutex_;
  void* process_handle_ = nullptr;
};

}  // namespace acfa_launcher
