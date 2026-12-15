// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

struct Framebuffer;

namespace Core {
class System;
}

namespace SwitchFrontend {

inline constexpr std::string_view NormalLogFilter = "*:Error Frontend:Info Render.Vulkan:Warning";
inline constexpr std::string_view DetailedLogFilter = "*:Info";

// L + R + Plus opens or closes settings if the controller has no stick button.
bool IsSettingsShortcut(std::uint64_t pressed, std::uint64_t held);

class SettingsMenu {
public:
    explicit SettingsMenu(std::string directory);
    ~SettingsMenu();
    void Load();
#ifdef AZAHAR_WOPLAY_MODULE
    void ImportWoPlayControls();
    void ApplyWoPlayOptions(Core::System* system = nullptr);
#endif
    void Run(Core::System& system, const std::atomic<bool>& stop);
    void RunBeforeGame(Framebuffer& framebuffer);

private:
    void RunMenu(Core::System* system, const std::atomic<bool>& stop, Framebuffer* startup_framebuffer);
    struct State;
    std::unique_ptr<State> state;
};

} // namespace SwitchFrontend
