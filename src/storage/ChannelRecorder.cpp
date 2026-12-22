#include "storage/ChannelRecorder.hpp"

#include <chrono>

#include "core/Logger.hpp"

namespace gmsl {

ChannelRecorder::ChannelRecorder(int channel, std::unique_ptr<IVideoEncoder> encoder, EncoderSettings settings,
                                 std::unique_ptr<ISegmentWriter> writer, std::size_t queueCapacity)
    : channel_(channel),
      encoder_(std::move(encoder)),
      settings_(std::move(settings)),
      writer_(std::move(writer)),
      queue_(queueCapacity, OverflowPolicy::Block),
      bitrateKbps_(settings_.bitrateKbps),
      fps_(settings_.fps) {}

ChannelRecorder::~ChannelRecorder() { stop(); }

void ChannelRecorder::start() {
    if (started_.exchange(true)) return;
    thread_.start([this] {
        try {
            run();
        } catch (...) {
            queue_.close();  // or submit() would block for ever on the full queue
            throw;
        }
    });
}

void ChannelRecorder::stop() {
    queue_.close();
    thread_.join();
}

void ChannelRecorder::submit(EncodeJob job) { queue_.push(std::move(job)); }

void ChannelRecorder::setBitrateKbps(int kbps) { bitrateKbps_.store(kbps); }

void ChannelRecorder::setFrameRate(double fps) { fps_.store(fps); }

RecorderStats ChannelRecorder::stats() const {
    RecorderStats s;
    s.framesEncoded = framesEncoded_.load();
    s.bytesWritten = bytesWritten_.load();
    s.segmentsClosed = segmentsClosed_.load();
    s.errors = errors_.load();
    s.avgEncodeMs = s.framesEncoded ? static_cast<double>(encodeNsTotal_.load()) / 1e6 / static_cast<double>(s.framesEncoded) : 0.0;
    s.queueDepth = queue_.size();
    s.queueHighWatermark = queue_.highWatermark();
    return s;
}

void ChannelRecorder::run() {
    while (auto job = queue_.pop()) {
        try {
            if (job->kind == EncodeJob::Kind::CloseSegment) {
                finishSegment();
            } else {
                handleFrame(*job);
            }
        } catch (const std::exception& e) {
            // One bad frame/segment must not kill the channel: keep what was
            // already written and let the next frame open a fresh segment file.
            // Rate-limited: a full disk fails on every frame.
            const auto count = errors_.fetch_add(1) + 1;
            if (count <= 5 || count % 100 == 0)
                LOG_ERROR("recorder", "ch" << channel_ << " (error #" << count << "): " << e.what());
            abandonSegment();
        }
    }
    try {
        finishSegment();
    } catch (const std::exception& e) {
        errors_.fetch_add(1);  // the exit code must say that video is missing
        LOG_ERROR("recorder", "ch" << channel_ << " final close: " << e.what());
    }
}

void ChannelRecorder::handleFrame(const EncodeJob& job) {
    if (!currentSegment_ || *currentSegment_ != job.segmentIndex) {
        finishSegment();
        EncoderSettings s = settings_;
        s.width = job.frame.width;
        s.height = job.frame.height;
        s.bitrateKbps = bitrateKbps_.load();
        s.fps = fps_.load();
        encoder_->open(s);  // fresh encoder => segment starts with SPS/PPS/IDR
        writer_->open({channel_, job.segmentIndex, job.frame.captureTsNs, job.frame.width, job.frame.height});
        currentSegment_ = job.segmentIndex;
    }

    const std::int64_t pts = job.frame.captureTsNs / kNsPerUs;
    inFlight_[pts] = FrameRecord{job.setId, job.frame.sequence, job.frame.captureTsNs};

    const auto t0 = std::chrono::steady_clock::now();
    auto packets = encoder_->encode(job.frame, job.forceKeyframe);
    const auto dt = std::chrono::steady_clock::now() - t0;
    encodeNsTotal_.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(dt).count()));
    framesEncoded_.fetch_add(1);
    writePackets(packets);
}

void ChannelRecorder::finishSegment() {
    if (!currentSegment_) return;
    writePackets(encoder_->flush());
    writer_->close();
    inFlight_.clear();
    currentSegment_.reset();
    segmentsClosed_.fetch_add(1);
}

void ChannelRecorder::abandonSegment() {
    try {
        writer_->close();
    } catch (const std::exception& e) {
        LOG_ERROR("recorder", "ch" << channel_ << " close after error: " << e.what());
    }
    currentSegment_.reset();
    inFlight_.clear();
}

void ChannelRecorder::writePackets(const std::vector<EncodedPacket>& packets) {
    for (const auto& pkt : packets) {
        FrameRecord record{};
        if (auto it = inFlight_.find(pkt.pts); it != inFlight_.end()) {
            record = it->second;
            inFlight_.erase(it);
        }
        writer_->write(pkt, record);
        bytesWritten_.fetch_add(pkt.data.size());
    }
}

}  // namespace gmsl
