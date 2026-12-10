#include <gtest/gtest.h>

#include <cmath>

#include "app/AppConfig.hpp"
#include "app/RecordingController.hpp"

using namespace gmsl;

namespace {
struct Fixture {
    SteadyClock clock;
    FsyncTriggerGenerator trigger{clock, 30.0};
    SegmentScheduler scheduler{10 * kNsPerSec};
    RecordingDispatcher dispatcher{{}, scheduler};
    RecordingController controller{[this] {
                                       RecordingController::Targets t;
                                       t.trigger = &trigger;
                                       t.dispatcher = &dispatcher;
                                       t.scheduler = &scheduler;
                                       return t;
                                   }(),
                                   30.0, 20.0, 30.0};
};
}  // namespace

TEST(RecordingController, FrameRateIsValidatedAndAppliedToTrigger) {
    Fixture f;
    EXPECT_EQ(f.controller.setFrameRate(25.0), "");
    EXPECT_DOUBLE_EQ(f.trigger.frameRate(), 25.0);
    EXPECT_DOUBLE_EQ(f.controller.frameRate(), 25.0);

    EXPECT_NE(f.controller.setFrameRate(19.9), "");
    EXPECT_NE(f.controller.setFrameRate(31.0), "");
    EXPECT_NE(f.controller.setFrameRate(std::nan("")), "");
    EXPECT_DOUBLE_EQ(f.trigger.frameRate(), 25.0) << "rejected values must not change state";
}

TEST(RecordingController, SegmentDurationAndBitrateBounds) {
    Fixture f;
    EXPECT_EQ(f.controller.setSegmentDuration(30), "");
    EXPECT_EQ(f.scheduler.duration(), 30 * kNsPerSec);
    EXPECT_NE(f.controller.setSegmentDuration(0.4), "");
    EXPECT_NE(f.controller.setSegmentDuration(7200), "");
    EXPECT_EQ(f.controller.setBitrate(8000), "");
    EXPECT_NE(f.controller.setBitrate(50), "");
    EXPECT_NE(f.controller.setBitrate(60'000), "");
}

/// Regression: the startup configuration accepted 0.5 s segments and 1,000,000 kbps,
/// the remote commands refused them (minimum 1 s, maximum 50,000 kbps).
TEST(RecordingController, AcceptsExactlyWhatTheConfigurationAccepts) {
    Fixture f;
    auto configAccepts = [](double seconds, int kbps) {
        AppConfig c;
        c.video.segmentSeconds = seconds;
        c.video.bitrateKbps = kbps;
        try {
            c.validate();
            return true;
        } catch (const std::invalid_argument&) {
            return false;
        }
    };
    for (double s : {0.4, 0.5, 1.0, 3600.0, 3601.0})
        EXPECT_EQ(f.controller.setSegmentDuration(s).empty(), configAccepts(s, 4000)) << s << " s";
    for (int k : {99, 100, 50'000, 50'001, 1'000'000})
        EXPECT_EQ(f.controller.setBitrate(k).empty(), configAccepts(10, k)) << k << " kbps";
}

TEST(RecordingController, RecordingToggle) {
    Fixture f;
    EXPECT_TRUE(f.controller.isRecording());
    f.controller.stopRecording();
    EXPECT_FALSE(f.dispatcher.isRecording());
    f.controller.startRecording();
    EXPECT_TRUE(f.controller.isRecording());
}

TEST(RecordingController, StatusRequestCallbackIsOptional) {
    Fixture f;
    EXPECT_NO_THROW(f.controller.requestStatusReport());
    int calls = 0;
    f.controller.setStatusReportRequest([&] { ++calls; });
    f.controller.requestStatusReport();
    EXPECT_EQ(calls, 1);
}
