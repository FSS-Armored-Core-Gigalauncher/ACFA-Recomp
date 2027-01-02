#include "acfa_mission_presets.h"
#include "acfa_music.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <mutex>

#include <rex/filesystem/file_system.h>
#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace acfa {
namespace {

// Verified directly from AC:FA boot.bnd (MissionInfo.bin, ArenaMapInfo.bin, BattleMapInfo.bin,
// MissionCreateParam.bin) + all 94 event BND MSB map-model references.
constexpr std::array<AcfaMapInfo, 35> kMaps = {{
    {"line_ark", "Line Ark"},
    {"mimir", "Naval Port of Mimir"},
    {"arteria_carpals", "Arteria Carpals"},
    {"arteria_cranium", "Arteria Cranium"},
    {"arteria_ulna", "Arteria Ulna"},
    {"b7", "Deep Mining Facility B7"},
    {"megalis", "Megalis"},
    {"ehrenberg", "Anti-Satellite Cannon Ehrenberg"},
    {"cradles", "Cradles"},
    {"shanghai", "Former Chinese Shanghai"},
    {"pa_n51", "PA-N51"},
    {"richland", "Richland Agricultural Plant"},
    {"sphere", "Kojima Energy Facility: Sphere"},
    {"northwest_sea", "Northwest Sea"},
    {"old_peace_city", "Old Peace City"},
    {"motherwill", "Spirit of Motherwill"},
    {"great_wall", "Lowland Desert / Great Wall"},
    {"big_box", "Big Box"},
    {"kitasaki", "Kitasaki Junction"},
    {"loro_desert", "Loro Desert"},
    {"cabracan", "Former Colony Sing"},
    {"red_valley", "Red Valley"},
    {"gear_tunnel", "Gear Tunnel"},
    {"eclipse_sea", "Unidentified AF Sea"},
    {"old_clark", "Old Clark Area"},
    {"answerer_sea", "AF Answerer Sea"},
    {"huge_fault", "Huge Fault"},
    {"mega_float", "Mega Float"},
    {"normal_factory", "Normal Factory"},
    {"parabolic_grove", "Parabolic Grove"},
    {"underground", "Underground"},
    {"virtual_space_a", "Virtual Space A"},
    {"virtual_space_b", "Virtual Space B"},
    {"ac_test_range", "AC Test Range"},
    {"test_room", "Test Room"},
}};

constexpr std::array<AcfaMissionInfo, 66> kMissions = {{
    // ==================== 42 STORY MISSIONS (MissionInfo.bin order) ====================
    {"m010", "Attack on Line Ark", "line_ark", "Line Ark", 1, MissionCategory::kStory},
    {"m040", "Attack on Naval Port of Mimir", "mimir", "Naval Port of Mimir", 1, MissionCategory::kStory},
    {"m280", "Ambush Sphere Invasion Forces", "sphere", "Kojima Energy Facility: Sphere", 1, MissionCategory::kStory},
    {"m530", "Attack on Richland", "richland", "Richland Agricultural Plant", 1, MissionCategory::kStory},
    {"m070", "Defeat AF Giga Base", "northwest_sea", "Northwest Sea", 1, MissionCategory::kStory},
    {"m130", "Support the Red Beret Assault", "red_valley", "Red Valley", 1, MissionCategory::kStory},
    {"m170", "Defeat Wonderful Body", "old_peace_city", "Old Peace City", 1, MissionCategory::kStory},
    {"m060", "Attack on B7", "b7", "Deep Mining Facility B7", 1, MissionCategory::kStory},
    {"m220", "Clear Former Chinese Shanghai", "shanghai", "Former Chinese Shanghai", 1, MissionCategory::kStory},
    {"m570", "Take Back Cradle 21", "cradles", "Cradles", 1, MissionCategory::kStory},
    {"m080", "Defeat AF Cabracan", "cabracan", "Former Colony Sing", 1, MissionCategory::kStory},
    {"m410", "Defeat The Spirit of Motherwill", "motherwill", "Spirit of Motherwill", 1, MissionCategory::kStory},
    {"m100", "Rescue the GA Transport Unit", "loro_desert", "Loro Desert", 2, MissionCategory::kStory},
    {"m350", "Attack on PA-N51", "pa_n51", "PA-N51", 2, MissionCategory::kStory},
    {"m090", "Defeat AF Stigro", "shanghai", "Former Chinese Shanghai", 2, MissionCategory::kStory},
    {"m270", "Eliminate Procyon", "gear_tunnel", "Gear Tunnel", 2, MissionCategory::kStory},
    {"m310", "Escape from Naval Port of Mimir", "mimir", "Naval Port of Mimir", 2, MissionCategory::kStory},
    {"m230", "Defeat Unknown NEXT + No Count", "kitasaki", "Kitasaki Junction", 2, MissionCategory::kStory},
    {"m020", "Defeat Unknown NEXT", "richland", "Richland Agricultural Plant", 2, MissionCategory::kStory},
    {"m360", "Defeat AF Great Wall", "great_wall", "Lowland Desert / Great Wall", 2, MissionCategory::kStory},
    {"m340", "Defend Megalis", "megalis", "Megalis", 2, MissionCategory::kStory},
    {"m160", "Defeat White Glint", "line_ark", "Line Ark", 2, MissionCategory::kStory},
    {"m560", "Defend Line Ark", "line_ark", "Line Ark", 2, MissionCategory::kStory},
    {"m050", "Defeat Red Rum and Starka", "pa_n51", "PA-N51", 3, MissionCategory::kStory},
    {"m400", "Defeat Unidentified AF", "eclipse_sea", "Unidentified AF Sea", 3, MissionCategory::kStory},
    {"m240", "Defeat the 8th Fleet", "northwest_sea", "Northwest Sea", 3, MissionCategory::kStory},
    {"m190", "Destroy B7", "b7", "Deep Mining Facility B7", 3, MissionCategory::kStory},
    {"m390", "Defeat Silent Avalanche", "sphere", "Kojima Energy Facility: Sphere", 3, MissionCategory::kStory},
    {"m520", "Destroy Megalis", "megalis", "Megalis", 3, MissionCategory::kStory},
    {"m460", "Destroy Arteria Ulna", "arteria_ulna", "Arteria Ulna", 3, MissionCategory::kStory},
    {"m260", "Defend Arteria Carpals", "arteria_carpals", "Arteria Carpals", 3, MissionCategory::kStory},
    {"m250", "Attack on Arteria Carpals", "arteria_carpals", "Arteria Carpals", 3, MissionCategory::kStory},
    {"m380", "Defend Cradle 03", "cradles", "Cradles", 4, MissionCategory::kStory},
    {"m480", "Defeat ORCA's Special AF Unit", "old_clark", "Old Clark Area", 4, MissionCategory::kStory},
    {"m200", "Attack Anti-Satellite Cannons", "ehrenberg", "Anti-Satellite Cannon Ehrenberg", 4, MissionCategory::kStory},
    {"m430", "Defeat the Main ORCA Forces", "big_box", "Big Box", 4, MissionCategory::kStory},
    {"m470", "Defend Arteria Cranium", "arteria_cranium", "Arteria Cranium", 4, MissionCategory::kStory},
    {"m290", "Defend Anti-Satellite Cannons", "ehrenberg", "Anti-Satellite Cannon Ehrenberg", 4, MissionCategory::kStory},
    {"m440", "Destroy Cradle 03", "cradles", "Cradles", 4, MissionCategory::kStory},
    {"m490", "Defeat AF Answerer", "answerer_sea", "AF Answerer Sea", 4, MissionCategory::kStory},
    {"m500", "Attack on Arteria Cranium", "arteria_cranium", "Arteria Cranium", 4, MissionCategory::kStory},
    {"m540", "Occupation of Arteria Carpals", "arteria_carpals", "Arteria Carpals", 4, MissionCategory::kStory},

    // ==================== ORDER MATCH / ARENA / VS MAPS (ArenaMapInfo & BattleMapInfo) ====================
    {"m683", "Order Match / VS: Old Peace City", "old_peace_city", "Old Peace City", 0, MissionCategory::kArenaOrVs},
    {"m689", "Order Match / VS: Kitasaki Junction", "kitasaki", "Kitasaki Junction", 0, MissionCategory::kArenaOrVs},
    {"m670", "Order Match / VS: Parabolic Grove", "parabolic_grove", "Parabolic Grove", 0, MissionCategory::kArenaOrVs},
    {"m600", "Order Match / VS: Desert", "loro_desert", "Loro Desert", 0, MissionCategory::kArenaOrVs},
    {"m640", "Order Match / VS: Mega Float", "mega_float", "Mega Float", 0, MissionCategory::kArenaOrVs},
    {"m685", "VS: Line Ark", "line_ark", "Line Ark", 0, MissionCategory::kArenaOrVs},
    {"m692", "VS: Big Box", "big_box", "Big Box", 0, MissionCategory::kArenaOrVs},
    {"m688", "VS: Former Chinese Shanghai", "shanghai", "Former Chinese Shanghai", 0, MissionCategory::kArenaOrVs},
    {"m687", "VS: PA-N51", "pa_n51", "PA-N51", 0, MissionCategory::kArenaOrVs},
    {"m681", "VS: Spirit of Motherwill", "motherwill", "Spirit of Motherwill", 0, MissionCategory::kArenaOrVs},
    {"m682", "VS: Great Wall", "great_wall", "Lowland Desert / Great Wall", 0, MissionCategory::kArenaOrVs},
    {"m684", "VS: Cradles", "cradles", "Cradles", 0, MissionCategory::kArenaOrVs},
    {"m620", "VS: Huge Fault", "huge_fault", "Huge Fault", 0, MissionCategory::kArenaOrVs},
    {"m650", "VS: Normal Factory", "normal_factory", "Normal Factory", 0, MissionCategory::kArenaOrVs},
    {"m686", "VS: Mimir Naval Port", "mimir", "Naval Port of Mimir", 0, MissionCategory::kArenaOrVs},
    {"m680", "VS: Underground", "underground", "Underground", 0, MissionCategory::kArenaOrVs},
    {"m690", "VS: Arteria Carpals", "arteria_carpals", "Arteria Carpals", 0, MissionCategory::kArenaOrVs},
    {"m691", "VS: Arteria Ulna", "arteria_ulna", "Arteria Ulna", 0, MissionCategory::kArenaOrVs},
    {"m630", "VS: Virtual Space A", "virtual_space_a", "Virtual Space A", 0, MissionCategory::kArenaOrVs},
    {"m660", "VS: Virtual Space B", "virtual_space_b", "Virtual Space B", 0, MissionCategory::kArenaOrVs},

    // ==================== AC TEST / TUTORIAL ====================
    {"m700", "AC Test (Proving Ground)", "ac_test_range", "AC Test Range", 0, MissionCategory::kTestOrTutorial},
    {"m710", "AC Test (Desert)", "loro_desert", "Loro Desert", 0, MissionCategory::kTestOrTutorial},
    {"m720", "Tutorial (Desert)", "loro_desert", "Loro Desert", 0, MissionCategory::kTestOrTutorial},
    {"m740", "Test Room", "test_room", "Test Room", 0, MissionCategory::kTestOrTutorial},
}};

std::string ToLowerAscii(std::string_view s) {
  std::string out(s);
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string SanitizeId(std::string_view id) {
  std::string out;
  out.reserve(id.size());
  for (char ch : id) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) || ch == '_' || ch == '-') {
      out.push_back(static_cast<char>(std::tolower(u)));
    }
  }
  return out;
}

