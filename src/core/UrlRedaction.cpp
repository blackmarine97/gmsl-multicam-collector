#include "core/UrlRedaction.hpp"

namespace gmsl {

std::string redactUrls(std::string_view text) {
    std::string out;
    for (;;) {
        const auto scheme = text.find("://");
        if (scheme == std::string_view::npos) return out.append(text);
        out.append(text.substr(0, scheme + 3));
        text.remove_prefix(scheme + 3);
        std::string_view url = text.substr(0, text.find_first_of(" \t\r\n'\""));
        text.remove_prefix(url.size());
        // The last '@', although only one before the first '/' ends the password by the
        // standard: people write passwords with '/' and '@' unescaped, and those must not leak.
        if (const auto at = url.rfind('@'); at != std::string_view::npos) {
            out += "***";
            url.remove_prefix(at);
        }
        const auto query = url.find('?');
        out.append(url.substr(0, query));
        if (query != std::string_view::npos) out += "?***";
    }
}

}  // namespace gmsl
