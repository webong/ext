// The shape of a command: arguments in, an exit code out, and the streams it
// writes to. A stream that is a real OS handle says so, so a child can inherit it.
#pragma once

#include <functional>
#include <iosfwd>
#include <string>
#include <vector>

namespace ext {

struct Streams {
  std::ostream& out;
  std::ostream& err;
  // The descriptor behind out and err when they are the process's own streams,
  // else -1. A command that hands its output to a child uses these.
  int out_fd = -1;
  int err_fd = -1;
  int in_fd = -1;
};

using Args = std::vector<std::string>;
using RunFn = std::function<int(const Args&, Streams&)>;

}  // namespace ext
