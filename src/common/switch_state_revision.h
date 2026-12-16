// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string_view>

namespace Common::SwitchState {
// The released 1.1.9 reader only accepts this id. Keep writing it until the
// serialized layout changes, independently of renderer and frontend commits.
inline constexpr char Revision[] = "ba7d99ecc9beca28d8d2a9350b6e56cccce67956";

constexpr bool CanRead(std::string_view revision) {
    // Known WoPlay Switch builds with the same CST layout. Never accept
    // arbitrary revisions: Boost restores into the running machine.
    return revision == Revision ||
           revision == "7daa9096bd5a7a356aa144076889ee9e8946788b" || // 1.1.9-diag.1
           revision == "492e4d44199e4c7dc9bcdd135e9f928813f1e7ac" ||
           revision == "d9f1bc6c3dca5e029112e499c3e971a04691c810" ||
           revision == "47bea24d359270752d1f1fd4aa98fc437857d25f" ||
           revision == "b36570a5ad88ab60a60714a3f1634e0df85a6371";
}
} // namespace Common::SwitchState
