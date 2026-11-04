#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace gmsl::net {

/// A connected byte stream. The MQTT client runs on this, so it does not care
/// whether the bytes travel over plain TCP or TLS.
///
/// sendAll() may be called from several threads if the caller serializes them;
/// receive() runs on one reader thread, concurrently with sendAll().
class IByteStream {
public:
    enum class RecvStatus { Data, Timeout, Closed, Error };
    struct RecvResult {
        RecvStatus status;
        std::size_t bytes;
    };

    virtual ~IByteStream() = default;
    virtual bool valid() const = 0;
    /// Sends everything or throws.
    virtual void sendAll(const std::uint8_t* data, std::size_t size) = 0;
    virtual RecvResult receive(std::uint8_t* buffer, std::size_t capacity, std::chrono::milliseconds timeout) = 0;
    /// Unblocks a receive() in another thread (it then returns Closed or Error).
    virtual void shutdown() = 0;
    virtual void close() = 0;
};

}  // namespace gmsl::net
