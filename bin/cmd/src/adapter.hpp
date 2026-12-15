// Adapter dependency projection: an adapter that shares a space with another adapter names
// it in its metadata, and a bundle or host graph is resolved with those obligations written
// out as ordinary package requirements. Nothing is persisted or approved. The adapter
// metadata rules stay with this projection; the engine resolves the result.
#pragma once

#include <string>

#include "json.hpp"

namespace ext {

// manifests is an array of package manifests. Returns them with the share requirements the
// adapters among them declare for os/arch added. Throws std::runtime_error for an invalid
// declaration, an adapter that is not in the graph, or one that does not offer the space.
Json project_adapter_dependencies(const Json& manifests, const std::string& os, const std::string& arch);

// Whether the manifest declares adapter dependencies, so planning is needed even when its generic
// requirements are empty. Invalid metadata also needs planning: a decoder error must not bypass it.
bool has_dependency_declarations(const Json& manifest);

}  // namespace ext