std::filesystem::path FindConfigRootDir() {
  std::error_code ec;
  const auto exe_dir = rex::platform::GetExecutableFolder();
  for (auto current = exe_dir; !current.empty();) {
    const bool has_manifest =
        std::filesystem::is_regular_file(current / "acfa_manifest.toml", ec) && !ec;
    ec.clear();
    if (has_manifest) {
      return current / "config";
    }
    const auto parent = current.parent_path();
    if (parent == current) {
      break;
    }
    current = parent;
  }
  const auto exe_cfg = exe_dir / "config";
  if (std::filesystem::is_directory(exe_cfg, ec) && !ec) {
    return exe_cfg;
  }
  ec.clear();
  if (std::filesystem::is_directory(exe_dir / "presets", ec) && !ec) {
    return exe_dir;
  }
  return exe_cfg;
}

struct PendingPresetApply {
  ApplyVisualPresetCallback cb = nullptr;
  std::string mission_id;
  std::string map_id;
  uint64_t seq = 0;
  std::string log_msg;
};

struct DetectorState {
  std::mutex mtx;
  LiveMissionSnapshot live;
  bool seen_scene_objs_in_mission = false;
  bool zero_obj_timer_active = false;
  bool shutting_down = false;
  std::chrono::steady_clock::time_point zero_obj_since{};
  std::chrono::steady_clock::time_point mission_entered_at{};
  uint32_t last_scene_obj_count = 0;
  ApplyVisualPresetCallback applier = nullptr;
#ifdef _WIN32
  PTP_TIMER exit_timer = nullptr;
#endif
  ~DetectorState() {
#ifdef _WIN32
    PTP_TIMER t = nullptr;
    {
      std::lock_guard<std::mutex> lk(mtx);
      shutting_down = true;
      t = exit_timer;
      exit_timer = nullptr;
    }
    if (t) {
      SetThreadpoolTimer(t, nullptr, 0, 0);
      WaitForThreadpoolTimerCallbacks(t, TRUE);
      CloseThreadpoolTimer(t);
    }
#endif
  }
};

