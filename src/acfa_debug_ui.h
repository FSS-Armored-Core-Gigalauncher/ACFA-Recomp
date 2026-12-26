#pragma once

#include <rex/result.h>

namespace rex::ui {
class IUISystem;
}  // namespace rex::ui

namespace acfa {

// Loads Global Default (acfa_f6_settings.ini), registers the 3-tier Mission/Map visual preset
// applier, and installs the VFS mission detector so auto-loading works even when F6 is closed.
void InitializeVisualSettingsAndPresets();

[[nodiscard]] rex::Result<void> RegisterAcfaDebugOverlays(rex::ui::IUISystem& ui);

}  // namespace acfa
