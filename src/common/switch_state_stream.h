// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>
#include <ostream>
#include <span>
#include <vector>

namespace Common::Compression {
inline constexpr std::size_t MaxSwitchStateBytes = 256u * 1024 * 1024;
void AppendSwitchState(std::vector<std::uint8_t>& output,
                       const std::function<void(std::ostream&)>& serialize);
bool CheckSwitchState(std::span<const std::uint8_t> bytes);
} // namespace Common::Compression
