#include "doctest.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/diag/diagnostic_provider.h"
#include "fujinet/io/devices/fuji_device.h"
#include "fujinet/platform/time.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

using fujinet::config::FujiConfig;
using fujinet::config::FujiConfigStore;
using fujinet::diag::DiagArgsView;
using fujinet::diag::DiagStatus;
using fujinet::io::FujiDevice;
using fujinet::platform::get_timezone;
using fujinet::platform::is_posix_timezone;
using fujinet::platform::ScopedTimezone;

namespace {

constexpr const char* kNewYork = "EST5EDT,M3.2.0,M11.1.0";

class SharedStore final : public FujiConfigStore {
public:
    explicit SharedStore(FujiConfig& saved) : _saved(saved) {}
    FujiConfig load() override { return _saved; }
    void save(const FujiConfig& config) override { _saved = config; }

private:
    FujiConfig& _saved;
};

fujinet::diag::DiagResult run(fujinet::diag::IDiagnosticProvider& p, std::vector<std::string_view> argv)
{
    DiagArgsView args;
    args.argv = std::move(argv);
    return p.execute(args);
}

} // namespace

TEST_CASE("a saved clock.timezone is in use after start-up")
{
    ScopedTimezone restore("PST8");
    FujiConfig saved;
    saved.clock.timezone = kNewYork;
    FujiDevice device({}, std::make_unique<SharedStore>(saved));
    device.start();
    CHECK(get_timezone() == kNewYork);
}

TEST_CASE("the default clock.timezone leaves the platform's zone alone")
{
    ScopedTimezone restore("PST8");
    FujiConfig saved;
    FujiDevice device({}, std::make_unique<SharedStore>(saved));
    device.start();
    CHECK(get_timezone() == "PST8");
}

TEST_CASE("is_posix_timezone accepts zones newlib can use and refuses zone names")
{
    for (const char* tz : {"UTC", "GMT", "UTC0", "EST5EDT,M3.2.0,M11.1.0", "CET-1CEST,M3.5.0,M10.5.0/3", "<+0530>-5:30"})
        CHECK_MESSAGE(is_posix_timezone(tz), tz);
    for (const char* tz : {"", "America/New_York", "EST", "E5", "<+05", "<+0530>", "5EST"})
        CHECK_MESSAGE(!is_posix_timezone(tz), tz);
    CHECK_FALSE(is_posix_timezone(nullptr));
}

TEST_CASE("clock.set changes the zone at once and clock.save keeps it across a restart")
{
    ScopedTimezone restore("UTC0");
    FujiConfig saved;
    FujiDevice device({}, std::make_unique<SharedStore>(saved));
    device.start();
    auto clock = fujinet::diag::create_clock_diagnostic_provider(&device);

    REQUIRE(run(*clock, {"clock.set", "timezone", kNewYork}).status == DiagStatus::Ok);
    CHECK(run(*clock, {"clock.get"}).text.find(std::string("timezone: ") + kNewYork) != std::string::npos);
    CHECK(saved.clock.timezone == "UTC");

    REQUIRE(run(*clock, {"clock.save"}).status == DiagStatus::Ok);
    fujinet::platform::set_timezone("UTC0");
    FujiDevice restarted({}, std::make_unique<SharedStore>(saved));
    restarted.start();
    CHECK(get_timezone() == kNewYork);

    CHECK(run(*clock, {"clock.set", "timezone"}).status == DiagStatus::InvalidArgs);
    CHECK(run(*clock, {"clock.set", "timezone", std::string(65, 'A')}).status == DiagStatus::InvalidArgs);
    CHECK(get_timezone() == kNewYork);
}