DetectorState& GetState() {
  static DetectorState s_state;
  return s_state;
}

void CancelExitTimerLocked(DetectorState& st) {
  st.zero_obj_timer_active = false;
#ifdef _WIN32
  if (st.exit_timer) {
    SetThreadpoolTimer(st.exit_timer, nullptr, 0, 0);
  }
#endif
}

// Updates state under lock and returns a PendingPresetApply to invoke OUTSIDE DetectorState::mtx
// (preventing both self-deadlock and AB-BA deadlock with s_load_mtx in EnsureF6SettingsLoaded).
PendingPresetApply PreparePublishLocked(DetectorState& st, bool in_mission,
                                        const std::string& mission_id,
                                        const std::string& mission_name, const std::string& map_id,
                                        const std::string& map_name) {
  PendingPresetApply pending{};
  pending.cb = st.shutting_down ? nullptr : st.applier;
  pending.mission_id = mission_id;
  pending.map_id = map_id;
  st.live.in_mission = in_mission;
  st.live.mission_id = mission_id;
  st.live.mission_name = mission_name;
  st.live.map_id = map_id;
  st.live.map_name = map_name;
  st.live.loaded_tier = PresetLoadTier::kGlobalDefault;
  st.live.loaded_file_label = "acfa_f6_settings.ini";
  st.live.change_seq += 1u;
  pending.seq = st.live.change_seq;
  return pending;
}

