#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace gmsl::test {

/// The sync log files of a run, in segment order.
inline std::vector<std::filesystem::path> syncLogFiles(const std::filesystem::path& run) {
    std::vector<std::filesystem::path> files;
    for (const auto& item : std::filesystem::directory_iterator(run / "sync")) files.push_back(item.path());
    std::sort(files.begin(), files.end());
    return files;
}

/// Every row of a run's sync log, without the headers.
inline std::vector<std::string> syncLogLines(const std::filesystem::path& run) {
    std::vector<std::string> lines;
    for (const auto& file : syncLogFiles(run)) {
        std::ifstream in(file);
        std::string line;
        std::getline(in, line);
        while (std::getline(in, line)) lines.push_back(line);
    }
    return lines;
}

}  // namespace gmsl::test
