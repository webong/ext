// Generating a typed Go binding of a C library from the description of its interface
// (lib/plugin/interface.json, served by the library's describe operation). The output is
// what ext bundle bind writes: a type per kind of object, a method per operation, a struct of
// handlers per object's events and struct types where the JSON Schemas name properties.
// It knows no library: whatever a description says is what it generates.
#pragma once

#include <stdexcept>
#include <string>

#include "json.hpp"

namespace ext {

struct BindError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct BindOptions {
  std::string package;  // the Go package name of the generated file
  std::string source;   // where the description came from, for the header
};

// The formatted Go source of a binding of description. Throws BindError.
std::string generate_binding(const Json& description, const BindOptions& options);

}  // namespace ext
