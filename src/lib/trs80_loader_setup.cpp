#include "fujinet/io/trs80_loader_setup.h"

#include "fujinet/core/logging.h"

namespace fujinet::io {

using fujinet::log::Level;
static constexpr const char* TAG = "trs80loader";

std::optional<std::vector<std::uint8_t>> load_loader_module(fs::StorageManager& storage, const std::string& uri)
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
    if (bytes.empty()) return std::nullopt;
    return bytes;
}

std::unique_ptr<Trs80LoaderSender> make_trs80_loader_sender(Channel& inner,
                                                            const config::Trs80LoaderConfig& cfg,
                                                            fs::StorageManager& storage,
                                                            Trs80LoaderSender::Clock now,
                                                            std::function<void(std::chrono::microseconds)> sleep)
{
    if (!cfg.enabled) return nullptr;
    if (inner.packet_io() != nullptr) {
        FN_LOGW(TAG, "trs80_loader ignored: the FujiBus line is a packet link, not a serial line");
        return nullptr;
    }
    auto module = load_loader_module(storage, cfg.path);
    if (!module) {
        FN_LOGE(TAG, "TRS-80 loader sender disabled: cannot read '%s'", cfg.path.c_str());
        return nullptr;
    }
    Trs80LoaderOptions opts;
    opts.sleep = std::move(sleep);
    opts.module = std::move(*module);
    opts.probeInterval = std::chrono::milliseconds(cfg.probeIntervalMs > 0 ? cfg.probeIntervalMs : 100);
    opts.idleThreshold = std::chrono::seconds(cfg.idleSeconds > 0 ? cfg.idleSeconds : 10);
    FN_LOGI(TAG, "TRS-80 loader sender on: %u bytes from '%s', probing after %d s idle",
            static_cast<unsigned>(opts.module.size()), cfg.path.c_str(), static_cast<int>(opts.idleThreshold.count() / 1000));
    return std::make_unique<Trs80LoaderSender>(inner, std::move(opts), std::move(now));
}

std::string trs80_loader_inactive_reason(const config::Trs80LoaderConfig& cfg, Channel* line, bool cradleOwnsLine,
                                         bool running)
{
    if (running) return {};
    if (!cfg.enabled) return "trs80_loader.enabled is false";
    if (!line) return "this build has no FujiBus serial line";
    if (cradleOwnsLine) return "the Palm cradle (hotsync.cradle) has the serial line";
    if (line->packet_io() != nullptr) return "the FujiBus line is a packet link, not a serial line";
    return "cannot read the load module " + cfg.path;
}

} // namespace fujinet::io
