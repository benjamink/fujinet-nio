#pragma once
#include <cstdint>

namespace fujinet::io::protocol {

enum class FileCommand : std::uint8_t {
    Stat          = 0x01,
    ListDirectory = 0x02,
    ReadFile      = 0x03,
    WriteFile     = 0x04,
    ResolvePath   = 0x05,
    MakeDirectory = 0x06,
    ListPages     = 0x07,
    CopyFile      = 0x08,
    DeletePath    = 0x09,
    RenamePath    = 0x0A,
};

// ListDirectory (0x02) request: after startIndex and maxPayloadBytes (u16le each), an
// optional u8 `listFlags` is read if the payload is long enough, followed by an optional
// u8 `maxNameBytes`. maxPayloadBytes limits the variable entries blob in the response
// (complete entries only). maxNameBytes lets small clients request bounded display names;
// zero or omitted means the legacy protocol ceiling.
// Bit 0: compact — omit u64 size+mtime per entry (binary entries blob).
// Bit 1: sort by basename (full directory is collected before paging).
// Bit 2: formatted — entries blob is UTF-8 text lines (newline-terminated, whole lines only).
//   Incompatible with bit 0.
namespace list_directory {
inline constexpr std::uint8_t kListFlagCompactOmitMetadata = 0x01U;
inline constexpr std::uint8_t kListFlagSortByName        = 0x02U;
inline constexpr std::uint8_t kListFlagFormattedLines    = 0x04U;
inline constexpr std::uint8_t kListResponseFlagFormatted = 0x04U;
inline constexpr std::uint8_t kListResponseFlagNameTruncated = 0x08U;
inline constexpr std::uint8_t kListEntryFlagDirectory = 0x01U;
inline constexpr std::uint8_t kListEntryFlagNameTruncated = 0x80U;
inline constexpr std::uint8_t kListLegacyMaxNameBytes = 220U;
} // namespace list_directory

// ListPages (0x07): paged directory listing for small clients. See docs/file_device_protocol.md.
namespace list_pages {
inline constexpr std::uint8_t kFlagSortByName      = 0x01U; // request: basename, ASCII case-insensitive
inline constexpr std::uint8_t kFlagDirsFirst       = 0x02U; // request: directories first (with bit0)
inline constexpr std::uint8_t kFlagRefresh         = 0x04U; // request: re-read, replacing the cache
inline constexpr std::uint8_t kFlagTotalOnly       = 0x08U; // request: return no pages
inline constexpr std::uint8_t kResponseFlagMore    = 0x01U; // response: pages exist after those returned
inline constexpr std::uint8_t kResponseFlagNameCut = 0x02U; // response: some name was cut
inline constexpr std::uint8_t kEntryFlagDirectory  = 0x01U;
inline constexpr std::uint8_t kEntryFlagNameCut    = 0x80U;
inline constexpr std::uint8_t kMaxPageSize         = 64U;
inline constexpr std::uint8_t kDefaultMaxNameBytes = 220U;
} // namespace list_pages

// CopyFile (0x08): device-side copy, driven a step at a time. See docs/file_device_protocol.md.
namespace copy_file {
inline constexpr std::uint8_t kFlagOverwrite      = 0x01U; // request: replace an existing destination
inline constexpr std::uint8_t kFlagAbort          = 0x02U; // request: give up, remove the partial copy
inline constexpr std::uint8_t kResponseFlagDone   = 0x01U; // response: the whole file is copied
inline constexpr std::uint8_t kResponseFlagExists = 0x02U; // response: destination exists, nothing copied
} // namespace copy_file

// DeletePath (0x09): remove a file, or an empty directory. See docs/file_device_protocol.md.
namespace delete_path {
inline constexpr std::uint8_t kFlagDirectory = 0x01U; // request: the path is a directory
} // namespace delete_path

// RenamePath (0x0A): rename or move within one filesystem. See docs/file_device_protocol.md.
namespace rename_path {
inline constexpr std::uint8_t kResponseFlagExists = 0x01U; // response: destination exists, nothing renamed
} // namespace rename_path

inline FileCommand to_file_command(std::uint16_t raw)
{
    return static_cast<FileCommand>(static_cast<std::uint8_t>(raw));
}

} // namespace fujinet::io::protocol
