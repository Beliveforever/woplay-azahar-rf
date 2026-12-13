// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>

namespace SwitchFrontend {

std::size_t GetUnusableHeapBytes();
#ifdef AZAHAR_WOPLAY_MODULE
void LogReturnHeap(const char* stage);
#endif

} // namespace SwitchFrontend
