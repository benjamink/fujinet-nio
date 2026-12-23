#include "doctest.h"

#include "fake_fs.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/config/fuji_config_yaml_store_fs.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/io/core/packet_link.h"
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

TEST_CASE("trs80 loader config: a packet link gets no sender")
{
    fs::StorageManager storage;
    auto flash = std::make_unique<tests::MemoryFileSystem>("flash", fs::FileSystemKind::LocalFlash);
    put(*flash, "boot/trs80/nioboot.cmd", "x");
    storage.registerFileSystem(std::move(flash));
    io::PacketLinkChannel link(std::make_unique<QuietLine>());
    config::Trs80LoaderConfig cfg;
    cfg.enabled = true;
    cfg.path = "flash:/boot/trs80/nioboot.cmd";
    CHECK(io::make_trs80_loader_sender(link, cfg, storage, [] { return std::chrono::steady_clock::time_point{}; }) == nullptr);
    CHECK(io::trs80_loader_inactive_reason(cfg, &link, false, false) ==
          "the FujiBus line is a packet link, not a serial line");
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

#include "fujinet/diag/diagnostic_provider.h"
#include "fujinet/io/devices/fuji_device.h"

namespace {

class SavingStore : public config::FujiConfigStore {
public:
    config::FujiConfig load() override { return saved; }
    void save(const config::FujiConfig& cfg) override
    {
        saved = cfg;
        ++saves;
    }
    config::FujiConfig saved;
    int saves = 0;
};

diag::DiagResult trs80_cmd(diag::IDiagnosticProvider& p, std::vector<std::string> words)
{
    diag::DiagArgsView args;
    for (const auto& w : words) args.argv.emplace_back(w);
    return p.execute(args);
}

} // namespace

TEST_CASE("trs80 loader config: trs80.get/set/save on the console")
{
    CHECK_FALSE(diag::create_trs80_loader_diagnostic_provider(nullptr));

    auto store = std::make_unique<SavingStore>();
    auto* storePtr = store.get();
    io::FujiDevice fuji(nullptr, std::move(store));
    fuji.config_mut().trs80Loader.enabled = true;
    fuji.config_mut().trs80Loader.path = "flash:/boot/trs80/nioboot.cmd";
    auto p = diag::create_trs80_loader_diagnostic_provider(&fuji);
    REQUIRE(p);

    std::vector<diag::DiagCommandSpec> specs;
    p->list_commands(specs);
    CHECK(specs.size() == 4);

    auto res = trs80_cmd(*p, {"trs80.get"});
    CHECK(res.text == "enabled: true\r\npath: flash:/boot/trs80/nioboot.cmd\r\nprobe_interval_ms: 100\r\n"
                      "idle_seconds: 10\r\n");

    CHECK(trs80_cmd(*p, {"trs80.set", "enabled"}).status == diag::DiagStatus::InvalidArgs);
    CHECK(trs80_cmd(*p, {"trs80.set", "enabled", "maybe"}).status == diag::DiagStatus::InvalidArgs);
    CHECK(trs80_cmd(*p, {"trs80.set", "idle_seconds", "0"}).status == diag::DiagStatus::InvalidArgs);
    CHECK(trs80_cmd(*p, {"trs80.set", "nope", "1"}).status == diag::DiagStatus::InvalidArgs);

    CHECK(trs80_cmd(*p, {"trs80.set", "enabled", "off"}).status == diag::DiagStatus::Ok);
    CHECK(trs80_cmd(*p, {"trs80.set", "idle_seconds", "30"}).status == diag::DiagStatus::Ok);
    CHECK(trs80_cmd(*p, {"trs80.set", "probe_interval_ms", "250"}).status == diag::DiagStatus::Ok);
    CHECK(trs80_cmd(*p, {"trs80.set", "path", "sd0:/x.cmd"}).status == diag::DiagStatus::Ok);
    CHECK_FALSE(fuji.config().trs80Loader.enabled);
    CHECK(storePtr->saves == 0);

    CHECK(trs80_cmd(*p, {"trs80.save"}).status == diag::DiagStatus::Ok);
    CHECK(storePtr->saves == 1);
    CHECK_FALSE(storePtr->saved.trs80Loader.enabled);
    CHECK(storePtr->saved.trs80Loader.idleSeconds == 30);
    CHECK(storePtr->saved.trs80Loader.probeIntervalMs == 250);
    CHECK(storePtr->saved.trs80Loader.path == "sd0:/x.cmd");

    io::FujiDevice noStore(nullptr, nullptr);
    auto p2 = diag::create_trs80_loader_diagnostic_provider(&noStore);
    CHECK(trs80_cmd(*p2, {"trs80.save"}).status == diag::DiagStatus::NotReady);
}

TEST_CASE("trs80 loader config: trs80.status shows whether the sender runs, and why not")
{
    io::FujiDevice fuji(nullptr, nullptr);
    fuji.config_mut().trs80Loader.enabled = true;
    fuji.config_mut().trs80Loader.path = "flash:/boot/trs80/nioboot.cmd";

    QuietLine line;
    io::Trs80LoaderOptions opts;
    opts.module = {1, 2, 3};
    io::Trs80LoaderSender sender(line, opts, [] { return std::chrono::steady_clock::time_point{}; });
    auto running = diag::create_trs80_loader_diagnostic_provider(&fuji, &sender);
    auto res = trs80_cmd(*running, {"trs80.status"});
    CHECK(res.status == diag::DiagStatus::Ok);
    CHECK(res.text == "enabled: yes\r\nstate: idle\r\nmodule: flash:/boot/trs80/nioboot.cmd (3 bytes)\r\n");

    // Switched off in the settings: the sender runs until the restart.
    trs80_cmd(*running, {"trs80.set", "enabled", "false"});
    res = trs80_cmd(*running, {"trs80.status"});
    CHECK(res.text.find("enabled: yes\r\n") == 0);
    CHECK(res.text.find("after restart: trs80_loader.enabled is now false\r\n") != std::string::npos);

    io::FujiDevice off(nullptr, nullptr);
    const std::string why = io::trs80_loader_inactive_reason(off.config().trs80Loader, &line, false, false);
    CHECK(why == "trs80_loader.enabled is false");
    auto idle = diag::create_trs80_loader_diagnostic_provider(&off, nullptr, why);
    CHECK(trs80_cmd(*idle, {"trs80.status"}).text == "enabled: no\r\nreason: trs80_loader.enabled is false\r\n");
}

TEST_CASE("trs80 loader config: why the sender is not running")
{
    QuietLine line;
    config::Trs80LoaderConfig cfg;
    cfg.enabled = true;
    cfg.path = "flash:/x.cmd";
    CHECK(io::trs80_loader_inactive_reason(cfg, &line, false, true).empty());
    CHECK(io::trs80_loader_inactive_reason(cfg, nullptr, false, false) == "this build has no FujiBus serial line");
    CHECK(io::trs80_loader_inactive_reason(cfg, &line, true, false).find("Palm cradle") != std::string::npos);
    CHECK(io::trs80_loader_inactive_reason(cfg, &line, false, false) == "cannot read the load module flash:/x.cmd");
    cfg.enabled = false;
    CHECK(io::trs80_loader_inactive_reason(cfg, &line, true, false) == "trs80_loader.enabled is false");
}
