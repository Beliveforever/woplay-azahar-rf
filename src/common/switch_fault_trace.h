// Host-only diagnostics. No fields here are serialized into a 3DS save state.
#pragma once

#include <array>
#include <cstdint>

namespace Common::SwitchDiagnostics {

// The switch build of A Link Between Worlds with the reproducible dungeon fault.
constexpr bool NeedsDungeonCompatibility(std::uint64_t title) {
    return title == 0x00040000000EC300ULL;
}

// Applied only to a new A32 recompiler for the affected title. Keep the software
// page table and normal block linking, but no persistent or pretranslated blocks.
template <class Config>
void ConfigureDungeonJit(Config& config) {
    config.code_cache = nullptr;
    // Keep the known working 1.1.18 profile for both cold boot and CST restore.
    config.pin_guest_registers = false;
    config.pin_guest_fp_registers = false;
    config.write_into_guest_registers = false;
    config.guest_flags_in_host_flags = false;
    config.look_up_blocks_in_place = false;
    config.conditional_instructions_in_blocks = false;
    config.fold_conditional_branches = false;
    config.fold_read_only_loads = false;
    config.check_halt_on_memory_access = true;
}

// Scoped to one explicitly requested comparison load on the emulation thread.
inline thread_local bool rebuild_on_load{};
inline thread_local bool interpret_on_load{};

struct FaultTrace {
    bool enabled{};
    bool interpret{};
    bool restored{};
    bool reporting{};
    bool captured_read{};
    bool captured_write{};
    bool stopped{};
    std::uint64_t reads{}, writes{};
    std::uint32_t first{}, last{}, last_pc{};
    std::uint32_t next_write{}, writer{};

    // Completed IVFC reads, reset on boot/restore with the rest of this thread's trace.
    struct ReadSample {
        std::uint64_t offset, first_hash, last_hash;
        std::uint32_t requested, bytes, sample, destination;
    };
    std::array<ReadSample, 8> recent{};
    std::uint64_t completed{};

    struct Decision {
        bool snapshot;
        bool detail;
        bool summary;
        bool runaway;
    };

    Decision Record(std::uint32_t addr, std::uint32_t pc, std::uint32_t width, bool read) {
        if (reads + writes == 0) {
            first = addr;
        }
        last = addr;
        last_pc = pc;
        const auto count = read ? ++reads : ++writes;
        const auto total = reads + writes;
        auto& captured = read ? captured_read : captured_write;
        const bool snapshot = !captured && addr < 0x1000;
        captured |= snapshot;

        // Only an uninterrupted sequence of unmapped word stores from zero, at
        // the same guest PC. Never infer a bad copy from a single null access.
        if (!read && width == 4 && addr == 0) {
            writer = pc;
            next_write = 4;
        } else if (next_write && !read && width == 4 && pc == writer && addr == next_write) {
            next_write += 4;
        } else {
            next_write = 0;
        }
        const bool runaway = !stopped && next_write == 16 * 1024;
        stopped |= runaway;
        return {snapshot, snapshot || count <= 16, total >= 64 && (total & (total - 1)) == 0,
                runaway};
    }
};

// Only the emulation thread opts in. GPU and storage callbacks must never
// attempt to inspect or stop a guest CPU from another thread.
inline thread_local FaultTrace faults;

} // namespace Common::SwitchDiagnostics
