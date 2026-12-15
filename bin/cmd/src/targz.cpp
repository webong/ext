#include "targz.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "fsutil.hpp"

namespace ext {

namespace {

[[noreturn]] void fail(const std::string& message) { throw TarGzError(message); }

std::uint32_t crc32_update(std::uint32_t crc, const unsigned char* p, std::size_t n) {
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

// A canonical Huffman code (RFC 1951): the count of codes per length and the symbols
// in code order, decoded bit by bit.
struct Huffman {
  std::array<std::uint16_t, 16> count{};
  std::vector<std::uint16_t> symbol;
  void build(const std::uint8_t* lengths, std::size_t n) {
    count.fill(0);
    for (std::size_t i = 0; i < n; ++i) ++count[lengths[i]];
    symbol.assign(n, 0);
    std::array<std::uint16_t, 16> offset{};
    for (int len = 1; len < 15; ++len) offset[len + 1] = static_cast<std::uint16_t>(offset[len] + count[len]);
    for (std::size_t i = 0; i < n; ++i) {
      if (lengths[i]) symbol[offset[lengths[i]]++] = static_cast<std::uint16_t>(i);
    }
  }
};

class Inflater {
 public:
  Inflater(const unsigned char* in, std::size_t size, std::string& out, std::uint64_t limit)
      : in_(in), size_(size), out_(out), limit_(limit) {}

  // Inflates one deflate stream; returns the number of input bytes consumed.
  std::size_t run() {
    bool last = false;
    while (!last) {
      last = bits(1) != 0;
      switch (bits(2)) {
        case 0: stored(); break;
        case 1: fixed(); break;
        case 2: dynamic(); break;
        default: fail("flate: corrupt input");
      }
    }
    return pos_;
  }

 private:
  const unsigned char* in_;
  std::size_t size_;
  std::string& out_;
  std::uint64_t limit_;
  std::size_t pos_ = 0;
  std::uint32_t bitbuf_ = 0;
  int bitcnt_ = 0;

  std::uint32_t bits(int need) {
    std::uint32_t value = bitbuf_;
    while (bitcnt_ < need) {
      if (pos_ >= size_) fail("unexpected EOF");
      value |= static_cast<std::uint32_t>(in_[pos_++]) << bitcnt_;
      bitcnt_ += 8;
    }
    bitbuf_ = value >> need;
    bitcnt_ -= need;
    return value & ((1u << need) - 1);
  }

  int decode(const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len) {
      code |= static_cast<int>(bits(1));
      const int count = h.count[len];
      if (code - count < first) return h.symbol[index + (code - first)];
      index += count;
      first += count;
      first <<= 1;
      code <<= 1;
    }
    fail("flate: corrupt input");
  }

  void put(char c) {
    if (out_.size() >= limit_) fail("inflated data exceeds the limit");
    out_.push_back(c);
  }

  void stored() {
    bitbuf_ = 0;
    bitcnt_ = 0;
    if (pos_ + 4 > size_) fail("unexpected EOF");
    const unsigned len = in_[pos_] | (in_[pos_ + 1] << 8);
    const unsigned nlen = in_[pos_ + 2] | (in_[pos_ + 3] << 8);
    pos_ += 4;
    if ((len ^ 0xFFFF) != nlen) fail("flate: corrupt input");
    if (pos_ + len > size_) fail("unexpected EOF");
    if (out_.size() + len > limit_) fail("inflated data exceeds the limit");
    out_.append(reinterpret_cast<const char*>(in_ + pos_), len);
    pos_ += len;
  }

  void codes(const Huffman& lit, const Huffman& dist) {
    static const std::uint16_t lbase[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                          31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const std::uint16_t lext[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const std::uint16_t dbase[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                          193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const std::uint16_t dext[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
      int symbol = decode(lit);
      if (symbol < 256) {
        put(static_cast<char>(symbol));
      } else if (symbol == 256) {
        return;
      } else {
        symbol -= 257;
        if (symbol >= 29) fail("flate: corrupt input");
        const unsigned len = lbase[symbol] + bits(lext[symbol]);
        const int d = decode(dist);
        if (d >= 30) fail("flate: corrupt input");
        const std::size_t distance = dbase[d] + bits(dext[d]);
        if (distance > out_.size()) fail("flate: corrupt input");
        if (out_.size() + len > limit_) fail("inflated data exceeds the limit");
        for (unsigned i = 0; i < len; ++i) out_.push_back(out_[out_.size() - distance]);
      }
    }
  }

  void fixed() {
    static const Huffman lit = [] {
      std::uint8_t l[288];
      int i = 0;
      for (; i < 144; ++i) l[i] = 8;
      for (; i < 256; ++i) l[i] = 9;
      for (; i < 280; ++i) l[i] = 7;
      for (; i < 288; ++i) l[i] = 8;
      Huffman h;
      h.build(l, 288);
      return h;
    }();
    static const Huffman dist = [] {
      std::uint8_t l[30];
      std::memset(l, 5, sizeof l);
      Huffman h;
      h.build(l, 30);
      return h;
    }();
    codes(lit, dist);
  }

  void dynamic() {
    static const std::uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int nlen = static_cast<int>(bits(5)) + 257;
    const int ndist = static_cast<int>(bits(5)) + 1;
    const int ncode = static_cast<int>(bits(4)) + 4;
    if (nlen > 286 || ndist > 30) fail("flate: corrupt input");
    std::uint8_t lengths[320] = {};
    for (int i = 0; i < ncode; ++i) lengths[order[i]] = static_cast<std::uint8_t>(bits(3));
    Huffman lencode;
    lencode.build(lengths, 19);
    int index = 0;
    std::uint8_t all[320] = {};
    while (index < nlen + ndist) {
      int symbol = decode(lencode);
      if (symbol < 16) {
        all[index++] = static_cast<std::uint8_t>(symbol);
      } else {
        int len = 0, repeat;
        if (symbol == 16) {
          if (index == 0) fail("flate: corrupt input");
          len = all[index - 1];
          repeat = 3 + static_cast<int>(bits(2));
        } else if (symbol == 17) {
          repeat = 3 + static_cast<int>(bits(3));
        } else {
          repeat = 11 + static_cast<int>(bits(7));
        }
        if (index + repeat > nlen + ndist) fail("flate: corrupt input");
        while (repeat--) all[index++] = static_cast<std::uint8_t>(len);
      }
    }
    if (all[256] == 0) fail("flate: corrupt input");
    Huffman lit, dist;
    lit.build(all, nlen);
    dist.build(all + nlen, ndist);
    codes(lit, dist);
  }
};

std::uint32_t le32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24); }

}  // namespace

std::string gunzip(const std::string& data, std::uint64_t limit) {
  const auto* in = reinterpret_cast<const unsigned char*>(data.data());
  const std::size_t size = data.size();
  std::string out;
  std::size_t pos = 0;
  bool any = false;
  while (pos < size) {
    if (size - pos < 10 || in[pos] != 0x1f || in[pos + 1] != 0x8b) {
      fail(size - pos < 2 ? "unexpected EOF" : "gzip: invalid header");
    }
    if (in[pos + 2] != 8) fail("gzip: invalid header");
    const unsigned flags = in[pos + 3];
    std::size_t p = pos + 10;
    if (flags & 4) {
      if (p + 2 > size) fail("unexpected EOF");
      p += 2 + (in[p] | (in[p + 1] << 8));
    }
    for (unsigned bit : {8u, 16u}) {
      if (flags & bit) {
        while (p < size && in[p]) ++p;
        ++p;
      }
    }
    if (flags & 2) p += 2;
    if (p > size) fail("unexpected EOF");
    const std::size_t before = out.size();
    Inflater inflater(in + p, size - p, out, limit);
    p += inflater.run();
    if (p + 8 > size) fail("unexpected EOF");
    const std::uint32_t crc = crc32_update(0, reinterpret_cast<const unsigned char*>(out.data()) + before, out.size() - before);
    if (le32(in + p) != crc || le32(in + p + 4) != static_cast<std::uint32_t>(out.size() - before)) {
      fail("gzip: invalid checksum");
    }
    pos = p + 8;
    any = true;
  }
  if (!any) fail("EOF");
  return out;
}

bool local_path(const std::string& p) {
  if (p.empty() || p.find('\\') != std::string::npos || p.find('\0') != std::string::npos || p[0] == '/') return false;
  const std::string clean = clean_path(p);
  return clean == p && clean != "." && clean != ".." && clean.rfind("../", 0) != 0;
}

namespace {

std::string field(const char* p, std::size_t n) {
  std::size_t len = 0;
  while (len < n && p[len]) ++len;
  return std::string(p, len);
}

bool numeric(const char* p, std::size_t n, std::uint64_t& value) {
  const auto* u = reinterpret_cast<const unsigned char*>(p);
  if (u[0] & 0x80) {  // base-256, big endian
    if (u[0] & 0x40) return false;  // negative
    value = u[0] & 0x3f;
    for (std::size_t i = 1; i < n; ++i) {
      if (value >> 55) return false;
      value = (value << 8) | u[i];
    }
    return true;
  }
  std::size_t i = 0;
  while (i < n && (p[i] == ' ' || p[i] == '\0')) ++i;
  value = 0;
  bool digits = false;
  for (; i < n && p[i] >= '0' && p[i] <= '7'; ++i) {
    value = value * 8 + (p[i] - '0');
    digits = true;
  }
  for (; i < n; ++i) {
    if (p[i] != ' ' && p[i] != '\0') return false;
  }
  if (!digits) value = 0;
  return true;
}

// The records of a pax extended header: "<len> <key>=<value>\n".
std::map<std::string, std::string> pax_records(const std::string& body) {
  std::map<std::string, std::string> out;
  std::size_t pos = 0;
  while (pos < body.size()) {
    const std::size_t space = body.find(' ', pos);
    if (space == std::string::npos) fail("archive/tar: invalid PAX header");
    std::size_t len = 0;
    for (std::size_t i = pos; i < space; ++i) {
      if (body[i] < '0' || body[i] > '9') fail("archive/tar: invalid PAX header");
      len = len * 10 + (body[i] - '0');
    }
    if (len < space - pos + 2 || pos + len > body.size() || body[pos + len - 1] != '\n') {
      fail("archive/tar: invalid PAX header");
    }
    const std::string record = body.substr(space + 1, pos + len - 1 - (space + 1));
    const std::size_t eq = record.find('=');
    if (eq == std::string::npos) fail("archive/tar: invalid PAX header");
    out[record.substr(0, eq)] = record.substr(eq + 1);
    pos += len;
  }
  return out;
}

}  // namespace

std::map<std::string, std::string> read_targz(const std::string& data, const std::string& root, const TarLimits& limits) {
  const std::string tar = gunzip(data, 4ull << 30);
  std::map<std::string, std::string> files;
  std::size_t pos = 0;
  std::string long_name;
  std::map<std::string, std::string> pax;
  int zero_blocks = 0;
  while (pos < tar.size()) {
    if (pos + 512 > tar.size()) fail("unexpected EOF");
    const char* h = tar.data() + pos;
    if (std::all_of(h, h + 512, [](char c) { return c == 0; })) {
      pos += 512;
      if (++zero_blocks == 2) break;
      continue;
    }
    zero_blocks = 0;
    std::uint64_t sum = 0, want = 0;
    for (int i = 0; i < 512; ++i) {
      const auto c = static_cast<unsigned char>(h[i]);
      sum += (i >= 148 && i < 156) ? ' ' : c;
    }
    if (!numeric(h + 148, 8, want) || want != sum) fail("archive/tar: invalid tar header");
    std::uint64_t size = 0;
    if (!numeric(h + 124, 12, size)) fail("archive/tar: invalid tar header");
    const char type = h[156] ? h[156] : '0';
    std::string name = field(h, 100);
    if (std::memcmp(h + 257, "ustar", 5) == 0) {
      const std::string prefix = field(h + 345, 155);
      if (!prefix.empty()) name = prefix + "/" + name;
    }
    pos += 512;
    const std::uint64_t padded = (size + 511) / 512 * 512;
    if (pos + size > tar.size()) fail("unexpected EOF");
    const std::string body = tar.substr(pos, size);
    pos = std::min<std::uint64_t>(tar.size(), pos + padded);
    if (type == 'x') {
      for (auto& [k, v] : pax_records(body)) pax[k] = v;
      continue;
    }
    if (type == 'g') continue;
    if (type == 'L') {
      long_name = field(body.data(), body.size());
      continue;
    }
    if (!long_name.empty()) name = long_name;
    if (auto it = pax.find("path"); it != pax.end()) name = it->second;
    long_name.clear();
    pax.clear();

    std::string entry = name;
    if (entry.rfind("./", 0) == 0) entry = entry.substr(2);
    while (!entry.empty() && entry.back() == '/') entry.pop_back();
    if (entry.empty() || entry == ".") continue;
    if (!local_path(entry)) fail("archive path \"" + name + "\" leaves the archive");
    if (type == '5') continue;
    if (type == '2') continue;  // the libraries' version links; every file a driver needs is a regular file
    if (type != '0' && type != '7') fail("archive entry \"" + name + "\" is not a regular file");
    if (!root.empty()) {
      if (entry.rfind(root + "/", 0) != 0) continue;
      entry = entry.substr(root.size() + 1);
    }
    if (files.size() >= limits.files) fail("more than " + std::to_string(limits.files) + " files");
    if (size > limits.file_bytes) fail(name + " is larger than " + std::to_string(limits.file_bytes) + " bytes");
    files[entry] = body.substr(0, size);
  }
  return files;
}

}  // namespace ext
