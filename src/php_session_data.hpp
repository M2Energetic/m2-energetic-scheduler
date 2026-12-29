#pragma once

#include <map>
#include <optional>
#include <string>

namespace m2energetic {
namespace detail {

struct SerializedScalar {
    char type = 'N';
    std::optional<std::string> value;
};

using PhpSessionNamespaces = std::map<std::string, std::string>;

PhpSessionNamespaces parsePhpSessionNamespaces(const std::string &sessionData);
std::map<std::string, SerializedScalar> parseCustomerSessionNamespace(const std::string &serializedValue);
std::string decodePhpSessionData(const std::string &data);
std::optional<std::string> phpSessionIdFromCookieHeader(const std::string &cookieHeader);
bool isSafePhpSessionId(const std::string &sessionId);

} // namespace detail
} // namespace m2energetic
