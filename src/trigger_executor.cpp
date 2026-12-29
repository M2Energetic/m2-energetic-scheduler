#include "trigger_executor.hpp"

#include "cache.hpp"
#include "log.hpp"
#include "mysql_executor.hpp"
#include "mysql_executor_pool.hpp"
#include "pre_pipeline.hpp"
#include "yaml.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <memory>
#include <set>
#include <thread>
#include <stdexcept>
#include <vector>

namespace m2energetic {
namespace detail {
namespace {

using mysql::MysqlExecutor;
using mysql::QueryResult;

class PooledExecutorGuard {
public:
    PooledExecutorGuard(mysql::MysqlExecutorPool *valuePool, std::vector<std::shared_ptr<MysqlExecutor>> valueExecutors)
        : pool(valuePool)
        , executors(std::move(valueExecutors))
    {
    }
    ~PooledExecutorGuard()
    {
        if (pool != nullptr) {
            for (auto &executor : executors) {
                pool->release(std::move(executor));
            }
        }
    }
private:
    mysql::MysqlExecutorPool *pool = nullptr;
    std::vector<std::shared_ptr<MysqlExecutor>> executors;
};

QueryExecutionFunction makeQueryExecution(
    std::vector<MysqlExecutor *> &executors)
{
    return [&executors](
        const RenderedScheduleQuery &query,
        std::size_t workerIndex) {
        if (workerIndex >= executors.size()) {
            throw std::runtime_error("query worker index exceeds configured concurrency");
        }
        const std::string renderedSql = renderMainQuerySql(query);
        const QueryResult result = executors[workerIndex]->executeRendered(renderedSql);
        return MainQueryRows{result.columns, result.rows};
    };
}

QueryAbortFunction makeQueryAbort(std::vector<MysqlExecutor *> &executors)
{
    return [&executors](std::size_t workerIndex) {
        if (workerIndex < executors.size()) {
            executors[workerIndex]->abortClient();
        }
    };
}

} // namespace


namespace {

std::string diagnosticValueText(const SqlValue &value)
{
    switch (value.type) {
        case SqlValue::Type::Null: return "";
        case SqlValue::Type::Boolean:
        case SqlValue::Type::Number:
        case SqlValue::Type::String: return value.scalar;
        case SqlValue::Type::List: {
            std::string result;
            for (std::size_t index = 0; index < value.values.size(); ++index) {
                if (index != 0) result += ", ";
                result += diagnosticValueText(value.values[index]);
            }
            return result;
        }
    }
    return {};
}

YamlNode diagnosticString(const std::string &value)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = YamlNode::ScalarKind::String;
    node.value = value;
    return node;
}

YamlNode diagnosticInteger(long long value)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = YamlNode::ScalarKind::Integer;
    node.value = std::to_string(value);
    return node;
}

YamlNode diagnosticBool(bool value)
{
    YamlNode node;
    node.type = YamlNode::Type::Scalar;
    node.scalarKind = YamlNode::ScalarKind::Bool;
    node.value = value ? "true" : "false";
    return node;
}

YamlNode diagnosticSequence(const std::vector<std::string> &values)
{
    YamlNode node;
    node.type = YamlNode::Type::Sequence;
    for (const std::string &value : values) {
        node.sequence.push_back(diagnosticString(value));
    }
    return node;
}

YamlNode diagnosticIntegerSequence(const std::vector<long> &values)
{
    YamlNode node;
    node.type = YamlNode::Type::Sequence;
    for (long value : values) {
        node.sequence.push_back(diagnosticInteger(value));
    }
    return node;
}

YamlNode bindValuesNode(const std::map<std::string, SqlValue> &bindValues)
{
    YamlNode node;
    node.type = YamlNode::Type::Mapping;
    for (const auto &entry : bindValues) {
        if (entry.second.type == SqlValue::Type::List) {
            std::vector<std::string> values;
            for (const SqlValue &item : entry.second.values) {
                values.push_back(diagnosticValueText(item));
            }
            node.mapping.emplace_back(entry.first, diagnosticSequence(values));
        } else {
            node.mapping.emplace_back(entry.first, diagnosticString(diagnosticValueText(entry.second)));
        }
    }
    return node;
}

YamlNode diagnosticNode(const QueryDiagnostic &diagnostic)
{
    YamlNode node;
    node.type = YamlNode::Type::Mapping;
    node.mapping.emplace_back("index", diagnosticInteger(diagnostic.index));
    YamlNode runtimeKey;
    runtimeKey.type = YamlNode::Type::Mapping;
    runtimeKey.mapping.emplace_back("template_index", diagnosticInteger(diagnostic.index));
    const std::size_t at = diagnostic.runtimeKey.find('@');
    runtimeKey.mapping.emplace_back("lineage", diagnosticString(at == std::string::npos
        ? diagnostic.runtimeKey
        : diagnostic.runtimeKey.substr(at + 1)));
    if (diagnostic.auxiliary) {
        runtimeKey.mapping.emplace_back("auxiliary", diagnosticBool(true));
    }
    node.mapping.emplace_back("runtime_key", std::move(runtimeKey));
    node.mapping.emplace_back("iterator_context_driver_indexes",
        diagnosticIntegerSequence(diagnostic.iteratorContextDriverIndexes));
    node.mapping.emplace_back("row_ordinals", diagnosticIntegerSequence(diagnostic.rowOrdinals));
    node.mapping.emplace_back("state", diagnosticString(diagnostic.state));
    if (!diagnostic.reason.empty()) {
        node.mapping.emplace_back("reason", diagnosticString(diagnostic.reason));
    }
    node.mapping.emplace_back("sql_template", diagnosticString(diagnostic.sqlTemplate));
    node.mapping.emplace_back("sql", diagnosticString(diagnostic.sql));
    node.mapping.emplace_back("bind", bindValuesNode(diagnostic.bindValues));
    node.mapping.emplace_back("result_type", diagnosticString(diagnostic.resultType));
    node.mapping.emplace_back("was_executed", diagnosticBool(diagnostic.wasExecuted));
    YamlNode time;
    time.type = YamlNode::Type::Scalar;
    time.scalarKind = YamlNode::ScalarKind::Float;
    time.value = std::to_string(diagnostic.queryTimeSec);
    node.mapping.emplace_back("query_time", std::move(time));
    if (!diagnostic.htmlBlock.empty()) {
        node.mapping.emplace_back("html_block", diagnosticString(diagnostic.htmlBlock));
    }
    node.mapping.emplace_back("cache_id", diagnosticString(diagnostic.cacheId));
    YamlNode parts;
    parts.type = YamlNode::Type::Mapping;
    parts.mapping.emplace_back("session_id", diagnosticString(diagnostic.cacheIdSession));
    parts.mapping.emplace_back("cache_id", diagnosticString(diagnostic.cacheIdNormalizedSql));
    parts.mapping.emplace_back("bind_json", diagnosticString(diagnostic.cacheIdBindJson));
    node.mapping.emplace_back("cache_id_parts", std::move(parts));
    if (!diagnostic.cacheValueYaml.empty()) {
        node.mapping.emplace_back("cache_value", parseYamlValue(diagnostic.cacheValueYaml));
    }
    if (!diagnostic.resultColumnValuesYaml.empty()) {
        node.mapping.emplace_back("result_column_values", parseYamlValue(diagnostic.resultColumnValuesYaml));
    }
    return node;
}

void writeDiagnosticFile(const std::filesystem::path &path, const YamlNode &document)
{
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("failed to open diagnostic file " + path.string());
    }
    output << encodeYaml(document);
    if (!output) {
        throw std::runtime_error("failed to write diagnostic file " + path.string());
    }
}

