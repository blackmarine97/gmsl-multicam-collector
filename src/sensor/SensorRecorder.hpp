#pragma once

#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <vector>
#include <thread>

#include "core/BoundedQueue.hpp"
#include "sensor/ISensorSource.hpp"
#include "storage/SegmentScheduler.hpp"

namespace gmsl {

/// Consumer: writes samples to <root>/sensors/<id>_seg<index>.csv, rotating with
/// the same duration as video so a video segment and its sensor files cover the
/// same time span. File I/O happens on its own thread so a slow disk never
/// stalls the sampler.
class SensorRecorder final : public ISensorSampleSink {
public:
    SensorRecorder(std::filesystem::path root, TimestampNs segmentDuration, std::size_t queueCapacity);
    ~SensorRecorder() override;

    void onSample(const SensorSample& sample) override;
    void start();
    void stop();
    void setSegmentDuration(TimestampNs duration);
    /// Follows the video recording state: off closes the open files and discards
    /// samples (the live values for status reports come from SensorSnapshotCache).
    void setRecording(bool enabled);

    std::uint64_t samplesWritten() const { return written_.load(); }
    std::uint64_t samplesDropped() const { return queue_.droppedCount(); }

private:
    struct OpenFile {
        std::ofstream out;
        SegmentScheduler scheduler;
        explicit OpenFile(TimestampNs duration) : scheduler(duration) {}
    };

    void run();
    void write(const SensorSample& sample);
    void closeFiles();

    std::filesystem::path root_;
    std::atomic<TimestampNs> segmentDuration_;
    // The check of recording_ and the push happen under one lock, as do the switch
    // and the close marker: a sample can never land behind the marker and reopen a
    // file after recording stopped.
    std::mutex recordingMutex_;
    bool recording_{true};
    BoundedQueue<SensorSample> queue_;
    std::map<std::string, OpenFile> files_;  // worker-thread only
    std::thread thread_;
    std::atomic<std::uint64_t> written_{0};
};

/// Keeps the latest sample of every sensor for status reporting.
class SensorSnapshotCache final : public ISensorSampleSink {
public:
    void onSample(const SensorSample& sample) override;
    std::vector<SensorSample> latest() const;

private:
    mutable std::mutex mutex_;
    std::map<std::string, SensorSample> latest_;
};

}  // namespace gmsl