std::string FinishPublishUnlocked(DetectorState& st, const PendingPresetApply& pending) {
  std::string label = "acfa_f6_settings.ini";
  if (pending.cb) {
    std::string cb_label;
    const PresetLoadTier tier = pending.cb(pending.mission_id, pending.map_id, &cb_label);
    if (!cb_label.empty()) {
      label = cb_label;
    }
    std::lock_guard<std::mutex> lk(st.mtx);
    if (st.live.change_seq == pending.seq) {
      st.live.loaded_tier = tier;
      if (!cb_label.empty()) {
        st.live.loaded_file_label = std::move(cb_label);
      }
    }
  }
  return label;
}

bool CheckZeroObjExitLocked(DetectorState& st, PendingPresetApply& out_pending,
                            std::string& out_prev_mission, int64_t& out_zero_ms) {
  if (st.shutting_down || !st.live.in_mission || !st.seen_scene_objs_in_mission ||
      !st.zero_obj_timer_active || st.last_scene_obj_count > 0u) {
    return false;
  }
  const auto zero_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - st.zero_obj_since)
                           .count();
  if (zero_ms < 3000) {
    return false;
  }
  out_prev_mission = st.live.mission_id;
  out_zero_ms = zero_ms;
  out_pending = PreparePublishLocked(st, false, "", "", "", "");
  st.seen_scene_objs_in_mission = false;
  CancelExitTimerLocked(st);
  return true;
}

