#include "fujinet/io/msdos_bootstrap_setup.h"

#include "fujinet/core/logging.h"
#include "fujinet/io/core/baud_control.h"

#include <cctype>
#include <utility>

namespace fujinet::io {

static constexpr const char* TAG = "msdosboot";

MsdosBootstrapOptions msdos_bootstrap_options(const config::MsdosBootstrapConfig& cfg)
{
    MsdosBootstrapOptions o;
    o.dir = cfg.dir;
    if (cfg.batchBaud > 0) o.batchBaud = static_cast<std::uint32_t>(cfg.batchBaud);
    if (cfg.loadBaud > 0) o.loadBaud = static_cast<std::uint32_t>(cfg.loadBaud);
    if (cfg.charDelayMs >= 0) o.charDelay = std::chrono::milliseconds(cfg.charDelayMs);
    if (cfg.preambleSeconds >= 0) o.preamble = std::chrono::seconds(cfg.preambleSeconds);
    if (cfg.idleSeconds > 0) o.idleTimeout = std::chrono::seconds(cfg.idleSeconds);
    return o;
}

bool msdos_bootstrap_name_ok(const std::string& name)
{
    if (name.empty() || name.size() > 12 || name == "." || name == "..") {
        return false;
    }
    std::size_t dots = 0;
    for (char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= ' ' || u >= 0x7F || c == '/' || c == '\\' || c == ':') {
            return false;
        }
        if (c == '.') ++dots;
    }
    return dots <= 1;
}

namespace {

std::optional<std::vector<std::uint8_t>> read_whole(fs::StorageManager& storage, const std::string& uri)
{
    auto [fs, path] = storage.resolveUri(uri);
    if (!fs || path.empty()) return std::nullopt;
    auto file = fs->open(path, "rb");
    if (!file) return std::nullopt;
    std::vector<std::uint8_t> bytes;
    std::uint8_t buf[512];
    for (;;) {
        const std::size_t n = file->read(buf, sizeof buf);
        if (n == 0) break;
        bytes.insert(bytes.end(), buf, buf + n);
    }
    return bytes;
}

} // namespace

std::optional<std::vector<std::uint8_t>> load_msdos_bootstrap_file(fs::StorageManager& storage,
                                                                   const std::string& dirUri,
                                                                   const std::string& name)
{
    if (!msdos_bootstrap_name_ok(name)) return std::nullopt;
    std::string upper = name, lower = name;
    for (auto& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string dir = dirUri;
    while (!dir.empty() && dir.back() == '/') dir.pop_back();
    for (const std::string* n : {&name, static_cast<const std::string*>(&upper), static_cast<const std::string*>(&lower)}) {
        if (auto data = read_whole(storage, dir + "/" + *n)) return data;
    }
    return std::nullopt;
}

std::unique_ptr<MsdosBootstrapSender> make_msdos_bootstrap_sender(Channel& inner,
                                                                  const config::MsdosBootstrapConfig& config,
                                                                  fs::StorageManager& storage,
                                                                  MsdosBootstrapSender::Clock now)
{
    if (inner.packet_io() != nullptr) {
        return nullptr;
    }
    auto* baud = dynamic_cast<BaudControl*>(&inner);
    if (baud == nullptr) {
        FN_LOGI(TAG, "MS-DOS bootstrap available; the line's rate is fixed, so rates are not changed");
    }
    MsdosBootstrapSender::FileLoader load = [&storage](const std::string& dir, const std::string& name) {
        return load_msdos_bootstrap_file(storage, dir, name);
    };
    return std::make_unique<MsdosBootstrapSender>(inner, baud, msdos_bootstrap_options(config), std::move(load),
                                                  std::move(now));
}

std::string toggle_msdos_bootstrap(MsdosBootstrapSender& sender, const std::string& batchName)
{
    if (sender.status().state != MsdosBootstrapSender::State::Idle) {
        sender.cancel();
        return "cancelled; FujiBus has the line";
    }
    const std::string dir = sender.options().dir;
    if (!sender.read_file(kMsdosDriverFile)) {
        return "not started: no " + std::string(kMsdosDriverFile) + " in " + dir;
    }
    auto batch = sender.read_file(batchName);
    if (!batch || batch->empty()) {
        return "not started: no batch file " + batchName + " in " + dir;
    }
    std::string error;
    if (!sender.start(std::move(*batch), {kMsdosDriverFile}, error)) {
        return "not started: " + error;
    }
    return "started: type COPY COM1 BOOTSTRP.BAT on the PC";
}

std::string msdos_bootstrap_inactive_reason(bool trs80LoaderOwnsLine, bool cradleOwnsLine, bool running)
{
    if (running) return {};
    if (trs80LoaderOwnsLine) {
        return "the TRS-80 loader has the serial line (trs80.set enabled false, trs80.save, restart)";
    }
    if (cradleOwnsLine) {
        return "the Palm cradle has the serial line (hotsync.set cradle 0, hotsync.save, restart)";
    }
    return "the FujiBus line is a packet link, not a serial line";
}

config::BootConfig msdos_effective_boot_config(const config::BootConfig& boot, bool msdosMode,
                                               fs::StorageManager& storage)
{
    if (!msdosMode || boot.mode != config::BootMode::Config || boot.configUri != config::BootConfig{}.configUri) {
        return boot;
    }
    const auto exists = [&storage](const std::string& uri) {
        auto [fs, path] = storage.resolveUri(uri);
        return fs && !path.empty() && fs->exists(path);
    };
    // A disk someone put at the generic path (the POSIX host folder, an SD card) still wins. Every serial build has
    // the bootstrap, so without the MS-DOS disk in flash this is not a PC's FujiNet: leave its boot settings alone.
    if (exists(boot.configUri) || !exists(kMsdosBootDiskUri)) {
        return boot;
    }
    config::BootConfig out = boot;
    out.configUri = kMsdosBootDiskUri;
    FN_LOGI(TAG, "MS-DOS mode: boot disk %s (boot.config_uri is the default and names no file)", kMsdosBootDiskUri);
    return out;
}

} // namespace fujinet::io
