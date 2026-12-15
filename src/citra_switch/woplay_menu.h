// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>

namespace Core {
class System;
}

namespace SwitchFrontend {
class SettingsMenu;

enum class WoPlayMenuResult { Resume, Exit, Unavailable, RestoreFailed };

WoPlayMenuResult RunWoPlayMenu(Core::System& system, SettingsMenu& settings,
                              const std::atomic<bool>& stop);
void ShutdownWoPlayMenu();

} // namespace SwitchFrontend
