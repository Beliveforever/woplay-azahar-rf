// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <vector>

#define u128 HorizonU128
#include <switch.h>
#undef u128

#include "citra_switch/file_picker.h"
#include "citra_switch/menu_canvas.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/string_util.h"

namespace SwitchFrontend {
namespace {

using namespace MenuUi;
constexpr int VisibleRows = 8;
constexpr int RowHeight = 53;
constexpr std::string_view SdRoot = "sdmc:/";

struct Entry {
    std::string name;
    bool is_directory;
};

std::vector<Entry> ReadDirectory(const std::string& directory,
                                 const std::function<bool(const std::string&)>& is_game) {
    std::vector<Entry> entries;
    FileUtil::ForeachDirectoryEntry(nullptr, directory, [&](u64*, const std::string&,
                                                            const std::string& name) {
        if (name.empty() || name.front() == '.') {
            return true;
        }
        const bool is_directory = FileUtil::IsDirectory(directory + name);
        if (is_directory || is_game(directory + name)) {
            entries.push_back({name, is_directory});
        }
        return true;
    });
    std::sort(entries.begin(), entries.end(), [](const Entry& left, const Entry& right) {
        if (left.is_directory != right.is_directory) {
            return left.is_directory;
        }
        return Common::ToLower(left.name) < Common::ToLower(right.name);
    });
    return entries;
}

class PickerDisplay : private Canvas {
public:
    PickerDisplay() = default;
    PickerDisplay(const PickerDisplay&) = delete;
    PickerDisplay& operator=(const PickerDisplay&) = delete;

    ~PickerDisplay() {
        if (framebuffer.has_init) {
            framebufferClose(&framebuffer);
        }
    }

    bool Initialize() {
        if (!Canvas::Initialize()) {
            return false;
        }
        chinese = HasChinese();
        return R_SUCCEEDED(framebufferCreate(&framebuffer, nwindowGetDefault(), Width, Height,
                                             PIXEL_FORMAT_RGBA_8888, 2)) &&
               R_SUCCEEDED(framebufferMakeLinear(&framebuffer));
    }

    void OpenSettings(const std::function<void(Framebuffer&)>& open_settings) {
        open_settings(framebuffer);
    }

    void Draw(const std::string& directory, const std::vector<Entry>& entries, int cursor,
              int first, std::string_view message = {}) {
        u32 row_bytes{};
        auto* pixels = static_cast<u32*>(framebufferBegin(&framebuffer, &row_bytes));
        SetTarget(pixels, row_bytes / sizeof(u32));
        Fill(0, 0, Width, Height, Background);
        Fill(56, 42, 5, 72, Accent);
        Label(chinese ? "选择游戏" : "Select a game", 76, 79, 40, Text, 1200);
        Label(directory, 77, 113, 22, Muted, 1200);
        Fill(56, 145, 1168, 453, Panel);

        if (entries.empty()) {
            Label(chinese ? "这个文件夹里没有可启动的游戏" : "No games in this folder", 85,
                  218, 29, Text, 1190);
            Label(chinese ? "把游戏复制到 SD 卡，或按 B 浏览上一级文件夹"
                          : "Copy a game to the SD card or press B to browse the parent folder",
                  85, 264, 23, Muted, 1190);
        }
        for (int row = 0; row < VisibleRows && first + row < static_cast<int>(entries.size()); ++row) {
            const int index = first + row;
            const Entry& entry = entries[index];
            const int top = 159 + row * RowHeight;
            if (index == cursor) {
                Fill(68, top, 1133, RowHeight - 4, Selected);
                Fill(68, top, 4, RowHeight - 4, Accent);
            } else if (row > 0) {
                Fill(86, top - 2, 1094, 1, Border);
            }

            const u32 icon = index == cursor ? Accent : Muted;
            if (entry.is_directory) {
                Fill(89, top + 14, 11, 4, icon);
                Fill(89, top + 18, 23, 14, icon);
            } else {
                Fill(92, top + 13, 16, 21, icon);
                Fill(96, top + 19, 8, 2, index == cursor ? Selected : Panel);
                Fill(96, top + 24, 8, 2, index == cursor ? Selected : Panel);
            }
            Label(entry.name, 133, top + 34, 26, Text, 1100);
            if (entry.is_directory) {
                Label(">", 1160, top + 32, 23, icon, 1187);
            }
        }
        if (entries.size() > VisibleRows) {
            constexpr int track = RowHeight * VisibleRows - 4;
            const int thumb = std::max(18, track * VisibleRows / static_cast<int>(entries.size()));
            const int offset = (track - thumb) * first / (static_cast<int>(entries.size()) - VisibleRows);
            Fill(1208, 159, 4, track, Border);
            Fill(1208, 159 + offset, 4, thumb, Accent);
        }

        if (!message.empty()) {
            Label(message, 57, 631, 23, Accent, 1224);
        }
        Fill(56, 648, 1168, 1, Border);
        if (!entries.empty()) {
            const bool folder = entries[cursor].is_directory;
            Label(chinese ? (folder ? "A  打开" : "A  启动") : (folder ? "A  Open" : "A  Launch"),
                  57, 686, 23, Text, 200);
        }
        Label(chinese ? "B  返回    X  设置    +  退出" : "B  Back    X  Settings    +  Exit",
              223, 686, 23, Text, 1224);
        framebufferEnd(&framebuffer);
        last_present = armGetSystemTick();
    }

