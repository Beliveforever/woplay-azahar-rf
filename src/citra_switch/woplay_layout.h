// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include "common/settings.h"

namespace SwitchFrontend::DualScreen {
struct Screen {
    int x, y, width, height, opacity;
    bool operator==(const Screen&) const = default;
};
struct Config {
    int mode = 0;
    int rotation = 0; // counter-clockwise quarter turns
    bool swap = false;
    std::array<Screen,2> screens{};
    bool operator==(const Config&) const = default;
};
inline Config config;
inline int CurrentMode() {
    return config.mode;
}
inline void ApplyMode(int mode) {
    constexpr Settings::LayoutOption modes[]{
        Settings::LayoutOption::LargeScreen, Settings::LayoutOption::Default,
        Settings::LayoutOption::SideScreen, Settings::LayoutOption::SingleScreen,
        Settings::LayoutOption::HybridScreen, Settings::LayoutOption::LargeScreen,
        Settings::LayoutOption::SingleScreen, Settings::LayoutOption::CustomLayout};
    config.mode = mode;
    Settings::values.layout_option = modes[mode];
    Settings::values.swap_screen = config.swap != (mode == 5 || mode == 6);
    Settings::values.upright_screen = false;
}
} // namespace SwitchFrontend::DualScreen
