#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Cheats::SwitchFiles {
namespace fs = std::filesystem;
inline std::vector<fs::path> extra_dirs;

inline std::string Lower(std::string value) {
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return value;
}

// Match a complete 16-hex-digit TID, never another region or an update TID.
inline bool Matches(std::string name, const std::string& tid) {
    name = Lower(name);
    for (auto pos = name.find(tid); pos != name.npos; pos = name.find(tid, pos + 1)) {
        constexpr std::string_view hex = "0123456789abcdef";
        if ((pos == 0 || hex.find(name[pos - 1]) == hex.npos) &&
            (pos + tid.size() == name.size() || hex.find(name[pos + tid.size()]) == hex.npos))
            return true;
    }
    return false;
}

inline std::vector<std::string> Find(const fs::path& dir, std::uint64_t id) {
    std::vector<std::string> paths;
    std::error_code ec;
    if (!id || !fs::is_directory(fs::symlink_status(dir, ec))) return paths;
    char buffer[17]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(id));
    const std::string tid(buffer);
    const auto add = [&](const fs::path& file) {
        std::error_code error;
        if (fs::is_regular_file(fs::symlink_status(file, error)) &&
            fs::file_size(file, error) <= 4 * 1024 * 1024 && !error) {
            paths.push_back(file.string());
        }
    };
    // Avoid a full directory walk on SD cards containing a large cheat collection.
    add(dir / (tid + ".txt"));
    if (paths.empty()) {
        auto upper = tid;
        for (char& c : upper) if (c >= 'a' && c <= 'f') c -= 'a' - 'A';
        add(dir / (upper + ".txt"));
    }
    if (!paths.empty()) return paths;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& file = it->path();
        if (Lower(file.filename().string()) == tid && fs::is_directory(it->symlink_status(ec))) {
            add(file / "cheats.txt");
        } else if (Lower(file.extension().string()) == ".txt" && Matches(file.stem().string(),tid)) {
            add(file);
        }
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}
} // namespace Cheats::SwitchFiles
