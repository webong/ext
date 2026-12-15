// Test tool for tests/e2e_download.sh: downloads a URL with the same code ext uses,
// trusting only the given CA file (the test server's own certificate).
//   download_tool <url> <destination> [ca-file [max-bytes]]
#include <cstdlib>
#include <iostream>

#include "download.hpp"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: download_tool <url> <destination> [ca-file [max-bytes]]\n";
    return 2;
  }
  ext::DownloadOptions options;
  if (argc > 3) options.ca_file = argv[3];
  options.timeout_seconds = 20;
  try {
    ext::download(argv[1], argv[2], argc > 4 ? std::strtoull(argv[4], nullptr, 10) : ext::kMaxArchiveBytes, options);
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
  return 0;
}
