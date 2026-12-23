#include "doctest.h"

#include "fake_fs.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/config/fuji_config_yaml_store_fs.h"
#include "fujinet/diag/diagnostic_provider.h"
#include "fujinet/io/core/baud_control.h"
#include "fujinet/io/core/channel.h"
#include "fujinet/io/devices/fuji_device.h"
#include "fujinet/io/msdos_bootstrap_sender.h"
#include "fujinet/io/msdos_bootstrap_setup.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace fujinet;
using namespace fujinet::io;
using namespace std::chrono_literals;

namespace {

using TP = std::chrono::steady_clock::time_point;

struct ManualClock {
    TP now{};
};

// The serial line; its far end is the test. tx records each byte with the
// time and the rate it went out at.
class FakeSerial : public Channel, public BaudControl {
public:
    explicit FakeSerial(ManualClock& clock) : _clock(clock) {}

    void push(const std::string& s) { for (char c : s) rx.push_back(static_cast<std::uint8_t>(c)); }

    bool available() override { return !rx.empty(); }
    std::size_t read(std::uint8_t* buf, std::size_t maxLen) override
    {
        std::size_t n = 0;
        while (n < maxLen && !rx.empty()) {
            buf[n++] = rx.front();
            rx.pop_front();
        }
        return n;
    }
    void write(const std::uint8_t* buf, std::size_t len) override
    {
        for (std::size_t i = 0; i < len; ++i) tx.push_back({_clock.now, baud, buf[i]});
    }

    std::uint32_t baud_rate() const override { return baud; }
    bool set_baud_rate(std::uint32_t b) override
    {
        baud = b;
        rates.push_back(b);
        return true;
    }

    struct Tx {
        TP at;
        std::uint32_t baud;
        std::uint8_t byte;
    };
    std::deque<std::uint8_t> rx;
    std::vector<Tx> tx;
    std::uint32_t baud{115200};
    std::vector<std::uint32_t> rates;

private:
    ManualClock& _clock;
};

struct Frame {
    std::uint8_t seq{0};
    std::vector<std::uint8_t> data;
    bool sumOk{false};
};

// Parses the frames written from `from` on, as LOAD.COM would.
std::vector<Frame> frames(const std::vector<FakeSerial::Tx>& tx, std::size_t from = 0)
{
    std::vector<Frame> out;
    std::size_t i = from;
    while (i < tx.size()) {
        if (tx[i].byte != 0x02 || i + 4 > tx.size()) {
            ++i;
            continue;
        }
        Frame f;
        f.seq = tx[i + 1].byte;
        const std::size_t len = tx[i + 2].byte | (tx[i + 3].byte << 8);
        std::uint16_t sum = static_cast<std::uint16_t>(f.seq + tx[i + 2].byte + tx[i + 3].byte);
        for (std::size_t k = 0; k < len; ++k) {
            f.data.push_back(tx[i + 4 + k].byte);
            sum = static_cast<std::uint16_t>(sum + tx[i + 4 + k].byte);
        }
        const std::size_t s = i + 4 + len;
        f.sumOk = (tx[s].byte | (tx[s + 1].byte << 8)) == sum;
        out.push_back(std::move(f));
        i = s + 2;
    }
    return out;
}

std::vector<std::uint8_t> bytes(const std::string& s) { return {s.begin(), s.end()}; }

struct Rig {
    ManualClock clock;
    FakeSerial line{clock};
    std::map<std::string, std::vector<std::uint8_t>> files;
    MsdosBootstrapOptions opts = make_opts();
    MsdosBootstrapSender sender{line, &line, opts,
                                [this](const std::string& dir, const std::string& name)
                                    -> std::optional<std::vector<std::uint8_t>> {
                                    CHECK(dir == "flash:/boot/msdos/bootstrap");
                                    auto it = files.find(name);
                                    if (it == files.end()) return std::nullopt;
                                    return it->second;
                                },
                                [this] { return clock.now; }};

    static MsdosBootstrapOptions make_opts()
    {
        MsdosBootstrapOptions o;
        o.dir = "flash:/boot/msdos/bootstrap";
        o.preamble = 1s;
        o.preambleGap = 250ms;
        o.charDelay = 5ms;
        o.blockSize = 4;
        o.idleTimeout = 60s;
        o.ackTimeout = 2s;
        return o;
    }

