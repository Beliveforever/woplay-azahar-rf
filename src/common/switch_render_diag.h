// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>

namespace RFDiag {
enum Flag : std::uint32_t {
    NoEye = 1u << 0, NoRun = 1u << 1, NoTwin = 1u << 2, NoLiveness = 1u << 3,
    NoList = 1u << 4, PreserveDepth = 1u << 5, FullLoad = 1u << 6,
    Normal = 1u << 7, Fragment = 1u << 8, Always = 1u << 9,
    Verify = 1u << 10, Accurate = 1u << 11, NoDecoder = 1u << 12,
    Late = 1u << 13, SyncShaders = 1u << 14, Quantize = 1u << 15, Inclusive = 1u << 16,
    ColorNear8 = 1u << 17, ColorNear128 = 1u << 18, PrepassFar = 1u << 19,
    CpuVertex = 1u << 20, StrictVertex = 1u << 21, GlslVertex = 1u << 22,
    PairDepth = 1u << 23,
};
constexpr unsigned FullDraw = NoEye | NoRun | NoTwin | NoLiveness | NoList;
constexpr unsigned Conservative = PreserveDepth | FullLoad;
constexpr unsigned Startup = Accurate | NoDecoder | Late | SyncShaders;
constexpr unsigned Preset(unsigned index, unsigned manual) {
    switch (index) {
    case 1: return FullDraw;
    case 2: return Conservative;
    case 3: return Accurate;
    case 4: return NoDecoder | Late;
    case 5: return NoList;
    case 6: return FullDraw | Conservative | Startup;
    case 7: return manual;
    case 8: return Fragment | Quantize;
    case 9: return Inclusive;
    case 10: return Normal;
    case 11: return Fragment | ColorNear8;
    case 12: return Fragment | ColorNear128;
    case 13: return Fragment | PrepassFar;
    case 14: return CpuVertex;
    case 15: return StrictVertex;
    case 16: return GlslVertex;
    case 17: return PairDepth | Fragment;
    default: return 0;
    }
}
#ifdef RF_RENDER_DIAGNOSTIC
inline std::atomic<unsigned> active{};
inline unsigned launch{}, pending{}, preset{};
// The diagnostic variant occupies two unused bits after depth_from_fragcoord
// in FramebufferConfig::raw. The flags travel with the immutable worker job,
// participate in FSConfig::Hash() and are never written to the shader cache.
inline constexpr unsigned Quantized16 = 1u << 15;
inline constexpr unsigned Quantized24 = 1u << 16;
constexpr unsigned DepthSteps(unsigned raw) {
    return (raw & Quantized16) ? 65535u : (raw & Quantized24) ? 16777215u : 0u;
}
// Signed D24 units. Never move a fragment that writes both colour and Z or
// modify the depth comparison itself. The caller filters out W and D16.
constexpr int BiasSteps(unsigned flags, bool color, bool write_z, bool less_equal) {
    if (color && !write_z && less_equal) {
        if (flags & ColorNear8) return -8;
        if (flags & ColorNear128) return -128;
    }
    if (!color && write_z && (flags & PrepassFar)) return 128;
    return 0;
}
// Same guest buffers and viewport depth, two different programs within one frame.
// Address reuse is possible, so this is a diagnostic clue only.
struct DrawKey {
    std::uint32_t target, vertex, index, format, count, near_plane, range;
    bool operator==(const DrawKey&) const = default;
};
struct PassTracker {
    struct Entry {
        DrawKey key;
        std::uint64_t program;
        bool consumed;
    };
    Entry prior[64]{};
    unsigned used{};

    bool Match(DrawKey key, std::uint64_t program) {
        for (unsigned i = 0; i < used; ++i) {
            auto& entry = prior[i];
            if (entry.key != key) continue;
            if (entry.consumed || entry.program == program) return false;
            entry.consumed = true;
            return true;
        }
        if (used < 64) prior[used++] = {key, program, false};
        return false;
    }
};
inline PassTracker tracker;
struct DepthStats {
    unsigned functions[8]{};
    unsigned w_buffer{}, d16{}, stencil{}, adjusted{};
    unsigned color_read{}, color_write{}, z_only{}, stencil_only{}, bias{}, cpu{}, stale_mask{};
    unsigned draws_sampled{}, pairs{};
};
inline DepthStats depth_stats;
inline bool Has(Flag flag) {
    return (active.load(std::memory_order_relaxed) & flag) != 0;
}
// GPU-side only. Compare counts cover colour data, not the depth buffer.
inline unsigned frames{}, restored{}, checked{}, different{}, unavailable{};
#else
constexpr bool Has(Flag) { return false; }
#endif
} // namespace RFDiag
