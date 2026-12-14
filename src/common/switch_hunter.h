#pragma once
#include <atomic>
#include <cstdint>
#include <string_view>

namespace Common::Hunter {
constexpr bool Matches(std::uint64_t id) {
    return id == 0x0004000000048100ULL || id == 0x000400000011D700ULL;
}

#ifdef __SWITCH__
// The Switch host runs a single emulated system. Never serialize these flags
// or edit settings owned by the game, profile or frontend.
inline std::atomic<bool> active{false};
inline std::atomic<std::uint64_t> frames{}, submitted{}, completed{}, writes{}, bytes{};
inline bool Active() { return active.load(std::memory_order_relaxed); }
inline void Begin(std::uint64_t id) {
    active = false;
    if (!Matches(id)) return;
    frames = submitted = completed = writes = bytes = 0;
    active = true;
}
inline bool SavePath(std::string_view path) {
    return Active() && (path.find("/data/00000001/") != path.npos ||
                        path.find("/extdata/") != path.npos);
}
#else
constexpr bool Active() { return false; }
#endif
} // namespace Common::Hunter
