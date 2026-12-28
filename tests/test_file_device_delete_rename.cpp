#include "doctest.h"

// FileDevice DeletePath and RenamePath, over a real directory: what remove() and rename()
// do with directories and existing files differs between systems.
#include "fujinet/fs/fs_stdio.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/fs/tnfs_filesystem.h"
#include "fujinet/io/core/io_message.h"
#include "fujinet/io/devices/file_commands.h"
#include "fujinet/io/devices/file_device.h"
#include "fake_fs.h"
#include "fake_tnfs_server.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {

namespace stdfs = std::filesystem;
using fujinet::fs::FileSystemKind;
using fujinet::fs::StorageManager;
using fujinet::io::FileDevice;
using fujinet::io::IORequest;
using fujinet::io::IOResponse;
using fujinet::io::StatusCode;
using fujinet::io::protocol::FileCommand;
using fujinet::tests::FakeTnfsServer;
using fujinet::tests::MemoryFileSystem;
using Bytes = std::vector<std::uint8_t>;

void put_text(Bytes& out, std::string_view text)
{
    out.push_back(static_cast<std::uint8_t>(text.size() & 0xFF));
    out.push_back(static_cast<std::uint8_t>(text.size() >> 8));
    out.insert(out.end(), text.begin(), text.end());
}

Bytes delete_request(std::string_view uri, bool directory)
{
    Bytes p{1};
    put_text(p, uri);
    p.push_back(directory ? 1 : 0);
    return p;
}

Bytes rename_request(std::string_view from, std::string_view to)
{
    Bytes p{1};
    put_text(p, from);
    put_text(p, to);
    return p;
}

struct Rig {
    stdfs::path root = stdfs::temp_directory_path() / ("fn-delete-rename-" + std::to_string(::getpid()));
    std::shared_ptr<FakeTnfsServer> server = std::make_shared<FakeTnfsServer>(true);
    StorageManager storage;
    FileDevice device{storage};

    Rig()
    {
        stdfs::remove_all(root);
        stdfs::create_directories(root / "dir");
        put("a", "one");
        put("b", "two");
        put("dir/c", "three");
        REQUIRE(storage.registerFileSystem(
            fujinet::fs::create_stdio_filesystem(root.string(), "host", FileSystemKind::HostPosix)));
        REQUIRE(storage.registerFileSystem(std::make_unique<MemoryFileSystem>("sd0")));
        REQUIRE(storage.registerFileSystem(fujinet::fs::make_tnfs_filesystem(server)));
    }
    ~Rig() { stdfs::remove_all(root); }

    void put(const std::string& name, const std::string& text) { std::ofstream(root / name) << text; }
    std::string text(const std::string& name)
    {
        std::ifstream in(root / name);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    bool has(const std::string& name) { return stdfs::exists(root / name); }

    IOResponse send(FileCommand command, Bytes payload)
    {
        IORequest req{};
        req.command = static_cast<std::uint16_t>(command);
        req.payload = std::move(payload);
        IOResponse resp = device.handle(req);
        if (resp.status == StatusCode::Ok && command != FileCommand::ListPages) {
            REQUIRE(resp.payload.size() == 4);
        }
        return resp;
    }
    StatusCode remove(std::string_view uri, bool directory = false)
    {
        return send(FileCommand::DeletePath, delete_request(uri, directory)).status;
    }
    IOResponse rename(std::string_view from, std::string_view to)
    {
        return send(FileCommand::RenamePath, rename_request(from, to));
    }
    int listed(const std::string& uri)
    {
        Bytes p{1};
        put_text(p, uri);
        p.insert(p.end(), {0, 0, 8, 0x90, 0x01, 0x01, 0});
        const IOResponse resp = send(FileCommand::ListPages, p);
        REQUIRE(resp.status == StatusCode::Ok);
        return resp.payload[4];
    }
};

} // namespace

TEST_CASE("DeletePath: removes a file, and a directory only when told it is one and it is empty")
{
    Rig rig;
    CHECK(rig.remove("host:/a") == StatusCode::Ok);
    CHECK_FALSE(rig.has("a"));
    CHECK(rig.remove("host:/a") == StatusCode::IOError);

    CHECK(rig.remove("host:/b", true) == StatusCode::InvalidRequest);
    CHECK(rig.has("b"));
    CHECK(rig.remove("host:/dir", true) == StatusCode::IOError); // not empty
    CHECK(rig.remove("host:/dir/c") == StatusCode::Ok);
    CHECK(rig.remove("host:/dir") == StatusCode::InvalidRequest); // empty, but a directory
    CHECK(rig.has("dir"));
    CHECK(rig.remove("host:/dir/", true) == StatusCode::Ok);
    CHECK_FALSE(rig.has("dir"));
}

