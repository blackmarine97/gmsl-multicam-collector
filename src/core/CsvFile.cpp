#include "core/CsvFile.hpp"

#include <system_error>
#include <utility>

namespace gmsl {

void CsvFile::open(std::filesystem::path path, std::string header) {
    close();
    path_ = std::move(path);
    header_ = std::move(header);
}

void CsvFile::close() {
    out_.close();
    path_.clear();
}

bool CsvFile::append(const std::string& row) {
    if (path_.empty()) return false;
    std::error_code ec;
    if (!out_.is_open()) {  // first row, or the last one failed
        size_ = std::filesystem::file_size(path_, ec);
        if (ec) size_ = 0;
        out_ = std::ofstream();
        out_.rdbuf()->pubsetbuf(nullptr, 0);  // one write per row, and nothing left over from a failed one
        out_.open(path_, std::ios::app);
        if (!out_) return false;
    }
    const std::string data = size_ == 0 ? header_ + row : row;
    out_ << data << std::flush;
    if (out_) {
        size_ += data.size();
        return true;
    }
    out_.close();
    std::filesystem::resize_file(path_, size_, ec);  // no half a row
    return false;
}

}  // namespace gmsl
