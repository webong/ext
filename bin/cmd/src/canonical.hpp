// The documents ext writes, in a fixed member order with empty optional members omitted and
// map keys sorted, so a package sealed twice has the same bytes and therefore the same digests
// and default revision.
#pragma once

#include "json.hpp"

namespace ext {

// A runtime descriptor ({apiVersion, identity, contracts, reverse?}) in canonical form.
Json descriptor_wire(const Json& descriptor);
// A list of contracts with their operations.
Json contracts_wire(const Json& contracts);
// An ext.io/v1 package manifest in canonical form. Members the model does not know are
// dropped: validate the manifest first.
Json manifest_wire(const Json& manifest);

}  // namespace ext