    // Runs poll() every `step` for `span`.
    void run(std::chrono::milliseconds span, std::chrono::milliseconds step = 1ms)
    {
        const TP end = clock.now + span;
        while (clock.now < end) {
            sender.poll();
            clock.now += step;
        }
    }

    // Starts, and lets the transport reach an idle point with nothing in its
    // framer, where the sender takes the line.
    void start(std::string batch, std::vector<std::string> queue)
    {
        std::string error;
        REQUIRE(sender.start(bytes(batch), std::move(queue), error));
        CHECK_FALSE(sender.line_idle(false));
    }
};

} // namespace

TEST_CASE("msdos bootstrap: idle, it is the FujiBus line")
{
    Rig r;
    r.line.push("abc");
    CHECK(r.sender.available());
    std::uint8_t buf[8];
    CHECK(r.sender.read(buf, sizeof buf) == 3);
    const std::uint8_t out[] = {1, 2};
    r.sender.write(out, 2);
    CHECK(r.line.tx.size() == 2);
    CHECK_FALSE(r.sender.line_idle(true));
}

TEST_CASE("msdos bootstrap: the line is taken at the transport's idle point, never inside a frame")
{
    Rig r;
    std::string error;
    REQUIRE(r.sender.start(bytes("ECHO\r\n"), {"A.COM"}, error));
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Claiming);
    CHECK(r.line.baud == 115200);
    r.run(100ms);
    CHECK(r.line.tx.empty());

    // Until then FujiBus still has the line: the request in hand is read and answered.
    r.line.push("ab");
    CHECK(r.sender.available());
    std::uint8_t buf[8];
    CHECK(r.sender.read(buf, sizeof buf) == 2);
    const std::uint8_t out[] = {0xC0};
    r.sender.write(out, 1);
    CHECK(r.line.tx.size() == 1);
    CHECK(r.sender.status().droppedWrites == 0);

    // A frame still arriving is left alone while bytes keep coming...
    CHECK_FALSE(r.sender.line_idle(true));
    r.clock.now += 300ms;
    r.sender.bytes_received(1);
    CHECK_FALSE(r.sender.line_idle(true));
    r.clock.now += 300ms;
    CHECK_FALSE(r.sender.line_idle(true));
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Claiming);
    CHECK(r.line.baud == 115200);

    // ...until it has stalled: then the line is taken and the stale bytes dropped.
    r.clock.now += 300ms;
    CHECK(r.sender.line_idle(true));
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Preamble);
    CHECK(r.line.baud == 2400);
}

TEST_CASE("msdos bootstrap: an empty framer gives up the line at once, and a cancel before then takes nothing")
{
    Rig r;
    std::string error;
    REQUIRE(r.sender.start(bytes("ECHO\r\n"), {}, error));
    CHECK_FALSE(r.sender.start(bytes("ECHO\r\n"), {}, error)); // one at a time, claiming included
    r.sender.cancel();
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
    CHECK(r.line.baud == 115200);
    CHECK_FALSE(r.sender.line_idle(true)); // nothing was taken, so nothing to drop

    REQUIRE(r.sender.start(bytes("ECHO\r\n"), {}, error));
    CHECK_FALSE(r.sender.line_idle(false));
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Preamble);
    CHECK(r.line.baud == 2400);
}

TEST_CASE("msdos bootstrap: filler lines are labels, and DOS's idle NULs can only land inside them")
{
    Rig r;
    r.opts.preamble = 60s;
    r.sender.set_options(r.opts);
    r.start("ECHO HI\r\n", {"A.COM"});
    while (r.sender.status().state == MsdosBootstrapSender::State::Preamble) r.run(1ms);

    // COPY may join in at any character, and gets a NUL for each long quiet spell.
    std::string file;
    std::size_t col = 0, longest = 0;
    for (std::size_t i = 0; i < r.line.tx.size(); ++i) {
        const auto gap = i > 0 ? r.line.tx[i].at - r.line.tx[i - 1].at : 9ms;
        CHECK(gap >= 9ms); // no back-to-back characters
        if (gap > 100ms) file.push_back('\0');
        file.push_back(static_cast<char>(r.line.tx[i].byte));
        col = r.line.tx[i].byte == '\n' ? 0 : col + 1;
        longest = std::max(longest, col);
    }
    REQUIRE(file.find("\r\n") != std::string::npos);
    CHECK(longest <= 127);
    CHECK(file.front() == ':');
    for (std::size_t at = file.find('\n'); at != std::string::npos && at + 1 < file.size(); at = file.find('\n', at + 1)) {
        CHECK(file[at + 1] == ':');
    }
}

