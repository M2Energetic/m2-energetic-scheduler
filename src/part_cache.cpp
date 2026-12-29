#include "part_cache.hpp"

#include "cache.hpp"
#include "log.hpp"
#include "php_serialize.hpp"
#include "text.hpp"

#include <algorithm>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

YamlNode stringNode(const std::string &value)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = YamlNode::ScalarKind::String;
    node.value = value;
    return node;
}

YamlNode boolNode(bool value)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = YamlNode::ScalarKind::Bool;
    node.value = value ? "true" : "false";
    return node;
}

YamlNode integerNode(long long value)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = YamlNode::ScalarKind::Integer;
    node.value = std::to_string(value);
    return node;
}

YamlNode stringListNode(const std::vector<std::string> &values)
{
    YamlNode node;
    node.type = YamlNode::Type::Sequence;
    node.sequence.reserve(values.size());
    for (const std::string &value : values) {
        node.sequence.push_back(stringNode(value));
    }
    return node;
}

} // namespace

std::string redisCacheKey(
    const std::string &prefix,
    const std::string &sessionId,
    const std::string &suffix)
{
    std::string key = "m2nrgtc_" + sessionId + "_" + suffix;
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });
    return prefix + key;
}

PartCachePublisher::PartCachePublisher(
    RedisClient &redisClient,
    const TriggerPayload &triggerPayload,
    const PartCacheConfig &cacheConfig)
    : redis(redisClient)
    , payload(triggerPayload)
    , config(cacheConfig)
{
}

PartCachePublisher::~PartCachePublisher()
{
}

bool PartCachePublisher::hasPendingData() const
{
    return !pending.empty();
}

int PartCachePublisher::publishedPartCount() const
{
    return publishedParts;
}

YamlNode PartCachePublisher::bindTemplateNode(const CachedSqlResult &result)
{
    YamlNode node;
    node.type = YamlNode::Type::Mapping;
    for (const auto &entry : result.bindTemplate) {
        YamlNode pair;
        pair.type = YamlNode::Type::Sequence;
        pair.sequence.push_back(stringNode(entry.second.type));
        if (entry.second.type == "constant") {
            const std::string &type = entry.second.constantType;
            if (type == "bool") {
                pair.sequence.push_back(boolNode(entry.second.value == "true"));
            } else if (type == "integer") {
                pair.sequence.push_back(integerNode(std::stoll(entry.second.value)));
            } else if (type == "float") {
                YamlNode value = stringNode(entry.second.value);
                value.scalarKind = YamlNode::ScalarKind::Float;
                pair.sequence.push_back(std::move(value));
            } else if (type == "null") {
                pair.sequence.push_back(YamlNode{});
            } else {
                pair.sequence.push_back(stringNode(entry.second.value));
            }
        } else {
            pair.sequence.push_back(stringNode(entry.second.value));
        }
        node.mapping.emplace_back(entry.first, std::move(pair));
    }
    return node;
}

YamlNode PartCachePublisher::wrapValue(const CachedSqlResult &result, YamlNode value) const
{
    if (!payload.isTablesBlacklistEnabled && !payload.isLogMissedQueries) {
        return value;
    }
    YamlNode wrapped;
    wrapped.type = YamlNode::Type::Mapping;
    wrapped.mapping.emplace_back("cache_value", std::move(value));
    if (payload.isTablesBlacklistEnabled) {
        wrapped.mapping.emplace_back("all_tables", stringListNode(result.allTables));
    }
    if (payload.isLogMissedQueries) {
        wrapped.mapping.emplace_back("sql_template", stringNode(result.sqlTemplate));
        wrapped.mapping.emplace_back("bind_template", bindTemplateNode(result));
    }
    return wrapped;
}

void PartCachePublisher::add(const std::string &cacheId, const CachedSqlResult &result)
{
    if (cacheId.empty()) {
        return;
    }
    pending[cacheId] = wrapValue(result, buildCachedSqlValue(result));
}

void PartCachePublisher::flush(bool final)
{
    if (!final && pending.empty()) {
        return;
    }
    if (final) {
        YamlNode node;
        node.type = YamlNode::Type::Scalar;
        node.scalarKind = YamlNode::ScalarKind::Bool;
        node.value = "true";
        pending["__no_more_data__"] = std::move(node);
    }

    if (!config.debugSkipSavePartCache) {
        YamlNode part;
        part.type = YamlNode::Type::Mapping;
        part.mapping.reserve(pending.size());
        for (const auto &entry : pending) {
            part.mapping.push_back(entry);
        }
        const std::string dataKey = redisCacheKey(
            payload.redisCachePrefix,
            payload.sessionId,
            "part_data_" + std::to_string(partNumber));
        const long long lifetime = config.redisCacheLifetime.count();
        if (config.logPrint) {
            logLine("Saving redis cache at " + dataKey);
        }
        redis.set(dataKey, serializePhpValue(part), lifetime);
        if (config.logPrint) {
            logLine("Saved redis cache at " + dataKey);
        }

        const std::string versionKey = redisCacheKey(
            payload.redisCachePrefix,
            payload.sessionId,
            "part_data_version");
        if (config.logPrint) {
            logLine("Saving redis cache at " + versionKey);
        }
        redis.set(versionKey, serializePhpValue(integerNode(partNumber)), lifetime);
        if (config.logPrint) {
            logLine("Saved redis cache at " + versionKey);
        }
    }
    pending.clear();
    ++partNumber;
    ++publishedParts;
    if (final) {
        finalized = true;
    }
}

} // namespace detail
} // namespace m2energetic
