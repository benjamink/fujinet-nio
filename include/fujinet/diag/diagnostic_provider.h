#pragma once

#include "fujinet/diag/diagnostic_types.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace fujinet::core { class FujinetCore; }

namespace fujinet::io {
class Channel;
class FujiDevice;
class MsdosBootstrapSender;
class Trs80LoaderSender;
}

namespace fujinet::net { class INetworkLink; }

namespace fujinet::diag {

// Providers publish a set of commands and execute them.
// The registry owns no provider state; providers own their own state (core services/devices).
class IDiagnosticProvider {
public:
    virtual ~IDiagnosticProvider() = default;

    // Stable provider identifier, e.g. "core", "net", "fs", "clock".
    virtual std::string_view provider_id() const noexcept = 0;

    // A provider returns the commands it implements.
    // This must be stable after registration (avoid dynamic changes).
    virtual void list_commands(std::vector<DiagCommandSpec>& out) const = 0;

    // Execute a command. `args.argv[0]` is the command name.
    // Provider should return NotFound if it doesn't recognize the command.
    virtual DiagResult execute(const DiagArgsView& args) = 0;
};

// Minimal built-in provider: core stats and build/version info.
// Note: providers own their own state; registry stores only pointers.
std::unique_ptr<IDiagnosticProvider> create_core_diagnostic_provider(::fujinet::core::FujinetCore& core);

// Optional Wi-Fi context for `net.wifi.*` commands (ESP32). Fields may be filled in after
// provider creation; the provider reads them on each command.
struct NetworkDiagWifiContext {
    fujinet::io::FujiDevice* fuji{nullptr};
    std::function<fujinet::net::INetworkLink*()> ensure_wifi;
};

// Network device provider: session table, handle control, and optional Wi-Fi management.
std::unique_ptr<IDiagnosticProvider> create_network_diagnostic_provider(
    ::fujinet::core::FujinetCore& core,
    std::shared_ptr<NetworkDiagWifiContext> wifi_ctx = nullptr);

// Disk device provider: slot table (mounted images, geometry, status).
std::unique_ptr<IDiagnosticProvider> create_disk_diagnostic_provider(::fujinet::core::FujinetCore& core);

// Modem device provider: AT command injection + status/control.
std::unique_ptr<IDiagnosticProvider> create_modem_diagnostic_provider(::fujinet::core::FujinetCore& core);

// Application storage provider: namespaced key/value inspection and maintenance.
std::unique_ptr<IDiagnosticProvider> create_app_store_diagnostic_provider(::fujinet::core::FujinetCore& core);

// Packet link (docs/packet_link.md): state, counters and settings. Returns
// nullptr unless `channel` is a PacketLinkChannel.
std::unique_ptr<IDiagnosticProvider> create_packet_link_diagnostic_provider(
    ::fujinet::io::Channel* channel,
    ::fujinet::io::FujiDevice* fuji);

// Boot configuration (boot.mode / config_uri / readonly in fujinet.yaml): view, change and save.
// Changes apply at the next start. Returns nullptr without a FujiDevice.
std::unique_ptr<IDiagnosticProvider> create_boot_diagnostic_provider(::fujinet::io::FujiDevice* fuji);

// TRS-80 loader (trs80_loader in fujinet.yaml): trs80.status shows whether the sender runs (`sender`, null when it
// does not, with `inactiveReason`) and its state; trs80.get/set/save the settings, applied at the next start.
// Returns nullptr without a FujiDevice.
std::unique_ptr<IDiagnosticProvider> create_trs80_loader_diagnostic_provider(
    ::fujinet::io::FujiDevice* fuji,
    const ::fujinet::io::Trs80LoaderSender* sender = nullptr,
    std::string inactiveReason = {});

// MS-DOS serial bootstrap (docs/msdos_bootstrap.md): msdos.bootstrap / load / cancel / status, and
// msdos.get / set / save for the msdos_bootstrap block of fujinet.yaml (`fuji` may be null). `sender` is null where
// the bootstrap is not available: msdos.status says so with `inactiveReason`, and the bootstrap commands refuse.
std::unique_ptr<IDiagnosticProvider> create_msdos_bootstrap_diagnostic_provider(
    ::fujinet::io::MsdosBootstrapSender* sender,
    ::fujinet::io::FujiDevice* fuji,
    std::string inactiveReason = {});

// clock.get / set / save: the time, and clock.timezone in fujinet.yaml (`fuji` may be null).
std::unique_ptr<IDiagnosticProvider> create_clock_diagnostic_provider(::fujinet::io::FujiDevice* fuji);

// ESP32 UartChannel: inspect/change host UART (FujiBus) settings. Returns nullptr on POSIX or non-UART channel.
// Also found beneath a packet link.
std::unique_ptr<IDiagnosticProvider> create_uart_channel_diagnostic_provider(
    ::fujinet::io::Channel* channel,
    ::fujinet::io::FujiDevice* fuji);

} // namespace fujinet::diag
