#include "fujinet/diag/diagnostic_provider.h"

#include "fujinet/config/fuji_config.h"
#include "fujinet/diag/diagnostic_parse.h"
#include "fujinet/io/devices/fuji_device.h"
#include "fujinet/io/msdos_bootstrap_sender.h"
#include "fujinet/io/msdos_bootstrap_setup.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace fujinet::diag {

namespace {

class MsdosBootstrapDiagnosticProvider final : public IDiagnosticProvider {
public:
    MsdosBootstrapDiagnosticProvider(io::MsdosBootstrapSender* sender, io::FujiDevice* fuji, std::string inactive)
        : _sender(sender), _fuji(fuji), _inactive(std::move(inactive))
    {
        if (_inactive.empty()) _inactive = "not available in this build";
    }

    std::string_view provider_id() const noexcept override { return "msdos"; }

    void list_commands(std::vector<DiagCommandSpec>& out) const override
    {
        out.push_back(DiagCommandSpec{
            .name = "msdos.status",
            .summary = "show whether the MS-DOS serial bootstrap is enabled, and its progress",
            .usage = "msdos.status",
            .safe = true,
        });
        out.push_back(DiagCommandSpec{
            .name = "msdos.bootstrap",
            .summary = "take the serial line, send BOOTSTRP.BAT to COPY COM1, then serve FUJINET.SYS and the files",
            .usage = "msdos.bootstrap [file ...]",
            .safe = false,
        });
        out.push_back(DiagCommandSpec{
            .name = "msdos.load",
            .summary = "take the serial line and serve files to LOAD.COM, already on the PC",
            .usage = "msdos.load [file ...]",
            .safe = false,
        });
        out.push_back(DiagCommandSpec{
            .name = "msdos.cancel",
            .summary = "stop the bootstrap and give the line back to FujiBus",
            .usage = "msdos.cancel",
            .safe = false,
        });
        out.push_back(DiagCommandSpec{
            .name = "msdos.get",
            .summary = "show the msdos_bootstrap settings",
            .usage = "msdos.get",
            .safe = true,
        });
        out.push_back(DiagCommandSpec{
            .name = "msdos.set",
            .summary = "change an msdos_bootstrap setting; used from the next msdos.bootstrap",
            .usage = "msdos.set <dir|batch|batch_baud|load_baud|char_delay_ms|preamble_seconds|idle_seconds> <value>",
            .safe = false,
        });
        out.push_back(DiagCommandSpec{
            .name = "msdos.save",
            .summary = "write the msdos_bootstrap settings into fujinet.yaml",
            .usage = "msdos.save",
            .safe = false,
        });
    }

    DiagResult execute(const DiagArgsView& args) override
    {
        if (args.argv.empty()) {
            return DiagResult::invalid_args("missing command");
        }
        const std::string_view cmd = args.argv[0];
        if (cmd == "msdos.status") return cmd_status();
        if (cmd == "msdos.bootstrap" || cmd == "msdos.load" || cmd == "msdos.cancel") {
            if (_sender == nullptr) {
                return DiagResult::not_ready("the MS-DOS bootstrap is disabled: " + _inactive);
            }
            if (cmd == "msdos.cancel") {
                _sender->cancel();
                return DiagResult::ok("FujiBus has the line\r\n");
            }
            return cmd_start(args, cmd == "msdos.bootstrap");
        }
        if (cmd == "msdos.get") return cmd_get();
        if (cmd == "msdos.set") return cmd_set(args);
        if (cmd == "msdos.save") return cmd_save();
        return DiagResult::not_found("unknown msdos command");
    }

private:
    config::MsdosBootstrapConfig& cfg() { return _fuji ? _fuji->config_mut().msdosBootstrap : _local; }

    DiagResult cmd_start(const DiagArgsView& args, bool withBatch)
    {
        std::vector<std::string> names(args.argv.begin() + 1, args.argv.end());
        const auto isDriver = [](const std::string& n) { return ascii_iequals(n, io::kMsdosDriverFile); };
        if (withBatch && std::none_of(names.begin(), names.end(), isDriver)) {
            names.insert(names.begin(), io::kMsdosDriverFile); // the batch file fetches it
        }
        std::vector<std::string> files;
        for (auto& name : names) {
            if (!io::msdos_bootstrap_name_ok(name)) {
                return DiagResult::invalid_args("not a DOS file name: " + name);
            }
            if (!_sender->read_file(name)) {
                return DiagResult::not_found("no " + name + " in " + cfg().dir);
            }
            files.push_back(std::move(name));
        }
        std::vector<std::uint8_t> batch;
        if (withBatch) {
            auto data = _sender->read_file(cfg().batch);
            if (!data || data->empty()) {
                return DiagResult::not_found("no batch file " + cfg().batch + " in " + cfg().dir);
            }
            batch = std::move(*data);
        }
        std::string error;
        if (!_sender->start(std::move(batch), files, error)) {
            return DiagResult::busy(error);
        }
        const auto o = _sender->options();
        std::string text;
        if (withBatch) {
            text += "The serial line is the PC's now (FujiBus is off until the bootstrap ends).\r\n";
            text += "On the PC, within " +
                    std::to_string(std::chrono::duration_cast<std::chrono::seconds>(o.preamble).count()) +
                    " s, type:  COPY COM1 BOOTSTRP.BAT\r\n";
            text += "When it says 1 File(s) copied, type:  BOOTSTRP\r\n";
            text += "It fetches FUJINET.SYS and adds it to CONFIG.SYS.\r\n";
        } else {
            text += "The serial line is the PC's now (FujiBus is off until the bootstrap ends).\r\n";
        }
        if (files.empty()) {
            text += "LOAD <name> on the PC fetches a file from " + cfg().dir + ".\r\n";
        }
        for (const auto& f : files) {
            if (!withBatch || !isDriver(f)) text += "On the PC, type:  LOAD " + f + "\r\n";
        }
        text += "msdos.status shows progress; msdos.cancel gives the line back.\r\n";
        return DiagResult::ok(std::move(text));
    }

