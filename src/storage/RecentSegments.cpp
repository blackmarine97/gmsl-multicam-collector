#include "storage/RecentSegments.hpp"

#include <algorithm>
#include <stdexcept>

namespace gmsl {

RecentSegments::RecentSegments(std::size_t capacity) : capacity_(capacity) {
    if (capacity == 0) throw std::invalid_argument("RecentSegments capacity must be > 0");
}

void RecentSegments::add(const SegmentEntry& entry) {
    std::lock_guard lock(mutex_);
    ++filesClosed_;
    bytesClosed_ += entry.bytes;
    recent_.push_back(entry);
    if (recent_.size() > capacity_) recent_.pop_front();
}

void RecentSegments::remove(const std::string& file) {
    std::lock_guard lock(mutex_);
    recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [&](const SegmentEntry& e) { return e.file == file; }),
                  recent_.end());
}

RecentSegments::Snapshot RecentSegments::snapshot() const {
    std::lock_guard lock(mutex_);
    return {filesClosed_, bytesClosed_, {recent_.begin(), recent_.end()}};
}

}  // namespace gmsl
