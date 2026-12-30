#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace rex::gpu {
struct AcfaFoundationBridge;
}

namespace acfa {

struct CustomPointLight {
  std::string name = "Pointlight";
  float pos[3] = {0.0f, 0.0f, 0.0f};
  float color[3] = {1.0f, 0.88f, 0.75f};
  float intensity = 3.5f;
  float radius = 35.0f;
  float falloff_exp = 1.0f;
  float volfog_amount = 0.80f;
  bool enabled = true;
  // Local DXR 1.1 shadows (per-light toggle & controls)
  bool cast_shadows = false;
  float shadow_source_radius = 0.35f;  // Soft area-light radius (meters, 0.02..4.0)
  float shadow_bias = 0.15f;           // Origin normal bias (meters, 0.01..1.5)
  float shadow_darkness = 1.0f;        // 0.0..1.0 shadow opacity
  float shadow_max_dist = 0.0f;        // 0.0 = full light radius, else meters
  // Animation (0=Steady, 1=Slow Pulse, 2=Fast Pulse, 3=Flicker)
  uint32_t anim_mode = 0u;
  float anim_speed = 1.0f;             // Frequency / rate (0.05..15.0)
  float anim_depth = 0.70f;            // Modulation depth (0.0..1.0)
  float anim_roughness = 0.50f;        // Pulse shape (sine->beacon) or Flicker chaos (0.0..1.0)
  float anim_phase = 0.0f;             // Phase / random seed offset (0.0..1.0)
  // Native scene pointlight override (suppresses original native PS slot & replaces with this light)
  bool overrides_native = false;
  float native_origin[3] = {0.0f, 0.0f, 0.0f};
};

class AcfaPointLightManager {
 public:
  static AcfaPointLightManager& Get();

  std::filesystem::path GetPointLightsRootDir() const;
  std::filesystem::path GetMapLightsPath(std::string_view map_id) const;

  // Called whenever the live mission/map changes (or on startup).
  // Loads config/pointlights/<map_id>.ini (or "garage" when outside a mission) and publishes to GPU.
  void OnActiveMapChanged(std::string_view map_id, std::string_view map_name,
                          rex::gpu::AcfaFoundationBridge* bridge);

  // Reloads the current map's saved pointlights from disk.
  bool ReloadActiveMap(rex::gpu::AcfaFoundationBridge* bridge,
                       std::filesystem::path* out_path = nullptr);

  // Saves the current map's pointlights to config/pointlights/<map_id>.ini.
  bool SaveActiveMap(std::filesystem::path* out_path = nullptr);

  // Publishes current active lights into AcfaFoundationBridge's lock-free seqlock snapshot.
  void PublishToBridge(rex::gpu::AcfaFoundationBridge* bridge);

  std::string GetActiveMapId() const;
  std::string GetActiveMapName() const;
  bool IsDirty() const;
  size_t GetLightCount() const;
  std::vector<CustomPointLight> GetLightsCopy() const;

  size_t AddLight(const CustomPointLight& light, rex::gpu::AcfaFoundationBridge* bridge);
  bool UpdateLight(size_t index, const CustomPointLight& light,
                   rex::gpu::AcfaFoundationBridge* bridge);
  bool RemoveLight(size_t index, rex::gpu::AcfaFoundationBridge* bridge);
  size_t DuplicateLight(size_t index, rex::gpu::AcfaFoundationBridge* bridge);
  void ClearLights(rex::gpu::AcfaFoundationBridge* bridge);

 private:
  AcfaPointLightManager() = default;

  bool LoadFromPathLocked(const std::filesystem::path& path);
  void PublishLocked(rex::gpu::AcfaFoundationBridge* bridge);

  mutable std::mutex mtx_;
  std::string active_map_id_ = "garage";
  std::string active_map_name_ = "Garage / Menu";
  std::vector<CustomPointLight> lights_;
  bool dirty_ = false;
  bool initialized_ = false;
};

}  // namespace acfa