    DiagResult cmd_status()
    {
        if (_sender == nullptr) {
            return DiagResult::ok("enabled: no\r\nreason: " + _inactive + "\r\n");
        }
        const auto s = _sender->status();
        std::string text = "enabled: yes\r\n";
        text += "state: ";
        text += io::MsdosBootstrapSender::state_name(s.state);
        text += "\r\n";
        if (s.batchBytes > 0) {
            text += "batch: " + std::to_string(s.batchSent) + "/" + std::to_string(s.batchBytes) + " bytes\r\n";
        }
        if (!s.file.empty()) {
            text += "file: " + s.file + " " + std::to_string(s.fileSent) + "/" + std::to_string(s.fileBytes) +
                    " bytes\r\n";
        }
        text += "queue:";
        if (s.queue.empty()) text += " (none)";
        for (const auto& f : s.queue) text += " " + f;
        text += "\r\n";
        text += "files_sent: " + std::to_string(s.filesDone) + "\r\n";
        text += "resends: " + std::to_string(s.resends) + "\r\n";
        text += "fujibus_writes_dropped: " + std::to_string(s.droppedWrites) + "\r\n";
        if (!s.lastEvent.empty()) {
            text += "last: " + s.lastEvent + "\r\n";
        }
        return DiagResult::ok(std::move(text));
    }

    DiagResult cmd_get()
    {
        const auto& c = cfg();
        std::string text;
        text += "dir: " + c.dir + "\r\n";
        text += "batch: " + c.batch + "\r\n";
        text += "batch_baud: " + std::to_string(c.batchBaud) + "\r\n";
        text += "load_baud: " + std::to_string(c.loadBaud) + "\r\n";
        text += "char_delay_ms: " + std::to_string(c.charDelayMs) + "\r\n";
        text += "preamble_seconds: " + std::to_string(c.preambleSeconds) + "\r\n";
        text += "idle_seconds: " + std::to_string(c.idleSeconds) + "\r\n";
        return DiagResult::ok(std::move(text));
    }

    DiagResult cmd_set(const DiagArgsView& args)
    {
        if (args.argv.size() < 3) {
            return DiagResult::invalid_args(
                "usage: msdos.set <dir|batch|batch_baud|load_baud|char_delay_ms|preamble_seconds|idle_seconds> "
                "<value>");
        }
        const std::string_view field = args.argv[1];
        const std::string_view value = args.argv[2];
        auto& c = cfg();
        if (ascii_iequals(field, "dir")) {
            c.dir = std::string(value);
        } else if (ascii_iequals(field, "batch")) {
            if (!io::msdos_bootstrap_name_ok(std::string(value))) {
                return DiagResult::invalid_args("batch must be a DOS file name");
            }
            c.batch = std::string(value);
        } else {
            std::uint32_t n = 0;
            if (!parse_decimal_u32(value, n) || n > 1000000) {
                return DiagResult::invalid_args(std::string(field) + " must be a number");
            }
            const int v = static_cast<int>(n);
            if (ascii_iequals(field, "batch_baud") || ascii_iequals(field, "load_baud")) {
                if (v < 110 || v > 115200) {
                    return DiagResult::invalid_args("baud must be 110..115200");
                }
                (ascii_iequals(field, "batch_baud") ? c.batchBaud : c.loadBaud) = v;
            } else if (ascii_iequals(field, "char_delay_ms")) {
                c.charDelayMs = v;
            } else if (ascii_iequals(field, "preamble_seconds")) {
                c.preambleSeconds = v;
            } else if (ascii_iequals(field, "idle_seconds")) {
                if (v == 0) return DiagResult::invalid_args("idle_seconds must be at least 1");
                c.idleSeconds = v;
            } else {
                return DiagResult::invalid_args(
                    "unknown field (dir, batch, batch_baud, load_baud, char_delay_ms, preamble_seconds, "
                    "idle_seconds)");
            }
        }
        if (_sender) _sender->set_options(io::msdos_bootstrap_options(c));
        return DiagResult::ok("msdos_bootstrap." + std::string(field) +
                              " set; used from the next msdos.bootstrap (msdos.save keeps it)");
    }

    DiagResult cmd_save()
    {
        if (!_fuji || !_fuji->config_store()) {
            return DiagResult::not_ready("config store not available");
        }
        _fuji->config_store()->save(_fuji->config());
        return DiagResult::ok("saved msdos_bootstrap settings to the config store");
    }

    io::MsdosBootstrapSender* _sender;
    io::FujiDevice* _fuji;
    std::string _inactive;
    config::MsdosBootstrapConfig _local;
};

} // namespace

std::unique_ptr<IDiagnosticProvider> create_msdos_bootstrap_diagnostic_provider(io::MsdosBootstrapSender* sender,
                                                                                io::FujiDevice* fuji,
                                                                                std::string inactiveReason)
{
    return std::make_unique<MsdosBootstrapDiagnosticProvider>(sender, fuji, std::move(inactiveReason));
}

} // namespace fujinet::diag
