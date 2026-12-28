#include "doctest.h"

// FileDevice CopyFile: a copy made inside the device, a step per request.
#include "fujinet/fs/filesystem.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/fs/tnfs_filesystem.h"
#include "fujinet/io/core/io_message.h"
#include "fujinet/io/devices/file_commands.h"
#include "fujinet/io/devices/file_device.h"
#include "fake_fs.h"
#include "fake_tnfs_server.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using fujinet::fs::FileInfo;
using fujinet::fs::FileSystemKind;
using fujinet::fs::IFile;
using fujinet::fs::IFileSystem;
using fujinet::fs::StorageManager;
using fujinet::io::FileDevice;
using fujinet::io::IORequest;
using fujinet::io::IOResponse;
using fujinet::io::StatusCode;
using fujinet::io::protocol::FileCommand;
using fujinet::tests::FakeTnfsServer;
using fujinet::tests::MemoryFileSystem;
using std::chrono::milliseconds;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kOverwrite = 0x01;
constexpr std::uint8_t kAbort = 0x02;

void put16(Bytes& out, std::size_t v)
{
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}

Bytes copy_request(std::string_view src, std::string_view dst, std::uint32_t offset, std::uint16_t maxBytes,
                   std::uint8_t flags)
{
    Bytes p{1};
    put16(p, src.size());
    p.insert(p.end(), src.begin(), src.end());
    put16(p, dst.size());
    p.insert(p.end(), dst.begin(), dst.end());
    put16(p, offset & 0xFFFF);
    put16(p, offset >> 16);
    put16(p, maxBytes);
    p.push_back(flags);
    return p;
}

struct Step {
    StatusCode status{StatusCode::Ok};
    bool done{false};
    bool exists{false};
    std::uint32_t next{0};
    std::uint32_t total{0};
};

Step send(FileDevice& device, Bytes payload)
{
    IORequest req{};
    req.command = static_cast<std::uint16_t>(FileCommand::CopyFile);
    req.payload = std::move(payload);
    const IOResponse resp = device.handle(req);
    Step s;
    s.status = resp.status;
    if (resp.status == StatusCode::Ok) {
        REQUIRE(resp.payload.size() == 12);
        auto u32 = [&](std::size_t at) {
            return static_cast<std::uint32_t>(resp.payload[at] | (resp.payload[at + 1] << 8) |
                                              (resp.payload[at + 2] << 16) | (resp.payload[at + 3] << 24));
        };
        s.done = (resp.payload[1] & 0x01) != 0;
        s.exists = (resp.payload[1] & 0x02) != 0;
        s.next = u32(4);
        s.total = u32(8);
    }
    return s;
}

Step step(FileDevice& device, std::string_view src, std::string_view dst, std::uint32_t offset,
          std::uint16_t maxBytes = 0, std::uint8_t flags = 0)
{
    return send(device, copy_request(src, dst, offset, maxBytes, flags));
}

// Repeat until done, as a host does. Returns the number of requests.
int copy_all(FileDevice& device, std::string_view src, std::string_view dst, std::uint16_t maxBytes,
             std::uint8_t flags = 0, std::uint32_t from = 0)
{
    std::uint32_t at = from;
    for (int requests = 1; requests < 1000; ++requests) {
        const Step s = step(device, src, dst, at, maxBytes, flags);
        REQUIRE(s.status == StatusCode::Ok);
        REQUIRE_FALSE(s.exists);
        if (s.done) return requests;
        REQUIRE(s.next > at);
        at = s.next;
    }
    FAIL("the copy never finished");
    return 0;
}

Bytes pattern(std::size_t n, std::uint8_t seed)
{
    Bytes v(n);
    for (std::size_t i = 0; i < n; ++i) v[i] = static_cast<std::uint8_t>(i * 7 + i / 512 + seed);
    return v;
}

// A disk with room for `room` more bytes.
class SmallDisk final : public IFileSystem {
public:
    MemoryFileSystem inner{"sd0", FileSystemKind::LocalSD};
    std::size_t room = 0;

