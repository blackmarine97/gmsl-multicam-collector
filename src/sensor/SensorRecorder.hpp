#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#include <thread>

#include "core/BoundedQueue.hpp"
#include "core/CsvFile.hpp"
#include "sensor/ISensorSource.hpp"
#include "storage/SegmentTimeline.hpp"

namespace gmsl {

/// Consumer: writes samples to <root>/sensors/<id>_seg<index>.csv. The split
/// follows the video segments on `timeline`: sensor file N covers exactly the
/// instants of video segment N, so the two can be deleted and analysed together.
/// File I/O happens on its own thread so a slow disk never stalls the sampler.
///
/// Video runs behind the sensors (transfer latency and the sync wait), so a sample
/// waits until the video has passed its time. If the video stops moving (no
/// camera), samples are written without waiting, to the segment the timeline
/// gives or the next index the video will use.
class SensorRecorder final : public ISensorSampleSink {
public:
    /// Longest wait for the video to catch up with one sample.
    static constexpr std::chrono::milliseconds kVideoWait{500};

    SensorRecorder(std::filesystem::path root, const SegmentTimeline& timeline, std::size_t queueCapacity);
    ~SensorRecorder() override;

    void onSample(const SensorSample& sample) override;
    void start();
    void stop();
    /// Follows the video recording state: off closes the open files and discards
    /// samples (the live values for status reports come from SensorSnapshotCache).
    void setRecording(bool enabled);

    std::uint64_t samplesWritten() const { return written_.load(); }
    /// Samples lost because their file could not be written.
    std::uint64_t writeErrors() const { return writeErrors_.load(); }
    std::uint64_t samplesDropped() const { return queue_.droppedCount(); }

private:
    struct OpenFile {
        CsvFile out;
        std::uint64_t index{0};
    };
    /// A queued sample, or (no descriptor) the close marker of a recording.
    /// `minIndex` is the first index the sample's recording may use. Every item
    /// carries it, so a close marker that DropOldest evicted from a full queue
    /// loses nothing: the next recording's first sample closes the files instead.
    struct Item {
        SensorSample sample;
        std::uint64_t minIndex{0};
    };

    void run();
    void startRecordingFrom(std::uint64_t minIndex);
    void write(const SensorSample& sample);
    void closeFiles();
    void waitForVideo(TimestampNs ts);

    std::filesystem::path root_;
    const SegmentTimeline& timeline_;
    // The check of recording_ and the push happen under one lock, as do the switch
    // and the close marker: a sample can never land behind the marker and reopen a
    // file after recording stopped.
    std::mutex recordingMutex_;
    bool recording_{true};
    std::uint64_t recordingMinIndex_{0};  // under recordingMutex_
    BoundedQueue<Item> queue_;
    std::thread thread_;
    std::atomic<std::uint64_t> written_{0};
    std::atomic<std::uint64_t> writeErrors_{0};

    // Worker-thread only.
    std::map<std::string, OpenFile> files_;
    std::uint64_t minIndex_{0};                 // no sample goes to a segment of an earlier recording
    std::optional<TimestampNs> stalledAt_;      // video position when a wait last timed out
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
