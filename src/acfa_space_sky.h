#pragma once

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

#include <rex/gpu/acfa_foundation_bridge.h>

namespace acfa {

class AcfaSpaceSkyManager {
 public:
  static AcfaSpaceSkyManager& Get();

  ~AcfaSpaceSkyManager();

  // Lazily starts async asset loading & GPU upload when bridge->space_sky_enabled != 0.
  // Safe to call every frame or from preset/UI/IPC hooks (zero-cost atomic fast path).
  void EnsureLoaded(rex::gpu::AcfaFoundationBridge* bridge);

  // Forces a clean reload of config/space_sky assets (BSC5 + ESO Milky Way + DSO catalog).
  void ReloadAssets(rex::gpu::AcfaFoundationBridge* bridge);

  std::filesystem::path GetSpaceSkyDir() const;
  std::string GetStatusText() const;
  bool IsLoading() const noexcept { return loading_.load(std::memory_order_acquire); }
  bool IsLoaded() const noexcept { return loaded_.load(std::memory_order_acquire); }

 private:
  AcfaSpaceSkyManager() = default;
  void StartLoadAsync(bool force_clear);
  void LoadWorker(bool force_clear);

  mutable std::mutex mtx_;
  std::thread worker_;
  std::atomic<bool> loading_{false};
  std::atomic<bool> loaded_{false};
  std::atomic<bool> attempted_{false};
  std::string status_text_ = "Idle (lazy-loaded on enable)";
};

}  // namespace acfa
