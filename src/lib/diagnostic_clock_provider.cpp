#include "fujinet/diag/diagnostic_provider.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/diag/diagnostic_parse.h"
#include "fujinet/io/devices/clock_commands.h"
#include "fujinet/io/devices/fuji_device.h"
#include "fujinet/platform/time.h"

#include <string>
#include <string_view>
#include <vector>

namespace fujinet::diag {

namespace {

class ClockDiagnosticProvider final : public IDiagnosticProvider {
public:
    explicit ClockDiagnosticProvider(io::FujiDevice* fuji) : _fuji(fuji) {}

    std::string_view provider_id() const noexcept override { return "clock"; }

    void list_commands(std::vector<DiagCommandSpec>& out) const override
    {
        out.push_back(DiagCommandSpec{
            .name = "clock.get",
            .summary = "show the time and the timezone in use",
            .usage = "clock.get",
            .safe = true,
        });
        out.push_back(DiagCommandSpec{
            .name = "clock.set",
            .summary = "change the timezone now (POSIX form, e.g. EST5EDT,M3.2.0,M11.1.0); clock.save keeps it",
            .usage = "clock.set timezone <tz>",
            .safe = false,
        });
        out.push_back(DiagCommandSpec{
            .name = "clock.save",
            .summary = "write the timezone into fujinet.yaml",
            .usage = "clock.save",
            .safe = false,
        });
    }

    DiagResult execute(const DiagArgsView& args) override
    {
        if (args.argv.empty()) return DiagResult::invalid_args("missing command");
        const std::string_view cmd = args.argv[0];
        if (cmd == "clock.get") return cmd_get();
        if (cmd == "clock.set") return cmd_set(args);
        if (cmd == "clock.save") return cmd_save();
        return DiagResult::not_found("unknown clock command");
    }

private:
    DiagResult cmd_get()
    {
        const std::string tz = platform::get_timezone();
        std::string utc = "(not set)";
        std::string local = utc;
        if (platform::time_is_valid()) {
            const auto now = platform::unix_time_seconds();
            char buf[io::MAX_TIME_STRING_LEN];
            if (platform::format_time_utc_iso8601(now, buf, sizeof(buf))) utc = buf;
            if (platform::format_time_local_iso8601(now, tz.c_str(), buf, sizeof(buf))) local = buf;
        }
        return DiagResult::ok("utc: " + utc + "\r\nlocal: " + local + "\r\ntimezone: " + tz + "\r\n");
    }

    DiagResult cmd_set(const DiagArgsView& args)
    {
        if (args.argv.size() != 3 || !ascii_iequals(args.argv[1], "timezone")) {
            return DiagResult::invalid_args("usage: clock.set timezone <tz>");
        }
        const std::string tz(args.argv[2]);
        if (tz.size() > io::MAX_TIMEZONE_LEN || !platform::validate_timezone(tz.c_str())) {
            return DiagResult::invalid_args("not a timezone; use the POSIX form, e.g. EST5EDT,M3.2.0,M11.1.0");
        }
        if (!_fuji) return DiagResult::not_ready("FujiDevice not available");
        if (!platform::set_timezone(tz.c_str())) return DiagResult::error("cannot set the timezone");
        _fuji->config_mut().clock.timezone = tz;
        return DiagResult::ok("clock.timezone set (clock.save keeps it)");
    }

    DiagResult cmd_save()
    {
        if (!_fuji || !_fuji->config_store()) return DiagResult::not_ready("config store not available");
        _fuji->config_store()->save(_fuji->config());
        return DiagResult::ok("saved the timezone to the config store");
    }

    io::FujiDevice* _fuji;
};

} // namespace

std::unique_ptr<IDiagnosticProvider> create_clock_diagnostic_provider(io::FujiDevice* fuji)
{
    return std::make_unique<ClockDiagnosticProvider>(fuji);
}

} // namespace fujinet::diag
