#pragma once
#include <filesystem>
#include <optional>
#include <string>

namespace acfa_launcher {

enum class GameId {
  kAcfa,
  kAcvd,
};

struct ResolvedPaths {
  GameId game_id = GameId::kAcfa;
  std::filesystem::path launcher_dir;
  std::filesystem::path repo_root;            // empty if not inside repo tree
  std::filesystem::path acfa_exe;             // active game executable (acfa.exe or acvd.exe)
  std::filesystem::path rexglue_exe;          // empty if not found
  std::filesystem::path shader_compiler_exe;  // empty if not found
  std::filesystem::path catalog_xpso;         // empty if not found
  std::filesystem::path user_root;            // %APPDATA%\ACFA-Recomp\user or %APPDATA%\ACVD-Recomp\user
  std::filesystem::path config_dir;           // dir containing game TOML
  std::filesystem::path acfa_toml;            // acfa.toml or acvd.toml
  std::filesystem::path f6_settings_ini;      // acfa_f6_settings.ini or acvd_f6_settings.ini

  const std::filesystem::path& game_exe() const { return acfa_exe; }
  const std::filesystem::path& game_toml() const { return acfa_toml; }
};

ResolvedPaths DiscoverPaths();
ResolvedPaths DiscoverPathsForGame(GameId game_id);
std::filesystem::path DefaultExtractDestination(const ResolvedPaths& paths);
std::string PathToUtf8ForwardSlash(const std::filesystem::path& path);
std::filesystem::path PathFromUtf8(const std::string& utf8);

}  // namespace acfa_launcher
