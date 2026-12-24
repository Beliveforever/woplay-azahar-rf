// Switch-only probe for the call seen in ALBW 00040000000EC300, never serialized.
#pragma once

#include <array>
#include <cstring>
#include <optional>
#include <string>
#include <fmt/format.h>
#include <dynarmic/frontend/A32/a32_ir_emitter.h>
#include <dynarmic/frontend/A32/a32_types.h>
#include "common/logging/log.h"
#include "common/switch_fault_trace.h"
#include "core/arm/dynarmic/arm_tick_counts.h"
#include "core/arm/dyncom/arm_dyncom.h"
#include "core/arm/dyncom/arm_dyncom_dec.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/memory.h"

namespace Core {

class DungeonProbe {
    static constexpr u32 call = 0x001E0960;
    static constexpr u32 entry = 0x001E1228;
    static constexpr u32 resume = call + 4;
    static constexpr u32 branch = 0xEB000230;
    static constexpr u32 resume_op = 0xE1A0A000; // MOV r10, r0
    static_assert(call + 8 + (branch & 0xFFFFFF) * 4 == entry);

    static constexpr u32 allocator = 0x0010CEE0;
    static constexpr u32 variable_call = 0x001E1308;
    static constexpr u32 fixed_call = 0x001E1320;
    static constexpr u32 frame_size = 7 * 4 + 0xEC; // PUSH {r4-r9, lr}, SUB sp, sp, #236

    static constexpr bool AllocationSite(u32 pc) {
        return pc == variable_call || pc == variable_call + 4 ||
               pc == fixed_call || pc == fixed_call + 4;
    }

    bool MatchAllocation(u32 pc) const {
        const u32 site = pc <= variable_call + 4 ? variable_call : fixed_call;
        const u32 bl = 0xEB000000 | (((allocator - site - 8) >> 2) & 0xFFFFFF);
        return Word(entry) == 0xE92D43F0 && Word(entry + 4) == 0xE24DD0EC &&
               Word(site - 4) == (site == fixed_call ? 0xE3A00805 : 0xE1A01005) &&
               Word(site) == bl && Word(site + 4) == 0xE1A09000;
    }

    ARM_Interface& cpu;
    Memory::MemorySystem& mem;
    Dynarmic::A32::Jit*& jit;
    bool active{};
    u32 stack{}, owner{}, attempts{}, returned{}, misses{}, steps{};
    struct Allocation {
        u32 site{}, heap{}, size{}, result{};
        bool complete{};
    } alloc;
    struct Sample {
        u32 pc, op, r0, r1, r2, r3, lr;
    };
    std::array<Sample, 48> tail{};
    u32 count{};

    u32 Word(u32 base, u32 offset = 0) const {
        if (base < 0x1000 || base > 0xFFFFFFFCu - offset || (base & 3))
            return 0;
        return mem.Read32OrNullopt(base + offset).value_or(0);
    }

    bool IsWind(u32 addr) const {
        return Word(addr) == 0x676E7544 && Word(addr, 4) == 0x576E6F65 &&
               Word(addr, 8) == 0x32646E69 && Word(addr, 12) == 0x737A732E &&
               addr <= 0xFFFFFFECu && (mem.Read32OrNullopt(addr + 16).value_or(1) & 0xff) == 0;
    }

    void Record(const ARM_Interface& arm, u32 pc, u32 op) {
        tail[count++ % tail.size()] = {pc, op, arm.GetReg(0), arm.GetReg(1), arm.GetReg(2),
                                       arm.GetReg(3), arm.GetReg(14)};
    }

    void Dump() const {
        const u32 size = static_cast<u32>(tail.size());
        for (u32 i = count > size ? count - size : 0; i < count; ++i) {
            const auto& s = tail[i % size];
            LOG_INFO(Frontend, "[RF122] path {} pc={:08X} op={:08X} r0-3={:08X} {:08X} {:08X} "
                     "{:08X} lr={:08X}", i, s.pc, s.op, s.r0, s.r1, s.r2, s.r3, s.lr);
        }
    }

