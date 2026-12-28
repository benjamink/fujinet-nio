#include "fujinet/fs/path_resolvers/path_resolver_utils.h"

#include <vector>

namespace fujinet::fs {

std::string fs_join(std::string_view base, std::string_view rel)
{
    if (base.empty()) return std::string(rel);
    if (base.back() == '/') {
        if (!rel.empty() && rel.front() == '/') {
            return std::string(base) + std::string(rel.substr(1));
        }
        return std::string(base) + std::string(rel);
    }
    if (!rel.empty() && rel.front() == '/') {
        return std::string(base) + std::string(rel);
    }
    std::string out(base);
    out.push_back('/');
    out.append(rel.data(), rel.size());
    return out;
}

std::string fs_norm(std::string_view in)
{
    std::vector<std::string_view> parts;
    std::string_view s = in;

    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == '/') ++i;
        const std::size_t start = i;
        while (i < s.size() && s[i] != '/') ++i;
        if (i == start) break;
        parts.push_back(s.substr(start, i - start));
    }

    std::vector<std::string_view> stack;
    for (std::string_view p : parts) {
        if (p == "." || p.empty()) continue;
        if (p == "..") {
            if (!stack.empty()) stack.pop_back();
            continue;
        }
        stack.push_back(p);
    }

    std::string out;
    out.push_back('/');
    for (std::size_t k = 0; k < stack.size(); ++k) {
        if (k != 0) out.push_back('/');
        out.append(stack[k].data(), stack[k].size());
    }
    return out;
}

std::string path_identity(std::string_view path)
{
    std::string key;
    key.reserve(path.size());
    std::size_t at = 0;
    const auto scheme = path.find("://");
    if (scheme != std::string_view::npos) {
        at = path.find('/', scheme + 3);
        if (at == std::string_view::npos) at = path.size();
        key = path.substr(0, at);
        const std::string_view port = ":16384";
        if (key.size() > port.size() && key.compare(key.size() - port.size(), port.size(), port) == 0) {
            key.resize(key.size() - port.size());
        }
    }
    for (; at < path.size(); ++at) {
        if (path[at] == '/' && !key.empty() && key.back() == '/') continue;
        key.push_back(path[at]);
    }
    for (char& c : key) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return key;
}

} // namespace fujinet::fs
