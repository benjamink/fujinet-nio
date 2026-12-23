#include "doctest.h"

#include "fake_fs.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/config/fuji_config_yaml_store_fs.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/io/trs80_loader_setup.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using namespace fujinet;
using namespace std::chrono_literals;

namespace {

void put(tests::MemoryFileSystem& fs, const std::string& path, const std::string& content)
{
    for (std::size_t i = 1; i < path.size(); ++i)
        if (path[i] == '/') fs.createDirectory(path.substr(0, i));
    fs.create_file(path, std::vector<std::uint8_t>(content.begin(), content.end()));
}

class QuietLine : public io::Channel {
public:
    bool available() override { return false; }
    std::size_t read(std::uint8_t*, std::size_t) override { return 0; }
    void write(const std::uint8_t* b, std::size_t n) override { written.insert(written.end(), b, b + n); }
    std::vector<std::uint8_t> written;
};

} // namespace

TEST_CASE("trs80 loader config: trs80_loader_defaults_off")
{
    config::FujiConfig cfg;
    CHECK_FALSE(cfg.trs80Loader.enabled);
    CHECK(cfg.trs80Loader.path.empty());
    CHECK(cfg.trs80Loader.probeIntervalMs == 100);
    CHECK(cfg.trs80Loader.idleSeconds == 10);
}

TEST_CASE("trs80 loader config: trs80_loader_yaml_round_trip")
{
    tests::MemoryFileSystem fs("flash", fs::FileSystemKind::LocalFlash);
    put(fs, "fujinet.yaml",
        "trs80_loader:\n"
        "  enabled: true\n"
        "  path: flash:/boot/trs80/nioboot.cmd\n"
        "  probe_interval_ms: 250\n"
        "  idle_seconds: 7\n");

    config::YamlFujiConfigStoreFs store(&fs, nullptr, "fujinet.yaml", config::FujiConfig{});
    auto cfg = store.load();
    CHECK(cfg.trs80Loader.enabled);
    CHECK(cfg.trs80Loader.path == "flash:/boot/trs80/nioboot.cmd");
    CHECK(cfg.trs80Loader.probeIntervalMs == 250);
    CHECK(cfg.trs80Loader.idleSeconds == 7);

    store.save(cfg);
    config::YamlFujiConfigStoreFs again(&fs, nullptr, "fujinet.yaml", config::FujiConfig{});
    auto back = again.load();
    CHECK(back.trs80Loader.enabled);
    CHECK(back.trs80Loader.path == cfg.trs80Loader.path);
    CHECK(back.trs80Loader.probeIntervalMs == 250);
    CHECK(back.trs80Loader.idleSeconds == 7);
}

TEST_CASE("trs80 loader config: loads_module_bytes_from_storage")
{
    fs::StorageManager storage;
    auto flash = std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash);
    put(*flash, "boot/trs80/nioboot.cmd", std::string("\x01\x02\xAA\xBB", 4));
    storage.registerFileSystem(std::move(flash));

    auto bytes = io::load_loader_module(storage, "flash:/boot/trs80/nioboot.cmd");
    REQUIRE(bytes.has_value());
    CHECK(*bytes == std::vector<std::uint8_t>{0x01, 0x02, 0xAA, 0xBB});
}

TEST_CASE("trs80 loader config: missing_loader_file_disables_sender_without_error")
{
    fs::StorageManager storage;
    storage.registerFileSystem(std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash));
    CHECK_FALSE(io::load_loader_module(storage, "flash:/boot/trs80/nioboot.cmd").has_value());

    QuietLine line;
    config::Trs80LoaderConfig cfg;
    cfg.enabled = true;
    cfg.path = "flash:/boot/trs80/nioboot.cmd";
    auto sender = io::make_trs80_loader_sender(line, cfg, storage, [] { return std::chrono::steady_clock::time_point{}; });
    CHECK(sender == nullptr);
}

TEST_CASE("trs80 loader config: disabled_config_makes_no_sender")
{
    fs::StorageManager storage;
    auto flash = std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash);
    put(*flash, "boot/trs80/nioboot.cmd", "x");
    storage.registerFileSystem(std::move(flash));
    QuietLine line;
    config::Trs80LoaderConfig cfg;  // enabled=false by default
    cfg.path = "flash:/boot/trs80/nioboot.cmd";
    CHECK(io::make_trs80_loader_sender(line, cfg, storage, [] { return std::chrono::steady_clock::time_point{}; }) == nullptr);
}

TEST_CASE("trs80 loader config: enabled_config_builds_sender_with_configured_idle_time")
{
    fs::StorageManager storage;
    auto flash = std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash);
    put(*flash, "boot/trs80/nioboot.cmd", "x");
    storage.registerFileSystem(std::move(flash));
    QuietLine line;
    config::Trs80LoaderConfig cfg;
    cfg.enabled = true;
    cfg.path = "flash:/boot/trs80/nioboot.cmd";
    cfg.idleSeconds = 2;
    std::chrono::steady_clock::time_point now{};
    auto sender = io::make_trs80_loader_sender(line, cfg, storage, [&] { return now; });
    REQUIRE(sender != nullptr);
    now += 1900ms; sender->poll();
    CHECK(sender->state() == io::Trs80LoaderSender::State::Idle);
    now += 200ms; sender->poll();
    CHECK(sender->state() == io::Trs80LoaderSender::State::Probing);
}
