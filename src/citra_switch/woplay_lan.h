// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

struct WoPauseFrame;

namespace Core {
class System;
}

namespace SwitchFrontend {
void InitWoPlayNetwork();
void ShutdownWoPlayNetwork();
void PrepareWoPlayRoom(WoPauseFrame& frame);
void ActivateWoPlayRoom(Core::System& system, int row);
} // namespace SwitchFrontend
