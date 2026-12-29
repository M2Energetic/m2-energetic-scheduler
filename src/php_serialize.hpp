#pragma once

#include "yaml.hpp"

#include <string>

namespace m2energetic {
namespace detail {

// Serializes a value in the PHP serialize() format used by the Go scheduler's
// Redis part cache. Mapping keys are emitted in sorted order so the output is
// deterministic across processes.
std::string serializePhpValue(const YamlNode &value);

} // namespace detail
} // namespace m2energetic
