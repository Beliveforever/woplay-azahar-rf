// SPDX-FileCopyrightText: Azahar Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <utility>
#include <boost/locale/encoding_utf.hpp>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <switch.h>

#include "citra_switch/menu_canvas.h"

namespace SwitchFrontend::MenuUi {

struct Canvas::Fonts {
    ~Fonts() {
        if (library) {
            FT_Done_FreeType(library);
        }
        if (initialized) {
            plExit();
        }
    }

    FT_Library library{};
    std::array<FT_Face, 4> faces{};
    bool initialized{};

    void LoadFont(FT_Face& face, PlSharedFontType type) {
        PlFontData data{};
        if (R_SUCCEEDED(plGetSharedFontByType(&data, type))) {
            FT_New_Memory_Face(library, static_cast<const FT_Byte*>(data.address), data.size, 0,
                               &face);
        }
    }

    std::pair<FT_Face, FT_UInt> Glyph(char32_t codepoint) const {
        for (const FT_Face face : faces) {
            if (face) {
                const FT_UInt index = FT_Get_Char_Index(face, codepoint);
                if (index) {
                    return {face, index};
                }
            }
        }
        return {faces[0], 0};
    }

};

Canvas::Canvas() = default;
Canvas::~Canvas() = default;

bool Canvas::Initialize() {
    fonts = std::make_unique<Fonts>();
    fonts->initialized = R_SUCCEEDED(plInitialize(PlServiceType_User));
    if (!fonts->initialized || FT_Init_FreeType(&fonts->library) != 0) {
        return false;
    }
    fonts->LoadFont(fonts->faces[0], PlSharedFontType_Standard);
    fonts->LoadFont(fonts->faces[1], PlSharedFontType_ChineseSimplified);
    fonts->LoadFont(fonts->faces[2], PlSharedFontType_ExtChineseSimplified);
    fonts->LoadFont(fonts->faces[3], PlSharedFontType_ChineseTraditional);
    return fonts->faces[0] != nullptr;
}

bool Canvas::HasChinese() const {
    return fonts->Glyph(U'选').second != 0 && fonts->Glyph(U'启').second != 0;
}

void Canvas::SetTarget(u32* target, u32 row_stride) {
    pixels = target;
    stride = row_stride;
}

void Canvas::Fill(int x, int y, int width, int height, u32 color) {
    for (int row = y; row < y + height; ++row) {
        std::fill_n(pixels + row * stride + x, width, color);
    }
}

void Canvas::Label(std::string_view text, int x, int baseline, int size, u32 color, int right) {
    for (const FT_Face face : fonts->faces) {
        if (face) {
            FT_Set_Pixel_Sizes(face, 0, size);
        }
    }
    const auto characters = boost::locale::conv::utf_to_utf<char32_t>(text.data(),
                                                                      text.data() + text.size());
    for (const char32_t character : characters) {
        const auto [face, index] = fonts->Glyph(character);
        if (FT_Load_Glyph(face, index, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) != 0) {
            continue;
        }
        const auto glyph = face->glyph;
        const int advance = static_cast<int>(glyph->advance.x >> 6);
        if (x + advance > right) {
            break;
        }
        const auto& bitmap = glyph->bitmap;
        for (int row = 0; row < static_cast<int>(bitmap.rows); ++row) {
            const int y = baseline - glyph->bitmap_top + row;
            if (y < 0 || y >= Height) {
                continue;
            }
            for (int column = 0; column < static_cast<int>(bitmap.width); ++column) {
                const int px = x + glyph->bitmap_left + column;
                if (px >= 0 && px < right) {
                    const u32 alpha = bitmap.buffer[row * bitmap.pitch + column];
                    u32& dest = pixels[y * stride + px];
                    u32 rgb = 0xff000000;
                    for (unsigned shift = 0; shift < 24; shift += 8) {
                        const u32 from = (dest >> shift) & 0xff;
                        const u32 to = (color >> shift) & 0xff;
                        rgb |= ((from * (255 - alpha) + to * alpha) / 255) << shift;
                    }
                    dest = rgb;
                }
            }
        }
        x += advance;
    }
}


} // namespace SwitchFrontend::MenuUi
