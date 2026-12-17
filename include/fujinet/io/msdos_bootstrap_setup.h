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

// Why the MS-DOS bootstrap is not available, for msdos.status; empty when it is (`running`). Checked in the order
// the mains decide: the TRS-80 loader or the Palm cradle has the line, or the line is a packet link.
std::string msdos_bootstrap_inactive_reason(bool trs80LoaderOwnsLine, bool cradleOwnsLine, bool running);

} // namespace fujinet::io
