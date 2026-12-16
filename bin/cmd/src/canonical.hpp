// The runtime descriptor ext presents, in a fixed member order with empty optional members
// omitted. The canonical package manifest is lib/pledge's (package_seal).
#pragma once

#include "json.hpp"

namespace ext {

// A runtime descriptor ({apiVersion, identity, contracts, reverse?}) in canonical form.
Json descriptor_wire(const Json& descriptor);
// A list of contracts with their operations.
Json contracts_wire(const Json& contracts);

}  // namespace ext
