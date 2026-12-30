#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include <rex/gpu/acfa_foundation_bridge.h>

namespace acfa {

struct SavedCubemapEntry {
  std::string name;
  std::string map_id;
  std::string map_name;
  int64_t created_utc = 0;
  std::string file_rel_path;
  float probe_pos[3] = {0.0f, 0.0f, 0.0f};
  float box_center[3] = {0.0f, 0.0f, 0.0f};
  float box_extents[3] = {120.0f, 60.0f, 120.0f};
  float box_yaw_deg = 0.0f;
  float edge_fade = 15.0f;
};

class AcfaCubemapManager {
 public:
  static AcfaCubemapManager& Get();

  std::filesystem::path GetCubemapsDir() const;
  std::filesystem::path GetCatalogIniPath() const;

  void EnsureLoaded(rex::gpu::AcfaFoundationBridge* bridge);
  bool ReloadCatalog(rex::gpu::AcfaFoundationBridge* bridge);

  // Returns all saved cubemaps ordered by recency (newest first).
  std::vector<SavedCubemapEntry> GetAllSortedByRecency() const;
  bool FindByName(const std::string& name, SavedCubemapEntry& out) const;
  size_t GetCount() const;

  // Starts an isolated 6-face native HDR GPU cubemap capture at world position `pos`.
  // Returns the capture request sequence number (> 0 on success).
  uint64_t StartCaptureAt(const float pos[3], rex::gpu::AcfaFoundationBridge* bridge);

  // Polls whether capture `req_seq` has completed GPU readback.
  bool IsCaptureFinished(uint64_t req_seq, rex::gpu::AcfaFoundationBridge* bridge,
                         bool& out_failed) const;

  // Saves the completed GPU readback capture under `name`, writes `.acfacube` + `cubemaps.ini`,
  // and immediately uploads it into the resident GPU TextureCubeArray.
  bool SaveCapturedCubemap(uint64_t done_seq, const std::string& name, const std::string& map_id,
                           const std::string& map_name, const float probe_pos[3],
                           const float box_center[3], const float box_extents[3],
                           float box_yaw_deg, float edge_fade,
                           rex::gpu::AcfaFoundationBridge* bridge,
                           std::string* out_error = nullptr);

  // Updates parallax box parameters live for an existing cubemap and saves catalog.
  bool UpdateEntryParallax(const std::string& name, const float box_center[3],
                           const float box_extents[3], float box_yaw_deg, float edge_fade,
                           rex::gpu::AcfaFoundationBridge* bridge);

  // Deletes a saved cubemap from disk and clears any resident GPU slot.
  bool DeleteEntry(const std::string& name, rex::gpu::AcfaFoundationBridge* bridge);

  // Resolves a cubemap by name to its 1-based resident GPU slot (1..16), loading from disk
  // and uploading to GPU on demand. Returns 0 if not found or load failed.
  uint8_t ResolveOrLoadSlot(const std::string& name, rex::gpu::AcfaFoundationBridge* bridge);

  // Publishes current resident probe descriptors (box bounds, yaw, probe_pos) to GPU bridge.
  void PublishProbesToBridge(rex::gpu::AcfaFoundationBridge* bridge);

 private:
  AcfaCubemapManager() = default;

  struct ResidentSlot {
    std::string name;
    uint64_t last_used = 0;
    bool active = false;
  };

  bool LoadCatalogLocked();
  bool SaveCatalogLocked() const;
  uint8_t UploadPixelsLocked(const SavedCubemapEntry& entry, const std::vector<uint32_t>& pixels,
                             rex::gpu::AcfaFoundationBridge* bridge);
  void PublishProbesLocked(rex::gpu::AcfaFoundationBridge* bridge);

  mutable std::mutex mtx_;
  std::vector<SavedCubemapEntry> entries_;
  ResidentSlot slots_[rex::gpu::AcfaCubemapProbeSnapshot::kMaxProbes]{};
  uint64_t lru_clock_ = 0;
  bool loaded_ = false;
};

}  // namespace acfa