    void PresentIdleFrame() {
        if (armTicksToNs(armGetSystemTick() - last_present) >= 50'000'000) {
            // The linear framebuffer retains the drawn menu between presentations.
            u32 unused_stride{};
            framebufferBegin(&framebuffer, &unused_stride);
            framebufferEnd(&framebuffer);
            last_present = armGetSystemTick();
        }
    }

    std::string_view Preparing() const {
        return chinese ? "正在准备游戏…" : "Preparing game...";
    }

    std::string_view LoadError() const {
        return chinese ? "无法启动，请检查日志，并确认 CIA 是已解密的游戏本体"
                       : "Cannot launch. Check the log and use a decrypted base game CIA.";
    }

private:
    Framebuffer framebuffer{};
    u64 last_present{};
    bool chinese{};
};

} // namespace

std::string SelectGameFile(const std::string& initial_directory,
                           const std::function<bool(const std::string&)>& is_game,
                           const std::function<std::string(const std::string&)>& prepare_game,
                           const std::function<void(Framebuffer&)>& open_settings) {
    PickerDisplay display;
    if (!display.Initialize()) {
        LOG_ERROR(Frontend, "Could not initialize the Switch game picker");
        return {};
    }
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad{};
    padInitializeDefault(&pad);
    padUpdate(&pad);

    std::string directory = initial_directory;
    auto entries = ReadDirectory(directory, is_game);
    int cursor = 0;
    int first = 0;
    display.Draw(directory, entries, cursor, first);

    while (appletMainLoop()) {
        padUpdate(&pad);
        const u64 pressed = padGetButtonsDown(&pad);
        if (pressed & HidNpadButton_Plus) {
            return {};
        }
        if (pressed & HidNpadButton_X) {
            display.OpenSettings(open_settings);
            if (!appletMainLoop()) {
                return {};
            }
            padUpdate(&pad);
            display.Draw(directory, entries, cursor, first);
        } else if ((pressed & HidNpadButton_B) && directory != SdRoot) {
            const auto slash = directory.rfind('/', directory.size() - 2);
            const std::string last = directory.substr(slash + 1, directory.size() - slash - 2);
            directory.resize(slash + 1);
            entries = ReadDirectory(directory, is_game);
            const auto previous = std::find_if(entries.begin(), entries.end(), [&](const Entry& entry) {
                return entry.is_directory && entry.name == last;
            });
            cursor = previous == entries.end() ? 0 : static_cast<int>(previous - entries.begin());
            first = std::max(0, cursor - VisibleRows + 1);
            display.Draw(directory, entries, cursor, first);
        } else if (!entries.empty()) {
            const int old_cursor = cursor;
            if (pressed & HidNpadButton_AnyUp) {
                cursor = std::max(cursor - 1, 0);
            } else if (pressed & HidNpadButton_AnyDown) {
                cursor = std::min(cursor + 1, static_cast<int>(entries.size()) - 1);
            }
            first = std::clamp(first, std::max(0, cursor - VisibleRows + 1), cursor);
            if (pressed & HidNpadButton_A) {
                const Entry& selected = entries[cursor];
                if (selected.is_directory) {
                    directory += selected.name + '/';
                    entries = ReadDirectory(directory, is_game);
                    cursor = first = 0;
                    display.Draw(directory, entries, cursor, first);
                } else {
                    display.Draw(directory, entries, cursor, first, display.Preparing());
                    auto path = prepare_game(directory + selected.name);
                    if (!path.empty()) {
                        return path;
                    }
                    display.Draw(directory, entries, cursor, first, display.LoadError());
                }
            } else if (cursor != old_cursor) {
                display.Draw(directory, entries, cursor, first);
            }
        }
        display.PresentIdleFrame();
        svcSleepThread(8'000'000);
    }
    return {};
}

} // namespace SwitchFrontend
