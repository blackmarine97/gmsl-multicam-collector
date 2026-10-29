#include <gtest/gtest.h>

#include <algorithm>

#include "codec/X264Encoder.hpp"
#include "support/H264Inspector.hpp"
#include "support/TestFrames.hpp"

using namespace gmsl;
using gmsl::test::makeFrame;
using gmsl::test::nalTypes;

namespace {
EncoderSettings smallSettings() {
    EncoderSettings s;
    s.width = 320;
    s.height = 240;
    s.fps = 30;
    s.bitrateKbps = 500;
    s.keyintFrames = 30;
    s.threads = 1;
    return s;
}
bool contains(const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }
constexpr TimestampNs kPeriod = 33'333'333;
}  // namespace

TEST(X264Encoder, FirstPacketIsKeyframeWithParameterSets) {
    X264Encoder enc;
    enc.open(smallSettings());
    auto packets = enc.encode(makeFrame(0, kNsPerSec, 320, 240), false);
    ASSERT_EQ(packets.size(), 1u) << "zerolatency tune: one packet per input frame";
    EXPECT_TRUE(packets[0].keyframe);
    EXPECT_EQ(packets[0].pts, kNsPerSec / kNsPerUs);
    const auto nals = nalTypes(packets[0].data);
    EXPECT_TRUE(contains(nals, 7)) << "SPS";
    EXPECT_TRUE(contains(nals, 8)) << "PPS";
    EXPECT_TRUE(contains(nals, 5)) << "IDR slice";
}

TEST(X264Encoder, ForcedKeyframeProducesIdr) {
    X264Encoder enc;
    enc.open(smallSettings());
    for (int i = 0; i < 5; ++i) {
        auto p = enc.encode(makeFrame(0, kNsPerSec + i * kPeriod, 320, 240, i), false);
        if (i > 0) EXPECT_FALSE(p.at(0).keyframe);
    }
    auto forced = enc.encode(makeFrame(0, kNsPerSec + 5 * kPeriod, 320, 240, 5), true);
    EXPECT_TRUE(forced.at(0).keyframe);
    EXPECT_TRUE(contains(nalTypes(forced[0].data), 5));
    EXPECT_TRUE(contains(nalTypes(forced[0].data), 7)) << "repeat headers on every IDR";
}

TEST(X264Encoder, RespectsKeyframeInterval) {
    X264Encoder enc;
    auto s = smallSettings();
    s.keyintFrames = 10;
    enc.open(s);
    int keyframes = 0;
    for (int i = 0; i < 30; ++i) keyframes += enc.encode(makeFrame(0, i * kPeriod, 320, 240, i), false).at(0).keyframe;
    EXPECT_EQ(keyframes, 3);
}

TEST(X264Encoder, FlushClosesAndRejectsMismatchedFrames) {
    X264Encoder enc;
    EXPECT_THROW(enc.encode(makeFrame(0, 0, 320, 240), false), std::logic_error);
    enc.open(smallSettings());
    EXPECT_THROW(enc.encode(makeFrame(0, 0, 640, 480), false), std::invalid_argument);
    enc.flush();
    EXPECT_FALSE(enc.isOpen());
    EXPECT_THROW(
        [] {
            X264Encoder e;
            auto s = smallSettings();
            s.preset = "warp-speed";
            e.open(s);
        }(),
        std::invalid_argument);
}
