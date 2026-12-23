#pragma once

#include "fujinet/config/fuji_config.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/io/trs80_loader_sender.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fujinet::io {

// Reads a whole file named by a storage URI (e.g. "flash:/boot/trs80/nioboot.cmd"); nullopt if it cannot be read.
std::optional<std::vector<std::uint8_t>> load_loader_module(fs::StorageManager& storage, const std::string& uri);

// The sender for `cfg`, or nullptr when it is disabled, `inner` is a packet link (the ROM needs a serial line) or the
// load module cannot be read (the last two are logged once). `inner` must outlive the sender.
std::unique_ptr<Trs80LoaderSender> make_trs80_loader_sender(Channel& inner,
                                                            const config::Trs80LoaderConfig& cfg,
                                                            fs::StorageManager& storage,
                                                            Trs80LoaderSender::Clock now,
                                                            std::function<void(std::chrono::microseconds)> sleep = {});

// Why the TRS-80 loader sender is not running, for trs80.status; empty when it is (`running`). `line` is the FujiBus
// channel, null in a build without one; `cradleOwnsLine` when the Palm cradle has the line.
std::string trs80_loader_inactive_reason(const config::Trs80LoaderConfig& cfg, Channel* line, bool cradleOwnsLine,
                                         bool running);

} // namespace fujinet::io
