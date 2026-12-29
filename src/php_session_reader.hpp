#pragma once

#include "mysql_executor.hpp"
#include "php_session_data.hpp"
#include "trigger_payload.hpp"

#include <chrono>
#include <optional>
#include <string>

namespace m2energetic {
namespace detail {

struct CurrentCustomerContext {
    bool isGuest = true;
    std::optional<long> customerId;
    long customerGroupId = 0;
    std::string email;
};

std::optional<std::string> sessionIdFromCookieHeader(const std::string &cookieHeader);
CurrentCustomerContext resolveCurrentCustomer(
    const TriggerPayload &payload,
    const mysql::MysqlExecutor &executor);

} // namespace detail
} // namespace m2energetic
