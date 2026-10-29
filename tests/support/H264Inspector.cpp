#include "support/H264Inspector.hpp"

#include <fstream>
#include <iterator>

namespace gmsl::test {

std::vector<int> nalTypes(const std::vector<std::uint8_t>& b) {
    std::vector<int> types;
    for (std::size_t i = 0; i + 3 < b.size(); ++i) {
        // Start code 00 00 01 (a 4-byte 00 00 00 01 also contains this pattern).
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
            types.push_back(b[i + 3] & 0x1F);
            i += 3;
        }
    }
    return types;
}

std::vector<std::uint8_t> readFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace gmsl::test