    // Only sample direct, ordinary RAM mappings. Never cause a device read,
    // a GPU flush or a low-address fault while investigating an invalid pointer.
    std::optional<u32> DirectWord(u32 base, u32 offset) const {
        const u32 at = base + offset;
        if (at < base || (at & 3) ||
            !((at >= Memory::PROCESS_IMAGE_VADDR && at < Memory::PROCESS_IMAGE_VADDR_END) ||
              (at >= Memory::HEAP_VADDR && at < Memory::LINEAR_HEAP_VADDR_END) ||
              (at >= Memory::NEW_LINEAR_HEAP_VADDR && at < Memory::NEW_LINEAR_HEAP_VADDR_END)))
            return {};
        const auto table = mem.GetCurrentPageTable();
        if (!table)
            return {};
        const auto* page = table->GetPointerArray()[at >> Memory::CITRA_PAGE_BITS];
        if (!page)
            return {};
        u32 value;
        std::memcpy(&value, page + (at & Memory::CITRA_PAGE_MASK), sizeof(value));
        return value;
    }

    void Snapshot(const char* label, u32 addr, u32 words) const {
        std::string values;
        for (u32 i = 0; i < words; ++i) {
            const auto value = DirectWord(addr, i * 4);
            if (!value)
                break;
            values += fmt::format(" {:08X}", *value);
        }
        LOG_INFO(Frontend, "[RF122] snapshot #{} {} base={:08X}{}", attempts, label, addr,
                 values.empty() ? " unavailable" : values);
    }

    void AllocationStep(const ARM_Interface& arm, u32 pc, bool slow) {
        if (!active || stack < frame_size || arm.GetReg(13) != stack - frame_size ||
            arm.GetReg(7) != owner)
            return;
        if (!slow)
            Record(arm, pc, Word(pc));
        const u32 r0 = arm.GetReg(0);
        if (pc == variable_call || pc == fixed_call) {
            alloc = {.site = pc, .heap = arm.GetReg(1), .size = r0};
            if (attempts <= 6) {
                LOG_INFO(Frontend, "[RF122] alloc call #{} pc={:08X} target=0010CEE0 size={:#x} "
                         "r1={:08X} r2={:08X} r3={:08X} sp={:08X} lr={:08X} r5={:08X} "
                         "r6={:08X} dyncom={}", attempts, pc, r0, alloc.heap, arm.GetReg(2),
                         arm.GetReg(3), arm.GetReg(13), arm.GetReg(14), arm.GetReg(5),
                         arm.GetReg(6), slow);
                Snapshot("heap-before", alloc.heap, 32);
                if (const auto table = DirectWord(alloc.heap, 0); table && *table)
                    Snapshot("heap-indirect", *table, 20);
            }
        } else if (alloc.site && pc == alloc.site + 4 && !alloc.complete) {
            alloc.complete = true;
            alloc.result = r0;
            if (attempts <= 6 || !r0) {
                LOG_INFO(Frontend, "[RF122] alloc return #{} pc={:08X} result={:08X} "
                         "r1={:08X} r2={:08X} r3={:08X} lr={:08X} dyncom={}",
                         attempts, pc, r0, arm.GetReg(1), arm.GetReg(2), arm.GetReg(3),
                         arm.GetReg(14), slow);
                Snapshot("heap-after", alloc.heap, 32);
            }
        }
    }

    void DumpReads() const {
        const auto& trace = Common::SwitchDiagnostics::faults;
        const auto end = trace.completed;
        const auto n = trace.recent.size();
        for (u64 i = end > n ? end - n : 0; i < end; ++i) {
            const auto& s = trace.recent[i % n];
            LOG_INFO(Frontend, "[RF122] recent IVFC #{} offset={:#x} bytes={}/{} dst={:08X} "
                     "sample={} first={:016X} last={:016X}", i, s.offset, s.bytes,
                     s.requested, s.destination, s.sample, s.first_hash, s.last_hash);
        }
    }