TEST_CASE("DeletePath: never a root, nor an unknown filesystem")
{
    Rig rig;
    CHECK(rig.remove("sd0:/", true) == StatusCode::InvalidRequest);
    CHECK(rig.remove("host:/", true) == StatusCode::InvalidRequest);
    CHECK(rig.remove("host:/dir/..", true) == StatusCode::InvalidRequest);
    CHECK(rig.remove("tnfs://server/", true) == StatusCode::InvalidRequest);
    CHECK(rig.remove("nosuch:/a") == StatusCode::DeviceNotFound);
}

TEST_CASE("DeletePath: a TNFS file held open from a read is closed first")
{
    Rig rig;
    rig.server->files["/g"] = Bytes(2000, 7);
    IORequest read{};
    read.command = static_cast<std::uint16_t>(FileCommand::ReadFile);
    read.payload = {1};
    put_text(read.payload, "tnfs://server/g");
    read.payload.insert(read.payload.end(), {0, 0, 0, 0, 0, 2});
    REQUIRE(rig.device.handle(read).status == StatusCode::Ok);
    REQUIRE(rig.server->open_handles() > 0);
    CHECK(rig.remove("tnfs://server/g") == StatusCode::Ok);
    CHECK(rig.server->open_handles() == 0);
    CHECK(rig.server->files.empty());
}

TEST_CASE("RenamePath: files and directories, in place and to another directory")
{
    Rig rig;
    CHECK(rig.rename("host:/a", "host:/new").payload[1] == 0);
    CHECK(rig.text("new") == "one");
    CHECK_FALSE(rig.has("a"));
    CHECK(rig.rename("host:/new", "host:/dir/moved").status == StatusCode::Ok);
    CHECK(rig.text("dir/moved") == "one");
    CHECK(rig.rename("host:/dir/", "host:/other").status == StatusCode::Ok);
    CHECK(rig.text("other/c") == "three");
    CHECK(rig.rename("host:/other", "host:/other/inside").status == StatusCode::IOError);
    CHECK(rig.rename("host:/gone", "host:/x").status == StatusCode::IOError);
}

TEST_CASE("RenamePath: an existing destination is reported and left alone")
{
    Rig rig;
    for (const char* to : {"host:/b", "host:/dir", "host:/a"}) {
        CAPTURE(to);
        const IOResponse resp = rig.rename("host:/a", to);
        CHECK(resp.status == StatusCode::Ok);
        CHECK(resp.payload[1] == 1);
    }
    CHECK(rig.text("a") == "one");
    CHECK(rig.text("b") == "two");
}

TEST_CASE("RenamePath: a change of case only")
{
    Rig rig;
    CHECK(rig.rename("host:/a", "host:/A").payload[1] == 0);
    CHECK(rig.text("A") == "one");
    if (rig.has("a")) return; // this disk ignores case: the two cannot both be there
    rig.put("a", "other");
    CHECK(rig.rename("host:/a", "host:/A").payload[1] == 1);
    CHECK(rig.text("A") == "one");
}

TEST_CASE("RenamePath: within one filesystem, never a root")
{
    Rig rig;
    CHECK(rig.rename("host:/a", "sd0:/a").status == StatusCode::InvalidRequest);
    CHECK(rig.rename("host:/", "host:/x").status == StatusCode::InvalidRequest);
    CHECK(rig.rename("host:/a", "host:/").status == StatusCode::InvalidRequest);
    CHECK(rig.rename("host:/a", "nosuch:/a").status == StatusCode::DeviceNotFound);
    CHECK(rig.text("a") == "one");
}

TEST_CASE("DeletePath, RenamePath: the next listing shows the change")
{
    Rig rig;
    CHECK(rig.listed("host:/") == 3);
    CHECK(rig.remove("host:/a") == StatusCode::Ok);
    CHECK(rig.listed("host:/") == 2);
    CHECK(rig.rename("host:/b", "host:/dir/b").status == StatusCode::Ok);
    CHECK(rig.listed("host:/") == 1);
}

TEST_CASE("DeletePath, RenamePath: malformed requests are refused, extra trailing bytes ignored")
{
    Rig rig;
    const Bytes del = delete_request("host:/a", false);
    const Bytes ren = rename_request("host:/a", "host:/n");
    for (std::size_t n = 0; n < del.size(); ++n) {
        CAPTURE(n);
        CHECK(rig.send(FileCommand::DeletePath, Bytes(del.begin(), del.begin() + static_cast<std::ptrdiff_t>(n)))
                  .status == StatusCode::InvalidRequest);
    }
    for (std::size_t n = 0; n < ren.size(); ++n) {
        CAPTURE(n);
        CHECK(rig.send(FileCommand::RenamePath, Bytes(ren.begin(), ren.begin() + static_cast<std::ptrdiff_t>(n)))
                  .status == StatusCode::InvalidRequest);
    }
    CHECK(rig.text("a") == "one");
    Bytes longer = ren;
    longer.push_back(0x55);
    CHECK(rig.send(FileCommand::RenamePath, longer).status == StatusCode::Ok);
}
