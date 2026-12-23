#include "fujinet/io/msdos_bootstrap_sender.h"

#include "fujinet/io/core/baud_control.h"

#include <algorithm>
#include <cctype>
#include <thread>
#include <utility>

namespace fujinet::io {

namespace {

constexpr std::uint8_t kCtrlZ = 0x1A;
constexpr std::uint8_t kStx = 0x02;
constexpr std::size_t kMaxName = 12; // DOS 8.3
constexpr std::size_t kFillerWidth = 100; // a batch line may be 127 characters
constexpr std::size_t kMaxDiscard = 16384;
constexpr auto kHeldIdle = std::chrono::milliseconds(10);

// One 8N1 character's time on the wire.
std::chrono::microseconds char_time(std::uint32_t baud)
{
    return std::chrono::microseconds(baud > 0 ? 10000000u / baud : 0);
}

bool same_dos_name(const std::string& a, const std::string& b)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        return std::toupper(x) == std::toupper(y);
    });
}

} // namespace

const char* MsdosBootstrapSender::state_name(State s)
{
    switch (s) {
    case State::Idle: return "idle";
    case State::Claiming: return "claiming";
    case State::Preamble: return "preamble";
    case State::Batch: return "batch";
    case State::WaitLoader: return "wait-loader";
    case State::Sending: return "sending";
    }
    return "?";
}

MsdosBootstrapSender::MsdosBootstrapSender(Channel& inner, BaudControl* baud, MsdosBootstrapOptions opts,
                                           FileLoader load, Clock now)
    : _inner(inner), _baud(baud), _opts(std::move(opts)), _load(std::move(load)), _clock(std::move(now))
{
    if (_opts.blockSize == 0 || _opts.blockSize > 4096) {
        _opts.blockSize = 1024;
    }
}

void MsdosBootstrapSender::set_options(const MsdosBootstrapOptions& opts)
{
    std::lock_guard<std::mutex> lock(_mutex);
    _opts = opts;
    if (_opts.blockSize == 0 || _opts.blockSize > 4096) {
        _opts.blockSize = 1024;
    }
}

MsdosBootstrapOptions MsdosBootstrapSender::options() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _opts;
}

std::optional<std::vector<std::uint8_t>> MsdosBootstrapSender::read_file(const std::string& name) const
{
    std::string dir;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        dir = _opts.dir;
    }
    return _load ? _load(dir, name) : std::nullopt;
}

bool MsdosBootstrapSender::start(std::vector<std::uint8_t> batch, std::vector<std::string> files, std::string& error)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_state != State::Idle) {
        error = "a bootstrap is already running (msdos.cancel stops it)";
        return false;
    }
    const TP now = _clock();
    const std::uint32_t droppedWrites = _stats.droppedWrites;
    _stats = Status{};
    _stats.droppedWrites = droppedWrites;

    _batch = std::move(batch);
    if (!_batch.empty() && _batch.back() != kCtrlZ) {
        _batch.push_back(kCtrlZ); // ends COPY on the PC
    }
    if (!_batch.empty() && _opts.preamble.count() > 0) {
        _batch.insert(_batch.begin(), {'\r', '\n'}); // ends the filler line
    }
    _batchIndex = 0;
    _stats.batchBytes = _batch.size();
    _queue.assign(files.begin(), files.end());
    _hadQueue = !_queue.empty();
    _file.clear();
    _data.clear();

    // FujiBus keeps the line until the transport's next idle point (line_idle()).
    _state = State::Claiming;
    _stalling = false;
    _stallSince = now;
    _stats.lastEvent = "waiting for FujiBus to finish the request in hand";
    return true;
}

void MsdosBootstrapSender::take(TP now)
{
    _busBaud = _baud ? _baud->baud_rate() : 0;
    if (!_batch.empty()) {
        set_rate(_opts.batchBaud, now);
        _state = State::Preamble;
        _preambleCol = 0;
        _phaseEnd = _nextAt + _opts.preamble;
        _stats.lastEvent = "sending filler: type COPY COM1 BOOTSTRP.BAT on the PC";
    } else {
        set_rate(_opts.loadBaud, now);
        enter_wait_loader(now);
        _stats.lastEvent = "waiting for LOAD on the PC";
    }
    discard_input();
}

