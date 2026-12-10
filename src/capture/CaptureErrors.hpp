#pragma once

#include <cstdint>
#include <exception>

#include "core/Logger.hpp"

namespace gmsl {

/// For a capture thread that caught an exception while handling one frame (e.g.
/// std::bad_alloc for a new buffer). The frame is dropped and the thread goes on:
/// an exception escaping a std::thread calls std::terminate and ends the whole
/// recording. Logs the 1st, 2nd, 4th, 8th, ... error so a persistent failure
/// cannot flood the log. `count` is the thread's own counter.
inline void reportCaptureError(int channel, const std::exception& e, std::uint64_t& count) {
    ++count;
    if ((count & (count - 1)) == 0)
        LOG_ERROR("camera", "ch" << channel << ": frame dropped after an error: " << e.what() << " (" << count
                                 << " so far)");
}

}  // namespace gmsl
