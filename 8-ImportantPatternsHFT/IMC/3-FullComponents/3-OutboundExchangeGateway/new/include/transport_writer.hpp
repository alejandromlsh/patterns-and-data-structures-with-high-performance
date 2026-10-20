#pragma once
// ---------------------------------------------------------------------------
// transport_writer.hpp
//
// The session's only path to the wire. A concrete TCP implementation must
// handle partial writes: once the kernel accepts only part of a message,
// retain the unsent suffix and resume writing on EPOLLOUT. Never assume
// send()/write() is all-or-nothing.
//
// FakeTransportWriter below is what you actually build and test against in
// a 2-hour interview: it stores every accepted message in a vector so test
// assertions can inspect exactly what "left" the session, without any real
// networking.
// ---------------------------------------------------------------------------
#include "message_encoder.hpp"
#include <vector>

namespace gw {

class ITransportWriter {
public:
    virtual ~ITransportWriter() = default;
    virtual bool enqueue(EncodedMessage&& message) = 0;
    virtual void flush() = 0;
    [[nodiscard]] virtual bool writable() const noexcept = 0;
};

class FakeTransportWriter final : public ITransportWriter {
public:
    bool enqueue(EncodedMessage&& message) override {
        sent_.push_back(std::move(message));
        return true;
    }
    void flush() override {}
    [[nodiscard]] bool writable() const noexcept override { return true; }

    [[nodiscard]] const std::vector<EncodedMessage>& sent() const noexcept { return sent_; }

private:
    std::vector<EncodedMessage> sent_;
};

// Sketch only -- not compiled/wired into the demo. Shows the shape a real
// non-blocking TCP writer takes: a bounded byte queue plus a blocked flag
// so the scheduler can stop admitting new data when the kernel socket
// buffer is full, instead of growing memory without bound.
class TcpTransportWriterSketch final : public ITransportWriter {
public:
    bool enqueue(EncodedMessage&& /*message*/) override { return false; /* not implemented */ }
    void flush() override {}
    [[nodiscard]] bool writable() const noexcept override { return !write_blocked_; }

private:
    int fd_{-1};
    bool write_blocked_{false};
    // FixedByteQueue<1 << 20> output_; // pending unsent bytes after a partial write
};

} // namespace gw
