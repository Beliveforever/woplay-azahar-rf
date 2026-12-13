// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <string>

struct Framebuffer;

namespace SwitchFrontend {

std::string SelectGameFile(const std::string& initial_directory,
                           const std::function<bool(const std::string&)>& is_game,
                           const std::function<std::string(const std::string&)>& prepare_game,
                           const std::function<void(Framebuffer&)>& open_settings);

} // namespace SwitchFrontend
