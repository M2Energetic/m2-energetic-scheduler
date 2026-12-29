#include "trigger_payload.hpp"

#include "mysql_executor.hpp"
#include "value_access.hpp"
#include "text.hpp"
#include "trigger_context.hpp"

#include <charconv>
#include <set>
#include <stdexcept>

namespace m2energetic {
namespace detail {
namespace {

std::string requiredString(const YamlNode *payload, const char *key, const std::string &label)
{
    const YamlNode *value = yamlField(payload, key);
    if (value == nullptr || value->type == YamlNode::Type::Null) {
        throw std::runtime_error(label + " required");
    }
    std::string result = yamlString(value, label);
    if (result.empty()) {
        throw std::runtime_error(label + " must not be empty");
    }
    return result;
}

long requiredNonNegativeInteger(const YamlNode *payload, const char *key, const std::string &label)
{
    const YamlNode *node = yamlField(payload, key);
    if (node == nullptr || node->type == YamlNode::Type::Null) {
        throw std::runtime_error(label + " required");
    }
    const long value = yamlInteger(node, label);
    if (value < 0) {
        throw std::runtime_error(label + " must be greater than or equal to 0");
    }
    return value;
}

bool requiredBoolean(const YamlNode *payload, const char *key, const std::string &label)
{
    const YamlNode *node = yamlField(payload, key);
    if (node == nullptr || node->type == YamlNode::Type::Null) {
        throw std::runtime_error(label + " required");
    }
    return yamlBoolean(node, label);
}

std::string requiredStringValue(const YamlNode *payload, const char *key, const std::string &label)
{
    const YamlNode *node = yamlField(payload, key);
    if (node == nullptr || node->type == YamlNode::Type::Null) {
        throw std::runtime_error(label + " required");
    }
    return yamlString(node, label);
}

std::string normalizeTablePrefix(const std::string &tablePrefix)
{
    for (unsigned char value : tablePrefix) {
        const bool isLowercase = value >= 'a' && value <= 'z';
        const bool isUppercase = value >= 'A' && value <= 'Z';
        const bool isDigit = value >= '0' && value <= '9';
        if (!isLowercase && !isUppercase && !isDigit && value != '_') {
            throw std::runtime_error("invalid Magento table prefix");
        }
    }
    return tablePrefix;
}

void parseRedisAddress(
    const YamlNode *config,
    const std::string &label,
    std::string &address,
    std::string &network,
    int &port)
{
    const YamlNode *addrNode = yamlField(config, "addr");
    if (addrNode == nullptr || addrNode->type == YamlNode::Type::Null) {
        throw std::runtime_error(label + ".addr required");
    }
    address = trim(yamlString(addrNode, label + ".addr"));
    if (address.empty()) {
        throw std::runtime_error(label + ".addr must not be empty");
    }
    const YamlNode *portNode = yamlField(config, "port");
    if (portNode != nullptr && portNode->type == YamlNode::Type::Null) {
        throw std::runtime_error(label + ".port must be an integer");
    }
    if (portNode == nullptr) {
        // Go keeps addr untouched when the optional port key is absent. Split an
        // embedded host:port for the native Redis client, while preserving Unix paths.
        network = "tcp";
        port = 6379;
        if (!address.empty() && address.front() != '/') {
            const std::size_t separator = address.rfind(':');
            if (separator != std::string::npos && separator + 1 < address.size()) {
                const std::string suffix = address.substr(separator + 1);
                bool digits = true;
                for (char character : suffix) {
                    if (character < '0' || character > '9') {
                        digits = false;
                        break;
                    }
                }
                if (digits) {
                    long parsedPort = 0;
                    const auto result = std::from_chars(
                        suffix.data(), suffix.data() + suffix.size(), parsedPort);
                    if (result.ec == std::errc() && result.ptr == suffix.data() + suffix.size()
                        && parsedPort >= 0 && parsedPort <= 65535) {
                        address = address.substr(0, separator);
                        if (parsedPort == 0) {
                            network = "unix";
                            port = 0;
                        } else {
                            port = static_cast<int>(parsedPort);
                        }
                    }
                }
            }
        }
        return;
    }
    const long parsedPort = yamlInteger(portNode, label + ".port");
    if (parsedPort < 0 || parsedPort > 65535) {
        throw std::runtime_error(label + ".port must be greater than or equal to 0");
    }
    port = static_cast<int>(parsedPort);
    network = parsedPort == 0 ? "unix" : "tcp";
    if (port == 0) {
        return;
    }
    if (!address.empty() && address.front() != '/') {
        const std::size_t separator = address.rfind(':');
        if (separator != std::string::npos && separator + 1 < address.size()) {
            const std::string suffix = address.substr(separator + 1);
            bool digits = true;
            for (char character : suffix) {
                if (character < '0' || character > '9') {
                    digits = false;
                    break;
                }
            }
            if (digits) {
                address = address.substr(0, separator);
            }
        }
    }
}

bool isPayloadControlField(const std::string &name)
{
    // "session_id" is intentionally NOT a control field: Go's ParsePayload only
    // deletes it from the raw map when absent, so a present session_id stays in
    // ContextOverrides and ends up as a global input.
    static const std::set<std::string> controlFields = {
        "message_type",
        "schedule_type",
        "mysql_connection",
        "table_prefix",
        "redis_connection",
        "cookie_header",
        "CookieHeader",
        "http_cookie",
        "php_session_config",
        "website_id",
        "website_code",
        "store_id",
        "store_code",
        "full_action_name",
        "variation",
        "current_product_id",
        "cache_hash_algorithm",
        "is_cold_request",
        "is_tables_blacklist_enabled",
        "is_log_missed_queries",
    };
    return controlFields.find(name) != controlFields.end();
}

std::optional<std::string> runtimeScalar(const YamlNode *value, const std::string &label)
{
    if (value == nullptr || value->type == YamlNode::Type::Null) {
        return std::nullopt;
    }
    if (value->type == YamlNode::Type::Scalar) {
        return yamlScalarText(value);
    }
    throw std::runtime_error(label + " must contain only scalar values");
}

RuntimeInputValue runtimeOverride(const YamlNode *value, const std::string &label)
{
    if (value == nullptr || value->type != YamlNode::Type::Sequence) {
        return runtimeScalar(value, label);
    }
    std::vector<std::optional<std::string>> result;
    result.reserve(value->sequence.size());
    for (const YamlNode &entry : value->sequence) {
        result.push_back(runtimeScalar(&entry, label));
    }
    return result;
}

} // namespace

TriggerPayload parseTriggerPayload(const YamlNode *payload)
{
    if (payload == nullptr || payload->type != YamlNode::Type::Mapping) {
        throw std::runtime_error("trigger payload must be an object");
    }

    const YamlNode *messageType = yamlField(payload, "message_type");
    if (messageType == nullptr
        || messageType->type != YamlNode::Type::Scalar
        || messageType->value != "trigger") {
        throw std::runtime_error("trigger payload expects message_type=trigger");
    }

    TriggerPayload result;
    result.sessionId = requiredString(payload, "session_id", "session_id");
    result.scheduleType = trim(requiredString(payload, "schedule_type", "schedule_type"));
    if (result.scheduleType.empty()) {
        throw std::runtime_error("schedule_type must not be empty");
    }
    result.scheduleName = result.scheduleType == "default"
        ? std::string()
        : result.scheduleType;
    result.mysqlConnection = trim(requiredString(payload, "mysql_connection", "mysql_connection"));
    mysql::MysqlExecutor::parseConnectionString(result.mysqlConnection);
    const YamlNode *cacheHashAlgorithm = yamlField(payload, "cache_hash_algorithm");
    if (cacheHashAlgorithm == nullptr || cacheHashAlgorithm->type == YamlNode::Type::Null) {
        throw std::runtime_error("cache_hash_algorithm required");
    }
    result.cacheHashAlgorithm = trim(yamlString(cacheHashAlgorithm, "cache_hash_algorithm"));
    if (result.cacheHashAlgorithm.empty()) {
        result.cacheHashAlgorithm = "md5";
    } else if (result.cacheHashAlgorithm != "md5" && result.cacheHashAlgorithm != "xxh3") {
        throw std::runtime_error("cache_hash_algorithm must be md5 or xxh3");
    }
    result.tablePrefix = normalizeTablePrefix(trim(requiredStringValue(payload, "table_prefix", "table_prefix")));
    result.websiteId = requiredNonNegativeInteger(payload, "website_id", "website_id");
    result.websiteCode = requiredStringValue(payload, "website_code", "website_code");
    result.storeId = requiredNonNegativeInteger(payload, "store_id", "store_id");
    result.storeCode = requiredStringValue(payload, "store_code", "store_code");
    const YamlNode *fullActionNode = yamlField(payload, "full_action_name");
    if (fullActionNode == nullptr || fullActionNode->type == YamlNode::Type::Null) {
        throw std::runtime_error("full_action_name required");
    }
    if (fullActionNode->type != YamlNode::Type::Scalar
        || fullActionNode->scalarKind != YamlNode::ScalarKind::String) {
        throw std::runtime_error("full_action_name must be a string");
    }
    result.fullActionName = fullActionNode->value;
    if (result.fullActionName != "catalog_product_view") {
        throw std::runtime_error("unsupported full_action_name " + result.fullActionName);
    }
    result.isColdRequest = requiredBoolean(payload, "is_cold_request", "is_cold_request");
    result.isTablesBlacklistEnabled = requiredBoolean(
        payload, "is_tables_blacklist_enabled", "is_tables_blacklist_enabled");
    const YamlNode *isLogMissedQueries = yamlField(payload, "is_log_missed_queries");
    if (isLogMissedQueries != nullptr) {
        result.isLogMissedQueries = yamlBoolean(isLogMissedQueries, "is_log_missed_queries");
    }

    const YamlNode *redisConfig = yamlField(payload, "redis_connection");
    if (redisConfig == nullptr || redisConfig->type == YamlNode::Type::Null) {
        throw std::runtime_error("redis_connection required");
    }
    {
        if (redisConfig->type != YamlNode::Type::Mapping) {
            throw std::runtime_error("redis_connection must be an object");
        }
        RedisConnection connection;
        parseRedisAddress(
            redisConfig,
            "redis_connection",
            connection.address,
            connection.network,
            connection.port);
        const YamlNode *password = yamlField(redisConfig, "password");
        if (password != nullptr && password->type != YamlNode::Type::Null) {
            connection.password = yamlString(password, "redis_connection.password");
        }
        const YamlNode *database = yamlField(redisConfig, "database");
        if (database == nullptr || database->type == YamlNode::Type::Null) {
            throw std::runtime_error("redis_connection.database required");
        }
        connection.database = yamlInteger(database, "redis_connection.database");
        if (connection.database < 0) {
            throw std::runtime_error("redis_connection.database must be greater than or equal to 0");
        }
        const YamlNode *prefix = yamlField(redisConfig, "prefix");
        if (prefix == nullptr || prefix->type == YamlNode::Type::Null) {
            throw std::runtime_error("redis_connection.prefix required");
        }
        result.redisCachePrefix = yamlString(prefix, "redis_connection.prefix");
        result.redisConnection = std::move(connection);
    }

    const YamlNode *variation = yamlField(payload, "variation");
    if (variation != nullptr) {
        result.variation = trim(yamlString(variation, "variation"));
        if (result.variation.empty()) {
            throw std::runtime_error("variation must not be empty");
        }
    }

    const YamlNode *currentProductId = yamlField(payload, "current_product_id");
    if (currentProductId != nullptr && currentProductId->type != YamlNode::Type::Null) {
        const long value = yamlInteger(currentProductId, "current_product_id");
        if (value <= 0) {
            throw std::runtime_error("current_product_id must be greater than 0");
        }
        result.currentProductId = value;
    }

    for (const char *cookieKey : {"cookie_header", "CookieHeader", "http_cookie"}) {
        const YamlNode *cookieHeader = yamlField(payload, cookieKey);
        if (cookieHeader == nullptr) {
            continue;
        }
        if (cookieHeader->type != YamlNode::Type::Scalar
            || cookieHeader->scalarKind != YamlNode::ScalarKind::String) {
            throw std::runtime_error(std::string(cookieKey) + " must be a string");
        }
        result.cookieHeader = yamlString(cookieHeader, cookieKey);
        break;
    }

    const YamlNode *sessionConfig = yamlField(payload, "php_session_config");
    if (sessionConfig != nullptr) {
        if (sessionConfig->type != YamlNode::Type::Mapping) {
            throw std::runtime_error("php_session_config must be an object");
        }

        SessionConnection connection;
        connection.saveHandler = yamlString(
            yamlField(sessionConfig, "save_handler"),
            "php_session_config.save_handler");
        if (connection.saveHandler == "files") {
            connection.savePath = trim(yamlString(
                yamlField(sessionConfig, "save_path"),
                "php_session_config.save_path"));
            if (connection.savePath.empty()) {
                throw std::runtime_error("php_session_config.save_path must not be empty");
            }
        } else if (connection.saveHandler == "redis") {
            int parsedPort = 6379;
            parseRedisAddress(
                sessionConfig,
                "php_session_config",
                connection.address,
                connection.network,
                parsedPort);
            connection.port = parsedPort;
            const YamlNode *password = yamlField(sessionConfig, "password");
            if (password != nullptr && password->type != YamlNode::Type::Null) {
                connection.password = yamlString(password, "php_session_config.password");
            }
            const YamlNode *database = yamlField(sessionConfig, "database");
            if (database == nullptr || database->type == YamlNode::Type::Null) {
                throw std::runtime_error("php_session_config.database required");
            }
            connection.database = yamlInteger(database, "php_session_config.database");
            if (connection.database < 0) {
                throw std::runtime_error("php_session_config.database must be greater than or equal to 0");
            }
        } else {
            throw std::runtime_error(
                "unsupported php_session_config.save_handler " + connection.saveHandler);
        }
        connection.cookieHeader = result.cookieHeader;
        result.sessionConnection = std::move(connection);
    }

    for (const auto &entry : payload->mapping) {
        if (isPayloadControlField(entry.first)) {
            continue;
        }
        result.contextOverrides.emplace(entry.first, runtimeOverride(&entry.second, entry.first));
    }

    applyWebsiteStoreOverrides(result);
    return result;
}

} // namespace detail
} // namespace m2energetic
