// SHA-256 of a string, as lowercase hex. For the small documents ext pins
// itself (a source's index, a bundle); archives and packages are digested by the engine.
#pragma once

#include <string>

namespace ext {
std::string sha256_hex(const std::string& data);
}
