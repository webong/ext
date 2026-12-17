// Test tool for tests/e2e_library.sh: the library code ext uses to read archives and bring in a
// pinned library, run against a local origin that only the given CA file vouches for.
//   library_tool gunzip <in.gz> <out>
//   library_tool list <in.tar.gz> [root]
//   library_tool fetch <citation> <dir> <ca-file> <drivers,...> <targets,...> [cache]
//   library_tool shared <citation> <dir> <ca-file> <target> [cache [offline]]
#include <fstream>
#include <iostream>
#include <sstream>

#include "citation.hpp"
#include "fetchlib.hpp"
#include "fsutil.hpp"
#include "targz.hpp"

namespace {

std::vector<std::string> split(const std::string& text) {
  std::vector<std::string> out;
  std::stringstream ss(text);
  std::string item;
  while (std::getline(ss, item, ',')) out.push_back(item);
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  using namespace ext;
  if (argc < 2) return 2;
  const std::string mode = argv[1];
  try {
    if (mode == "gunzip" && argc == 4) {
      const std::string data = gunzip(read_bounded(argv[2], 1ull << 30), 1ull << 32);
      std::ofstream(argv[3], std::ios::binary) << data;
    } else if (mode == "list" && argc >= 3) {
      for (const auto& [name, data] : read_targz(read_bounded(argv[2], 1ull << 30), argc > 3 ? argv[3] : ""))
        std::cout << name << ' ' << data.size() << '\n';
    } else if (mode == "fetch" && argc >= 7) {
      FetchOptions o;
      o.citation = read_citation(argv[2]);
      o.dir = argv[3];
      o.downloads.ca_file = argv[4];
      o.downloads.timeout_seconds = 20;
      o.drivers = split(argv[5]);
      o.targets = split(argv[6]);
      if (argc > 7) o.cache = argv[7];
      fetch_library(o);
    } else if (mode == "shared" && argc >= 6) {
      SharedOptions o;
      o.citation = read_citation(argv[2]);
      o.dir = argv[3];
      o.downloads.ca_file = argv[4];
      o.downloads.timeout_seconds = 20;
      o.target = argv[5];
      if (argc > 6) o.cache = argv[6];
      o.offline = argc > 7;
      std::cout << shared_library(o) << '\n';
    } else {
      std::cerr << "usage: library_tool gunzip|list|fetch|shared ...\n";
      return 2;
    }
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
  return 0;
}
