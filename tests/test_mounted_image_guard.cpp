#include "doctest.h"

// A disk image that is mounted is not removed, renamed or replaced under its slot.
#include "fake_fs.h"

#include "fujinet/disk/disk_service.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/io/core/io_message.h"
#include "fujinet/io/devices/disk_commands.h"
#include "fujinet/io/devices/disk_device.h"
#include "fujinet/io/devices/file_commands.h"
#include "fujinet/io/devices/file_device.h"

#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using fujinet::disk::DiskError;
using fujinet::disk::ImageType;
using fujinet::disk::MountOptions;
using fujinet::fs::StorageManager;
using fujinet::io::DiskDevice;
using fujinet::io::FileDevice;
using fujinet::io::IORequest;
using fujinet::io::IOResponse;
using fujinet::io::StatusCode;
using fujinet::io::protocol::DiskCommand;
using fujinet::io::protocol::FileCommand;
using fujinet::tests::MemoryFileSystem;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint8_t kOverwrite = 0x01;
constexpr std::uint8_t kAbort = 0x02;

void put_text(Bytes& out, std::string_view text)
{
    out.push_back(static_cast<std::uint8_t>(text.size() & 0xFF));
    out.push_back(static_cast<std::uint8_t>(text.size() >> 8));
    out.insert(out.end(), text.begin(), text.end());
}

struct Rig {
    StorageManager storage;
    MemoryFileSystem* sd{nullptr};
    DiskDevice disks{storage};
    FileDevice files{storage};
    const Bytes image = Bytes(256 * 16, 0x11);
    const Bytes other = Bytes(256 * 16, 0x22);

    Rig()
    {
        auto fs = std::make_unique<MemoryFileSystem>("sd0");
        sd = fs.get();
        REQUIRE(storage.registerFileSystem(std::move(fs)));
        REQUIRE(sd->createDirectory("/games"));
        REQUIRE(sd->create_file("/games/a.img", image));
        REQUIRE(sd->create_file("/games/a.img2", other));
        REQUIRE(sd->create_file("/b.img", other));
    }

    DiskError mount(std::size_t slot, const char* path = "/games/a.img")
    {
        MountOptions opts{};
        opts.typeOverride = ImageType::Raw;
        opts.sectorSizeHint = 256;
        return disks.disk_service().mount(slot, "sd0", path, opts).error;
    }

    IOResponse send(FileCommand command, Bytes payload)
    {
        IORequest req{};
        req.command = static_cast<std::uint16_t>(command);
        req.payload = std::move(payload);
        return files.handle(req);
    }
    StatusCode remove(std::string_view uri, bool directory = false)
    {
        Bytes p{1};
        put_text(p, uri);
        p.push_back(directory ? 1 : 0);
        return send(FileCommand::DeletePath, p).status;
    }
    StatusCode rename(std::string_view from, std::string_view to)
    {
        Bytes p{1};
        put_text(p, from);
        put_text(p, to);
        return send(FileCommand::RenamePath, p).status;
    }
    IOResponse copy(std::string_view from, std::string_view to, std::uint8_t flags,
                    std::uint16_t offset = 0, std::uint16_t max = 0)
    {
        Bytes p{1};
        put_text(p, from);
        put_text(p, to);
        p.insert(p.end(), {static_cast<std::uint8_t>(offset & 0xFF), static_cast<std::uint8_t>(offset >> 8), 0, 0,
                           static_cast<std::uint8_t>(max & 0xFF), static_cast<std::uint8_t>(max >> 8), flags});
        return send(FileCommand::CopyFile, p);
    }
};

} // namespace

TEST_CASE("Mounted image: delete and rename are refused until it is unmounted")
{
    Rig rig;
    REQUIRE(rig.mount(0) == DiskError::None);

    CHECK(rig.remove("sd0:/games/a.img") == StatusCode::DeviceBusy);
    CHECK(rig.rename("sd0:/games/a.img", "sd0:/c.img") == StatusCode::DeviceBusy);
    CHECK(rig.rename("sd0:/games/a.img", "sd0:/games/A.IMG") != StatusCode::Ok);
    CHECK(rig.remove("sd0:/games/", true) == StatusCode::DeviceBusy);
    CHECK(rig.rename("sd0:/games", "sd0:/old") == StatusCode::DeviceBusy);
    CHECK(rig.sd->file_bytes("/games/a.img") == rig.image);

    // Its neighbours are not in use, one whose name starts the same included.
    CHECK(rig.remove("sd0:/games/a.img2") == StatusCode::Ok);
    CHECK(rig.rename("sd0:/b.img", "sd0:/games/b.img") == StatusCode::Ok);

    REQUIRE(rig.disks.disk_service().unmount(0).ok());
    CHECK(rig.rename("sd0:/games/a.img", "sd0:/c.img") == StatusCode::Ok);
    CHECK(rig.remove("sd0:/c.img") == StatusCode::Ok);
}

