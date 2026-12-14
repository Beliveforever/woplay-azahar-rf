// Copyright 2026 WoPlay contributors
// Licensed under GPLv3 or any later version
#pragma once

#include "core/frontend/applets/swkbd.h"

namespace SwitchFrontend {

// Like the network address editor, run the system applet on the emulation
// thread. The pad thread must discard inputs until the applet has closed.
class GameKeyboard final : public Frontend::SoftwareKeyboard {
public:
    static inline std::atomic<bool> active{false};

    void ShowError(const std::string& error) override {
        message = error;
    }

    void Execute(const Frontend::KeyboardConfig& request) override {
        SoftwareKeyboard::Execute(request);
        active.store(true, std::memory_order_release);
        Common::Hitches::NotePaused(true);
        Prompt();
        Common::Hitches::NotePaused(false);
        active.store(false, std::memory_order_release);
    }

private:
    std::string message;

    void Prompt() {
        using namespace Frontend;
        const auto ok = config.button_config == ButtonConfig::None
                            ? u8{0} : static_cast<u8>(config.button_config);
        const u32 limit = std::min<u32>(config.max_text_length, 500);
        std::vector<char> text(limit * 4 + 1);
        while (limit) {
            SwkbdConfig keyboard{};
            const auto created = swkbdCreate(&keyboard, 0);
            if (created != 0) {
                LOG_ERROR(Frontend, "Cannot create Switch software keyboard: {:#x}", created);
                break;
            }
            swkbdConfigMakePresetDefault(&keyboard);
            if (config.type == KeyboardType::NumPad) {
                swkbdConfigSetType(&keyboard, SwkbdType_NumPad);
            } else if (config.type == KeyboardType::Western) {
                swkbdConfigSetType(&keyboard, SwkbdType_Latin);
            } else if (config.type == KeyboardType::QWERTY) {
                swkbdConfigSetType(&keyboard, SwkbdType_QWERTY);
            }
            swkbdConfigSetHeaderText(&keyboard, config.hint_text.empty() ? "请输入文字" : config.hint_text.c_str());
            if (!message.empty()) {
                swkbdConfigSetSubText(&keyboard, message.c_str());
                message.clear();
            }
            swkbdConfigSetStringLenMax(&keyboard, limit);
            if (config.accept_mode == AcceptedInput::FixedLength) {
                swkbdConfigSetStringLenMin(&keyboard, limit);
            } else if (config.accept_mode == AcceptedInput::NotEmpty ||
                       config.accept_mode == AcceptedInput::NotEmptyAndNotBlank) {
                swkbdConfigSetStringLenMin(&keyboard, 1);
            }
            swkbdConfigSetReturnButtonFlag(&keyboard, config.multiline_mode);
            const auto& filters = config.filters;
            u32 mask = 0;
            if (filters.prevent_at) mask |= SwkbdKeyDisableBitmask_At;
            if (filters.prevent_percent) mask |= SwkbdKeyDisableBitmask_Percent;
            if (filters.prevent_backslash) mask |= SwkbdKeyDisableBitmask_Backslash;
            if (filters.prevent_digit && !config.max_digits) mask |= SwkbdKeyDisableBitmask_Numbers;
            swkbdConfigSetKeySetDisableBitmask(&keyboard, mask);
            if (ok < config.button_text.size() && !config.button_text[ok].empty()) {
                swkbdConfigSetOkButtonText(&keyboard, config.button_text[ok].c_str());
            }
            if (text[0]) swkbdConfigSetInitialText(&keyboard, text.data());
            const auto result = swkbdShow(&keyboard, text.data(), text.size());
            swkbdClose(&keyboard);
            if (result != 0) {
                LOG_INFO(Frontend, "Switch software keyboard closed without input: {:#x}", result);
                break;
            }
            if ((config.button_config != ButtonConfig::None || ValidateInput(text.data()) == ValidationError::None) &&
                Finalize(text.data(), ok) == ValidationError::None) {
                return;
            }
            message = "输入不符合游戏要求，请修改后重试。";
        }
        // Single-button forms have no Cancel result. Report interruption to
        // the game instead of submitting a fabricated name or hanging APT.
        if (config.button_config == ButtonConfig::Dual || config.button_config == ButtonConfig::Triple) {
            Finalize("", 0);
        } else {
            data = {"", 0, true};
            data_ready = true;
        }
    }
};
} // namespace SwitchFrontend
