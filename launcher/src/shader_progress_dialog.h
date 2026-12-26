#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include "config_io.h"
#include "gpu_probe.h"
#include "paths.h"
#include "shader_compiler_runner.h"

namespace acfa_launcher {

struct ShaderProgressDialogResult {
  bool compiled_ok = false;
  bool cancelled = false;
  ShaderCompileResult compile_result;
};

class ShaderProgressDialog {
 public:
  // Displays a modal Armored Core industrial dark-gunmetal & amber progress
  // popup centered over `parent`, drives ShaderCompilerRunner, and returns the outcome.
  static ShaderProgressDialogResult Run(HWND parent,
                                        HINSTANCE instance,
                                        UINT dpi,
                                        const ResolvedPaths& paths,
                                        const LauncherSettings& settings,
                                        const GpuAdapterInfo& gpu,
                                        bool force);
};

}  // namespace acfa_launcher
