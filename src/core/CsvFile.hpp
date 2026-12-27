#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

namespace gmsl {

/// A CSV file that grows by whole rows. Each row goes to the file in one write, so a
/// process that is killed loses no row it has appended, and a reader never sees half
/// of one. A row that does not fit (disk full) is taken back and reported, and the
/// next append() tries again. Not thread-safe.
class CsvFile {
public:
    /// Rows go to `path` from now on, after what it already holds. `header` (with its
    /// newline) is written with the first row of an empty file.
    void open(std::filesystem::path path, std::string header);
    void close();
    bool isOpen() const { return !path_.empty(); }
    /// `row` ends with a newline. False if it could not be written.
    bool append(const std::string& row);

private:
    std::filesystem::path path_;
    std::string header_;
    std::ofstream out_;
    std::uintmax_t size_{0};  // of the whole rows in the file
};

}  // namespace gmsl