TEST_CASE("msdos bootstrap: filler, then the paced batch file and Ctrl-Z at the batch rate")
{
    Rig r;
    r.start("ECHO HI\r\n", {"A.COM"});
    CHECK(r.line.baud == 2400);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Preamble);

    // While the line is held FujiBus hears nothing and its writes are dropped.
    r.line.push("x");
    CHECK_FALSE(r.sender.available());
    const std::uint8_t out[] = {0xC0};
    r.sender.write(out, 1);
    CHECK(r.sender.status().droppedWrites == 1);
    r.line.rx.clear();

    while (r.sender.status().state == MsdosBootstrapSender::State::Preamble) r.run(1ms);
    CHECK(r.clock.now >= TP{} + 1s);
    std::string sent;
    for (const auto& t : r.line.tx) sent.push_back(static_cast<char>(t.byte));
    CHECK(sent == "::::");

    const std::size_t batchStart = r.line.tx.size();
    r.run(2s);
    REQUIRE(r.sender.status().state == MsdosBootstrapSender::State::WaitLoader);
    std::string batch;
    for (std::size_t i = batchStart; i < r.line.tx.size(); ++i) {
        CHECK(r.line.tx[i].baud == 2400);
        batch.push_back(static_cast<char>(r.line.tx[i].byte));
        if (i > batchStart) {
            // 4 ms for a character at 2400 baud, plus the 5 ms delay
            CHECK(r.line.tx[i].at - r.line.tx[i - 1].at >= 9ms);
        }
    }
    CHECK(batch == std::string("\r\nECHO HI\r\n\x1A")); // the filler line is ended first
    CHECK(r.line.baud == 9600);
}

TEST_CASE("msdos bootstrap: transferring only while a file is on its way, so the LED says when to type")
{
    Rig r;
    r.files["A.COM"] = bytes("01");
    CHECK_FALSE(r.sender.transferring());
    r.start("ECHO HI\r\n", {"A.COM"});
    CHECK_FALSE(r.sender.transferring()); // filler: type COPY
    while (r.sender.status().state == MsdosBootstrapSender::State::Preamble) r.run(1ms);
    CHECK(r.sender.transferring());
    r.run(2s);
    CHECK_FALSE(r.sender.transferring()); // sent: type BOOTSTRP
    r.line.push("?A.COM\rN");
    r.run(5ms);
    CHECK(r.sender.transferring());
    r.line.push("K");
    r.run(5ms);
    r.line.push("K");
    r.run(5ms);
    CHECK_FALSE(r.sender.transferring());
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
}

TEST_CASE("msdos bootstrap: a batch file that already ends in Ctrl-Z gets no second one")
{
    Rig r;
    r.start(std::string("X\x1A"), {});
    r.run(3s);
    std::size_t ctrlZ = 0;
    for (const auto& t : r.line.tx) ctrlZ += t.byte == 0x1A;
    CHECK(ctrlZ == 1);
}

