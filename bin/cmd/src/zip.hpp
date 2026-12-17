// Writing a package directory as an uncompressed zip, for "ext source import-catalog":
// regular files only (no links or special files), bounded in count and size, paths
// the engine will accept on every platform, owner-execute bits kept.
#pragma once

#include <string>

namespace ext {

// SafeArchivePath: relative, slash-separated, no empty/./.. element, no backslash,
// colon or control character, no element ending in a dot or space, no Windows device name.
bool safe_archive_path(const std::string& name);

// Archives root into the new file path. Throws std::runtime_error. The caller pins
// the archive by hashing the file it wrote.
void write_store_zip(const std::string& root, const std::string& path);

}  // namespace ext
