#pragma once

#include "blueprint.hpp"
#include "config.hpp"
#include "part_cache.hpp"
#include "query_graph.hpp"
#include "request_context.hpp"
#include "trigger_payload.hpp"
#include "mysql_executor_pool.hpp"

#include <chrono>
#include <map>
#include <memory>
#include <string>

namespace m2energetic {
namespace detail {

struct TriggerExecutionResult {
    std::string selectedSchedule;
    std::string schemaType;
    std::string productType;
    bool isGuest = true;
    bool isHyva = false;
    std::size_t materializedConceptCount = 0;
    QueryGraphResult prePipeline;
    QueryGraphResult mainResultForDiagnostics;
    std::size_t prePipelineCachedResultCount = 0;
    std::size_t mainExecutedQueries = 0;
    std::size_t mainFailedQueries = 0;
    std::size_t mainSkippedQueries = 0;
    std::size_t publishedResults = 0;
    std::size_t publishedParts = 0;
    std::vector<std::string> failureMessages;
};

QueryCacheIdFunction nativeQueryCacheId(const TriggerPayload &payload);
struct ScheduleQueryExecutionResult {
    std::size_t resultCount = 0;
    QueryGraphResult prePipeline;
    QueryGraphResult mainResultForDiagnostics;
    std::size_t prePipelineCachedResultCount = 0;
    std::size_t mainExecutedQueries = 0;
    std::size_t mainFailedQueries = 0;
    std::size_t mainSkippedQueries = 0;
    std::vector<std::string> failureMessages;
};

ScheduleQueryExecutionResult executeScheduleQueries(
    const CompiledBlueprint &blueprint,
    const PreparedScheduleRequest &prepared,
    const TriggerPayload &payload,
    std::chrono::seconds queryTimeout,
    mysql::MysqlExecutorPool *connectionPool = nullptr,
    PartCachePublisher *publisher = nullptr,
    std::chrono::milliseconds partCacheSaveInterval = std::chrono::milliseconds(20),
    std::chrono::milliseconds maxExecutionTime = std::chrono::milliseconds(0),
    bool logPrint = false,
    bool collectDiagnostics = false);

TriggerExecutionResult executeTrigger(
    const CompiledBlueprint &blueprint,
    const TriggerPayload &payload,
    const std::string &magentoRoot,
    const SchedulerOptions &options,
    RedisClient *redis,
    mysql::MysqlExecutorPool *sharedConnectionPool = nullptr,
    const std::string &remoteAddress = "");

} // namespace detail
} // namespace m2energetic
