#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string_view>

namespace Common::SwitchDiagnostics {
#ifdef __SWITCH__
// The Switch host runs a single emulated system. Never serialize these flags
// or edit settings owned by the game, profile or frontend.
inline std::atomic<bool> active{false};
inline std::atomic<std::uint64_t> frames{}, submitted{}, completed{}, writes{}, bytes{}, retired{}, released{};
// Report one example per kind every five seconds. The periodic sample retains
// the number of stalls, including those suppressed on the storage workers.
struct SlowOperation {
    std::atomic<std::int64_t> next_ms{};
    std::atomic<std::uint64_t> count{};

    bool Report(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
        count.fetch_add(1, std::memory_order_relaxed);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()).count();
        auto next = next_ms.load(std::memory_order_relaxed);
        return ms >= next && next_ms.compare_exchange_strong(next, ms + 5000,
                                                             std::memory_order_relaxed);
    }
};
inline SlowOperation present_wait, decoder_wait, vulkan_wait, sync_read, async_read, short_read;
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
