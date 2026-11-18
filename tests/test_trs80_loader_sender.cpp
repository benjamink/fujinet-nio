#include "doctest.h"

#include "fujinet/io/core/channel.h"
#include "fujinet/io/trs80_loader_sender.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using namespace fujinet::io;
using namespace std::chrono_literals;

namespace {

using TP = std::chrono::steady_clock::time_point;

struct ManualClock {
    TP now{};
};

// A serial line whose far end is the test: rx is what the 4P "sends", tx records what we wrote and when.
class FakeLine : public Channel {
public:
    explicit FakeLine(ManualClock& clock) : _clock(clock) {}

    void push(const std::string& s) { for (char c : s) rx.push_back(static_cast<std::uint8_t>(c)); }
    void push_bytes(const std::vector<std::uint8_t>& v) { for (auto b : v) rx.push_back(b); }

    bool available() override { return !rx.empty(); }
    std::size_t read(std::uint8_t* buf, std::size_t maxLen) override {
        std::size_t n = 0;
        while (n < maxLen && !rx.empty()) { buf[n++] = rx.front(); rx.pop_front(); }
        return n;
    }
    void write(const std::uint8_t* buf, std::size_t len) override {
        for (std::size_t i = 0; i < len; ++i) tx.emplace_back(_clock.now, buf[i]);
    }

    std::deque<std::uint8_t> rx;
    std::vector<std::pair<TP, std::uint8_t>> tx;

private:
    ManualClock& _clock;
};

struct Rig {
    ManualClock clock;
    FakeLine line{clock};
    int sleeps = 0;
    std::function<void()> sleepHook;
    Trs80LoaderOptions opts;
    Trs80LoaderSender sender;

    explicit Rig(bool blocking = false)
        : opts(make_opts(blocking)), sender(line, opts, [this] { return clock.now; }) {}

    Trs80LoaderOptions make_opts(bool blocking) {
        Trs80LoaderOptions o;
        o.module = {0x01, 0x02, 0xAA, 0xBB, 0x02, 0x02, 0x00, 0x50};
        if (blocking) {
            o.sleep = [this](std::chrono::microseconds d) {
                clock.now += std::chrono::duration_cast<std::chrono::milliseconds>(d);
                ++sleeps;
                if (sleepHook) sleepHook();
            };
        }
        return o;
    }

    // Advance in 1 ms steps, polling each step.
    void advance(std::chrono::milliseconds d) {
        for (std::chrono::milliseconds t{0}; t < d; ++t) {
            clock.now += 1ms;
            sender.poll();
        }
    }
    // What the FujiBus transport does each tick: read whatever is there.
    std::vector<std::uint8_t> pump() {
        std::vector<std::uint8_t> out;
        std::uint8_t buf[64];
        std::size_t n;
        while ((n = sender.read(buf, sizeof buf)) > 0) out.insert(out.end(), buf, buf + n);
        return out;
    }
    std::size_t count_tx(std::uint8_t b) const {
        std::size_t n = 0;
        for (auto& e : line.tx) if (e.second == b) ++n;
        return n;
    }
    // Bring the sender to the point where the ROM has answered the handshake.
    void to_syncing() {
        advance(10s);
        line.push("Found Baud Rate");
        pump();
    }
};

} // namespace

TEST_CASE("trs80 loader: idle_before_threshold_writes_nothing") {
    Rig r;
    r.advance(9900ms);
    CHECK(r.line.tx.empty());
    CHECK(r.sender.state() == Trs80LoaderSender::State::Idle);
}

TEST_CASE("trs80 loader: probes_every_100ms_after_threshold") {
    Rig r;
    r.advance(10s + 1ms);
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Probing);
    r.advance(1000ms);
    REQUIRE(r.line.tx.size() >= 10);
    for (auto& e : r.line.tx) CHECK(e.second == 0x55);
    for (std::size_t i = 1; i < r.line.tx.size(); ++i)
        CHECK(r.line.tx[i].first - r.line.tx[i - 1].first == 100ms);
}

TEST_CASE("trs80 loader: valid_frame_stops_and_resets_probing") {
    Rig r;
    r.advance(10s + 1ms);
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Probing);
    r.sender.frame_received(true);
    CHECK(r.sender.state() == Trs80LoaderSender::State::Idle);
    const auto before = r.line.tx.size();
    r.advance(9900ms);
    CHECK(r.line.tx.size() == before);
    r.advance(200ms);
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
}

TEST_CASE("trs80 loader: invalid_frame_does_not_reset_idle_timer") {
    Rig r;
    r.advance(9s);
    r.sender.frame_received(false);
    r.advance(1s + 1ms);
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
}

TEST_CASE("trs80 loader: rom_reply_leads_to_ff_then_module_with_2ms_gaps") {
    Rig r;
    r.to_syncing();
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Syncing);
    const auto probes = r.line.tx.size();
    r.advance(400ms);
    REQUIRE(r.line.tx.size() == probes + 1);
    CHECK(r.line.tx.back().second == 0xFF);

    r.line.push("Loading ");
    r.pump();
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Sending);
    r.advance(100ms);

    REQUIRE(r.line.tx.size() == probes + 1 + r.opts.module.size());
    for (std::size_t i = 0; i < r.opts.module.size(); ++i) {
        CHECK(r.line.tx[probes + 1 + i].second == r.opts.module[i]);
        if (i > 0) CHECK(r.line.tx[probes + 1 + i].first - r.line.tx[probes + i].first == 2ms);
    }
    CHECK(r.sender.state() == Trs80LoaderSender::State::Idle);
}

