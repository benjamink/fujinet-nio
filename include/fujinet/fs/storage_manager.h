#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "fujinet/fs/filesystem.h"
#include "fujinet/fs/uri_parser.h"

namespace fujinet::fs {

// A file its owner keeps open and nothing else may write, remove, rename or replace. It lasts as long
// as the owner keeps the pointer StorageManager::holdPath() returned.
struct PathHold {
    std::string fsName;
    std::string identity; // path_identity() of the path
};

// Simple name-based registry for filesystems.
class StorageManager {
public:
    StorageManager() = default;
    ~StorageManager() = default;

    StorageManager(const StorageManager&) = delete;
    StorageManager& operator=(const StorageManager&) = delete;

    // Registers a filesystem under the given name (e.g. "host", "flash", "sd0") taken from the fs.
    // Returns false if that name already exists or fs is null.
    bool registerFileSystem(std::unique_ptr<IFileSystem> fs);

    // Remove a filesystem by name. Returns false if not found.
    bool unregisterFileSystem(const std::string& name);

    // Lookup by name.
    IFileSystem*       get(const std::string& name);
    const IFileSystem* get(const std::string& name) const;

    // Platform-neutral persistent storage root.
    //
    // Selection priority:
    // - "host"  for POSIX/embedded-host runs
    // - "sd0"   for ESP32 SD-card-backed storage
    // - "flash" for ESP32 internal flash fallback
    IFileSystem*       defaultPersistentFileSystem();
    const IFileSystem* defaultPersistentFileSystem() const;

    // Optional helpers for enumeration.
    std::vector<std::string> listNames() const;

    // Lookup by URI scheme
    IFileSystem*       getByScheme(const std::string& scheme);
    const IFileSystem* getByScheme(const std::string& scheme) const;

    // Parse URI and get filesystem and path
    std::pair<IFileSystem*, std::string> resolveUri(const std::string& uri);

    // Files in use, such as mounted disk images. FatFs is built without file locking, and removing
    // or renaming a file that is open can corrupt the volume, so whoever is about to asks first.
    // Reading a held file is fine. Like the rest of this class, for the core task only.
    [[nodiscard]] std::shared_ptr<const PathHold> holdPath(const IFileSystem& fs, const std::string& path);

    // Whether `path`, or anything beneath it, is held. `except` is a hold to leave out.
    bool isPathHeld(const IFileSystem& fs, const std::string& path, const PathHold* except = nullptr) const;

private:
    std::vector<std::weak_ptr<const PathHold>> _holds;
    std::unordered_map<std::string, std::unique_ptr<IFileSystem>> _fileSystems;
};

} // namespace fujinet::fs
