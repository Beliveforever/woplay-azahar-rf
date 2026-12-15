// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace Vulkan {
// Move the marker last. If we lose power during recovery, the next boot will
// finish isolating this title before attempting to load any of its caches.
inline bool QuarantineInterruptedCache(const std::filesystem::path& marker,
                                       const std::vector<std::filesystem::path>& caches) {
    namespace fs = std::filesystem;
    const auto isolate = [](const fs::path& path) {
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (status.type() == fs::file_type::not_found) return true;
        if (ec || !fs::is_regular_file(status)) return false;
        for (unsigned i = 0; i < 16; ++i) {
            auto backup = path;
            backup += ".interrupted-" + std::to_string(i);
            const auto previous = fs::symlink_status(backup, ec);
            if (previous.type() == fs::file_type::not_found) {
                fs::rename(path, backup, ec);
                return !ec;
            }
            if (ec) return false;
        }
        return false;
    };
    for (const auto& path : caches) {
        if (!isolate(path)) return false;
    }
    return isolate(marker);
}
} // namespace Vulkan