void MsdosBootstrapSender::cancel()
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_state == State::Claiming) {
        // The line was never taken: nothing to re-rate and no frame to drop.
        _state = State::Idle;
        _queue.clear();
        _batch.clear();
        _stats.lastEvent = "cancelled";
    } else if (held()) {
        finish("cancelled");
    }
}

MsdosBootstrapSender::Status MsdosBootstrapSender::status() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    Status s = _stats;
    s.state = _state;
    s.queue.assign(_queue.begin(), _queue.end());
    return s;
}

bool MsdosBootstrapSender::holds_line() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return held();
}

bool MsdosBootstrapSender::transferring() const
{
    std::lock_guard<std::mutex> lock(_mutex);
    return _state == State::Batch || _state == State::Sending;
}

void MsdosBootstrapSender::set_rate(std::uint32_t baud, TP now)
{
    if (_baud != nullptr && baud != 0 && _baud->baud_rate() != baud && !_baud->set_baud_rate(baud)) {
        _stats.lastEvent = "the line cannot run at " + std::to_string(baud) + " baud";
    }
    _nextAt = now + _opts.settle;
}

void MsdosBootstrapSender::discard_input()
{
    std::uint8_t scratch[256];
    std::size_t dropped = 0;
    while (dropped < kMaxDiscard && _inner.available()) {
        const std::size_t n = _inner.read(scratch, sizeof scratch);
        if (n == 0) {
            break;
        }
        dropped += n;
    }
}

void MsdosBootstrapSender::enter_wait_loader(TP now)
{
    _state = State::WaitLoader;
    _waitSince = now;
    _inName = false;
    _requestReady = false;
    _requestName.clear();
}

void MsdosBootstrapSender::finish(const std::string& why)
{
    if (_baud != nullptr && _busBaud != 0) {
        _baud->set_baud_rate(_busBaud);
    }
    discard_input();
    _state = State::Idle;
    _queue.clear();
    _batch.clear();
    _data.clear();
    _dropPartial = true;
    _stats.lastEvent = why;
}

void MsdosBootstrapSender::poll()
{
    std::lock_guard<std::mutex> lock(_mutex);
    const TP now = _clock();
    switch (_state) {
    case State::Idle:
    case State::Claiming:
        return;

    case State::Preamble:
        if (now < _nextAt) {
            return;
        }
        if (now >= _phaseEnd && _preambleCol <= kFillerWidth) {
            _state = State::Batch;
            _stats.lastEvent = "sending BOOTSTRP.BAT";
            return;
        }
        {
            // Lines of ':', which COMMAND.COM skips as labels wherever COPY joined in. DOS puts
            // NULs in the file while the line is quiet, and a line that starts with one is a
            // "Bad command or file name": so the long gaps come only after a ':'.
            const std::uint8_t c = _preambleCol < kFillerWidth ? ':' : _preambleCol == kFillerWidth ? '\r' : '\n';
            _inner.write(&c, 1);
            const std::chrono::steady_clock::duration pace = char_time(_opts.batchBaud) + _opts.charDelay;
            _nextAt = now + (c == ':' ? std::max<std::chrono::steady_clock::duration>(_opts.preambleGap, pace) : pace);
            _preambleCol = c == '\n' ? 0 : _preambleCol + 1;
        }
        return;

    case State::Batch:
        discard_input(); // COPY sends nothing; this is noise
        if (now < _nextAt) {
            return;
        }
        if (_batchIndex < _batch.size()) {
            _inner.write(&_batch[_batchIndex], 1);
            ++_batchIndex;
            _stats.batchSent = _batchIndex;
            _nextAt = now + char_time(_opts.batchBaud) + _opts.charDelay;
            return;
        }
        // The last character has had its time on the wire.
        set_rate(_opts.loadBaud, now);
        enter_wait_loader(now);
        _stats.lastEvent = "BOOTSTRP.BAT sent: run BOOTSTRP on the PC";
        return;

    case State::WaitLoader: {
        if (now < _nextAt) {
            discard_input();
            return;
        }
        std::uint8_t buf[64];
        while (_state == State::WaitLoader && _inner.available()) {
            const std::size_t n = _inner.read(buf, sizeof buf);
            if (n == 0) {
                break;
            }
            for (std::size_t i = 0; i < n && _state == State::WaitLoader; ++i) {
                handle_loader_byte(buf[i], now);
            }
        }
        if (_state == State::WaitLoader && now - _waitSince >= _opts.idleTimeout) {
            finish("no LOAD from the PC for " +
                   std::to_string(std::chrono::duration_cast<std::chrono::seconds>(_opts.idleTimeout).count()) +
                   " s; FujiBus has the line again");
        }
        return;
    }

    case State::Sending: {
        std::uint8_t buf[64];
        while (_state == State::Sending && _inner.available()) {
            const std::size_t n = _inner.read(buf, sizeof buf);
            if (n == 0) {
                break;
            }
            for (std::size_t i = 0; i < n && _state == State::Sending; ++i) {
                handle_ack_byte(buf[i], now);
            }
        }
        if (_state == State::Sending && now - _waitSince >= _opts.ackTimeout) {
            ++_stats.resends;
            if (++_resendsInRow > _opts.maxResends) {
                file_failed("no answer from LOAD.COM", now);
            } else {
                send_block(now);
            }
        }
        return;
    }
    }
}