#ifdef _WIN32
VOID CALLBACK OnExitTimerFired(PTP_CALLBACK_INSTANCE /*inst*/, PVOID /*ctx*/,
                               PTP_TIMER /*timer*/) {
  auto& st = GetState();
  PendingPresetApply pending{};
  std::string prev;
  int64_t zero_ms = 0;
  bool fired = false;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    fired = CheckZeroObjExitLocked(st, pending, prev, zero_ms);
  }
  if (fired) {
    (void)FinishPublishUnlocked(st, pending);
    acfa::music::OnMissionExited();
    REXSYS_INFO(
        "AcfaMissionPresets: Exited '{}' (0 scene objects for {}ms) -> restored Global Default",
        prev, zero_ms);
  }
}
#endif

void ArmExitTimerLocked(DetectorState& st) {
  if (st.shutting_down || st.zero_obj_timer_active) {
    return;
  }
  st.zero_obj_timer_active = true;
  st.zero_obj_since = std::chrono::steady_clock::now();
#ifdef _WIN32
  if (!st.exit_timer) {
    st.exit_timer = CreateThreadpoolTimer(&OnExitTimerFired, nullptr, nullptr);
  }
  if (st.exit_timer) {
    // One-shot relative due time: 3.1 seconds (in negative 100ns units).
    const int64_t due_100ns = -3100LL * 10000LL;
    FILETIME ft{};
    ft.dwLowDateTime = static_cast<DWORD>(static_cast<uint64_t>(due_100ns) & 0xFFFFFFFFull);
    ft.dwHighDateTime = static_cast<DWORD>(static_cast<uint64_t>(due_100ns) >> 32u);
    SetThreadpoolTimer(st.exit_timer, &ft, 0, 100);
  }
#endif
}

bool ExtractEventMissionCode(std::string_view lower_path, std::string& out_code) {
  // Match ".../bind/event/mXXX_event.bnd" (canonical_path uses '/' or '\').
  const size_t suffix_pos = lower_path.rfind("_event.bnd");
  if (suffix_pos == std::string_view::npos || suffix_pos < 4u) {
    return false;
  }
  if (suffix_pos + 10u != lower_path.size()) {
    return false;
  }
  const size_t start = suffix_pos - 4u;
  if (lower_path[start] != 'm') {
    return false;
  }
  if (!std::isdigit(static_cast<unsigned char>(lower_path[start + 1u])) ||
      !std::isdigit(static_cast<unsigned char>(lower_path[start + 2u])) ||
      !std::isdigit(static_cast<unsigned char>(lower_path[start + 3u]))) {
    return false;
  }
  if (start > 0u) {
    const char prev = lower_path[start - 1u];
    if (prev != '/' && prev != '\\') {
      return false;
    }
  }
  out_code.assign(lower_path.substr(start, 4u));
  return true;
}

bool IsMenuOrGaragePath(std::string_view lower_path) {
  // NOTE: Do NOT include menu.bnd here — AC:FA opens menu.bnd (HUD/pause UI) ~2s into every
  // mission loading screen BEFORE mission scene objects spawn!
  return lower_path.find("bind/model/garage/") != std::string_view::npos ||
         lower_path.find("bind\\model\\garage\\") != std::string_view::npos ||
         lower_path.ends_with("/menustay.bnd") || lower_path.ends_with("\\menustay.bnd") ||
         lower_path.ends_with("/briefing.bnd") || lower_path.ends_with("\\briefing.bnd") ||
         lower_path.ends_with("/title.bnd") || lower_path.ends_with("\\title.bnd");
}

}  // namespace

std::span<const AcfaMissionInfo> GetAllMissions() { return kMissions; }
std::span<const AcfaMapInfo> GetAllMaps() { return kMaps; }

