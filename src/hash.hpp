#pragma once

#include <string>

namespace m2energetic {
namespace detail {

std::string normalizeCacheHashAlgorithm(const std::string &value);
std::string hashStringHex(const std::string &value, const std::string &algorithm);
std::string sha256Hex(const std::string &value);

} // namespace detail
} // namespace m2energetic
