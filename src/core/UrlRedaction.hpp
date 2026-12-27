#pragma once

#include <string>
#include <string_view>

namespace gmsl {

/// Hides what grants access in every URL within `text`: the user name and password, and the
/// query, which often holds a token. rtsp://admin:pw@cam/1?t=x becomes rtsp://***@cam/1?***.
/// Used wherever a camera address could reach a log or a file. Text without "://" is kept.
std::string redactUrls(std::string_view text);

}  // namespace gmsl