TEST_CASE("msdos bootstrap: LOAD.COM gets the queued files in checksummed blocks, then FujiBus has the line again")
{
    Rig r;
    r.files["A.COM"] = bytes("0123456789");
    r.files["B.SYS"] = bytes("xy");
    r.start("", {"A.COM", "B.SYS"});
    CHECK(r.line.baud == 9600);
    r.run(100ms);

    r.line.push("N"); // LOAD A.COM
    r.run(5ms);
    auto f = frames(r.line.tx);
    REQUIRE(f.size() == 1);
    CHECK(f[0].seq == 0);
    CHECK(f[0].data == bytes("0123"));
    CHECK(f[0].sumOk);

    r.line.push("N"); // garbled: the same block again
    r.run(5ms);
    f = frames(r.line.tx);
    REQUIRE(f.size() == 2);
    CHECK(f[1].seq == 0);
    CHECK(r.sender.status().resends == 1);

    for (int i = 0; i < 4; ++i) {
        r.line.push("K");
        r.run(5ms);
    }
    f = frames(r.line.tx);
    REQUIRE(f.size() == 5);
    CHECK(f[2].data == bytes("4567"));
    CHECK(f[3].data == bytes("89"));
    CHECK(f[4].data.empty()); // end of file
    CHECK(f[4].seq == 3);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::WaitLoader);
    CHECK(r.sender.status().filesDone == 1);

    r.line.push("N"); // LOAD B.SYS
    r.run(5ms);
    r.line.push("K");
    r.run(5ms);
    r.line.push("K");
    r.run(5ms);
    f = frames(r.line.tx);
    REQUIRE(f.size() == 7);
    CHECK(f[5].data == bytes("xy"));
    CHECK(f[5].seq == 0);
    CHECK(f[6].data.empty());

    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
    CHECK(r.sender.status().filesDone == 2);
    CHECK(r.line.baud == 115200);
    // The transport drops whatever partial frame it held from before.
    CHECK(r.sender.line_idle(true));
    CHECK_FALSE(r.sender.line_idle(true));
}

TEST_CASE("msdos bootstrap: an unanswered block is sent again, and given up after too many")
{
    Rig r;
    r.files["A.COM"] = bytes("abc");
    r.opts.maxResends = 2;
    r.sender.set_options(r.opts);
    r.start("", {"A.COM"});
    r.run(100ms);
    r.line.push("N");
    r.run(2500ms, 10ms);
    CHECK(frames(r.line.tx).size() == 2);
    r.run(5s, 10ms);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::WaitLoader);
    // The file goes back to the head of the queue for the next LOAD.
    REQUIRE(r.sender.status().queue.size() == 1);
    CHECK(r.sender.status().queue[0] == "A.COM");
}

TEST_CASE("msdos bootstrap: a loader that names its file gets it, or an X when there is none")
{
    Rig r;
    r.files["FUJINET.SYS"] = bytes("drv");
    r.start("", {});
    r.run(100ms);

    r.line.push("?NOPE.EXE\rN");
    r.run(5ms);
    REQUIRE(r.line.tx.size() == 1);
    CHECK(r.line.tx[0].byte == 'X');

    r.line.push("?FUJINET.SYS\rN");
    r.run(5ms);
    auto f = frames(r.line.tx);
    REQUIRE(f.size() == 1);
    CHECK(f[0].data == bytes("drv"));
    r.line.push("K");
    r.run(5ms);
    r.line.push("K");
    r.run(5ms);
    // No queue: it keeps serving named requests until idle.
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::WaitLoader);
    CHECK(r.sender.status().filesDone == 1);
}

TEST_CASE("msdos bootstrap: no LOAD for the idle time, or a cancel, gives the line back")
{
    Rig r;
    r.start("", {"A.COM"});
    r.run(59s, 100ms);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::WaitLoader);
    r.run(2s, 100ms);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
    CHECK(r.line.baud == 115200);

    r.start("ECHO\r\n", {});
    CHECK(r.line.baud == 2400);
    std::string error;
    CHECK_FALSE(r.sender.start({}, {}, error));
    CHECK_FALSE(error.empty());
    r.sender.cancel();
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
    CHECK(r.line.baud == 115200);
}

TEST_CASE("msdos bootstrap button: the first press sends the batch file and serves FUJINET.SYS")
{
    Rig r;
    r.files["BOOT.BAT"] = bytes("ECHO\r\n");
    r.files["FUJINET.SYS"] = bytes("drv");
    toggle_msdos_bootstrap(r.sender, "BOOT.BAT");
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Claiming);
    CHECK_FALSE(r.sender.holds_line()); // FujiBus still has it
    CHECK_FALSE(r.sender.line_idle(false));
    CHECK(r.sender.holds_line());

    r.run(3s);
    REQUIRE(r.sender.status().state == MsdosBootstrapSender::State::WaitLoader);
    CHECK(r.sender.status().batchSent == 9); // the batch file and Ctrl-Z
    CHECK(r.sender.holds_line());

    // LOAD.COM asks without a name, acknowledges the file's block and its end.
    const std::size_t from = r.line.tx.size();
    for (const char* reply : {"N", "K", "K"}) {
        r.line.push(reply);
        r.run(10ms);
    }
    const auto sent = frames(r.line.tx, from);
    REQUIRE(sent.size() == 2);
    CHECK(sent[0].data == bytes("drv"));
    CHECK(sent[1].data.empty());
    CHECK_FALSE(r.sender.holds_line());
    CHECK(r.line.baud == 115200);
}

