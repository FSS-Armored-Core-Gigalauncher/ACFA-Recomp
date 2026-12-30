#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <rex/gpu/acfa_foundation_bridge.h>

namespace acfa {

struct SavedMaterialEntry {
  std::string label;
  std::string map_hint;
  std::string cubemap_name;
  uint16_t tf0_w = 0;
  uint16_t tf0_h = 0;
  uint64_t last_ps_hash = 0;
  rex::gpu::AcfaMaterialOverrideEntry entry{};
};

class AcfaMaterialStudioManager {
 public:
  static AcfaMaterialStudioManager& Get();

  std::filesystem::path GetMaterialsIniPath() const;

  void EnsureLoaded(rex::gpu::AcfaFoundationBridge* bridge);
  bool ReloadFromDisk(rex::gpu::AcfaFoundationBridge* bridge,
                      std::filesystem::path* out_path = nullptr);
  bool SaveToDisk(std::filesystem::path* out_path = nullptr);
  void PublishToBridge(rex::gpu::AcfaFoundationBridge* bridge);

  bool IsDirty() const;
  size_t GetCount() const;
  std::vector<SavedMaterialEntry> GetEntriesCopy() const;

  // Finds an existing entry matching (tf0_base_hash, ps_hash_filter) or falls back to
  // wildcard (tf0_base_hash, 0). Returns true if found.
  bool FindEntry(uint64_t tf0_base_hash, uint64_t ps_hash, SavedMaterialEntry& out) const;

  // Inserts or updates an entry keyed by (entry.tf0_base_hash, entry.ps_hash_filter) and publishes live.
  void UpsertEntry(const SavedMaterialEntry& item, rex::gpu::AcfaFoundationBridge* bridge);

  // Removes an entry keyed by (tf0_base_hash, ps_hash_filter) and publishes live.
  bool RemoveEntry(uint64_t tf0_base_hash, uint64_t ps_hash_filter,
                   rex::gpu::AcfaFoundationBridge* bridge);

  // Triggers GPU V1 + DirectML ONNX V2 regeneration for a single tf0_base_hash.
  uint64_t RequestRegenerateNeuralNormal(uint64_t tf0_base_hash,
                                         rex::gpu::AcfaFoundationBridge* bridge);
  uint64_t RequestRegenerateNeuralSpec(uint64_t tf0_base_hash,
                                       rex::gpu::AcfaFoundationBridge* bridge);

 private:
  AcfaMaterialStudioManager() = default;

  bool LoadFromPathLocked(const std::filesystem::path& path);
  void PublishLocked(rex::gpu::AcfaFoundationBridge* bridge);

  mutable std::mutex mtx_;
  std::vector<SavedMaterialEntry> entries_;
  bool loaded_ = false;
  bool dirty_ = false;
};

}  // namespace acfa