TEST_CASE("trs80 loader: probing_passes_bytes_through_and_serves_requests") {
    Rig r;
    r.advance(10s + 1ms);
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Probing);
    const std::vector<std::uint8_t> request = {0xC0, 0x70, 0x01, 0x02, 0xC0};  // looks like a SLIP frame
    r.line.push_bytes(request);
    CHECK(r.pump() == request);
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
}

TEST_CASE("trs80 loader: channel_write_passes_through_unchanged") {
    Rig r;
    const std::uint8_t frame[] = {0xC0, 0x01, 0x02, 0xC0};
    r.sender.write(frame, sizeof frame);
    REQUIRE(r.line.tx.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) CHECK(r.line.tx[i].second == frame[i]);
}

TEST_CASE("trs80 loader: no_probe_while_bytes_are_pending") {
    Rig r;
    r.advance(10s + 1ms);
    r.line.tx.clear();
    r.line.push_bytes({0xC0, 0x70});  // a request still arriving; the transport has not read it yet
    for (int i = 0; i < 300; ++i) { r.clock.now += 1ms; r.sender.poll(); }
    CHECK(r.line.tx.empty());
}

TEST_CASE("trs80 loader: error_reply_returns_to_probing") {
    Rig r;
    r.to_syncing();
    r.advance(400ms);
    r.line.push("Loading ");
    r.pump();
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Sending);
    r.advance(2ms);
    r.line.push("Error");
    r.pump();
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
    const auto before = r.line.tx.size();
    r.advance(500ms);
    for (std::size_t i = before; i < r.line.tx.size(); ++i) CHECK(r.line.tx[i].second == 0x55);
}

TEST_CASE("trs80 loader: reply_timeout_returns_to_probing") {
    Rig r;
    r.to_syncing();
    r.advance(400ms);  // 0xFF sent, ROM never says "Loading "
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Syncing);
    r.advance(2100ms);
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
}

TEST_CASE("trs80 loader: no_reprobe_within_idle_window_after_send") {
    Rig r;
    r.to_syncing();
    r.advance(400ms);
    r.line.push("Loading ");
    r.pump();
    r.advance(100ms);
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Idle);
    const auto before = r.line.tx.size();
    r.advance(9800ms);
    CHECK(r.line.tx.size() == before);
    r.advance(500ms);
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
}

TEST_CASE("trs80 loader: blocking_send_streams_whole_module_in_one_poll") {
    Rig r(true);
    r.to_syncing();
    r.advance(400ms);
    r.line.push("Loading ");
    r.pump();
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Sending);
    const auto before = r.line.tx.size();
    r.sender.poll();  // one call sends everything, pacing itself with the injected sleep
    REQUIRE(r.line.tx.size() == before + r.opts.module.size());
    for (std::size_t i = 0; i < r.opts.module.size(); ++i) {
        CHECK(r.line.tx[before + i].second == r.opts.module[i]);
        if (i > 0) CHECK(r.line.tx[before + i].first - r.line.tx[before + i - 1].first == 2ms);
    }
    CHECK(r.sender.state() == Trs80LoaderSender::State::Idle);
}

TEST_CASE("trs80 loader: blocking_send_stops_on_error_reply") {
    Rig r(true);
    r.to_syncing();
    r.advance(400ms);
    r.line.push("Loading ");
    r.pump();
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Sending);
    const auto before = r.line.tx.size();
    r.sleepHook = [&r] { if (r.sleeps == 3) r.line.push("Error"); };
    r.sleeps = 0;
    r.sender.poll();
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
    CHECK(r.line.tx.size() < before + r.opts.module.size());
}

TEST_CASE("trs80 loader: request_containing_rom_text_is_not_mistaken_for_the_rom") {
    Rig r;
    r.advance(10s + 1ms);
    REQUIRE(r.sender.state() == Trs80LoaderSender::State::Probing);
    std::vector<std::uint8_t> frame = {0xC0, 0x70, 0x01};
    for (char c : std::string("sector data Found Baud Rate more data")) frame.push_back(static_cast<std::uint8_t>(c));
    frame.push_back(0xC0);
    r.line.push_bytes(frame);
    CHECK(r.pump() == frame);                                   // passed through untouched
    CHECK(r.sender.state() == Trs80LoaderSender::State::Probing);
    r.advance(3s);
    CHECK(r.count_tx(0xFF) == 0);                               // never answered as if it were the ROM
}

TEST_CASE("trs80 loader: rom_text_is_recognized_after_slip_traffic_once_the_line_is_quiet") {
    Rig r;
    r.advance(10s + 1ms);
    r.line.push_bytes({0xC0, 0x70, 0x01, 0xC0});                // a 4P that was running, then reset to the ROM
    r.pump();
    r.advance(1100ms);                                          // silence
    r.line.push("Found Baud Rate ");
    r.pump();
    CHECK(r.sender.state() == Trs80LoaderSender::State::Syncing);
}