TEST_CASE("msdos bootstrap button: a second press stops it, waiting for the line or holding it")
{
    Rig r;
    r.files["BOOTSTRP.BAT"] = bytes("ECHO\r\n");
    r.files["FUJINET.SYS"] = bytes("drv");
    toggle_msdos_bootstrap(r.sender, "BOOTSTRP.BAT");
    toggle_msdos_bootstrap(r.sender, "BOOTSTRP.BAT");
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);

    toggle_msdos_bootstrap(r.sender, "BOOTSTRP.BAT");
    CHECK_FALSE(r.sender.line_idle(false));
    REQUIRE(r.line.baud == 2400);
    toggle_msdos_bootstrap(r.sender, "BOOTSTRP.BAT");
    CHECK_FALSE(r.sender.holds_line());
    CHECK(r.line.baud == 115200);
}

TEST_CASE("msdos bootstrap button: FujiBus keeps the line when a file is missing")
{
    Rig r;
    SUBCASE("no driver") { r.files["BOOTSTRP.BAT"] = bytes("ECHO\r\n"); }
    SUBCASE("no batch file") { r.files["FUJINET.SYS"] = bytes("drv"); }
    SUBCASE("empty batch file")
    {
        r.files["FUJINET.SYS"] = bytes("drv");
        r.files["BOOTSTRP.BAT"] = {};
    }
    const auto what = toggle_msdos_bootstrap(r.sender, "BOOTSTRP.BAT");
    CHECK(what.find("not started") == 0);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
}

TEST_CASE("msdos bootstrap: a line whose rate is fixed is never re-rated")
{
    ManualClock clock;
    FakeSerial line(clock);
    MsdosBootstrapSender sender(line, nullptr, Rig::make_opts(), {}, [&clock] { return clock.now; });
    std::string error;
    REQUIRE(sender.start(bytes("A"), {}, error));
    CHECK_FALSE(sender.line_idle(false));
    sender.cancel();
    CHECK(line.rates.empty());
}

TEST_CASE("msdos bootstrap: only bare DOS names are served")
{
    CHECK(msdos_bootstrap_name_ok("FUJINET.SYS"));
    CHECK(msdos_bootstrap_name_ok("bootstrp.bat"));
    CHECK_FALSE(msdos_bootstrap_name_ok(""));
    CHECK_FALSE(msdos_bootstrap_name_ok(".."));
    CHECK_FALSE(msdos_bootstrap_name_ok("../X.SYS"));
    CHECK_FALSE(msdos_bootstrap_name_ok("A/B"));
    CHECK_FALSE(msdos_bootstrap_name_ok("C:X"));
    CHECK_FALSE(msdos_bootstrap_name_ok("TOOLONGNAME.EXE"));
    CHECK_FALSE(msdos_bootstrap_name_ok("A.B.C"));
}

TEST_CASE("msdos bootstrap: files come from the configured directory, in any case")
{
    auto flash = std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash);
    flash->createDirectory("/boot");
    flash->createDirectory("/boot/msdos");
    flash->createDirectory("/boot/msdos/bootstrap");
    flash->create_file("/boot/msdos/bootstrap/fujinet.sys", bytes("drv"));
    fs::StorageManager storage;
    REQUIRE(storage.registerFileSystem(std::move(flash)));

    auto data = load_msdos_bootstrap_file(storage, "flash:/boot/msdos/bootstrap/", "FUJINET.SYS");
    REQUIRE(data);
    CHECK(*data == bytes("drv"));
    CHECK_FALSE(load_msdos_bootstrap_file(storage, "flash:/boot/msdos/bootstrap", "OTHER.SYS"));
    CHECK_FALSE(load_msdos_bootstrap_file(storage, "flash:/boot/msdos/bootstrap", "../x"));
}