const AcfaMissionInfo* FindMissionById(std::string_view mission_id) {
  const std::string needle = SanitizeId(mission_id);
  for (const auto& m : kMissions) {
    if (needle == m.mission_id) {
      return &m;
    }
  }
  return nullptr;
}

const AcfaMapInfo* FindMapById(std::string_view map_id) {
  const std::string needle = SanitizeId(map_id);
  for (const auto& m : kMaps) {
    if (needle == m.map_id) {
      return &m;
    }
  }
  return nullptr;
}

std::filesystem::path GetPresetsRootDir() { return FindConfigRootDir() / "presets"; }

std::filesystem::path GetMissionPresetPath(std::string_view mission_id) {
  const std::string id = SanitizeId(mission_id);
  if (id.empty()) return {};
  return GetPresetsRootDir() / "missions" / (id + ".ini");
}

std::filesystem::path GetMapPresetPath(std::string_view map_id) {
  const std::string id = SanitizeId(map_id);
  if (id.empty()) return {};
  return GetPresetsRootDir() / "maps" / (id + ".ini");
}

bool HasMissionPresetFile(std::string_view mission_id) {
  const auto p = GetMissionPresetPath(mission_id);
  if (p.empty()) return false;
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec) && !ec;
}

bool HasMapPresetFile(std::string_view map_id) {
  const auto p = GetMapPresetPath(map_id);
  if (p.empty()) return false;
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec) && !ec;
}

void RegisterVisualPresetApplier(ApplyVisualPresetCallback cb) {
  auto& st = GetState();
  std::lock_guard<std::mutex> lk(st.mtx);
  st.applier = cb;
}

void OnGuestFileOpened(std::string_view canonical_path) {
  if (canonical_path.size() < 6u) return;
  // Fast zero-allocation suffix filter: only .bnd files or garage model paths matter.
  const char last = static_cast<char>(std::tolower(static_cast<unsigned char>(canonical_path.back())));
  const bool maybe_bnd = (last == 'd');
  const bool maybe_garage =
      (canonical_path.find("garage") != std::string_view::npos) ||
      (canonical_path.find("GARAGE") != std::string_view::npos) ||
      (canonical_path.find("Garage") != std::string_view::npos);
  if (!maybe_bnd && !maybe_garage) {
    return;
  }
  const std::string lower = ToLowerAscii(canonical_path);

  std::string code;
  if (ExtractEventMissionCode(lower, code)) {
    auto& st = GetState();
    // Ignore m730 (Garage environment) if ever opened as an event bundle.
    if (code == "m730") {
      PendingPresetApply pending{};
      bool do_apply = false;
      {
        std::lock_guard<std::mutex> lk(st.mtx);
        if (st.live.in_mission) {
          pending = PreparePublishLocked(st, false, "", "", "", "");
          st.seen_scene_objs_in_mission = false;
          CancelExitTimerLocked(st);
          do_apply = true;
        }
      }
      if (do_apply) {
        const std::string label = FinishPublishUnlocked(st, pending);
        acfa::music::OnMissionExited();
        REXSYS_INFO("AcfaMissionPresets: Returned to Garage/Menu (m730) -> loaded {}", label);
      }
      return;
    }

    const AcfaMissionInfo* info = FindMissionById(code);
    const std::string m_name = info ? info->mission_name : ("Stage " + code);
    const std::string map_id = info ? info->map_id : code;
    const std::string map_name = info ? info->map_name : code;

    PendingPresetApply pending{};
    bool do_apply = false;
    std::string unchanged_label;
    {
      std::lock_guard<std::mutex> lk(st.mtx);
      const bool same = st.live.in_mission && st.live.mission_id == code;
      st.seen_scene_objs_in_mission = false;
      CancelExitTimerLocked(st);
      st.mission_entered_at = std::chrono::steady_clock::now();
      if (!same) {
        pending = PreparePublishLocked(st, true, code, m_name, map_id, map_name);
        do_apply = true;
      } else {
        unchanged_label = st.live.loaded_file_label;
      }
    }
    if (do_apply) {
      const std::string label = FinishPublishUnlocked(st, pending);
      REXSYS_INFO("AcfaMissionPresets: Detected mission '{}' ({}) | Map: '{}' [{}] -> loaded {}",
                  code, m_name, map_name, map_id, label);
    } else {
      REXSYS_INFO("AcfaMissionPresets: Reloaded mission '{}' ({}) [preset unchanged: {}]", code,
                  m_name, unchanged_label);
    }
    acfa::music::OnMissionEventOpened(code, m_name, map_id, map_name);
    return;
  }

  if (IsMenuOrGaragePath(lower)) {
    auto& st = GetState();
    PendingPresetApply pending{};
    std::string prev;
    bool do_apply = false;
    {
      std::lock_guard<std::mutex> lk(st.mtx);
      // ONLY exit to Garage/Menu AFTER the mission has actually loaded scene objects and torn them
      // back down to 0 — never during the initial mission loading screen!
      if (st.live.in_mission && st.seen_scene_objs_in_mission && st.last_scene_obj_count == 0u) {
        prev = st.live.mission_id;
        pending = PreparePublishLocked(st, false, "", "", "", "");
        st.seen_scene_objs_in_mission = false;
        CancelExitTimerLocked(st);
        do_apply = true;
      }
    }
    if (do_apply) {
      (void)FinishPublishUnlocked(st, pending);
      acfa::music::OnMissionExited();
      REXSYS_INFO(
          "AcfaMissionPresets: Exited '{}' to Menu/Garage (file='{}') -> restored Global Default",
          prev, canonical_path);
    }
  } else {
    auto& st = GetState();
    PendingPresetApply pending{};
    std::string prev;
    int64_t zero_ms = 0;
    bool fired = false;
    {
      std::lock_guard<std::mutex> lk(st.mtx);
      fired = CheckZeroObjExitLocked(st, pending, prev, zero_ms);
    }
    if (fired) {
      (void)FinishPublishUnlocked(st, pending);
      acfa::music::OnMissionExited();
      REXSYS_INFO(
          "AcfaMissionPresets: Exited '{}' (0 scene objects for {}ms) -> restored Global Default",
          prev, zero_ms);
    }
  }
}

