#pragma once

#include <string>
#include <string_view>

namespace fujinet::fs {

std::string fs_join(std::string_view base, std::string_view rel);
std::string fs_norm(std::string_view in);

// A key under which the spellings of one file compare equal: ASCII case (FAT and some servers
// ignore it), repeated slashes and TNFS's default port. Where case matters it can take two files
// for one, so use it only to refuse something, never to choose a file.
std::string path_identity(std::string_view path);

} // namespace fujinet::fs
