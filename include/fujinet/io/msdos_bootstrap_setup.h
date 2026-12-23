#pragma once

#include "fujinet/config/fuji_config.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/io/msdos_bootstrap_sender.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fujinet::io {

// The sender's options from fujinet.yaml's msdos_bootstrap block; values out
// of range fall back to the defaults.
MsdosBootstrapOptions msdos_bootstrap_options(const config::MsdosBootstrapConfig& cfg);

// True for a DOS file name the bootstrap will serve: a bare 8.3-length name,
// no path, no drive, no "..".
bool msdos_bootstrap_name_ok(const std::string& name);

// Reads `name` from the directory `dirUri` (e.g. "flash:/boot/msdos/bootstrap"),
// trying it as given, then in upper and lower case (DOS names are upper case,
// files on the host need not be). nullopt for a bad name or no such file.
std::optional<std::vector<std::uint8_t>> load_msdos_bootstrap_file(fs::StorageManager& storage,
                                                                   const std::string& dirUri,
                                                                   const std::string& name);

// The sender over `inner`, the FujiBus byte-stream channel; null when it is a
// packet channel, where there is no serial line to lend. It reads files from
// storage when each is asked for. `inner` and `storage` must outlive it.
std::unique_ptr<MsdosBootstrapSender> make_msdos_bootstrap_sender(Channel& inner,
                                                                  const config::MsdosBootstrapConfig& config,
                                                                  fs::StorageManager& storage,
                                                                  MsdosBootstrapSender::Clock now);

// The driver a PC needs to use the FujiNet: what the button's bootstrap serves.
inline constexpr const char* kMsdosDriverFile = "FUJINET.SYS";

// The FujiNet's button: starts the bootstrap as `msdos.bootstrap FUJINET.SYS` does, sending the batch file
// `batchName` first; when one is running, or waiting for the line, cancels it. Nothing starts when either file is
// missing. Returns what it did, for the log.
std::string toggle_msdos_bootstrap(MsdosBootstrapSender& sender, const std::string& batchName);

// Why the MS-DOS bootstrap is not available, for msdos.status; empty when it is (`running`). Checked in the order
// the mains decide: the TRS-80 loader or the Palm cradle has the line, or the line is a packet link.
std::string msdos_bootstrap_inactive_reason(bool trs80LoaderOwnsLine, bool cradleOwnsLine, bool running);

// The MS-DOS utility disk (FHOST, FMOUNT, ... and CONFIG.EXE) packed into flash by boot_images = msdos.
inline constexpr const char* kMsdosBootDiskUri = "flash:/boot/msdos/autorun.img";

// The boot settings to use. In MS-DOS mode (`msdosMode`: the bootstrap has the serial line, so the TRS-80 loader is
// off) with boot.mode config and boot.config_uri still the generic default (BootConfig{}.configUri) and no file
// there, config_uri becomes kMsdosBootDiskUri if that file exists, so FUJINET.SYS finds the utility disk on its first
// drive letter. Otherwise `boot` as it is. A copy: boot.save never writes the MS-DOS disk into fujinet.yaml.
config::BootConfig msdos_effective_boot_config(const config::BootConfig& boot, bool msdosMode,
                                               fs::StorageManager& storage);

} // namespace fujinet::io
