#pragma once

#include "mysql_executor.hpp"

#include <string>

namespace m2energetic {
namespace detail {

std::string resolveMagentoSchemaType(
    const std::string &magentoRoot,
    const std::string &tablePrefix,
    mysql::MysqlExecutor &executor);

} // namespace detail
} // namespace m2energetic