TEST_CASE("msdos mode: the PC gets the utility disk from flash unless the boot settings name another")
{
    auto flash = std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash);
    flash->createDirectory("/boot");
    flash->createDirectory("/boot/msdos");
    flash->create_file("/boot/msdos/autorun.img", bytes("img"));
    auto* flashFs = flash.get();
    fs::StorageManager storage;
    REQUIRE(storage.registerFileSystem(std::move(flash)));

    const config::BootConfig generic{};
    REQUIRE(generic.mode == config::BootMode::Config);

    SUBCASE("MS-DOS mode, generic default, nothing there: the MS-DOS disk")
    {
        const auto eff = msdos_effective_boot_config(generic, true, storage);
        CHECK(eff.configUri == std::string(kMsdosBootDiskUri));
        CHECK(eff.mode == config::BootMode::Config);
        CHECK(eff.readOnly == generic.readOnly);
    }
    SUBCASE("no MS-DOS disk in flash (another platform's build): unchanged")
    {
        fs::StorageManager other;
        REQUIRE(other.registerFileSystem(
            std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash)));
        CHECK(msdos_effective_boot_config(generic, true, other).configUri == generic.configUri);
    }
    SUBCASE("no flash filesystem (POSIX): unchanged")
    {
        fs::StorageManager none;
        CHECK(msdos_effective_boot_config(generic, true, none).configUri == generic.configUri);
    }
    SUBCASE("not MS-DOS mode (TRS-80 loader, cradle, packet link): unchanged")
    {
        CHECK(msdos_effective_boot_config(generic, false, storage).configUri == generic.configUri);
    }
    SUBCASE("a config_uri in fujinet.yaml wins")
    {
        config::BootConfig b = generic;
        b.configUri = "flash:/boot/trs80/boot.xfd";
        CHECK(msdos_effective_boot_config(b, true, storage).configUri == "flash:/boot/trs80/boot.xfd");
    }
    SUBCASE("boot.mode normal mounts nothing, and stays so")
    {
        config::BootConfig b = generic;
        b.mode = config::BootMode::Normal;
        CHECK(msdos_effective_boot_config(b, true, storage).configUri == generic.configUri);
    }
    SUBCASE("a disk at the generic default path wins")
    {
        flashFs->create_file("/boot/autorun.img", bytes("mine"));
        CHECK(msdos_effective_boot_config(generic, true, storage).configUri == generic.configUri);
    }
}

TEST_CASE("msdos bootstrap: a name repeated before the first block is no answer, and matches the queue in any case")
{
    Rig r;
    r.files["KNX.COM"] = bytes("01234567");
    r.start("", {"knx.com"});
    r.run(100ms);
    r.line.push("?KNX.COM\rN");
    r.run(5ms);
    REQUIRE(r.sender.status().state == MsdosBootstrapSender::State::Sending);
    CHECK(r.sender.status().queue.empty());

    r.line.push("?KNX.COM\rN"); // the first block was garbled
    r.run(5ms);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Sending);
    CHECK(r.sender.status().resends == 1);
    CHECK(r.sender.status().fileSent == 0);
    auto f = frames(r.line.tx);
    REQUIRE(f.size() == 2);
    CHECK(f[1].seq == 0);

    for (int i = 0; i < 3; ++i) {
        r.line.push("K");
        r.run(5ms);
    }
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
}

TEST_CASE("msdos bootstrap: a stray '?' from the line costs one resend, not the file")
{
    Rig r;
    r.opts.ackTimeout = 1s;
    r.sender.set_options(r.opts);
    r.files["A.COM"] = bytes("01234567");
    r.start("", {"A.COM"});
    r.run(100ms);
    r.line.push("?A.COM\rN");
    r.run(5ms);
    r.line.push("K"); // the first block is in
    r.run(5ms);
    r.line.push("?"); // noise: the next answer is taken for part of a name
    r.run(5ms);
    r.line.push("K");
    r.run(1500ms); // no answer seen: the block goes again, once
    CHECK(r.sender.status().resends == 1);
    for (int i = 0; i < 2; ++i) {
        r.line.push("K"); // the second block, then the end of the file
        r.run(5ms);
    }
    CHECK(r.sender.status().filesDone == 1);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);
}

