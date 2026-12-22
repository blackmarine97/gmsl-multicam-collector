#include "storage/AsyncSegmentWriter.hpp"

#include <stdexcept>

#include "core/Logger.hpp"

namespace gmsl {

AsyncSegmentWriter::AsyncSegmentWriter(std::unique_ptr<ISegmentWriter> inner, std::size_t queueCapacity)
    : inner_(std::move(inner)), queue_(queueCapacity, OverflowPolicy::Block) {
    if (!inner_) throw std::invalid_argument("AsyncSegmentWriter needs a writer");
    thread_ = std::thread(&AsyncSegmentWriter::run, this);
}

AsyncSegmentWriter::~AsyncSegmentWriter() {
    try {
        if (open_) close();
    } catch (const std::exception& e) {
        LOG_ERROR("storage", "closing segment at shutdown: " << e.what());
    }
    queue_.close();
    if (thread_.joinable()) thread_.join();
}

void AsyncSegmentWriter::throwPendingError() {
    std::exception_ptr error;
    {
        std::lock_guard lock(errorMutex_);
        error = std::exchange(error_, nullptr);
    }
    if (error) std::rethrow_exception(error);
}

void AsyncSegmentWriter::open(const SegmentInfo& info) {
    if (open_) close();
    throwPendingError();
    queue_.push(Open{info});
    open_ = true;
}

void AsyncSegmentWriter::write(const EncodedPacket& packet, const FrameRecord& record) {
    if (!open_) throw std::logic_error("segment write without open");
    throwPendingError();
    queue_.push(Write{packet, record});
}

void AsyncSegmentWriter::close() {
    if (!open_) return;
    open_ = false;
    auto done = std::make_shared<std::promise<void>>();
    std::future<void> closed = done->get_future();
    if (queue_.push(Close{std::move(done)}) != PushResult::Ok)
        throw std::runtime_error("storage thread stopped before the segment was closed");
    closed.get();         // the storage thread is done with this segment
    throwPendingError();  // it is on disk, or this throws what went wrong
}

void AsyncSegmentWriter::run() {
    bool failed = false;  // the current segment had an error: skip its remaining writes
    const auto keepFirstError = [&] {
        std::lock_guard lock(errorMutex_);
        if (!error_) error_ = std::current_exception();
    };
    while (auto op = queue_.pop()) {
        if (auto* o = std::get_if<Open>(&*op)) {
            failed = false;
            try {
                inner_->open(o->info);
            } catch (...) {
                failed = true;
                keepFirstError();
            }
        } else if (auto* w = std::get_if<Write>(&*op)) {
            if (failed) continue;
            try {
                inner_->write(w->packet, w->record);
                bytesWritten_.fetch_add(w->packet.data.size());
            } catch (...) {
                failed = true;
                keepFirstError();
            }
        } else if (auto* c = std::get_if<Close>(&*op)) {
            // Close even after an error: what was written before it is kept.
            try {
                inner_->close();
            } catch (...) {
                keepFirstError();
            }
            // An error waits in error_ for close() to take. By now this thread holds no reference
            // to it, so the caller alone owns, reads and frees the exception.
            c->done->set_value();
        }
    }
}

}  // namespace gmsl
