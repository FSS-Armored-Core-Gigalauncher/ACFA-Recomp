#pragma once

#include <cstdint>
#include <string>

#include "config_io.h"

namespace acfa_launcher {

struct GpuAdapterInfo {
  std::string name;
  uint64_t dedicated_vram_mb = 0;
  uint32_t vendor_id = 0;
  uint32_t device_id = 0;
  uint32_t subsys_id = 0;
  uint32_t revision = 0;
  uint64_t umd_driver_version = 0;
  std::string driver_version_str;
  bool dxr_inline_supported = false;
  bool valid = false;

  bool IsNvidia() const { return valid && vendor_id == 0x10DEu; }
  bool IsAmd() const { return valid && vendor_id == 0x1002u; }
  bool IsIntel() const { return valid && vendor_id == 0x8086u; }
};

std::string FormatDriverVersion(uint64_t umd_driver_version);
GpuAdapterInfo ProbePrimaryGpu();

AaMode RecommendAutoSsaaStep(ResolutionScale base_res,
                             uint64_t dedicated_vram_mb,
                             int calibrated_step = 0);

}  // namespace acfa_launcher
