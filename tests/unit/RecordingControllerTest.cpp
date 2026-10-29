#include <gtest/gtest.h>

#include <cmath>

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
    EXPECT_NE(f.controller.setSegmentDuration(0.5), "");
    EXPECT_NE(f.controller.setSegmentDuration(7200), "");
    EXPECT_EQ(f.controller.setBitrate(8000), "");
    EXPECT_NE(f.controller.setBitrate(50), "");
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
