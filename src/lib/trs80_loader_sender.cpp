#include "fujinet/io/trs80_loader_sender.h"

#include <algorithm>

namespace fujinet::io {

namespace {
constexpr std::size_t kSniffMax = 64;
}

const char* Trs80LoaderSender::state_name(State s)
{
    switch (s) {
    case State::Idle: return "idle";
    case State::Probing: return "probing";
    case State::Syncing: return "syncing";
    case State::Sending: return "sending";
    }
    return "?";
}

Trs80LoaderSender::Trs80LoaderSender(Channel& inner, Trs80LoaderOptions opts, Clock now)
    : _inner(inner), _opts(std::move(opts)), _clock(std::move(now))
{
    _lastAlive = _clock();
}

void Trs80LoaderSender::enter_probing(TP firstProbeAt)
{
    _state = State::Probing;
    _nextProbeAt = firstProbeAt;
    _slipSeen = false;
    _sniff.clear();
}

void Trs80LoaderSender::enter_idle(TP now)
{
    _state = State::Idle;
    _lastAlive = now;
    _sniff.clear();
}

void Trs80LoaderSender::frame_received(bool valid)
{
    if (!valid) return;
    enter_idle(_clock());
}

bool Trs80LoaderSender::available()
{
    if (_state == State::Syncing || _state == State::Sending) return false;  // the ROM is talking, not a FujiBus peer
    return _inner.available();
}

std::size_t Trs80LoaderSender::read(std::uint8_t* buffer, std::size_t maxLen)
{
    if (_state == State::Syncing || _state == State::Sending) {
        drain_and_sniff();
        return 0;
    }
    const std::size_t n = _inner.read(buffer, maxLen);
    if (n > 0 && _state == State::Probing) sniff(buffer, n);
    return n;
}

void Trs80LoaderSender::drain_and_sniff()
{
    std::uint8_t buf[64];
    std::size_t n;
    while (_inner.available() && (n = _inner.read(buf, sizeof buf)) > 0) sniff(buf, n);
}

void Trs80LoaderSender::sniff(const std::uint8_t* data, std::size_t n)
{
    const auto now = _clock();
    if (_state == State::Probing) {
        // The ROM never sends 0xC0; every FujiBus frame is delimited by it. Once one has been seen, ASCII in the
        // stream (a sector that happens to contain "Found Baud Rate") is data, not the ROM, until the line goes quiet.
        _lastRx = now;
        if (std::find(data, data + n, std::uint8_t{0xC0}) != data + n) {
            _slipSeen = true;
            _sniff.clear();
        }
        if (_slipSeen) return;
    }
    _sniff.append(reinterpret_cast<const char*>(data), n);
    if (_sniff.size() > kSniffMax) _sniff.erase(0, _sniff.size() - kSniffMax);

    if (_state == State::Probing) {
        if (_sniff.find("Found Baud Rate") != std::string::npos) {
            _state = State::Syncing;
            _syncAt = now;
            _sentFf = false;
            _sniff.clear();
        }
    } else if (_state == State::Syncing || _state == State::Sending) {
        if (_sniff.find("Error") != std::string::npos) {
            enter_probing(now + _opts.probeInterval);
        } else if (_state == State::Syncing && _sentFf && _sniff.find("Loading") != std::string::npos) {
            _state = State::Sending;
            _sendIndex = 0;
            _nextByteAt = now;
            _sniff.clear();
        }
    }
}

void Trs80LoaderSender::poll()
{
    const auto now = _clock();
    switch (_state) {
    case State::Idle:
        if (now - _lastAlive >= _opts.idleThreshold) enter_probing(now);
        break;

    case State::Probing:
        if (_slipSeen && now - _lastRx >= std::chrono::seconds(1)) _slipSeen = false;  // quiet: maybe the 4P reset
        // Never while bytes are waiting: that is a request arriving, and its response must not be cut by a probe.
        if (now >= _nextProbeAt && !_inner.available()) {
            const std::uint8_t probe = 0x55;
            _inner.write(&probe, 1);
            _nextProbeAt = now + _opts.probeInterval;
        }
        break;

    case State::Syncing:
        drain_and_sniff();
        if (_state != State::Syncing) break;
        if (!_sentFf) {
            if (now - _syncAt >= _opts.syncDelay) {
                const std::uint8_t ff = 0xFF;
                _inner.write(&ff, 1);
                _sentFf = true;
                _ffAt = now;
            }
        } else if (now - _ffAt >= _opts.replyTimeout) {
            enter_probing(now);
        }
        break;

    case State::Sending:
        drain_and_sniff();
        if (_state != State::Sending) break;
        if (_opts.sleep) {
            while (_state == State::Sending && _sendIndex < _opts.module.size()) {
                _inner.write(&_opts.module[_sendIndex], 1);
                ++_sendIndex;
                if (_sendIndex < _opts.module.size())
                    _opts.sleep(std::chrono::duration_cast<std::chrono::microseconds>(_opts.byteGap));
                drain_and_sniff();  // "Error" from the ROM aborts the send
            }
            if (_state == State::Sending) enter_idle(_clock());
            break;
        }
        if (now >= _nextByteAt && _sendIndex < _opts.module.size()) {
            _inner.write(&_opts.module[_sendIndex], 1);
            ++_sendIndex;
            _nextByteAt = now + _opts.byteGap;  // never faster than byteGap, even if poll() runs late
        }
        if (_sendIndex >= _opts.module.size()) enter_idle(now);
        break;
    }
}

} // namespace fujinet::io
