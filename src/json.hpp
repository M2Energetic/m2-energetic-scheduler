#pragma once

#include "yaml.hpp"

#include <string>

namespace m2energetic {
namespace detail {

YamlNode parseJson(const std::string &source, const std::string &path = "<json>");
std::string encodeJson(const YamlNode &value);

} // namespace detail
} // namespace m2energetic