    FileSystemKind kind() const override { return FileSystemKind::LocalSD; }
    std::string name() const override { return "sd0"; }
    bool exists(const std::string& p) override { return inner.exists(p); }
    bool isDirectory(const std::string& p) override { return inner.isDirectory(p); }
    bool createDirectory(const std::string& p) override { return inner.createDirectory(p); }
    bool removeFile(const std::string& p) override { return inner.removeFile(p); }
    bool removeDirectory(const std::string& p) override { return inner.removeDirectory(p); }
    bool rename(const std::string& a, const std::string& b) override { return inner.rename(a, b); }
    bool stat(const std::string& p, FileInfo& out) override { return inner.stat(p, out); }
    bool listDirectory(const std::string& p, std::vector<FileInfo>& out) override { return inner.listDirectory(p, out); }
    std::unique_ptr<IFile> open(const std::string& p, const char* mode) override
    {
        auto f = inner.open(p, mode);
        if (!f) return nullptr;
        return std::make_unique<Limited>(std::move(f), room);
    }

private:
    class Limited final : public IFile {
    public:
        Limited(std::unique_ptr<IFile> f, std::size_t& room) : _f(std::move(f)), _room(room) {}
        std::size_t read(void* d, std::size_t n) override { return _f->read(d, n); }
        std::size_t write(const void* s, std::size_t n) override
        {
            const std::size_t w = _f->write(s, std::min(n, _room));
            _room -= w;
            return w;
        }
        bool seek(std::uint64_t o) override { return _f->seek(o); }
        std::uint64_t tell() const override { return _f->tell(); }
        bool flush() override { return _f->flush(); }

    private:
        std::unique_ptr<IFile> _f;
        std::size_t& _room;
    };
};

struct Rig {
    std::shared_ptr<FakeTnfsServer> server = std::make_shared<FakeTnfsServer>(true);
    MemoryFileSystem* host = nullptr;
    StorageManager storage;

    Rig()
    {
        auto fs = std::make_unique<MemoryFileSystem>("host");
        host = fs.get();
        REQUIRE(storage.registerFileSystem(std::move(fs)));
        REQUIRE(storage.registerFileSystem(fujinet::fs::make_tnfs_filesystem(server)));
    }

    Bytes local(const std::string& path)
    {
        auto f = host->open(path, "rb");
        REQUIRE(f != nullptr);
        FileInfo info{};
        REQUIRE(host->stat(path, info));
        Bytes v(static_cast<std::size_t>(info.sizeBytes));
        REQUIRE(f->read(v.data(), v.size()) == v.size());
        return v;
    }
};

const char* const kSrc = "tnfs://server/game.atr";

} // namespace

TEST_CASE("CopyFile: a TNFS file is copied to a local one, opened once, in bounded steps")
{
    Rig rig;
    const Bytes file = pattern(20 * 512 - 100, 1);
    rig.server->files["/game.atr"] = file;
    FileDevice device(rig.storage);

    const Step first = step(device, kSrc, "host:/new.atr", 0, 1024);
    CHECK(first.next == 1024);
    CHECK(first.total == file.size());
    CHECK_FALSE(first.done);
    CHECK(copy_all(device, kSrc, "host:/new.atr", 1024, 0, first.next) == 9);
    CHECK(rig.local("/new.atr") == file);
    CHECK(rig.server->opens == 8); // the file and its read-ahead handles
    CHECK(rig.server->open_handles() == 0);
}

TEST_CASE("CopyFile: a local file is copied to TNFS, whose writes are 512 bytes at most")
{
    Rig rig;
    const Bytes file = pattern(3 * 4096 + 5, 2);
    REQUIRE(rig.host->create_file("/a.atr", file));
    FileDevice device(rig.storage);
    copy_all(device, "host:/a.atr", "tnfs://server/b.atr", 0);
    CHECK(rig.server->files["/b.atr"] == file);
    CHECK(rig.server->open_handles() == 0);
}

TEST_CASE("CopyFile: sizes around a block and an empty file")
{
    for (const std::size_t size : {0U, 1U, 511U, 512U, 513U, 4096U, 4097U}) {
        CAPTURE(size);
        Rig rig;
        const Bytes file = pattern(size, 3);
        rig.server->files["/game.atr"] = file;
        FileDevice device(rig.storage);
        copy_all(device, kSrc, "host:/n", 512);
        CHECK(rig.local("/n") == file);
    }
}

TEST_CASE("CopyFile: a step stops at its time slice, after at least one block")
{
    Rig rig;
    rig.server->files["/game.atr"] = pattern(4 * 512, 4);
    FileDevice device(rig.storage, FileDevice::kReadIdle, milliseconds{0});
    CHECK(step(device, kSrc, "host:/n", 0).next == 512);
    CHECK(step(device, kSrc, "host:/n", 512).next == 1024);
}

TEST_CASE("CopyFile: a destination ending in / keeps the source's name")
{
    Rig rig;
    const Bytes file = pattern(700, 5);
    rig.server->files["/game.atr"] = file;
    REQUIRE(rig.host->createDirectory("/disks"));
    FileDevice device(rig.storage);
    copy_all(device, kSrc, "host:/disks/", 0);
    CHECK(rig.local("/disks/game.atr") == file);
}

