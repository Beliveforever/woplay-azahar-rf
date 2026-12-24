// Switch host only. Neither the active JIT nor the watchdog state is serialized.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace Common::SwitchDiagnostics {

struct RunWatch {
    struct Sample {
        std::uint32_t core{}, thread{}, entry{}, pc{};
        std::int64_t cycles{};
        std::uint64_t runs{};
        bool running{}, requested{};
    };

    // Only the emulation thread touches the guest context. The input thread can
    // request a yield while Run() is live, but cannot keep a pointer afterwards.
    template <auto Reason, typename Jit>
    auto Run(Jit& jit, std::uint32_t core, std::uint32_t thread, std::int64_t cycles) {
        {
            std::scoped_lock lock{mutex};
            sample = {core, thread, jit.Regs()[15], jit.Regs()[15], cycles, sample.runs + 1, true};
            current = &jit;
            interrupt = [](void* ptr) { static_cast<Jit*>(ptr)->HaltExecution(Reason); };
        }
        struct Release {
            RunWatch& watch;
            Jit& jit;
            ~Release() {
                std::scoped_lock lock{watch.mutex};
                watch.current = nullptr;
                watch.sample.running = false;
                watch.sample.pc = jit.Regs()[15];
                // An input request may have arrived after Dynarmic consumed halt_reason.
                // Remove only our own bit before unpublishing the completed slice.
                if (watch.sample.requested)
                    jit.ClearHalt(Reason);
            }
        } release{*this, jit};
        return jit.Run();
    }

    Sample Request() {
        std::scoped_lock lock{mutex};
        if (current && !sample.requested) {
            interrupt(current);
            sample.requested = true;
        }
        return sample;
    }

    std::atomic<std::uint32_t> last_svc{}, last_code{};
    std::atomic<bool> in_svc{}, in_menu{};
    std::atomic<std::uint64_t> slices{};

private:
    std::mutex mutex;
    Sample sample{};
    void* current{};
    void (*interrupt)(void*){};
};

inline RunWatch run_watch;
inline thread_local std::uint32_t guest_thread{};

// Polled by the input thread. Normal pauses, the keyboard and CST loads do not
// count as stalls. A pending, unacknowledged menu request still needs polling.
struct FrameWatch {
    using Clock = std::chrono::steady_clock;
    Clock::time_point last_progress{}, next_report{}, next_interrupt{};
    std::uint64_t previous{};
    bool waiting{};

    struct Action {
        bool interrupt, report;
        std::int64_t idle_ms;
    };

    Action Poll(Clock::time_point now, std::uint64_t frame, bool paused, bool menu) {
        using namespace std::chrono_literals;
        if (paused || !initialized || previous != frame) {
            previous = frame;
            initialized = true;
            last_progress = now;
            next_report = now + 3s;
        }
        if (paused) {
            waiting = false;
            return {};
        }
        const bool report = now >= next_report;
        if (report)
            next_report = now + 5s;
        const bool interrupt = report || (menu && (!waiting || now >= next_interrupt));
        if (interrupt)
            next_interrupt = now + 100ms;
        waiting = menu;
        return {interrupt, report,
                std::chrono::duration_cast<std::chrono::milliseconds>(now - last_progress).count()};
    }

private:
    bool initialized{};
};

} // namespace Common::SwitchDiagnostics
