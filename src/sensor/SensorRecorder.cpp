#include "sensor/SensorRecorder.hpp"

#include <cstdio>
#include <iomanip>
#include <utility>

#include "core/Logger.hpp"

namespace gmsl {

SensorRecorder::SensorRecorder(std::filesystem::path root, TimestampNs segmentDuration, std::size_t queueCapacity)
    : root_(std::move(root)), segmentDuration_(segmentDuration), queue_(queueCapacity, OverflowPolicy::DropOldest) {}

SensorRecorder::~SensorRecorder() { stop(); }

void SensorRecorder::onSample(const SensorSample& sample) {
    std::lock_guard lock(recordingMutex_);
    if (recording_) queue_.push(sample);  // DropOldest: never blocks under the lock
}

void SensorRecorder::setRecording(bool enabled) {
    std::lock_guard lock(recordingMutex_);
    const bool was = std::exchange(recording_, enabled);
    if (was && !enabled) queue_.push(SensorSample{});  // close marker: the last item of this recording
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

void SensorRecorder::setSegmentDuration(TimestampNs duration) { segmentDuration_.store(duration); }

void SensorRecorder::run() {
    while (auto sample = queue_.pop()) {
        try {
            if (sample->descriptor) {
                write(*sample);
            } else {
                closeFiles();
            }
        } catch (const std::exception& e) {
            LOG_ERROR("sensor", "write failed: " << e.what());
        }
    }
    files_.clear();  // closes and flushes all files
}

void SensorRecorder::closeFiles() {
    for (auto& [id, file] : files_) {
        file.out.close();
        file.scheduler.reset();  // next sample starts a new file; indices never repeat
    }
}

void SensorRecorder::write(const SensorSample& sample) {
    const auto& desc = *sample.descriptor;
    auto it = files_.find(desc.id);
    if (it == files_.end()) it = files_.emplace(desc.id, segmentDuration_.load()).first;
    OpenFile& file = it->second;

    file.scheduler.setDuration(segmentDuration_.load());
    const auto assignment = file.scheduler.assign(sample.timestampNs);
    if (assignment.startsNewSegment || !file.out.is_open()) {
        file.out.close();
        char name[128];
        std::snprintf(name, sizeof(name), "%s_seg%06llu.csv", desc.id.c_str(),
                      static_cast<unsigned long long>(assignment.index));
        file.out.open(root_ / "sensors" / name, std::ios::trunc);
        file.out << "timestamp_ns";
        for (const auto& field : desc.fields) file.out << ',' << field << '_' << desc.unit;
        file.out << '\n';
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