TEST_CASE("msdos bootstrap config: a saved config with the batch file's old name uses the new one")
{
    tests::MemoryFileSystem fs("flash", fs::FileSystemKind::LocalFlash);
    fs.create_file("fujinet.yaml", bytes("msdos_bootstrap:\n  batch: MKLOAD.BAT\n"));
    config::YamlFujiConfigStoreFs store(&fs, nullptr, "fujinet.yaml", config::FujiConfig{});
    CHECK(store.load().msdosBootstrap.batch == "BOOTSTRP.BAT");
}

TEST_CASE("msdos bootstrap config: defaults and yaml round trip")
{
    config::FujiConfig cfg;
    CHECK(cfg.msdosBootstrap.dir == "flash:/boot/msdos/bootstrap");
    CHECK(cfg.msdosBootstrap.batch == "BOOTSTRP.BAT");
    CHECK(cfg.msdosBootstrap.batchBaud == 2400);
    CHECK(cfg.msdosBootstrap.loadBaud == 9600);

    tests::MemoryFileSystem fs("flash", fs::FileSystemKind::LocalFlash);
    const std::string yaml = "msdos_bootstrap:\n"
                             "  dir: sd:/dos\n"
                             "  batch: MK2.BAT\n"
                             "  batch_baud: 1200\n"
                             "  load_baud: 4800\n"
                             "  char_delay_ms: 8\n"
                             "  preamble_seconds: 30\n"
                             "  idle_seconds: 120\n";
    fs.create_file("fujinet.yaml", bytes(yaml));
    config::YamlFujiConfigStoreFs store(&fs, nullptr, "fujinet.yaml", config::FujiConfig{});
    auto loaded = store.load();
    CHECK(loaded.msdosBootstrap.dir == "sd:/dos");
    CHECK(loaded.msdosBootstrap.batch == "MK2.BAT");
    CHECK(loaded.msdosBootstrap.batchBaud == 1200);
    CHECK(loaded.msdosBootstrap.loadBaud == 4800);
    CHECK(loaded.msdosBootstrap.charDelayMs == 8);
    CHECK(loaded.msdosBootstrap.preambleSeconds == 30);
    CHECK(loaded.msdosBootstrap.idleSeconds == 120);

    store.save(loaded);
    auto again = store.load();
    CHECK(again.msdosBootstrap.dir == "sd:/dos");
    CHECK(again.msdosBootstrap.idleSeconds == 120);

    const auto o = msdos_bootstrap_options(loaded.msdosBootstrap);
    CHECK(o.dir == "sd:/dos");
    CHECK(o.batchBaud == 1200);
    CHECK(o.loadBaud == 4800);
    CHECK(o.charDelay == 8ms);
    CHECK(o.preamble == 30s);
    CHECK(o.idleTimeout == 120s);
}

namespace {

diag::DiagResult run_cmd(diag::IDiagnosticProvider& p, std::vector<std::string> words)
{
    diag::DiagArgsView args;
    for (const auto& w : words) args.argv.emplace_back(w);
    return p.execute(args);
}

} // namespace