std::vector<std::string> lineageParts(const std::string &lineage)
{
    std::vector<std::string> parts;
    std::size_t position = !lineage.empty() && lineage.front() == '/' ? 1 : 0;
    while (position <= lineage.size()) {
        const std::size_t slash = lineage.find('/', position);
        const std::size_t end = slash == std::string::npos ? lineage.size() : slash;
        parts.push_back(lineage.substr(position, end - position));
        if (slash == std::string::npos) {
            break;
        }
        position = slash + 1;
    }
    if (lineage.empty()) {
        parts.clear();
    }
    return parts;
}

bool compareLineage(const std::string &first, const std::string &second)
{
    if (first.empty() || second.empty()) {
        if (first != second) {
            return first.empty();
        }
        return false;
    }
    const std::vector<std::string> firstParts = lineageParts(first);
    const std::vector<std::string> secondParts = lineageParts(second);
    const std::size_t count = std::min(firstParts.size(), secondParts.size());
    for (std::size_t index = 0; index < count; ++index) {
        if (firstParts[index] == secondParts[index]) {
            continue;
        }
        const std::string firstFrame = firstParts[index];
        const std::string secondFrame = secondParts[index];
        const std::size_t firstColon = firstFrame.find(':');
        const std::size_t secondColon = secondFrame.find(':');
        const std::string firstDriver = firstFrame.substr(0, firstColon);
        const std::string secondDriver = secondFrame.substr(0, secondColon);
        const long firstDriverNumber = std::strtol(firstDriver.c_str(), nullptr, 10);
        const long secondDriverNumber = std::strtol(secondDriver.c_str(), nullptr, 10);
        if (firstDriverNumber != secondDriverNumber) {
            return firstDriverNumber < secondDriverNumber;
        }
        if (firstColon != std::string::npos && secondColon != std::string::npos) {
            const long firstRow = std::strtol(firstFrame.c_str() + firstColon + 1, nullptr, 10);
            const long secondRow = std::strtol(secondFrame.c_str() + secondColon + 1, nullptr, 10);
            if (firstRow != secondRow) {
                return firstRow < secondRow;
            }
        }
    }
    if (firstParts.size() != secondParts.size()) {
        return firstParts.size() < secondParts.size();
    }
    return false;
}

