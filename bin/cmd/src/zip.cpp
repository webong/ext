#include "platform.hpp"
#include "zip.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <stdexcept>
#include <vector>

#include "download.hpp"

namespace ext {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxFiles = 10000;

std::uint32_t crc_update(std::uint32_t crc, const unsigned char* p, std::size_t n) {
  static const std::array<std::uint32_t, 256> table = [] {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (std::size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
  return ~crc;
}

void le16(std::string& s, std::uint16_t v) {
  s += static_cast<char>(v & 0xFF);
  s += static_cast<char>(v >> 8);
}
void le32(std::string& s, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) s += static_cast<char>((v >> (8 * i)) & 0xFF);
}

struct Entry {
  std::string name;
  std::string full;
  std::uint64_t size = 0;
  std::uint32_t crc = 0;
  std::uint32_t mode = 0;
  std::uint16_t dos_time = 0, dos_date = 0;
  std::uint32_t offset = 0;
};

void walk(const fs::path& dir, const fs::path& root, std::vector<Entry>& out, std::uint64_t& total) {
  std::vector<fs::directory_entry> entries;
  for (const auto& e : fs::directory_iterator(dir)) entries.push_back(e);
  std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.path().filename() < b.path().filename(); });
  for (const auto& e : entries) {
    fs::file_status st = e.symlink_status();
    if (fs::is_directory(st)) {
      walk(e.path(), root, out, total);
      continue;
    }
    if (!fs::is_regular_file(st)) throw std::runtime_error("catalog contains a nonregular file");
    Entry ent;
    ent.full = e.path().string();
    ent.name = fs::relative(e.path(), root).generic_string();
    if (out.size() + 1 > kMaxFiles) throw std::runtime_error("catalog package exceeds archive limits");
    const FileStat sb = link_stat(ent.full);
    if (!sb.exists) throw std::runtime_error("cannot stat " + ent.full);
    ent.size = sb.size;
    if (ent.size > kMaxArchiveBytes - total) throw std::runtime_error("catalog package exceeds archive limits");
    total += ent.size;
    if (!safe_archive_path(ent.name)) throw std::runtime_error("unsafe catalog path");
    ent.mode = static_cast<std::uint32_t>(0100000 | sb.mode);
    std::time_t t = static_cast<std::time_t>(sb.mtime);
    std::tm tm{};
    utc_time(t, &tm);
    int year = tm.tm_year + 1900;
    if (year < 1980) {
      ent.dos_date = (1 << 5) | 1;  // 1980-01-01
      ent.dos_time = 0;
    } else {
      ent.dos_date = static_cast<std::uint16_t>(((year - 1980) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
      ent.dos_time = static_cast<std::uint16_t>((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
    }
    out.push_back(std::move(ent));
  }
}

bool all_ascii(const std::string& s) {
  return std::all_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x80; });
}

}  // namespace

bool safe_archive_path(const std::string& name) {
  if (name.empty() || name == "." || name[0] == '/' || name.back() == '/') return false;
  if (name.find_first_of("\\:") != std::string::npos) return false;
  for (unsigned char c : name) {
    if (c < 0x20 || c == 0x7f) return false;
  }
  std::size_t i = 0;
  while (i <= name.size()) {
    std::size_t j = name.find('/', i);
    if (j == std::string::npos) j = name.size();
    std::string part = name.substr(i, j - i);
    i = j + 1;
    if (part.empty() || part == "." || part == "..") return false;
    if (part.size() > 255) return false;
    if (part.back() == '.' || part.back() == ' ') return false;
    std::string stem = part.substr(0, part.find('.'));
    std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return false;
    if (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) && stem[3] >= '1' && stem[3] <= '9') return false;
  }
  return true;
}

