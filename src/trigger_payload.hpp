#pragma once

#include "concept_materializer.hpp"

#include "yaml.hpp"

#include <optional>
#include <string>

namespace m2energetic {
namespace detail {

struct SessionConnection {
    std::string saveHandler;
    std::string network;
    std::string address;
    std::string password;
    long port = 0;
    long database = 0;
    std::string savePath;
    std::string cookieHeader;
};

struct RedisConnection {
    std::string network;
    std::string address;
    int port = 6379;
    std::string password;
    long database = 0;
};

struct TriggerPayload {
    std::string sessionId;
    std::string scheduleType;
    std::string variation;
    std::string mysqlConnection;
    std::string cacheHashAlgorithm;
    std::string tablePrefix;
    std::string websiteCode;
    std::string storeCode;
    std::string fullActionName;
    std::string cookieHeader;
    long websiteId = 0;
    long storeId = 0;
    std::optional<long> currentProductId;
    bool isColdRequest = false;
    bool isTablesBlacklistEnabled = false;
    bool isLogMissedQueries = false;
    std::optional<RedisConnection> redisConnection;
    std::string redisCachePrefix;
    RuntimeInputMap contextOverrides;
    std::optional<SessionConnection> sessionConnection;
    std::string scheduleName;
};

TriggerPayload parseTriggerPayload(const YamlNode *payload);

} // namespace detail
} // namespace m2energetic