void OnSceneObjectCountSampled(uint32_t active_scene_obj_count) {
  auto& st = GetState();
  PendingPresetApply pending{};
  std::string prev;
  int64_t zero_ms = 0;
  bool fired = false;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    st.last_scene_obj_count = active_scene_obj_count;
    if (!st.live.in_mission) {
      st.seen_scene_objs_in_mission = false;
      CancelExitTimerLocked(st);
      return;
    }
    if (active_scene_obj_count > 0u) {
      st.seen_scene_objs_in_mission = true;
      CancelExitTimerLocked(st);
    } else if (st.seen_scene_objs_in_mission) {
      // Scene objects dropped to 0 after a loaded mission tore down: arm 3.1s one-shot timer so we
      // cleanly revert to Global Default even if all menu/garage files stay cached in RAM (Retry
      // re-opens mXXX_event.bnd / respawns objects well within 3s).
      ArmExitTimerLocked(st);
      fired = CheckZeroObjExitLocked(st, pending, prev, zero_ms);
    }
  }
  acfa::music::OnSceneObjectCount(active_scene_obj_count);
  if (fired) {
    (void)FinishPublishUnlocked(st, pending);
    acfa::music::OnMissionExited();
    REXSYS_INFO(
        "AcfaMissionPresets: Exited '{}' (0 scene objects for {}ms) -> restored Global Default",
        prev, zero_ms);
  }
}

LiveMissionSnapshot ReapplyLiveMissionPreset() {
  auto& st = GetState();
  PendingPresetApply pending{};
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    pending = PreparePublishLocked(st, st.live.in_mission, st.live.mission_id, st.live.mission_name,
                                   st.live.map_id, st.live.map_name);
  }
  (void)FinishPublishUnlocked(st, pending);
  std::lock_guard<std::mutex> lk(st.mtx);
  return st.live;
}

