#include "sensor/SensorRecorder.hpp"

#include <algorithm>
#include <cstdio>
#include <iomanip>
#include <system_error>
#include <utility>

#include "core/Logger.hpp"

namespace gmsl {

SensorRecorder::SensorRecorder(std::filesystem::path root, const SegmentTimeline& timeline, std::size_t queueCapacity)
    : root_(std::move(root)), timeline_(timeline), queue_(queueCapacity, OverflowPolicy::DropOldest) {}

SensorRecorder::~SensorRecorder() { stop(); }

void SensorRecorder::onSample(const SensorSample& sample) {
    std::lock_guard lock(recordingMutex_);
    if (recording_) queue_.push(sample);  // DropOldest: never blocks under the lock
}

void SensorRecorder::setRecording(bool enabled) {
    std::lock_guard lock(recordingMutex_);
    const bool was = std::exchange(recording_, enabled);
    if (was && !enabled) {
        // Close marker: the last item of this recording. It has no descriptor and
        // carries, in place of a time, the first index the next recording can use.
        // Read now, before the video side can start that recording.
        SensorSample marker;
        marker.timestampNs = static_cast<TimestampNs>(timeline_.nextIndex());
        queue_.push(std::move(marker));
    }
}

void SensorRecorder::start() {
    if (thread_.joinable()) return;
    std::filesystem::create_directories(root_ / "sensors");
    thread_ = std::thread(&SensorRecorder::run, this);
}

void SensorRecorder::stop() {
    queue_.close();
    if (thread_.joinable()) thread_.join();
}

void SensorRecorder::run() {
    while (auto sample = queue_.pop()) {
        try {
            if (sample->descriptor) {
                write(*sample);
            } else {
                closeFiles();
                minIndex_ = std::max(minIndex_, static_cast<std::uint64_t>(sample->timestampNs));
            }
        } catch (const std::exception& e) {
            LOG_ERROR("sensor", "write failed: " << e.what());
        }
    }
    files_.clear();  // closes and flushes all files
}

void SensorRecorder::closeFiles() {
    for (auto& [id, file] : files_) file.out.close();
}

void SensorRecorder::waitForVideo(TimestampNs ts) {
    // Once a wait has timed out, do not wait again until the video moves: a stopped
    // pipeline must not cost kVideoWait per queued sample.
    if (stalledAt_ && *stalledAt_ == timeline_.latest()) return;
    if (timeline_.waitCovered(ts, minIndex_, kVideoWait)) {
        stalledAt_.reset();
    } else {
        stalledAt_ = timeline_.latest();
    }
}

void SensorRecorder::write(const SensorSample& sample) {
    const auto& desc = *sample.descriptor;
    waitForVideo(sample.timestampNs);
    const std::uint64_t index = timeline_.indexAt(sample.timestampNs, minIndex_).value_or(minIndex_);

    OpenFile& file = files_[desc.id];
    // Samples of one sensor come in time order, so the index only grows. Should the
    // timeline ever answer an older one, stay in the current file.
    if (!file.out.is_open() || index > file.index) {
        file.out.close();
        file.index = index;
        char name[128];
        std::snprintf(name, sizeof(name), "%s_seg%06llu.csv", desc.id.c_str(), static_cast<unsigned long long>(index));
        const auto path = root_ / "sensors" / name;
        std::error_code ec;
        const bool fresh = !std::filesystem::exists(path, ec) || std::filesystem::file_size(path, ec) == 0;
        file.out.open(path, std::ios::app);  // a segment may be reopened, e.g. no video between stop and start
        if (fresh) {
            file.out << "timestamp_ns";
            for (const auto& field : desc.fields) file.out << ',' << field << '_' << desc.unit;
            file.out << '\n';
        }
    }
    file.out << sample.timestampNs << std::fixed << std::setprecision(4);
    for (double v : sample.values) file.out << ',' << v;
    file.out << '\n';
    written_.fetch_add(1);
}

void SensorSnapshotCache::onSample(const SensorSample& sample) {
    std::lock_guard lock(mutex_);
    latest_[sample.descriptor->id] = sample;
}

std::vector<SensorSample> SensorSnapshotCache::latest() const {
    std::lock_guard lock(mutex_);
    std::vector<SensorSample> out;
    out.reserve(latest_.size());
    for (const auto& [id, s] : latest_) out.push_back(s);
    return out;
}

}  // namespace gmsl