TEST_CASE("CopyFile: an existing destination is reported, and replaced only when asked")
{
    Rig rig;
    const Bytes file = pattern(700, 6);
    const Bytes old = pattern(2000, 7);
    rig.server->files["/game.atr"] = file;
    REQUIRE(rig.host->create_file("/n", old));
    FileDevice device(rig.storage);

    const Step s = step(device, kSrc, "host:/n", 0);
    CHECK(s.status == StatusCode::Ok);
    CHECK(s.exists);
    CHECK_FALSE(s.done);
    CHECK(rig.local("/n") == old);

    copy_all(device, kSrc, "host:/n", 0, kOverwrite);
    CHECK(rig.local("/n") == file); // and nothing of the longer old file after it
}

TEST_CASE("CopyFile: a file is never copied onto itself, however it is spelled")
{
    Rig rig;
    const Bytes file = pattern(700, 8);
    rig.server->files["/game.atr"] = file;
    REQUIRE(rig.host->create_file("/n.atr", file));
    FileDevice device(rig.storage);

    for (const char* dst : {"tnfs://server/game.atr", "tnfs://server:16384/game.atr", "tnfs://SERVER/GAME.ATR",
                            "tnfs://server//game.atr", "tnfs://server/"}) {
        CAPTURE(dst);
        CHECK(step(device, kSrc, dst, 0, 0, kOverwrite).status == StatusCode::InvalidRequest);
    }
    CHECK(step(device, "host:/n.atr", "host:/N.ATR", 0, 0, kOverwrite).status == StatusCode::InvalidRequest);
    CHECK(rig.server->files["/game.atr"] == file);
    CHECK(rig.local("/n.atr") == file);
}

TEST_CASE("CopyFile: a repeated request copies the step again")
{
    Rig rig;
    const Bytes file = pattern(3000, 9);
    rig.server->files["/game.atr"] = file;
    FileDevice device(rig.storage);

    CHECK(step(device, kSrc, "host:/n", 0, 1000).next == 1000);
    // The first reply was lost: the half-made file must not be taken for someone else's.
    const Step again = step(device, kSrc, "host:/n", 0, 1000);
    CHECK_FALSE(again.exists);
    CHECK(again.next == 1000);
    CHECK(step(device, kSrc, "host:/n", 1000, 1000).next == 2000);
    CHECK(step(device, kSrc, "host:/n", 1000, 1000).next == 2000);
    copy_all(device, kSrc, "host:/n", 1000, 0, 2000);
    CHECK(rig.local("/n") == file);
}

TEST_CASE("CopyFile: a copy left idle gives its files back and can go on")
{
    Rig rig;
    const Bytes file = pattern(3000, 10);
    rig.server->files["/game.atr"] = file;
    FileDevice device(rig.storage, milliseconds{0});

    REQUIRE(step(device, kSrc, "host:/n", 0, 1000).next == 1000);
    CHECK(rig.server->open_handles() > 0);
    device.poll();
    CHECK(rig.server->open_handles() == 0);

    SUBCASE("continue")
    {
        copy_all(device, kSrc, "host:/n", 1000, 0, 1000);
        CHECK(rig.local("/n") == file);
    }
    SUBCASE("abort")
    {
        CHECK(step(device, kSrc, "host:/n", 1000, 0, kAbort).status == StatusCode::Ok);
        CHECK_FALSE(rig.host->exists("/n"));
    }
    SUBCASE("the source is gone: the partial file goes too")
    {
        rig.server->files.erase("/game.atr");
        CHECK(step(device, kSrc, "host:/n", 1000, 1000).status == StatusCode::IOError);
        CHECK_FALSE(rig.host->exists("/n"));
    }
    SUBCASE("continue past the end of what was written is refused")
    {
        CHECK(step(device, kSrc, "host:/n", 2000, 1000).status == StatusCode::IOError);
    }
}

TEST_CASE("CopyFile: abort removes only the file being written")
{
    Rig rig;
    rig.server->files["/game.atr"] = pattern(3000, 11);
    const Bytes other = pattern(10, 12);
    REQUIRE(rig.host->create_file("/other", other));
    FileDevice device(rig.storage);

    CHECK(step(device, kSrc, "host:/other", 0, 0, kAbort).status == StatusCode::InvalidRequest);
    CHECK(rig.local("/other") == other);

    REQUIRE(step(device, kSrc, "host:/n", 0, 1000).next == 1000);
    CHECK(step(device, kSrc, "host:/other", 0, 0, kAbort).status == StatusCode::InvalidRequest);
    CHECK(step(device, kSrc, "host:/n", 1000, 0, kAbort).status == StatusCode::Ok);
    CHECK_FALSE(rig.host->exists("/n"));
    CHECK(rig.local("/other") == other);
}