void MsdosBootstrapSender::handle_loader_byte(std::uint8_t b, TP now)
{
    if (_inName) {
        if (b == '\r') {
            _inName = false;
            _requestReady = !_requestName.empty();
        } else if (b > ' ' && b < 0x7F && _requestName.size() < kMaxName) {
            _requestName.push_back(static_cast<char>(b));
        } else {
            _inName = false; // not a name after all
            _requestName.clear();
        }
        return;
    }
    if (b == '?') {
        _inName = true;
        _requestReady = false;
        _requestName.clear();
        return;
    }
    if (b != 'N' && b != 'K') {
        return; // 'X' from an aborted loader, or noise
    }

    if (_requestReady) {
        const std::string name = _requestName;
        _requestReady = false;
        _requestName.clear();
        auto data = _load ? _load(_opts.dir, name) : std::nullopt;
        if (!data) {
            static const std::uint8_t x = 'X';
            _inner.write(&x, 1);
            _stats.lastEvent = "the PC asked for " + name + ": no such file";
            return;
        }
        // A file the PC named takes the queue's place if the queue has it.
        auto it = std::find_if(_queue.begin(), _queue.end(),
                               [&name](const std::string& queued) { return same_dos_name(queued, name); });
        if (it != _queue.end()) {
            _queue.erase(it);
            _fromQueue = true;
        } else {
            _fromQueue = false;
        }
        begin_file(name, std::move(*data), now);
        return;
    }
    if (_queue.empty()) {
        _stats.lastEvent = "LOAD.COM is waiting, but no file is queued";
        return;
    }
    const std::string name = _queue.front();
    _queue.pop_front();
    _fromQueue = true;
    auto data = _load ? _load(_opts.dir, name) : std::nullopt;
    if (!data) {
        _stats.lastEvent = "cannot read queued file " + name + "; skipped";
        if (_queue.empty() && _hadQueue) {
            finish(_stats.lastEvent);
        }
        return;
    }
    begin_file(name, std::move(*data), now);
}

void MsdosBootstrapSender::begin_file(const std::string& name, std::vector<std::uint8_t> data, TP now)
{
    _file = name;
    _data = std::move(data);
    _offset = 0;
    _seq = 0;
    _inName = false;
    _resendsInRow = 0;
    _state = State::Sending;
    _stats.file = name;
    _stats.fileBytes = _data.size();
    _stats.fileSent = 0;
    _stats.lastEvent = "sending " + name;
    send_block(now);
}

