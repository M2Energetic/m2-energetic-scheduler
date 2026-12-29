#include "php_session_reader.hpp"

#include "mysql_executor.hpp"
#include "redis_client.hpp"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

constexpr std::size_t MaxSessionDataSize = 32 * 1024 * 1024;
constexpr std::size_t MaxDecodedSessionDataSize = 64 * 1024 * 1024;
constexpr const char *SessionKeyPrefix = "sess_";

std::optional<std::string> readRedisSessionData(
    const SessionConnection &connection,
    const std::string &sessionId)
{
    RedisClientOptions options;
    options.network = connection.network.empty() ? "tcp" : connection.network;
    options.address = connection.address;
    options.port = static_cast<int>(connection.port);
    options.password = connection.password;
    options.database = static_cast<int>(connection.database);
    RedisClient redis(std::move(options));
    redis.connect();
    const std::string key = std::string(SessionKeyPrefix) + sessionId;
    return redis.hget(key, "data");
}

std::optional<std::string> readFileSessionData(
    const SessionConnection &connection,
    const std::string &sessionId)
{
    const std::filesystem::path path = std::filesystem::path(connection.savePath)
        / (std::string(SessionKeyPrefix) + sessionId);
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        if (!std::filesystem::exists(path)) {
            return std::nullopt;
        }
        throw std::runtime_error("could not read PHP session file");
    }

    const std::istreambuf_iterator<char> begin(input);
    const std::istreambuf_iterator<char> end;
    std::string data(begin, end);
    if (data.size() > MaxSessionDataSize) {
        throw std::runtime_error("customer session data exceeds the supported size");
    }
    return data;
}

std::string decodeRedisSessionData(const std::string &data)
{
    return decodePhpSessionData(data);
}

std::optional<std::string> sessionIdFromCookieHeader(const std::string &cookieHeader, const std::string &sessionCookieName)
{
    static_cast<void>(sessionCookieName);
    return phpSessionIdFromCookieHeader(cookieHeader);
}

bool isSafeSessionId(const std::string &sessionId)
{
    return isSafePhpSessionId(sessionId);
}

std::optional<long> integerValue(const SerializedScalar *scalar)
{
    if (scalar == nullptr || !scalar->value.has_value()) {
        return std::nullopt;
    }
    if (scalar->type != 'i' && scalar->type != 's') {
        return std::nullopt;
    }
    long value = 0;
    const std::string &text = *scalar->value;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return value;
}

std::optional<std::string> stringValue(const SerializedScalar *scalar)
{
    if (scalar == nullptr || scalar->type != 's' || !scalar->value.has_value()) {
        return std::nullopt;
    }
    const std::string &value = *scalar->value;
    const auto first = std::find_if_not(value.begin(), value.end(), [](unsigned char character) {
        return std::isspace(character) != 0;
    });
    const auto last = std::find_if_not(value.rbegin(), value.rend(), [](unsigned char character) {
        return std::isspace(character) != 0;
    }).base();
    if (first >= last) {
        return std::nullopt;
    }
    return std::string(first, last);
}

bool boolValue(const SerializedScalar *scalar)
{
    if (scalar == nullptr || !scalar->value.has_value()) {
        return false;
    }
    if (scalar->type == 'b' || scalar->type == 'i') {
        return *scalar->value != "0";
    }
    if (scalar->type == 's') {
        std::string value = *scalar->value;
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
            return static_cast<char>(std::tolower(character));
        });
        return value == "true" || value == "1";
    }
    return false;
}

std::vector<std::string> customerNamespaceCandidates(
    const PhpSessionNamespaces &namespaces,
    const std::string &websiteCode)
{
    std::vector<std::string> candidates;
    const auto add = [&candidates](const std::string &name) {
        if (name.empty() || std::find(candidates.begin(), candidates.end(), name) != candidates.end()) {
            return;
        }
        candidates.push_back(name);
    };
    if (!websiteCode.empty()) {
        add("customer_" + websiteCode);
    }
    add("customer");
    for (const auto &entry : namespaces) {
        if (entry.first == "customer" || entry.first.compare(0, 9, "customer_") == 0) {
            add(entry.first);
        }
    }
    return candidates;
}