bool compareDiagnosticOrder(
    const QueryDiagnostic &first,
    const QueryDiagnostic &second,
    const std::map<long, std::size_t> &templatePositions)
{
    if (first.auxiliary != second.auxiliary) {
        return first.auxiliary;
    }
    if (!first.auxiliary && first.lineage == second.lineage) {
        const auto firstPosition = templatePositions.find(first.index);
        const auto secondPosition = templatePositions.find(second.index);
        if (firstPosition != templatePositions.end() && secondPosition != templatePositions.end()) {
            return firstPosition->second < secondPosition->second;
        }
    }
    if (first.lineage != second.lineage) {
        if (compareLineage(first.lineage, second.lineage)) {
            return true;
        }
        if (compareLineage(second.lineage, first.lineage)) {
            return false;
        }
    }
    return first.index < second.index;
}

void saveQueryDiagnostics(
    const std::string &magentoRoot,
    const QueryGraphResult &result,
    const std::string &sessionId = {})
{
    const std::filesystem::path directory =
        std::filesystem::path(magentoRoot) / "var" / "energetic" / "scheduler";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        throw std::runtime_error("failed to create diagnostic directory: " + error.message());
    }
    YamlNode queriesDocument;
    queriesDocument.type = YamlNode::Type::Mapping;
    YamlNode queries;
    queries.type = YamlNode::Type::Sequence;
    YamlNode blacklisted;
    blacklisted.type = YamlNode::Type::Sequence;
    std::vector<QueryDiagnostic> accepted;
    std::vector<QueryDiagnostic> blocked;
    for (QueryDiagnostic diagnostic : result.diagnostics) {
        if (diagnostic.cacheIdNormalizedSql.empty() && diagnostic.cacheIdBindJson.empty()) {
            RenderedScheduleQuery rendered;
            rendered.index = diagnostic.index;
            rendered.sql = diagnostic.sql;
            rendered.bindValues = diagnostic.bindValues;
            const SqlCacheIdParts parts = buildSqlCacheIdParts(rendered, phpCacheBindString);
            diagnostic.cacheIdSession = sessionId;
            diagnostic.cacheIdNormalizedSql = parts.normalizedSql;
            diagnostic.cacheIdBindJson = jsonEncodeBindEntries(parts.bindEntries);
        }
        if (diagnostic.state == "succeeded" || diagnostic.state == "succeeded_empty") {
            accepted.push_back(std::move(diagnostic));
        } else {
            blocked.push_back(std::move(diagnostic));
        }
    }
    std::stable_sort(accepted.begin(), accepted.end(), [&result](const QueryDiagnostic &first, const QueryDiagnostic &second) {
        return compareDiagnosticOrder(first, second, result.templatePositions);
    });
    std::stable_sort(blocked.begin(), blocked.end(), [&result](const QueryDiagnostic &first, const QueryDiagnostic &second) {
        return compareDiagnosticOrder(first, second, result.templatePositions);
    });
    for (const QueryDiagnostic &diagnostic : accepted) {
        queries.sequence.push_back(diagnosticNode(diagnostic));
    }
    for (const QueryDiagnostic &diagnostic : blocked) {
        blacklisted.sequence.push_back(diagnosticNode(diagnostic));
    }
    queriesDocument.mapping.emplace_back("queries", std::move(queries));
    writeDiagnosticFile(directory / "queries.yaml", queriesDocument);
    writeDiagnosticFile(directory / "queries_blacklisted.yaml", blacklisted);
}

