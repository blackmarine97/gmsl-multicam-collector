#include <gtest/gtest.h>

#include <thread>

#include "capture/FsyncTriggerGenerator.hpp"
#include "capture/SimulatedGmslCamera.hpp"
#include "sync/SyncMonitor.hpp"
#include "sync/SyncStage.hpp"
#include "support/FakeVideoDevice.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
/// Capture + sync only (no encoding) for `duration`; returns the sync report.
SyncReport runCapture(SyncMode mode, std::chrono::milliseconds duration, double jitterUs = 150.0) {
    SteadyClock clock;
    auto pool = FrameBufferPool::create(VideoFrame::i420Size(320, 240), 16, 64);
    FsyncTriggerGenerator trigger(clock, 30.0);

    SyncConfig sc;
    sc.channelCount = 4;
    SyncStage stage(sc, clock, 64);
    SyncMonitor monitor(4, sc.maxSkewNs);
    stage.addListener(monitor);

    std::vector<std::unique_ptr<SimulatedGmslCamera>> cams;
    const double ppm[] = {-40.0, 15.0, 35.0, -10.0};
    for (int ch = 0; ch < 4; ++ch) {
        CameraSimConfig c;
        c.channel = ch;
        c.width = 320;
        c.height = 240;
        c.mode = mode;
        c.sensorOffsetNs = ch * 80 * kNsPerUs;
        c.jitterStdNs = usToNs(jitterUs);
        c.freeRunPpm = ppm[ch];
        c.seed = 77 + static_cast<std::uint64_t>(ch);
        cams.push_back(std::make_unique<SimulatedGmslCamera>(c, clock, &trigger, pool));
    }

    stage.start();
    for (auto& c : cams) c->start(stage);
    trigger.start();
    std::this_thread::sleep_for(duration);
    trigger.stop();
    for (auto& c : cams) c->stop();
    stage.stop();
    return monitor.snapshot();
}
}  // namespace

TEST(SyncModeIntegration, FsyncKeepsEveryCompleteSetWithinTwoMilliseconds) {
    const auto r = runCapture(SyncMode::Fsync, 2s);
    EXPECT_GE(r.completeSets, 50u);
    EXPECT_EQ(r.outOfSpecSets, 0u);
    EXPECT_LE(r.maxSkewUs, 2000);
    EXPECT_LE(r.partialSets, r.sets / 20) << "almost all sets complete";
    EXPECT_TRUE(r.locked);
    EXPECT_LE(r.windowMaxSkewUs, 2000);
}

/// Negative control: proves the 2 ms result comes from the shared trigger and
/// that the verification would catch a broken sync. Free-running sensors
/// power up at random phases, so channels are up to half a period apart.
TEST(SyncModeIntegration, FreeRunCannotMeetTheRequirement) {
    const auto r = runCapture(SyncMode::FreeRun, 2s);
    const bool violates = r.outOfSpecSets > 0 || r.partialSets > r.sets / 2;
    EXPECT_TRUE(violates) << "complete=" << r.completeSets << " partial=" << r.partialSets
                          << " outOfSpec=" << r.outOfSpecSets << " max=" << r.maxSkewUs;
    EXPECT_FALSE(r.locked) << "the status report must not claim sync it does not have";
}

/// Regression: an exception in the sink escaped the capture thread, and
/// std::terminate ended the whole process.
TEST(SimulatedGmslCamera, AFrameThatThrowsIsDroppedAndCaptureGoesOn) {
    SteadyClock clock;
    auto pool = FrameBufferPool::create(VideoFrame::i420Size(32, 16), 2, 8);
    FsyncTriggerGenerator trigger(clock, 100.0);
    test::FrameCollector sink;
    sink.throwNext = 2;
    CameraSimConfig c;
    c.width = 32;
    c.height = 16;
    c.fps = 100.0;
    c.latencyMinNs = c.latencyMaxNs = 0;
    SimulatedGmslCamera cam(c, clock, &trigger, pool);
    cam.start(sink);
    trigger.start();
    EXPECT_TRUE(sink.waitFor(3));
    trigger.stop();
    cam.stop();
    EXPECT_EQ(cam.stats().framesLost, 2u);
    EXPECT_GE(cam.stats().framesDelivered, 3u);
}

/// Margin check: even with 2x the nominal sensor jitter, FSYNC stays in spec.
TEST(SyncModeIntegration, FsyncHasMarginUnderDoubleJitter) {
    const auto r = runCapture(SyncMode::Fsync, 1500ms, 300.0);
    EXPECT_EQ(r.outOfSpecSets, 0u) << "max=" << r.maxSkewUs;
}
