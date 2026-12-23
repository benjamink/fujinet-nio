#pragma once

// Bootstraps an MS-DOS PC that has nothing but COMMAND.COM over the FujiBus
// serial line (docs/msdos_bootstrap.md).
//
// On request (msdos.bootstrap on the console, or button A on an FN-RS232) it
// asks for the line, takes it from FujiBus at the transport's next idle point,
// and plays the host side of the serial bootstrap:
//
// 1. At the batch rate (DOS's COM1 default, 2400 8N1) it sends filler, lines
//    of ':' that a batch file ignores as labels, for a while, then the
//    plain-text BOOTSTRP.BAT and a Ctrl-Z. The PC receives it with
//    `COPY COM1 BOOTSTRP.BAT`, typed during the filler.
//    Characters are paced: a slow PC's DOS COM driver overruns on
//    back-to-back characters.
// 2. At the load rate (baked into BOOTSTRP.BAT, 9600 by default) it answers
//    LOAD.COM, which `BOOTSTRP` built and ran for FUJINET.SYS. Each
//    `LOAD <name>` on the PC receives one file in checksummed blocks:
//      host -> PC  02h, seq, lenlo, lenhi, data[len], sumlo, sumhi
//                  (sum = 16-bit sum of seq, len and data; len 0 ends the file)
//      PC -> host  'K' block ok, 'N' resend / ready, 'X' aborted
//    LOAD.COM names its file, `?NAME\r`, before each 'N' until the first block
//    is in. A loader that does not gets the next file queued on the console.
// 3. When every queued file has gone, or nothing has asked for one for
//    idleTimeout, or on msdos.cancel, it puts the bus rate back and FujiBus
//    has the line again.
//
// It wraps the FujiBus channel, as Trs80LoaderSender does. While it holds the
// line FujiBus reads nothing and its writes are dropped. It is also the
// transport's IBusLineCoordinator (docs/architecture.md, "Sharing the line"):
// it takes the line only in line_idle(), when every request the transport
// delivered has been answered and the framer holds nothing, or holds a partial
// frame that has had no new bytes for partialExpiry. So the hand-over never
// cuts into a request or a response. When the line is given back, the partial
// frame the transport may hold is dropped.
//
// poll() drives it from the main loop and never blocks for long: one batch
// character per call at most, so the pacing holds however late a call runs.
// start(), cancel() and status() come from the console and the button, which
// the mains handle on the core task; the mutex keeps them safe should that
// change.

#include "fujinet/io/core/channel.h"
#include "fujinet/io/transport/bus_line_coordinator.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace fujinet::io {

class BaudControl;

struct MsdosBootstrapOptions {
    std::string dir;                                // where files are read from; passed to the FileLoader
    std::uint32_t batchBaud{2400};                  // the PC's COM port at boot (DOS sets 2400 8N1)
    std::uint32_t loadBaud{9600};                   // LOAD.COM's rate; must match the BOOTSTRP.BAT sent
    std::chrono::milliseconds charDelay{5};         // added between batch-rate characters, after each one's own time
    std::chrono::milliseconds preamble{20000};      // filler before the batch file: time to type COPY
    std::chrono::milliseconds preambleGap{250};     // after each ':' of that filler
    std::chrono::milliseconds idleTimeout{600000};  // nothing asks for a file this long: give the line back
    std::chrono::milliseconds ackTimeout{10000};    // no answer to a block this long: send it again
    std::chrono::milliseconds settle{50};           // after a rate change, before anything is sent
    std::chrono::milliseconds partialExpiry{500};   // a partial frame idle this long has stalled
    std::size_t blockSize{1024};                    // LOAD.COM takes up to 4096
    unsigned maxResends{10};                        // in a row, before the file is given up
};

class MsdosBootstrapSender : public Channel, public IBusLineCoordinator {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    // Reads `name` from `dir` (MsdosBootstrapOptions::dir); nullopt when there
    // is none. Names come from the PC or the console; the loader decides what
    // they may reach.
    using FileLoader =
        std::function<std::optional<std::vector<std::uint8_t>>(const std::string& dir, const std::string& name)>;

    enum class State {
        Idle,       // FujiBus has the line
        Claiming,   // FujiBus has the line until the transport's idle point
        Preamble,   // batch rate: filler while the user types COPY
        Batch,      // batch rate: BOOTSTRP.BAT, then Ctrl-Z
        WaitLoader, // load rate: waiting for LOAD.COM to ask
        Sending,    // load rate: a file, block by block
    };

