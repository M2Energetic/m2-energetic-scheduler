#pragma once

#include "mysql_executor_pool.hpp"
#include "snapshot.hpp"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace m2energetic {
namespace detail {

using RuntimeInputValue = std::variant<
    std::optional<std::string>,
    std::vector<std::optional<std::string>>>;
using RuntimeInputMap = std::map<std::string, RuntimeInputValue>;

struct RenderedConceptQuery {
    std::string sql;
    std::vector<std::optional<std::string>> bindValues;
};

RenderedConceptQuery renderConceptQuery(
    const CompiledConcept &concept,
    const RuntimeInputMap &contextOverrides,
    const std::string &tablePrefix);

// Materializes concept inputs using the shared MySQL connection pool, so
// connections opened during the prepare phase are reused by the pipeline.
RuntimeInputMap materializeConceptInputs(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &contextOverrides,
    mysql::MysqlExecutorPool &pool,
    const std::string &tablePrefix,
    int concurrency);

RuntimeInputMap materializeConceptInputs(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &contextOverrides,
    const std::string &mysqlConnection,
    const std::string &tablePrefix,
    int concurrency,
    std::chrono::seconds timeout);

} // namespace detail
} // namespace m2energetic