void NotifyPresetFilesChanged(std::string_view saved_mission_id, std::string_view saved_map_id,
                              PresetLoadTier tier, std::string_view file_label) {
  auto& st = GetState();
  std::lock_guard<std::mutex> lk(st.mtx);
  const bool matches_mission =
      st.live.in_mission && !saved_mission_id.empty() && st.live.mission_id == saved_mission_id;
  const bool matches_map =
      st.live.in_mission && !saved_map_id.empty() && st.live.map_id == saved_map_id &&
      !HasMissionPresetFile(st.live.mission_id);
  const bool matches_global = !st.live.in_mission && saved_mission_id.empty() &&
                              saved_map_id.empty();
  if (matches_mission || matches_map || matches_global) {
    st.live.loaded_tier = tier;
    st.live.loaded_file_label = std::string(file_label);
  }
}

LiveMissionSnapshot GetLiveMissionSnapshot() {
  auto& st = GetState();
  PendingPresetApply pending{};
  std::string prev;
  int64_t zero_ms = 0;
  bool fired = false;
  LiveMissionSnapshot snap;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    fired = CheckZeroObjExitLocked(st, pending, prev, zero_ms);
    if (!fired) {
      snap = st.live;
    }
  }
  if (fired) {
    (void)FinishPublishUnlocked(st, pending);
    acfa::music::OnMissionExited();
    REXSYS_INFO(
        "AcfaMissionPresets: Exited '{}' (0 scene objects for {}ms) -> restored Global Default",
        prev, zero_ms);
    std::lock_guard<std::mutex> lk(st.mtx);
    snap = st.live;
  }
  return snap;
}

void InstallMissionFileObserver() {
#ifdef _WIN32
  using SetObsFn = void (*)(rex::filesystem::OpenPathObserverFn);
  HMODULE mod = GetModuleHandleW(L"rexfilesystem.dll");
  if (!mod) mod = GetModuleHandleW(L"rexfilesystemrd.dll");
  if (!mod) mod = GetModuleHandleW(L"rexfilesystemd.dll");
  if (mod) {
    if (auto* fn = reinterpret_cast<SetObsFn>(GetProcAddress(mod, "RexFileSystemSetOpenObserver"))) {
      fn(&OnGuestFileOpened);
      REXSYS_INFO("AcfaMissionPresets: Installed VFS open observer (66 stages / 35 maps)");
      return;
    }
  }
  REXSYS_WARN("AcfaMissionPresets: Could not resolve RexFileSystemSetOpenObserver in rexfilesystem DLL");
#else
  rex::filesystem::SetOpenPathObserver(&OnGuestFileOpened);
#endif
}

void ShutdownMissionPresets() {
#ifdef _WIN32
  using SetObsFn = void (*)(rex::filesystem::OpenPathObserverFn);
  HMODULE mod = GetModuleHandleW(L"rexfilesystem.dll");
  if (!mod) mod = GetModuleHandleW(L"rexfilesystemrd.dll");
  if (!mod) mod = GetModuleHandleW(L"rexfilesystemd.dll");
  if (mod) {
    if (auto* fn = reinterpret_cast<SetObsFn>(GetProcAddress(mod, "RexFileSystemSetOpenObserver"))) {
      fn(nullptr);
    }
  }
  auto& st = GetState();
  PTP_TIMER t = nullptr;
  {
    std::lock_guard<std::mutex> lk(st.mtx);
    st.shutting_down = true;
    st.applier = nullptr;
    st.zero_obj_timer_active = false;
    t = st.exit_timer;
    st.exit_timer = nullptr;
  }
  if (t) {
    SetThreadpoolTimer(t, nullptr, 0, 0);
    WaitForThreadpoolTimerCallbacks(t, TRUE);
    CloseThreadpoolTimer(t);
  }
#else
  rex::filesystem::SetOpenPathObserver(nullptr);
  auto& st = GetState();
  std::lock_guard<std::mutex> lk(st.mtx);
  st.shutting_down = true;
  st.applier = nullptr;
#endif
}

}  // namespace acfa
