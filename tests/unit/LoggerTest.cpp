#include <gtest/gtest.h>

#include <algorithm>
#include <string>

#include "core/Logger.hpp"
#include "core/UrlRedaction.hpp"

using namespace gmsl;

/// Regression: a command name with a line break in it could write lines that looked real.
TEST(Logger, AMessageIsAlwaysOneLine) {
    testing::internal::CaptureStderr();
    Logger::write(LogLevel::Error, "t", "command 'x\n2026-01-01 [INFO ] forged\r\x1b[2J'\ttab \xEA\xB0\x80");
    const std::string out = testing::internal::GetCapturedStderr();
    EXPECT_EQ(std::count(out.begin(), out.end(), '\n'), 1);
    EXPECT_NE(out.find("x\\n2026-01-01"), std::string::npos) << out;
    EXPECT_NE(out.find("forged\\x0D\\x1B[2J'\ttab \xEA\xB0\x80"), std::string::npos) << "UTF-8 is kept: " << out;
}

TEST(Logger, LongMessagesAreCut) {
    testing::internal::CaptureStderr();
    Logger::write(LogLevel::Error, "t", std::string(60'000, 'a'));
    EXPECT_LT(testing::internal::GetCapturedStderr().size(), 5000u);
}

TEST(UrlRedaction, HidesPasswordsAndTokens) {
    EXPECT_EQ(redactUrls("rtsp://admin:pw@10.0.0.2:554/s1"), "rtsp://***@10.0.0.2:554/s1");
    EXPECT_EQ(redactUrls("rtsp://admin:p/w@x@cam/s1"), "rtsp://***@cam/s1") << "unescaped characters in the password";
    EXPECT_EQ(redactUrls("https://h/live.m3u8?token=abc"), "https://h/live.m3u8?***");
    EXPECT_EQ(redactUrls("a 'rtsp://u:p@h/1': bad, http://v:q@i/2?k=1 too"), "a 'rtsp://***@h/1': bad, http://***@i/2?*** too");
}

TEST(UrlRedaction, KeepsEverythingElse) {
    for (const char* text : {"", "samples/input/ch0.mp4", "/data/a@b?.mp4", "udp://0.0.0.0:5000", "http://localhost:8080"})
        EXPECT_EQ(redactUrls(text), text);
}
