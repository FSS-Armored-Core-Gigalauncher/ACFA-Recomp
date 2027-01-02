#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

#include "acfa_mission_presets.h"

namespace acfa::music {

enum class WaveBankId : uint8_t {
  kBgm = 0,       // sound/bgm.xwb (29 waves)
  kBgmTitle = 1,  // sound/bgm_title.xwb (1 wave)
};

struct OstTrackInfo {
  const char* id;            // Stable INI key (e.g. "103", "111", "964", "title")
  const char* title;         // Official AC:FA OST title
  const char* primary_cue;   // Native XSB cue name
  WaveBankId bank;           // Which XWB contains this wave
  uint32_t wave_index;       // 0-based wave entry index inside the XWB
  uint16_t duration_sec;     // Approximate loop duration in seconds
  bool is_mission_track;     // True for Combat/Mission/Arena tracks (default random pool)
};

struct MusicPresetConfig {
  bool enabled = false;
  bool manual_select = false;
  std::string manual_track_id = "111";  // Default dropdown selection: Remember
  bool include_menu_in_random = false;
};

enum class PlaybackState : uint8_t {
  kIdle = 0,
  kWaitingForMission = 1,
  kYieldingToGameBgm = 2,
  kPlayingCustom = 3,
  kFadingOutForGameBgm = 4,
  kFadingOutStop = 5,
};

struct MusicStatusSnapshot {
  bool initialized = false;
  bool wavebanks_ready = false;
  bool in_mission = false;
  bool scene_active = false;
  std::string mission_id;
  std::string mission_name;
  std::string map_id;
  std::string map_name;

  // Active live settings for the current context
  MusicPresetConfig active_config{};
  PresetLoadTier loaded_tier = PresetLoadTier::kGlobalDefault;
  std::string loaded_file_label = "acfa_music.ini";
  float custom_volume = 1.0f;

  // Live playback / yield diagnostics
  PlaybackState state = PlaybackState::kIdle;
  bool game_bgm_active = false;
  std::string game_bgm_cue;
  std::string game_bgm_title;
  uint32_t game_bgm_volume_pct = 100u;

  std::string current_track_id;
  std::string current_track_title;
  uint16_t current_track_duration_sec = 0u;
  float current_gain = 0.0f;
};

// Complete 30-track AC:FA OST catalog (29 bgm.xwb + 1 bgm_title.xwb).
std::span<const OstTrackInfo> GetAllOstTracks();
const OstTrackInfo* FindOstTrackById(std::string_view id);
std::string FormatGameCueDisplayName(std::string_view cue_name);

// Lifecycle (called from main.cpp).
void Initialize(const std::filesystem::path& game_data_root);
void Shutdown();

// Live runtime controls (called from F6 Music tab UI).
void SetLiveEnabled(bool enabled);
void SetLiveManualSelect(bool manual_select);
void SetLiveManualTrack(std::string_view track_id);
void SetLiveIncludeMenuInRandom(bool include_menu);
void SetCustomVolume(float volume);  // 0.0 .. 1.5 (persisted in Global acfa_music.ini)
void RerollRandomTrack();

// 3-tier music preset persistence (strictly separate from visual presets).
// Files:
//   Global:  <config_root>/acfa_music.ini
//   Map:     <config_root>/presets/music/maps/<map_id>.ini
//   Mission: <config_root>/presets/music/missions/<mission_id>.ini
std::filesystem::path GetGlobalMusicConfigPath();
std::filesystem::path GetMapMusicPresetPath(std::string_view map_id);
std::filesystem::path GetMissionMusicPresetPath(std::string_view mission_id);
bool HasMapMusicPreset(std::string_view map_id);
bool HasMissionMusicPreset(std::string_view mission_id);

bool LoadMusicPresetFor(std::string_view mission_id, std::string_view map_id,
                        MusicPresetConfig* out_cfg, PresetLoadTier* out_tier = nullptr,
                        std::string* out_label = nullptr);
bool SaveGlobalMusicPreset(const MusicPresetConfig& cfg, float volume,
                           std::filesystem::path* out_path = nullptr);
bool SaveMapMusicPreset(std::string_view map_id, const MusicPresetConfig& cfg,
                        std::filesystem::path* out_path = nullptr);
bool SaveMissionMusicPreset(std::string_view mission_id, const MusicPresetConfig& cfg,
                            std::filesystem::path* out_path = nullptr);
bool ClearMapMusicPreset(std::string_view map_id);
bool ClearMissionMusicPreset(std::string_view mission_id);

// Re-evaluates the 3-tier music preset for the current live mission (e.g. after Save/Clear).
void ReloadActiveMissionPreset();

// Thread-safe status snapshot for the F6 Music tab.
MusicStatusSnapshot GetStatusSnapshot();

// Mission lifecycle hooks (called from acfa_mission_presets.cpp).
void OnMissionEventOpened(std::string_view mission_id, std::string_view mission_name,
                          std::string_view map_id, std::string_view map_name);
void OnMissionExited();
void OnSceneObjectCount(uint32_t active_scene_obj_count);

// Native AppSoundSystem hooks (called from acfa_hooks.cpp on guest main thread).
void OnGameBgmPlayAttempt(bool started_playing, std::string_view cue_name, uint32_t bgm_vol_0_100);
void OnGameBgmStopped(uint32_t bgm_vol_0_100);
void OnGameBgmVolumeChanged(uint32_t bgm_vol_0_100);
void OnGameSoundTick(bool game_cue_playing, std::string_view cue_name, uint32_t bgm_state,
                     uint32_t bgm_vol_0_100);

}  // namespace acfa::music
