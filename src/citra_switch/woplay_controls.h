// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <bit>
#include <string>
#include <vector>
#include <switch.h>
#include "native_game.h"
#include "citra_switch/input.h"
#include "woplay/common/input_binding.hpp"

namespace SwitchFrontend {
class WoPlayControls {
    using Chords = std::vector<u64>;
    static Chords Parse(std::string_view binding) {
        using namespace gbastation::input_binding;
        static constexpr std::pair<std::string_view, u64> buttons[]{
            {"A", HidNpadButton_A}, {"B", HidNpadButton_B}, {"X", HidNpadButton_X},
            {"Y", HidNpadButton_Y}, {"L", HidNpadButton_L}, {"R", HidNpadButton_R},
            {"ZL", HidNpadButton_ZL}, {"ZR", HidNpadButton_ZR},
            {"Plus", HidNpadButton_Plus}, {"Minus", HidNpadButton_Minus},
            {"Up", HidNpadButton_Up}, {"Down", HidNpadButton_Down},
            {"Left", HidNpadButton_Left}, {"Right", HidNpadButton_Right},
            {"StickL", HidNpadButton_StickL}, {"StickR", HidNpadButton_StickR},
            {"LStickUp", HidNpadButton_StickLUp}, {"LStickDown", HidNpadButton_StickLDown},
            {"LStickLeft", HidNpadButton_StickLLeft}, {"LStickRight", HidNpadButton_StickLRight},
            {"RStickUp", HidNpadButton_StickRUp}, {"RStickDown", HidNpadButton_StickRDown},
            {"RStickLeft", HidNpadButton_StickRLeft}, {"RStickRight", HidNpadButton_StickRRight},
        };
        Chords result;
        if (valid(binding) && binding != unassigned) {
            everyPart(binding, '|', [&](auto chord) {
                u64 bits{};
                if (everyPart(chord, '+', [&](auto token) {
                    for (const auto& [name, bit] : buttons) {
                        if (token == name) {
                            bits |= bit;
                            return true;
                        }
                    }
                    return false;
                })) result.push_back(bits);
                return true;
            });
        }
        return result;
    }

    static u64 Match(const Chords& alternatives, u64 held) {
        u64 best{};
        for (u64 mask : alternatives)
            if ((held & mask) == mask && std::popcount(mask) > std::popcount(best)) best = mask;
        return best;
    }
    std::array<Chords, NumMappableControls> controls;
    Chords menu;
    static constexpr int first = static_cast<int>(MappableControl::TogglePointer);
public:
    void Reload() {
        for (int i = 0; i < NumMappableControls; ++i) {
            auto key = std::string("azahar_rf_") + ControlConfigKey(static_cast<MappableControl>(i));
            controls[i] = Parse(wo_option(key.c_str(), "None"));
        }
        menu = Parse(wo_option("azahar_rf_menu_hotkey", "ZL+ZR"));
    }

    bool Menu(u64 pressed, u64 held) const {
        return (Match(menu, held) & pressed) != 0;
    }

    u64 Resolve(InputState& state, u64 held, bool pointer) const {
        u64 actions{};
        // Consume hotkeys before ordinary buttons, longest first. Ties follow declaration order.
        for (;;) {
            u64 best{};
            int winner{};
            for (int i = first; i < NumMappableControls; ++i) {
                if (!pointer && i == static_cast<int>(MappableControl::TouchTap)) continue;
                const u64 match = Match(controls[i], held);
                if (std::popcount(match) > std::popcount(best)) {
                    best = match;
                    winner = i;
                }
            }
            if (!best) break;
            held &= ~best;
            actions |= 1ULL << winner;
        }
        state.pointer_tap = (actions & (1ULL << static_cast<int>(MappableControl::TouchTap))) != 0;
        for (int i = 0; i < first; ++i)
            if (Match(controls[i], held)) state.buttons |= 1ULL << i;
        return actions;
    }
};
} // namespace SwitchFrontend
