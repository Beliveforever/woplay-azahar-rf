#pragma once
#include <atomic>
#include <cstdint>
#include <string_view>

namespace Common::SwitchDiagnostics {
#ifdef __SWITCH__
// The Switch host runs a single emulated system. Never serialize these flags
// or edit settings owned by the game, profile or frontend.
inline std::atomic<bool> active{false};
inline std::atomic<std::uint64_t> frames{}, submitted{}, completed{}, writes{}, bytes{}, retired{}, released{};
inline bool Active() { return active.load(std::memory_order_relaxed); }
inline void Begin() {
    active = false;
    frames = submitted = completed = writes = bytes = retired = released = 0;
    active = true;
}
inline bool SavePath(std::string_view path) {
    return Active() && (path.find("/data/00000001/") != path.npos ||
                        path.find("/extdata/") != path.npos);
}
#else
constexpr bool Active() { return false; }
#endif
} // namespace Common::SwitchDiagnostics
