// Small file-system helpers for the commands that keep state of their own
// (sources, bundle journals) and stage archives.
#pragma once

#include <cstdint>
#include <string>

namespace ext {

// The file's bytes, refusing anything that is not a regular file (a link, a
// directory) or is larger than limit. Throws std::runtime_error.
std::string read_bounded(const std::string& path, std::uint64_t limit);
// Writes data to a temporary file beside path, syncs it and renames it over path.
void write_atomic(const std::string& path, const std::string& data);
// The system temporary directory: TMPDIR, TMP or TEMP, else what the system names (/tmp).
std::string temp_root();
// A new private directory under parent (the system temporary directory when empty).
std::string make_temp_dir(const std::string& prefix, const std::string& parent = "");
void remove_all(const std::string& path);
// An absolute, lexically cleaned path ("." and ".." resolved without touching the disk).
// strerror in lower case ("no such file or directory").
std::string go_errno(int code);
// Rooted at "/", or absolute in the host's own terms (a drive or a UNC path on Windows).
bool is_absolute_path(const std::string& path);
std::string absolute_path(const std::string& path);
// Lexically cleaned, keeping relative paths relative.
std::string clean_path(const std::string& path);
// Copies a regular file to a new destination (which must not exist), refusing
// anything over limit.
void copy_new_file(const std::string& from, const std::string& to, std::uint64_t limit);

// Copies the directory tree at from into the existing directory to: regular files
// (keeping owner-execute) and directories only. Throws std::runtime_error on a link
// or special file rather than following or recreating it.
void copy_tree(const std::string& from, const std::string& to);

// An exclusive lock taken by creating a directory, as ext's source writer does:
// it fails at once when held, and a crashed holder leaves it.
class DirLock {
 public:
  // Throws std::runtime_error ("<what>: another ext process holds <dir>") when held.
  DirLock(const std::string& dir, const std::string& what);
  ~DirLock();
  DirLock(const DirLock&) = delete;
  DirLock& operator=(const DirLock&) = delete;

 private:
  std::string dir_;
};

}  // namespace ext
