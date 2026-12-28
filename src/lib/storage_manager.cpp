#include "fujinet/fs/storage_manager.h"
#include "fujinet/fs/filesystem.h"
#include "fujinet/fs/path_resolvers/path_resolver.h"
#include "fujinet/fs/path_resolvers/path_resolver_utils.h"
#include "fujinet/fs/uri_parser.h"

#include <algorithm>
#include <cctype>

namespace fujinet::fs {

static bool iequals(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

// Singleton path resolver instance - handlers are registered in constructor
static PathResolver& getPathResolver()
{
    static PathResolver resolver;
    return resolver;
}

bool StorageManager::registerFileSystem(std::unique_ptr<IFileSystem> fs)
{
    if (!fs) {
        return false;
    }

    std::string key = fs->name();

    auto [it, inserted] = _fileSystems.emplace(std::move(key), std::move(fs));
    return inserted;
}


bool StorageManager::unregisterFileSystem(const std::string& name)
{
    auto it = _fileSystems.find(name);
    if (it != _fileSystems.end()) {
        _fileSystems.erase(it);
        return true;
    }
    for (it = _fileSystems.begin(); it != _fileSystems.end(); ++it) {
        if (iequals(it->first, name)) {
            _fileSystems.erase(it);
            return true;
        }
    }
    return false;
}

IFileSystem* StorageManager::get(const std::string& name)
{
    auto it = _fileSystems.find(name);
    if (it != _fileSystems.end()) return it->second.get();
    for (auto& [key, fs] : _fileSystems) {
        if (iequals(key, name)) return fs.get();
    }
    return nullptr;
}

const IFileSystem* StorageManager::get(const std::string& name) const
{
    auto it = _fileSystems.find(name);
    if (it != _fileSystems.end()) return it->second.get();
    for (const auto& [key, fs] : _fileSystems) {
        if (iequals(key, name)) return fs.get();
    }
    return nullptr;
}

IFileSystem* StorageManager::defaultPersistentFileSystem()
{
    if (auto* fs = get("host")) return fs;
    if (auto* fs = get("sd0")) return fs;
    return get("flash");
}

const IFileSystem* StorageManager::defaultPersistentFileSystem() const
{
    if (auto* fs = get("host")) return fs;
    if (auto* fs = get("sd0")) return fs;
    return get("flash");
}

std::vector<std::string> StorageManager::listNames() const
{
    std::vector<std::string> out;
    out.reserve(_fileSystems.size());
    for (auto const& [name, _] : _fileSystems) {
        out.push_back(name);
    }
    return out;
}

IFileSystem* StorageManager::getByScheme(const std::string& scheme)
{
    // Default: scheme is the same as filesystem name
    return get(scheme);
}

const IFileSystem* StorageManager::getByScheme(const std::string& scheme) const
{
    // Default: scheme is the same as filesystem name
    return get(scheme);
}

std::shared_ptr<const PathHold> StorageManager::holdPath(const IFileSystem& fs, const std::string& path)
{
    _holds.erase(std::remove_if(_holds.begin(), _holds.end(), [](const auto& h) { return h.expired(); }),
                 _holds.end());
    auto hold = std::make_shared<const PathHold>(PathHold{fs.name(), path_identity(path)});
    _holds.push_back(hold);
    return hold;
}

bool StorageManager::isPathHeld(const IFileSystem& fs, const std::string& path, const PathHold* except) const
{
    std::string key = path_identity(path);
    while (!key.empty() && key.back() == '/') key.pop_back();
    const std::string fsName = fs.name();
    return std::any_of(_holds.begin(), _holds.end(), [&](const auto& weak) {
        const auto hold = weak.lock();
        return hold && hold.get() != except && hold->fsName == fsName &&
               hold->identity.compare(0, key.size(), key) == 0 &&
               (hold->identity.size() == key.size() || hold->identity[key.size()] == '/');
    });
}

std::pair<IFileSystem*, std::string> StorageManager::resolveUri(const std::string& uri)
{
    // Parse the URI first to understand its structure
    auto parts = parse_uri(uri);

    // "persist:" is a virtual URI scheme for the platform-neutral persistent
    // filesystem. The public form is "persist:///path", so clients that route
    // FujiNet paths by looking for "://" will send it to us. Older/prefix-style
    // "persist:/path" also resolves here because parse_uri() normalizes both
    // forms into a scheme and path.
    if (iequals(parts.scheme, "persist")) {
        auto* fs = defaultPersistentFileSystem();
        if (!fs || parts.path.empty()) {
            return {nullptr, ""};
        }
        return {fs, fs_norm(parts.path)};
    }
    
    // Use the PathResolver to handle all URI/path patterns
    PathContext ctx;
    ResolvedTarget target;
    
    if (getPathResolver().resolve(uri, ctx, target)) {
        auto fs = get(target.fs_name);
        if (fs) {
            // If handler already returned something with "://" in it, use it as-is
            // (this means handler preserved the full URI)
            if (target.fs_path.find("://") != std::string::npos) {
                return {fs, target.fs_path};
            }
            
            // Handler returned a simple path - check if we need to reconstruct
            // This is needed when the original URI had scheme+authority but handler stripped it
            // We detect this by checking if the returned path starts with "/" while original had "://"
            if (!parts.scheme.empty() && !parts.authority.empty() && 
                !target.fs_path.empty() && target.fs_path[0] == '/') {
                // Reconstruct: scheme://authority/path
                std::string fullPath = parts.scheme + "://" + parts.authority + parts.path;
                return {fs, fullPath};
            }
            
            return {fs, target.fs_path};
        }
    }

    return {nullptr, ""};
}

} // namespace fujinet::fs
