// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>

namespace Vulkan::SwitchRenderProbe {

// The Switch input thread selects a mode. The Vulkan rasterizer reads it for each draw.
enum class Mode { Normal, FragmentDepth, IgnoreDepthTest, KeepDepth };

inline std::atomic<Mode> mode{Mode::Normal};
inline std::atomic_bool capture_requested{false};

} // namespace Vulkan::SwitchRenderProbe
