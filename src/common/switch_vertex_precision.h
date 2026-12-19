// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace SwitchVertex {
enum class Precision : int { Automatic = 0, Standard = 1, Precise = 2 };

// Set before the renderer starts. Each shader cache snapshots the effective
// policy for its own title, including after an applet or title switch.
inline Precision requested = Precision::Automatic;

constexpr bool UsePrecise(Precision mode, std::uint64_t title) {
    if (mode != Precision::Automatic) {
        return mode == Precision::Precise;
    }
    switch (title) {
    case 0x0004000000055D00ULL: // X
    case 0x0004000000055E00ULL: // Y
    case 0x000400000011C400ULL: // Omega Ruby
    case 0x000400000011C500ULL: // Alpha Sapphire
    case 0x0004000000164800ULL: // Sun
    case 0x0004000000175E00ULL: // Moon
    case 0x00040000001B5000ULL: // Ultra Sun
    case 0x00040000001B5100ULL: // Ultra Moon
    case 0x2019101320210614ULL: // Time Sun / Sky Moon 5.0 (Ultra Sun mod)
        return true;
    default:
        return false;
    }
}
} // namespace SwitchVertex