std::optional<std::string> readSessionData(const SessionConnection &connection, const std::string &sessionId)
{
    if (connection.saveHandler == "files") {
        return readFileSessionData(connection, sessionId);
    }
    if (connection.saveHandler != "redis") {
        throw std::runtime_error("unsupported PHP session handler");
    }
    const std::optional<std::string> data = readRedisSessionData(connection, sessionId);
    if (!data.has_value()) {
        return std::nullopt;
    }
    return decodeRedisSessionData(*data);
}

} // namespace

std::optional<std::string> sessionIdFromCookieHeader(const std::string &cookieHeader)
{
    return sessionIdFromCookieHeader(cookieHeader, "");
}

CurrentCustomerContext resolveCurrentCustomer(
    const TriggerPayload &payload,
    const mysql::MysqlExecutor &executor)
{
    CurrentCustomerContext result;
    if (!payload.sessionConnection.has_value()) {
        return result;
    }
    const std::optional<std::string> sessionId = sessionIdFromCookieHeader(
        payload.sessionConnection->cookieHeader);
    if (!sessionId.has_value() || sessionId->empty()) {
        return result;
    }
    if (!isSafeSessionId(*sessionId)) {
        throw std::runtime_error("invalid Magento session ID");
    }

    const std::optional<std::string> data = readSessionData(*payload.sessionConnection, *sessionId);
    if (!data.has_value()) {
        return result;
    }
    const PhpSessionNamespaces namespaces = parsePhpSessionNamespaces(*data);
    for (const std::string &namespaceName : customerNamespaceCandidates(namespaces, payload.websiteCode)) {
        const auto namespaceValue = namespaces.find(namespaceName);
        if (namespaceValue == namespaces.end()) {
            continue;
        }
        const auto values = parseCustomerSessionNamespace(namespaceValue->second);
        const auto emulated = values.find("is_customer_emulated");
        if (emulated != values.end() && boolValue(&emulated->second)) {
            return result;
        }
        const auto customerId = values.find("customer_id");
        const std::optional<long> parsedCustomerId = integerValue(
            customerId == values.end() ? nullptr : &customerId->second);
        if (!parsedCustomerId.has_value() || *parsedCustomerId <= 0) {
            continue;
        }

        const std::string tableName = "`" + payload.tablePrefix + "customer_entity`";
        const mysql::QueryResult customerRow = executor.execute(
            "SELECT group_id, email FROM " + tableName + " WHERE entity_id = ? LIMIT 1",
            {std::to_string(*parsedCustomerId)});
        if (customerRow.rows.empty()) {
            return result;
        }
        if (customerRow.rows.front().size() < 2) {
            throw std::runtime_error("customer table query returned an invalid row");
        }

        result.isGuest = false;
        result.customerId = parsedCustomerId;
        const auto groupId = values.find("customer_group_id");
        const std::optional<long> parsedGroupId = integerValue(
            groupId == values.end() ? nullptr : &groupId->second);
        if (parsedGroupId.has_value()) {
            result.customerGroupId = *parsedGroupId;
        } else if (customerRow.rows.front()[0].has_value()) {
            const auto &text = *customerRow.rows.front()[0];
            long parsed = 0;
            const auto conversion = std::from_chars(text.data(), text.data() + text.size(), parsed);
            if (conversion.ec == std::errc() && conversion.ptr == text.data() + text.size()) {
                result.customerGroupId = parsed;
            }
        }
        const auto email = values.find("customer_email");
        const std::optional<std::string> sessionEmail = stringValue(
            email == values.end() ? nullptr : &email->second);
        if (sessionEmail.has_value()) {
            result.email = *sessionEmail;
        } else if (customerRow.rows.front()[1].has_value()) {
            result.email = *customerRow.rows.front()[1];
        }
        return result;
    }

    return result;
}

} // namespace detail
} // namespace m2energetic
