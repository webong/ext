// Plain-text table layout matching Go's text/tabwriter as ext uses it
// (min width 0, padding 2, spaces): cells are padded to the widest in their
// column; the last cell of a row is left alone.
#pragma once

#include <string>
#include <vector>

namespace ext {

using Row = std::vector<std::string>;
std::string format_table(const std::vector<Row>& rows);

}  // namespace ext
