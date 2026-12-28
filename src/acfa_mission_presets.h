#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace rex::gpu {
struct AcfaFoundationBridge;
}

namespace acfa {

enum class MissionCategory : uint8_t {
  kStory = 0,
  kArenaOrVs = 1,
  kTestOrTutorial = 2,
};

struct AcfaMapInfo {
  const char* map_id;    // Stable snake_case preset key (e.g. "line_ark")
  const char* map_name;  // Human-readable map name (e.g. "Line Ark")
};

struct AcfaMissionInfo {
  const char* mission_id;    // Exact AC:FA stage code (e.g. "m160")
  const char* mission_name;  // Official English mission/stage name
  const char* map_id;        // Shared physical map key (matches AcfaMapInfo::map_id)
  const char* map_name;      // Human-readable map name
  uint8_t chapter;           // Story chapter (1..4) or 0 for Arena/VS/Test
  MissionCategory category;
};

enum class PresetLoadTier : uint8_t {
  kGlobalDefault = 0,
  kMapDefault = 1,
  kMissionCustom = 2,
};

struct LiveMissionSnapshot {
  bool in_mission = false;
  uint64_t change_seq = 0;
  std::string mission_id;
  std::string mission_name;
  std::string map_id;
  std::string map_name;
  PresetLoadTier loaded_tier = PresetLoadTier::kGlobalDefault;
  std::string loaded_file_label;  // e.g. "acfa_f6_settings.ini", "maps/line_ark.ini", "missions/m160.ini"
};

// Complete AC:FA mission & map catalogs (extracted directly from boot.bnd MissionInfo/BattleMapInfo & MSB refs).
std::span<const AcfaMissionInfo> GetAllMissions();
std::span<const AcfaMapInfo> GetAllMaps();
const AcfaMissionInfo* FindMissionById(std::string_view mission_id);
const AcfaMapInfo* FindMapById(std::string_view map_id);

// Preset file path helpers (rooted next to acfa_f6_settings.ini).
std::filesystem::path GetPresetsRootDir();
std::filesystem::path GetMissionPresetPath(std::string_view mission_id);
std::filesystem::path GetMapPresetPath(std::string_view map_id);
bool HasMissionPresetFile(std::string_view mission_id);
bool HasMapPresetFile(std::string_view map_id);

// Callback type invoked by the mission detector whenever the active mission/map changes
// (implemented by acfa_debug_ui.cpp to run the 3-tier Global -> Map -> Mission visual load).
using ApplyVisualPresetCallback = PresetLoadTier (*)(std::string_view mission_id,
                                                     std::string_view map_id,
                                                     std::string* out_loaded_label);

void RegisterVisualPresetApplier(ApplyVisualPresetCallback cb);

// Lifecycle hooks:
// 1. Called from FileSystem::OpenFrom observer on every guest file open.
void OnGuestFileOpened(std::string_view canonical_path);
// 2. Called from SyncSceneInstancesAndSun / scene teardown with live static scene object count.
void OnSceneObjectCountSampled(uint32_t active_scene_obj_count);
// 3. Re-applies the 3-tier preset for the currently detected live mission/map (e.g. after Clear or Follow Live).
LiveMissionSnapshot ReapplyLiveMissionPreset();
// 4. Notifies the live state tracker when the user saves/deletes a preset from the F6 menu.
void NotifyPresetFilesChanged(std::string_view saved_mission_id, std::string_view saved_map_id,
                              PresetLoadTier tier, std::string_view file_label);

// Thread-safe live state snapshot for F6 UI and Workbench IPC.
LiveMissionSnapshot GetLiveMissionSnapshot();

// Install/shutdown the VFS observer & exit timer (called during startup/shutdown in main.cpp).
void InstallMissionFileObserver();
void ShutdownMissionPresets();

}  // namespace acfa