TEST_CASE("CopyFile: a full disk fails the copy and leaves no partial file")
{
    StorageManager storage;
    auto disk = std::make_unique<SmallDisk>();
    SmallDisk* const sd = disk.get();
    sd->room = 5000;
    auto host = std::make_unique<MemoryFileSystem>("host");
    REQUIRE(host->create_file("/big", pattern(9000, 13)));
    REQUIRE(storage.registerFileSystem(std::move(host)));
    REQUIRE(storage.registerFileSystem(std::move(disk)));
    FileDevice device(storage);
    CHECK(step(device, "host:/big", "sd0:/big", 0).status == StatusCode::IOError);
    CHECK_FALSE(sd->exists("/big"));
}

TEST_CASE("CopyFile: a source the server has forgotten is opened again")
{
    Rig rig;
    const Bytes file = pattern(32 * 512, 14);
    rig.server->files["/game.atr"] = file;
    FileDevice device(rig.storage);
    REQUIRE(step(device, kSrc, "host:/n", 0, 512).next == 512);
    rig.server->forget_handles();
    copy_all(device, kSrc, "host:/n", 2048, 0, 512);
    CHECK(rig.local("/n") == file);
}

TEST_CASE("CopyFile: a step that has to open the source again still moves on")
{
    Rig rig;
    rig.server->files["/game.atr"] = pattern(32 * 512, 14);
    FileDevice device(rig.storage, FileDevice::kReadIdle, milliseconds{0});
    std::uint32_t at = 0;
    while (at < 8 * 512) at = step(device, kSrc, "host:/n", at).next; // the read-ahead is used up
    rig.server->forget_handles();
    CHECK(step(device, kSrc, "host:/n", at).next == at + 512);
}

TEST_CASE("CopyFile: a source that cannot be read leaves an existing destination alone")
{
    Rig rig;
    const Bytes old = pattern(20, 15);
    REQUIRE(rig.host->create_file("/n", old));
    REQUIRE(rig.host->createDirectory("/dir"));
    FileDevice device(rig.storage);
    CHECK(step(device, "tnfs://server/missing", "host:/n", 0, 0, kOverwrite).status == StatusCode::IOError);
    CHECK(rig.local("/n") == old);
    CHECK(step(device, "host:/dir", "host:/m", 0).status == StatusCode::InvalidRequest);
    CHECK(step(device, "host:/n", "host:/dir", 0, 0, kOverwrite).status == StatusCode::InvalidRequest);
    CHECK(step(device, "nosuch:/a", "host:/m", 0).status == StatusCode::DeviceNotFound);
    CHECK(step(device, "host:/n", "nosuch:/a", 0).status == StatusCode::DeviceNotFound);
}

TEST_CASE("CopyFile: malformed requests are refused, extra trailing bytes ignored")
{
    Rig rig;
    REQUIRE(rig.host->create_file("/a", pattern(5, 16)));
    FileDevice device(rig.storage);
    const Bytes good = copy_request("host:/a", "host:/b", 0, 0, 0);
    for (std::size_t n = 0; n < good.size(); ++n) {
        CAPTURE(n);
        CHECK(send(device, Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n))).status ==
              StatusCode::InvalidRequest);
    }
    CHECK_FALSE(rig.host->exists("/b"));
    Bytes longer = good;
    longer.push_back(0x55);
    CHECK(send(device, longer).done);
}

TEST_CASE("CopyFile: a finished copy shows in the next directory listing")
{
    Rig rig;
    REQUIRE(rig.host->create_file("/a", pattern(5, 17)));
    FileDevice device(rig.storage);
    auto total = [&] {
        IORequest req{};
        req.command = static_cast<std::uint16_t>(FileCommand::ListPages);
        const std::string uri = "host:/";
        req.payload = {1};
        put16(req.payload, uri.size());
        req.payload.insert(req.payload.end(), uri.begin(), uri.end());
        put16(req.payload, 0);        // page
        req.payload.push_back(8);     // page size
        put16(req.payload, 400);
        req.payload.push_back(0x01);  // sorted
        req.payload.push_back(0);
        const IOResponse resp = device.handle(req);
        REQUIRE(resp.status == StatusCode::Ok);
        return static_cast<int>(resp.payload[4]);
    };
    CHECK(total() == 1);
    copy_all(device, "host:/a", "host:/b", 0);
    CHECK(total() == 2);
}
