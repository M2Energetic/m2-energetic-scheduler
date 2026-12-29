#pragma once

#include <cstddef>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "value_access.hpp"
#include "snapshot.hpp"

namespace m2energetic {
namespace detail {

std::unordered_map<std::string, Placeholder> parsePlaceholders(
    const YamlNode *value, std::vector<Placeholder> &placeholders, long queryIndex);
void scanSqlRange(
    const std::string &sql,
    std::size_t begin,
    std::size_t end,
    bool quoted,
    const std::unordered_map<std::string, Placeholder> &placeholders,
    const std::set<std::string> &bindNames,
    std::vector<CompiledSqlToken> &tokens,
    long queryIndex);

} // namespace detail
} // namespace m2energetic
