#include "fujinet/diag/diagnostic_provider.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/diag/diagnostic_parse.h"
#include "fujinet/io/devices/fuji_device.h"

#include <string>
#include <string_view>
#include <vector>

namespace fujinet::diag {

namespace {

bool parse_bool(std::string_view text, bool& out)
{
    for (const char* yes : {"1", "true", "yes", "on"}) {
        if (ascii_iequals(text, yes)) {
            out = true;
            return true;
        }
    }
    for (const char* no : {"0", "false", "no", "off"}) {
        if (ascii_iequals(text, no)) {
            out = false;
            return true;
        }
    }
    return false;
}

constexpr const char* kUsage = "usage: trs80.set <enabled|path|probe_interval_ms|idle_seconds> <value>";

class Trs80LoaderDiagnosticProvider final : public IDiagnosticProvider {
public:
    explicit Trs80LoaderDiagnosticProvider(io::FujiDevice& fuji) : _fuji(fuji) {}

    std::string_view provider_id() const noexcept override { return "trs80"; }

    void list_commands(std::vector<DiagCommandSpec>& out) const override
    {
        out.push_back(DiagCommandSpec{
            .name = "trs80.get",
            .summary = "show the TRS-80 loader settings (trs80_loader in fujinet.yaml)",
            .usage = "trs80.get",
            .safe = true,
        });
        out.push_back(DiagCommandSpec{
            .name = "trs80.set",
            .summary = "change a TRS-80 loader setting; trs80.save, then restart to apply",
            .usage = "trs80.set <enabled|path|probe_interval_ms|idle_seconds> <value>",
            .safe = false,
        });
        out.push_back(DiagCommandSpec{
            .name = "trs80.save",
            .summary = "write the TRS-80 loader settings into fujinet.yaml",
            .usage = "trs80.save",
            .safe = false,
        });
    }

    DiagResult execute(const DiagArgsView& args) override
    {
        if (args.argv.empty()) {
            return DiagResult::invalid_args("missing command");
        }
        const std::string_view cmd = args.argv[0];
        if (cmd == "trs80.get") return cmd_get();
        if (cmd == "trs80.set") return cmd_set(args);
        if (cmd == "trs80.save") return cmd_save();
        return DiagResult::not_found("unknown trs80 command");
    }

private:
    DiagResult cmd_get()
    {
        const auto& c = _fuji.config().trs80Loader;
        std::string text;
        text += "enabled: ";
        text += c.enabled ? "true" : "false";
        text += "\r\npath: " + c.path;
        text += "\r\nprobe_interval_ms: " + std::to_string(c.probeIntervalMs);
        text += "\r\nidle_seconds: " + std::to_string(c.idleSeconds);
        text += "\r\n";
        return DiagResult::ok(std::move(text));
    }

    DiagResult cmd_set(const DiagArgsView& args)
    {
        if (args.argv.size() < 3) {
            return DiagResult::invalid_args(kUsage);
        }
        const std::string_view field = args.argv[1];
        const std::string_view value = args.argv[2];
        auto& c = _fuji.config_mut().trs80Loader;
        if (ascii_iequals(field, "enabled")) {
            bool flag = false;
            if (!parse_bool(value, flag)) {
                return DiagResult::invalid_args("enabled must be true or false");
            }
            c.enabled = flag;
        } else if (ascii_iequals(field, "path")) {
            if (value.empty()) {
                return DiagResult::invalid_args("path must not be empty");
            }
            c.path = std::string(value);
        } else if (ascii_iequals(field, "probe_interval_ms") || ascii_iequals(field, "idle_seconds")) {
            std::uint32_t n = 0;
            if (!parse_decimal_u32(value, n) || n == 0 || n > 3600000) {
                return DiagResult::invalid_args(std::string(field) + " must be a positive number");
            }
            (ascii_iequals(field, "idle_seconds") ? c.idleSeconds : c.probeIntervalMs) = static_cast<int>(n);
        } else {
            return DiagResult::invalid_args("unknown field (enabled, path, probe_interval_ms, idle_seconds)");
        }
        return DiagResult::ok("trs80_loader." + std::string(field) + " set; trs80.save, then restart to apply");
    }

    DiagResult cmd_save()
    {
        auto* store = _fuji.config_store();
        if (!store) {
            return DiagResult::not_ready("config store not available");
        }
        store->save(_fuji.config());
        return DiagResult::ok("saved trs80_loader settings to the config store; restart to apply");
    }

    io::FujiDevice& _fuji;
};

} // namespace

std::unique_ptr<IDiagnosticProvider> create_trs80_loader_diagnostic_provider(io::FujiDevice* fuji)
{
    if (fuji == nullptr) {
        return nullptr;
    }
    return std::make_unique<Trs80LoaderDiagnosticProvider>(*fuji);
}

} // namespace fujinet::diag