    void Visit(u32 pc, u32 op) {
        if (pc == call) {
            const u32 sp = cpu.GetReg(13);
            const u32 name = Word(cpu.GetReg(6), 4);
            const bool direct = IsWind(name);
            const bool match = direct || (sp <= 0xFFFFFFA7u && IsWind(sp + 0x58));
            if (active && sp != stack && !match)
                return;
            active = match;
            if (!active)
                return;
            count = steps = 0;
            alloc = {};
            stack = sp;
            Record(cpu, pc, op);
            owner = cpu.GetReg(0);
            const u32 args = cpu.GetReg(1);
            ++attempts;
            const bool compare = Common::SwitchDiagnostics::faults.interpret;
            if (attempts == 1) {
                // Include the instructions between the recorded branch targets.
                // This is the same fixed executable region as the verified BL.
                for (u32 start = entry; start < entry + 0x300; start += 0x40) {
                    std::string code;
                    for (u32 at = start; at < start + 0x40; at += 4)
                        code += fmt::format(" {:08X}", Word(at));
                    LOG_INFO(Frontend, "[RF122] resource code {:08X}{}", start, code);
                }
                Snapshot("allocator-code", allocator, 48);
                Snapshot("allocator-code-next", allocator + 0xC0, 48);
            }
            if (attempts <= 6) {
                Snapshot("resource-args", args, 15);
                LOG_INFO(Frontend, "[RF122] DungeonWind2.szs #{} core={} compare={} direct={} "
                         "sp={:08X} name={:08X} owner={:08X} args={:08X} "
                         "arg_words={:08X} {:08X} {:08X} {:08X} r2={:08X} r3={:08X}",
                         attempts, cpu.GetID(), compare, direct, sp, name, owner, args,
                         Word(args), Word(args, 4), Word(args, 8), Word(args, 12),
                         cpu.GetReg(2), cpu.GetReg(3));
            }
            if (compare)
                jit->HaltExecution(stop);
        } else if (AllocationSite(pc)) {
            AllocationStep(cpu, pc, false);
        } else if (pc == resume) {
            const u32 obj = cpu.GetReg(0);
            if (!active || cpu.GetReg(13) != stack) {
                if (!obj && ++misses <= 3)
                    LOG_ERROR(Frontend, "[RF122] unmatched null return sp={:08X} r6={:08X}",
                              cpu.GetReg(13), cpu.GetReg(6));
                return;
            }
            Record(cpu, pc, op);
            active = false;
            if (++returned <= 6 || !obj) {
                const auto dst = DirectWord(obj, 0x58);
                const auto capacity = DirectWord(obj, 0x5C);
                LOG_INFO(Frontend, "[RF122] resource return #{} obj={:08X} dst={:08X} capacity={} "
                         "owner={:08X} dyncom_steps={} samples={}", attempts, obj, dst.value_or(0),
                         capacity.value_or(0), owner, steps, count);
                const char* state = !alloc.site ? "unobserved" : !alloc.complete ? "no-return" :
                                    !alloc.result ? "null" : "non-null";
                LOG_INFO(Frontend, "[RF122] creation #{} allocation={} site={:08X} size={:#x} "
                         "heap={:08X} result={:08X} object={:08X} fields_valid={}",
                         attempts, state, alloc.site, alloc.size, alloc.heap, alloc.result, obj,
                         dst.has_value() && capacity.has_value());
                if (!obj || returned == 1) {
                    Snapshot("owner", owner, 16);
                    if (alloc.complete && alloc.result)
                        Snapshot("allocated-at-exit", alloc.result, 16);
                    DumpReads();
                    Dump();
                }
            }
        }
    }

    static void Observe(u64 self, u64 pc, u64 op) {
        reinterpret_cast<DungeonProbe*>(self)->Visit(static_cast<u32>(pc), static_cast<u32>(op));
    }

public:
    static constexpr auto stop = Dynarmic::HaltReason::UserDefined2;

    DungeonProbe(ARM_Interface& arm, Memory::MemorySystem& memory, Dynarmic::A32::Jit*& current)
        : cpu(arm), mem(memory), jit(current) {}

    // Executed during translation. The runtime callback sees the live guest registers
    // spilled by PrepareForCall. Never persist blocks containing a host address.
    bool Translate(bool thumb, u32 pc, Dynarmic::A32::IREmitter& ir) {
        // Emitting IR before a predicated ARM instruction makes IsConditionPassed
        // see a nonempty block. At block entry that can link straight back to
        // the same PC without translating a single guest instruction.
        if (thumb || (pc != call && pc != resume && !AllocationSite(pc)) ||
            ir.current_location.SingleStepping() || !Common::SwitchDiagnostics::faults.enabled)
            return true;
        const u32 op = Word(pc);
        if ((op >> 28) != 0xE || Word(call) != branch || Word(resume) != resume_op ||
            Word(call - 12) != 0xE1A00005 || (AllocationSite(pc) && !MatchAllocation(pc)))
            return true;
        ir.CallHostFunction(Observe, ir.Imm64(reinterpret_cast<u64>(this)), ir.Imm64(pc),
                            ir.Imm64(op));
        if (pc != call || !Common::SwitchDiagnostics::faults.interpret)
            return true;

        // Preserve this unconditional ARM BL, but return through the dispatcher so
        // a matched call can transfer to DynCom before executing the first instruction.
        ir.SetRegister(Dynarmic::A32::Reg::LR, ir.Imm32(resume));
        ir.BranchWritePC(ir.Imm32(entry));
        ir.SetTerm(Dynarmic::IR::Term::ReturnToDispatch{});
        ir.block.CycleCount() += TicksForInstruction(false, op);
        ir.current_location = ir.current_location.AdvancePC(4);
        return false;
    }

