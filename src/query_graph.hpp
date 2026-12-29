#pragma once

#include "concept_materializer.hpp"
#include "yaml.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace m2energetic {
namespace detail {

struct SqlValue {
    enum class Type {
        Null,
        Boolean,
        Number,
        String,
        List,
    };

    Type type = Type::String;
    std::string scalar;
    bool floatValue = false;
    std::vector<SqlValue> values;
};

struct RenderedScheduleQuery {
    long index = 0;
    std::string lineage;
    std::string sql;
    std::map<std::string, SqlValue> bindValues;
};

struct MainQueryRows {
    std::vector<std::string> columns;
    std::vector<std::vector<std::optional<std::string>>> rows;
};

struct PreparedMainQuery {
    std::string sql;
    std::vector<std::optional<std::string>> bindValues;
};

struct CachedBindTemplateEntry {
    std::string type;
    std::string value;
    std::string constantType;
};

struct CachedSqlResult {
    std::string resultType;
    std::vector<std::string> allColumns;
    std::vector<std::string> allTables;
    std::string sqlTemplate;
    bool skipPartCache = false;
    std::map<std::string, CachedBindTemplateEntry> bindTemplate;
    std::vector<std::string> columns;
    std::vector<std::vector<std::optional<std::string>>> rows;
};

struct QueryDiagnostic {
    long index = 0;
    bool auxiliary = false;
    std::string runtimeKey;
    std::string lineage;
    std::vector<long> iteratorContextDriverIndexes;
    std::vector<long> rowOrdinals;
    std::string state;
    std::string reason;
    std::string sqlTemplate;
    std::string sql;
    std::map<std::string, SqlValue> bindValues;
    std::map<std::string, CachedBindTemplateEntry> bindTemplate;
    std::vector<std::string> allTables;
    std::vector<std::string> allColumns;
    std::string resultType;
    bool skipPartCache = false;
    bool wasExecuted = false;
    double queryTimeSec = 0;
    std::string htmlBlock;
    std::string cacheId;
    std::string cacheIdSession;
    std::string cacheIdNormalizedSql;
    std::string cacheIdBindJson;
    std::string cacheValueYaml;
    std::string resultColumnValuesYaml;
};

struct QueryGraphResult {
    std::map<std::string, CachedSqlResult> resultsByCacheId;
    std::map<std::string, std::string> reusableByExactQuery;
    std::vector<QueryDiagnostic> diagnostics;
    std::map<long, std::size_t> templatePositions;
    std::string cacheIdSample;
    std::string cacheSqlSample;
    std::size_t materializedQueries = 0;
    std::size_t executedQueries = 0;
    std::size_t failedQueries = 0;
    std::size_t skippedQueries = 0;
    std::vector<std::string> failureMessages;
};

struct AuxiliaryQueryResult {
    long index = 0;
    std::vector<std::string> columns;
    MainQueryRows rows;
    std::string error;
};

using AuxiliaryResultProcessor = std::function<std::vector<AuxiliaryQueryResult>(
    const MainQueryRows &,
    const std::string &)>;

using QueryCacheIdFunction = std::function<std::string(const RenderedScheduleQuery &)>;
using QueryExecutionFunction = std::function<MainQueryRows(const RenderedScheduleQuery &, std::size_t)>;
using QueryAbortFunction = std::function<void(std::size_t)>;
using CacheBindStringifier = std::function<std::string(const SqlValue &)>;

struct SqlCacheIdParts {
    bool cacheable = true;
    std::string normalizedSql;
    std::vector<std::string> bindEntries;
};

SqlCacheIdParts buildSqlCacheIdParts(
    const RenderedScheduleQuery &query,
    const CacheBindStringifier &bindStringifier = {});
PreparedMainQuery prepareMainQuery(const RenderedScheduleQuery &query);
std::string renderMainQuerySql(const RenderedScheduleQuery &query);
class QueryGraphExecution {
public:
    QueryGraphExecution(
        const CompiledSchedule &schedule,
        const RuntimeInputMap &inputs,
        int concurrency,
        int maxMaterializedQueries,
        QueryCacheIdFunction cacheId,
        QueryExecutionFunction execute,
        QueryAbortFunction abort = {},
        std::map<std::string, CachedSqlResult> initialResults = {},
        std::map<std::string, std::string> reusableQueries = {},
        bool logPrint = false,
        bool collectDiagnostics = true);
    ~QueryGraphExecution();

    QueryGraphExecution(const QueryGraphExecution &) = delete;
    QueryGraphExecution &operator=(const QueryGraphExecution &) = delete;

    bool advance(bool waitForCompletion = false);
    bool waitForCompletion(std::chrono::milliseconds timeout);
    bool isFinished() const;
    const QueryGraphResult &result() const;
    QueryGraphResult takeResult();
    std::vector<std::string> takeNewlyCachedIds();
    long prepareAuxiliary(CompiledQuery query, AuxiliaryResultProcessor processor = {});
    void enqueueAuxiliary(long index);
    void recordDiagnosticFailure(const std::string &error);
    void cancelQueuedTasks();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

QueryGraphResult executeQueryGraph(
    const CompiledSchedule &schedule,
    const RuntimeInputMap &inputs,
    int concurrency,
    int maxMaterializedQueries,
    const QueryCacheIdFunction &cacheId,
    const QueryExecutionFunction &execute,
    const QueryAbortFunction &abort = {});

} // namespace detail
} // namespace m2energetic
