#include "text.hpp"

#include <algorithm>

namespace ext {

namespace {
// Width in characters: a UTF-8 continuation byte adds nothing.
std::size_t width(const std::string& s) {
  std::size_t n = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80) ++n;
  }
  return n;
}
}  // namespace

std::string format_table(const std::vector<Row>& rows) {
  std::size_t columns = 0;
  for (const Row& r : rows) columns = std::max(columns, r.size());
  std::vector<std::size_t> widths(columns, 0);
  for (const Row& r : rows) {
    for (std::size_t i = 0; i + 1 < r.size(); ++i) widths[i] = std::max(widths[i], width(r[i]) + 2);
  }
  std::string out;
  for (const Row& r : rows) {
    for (std::size_t i = 0; i < r.size(); ++i) {
      out += r[i];
      if (i + 1 < r.size()) out.append(widths[i] - width(r[i]), ' ');
    }
    out += '\n';
  }
  return out;
}

}  // namespace ext
