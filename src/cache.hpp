#pragma once

#include "query_graph.hpp"
#include "yaml.hpp"

#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

std::string jsonEncodeBindEntries(const std::vector<std::string> &entries);
std::string phpCacheBindString(const SqlValue &value);
std::string buildQueryCacheId(
    const std::string &sessionId,
    const std::string &hashAlgorithm,
    const RenderedScheduleQuery &query);

YamlNode buildCachedSqlValue(const CachedSqlResult &result);
YamlNode buildResultColumnValues(const CachedSqlResult &result);

} // namespace detail
} // namespace m2energetic