TEST_CASE("Mounted image: found whatever the case, the filesystem and the number of slots")
{
    Rig rig;
    auto flash = std::make_unique<MemoryFileSystem>("flash");
    REQUIRE(flash->createDirectory("/games"));
    REQUIRE(flash->create_file("/games/a.img", rig.image));
    REQUIRE(rig.storage.registerFileSystem(std::move(flash)));

    // FAT opens the same file by either name; here they are two.
    REQUIRE(rig.sd->create_file("/games/A.IMG", rig.image));
    REQUIRE(rig.mount(0, "/games/A.IMG") == DiskError::None);
    REQUIRE(rig.mount(1, "/games/A.IMG") == DiskError::None);
    CHECK(rig.remove("sd0:/games/a.img") == StatusCode::DeviceBusy);
    CHECK(rig.remove("flash:/games/a.img") == StatusCode::Ok);

    REQUIRE(rig.disks.disk_service().unmount(0).ok());
    CHECK(rig.remove("sd0:/games/a.img") == StatusCode::DeviceBusy);
    REQUIRE(rig.mount(1, "/b.img") == DiskError::None); // replaced, not unmounted
    CHECK(rig.remove("sd0:/games/a.img") == StatusCode::Ok);
    CHECK(rig.remove("sd0:/b.img") == StatusCode::DeviceBusy);
}

TEST_CASE("Mounted image: WriteFile neither empties nor patches it until it is unmounted")
{
    Rig rig;
    auto write = [&](std::string_view uri, std::uint8_t offset, Bytes data) {
        Bytes p{1};
        put_text(p, uri);
        p.insert(p.end(), {offset, 0, 0, 0, static_cast<std::uint8_t>(data.size()), 0});
        p.insert(p.end(), data.begin(), data.end());
        return rig.send(FileCommand::WriteFile, p).status;
    };
    REQUIRE(rig.mount(0) == DiskError::None);
    CHECK(write("sd0:/games/a.img", 0, {}) == StatusCode::DeviceBusy); // how a client empties a file
    CHECK(write("sd0:/games/A.IMG", 0, {1}) == StatusCode::DeviceBusy);
    CHECK(write("sd0:/games/a.img", 16, {1, 2}) == StatusCode::DeviceBusy);
    CHECK(rig.sd->file_bytes("/games/a.img") == rig.image);
    CHECK(write("sd0:/b.img", 16, {1, 2}) == StatusCode::Ok); // another file

    REQUIRE(rig.disks.disk_service().unmount(0).ok());
    CHECK(write("sd0:/games/a.img", 16, {1, 2}) == StatusCode::Ok);
    CHECK(rig.sd->file_bytes("/games/a.img")[16] == 1);
    CHECK(write("sd0:/games/a.img", 0, {}) == StatusCode::Ok);
    CHECK(rig.sd->file_bytes("/games/a.img").empty());
}

TEST_CASE("Mounted image: a copy may read it but not replace it")
{
    Rig rig;
    REQUIRE(rig.mount(0) == DiskError::None);
    CHECK(rig.copy("sd0:/games/a.img", "sd0:/copy.img", 0).status == StatusCode::Ok);
    CHECK(rig.sd->file_bytes("/copy.img") == rig.image);

    const IOResponse exists = rig.copy("sd0:/b.img", "sd0:/games/a.img", 0);
    CHECK(exists.status == StatusCode::Ok);
    CHECK(exists.payload[1] == fujinet::io::protocol::copy_file::kResponseFlagExists);
    CHECK(rig.copy("sd0:/b.img", "sd0:/games/a.img", kOverwrite).status == StatusCode::DeviceBusy);
    CHECK(rig.sd->file_bytes("/games/a.img") == rig.image);
}

TEST_CASE("Mounted image: a copy whose destination gets mounted part way leaves it alone")
{
    for (const std::uint8_t flags : {std::uint8_t{0}, kAbort}) {
        CAPTURE(flags);
        Rig rig;
        REQUIRE(rig.copy("sd0:/b.img", "sd0:/new.img", 0, 0, 512).status == StatusCode::Ok);
        REQUIRE(rig.sd->file_bytes("/new.img").size() == 512);
        REQUIRE(rig.mount(0, "/new.img") == DiskError::None);
        CHECK(rig.copy("sd0:/b.img", "sd0:/new.img", flags, 512, 512).status == StatusCode::DeviceBusy);
        REQUIRE(rig.sd->exists("/new.img"));
        CHECK(rig.sd->file_bytes("/new.img").size() == 512);
    }
}

TEST_CASE("Mounted image: Create does not overwrite it, nor Reinitialize one another slot has")
{
    Rig rig;
    REQUIRE(rig.mount(0) == DiskError::None);

    IORequest req{};
    req.command = static_cast<std::uint16_t>(DiskCommand::Create);
    req.payload = {1, kOverwrite, static_cast<std::uint8_t>(ImageType::Raw), 0, 1, 4, 0, 0, 0};
    put_text(req.payload, "sd0:/games/a.img");
    const IOResponse resp = rig.disks.handle(req);
    CHECK(resp.status == StatusCode::DeviceBusy);
    CHECK(resp.payload == Bytes{1, 16}); // version, DiskError::InUse
    CHECK(rig.sd->file_bytes("/games/a.img") == rig.image);

    auto& service = rig.disks.disk_service();
    REQUIRE(rig.mount(1) == DiskError::None);
    CHECK(service.reinitialize(0, 256, 4).error == DiskError::InUse);
    CHECK(service.info(0).inserted);
    CHECK(rig.sd->file_bytes("/games/a.img") == rig.image);

    REQUIRE(service.unmount(1).ok());
    CHECK(service.reinitialize(0, 256, 4).ok());
    CHECK(rig.sd->file_bytes("/games/a.img").size() == 256 * 4);
    CHECK(rig.remove("sd0:/games/a.img") == StatusCode::DeviceBusy); // mounted again
}
