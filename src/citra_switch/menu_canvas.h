// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

namespace SwitchFrontend::MenuUi {

inline constexpr int Width = 1280;
inline constexpr int Height = 720;

constexpr std::uint32_t Color(std::uint32_t r, std::uint32_t g, std::uint32_t b) {
    return 0xff000000 | (b << 16) | (g << 8) | r;
}

inline constexpr auto Background = Color(15, 22, 33);
inline constexpr auto Panel = Color(24, 34, 48);
inline constexpr auto Border = Color(45, 61, 79);
inline constexpr auto Text = Color(240, 247, 251);
inline constexpr auto Muted = Color(168, 185, 199);
inline constexpr auto Accent = Color(99, 227, 190);
inline constexpr auto Selected = Color(37, 71, 73);

class Canvas {
public:
    Canvas();
    ~Canvas();
    bool Initialize();
    bool HasChinese() const;
    void SetTarget(std::uint32_t* pixels, std::uint32_t stride);
    void Fill(int x, int y, int width, int height, std::uint32_t color);
    void Label(std::string_view text, int x, int baseline, int size, std::uint32_t color, int right);

private:
    struct Fonts;
    std::unique_ptr<Fonts> fonts;
    std::uint32_t* pixels{};
    std::uint32_t stride{};
};

} // namespace SwitchFrontend::MenuUi