void write_store_zip(const std::string& root, const std::string& path) {
  std::vector<Entry> entries;
  std::uint64_t total = 0;
  walk(root, root, entries, total);

  int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) throw std::runtime_error("create " + path + ": " + std::strerror(errno));
  auto fail = [&](const std::string& what) {
    close(fd);
    unlink(path.c_str());
    throw std::runtime_error(what);
  };
  auto put = [&](const std::string& bytes) {
    for (std::size_t off = 0; off < bytes.size();) {
      ssize_t w = write(fd, bytes.data() + off, bytes.size() - off);
      if (w < 0) {
        if (errno == EINTR) continue;
        fail("write " + path + ": " + std::strerror(errno));
      }
      off += static_cast<std::size_t>(w);
    }
  };

  std::uint64_t position = 0;
  std::vector<char> buf(1 << 16);
  // Reads a file once, folding it into a checksum and returning its size, then again to copy it:
  // a file that changed between the passes is refused.
  auto pass = [&](const Entry& e, bool copy, std::uint32_t& crc) {
    int in = open(e.full.c_str(), O_RDONLY);
    if (in < 0) fail("open " + e.full + ": " + std::strerror(errno));
    std::uint64_t n = 0;
    crc = 0;
    for (;;) {
      ssize_t r = read(in, buf.data(), buf.size());
      if (r < 0) {
        if (errno == EINTR) continue;
        close(in);
        fail("read " + e.full + ": " + std::strerror(errno));
      }
      if (r == 0) break;
      crc = crc_update(crc, reinterpret_cast<const unsigned char*>(buf.data()), static_cast<std::size_t>(r));
      n += static_cast<std::uint64_t>(r);
      if (n > e.size) break;
      if (copy) put(std::string(buf.data(), static_cast<std::size_t>(r)));
    }
    close(in);
    if (n != e.size) fail("catalog file changed while importing");
  };

  for (Entry& e : entries) {
    std::uint32_t crc = 0;
    pass(e, false, crc);
    e.crc = crc;
    e.offset = static_cast<std::uint32_t>(position);
    std::string header;
    le32(header, 0x04034b50);
    le16(header, 20);
    le16(header, all_ascii(e.name) ? 0 : 0x0800);
    le16(header, 0);  // stored
    le16(header, e.dos_time);
    le16(header, e.dos_date);
    le32(header, e.crc);
    le32(header, static_cast<std::uint32_t>(e.size));
    le32(header, static_cast<std::uint32_t>(e.size));
    le16(header, static_cast<std::uint16_t>(e.name.size()));
    le16(header, 0);
    header += e.name;
    put(header);
    position += header.size();
    std::uint32_t again = 0;
    pass(e, true, again);
    if (again != e.crc) fail("catalog file changed while importing");
    position += e.size;
  }

  std::string central;
  for (const Entry& e : entries) {
    le32(central, 0x02014b50);
    le16(central, (3 << 8) | 20);  // made on Unix
    le16(central, 20);
    le16(central, all_ascii(e.name) ? 0 : 0x0800);
    le16(central, 0);
    le16(central, e.dos_time);
    le16(central, e.dos_date);
    le32(central, e.crc);
    le32(central, static_cast<std::uint32_t>(e.size));
    le32(central, static_cast<std::uint32_t>(e.size));
    le16(central, static_cast<std::uint16_t>(e.name.size()));
    le16(central, 0);
    le16(central, 0);
    le16(central, 0);
    le16(central, 0);
    le32(central, e.mode << 16);
    le32(central, e.offset);
    central += e.name;
  }
  std::string end;
  le32(end, 0x06054b50);
  le16(end, 0);
  le16(end, 0);
  le16(end, static_cast<std::uint16_t>(entries.size()));
  le16(end, static_cast<std::uint16_t>(entries.size()));
  le32(end, static_cast<std::uint32_t>(central.size()));
  le32(end, static_cast<std::uint32_t>(position));
  le16(end, 0);
  put(central);
  put(end);
  if (close(fd) != 0) {
    unlink(path.c_str());
    throw std::runtime_error("close " + path + ": " + std::strerror(errno));
  }
}

}  // namespace ext