    struct Status {
        State state{State::Idle};
        std::string file;              // being sent, or last sent
        std::size_t fileBytes{0};      // its size
        std::size_t fileSent{0};       // bytes the PC acknowledged
        std::size_t batchSent{0};      // batch characters sent
        std::size_t batchBytes{0};
        std::vector<std::string> queue;
        std::uint32_t filesDone{0};
        std::uint32_t resends{0};
        std::uint32_t droppedWrites{0}; // FujiBus writes dropped while the line was held
        std::string lastEvent;
    };

    // `baud` changes the line's rate; null for a line whose rate means
    // nothing (a pty or TCP serial bridge), and then no rate is changed.
    MsdosBootstrapSender(Channel& inner, BaudControl* baud, MsdosBootstrapOptions opts, FileLoader load, Clock now);

    // Asks for the line; the bootstrap starts when the transport's next idle
    // point gives it (line_idle()). With `batch` (BOOTSTRP.BAT's bytes) it is
    // sent first; without, LOAD.COM is already on the PC. `files` are served
    // in order to loaders that do not name a file. False, with `error`, when a
    // bootstrap is already running or waiting for the line.
    bool start(std::vector<std::uint8_t> batch, std::vector<std::string> files, std::string& error);
    // Gives the line back to FujiBus at once, or stops waiting for it.
    void cancel();
    Status status() const;
    // True while the line is the PC's: from the hand-over until FujiBus has it back.
    bool holds_line() const;
    // True while the batch file or a file for LOAD.COM is on its way, not during the filler or the wait for LOAD.
    bool transferring() const;
    void set_options(const MsdosBootstrapOptions& opts);
    MsdosBootstrapOptions options() const;
    // Reads `name` from the options' dir through the FileLoader.
    std::optional<std::vector<std::uint8_t>> read_file(const std::string& name) const;

    void poll();

    // Channel: the FujiBus transport's view.
    IPacketIO* packet_io() override { return _inner.packet_io(); }
    bool available() override;
    std::size_t read(std::uint8_t* buffer, std::size_t maxLen) override;
    void write(const std::uint8_t* buffer, std::size_t len) override;
    std::uint32_t connection_epoch() const override { return _inner.connection_epoch(); }
    bool supports_readable_wait() const override { return _inner.supports_readable_wait(); }
    bool wait_for_readable(std::chrono::milliseconds timeout) override;

    // IBusLineCoordinator
    void bytes_received(std::size_t count) override;
    void frame_received(bool) override {}
    bool line_idle(bool partial) override;

    static const char* state_name(State s);

private:
    using TP = std::chrono::steady_clock::time_point;

    bool held() const { return _state > State::Claiming; }
    void take(TP now);
    void set_rate(std::uint32_t baud, TP now);
    void enter_wait_loader(TP now);
    void finish(const std::string& why);
    void discard_input();
    void handle_loader_byte(std::uint8_t b, TP now);
    void begin_file(const std::string& name, std::vector<std::uint8_t> data, TP now);
    void send_block(TP now);
    void handle_ack_byte(std::uint8_t b, TP now);
    void file_failed(const std::string& why, TP now);

    Channel& _inner;
    BaudControl* _baud;
    MsdosBootstrapOptions _opts;
    FileLoader _load;
    Clock _clock;

    mutable std::mutex _mutex;
    State _state{State::Idle};
    std::uint32_t _busBaud{0};
    bool _dropPartial{false};
    bool _stalling{false}; // Claiming: the framer holds a partial frame...
    TP _stallSince{};      // ...with no new bytes since this
    TP _nextAt{};      // the next preamble or batch character, or the end of a settle
    TP _phaseEnd{};    // end of the preamble
    std::size_t _preambleCol{0}; // characters sent of the current filler line
    TP _waitSince{};   // WaitLoader: since when; Sending: when the block went
    std::vector<std::uint8_t> _batch;
    std::size_t _batchIndex{0};
    std::deque<std::string> _queue;
    bool _hadQueue{false};
    std::string _requestName;
    bool _inName{false};
    bool _requestReady{false};
    // The file being sent
    std::string _file;
    std::vector<std::uint8_t> _data;
    bool _fromQueue{false};
    std::size_t _offset{0};      // first byte of the block in flight
    std::uint8_t _seq{0};
    bool _blockInFlight{false};
    unsigned _resendsInRow{0};
    Status _stats;
};

} // namespace fujinet::io