TEST_CASE("msdos diagnostics: settings, start, status and cancel")
{
    Rig r;
    r.files["BOOTSTRP.BAT"] = bytes("ECHO\r\n");
    r.files["FUJINET.SYS"] = bytes("drv");
    io::FujiDevice fuji(nullptr, nullptr);
    fuji.config_mut().msdosBootstrap.dir = "flash:/boot/msdos/bootstrap";
    auto provider = diag::create_msdos_bootstrap_diagnostic_provider(&r.sender, &fuji);

    std::vector<diag::DiagCommandSpec> specs;
    provider->list_commands(specs);
    CHECK(specs.size() == 7);

    auto res = run_cmd(*provider, {"msdos.get"});
    CHECK(res.status == diag::DiagStatus::Ok);
    CHECK(res.text.find("load_baud: 9600\r\n") != std::string::npos);

    CHECK(run_cmd(*provider, {"msdos.set", "load_baud", "12"}).status == diag::DiagStatus::InvalidArgs);
    CHECK(run_cmd(*provider, {"msdos.set", "batch", "../X"}).status == diag::DiagStatus::InvalidArgs);
    CHECK(run_cmd(*provider, {"msdos.set", "nope", "1"}).status == diag::DiagStatus::InvalidArgs);
    res = run_cmd(*provider, {"msdos.set", "char_delay_ms", "9"});
    CHECK(res.status == diag::DiagStatus::Ok);
    CHECK(fuji.config().msdosBootstrap.charDelayMs == 9);
    CHECK(r.sender.options().charDelay == 9ms);
    CHECK(run_cmd(*provider, {"msdos.save"}).status == diag::DiagStatus::NotReady);

    CHECK(run_cmd(*provider, {"msdos.bootstrap", "NOPE.SYS"}).status == diag::DiagStatus::NotFound);
    CHECK(run_cmd(*provider, {"msdos.bootstrap", "a/b"}).status == diag::DiagStatus::InvalidArgs);
    CHECK(r.sender.status().state == MsdosBootstrapSender::State::Idle);

    res = run_cmd(*provider, {"msdos.bootstrap", "FUJINET.SYS"});
    CHECK(res.status == diag::DiagStatus::Ok);
    CHECK(res.text.find("COPY COM1 BOOTSTRP.BAT") != std::string::npos);
    CHECK(res.text.find("type:  BOOTSTRP\r\n") != std::string::npos);
    CHECK(run_cmd(*provider, {"msdos.load"}).status == diag::DiagStatus::Busy);

    res = run_cmd(*provider, {"msdos.status"});
    CHECK(res.text.rfind("enabled: yes\r\nstate: claiming\r\n", 0) == 0);
    CHECK_FALSE(r.sender.line_idle(false)); // the transport's next idle point
    res = run_cmd(*provider, {"msdos.status"});
    CHECK(res.text.rfind("enabled: yes\r\nstate: preamble\r\n", 0) == 0);
    CHECK(res.text.find("queue: FUJINET.SYS\r\n") != std::string::npos);

    run_cmd(*provider, {"msdos.cancel"});
    res = run_cmd(*provider, {"msdos.status"});
    CHECK(res.text.find("state: idle\r\n") != std::string::npos);
    CHECK(res.text.find("last: cancelled\r\n") != std::string::npos);

    // The batch file fetches the driver whether or not the console names it.
    r.files["OTHER.COM"] = bytes("x");
    REQUIRE(run_cmd(*provider, {"msdos.bootstrap", "OTHER.COM"}).status == diag::DiagStatus::Ok);
    CHECK(r.sender.status().queue == std::vector<std::string>{"FUJINET.SYS", "OTHER.COM"});
    run_cmd(*provider, {"msdos.cancel"});

    r.files.erase("BOOTSTRP.BAT");
    CHECK(run_cmd(*provider, {"msdos.bootstrap"}).status == diag::DiagStatus::NotFound);
}

TEST_CASE("msdos diagnostics: where the bootstrap is not available, status says why and the commands refuse")
{
    io::FujiDevice fuji(nullptr, nullptr);
    const std::string why = msdos_bootstrap_inactive_reason(true, false, false);
    auto provider = diag::create_msdos_bootstrap_diagnostic_provider(nullptr, &fuji, why);

    auto res = run_cmd(*provider, {"msdos.status"});
    CHECK(res.status == diag::DiagStatus::Ok);
    CHECK(res.text == "enabled: no\r\nreason: " + why + "\r\n");
    for (const char* cmd : {"msdos.bootstrap", "msdos.load", "msdos.cancel"}) {
        res = run_cmd(*provider, {cmd});
        CHECK(res.status == diag::DiagStatus::NotReady);
        CHECK(res.text.find(why) != std::string::npos);
    }
    // The settings still work, ready for when the line is free.
    CHECK(run_cmd(*provider, {"msdos.set", "load_baud", "4800"}).status == diag::DiagStatus::Ok);
    CHECK(fuji.config().msdosBootstrap.loadBaud == 4800);
    CHECK(run_cmd(*provider, {"msdos.get"}).text.find("load_baud: 4800\r\n") != std::string::npos);
}

TEST_CASE("msdos bootstrap: why it is not available")
{
    CHECK(msdos_bootstrap_inactive_reason(false, false, true).empty());
    CHECK(msdos_bootstrap_inactive_reason(true, false, false).find("TRS-80 loader") != std::string::npos);
    CHECK(msdos_bootstrap_inactive_reason(false, true, false).find("Palm cradle") != std::string::npos);
    CHECK(msdos_bootstrap_inactive_reason(false, false, false).find("packet link") != std::string::npos);
}
