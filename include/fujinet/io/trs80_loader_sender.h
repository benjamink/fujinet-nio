#pragma once

#include "fujinet/io/core/channel.h"
#include "fujinet/io/transport/bus_line_coordinator.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fujinet::io {

struct Trs80LoaderOptions {
    std::vector<std::uint8_t> module;                  // TRSDOS load module, streamed as-is
    std::chrono::milliseconds probeInterval{100};      // between 0x55 probes
    std::chrono::milliseconds idleThreshold{10000};    // no valid FujiBus frame for this long: start probing
    std::chrono::milliseconds byteGap{2};              // minimum gap between load-module bytes
    std::chrono::milliseconds syncDelay{300};          // after the ROM's "Found Baud Rate", before the 0xFF
    std::chrono::milliseconds replyTimeout{2000};      // after the 0xFF, wait this long for "Loading "
    // Optional pacing hook. When set, one poll() in the Sending state streams the whole module, calling
    // sleep(byteGap) between bytes (use it where the main loop ticks slower than byteGap, e.g. FreeRTOS at 100 Hz).
    // When empty, poll() writes one byte per call and never faster than byteGap.
    std::function<void(std::chrono::microseconds)> sleep;
};

// Sends the Model 4P's ROM serial loader (Right-Shift + Reset) a load module, by itself.
//
// Wraps the FujiBus UART channel. While no valid FujiBus frame has been seen for `idleThreshold` it writes 0x55
// every `probeInterval` (the ROM answers "Found Baud Rate" once it hears about 20 of them), then 0xFF, waits for
// "Loading ", and streams the module one byte per `byteGap`. Every byte read from the line is passed through to the
// transport while probing, so a 4P that is already running and sends a request is still served; the ROM's text is
// only recognised on the side. It is also the transport's IBusLineCoordinator: frame_received(true) is how it learns
// the 4P is alive. Drive poll() from the main loop; it never blocks, except that with Trs80LoaderOptions::sleep set one poll() streams the whole module.
class Trs80LoaderSender : public Channel, public IBusLineCoordinator {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    enum class State { Idle, Probing, Syncing, Sending };

    Trs80LoaderSender(Channel& inner, Trs80LoaderOptions opts, Clock now);

    void poll();
    State state() const { return _state; }
    std::size_t module_size() const { return _opts.module.size(); }
    static const char* state_name(State s);

    // Channel
    IPacketIO* packet_io() override { return _inner.packet_io(); }
    bool available() override;
    std::size_t read(std::uint8_t* buffer, std::size_t maxLen) override;
    void write(const std::uint8_t* buffer, std::size_t len) override { _inner.write(buffer, len); }
    std::uint32_t connection_epoch() const override { return _inner.connection_epoch(); }
    bool supports_readable_wait() const override { return _inner.supports_readable_wait(); }
    bool wait_for_readable(std::chrono::milliseconds timeout) override { return _inner.wait_for_readable(timeout); }

    // IBusLineCoordinator
    void bytes_received(std::size_t) override {}
    void frame_received(bool valid) override;
    bool line_idle(bool) override { return false; }

private:
    using TP = std::chrono::steady_clock::time_point;

    void sniff(const std::uint8_t* data, std::size_t n);
    void drain_and_sniff();
    void enter_probing(TP firstProbeAt);
    void enter_idle(TP now);

    Channel&           _inner;
    Trs80LoaderOptions _opts;
    Clock              _clock;

    State        _state{State::Idle};
    TP           _lastAlive;
    TP           _nextProbeAt;
    TP           _syncAt;
    TP           _ffAt;
    TP           _lastRx;
    bool         _slipSeen{false};  // a 0xC0 came in while probing: that is FujiBus traffic, not the ROM's text
    TP           _nextByteAt;
    bool         _sentFf{false};
    std::size_t  _sendIndex{0};
    std::string  _sniff;
};

} // namespace fujinet::io
