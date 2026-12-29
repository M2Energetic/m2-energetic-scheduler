#pragma once

#include "query_graph.hpp"
#include "redis_client.hpp"
#include "trigger_payload.hpp"

#include <chrono>
#include <map>
#include <string>

namespace m2energetic {
namespace detail {

struct PartCacheConfig {
    std::chrono::milliseconds saveInterval{20};
    std::chrono::milliseconds redisCacheLifetime{100000};
    bool debugSkipSavePartCache = false;
    bool logPrint = false;
};

class PartCachePublisher {
public:
    PartCachePublisher(
        RedisClient &redis,
        const TriggerPayload &payload,
        const PartCacheConfig &config);
    ~PartCachePublisher();

    PartCachePublisher(const PartCachePublisher &) = delete;
    PartCachePublisher &operator=(const PartCachePublisher &) = delete;

    void add(const std::string &cacheId, const CachedSqlResult &result);
    void flush(bool final = false);
    bool hasPendingData() const;
    int publishedPartCount() const;

private:
    RedisClient &redis;
    const TriggerPayload &payload;
    PartCacheConfig config;
    std::map<std::string, YamlNode> pending;
    int partNumber = 1;
    int publishedParts = 0;
    bool finalized = false;

    std::string redisKey(const std::string &suffix) const;
    YamlNode wrapValue(const CachedSqlResult &result, YamlNode value) const;
    static YamlNode bindTemplateNode(const CachedSqlResult &result);
};

std::string redisCacheKey(
    const std::string &prefix,
    const std::string &sessionId,
    const std::string &suffix);

} // namespace detail
} // namespace m2energetic