    // Run only outside jit->Run(). Transfer the real context once in each direction.
    // Never replay a store. At an unsafe boundary the JIT continues at the next PC.
    void Compare(System& system) {
        if (!active || cpu.GetPC() != entry || cpu.GetReg(14) != resume ||
            cpu.GetReg(13) != stack || !Common::SwitchDiagnostics::faults.interpret)
            return;
        ARM_Interface::ThreadContext ctx{};
        cpu.SaveContext(ctx);
        ARM_DynCom slow(system, mem, USER32MODE, cpu.GetID(), nullptr);
        slow.LoadContext(ctx);
        slow.SetCP15Register(CP15_THREAD_URO, cpu.GetCP15Register(CP15_THREAD_URO));
        slow.SetCP15Register(CP15_THREAD_UPRW, cpu.GetCP15Register(CP15_THREAD_UPRW));
        const char* reason = "limit";
        const auto& faults = Common::SwitchDiagnostics::faults;
        const auto before = faults.reads + faults.writes;
        u32 transfers = 0;
        while (steps < 4096) {
            const u32 pc = slow.GetPC();
            if (pc == resume && slow.GetReg(13) == stack) {
                reason = "returned";
                break;
            }
            if (!cpu.GetTimer().GetInstructionTicksLeft()) {
                reason = "timeslice";
                break;
            }
            const u32 op = Word(pc);
            int idx{};
            // Let the real core service SVC, Thumb, coprocessors, exclusives and traps.
            if ((slow.GetCPSR() & 0x3f) != USER32MODE || !op || (op >> 28) == 15 ||
                (op & 0x0C000000) == 0x0C000000 || (op & 0x0F0000F0) == 0x01000090 ||
                (op & 0x0FF000F0) == 0x01200070 ||
                DecodeARMInstruction(op, &idx) != ARMDecodeStatus::SUCCESS) {
                reason = "jit-boundary";
                break;
            }
            if (AllocationSite(pc) && MatchAllocation(pc))
                AllocationStep(slow, pc, true);
            Record(slow, pc, op);
            slow.Step();
            // Capture taken transfers into/out of the creation routine and allocator.
            // The comparison already single-steps these instructions. No extra JIT hooks.
            const auto in_scope = [](u32 address) {
                return (address >= entry && address < entry + 0x298) ||
                       (address >= allocator && address < allocator + 0x100);
            };
            const u32 next = slow.GetPC();
            if (attempts <= 6 && next != pc + 4 && (in_scope(pc) || in_scope(next)) &&
                transfers++ < 32) {
                LOG_INFO(Frontend, "[RF122] DynCom transfer #{} step={} pc={:08X} next={:08X} "
                         "r0={:08X} r1={:08X} lr={:08X}", attempts, steps, pc, next,
                         slow.GetReg(0), slow.GetReg(1), slow.GetReg(14));
            }
            ++steps;
            cpu.GetTimer().AddTicks(TicksForInstruction(false, op));
            if (faults.reads + faults.writes != before ||
                system.GetStatus() != System::ResultStatus::Success) {
                reason = "fault";
                break;
            }
        }
        slow.SaveContext(ctx);
        cpu.LoadContext(ctx);
        // Only JIT CPUs run in this mode. Release the temporary single-step translations.
        slow.ClearInstructionCache();
        if (attempts <= 6 || !cpu.GetReg(0))
            LOG_INFO(Frontend, "[RF122] DynCom {} steps={} pc={:08X} op={:08X} r0={:08X}",
                     reason, steps, cpu.GetPC(), Word(cpu.GetPC()), cpu.GetReg(0));
    }
};

} // namespace Core
