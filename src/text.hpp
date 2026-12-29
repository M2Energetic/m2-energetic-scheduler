#pragma once

#include <cstddef>
#include <string>

namespace m2energetic {
namespace detail {

std::string trim(const std::string &value);
bool startsWith(const std::string &value, std::size_t offset, const char *prefix);

} // namespace detail
} // namespace m2energetic