void saveFailureDiagnostics(
    const std::string &magentoRoot,
    const ScheduleQueryExecutionResult &execution,
    const std::string &sessionId,
    const std::string &error)
{
    QueryGraphResult main = execution.mainResultForDiagnostics;
    for (QueryDiagnostic &diagnostic : main.diagnostics) {
        if (diagnostic.state.empty()) {
            diagnostic.state = "failed";
            diagnostic.reason = error;
        }
    }
    saveQueryDiagnostics(magentoRoot, main, sessionId);
}

QueryGraphResult splitPrePipelineResult(
    const QueryGraphResult &combined,
    std::set<std::string> &auxiliaryCacheIds)
{
    QueryGraphResult auxiliary = summarizePrePipeline(combined);
    for (const auto &entry : auxiliary.resultsByCacheId) {
        auxiliaryCacheIds.insert(entry.first);
    }
    return auxiliary;
}

} // namespace

QueryCacheIdFunction nativeQueryCacheId(const TriggerPayload &payload)
{
    return [payload](const RenderedScheduleQuery &query) {
        return buildQueryCacheId(payload.sessionId, payload.cacheHashAlgorithm, query);
    };
}

ScheduleQueryExecutionResult executeScheduleQueries(
    const CompiledBlueprint &blueprint,
    const PreparedScheduleRequest &prepared,
    const TriggerPayload &payload,
    std::chrono::seconds queryTimeout,
    mysql::MysqlExecutorPool *connectionPool,
    PartCachePublisher *publisher,
    std::chrono::milliseconds partCacheSaveInterval,
    std::chrono::milliseconds maxExecutionTime,
    bool logPrint,
    bool collectDiagnostics)
{
    PrePipelinePlan prePipelinePlan = buildPrePipelinePlan(
        *prepared.schedule,
        prepared.currentProduct,
        payload.tablePrefix,
        payload.storeId);

    const int concurrency = blueprint.pipelineConcurrency;
    std::vector<std::unique_ptr<MysqlExecutor>> ownedExecutors;
    std::vector<std::shared_ptr<MysqlExecutor>> pooledExecutors;
    std::vector<MysqlExecutor *> executors;
    executors.reserve(static_cast<std::size_t>(concurrency));
    if (connectionPool != nullptr) {
        pooledExecutors.reserve(static_cast<std::size_t>(concurrency));
        for (int worker = 0; worker < concurrency; ++worker) {
            pooledExecutors.push_back(connectionPool->acquire());
            executors.push_back(pooledExecutors.back().get());
        }
    } else {
        ownedExecutors.reserve(static_cast<std::size_t>(concurrency));
        for (int worker = 0; worker < concurrency; ++worker) {
            ownedExecutors.push_back(std::make_unique<MysqlExecutor>(payload.mysqlConnection, queryTimeout));
            executors.push_back(ownedExecutors.back().get());
        }
    }

    PooledExecutorGuard pooledGuard(connectionPool, pooledExecutors);
    const QueryCacheIdFunction hashQuery = nativeQueryCacheId(payload);
    const QueryExecutionFunction executeQuery = makeQueryExecution(executors);
    const QueryAbortFunction abortQuery = makeQueryAbort(executors);

    ScheduleQueryExecutionResult executionResult;
    QueryGraphExecution execution(
        *prepared.schedule,
        prepared.inputs,
        concurrency,
        blueprint.maxMaterializedQueries,
        hashQuery,
        executeQuery,
        abortQuery,
        {},
        {},
        logPrint,
        collectDiagnostics);
    try {
        enqueuePrePipeline(prePipelinePlan, execution);
    } catch (const std::exception &exception) {
        executionResult.mainResultForDiagnostics = execution.result();
        throw;
    }

    const auto deadline = maxExecutionTime > std::chrono::milliseconds::zero()
        ? std::chrono::steady_clock::now() + maxExecutionTime
        : std::chrono::steady_clock::time_point::max();
    auto lastPublisherFlush = std::chrono::steady_clock::now();
    try {
        while (!execution.isFinished()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                execution.recordDiagnosticFailure("context deadline exceeded");
                execution.cancelQueuedTasks();
                executionResult.mainResultForDiagnostics = execution.result();
                throw std::runtime_error("context deadline exceeded");
            }
            execution.advance(false);
            if (publisher != nullptr) {
                for (const std::string &cacheId : execution.takeNewlyCachedIds()) {
                    const auto cached = execution.result().resultsByCacheId.find(cacheId);
                    if (cached != execution.result().resultsByCacheId.end()) {
                        publisher->add(cacheId, cached->second);
                    }
                }
                const auto now = std::chrono::steady_clock::now();
                if (now - lastPublisherFlush >= partCacheSaveInterval) {
                    publisher->flush(false);
                    lastPublisherFlush = now;
                }
            }
            if (!execution.isFinished()) {
                const auto now = std::chrono::steady_clock::now();
                const auto remaining = lastPublisherFlush + partCacheSaveInterval - now;
                const auto waitTime = std::max(
                    std::chrono::milliseconds(1),
                    std::chrono::duration_cast<std::chrono::milliseconds>(remaining));
                execution.waitForCompletion(waitTime);
            }
        }
    } catch (const std::exception &exception) {
        execution.recordDiagnosticFailure(exception.what());
        execution.cancelQueuedTasks();
        executionResult.mainResultForDiagnostics = execution.result();
        throw;
    } catch (...) {
        execution.recordDiagnosticFailure("query pipeline failed");
        execution.cancelQueuedTasks();
        executionResult.mainResultForDiagnostics = execution.result();
        throw;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
        execution.recordDiagnosticFailure("context deadline exceeded");
        execution.cancelQueuedTasks();
        executionResult.mainResultForDiagnostics = execution.result();
        throw std::runtime_error("context deadline exceeded");
    }
    const QueryGraphResult &mainResult = execution.result();
    executionResult.mainExecutedQueries = mainResult.executedQueries;
    executionResult.mainFailedQueries = mainResult.failedQueries;
    executionResult.mainSkippedQueries = mainResult.skippedQueries;
    executionResult.failureMessages = mainResult.failureMessages;
    if (collectDiagnostics) {
        executionResult.mainResultForDiagnostics = mainResult;
    }

    std::set<std::string> auxiliaryCacheIds;
    if (collectDiagnostics) {
        executionResult.prePipeline = splitPrePipelineResult(mainResult, auxiliaryCacheIds);
        executionResult.prePipelineCachedResultCount = executionResult.prePipeline.resultsByCacheId.size();
    } else {
        executionResult.prePipelineCachedResultCount = mainResult.resultsByCacheId.size();
    }
    executionResult.resultCount = mainResult.resultsByCacheId.size();
    return executionResult;
}
TriggerExecutionResult executeTrigger(
    const CompiledBlueprint &blueprint,
    const TriggerPayload &payload,
    const std::string &magentoRoot,
    const SchedulerOptions &options,
    RedisClient *redis,
    mysql::MysqlExecutorPool *sharedConnectionPool,
    const std::string &remoteAddress)
{
    if (redis == nullptr && !options.debugSkipSavePartCache) {
        throw std::runtime_error("Redis connection is required to publish scheduler results");
    }

    const std::chrono::milliseconds maxExecutionTime =
        options.maxExecutionTime > std::chrono::milliseconds::zero()
            ? options.maxExecutionTime
            : std::chrono::milliseconds(10000);
    if (maxExecutionTime <= std::chrono::milliseconds::zero()) {
        throw std::runtime_error("max_execution_time must be positive");
    }
    const std::chrono::seconds queryTimeout(
        std::max<long long>(1, (maxExecutionTime.count() + 999) / 1000));

    std::unique_ptr<mysql::MysqlExecutorPool> localConnectionPool;
    mysql::MysqlExecutorPool *connectionPool = sharedConnectionPool;
    if (connectionPool == nullptr) {
        localConnectionPool = std::make_unique<mysql::MysqlExecutorPool>(
            payload.mysqlConnection,
            queryTimeout,
            options.mysqlMaxOpenConns,
            options.mysqlMaxIdleConns,
            options.mysqlConnMaxIdleTime);
        connectionPool = localConnectionPool.get();
    }

    PreparedScheduleRequest prepared = prepareScheduleRequest(
        blueprint,
        payload,
        magentoRoot,
        queryTimeout,
        *connectionPool,
        [&options, &remoteAddress](const std::string &schedulePath) {
            if (options.logPrint) {
                logLine("schedule \"" + schedulePath + "\" selected for " + remoteAddress);
            }
        },
        [&options, &remoteAddress](double seconds) {
            if (options.logPrint) {
                logLine(
                    "concept inputs materialized in " + std::to_string(seconds)
                    + " seconds for " + remoteAddress);
            }
        });

    if (options.logPrint) {
        // Mirrors Go's `overrides: map[...]` formatting (%v of the context
        // override map: sorted keys, values rendered as scalars or [a b c]).
        std::string overrideText;
        for (const auto &entry : prepared.inputs) {
            if (!overrideText.empty()) {
                overrideText += ' ';
            }
            overrideText += entry.first + ":";
            if (const auto *scalar = std::get_if<std::optional<std::string>>(&entry.second)) {
                if (scalar->has_value()) {
                    overrideText += **scalar;
                } else {
                    overrideText += "<nil>";
                }
            } else if (const auto *list = std::get_if<std::vector<std::optional<std::string>>>(&entry.second)) {
                overrideText += '[';
                for (std::size_t index = 0; index < list->size(); ++index) {
                    if (index != 0) {
                        overrideText += ' ';
                    }
                    overrideText += (*list)[index].value_or("<nil>");
                }
                overrideText += ']';
            }
        }
        logLine(
            "override blueprint built in " + std::to_string(prepared.blueprintBuildSeconds)
            + " seconds for " + remoteAddress + ", inputs overridden: "
            + std::to_string(prepared.inputs.size())
            + ", overrides: map[" + overrideText + "]");
    }

    TriggerExecutionResult result;
    result.selectedSchedule = prepared.schedule->path;
    result.schemaType = prepared.schemaType;
    result.productType = prepared.productType;
    result.isGuest = prepared.isGuest;
    result.isHyva = prepared.isHyva;
    result.materializedConceptCount = prepared.materializedConceptCount;

    std::unique_ptr<PartCachePublisher> publisher;
    if (redis != nullptr && !options.debugSkipSavePartCache) {
        PartCacheConfig config;
        config.saveInterval = options.partCacheSaveInterval;
        config.redisCacheLifetime = options.redisCacheLifetime;
        config.debugSkipSavePartCache = options.debugSkipSavePartCache;
        config.logPrint = options.logPrint;
        publisher = std::make_unique<PartCachePublisher>(*redis, payload, config);
    }
    ScheduleQueryExecutionResult queryExecution;
    try {
        queryExecution = executeScheduleQueries(
            blueprint,
            prepared,
            payload,
            queryTimeout,
            connectionPool,
            publisher.get(),
            options.partCacheSaveInterval,
            maxExecutionTime,
            options.logPrint,
            options.debugOutputQueriesYamls);
    } catch (const std::exception &exception) {
        if (options.debugOutputQueriesYamls) {
            try {
                saveFailureDiagnostics(magentoRoot, queryExecution, payload.sessionId, exception.what());
            } catch (const std::exception &diagnosticException) {
                throw std::runtime_error(
                    std::string(exception.what()) + "; save debug query outputs: "
                    + diagnosticException.what());
            }
        }
        throw;
    }
    if (options.debugOutputQueriesYamls) {
        result.prePipeline = queryExecution.prePipeline;
    }
    result.prePipelineCachedResultCount = queryExecution.prePipelineCachedResultCount;
    result.mainExecutedQueries = queryExecution.mainExecutedQueries;
    result.mainFailedQueries = queryExecution.mainFailedQueries;
    result.mainSkippedQueries = queryExecution.mainSkippedQueries;
    result.failureMessages = queryExecution.failureMessages;
    if (options.debugOutputQueriesYamls) {
        saveQueryDiagnostics(magentoRoot, queryExecution.prePipeline, payload.sessionId);
        saveQueryDiagnostics(magentoRoot, queryExecution.mainResultForDiagnostics, payload.sessionId);
    }

    if (publisher != nullptr) {
        publisher->flush(true);
        result.publishedResults = queryExecution.resultCount;
        result.publishedParts = static_cast<std::size_t>(publisher->publishedPartCount());
    }
    return result;
}

} // namespace detail
} // namespace m2energetic