void MsdosBootstrapSender::send_block(TP now)
{
    discard_input(); // stale prods from before this block
    _inName = false; // a stray '?' from the line must not swallow the answers to this block
    const std::size_t len = std::min(_opts.blockSize, _data.size() - _offset);
    std::vector<std::uint8_t> frame;
    frame.reserve(len + 6);
    frame.push_back(kStx);
    frame.push_back(_seq);
    frame.push_back(static_cast<std::uint8_t>(len & 0xFF));
    frame.push_back(static_cast<std::uint8_t>(len >> 8));
    std::uint16_t sum = static_cast<std::uint16_t>(_seq + (len & 0xFF) + (len >> 8));
    for (std::size_t i = 0; i < len; ++i) {
        const std::uint8_t b = _data[_offset + i];
        frame.push_back(b);
        sum = static_cast<std::uint16_t>(sum + b);
    }
    frame.push_back(static_cast<std::uint8_t>(sum & 0xFF));
    frame.push_back(static_cast<std::uint8_t>(sum >> 8));
    _inner.write(frame.data(), frame.size());
    _waitSince = now;
}

void MsdosBootstrapSender::handle_ack_byte(std::uint8_t b, TP now)
{
    // Until the first block is in, LOAD.COM names its file again before each 'N'.
    // The name's own letters are not answers.
    if (_inName) {
        _requestName.push_back(static_cast<char>(b));
        _inName = b != '\r' && _requestName.size() <= kMaxName;
        return;
    }
    if (b == '?') {
        _inName = true;
        _requestName.clear();
        return;
    }
    if (b == 'K') {
        const std::size_t len = std::min(_opts.blockSize, _data.size() - _offset);
        _resendsInRow = 0;
        if (len == 0) {
            ++_stats.filesDone;
            _stats.lastEvent = "sent " + _file + " (" + std::to_string(_data.size()) + " bytes)";
            _data.clear();
            if (_hadQueue && _queue.empty()) {
                finish(_stats.lastEvent + "; all files sent, FujiBus has the line again");
            } else {
                enter_wait_loader(now);
            }
            return;
        }
        _offset += len;
        _stats.fileSent = _offset;
        _seq = static_cast<std::uint8_t>(_seq + 1);
        send_block(now);
    } else if (b == 'N') {
        ++_stats.resends;
        if (++_resendsInRow > _opts.maxResends) {
            file_failed("too many resends", now);
        } else {
            send_block(now);
        }
    } else if (b == 'X') {
        file_failed("the PC aborted", now);
    }
}

void MsdosBootstrapSender::file_failed(const std::string& why, TP now)
{
    _stats.lastEvent = _file + ": " + why + "; run LOAD again";
    if (_fromQueue) {
        _queue.push_front(_file);
    }
    _data.clear();
    enter_wait_loader(now);
}

bool MsdosBootstrapSender::available()
{
    std::lock_guard<std::mutex> lock(_mutex);
    return !held() && _inner.available();
}

std::size_t MsdosBootstrapSender::read(std::uint8_t* buffer, std::size_t maxLen)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (held()) {
        return 0;
    }
    return _inner.read(buffer, maxLen);
}

void MsdosBootstrapSender::write(const std::uint8_t* buffer, std::size_t len)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (held()) {
        ++_stats.droppedWrites;
        return;
    }
    _inner.write(buffer, len);
}

bool MsdosBootstrapSender::wait_for_readable(std::chrono::milliseconds timeout)
{
    bool isHeld;
    {
        std::lock_guard<std::mutex> lock(_mutex);
        isHeld = held();
    }
    if (isHeld) {
        // The PC's bytes are ours; let the main loop come round to poll().
        std::this_thread::sleep_for(std::min(timeout, std::chrono::milliseconds(kHeldIdle)));
        return false;
    }
    return _inner.wait_for_readable(timeout);
}

void MsdosBootstrapSender::bytes_received(std::size_t count)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_state == State::Claiming && count > 0) {
        _stalling = false; // the frame in the framer is still arriving
    }
}

bool MsdosBootstrapSender::line_idle(bool partial)
{
    std::lock_guard<std::mutex> lock(_mutex);
    if (_state == State::Claiming) {
        const TP now = _clock();
        if (partial) {
            // Its stall clock starts at the first idle point that finds it with no new bytes.
            if (!_stalling) {
                _stalling = true;
                _stallSince = now;
                return false;
            }
            if (now - _stallSince < _opts.partialExpiry) {
                return false;
            }
        }
        take(now);
        return partial; // a stalled partial frame can never be finished now
    }
    if (_dropPartial && !held()) {
        _dropPartial = false;
        return partial;
    }
    return false;
}

} // namespace fujinet::io
