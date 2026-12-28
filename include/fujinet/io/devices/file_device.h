#pragma once

#include "fujinet/io/devices/virtual_device.h"
#include "fujinet/fs/storage_manager.h"
#include "fujinet/io/directory_cache.h"

#include <chrono>
#include <memory>
#include <string>

namespace fujinet::io {

class FileDevice : public VirtualDevice {
public:
    // How long a network file stays open after a ReadFile, waiting for the next one.
    static constexpr std::chrono::milliseconds kReadIdle{5000};

    // How long one CopyFile step may go on starting new blocks, so that a step is answered
    // well inside a host's bus timeout whatever the speed of the filesystems.
    static constexpr std::chrono::milliseconds kCopySlice{500};

    explicit FileDevice(fs::StorageManager& storage,
                        std::chrono::milliseconds readIdle = kReadIdle,
                        std::chrono::milliseconds copySlice = kCopySlice);

    IOResponse handle(const IORequest& request) override;
    void poll() override;

private:
    // A host reads a file in many small ReadFile requests. On a network filesystem each open
    // costs round trips (TNFS opens the file and its read-ahead handles; HTTP fetches the
    // whole body), so the file from the last read stays open for the next one: see
    // handle_read_file.
    struct HeldRead {
        fs::IFileSystem* fs{nullptr};
        std::string path;
        std::unique_ptr<fs::IFile> file;
        std::chrono::steady_clock::time_point lastUse{};
    };

    // The copy in progress. The files stay open between steps, and are closed when the host
    // has been quiet for the idle limit; the rest stays, so the host can still go on or abort.
    struct HeldCopy {
        fs::IFileSystem* srcFs{nullptr};
        fs::IFileSystem* dstFs{nullptr};
        std::string srcPath;
        std::string dstPath;
        std::unique_ptr<fs::IFile> in;
        std::unique_ptr<fs::IFile> out;
        std::uint64_t size{0};
        std::uint32_t next{0}; // where both files stand
        std::chrono::steady_clock::time_point lastUse{};
    };

    fs::StorageManager& _storage;
    DirectoryCache _dirCache;
    HeldRead _heldRead;
    HeldCopy _copy;
    std::chrono::milliseconds _readIdle;
    std::chrono::milliseconds _copySlice;

    std::unique_ptr<fs::IFile> open_for_read(fs::IFileSystem& fs, const std::string& path,
                                             bool& reused);

    IOResponse handle_stat(const IORequest& request);
    IOResponse handle_list_directory(const IORequest& request);
    IOResponse handle_list_pages(const IORequest& request);
    IOResponse handle_read_file(const IORequest& request);
    IOResponse handle_write_file(const IORequest& request);
    IOResponse handle_resolve_path(const IORequest& request);
    IOResponse handle_make_directory(const IORequest& request);
    IOResponse handle_copy_file(const IORequest& request);
    IOResponse handle_delete_path(const IORequest& request);
    IOResponse handle_rename_path(const IORequest& request);
    void release_held_files();
    StatusCode copy_open(std::uint32_t offset);
    StatusCode copy_step(std::uint32_t maxBytes, bool& done);
    void copy_discard();
};

} // namespace fujinet::io
